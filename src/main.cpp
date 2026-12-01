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
#include "db/db.hpp"
#include "file_rate_source.hpp"
#include "parse/parse.hpp"
#include "rates.hpp"
#include "core/util.hpp"

namespace fs = std::filesystem;

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: " << argv[0] << " <run_id> <batch_id>\n";
        return 2;
    }

    long long runId = util::to_int(argv[1], "run_id");
    long long batchId = util::to_int(argv[2], "batch_id");

    const fs::path exeDir = fs::absolute(argv[0]).parent_path();

    // --- rates ---
    Rates rates;
    try {
        std::unique_ptr<RateSource> source =
            std::make_unique<JsonFileRateSource>(exeDir / "rates.json");
        rates = source->load();
    }
    catch (const std::exception& e) {
        std::cerr << "rates: " << e.what() << "\n";
        return 1;
    }

    // --- DB ---
    const char* envConn = std::getenv("PG_CONNINFO");
    const std::string conninfo = envConn ? envConn
        : "host=localhost port=5432 dbname=deal_db user=deal_user password=deal_pass";

    std::unique_ptr<Database> db;
    try {
        db = std::make_unique<Database>(conninfo);
    }
    catch (const std::exception& e) {
        std::cerr << "db connect: " << e.what() << "\n";
        return 1;
    }

    // --- stdin ---
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(std::cin, line)) {
        line = util::trim(line);
        if (!line.empty() && line[0] != '#')
            lines.push_back(line);
    }

    // --- обработка ---
    std::atomic<size_t> next{ 0 };
    std::atomic<long long> okCount{ 0 }, errCount{ 0 };

    auto work = [&]() {
        for (size_t i = next++; i < lines.size(); i = next++) {
            long long dealId = 0;
            try {
                DealIn d = parse_deal(util::split(lines[i], ';'));
                dealId = d.id;
                auto flows = calculate(d, rates);
                db->save_ok(d.id, runId, batchId, flows);
                ++okCount;
            }
            catch (const std::exception& e) {
                std::cerr << "deal " << dealId << ": " << e.what() << "\n";
                if (dealId != 0) {
                    try { db->save_error(dealId, runId, batchId); }
                    catch (...) { /* log only */ }
                }
                ++errCount;
            }
        }
        };

    unsigned threads = std::max(1u, std::thread::hardware_concurrency());
    std::vector<std::thread> pool;
    pool.reserve(threads);
    for (unsigned t = 0; t < threads; ++t)
        pool.emplace_back(work);
    for (auto& t : pool)
        t.join();

    std::cout << "ok=" << okCount << " error=" << errCount << "\n";
    return 0;
}