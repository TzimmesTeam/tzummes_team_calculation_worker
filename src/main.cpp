#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "calc.hpp"
#include "core/util.hpp"
#include "file_rate_source.hpp"
#include "io/output.hpp"
#include "parse/parse.hpp"
#include "rates.hpp"

namespace fs = std::filesystem;

namespace {

    unsigned resolve_threads() {
        if (const char* env = std::getenv("CALC_THREADS")) {
            char* end = nullptr;
            long v = std::strtol(env, &end, 10);
            if (end != env && v > 0 && v <= 4096)
                return static_cast<unsigned>(v);
        }
        return std::max(1u, std::thread::hardware_concurrency());
    }

} // namespace

int main(int argc, char** argv) {
    if (argc > 2)
        return 2;

    const fs::path exeDir = fs::absolute(argv[0]).parent_path();
    const fs::path outDir = argc == 2 ? fs::path(argv[1]) : exeDir / "result";

    Rates rates;
    try {
        std::unique_ptr<RateSource> source =
            std::make_unique<JsonFileRateSource>(exeDir / "rates.json");
        rates = source->load();
    }
    catch (const std::exception& e) {
        std::cerr << "load rates: " << e.what() << "\n";
        return 1;
    }

    std::error_code ec;
    fs::create_directories(outDir, ec);

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(std::cin, line)) {
        line = util::trim(line);
        if (!line.empty() && line[0] != '#')
            lines.push_back(line);
    }

    std::atomic<size_t> next{ 0 };
    auto work = [&] {
        for (size_t i = next++; i < lines.size(); i = next++) {
            const fs::path target = outDir / "result.json";
            long long id = -1;
            try {
                DealIn d = parse_deal(util::split(lines[i], ';'));
                id = d.id;
                auto flows = calculate(d, rates);
                if (flows.empty()) {
                    write_err(target, id, "no flows produced");
                }
                else {
                    write_ok(target, id, flows);
                }
            }
            catch (const std::exception& e) {
                write_err(target, id,
                    "line " + std::to_string(i + 1) + ": " + e.what());
            }
            catch (...) {
                write_err(target, id,
                    "line " + std::to_string(i + 1) + ": unknown exception");
            }
        }
        };

    const unsigned threads = resolve_threads();
    std::vector<std::thread> pool;
    pool.reserve(threads);
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back(work);
    for (auto& t : pool)
        t.join();

    return 0;
}