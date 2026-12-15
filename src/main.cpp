#include "cashflow/adapters/rates/json.hpp"
#include <fstream>
#include <sstream>
#include "cashflow/adapters/arrow/pipeline.hpp"
#include "cashflow/adapters/postgres/result_store.hpp"
#include "cashflow/adapters/s3/parquet_source.hpp"
#include "cashflow/adapters/s3/result_store.hpp"
#include "cashflow/adapters/rates/yaff_rate_source.hpp"

#include <curl/curl.h>
#include "cashflow/adapters/nats/broker.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>

#include <csignal>
#include <cstdlib>
#include <iostream>
#include <syncstream>
#include <thread>

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace {

std::atomic<bool> stopping{false};
static_assert(std::atomic<bool>::is_always_lock_free);

void stop(int) { stopping.store(true); }

std::string env(const char *name, const char *fallback = "") {
  // Environment is read only during startup, before worker threads exist.
  // NOLINTNEXTLINE(concurrency-mt-unsafe)
  const char *value = std::getenv(name);
  return value && *value ? value : fallback;
}

std::string required(const char *name) {
  auto value = env(name);
  if (value.empty())
    throw std::runtime_error(std::string("missing ") + name);
  return value;
}

struct Range {
  int64_t min, max;
};
int64_t numeric(const char *name, int64_t fallback, Range range) {
  const auto [min, max] = range;
  const auto text = env(name);
  if (text.empty())
    return fallback;
  int64_t value = 0;
  auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size() || value < min || value > max)
    throw std::runtime_error(std::string("invalid ") + name);
  return value;
}

std::vector<int> allowed_cpus() {
#if defined(__linux__)
  cpu_set_t mask;
  CPU_ZERO(&mask);
  if (sched_getaffinity(0, sizeof mask, &mask) != 0)
    throw std::runtime_error("cannot get worker CPU affinity");
  std::vector<int> result;
  for (int cpu = 0; cpu < CPU_SETSIZE; ++cpu)
    if (CPU_ISSET(cpu, &mask))
      result.push_back(cpu);
  return result;
#else
  throw std::runtime_error("WORKER_PIN_THREADS requires Linux");
#endif
}

void pin_slot(const std::vector<int> &cpus, int first, int threads) {
#if defined(__linux__)
  cpu_set_t mask;
  CPU_ZERO(&mask);
  for (int cpu = first; cpu < first + threads; ++cpu)
    CPU_SET(cpus[cpu], &mask);
  if (pthread_setaffinity_np(pthread_self(), sizeof mask, &mask) != 0)
    throw std::runtime_error("cannot pin worker slot to its reserved CPUs");
#endif
}

std::string s3_endpoint() {
  auto endpoint = required("S3_ENDPOINT");
  while (endpoint.ends_with('/'))
    endpoint.pop_back();
  if (!endpoint.starts_with("https://") && !endpoint.starts_with("http://"))
    throw std::runtime_error("S3_ENDPOINT must use HTTP or HTTPS");

  return endpoint;
}
pv::DiscountMode discount_mode() {
  const auto modeName = env("WORKER_PV_MODE", "auto");
  auto mode = pv::DiscountMode::kAuto;
  if (modeName == "scalar")
    mode = pv::DiscountMode::kScalar;
  else if (modeName == "simd" && pv::HasSimd())
    mode = pv::DiscountMode::kSimd;
  else if (modeName != "auto")
    throw std::runtime_error("invalid or unsupported WORKER_PV_MODE");
  return mode;
}
void load_model_rates(const Json &config, const char *name, std::map<std::string, double> &out) {
  auto it = config.fields.find(name);
  if (it == config.fields.end())
    return;
  if (it->second.kind != Json::Object)
    throw std::runtime_error("expected prepayment rate map");
  for (const auto &[model, value] : it->second.fields) {
    if (model.empty() || value.kind != Json::Number || !std::isfinite(value.number) ||
        value.number < 0 || value.number > 1)
      throw std::runtime_error("invalid prepayment rate");
    out.emplace(model, value.number);
  }
}
Rates load_rates() {
  const auto rates_json = required("RATES_FILE");
  const auto rates_cache = env("RATES_YAFF_FILE");
  std::string cache_error;
  Rates rates = service::LoadWorkerRates(rates_json, rates_cache, &cache_error);
  if (rates.series().empty() || rates.series().contains(""))
    throw std::runtime_error("missing or unnamed market rates");
  if (!cache_error.empty())
    std::cerr << "rates cache: " << cache_error << '\n';
  const auto format = env("FLOAT_RATE_FORMAT", "spread");
  if (format != "spread" && format != "all_in")
    throw std::runtime_error("FLOAT_RATE_FORMAT must be spread or all_in");
  rates.floating_rate_includes_index = format == "all_in";
  if (const auto path = env("PREPAYMENT_FILE"); !path.empty()) {
    std::ifstream input(path);
    std::ostringstream data;
    data << input.rdbuf();
    if (!input || !data)
      throw std::runtime_error("cannot read PREPAYMENT_FILE");
    const auto config = parse_json(data.str());
    rates.prepayment.revision = config.fields.at("revision").text;
    load_model_rates(config, "monthly_rates", rates.prepayment.monthly_rates);
    load_model_rates(config, "mai_account_rates", rates.prepayment.mai_account_rates);
    if (rates.prepayment.revision.empty() ||
        (rates.prepayment.monthly_rates.empty() && rates.prepayment.mai_account_rates.empty()))
      throw std::runtime_error("missing prepayment revision or rates");
  }
  return rates;
}
service::S3Config storage_config() {
  const auto read_timeout = numeric("WORKER_S3_TIMEOUT_MS", 30000, {1000, 300000});
  return {s3_endpoint(),
          env("AWS_REGION", "us-east-1"),
          required("AWS_ACCESS_KEY_ID"),
          required("AWS_SECRET_ACCESS_KEY"),
          env("AWS_SESSION_TOKEN"),
          static_cast<long>(read_timeout),
          env("WORKER_FULL_READ") == "true"};
}
struct WriterSettings {
  const service::S3Config &storage;
  std::string bucket;
  bool timings;
  int64_t timeout;
  int64_t cap;
  std::string dsn;

