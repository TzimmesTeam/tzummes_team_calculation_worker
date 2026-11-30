#include <algorithm>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "calc.hpp"
#include "file_rate_source.hpp"
#include "io/output.hpp"
#include "parse/parse.hpp"
#include "rates.hpp"
#include "core/util.hpp"

namespace fs = std::filesystem;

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
    catch (const std::exception&) {
        return 1;
    }

    fs::create_directories(outDir);

    std::vector<std::string> lines;
    std::string line;
    while (std::getline(std::cin, line)) {
        line = util::trim(line);
        if (!line.empty() && line[0] != '#')
            lines.push_back(line);
    }

    std::atomic<size_t> next{ 0 };
    auto work = [&]() {
        for (size_t i = next++; i < lines.size(); i = next++) {
            try {
                DealIn d = parse_deal(util::split(lines[i], ';'));
                auto flows = calculate(d, rates);
                if (!flows.empty())
                    write_ok(outDir / ("deal_" + std::to_string(d.id) + ".json"),
                        d.id, flows);
            }
            catch (const std::exception&) {
            }
        }
        };

    unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back(work);
    for (auto& t : pool)
        t.join();

    return 0;
}