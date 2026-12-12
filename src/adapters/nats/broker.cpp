#include "cashflow/adapters/nats/broker.hpp"
#include "cashflow/adapters/nats/task_contract.hpp"
#include <nats/nats.h>
#include <nlohmann/json.hpp>
#include <condition_variable>
#include <iostream>
#include <syncstream>
#include <thread>

namespace service {
using namespace std::chrono_literals;
namespace {
void nats_check(natsStatus status, std::string_view action) {
  if (status != NATS_OK)
    throw std::runtime_error(std::string(action) + ": " + natsStatus_GetText(status));
}

class Progress {
public:
  Progress(natsMsg *msg, int64_t ack_wait_ms) {
    thread_ = std::jthread([this, msg, interval = std::chrono::milliseconds(ack_wait_ms / 3)] {
      std::unique_lock lock(mutex_);
      while (!wake_.wait_for(lock, interval, [this] { return done_; }))
        natsMsg_InProgress(msg, nullptr);
    });
  }

  ~Progress() {
    {
      std::lock_guard lock(mutex_);
      done_ = true;
    }
    wake_.notify_one();
  }

private:
  std::mutex mutex_;
  std::condition_variable wake_;
  bool done_ = false;
  std::jthread thread_;
};

std::string extract_task_id(std::string_view body) {
  const auto value = nlohmann::json::parse(body, nullptr, false);
  if (!value.is_object())
    return {};
  const auto found = value.find("task_id");
  if (found == value.end() || !found->is_string())
    return {};
  auto id = found->get<std::string>();
  try {
    service::uuid_bytes(id);
    return id;
  } catch (const InputError &) {
    return {};
  }
}

} // namespace
class Broker::Impl {
public:
  explicit Impl(BrokerConfig config_in)
      : legacy_(config_in.legacy), drop_ack_(config_in.drop_ack), protobuf_(config_in.protobuf),
        stream_(std::move(config_in.stream)),
        subject_(config_in.prefix + (legacy_     ? ".cashflow.tasks"
                                     : protobuf_ ? ".cashflow.v3.tasks"
                                                 : ".cashflow.v2.tasks")),
        events_(config_in.prefix + (legacy_     ? ".cashflow.events"
                                    : protobuf_ ? ".cashflow.v3.events"
                                                : ".cashflow.v2.events")),
        consumer_(std::move(config_in.consumer)), ack_wait_ms_(config_in.ack_wait_ms) {
    if (legacy_ && protobuf_)
      throw std::invalid_argument("legacy and protobuf are mutually exclusive");
    natsOptions *connection_options = nullptr;
    nats_check(natsOptions_Create(&connection_options), "NATS connection options");
    const std::unique_ptr<natsOptions, decltype(&natsOptions_Destroy)> options(connection_options,
                                                                               natsOptions_Destroy);
    nats_check(natsOptions_SetURL(connection_options, config_in.url.c_str()), "NATS URL");
    nats_check(natsOptions_SetMaxReconnect(connection_options, -1), "NATS reconnect option");
    natsConnection *connection = nullptr;
    nats_check(natsConnection_Connect(&connection, connection_options), "NATS connect");
    connection_.reset(connection);
    jsCtx *js = nullptr;
    nats_check(natsConnection_JetStream(&js, connection, nullptr), "NATS JetStream");
    js_.reset(js);

    jsConsumerConfig config;
    nats_check(jsConsumerConfig_Init(&config), "NATS consumer config");
    config.Durable = consumer_.c_str();
    config.FilterSubject = subject_.c_str();
    config.AckPolicy = js_AckExplicit;
    config.AckWait = ack_wait_ms_ * 1000000;
    config.MaxDeliver = -1;
    jsConsumerInfo *info = nullptr;
    jsErrCode error{};
    nats_check(js_AddConsumer(&info, js, stream_.c_str(), &config, nullptr, &error),
               "NATS durable consumer");
    jsConsumerInfo_Destroy(info);
  }

