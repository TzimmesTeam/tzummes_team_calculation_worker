#pragma once

#include <memory>
#include <string>
#include <vector>

#include "calc.hpp"

class Database {
public:
    explicit Database(const std::string& conninfo);
    ~Database();

    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    void save_ok(long long dealId,
        long long runId,
        long long batchId,
        const std::vector<Flow>& flows);

    void save_error(long long dealId, long long runId, long long batchId);

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};