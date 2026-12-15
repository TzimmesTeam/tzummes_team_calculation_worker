#pragma once
#include "cashflow/adapters/s3/parquet_source.hpp"

namespace service {
std::string upload_object(const S3Config &, const std::string &, std::string_view);
std::unique_ptr<AttemptWriter> s3_writer(S3Config, std::string, int64_t, bool timings = false);
} // namespace service
