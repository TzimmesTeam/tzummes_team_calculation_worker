#include "db.hpp"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <stdexcept>

#include <pqxx/pqxx>

using namespace std::chrono;

namespace {

    std::string iso_date(Day d) {
        year_month_day ymd{ d };
        char buf[16];
        std::snprintf(buf, sizeof buf, "%04d-%02u-%02u",
            int(ymd.year()),
            unsigned(ymd.month()),
            unsigned(ymd.day()));
        return buf;
    }

    std::string pg_bigint_array(const std::vector<long long>& v) {
        std::string s = "{";
        for (size_t i = 0; i < v.size(); ++i) {
            if (i) s += ',';
            s += std::to_string(v[i]);
        }
        s += '}';
        return s;
    }

} // namespace

struct Database::Impl {
    pqxx::connection conn;
    std::mutex mtx;

    explicit Impl(const std::string& ci) : conn(ci) {}
};

Database::Database(const std::string& ci) : p_(std::make_unique<Impl>(ci)) {}
Database::~Database() = default;

void Database::save_ok(long long dealId,
    long long runId,
    long long batchId,
    const std::vector<Flow>& flows) {
    std::lock_guard<std::mutex> lk(p_->mtx);
    pqxx::work tx(p_->conn);

    std::vector<long long> flowIds;
    flowIds.reserve(flows.size());

    for (const Flow& f : flows) {
        auto row = tx.exec_params1(
            "INSERT INTO flow (date, type, amount, balance_after, days) "
            "VALUES ($1, $2, $3, $4, $5) RETURNING id",
            iso_date(f.date), f.type, f.amount, f.balance_after, f.days);
        flowIds.push_back(row[0].as<long long>());
    }

    tx.exec_params(
        "INSERT INTO deal (id, run_id, batch_id, flow_ids, status) "
        "VALUES ($1, $2, $3, $4::bigint[], $5) "
        "ON CONFLICT (id) DO UPDATE SET "
        "  run_id   = EXCLUDED.run_id, "
        "  batch_id = EXCLUDED.batch_id, "
        "  flow_ids = EXCLUDED.flow_ids, "
        "  status   = EXCLUDED.status",
        dealId, runId, batchId, pg_bigint_array(flowIds), "ok");

    tx.commit();
}

void Database::save_error(long long dealId, long long runId, long long batchId) {
    std::lock_guard<std::mutex> lk(p_->mtx);
    pqxx::work tx(p_->conn);

    tx.exec_params(
        "INSERT INTO deal (id, run_id, batch_id, flow_ids, status) "
        "VALUES ($1, $2, $3, '{}'::bigint[], 'error') "
        "ON CONFLICT (id) DO UPDATE SET "
        "  run_id   = EXCLUDED.run_id, "
        "  batch_id = EXCLUDED.batch_id, "
        "  flow_ids = '{}'::bigint[], "
        "  status   = 'error'",
        dealId, runId, batchId);

    tx.commit();
}