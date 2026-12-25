#pragma once
#include "pv/domain/discount_mode.hpp"

#include <arrow/result.h>
#include <arrow/type_fwd.h>

#include <cstdint>
#include <memory>

namespace pv {

class PreparedCurves;

// Curve columns: bucket_id (int32), tenor_years (float32), scenario_code
// (utf8), and df (float64, stored at 100 times the discount factor).
arrow::Result<std::shared_ptr<const PreparedCurves>> LoadCurves(const arrow::Table &table);

// Output contains the input cashflow columns plus scenario_code and pv_amount.
// A row is emitted per flow and scenario, in scenario-major order.
arrow::Result<std::shared_ptr<arrow::RecordBatch>>
Discount(const arrow::RecordBatch &cashflows, const PreparedCurves &curves,
         std::int32_t report_date_days, DiscountMode mode = DiscountMode::kAuto,
         arrow::MemoryPool *pool = arrow::default_memory_pool());

bool HasSimd();

} // namespace pv