  void consume(const ExecuteTask &execute, std::string_view engine_version,
               std::chrono::milliseconds pause, const std::atomic<bool> &stopping,
               const std::function<void()> &after_message) {
    jsSubOptions options;
    nats_check(jsSubOptions_Init(&options), "initialize pull subscription");
    options.Stream = stream_.c_str();
    options.Consumer = consumer_.c_str();
    natsSubscription *sub = nullptr;
    jsErrCode error{};
    nats_check(js_PullSubscribe(&sub, js_.get(), subject_.c_str(), consumer_.c_str(), nullptr,
                                &options, &error),
               "bind durable consumer");
    const std::unique_ptr<natsSubscription, decltype(&natsSubscription_Destroy)> subscription(
        sub, natsSubscription_Destroy);
    while (!stopping.load()) {
      natsMsgList messages{};
      const auto status = natsSubscription_Fetch(&messages, sub, 1, 750, &error);
      struct Free {
        natsMsgList *list;
        ~Free() { natsMsgList_Destroy(list); }
      } cleanup{&messages};
      if (status == NATS_TIMEOUT || status == NATS_NOT_FOUND)
        continue;
      if (status != NATS_OK) {
        if (!stopping.load())
          std::this_thread::sleep_for(250ms);
        continue;
      }
      if (!messages.Count)
        continue;
      auto *msg = messages.Msgs[0];
      if (stopping.load()) {
        natsMsg_Nak(msg, nullptr);
        break;
      }
      handle(msg, execute, engine_version, pause);
      if (after_message)
        after_message();
    }
  }

private:
  void publish(std::string_view event) {
    jsPubAck *ack = nullptr;
    jsErrCode error{};
    const auto status = js_Publish(&ack, js_.get(), events_.c_str(), event.data(),
                                   static_cast<int>(event.size()), nullptr, &error);
    const std::unique_ptr<jsPubAck, decltype(&jsPubAck_Destroy)> guard(ack, jsPubAck_Destroy);
    nats_check(status, "publish acknowledged result");
  }

  void handle(natsMsg *msg, const ExecuteTask &execute, std::string_view engine_version,
              std::chrono::milliseconds pause) {
    std::string_view body(natsMsg_GetData(msg), natsMsg_GetDataLength(msg));
    std::string task_id;
    try {
      auto progress = std::make_unique<Progress>(msg, ack_wait_ms_);
      auto result = [&](std::string_view code = {}, std::string_view message = {}) {
        return protobuf_ ? proto_event(task_id, code, message)
                         : service::task_event(task_id, code, message, legacy_);
      };
      std::string event;
      try {
        auto task = protobuf_ ? parse_proto_task(body, engine_version, task_id)
                              : service::parse_task(body, engine_version, legacy_);
        task_id = task.task_id;
        auto next = std::chrono::steady_clock::now();
        auto report = [&](int64_t completed) {
          const auto now = std::chrono::steady_clock::now();
          if (legacy_ || (completed != task.deal_count && now < next))
            return;
          if (protobuf_)
            publish(proto_progress(task_id, completed));
          else
            publish(nlohmann::json{{"contract_version", 2},
                                   {"task_id", task_id},
                                   {"status", "progress"},
                                   {"processed_deals", completed}}
                        .dump());
          next = now + 1s;
        };
        report(0);
        const bool wrote = execute(std::move(task), report);
        if (wrote && pause > 0ms)
          std::this_thread::sleep_for(pause);
        event = result();
      } catch (const service::BlockTooLarge &error) {
        event = result("deal_too_large", error.what());
      } catch (const InputError &error) {
        if (!protobuf_ && task_id.empty())
          task_id = extract_task_id(body);
        if (task_id.empty()) {
          progress.reset();
          natsMsg_Term(msg, nullptr);
          return;
        }
        event = result("invalid_input", error.what());
      }
      publish(event);
      progress.reset();
      if (drop_ack_) {
        jsMsgMetaData *metadata = nullptr;
        nats_check(natsMsg_GetMetaData(&metadata, msg), "delivery count");
        const auto first = metadata->NumDelivered == 1;
        jsMsgMetaData_Destroy(metadata);
        if (first) {
          std::osyncstream(std::clog) << "test dropped task ACK " << task_id << '\n';
          return;
        }
        std::osyncstream(std::clog) << "test redelivered task " << task_id << '\n';
      }
      jsErrCode error{};
      nats_check(natsMsg_AckSync(msg, nullptr, &error), "ack committed task");
    } catch (const std::exception &error) {
      std::osyncstream(std::cerr) << "task " << task_id << ": " << error.what() << '\n';
      natsMsg_NakWithDelay(msg, 1500, nullptr);
    }
  }

  const bool legacy_, drop_ack_, protobuf_;
  std::string stream_;
  std::string subject_;
  std::string events_;
  std::string consumer_;
  int64_t ack_wait_ms_;
  std::unique_ptr<natsConnection, decltype(&natsConnection_Destroy)> connection_{
      nullptr, natsConnection_Destroy};
  std::unique_ptr<jsCtx, decltype(&jsCtx_Destroy)> js_{nullptr, jsCtx_Destroy};
};

Broker::Broker(BrokerConfig config) : impl_(std::make_unique<Impl>(std::move(config))) {}
Broker::~Broker() = default;
void Broker::consume(const ExecuteTask &execute, std::string_view engine_version,
                     std::chrono::milliseconds pause, const std::atomic<bool> &stopping,
                     const std::function<void()> &after_message) {
  impl_->consume(execute, engine_version, pause, stopping, after_message);
}
} // namespace service