  std::unique_ptr<service::AttemptWriter> open() const {
    if (!bucket.empty())
      return service::s3_writer(storage, bucket, cap / 4, timings);
    return std::make_unique<service::ResultStore>(dsn, timeout);
  }
};

} // namespace

int main() {
  std::signal(SIGINT, stop);
  std::signal(SIGTERM, stop);
  try {
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK)
      throw std::runtime_error("curl initialization failed");
    struct Cleanup {
      ~Cleanup() { curl_global_cleanup(); }
    } cleanup;

    const auto threads = numeric("WORKER_THREADS", 4, {1, 256});
    const auto slots = numeric("WORKER_MAX_ACTIVE", std::min<int64_t>(2, threads), {1, threads});
    const auto bytes =
        numeric("WORKER_MEMORY_BYTES", 256LL << 20, {slots * (16LL << 20), 1LL << 40});
    const auto rows = numeric("WORKER_BATCH_ROWS", 64, {1, 4096});
    const auto timeout = numeric("WORKER_DB_TIMEOUT_MS", 300000, {1000, 3600000});
    const auto ack_wait = numeric("WORKER_ACK_WAIT_MS", 60000, {3000, 3600000});
    const auto pause = numeric("WORKER_TEST_PAUSE_BEFORE_PUBLISH_MS", 0, {0, 60000});
    const auto engine = env("WORKER_ENGINE_VERSION", "v2.1");
    const auto io_report = env("WORKER_BASELINE_IO") == "true";
    const auto pin = env("WORKER_PIN_THREADS") == "true";
    const auto cpus = pin ? allowed_cpus() : std::vector<int>{};
    if (pin && static_cast<int64_t>(cpus.size()) < threads)
      throw std::runtime_error("WORKER_THREADS exceeds the allowed CPU set");
    const auto footer_cache = numeric("WORKER_FOOTER_CACHE_BYTES", 8LL << 20, {0, 1LL << 30});

    const auto rates = load_rates();
    if (footer_cache >= bytes)
      throw std::runtime_error("footer cache exhausts worker memory budget");
    const auto storage = storage_config();
    service::ParquetSource source(storage, footer_cache);
    const auto bucket = env("WORKER_RESULT_BUCKET");
    const bool native = !bucket.empty();
    const auto cap = (bytes - footer_cache) / slots;
    // Settings outlive the pipeline and all joined worker threads.
    const WriterSettings writer{storage, bucket, io_report,
                                timeout, cap,    native ? std::string{} : required("DB_DSN")};
    service::Pipeline pipeline(
        source, rates,
        {[&writer] { return writer.open(); }, cap, rows, discount_mode(), io_report});
    service::Broker broker({env("NATS_URL", "nats://nats:4222"),
                            env("NATS_STREAM", "CONTROL_PLANE"), env("NATS_PREFIX", "calc"),
                            env("NATS_CONSUMER", native ? "cashflow-s3-v1" : "cashflow-v3"),
                            ack_wait, env("WORKER_TEST_DROP_ACK") == "true", native});

    std::atomic<bool> failed{false};
    std::vector<std::jthread> workers;
    for (int i = 0, first_cpu = 0; i < slots; ++i) {
      const auto slot_threads = static_cast<int>(threads / slots + (i < threads % slots));
      workers.emplace_back([&, first_cpu, slot_threads] {
        try {
          if (pin)
            pin_slot(cpus, first_cpu, slot_threads);
          auto execute = [&](service::Task task, const service::ReportProgress &report) {
            return pipeline.run(std::move(task), stopping, slot_threads, report);
          };
          broker.consume(execute, engine, std::chrono::milliseconds(pause), stopping, [&] {
            if (io_report)
              std::osyncstream(std::clog) << "S3 totals requests=" << source.requests()
                                          << " bytes=" << source.bytes() << '\n';
          });
        } catch (const std::exception &error) {
          std::osyncstream(std::cerr) << error.what() << '\n';
          failed.store(true);
          stopping.store(true);
        }
      });
      first_cpu += slot_threads;
    }
    workers.clear();
    return failed.load() ? 1 : 0;
  } catch (const std::exception &error) {
    std::cerr << "cashflow-worker: " << error.what() << '\n';
    return 1;
  }
}
