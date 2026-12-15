#pragma once
#include <algorithm>
#include <cstdint>
namespace cashflow {
class BlockBudget {
public:
  BlockBudget(int64_t rows, int64_t bytes, bool native = false)
      : limit_(native ? rows : std::min<int64_t>(128, rows)),
        next_(std::min<int64_t>(native ? 512 : 8, limit_)),
        flows_(native ? std::min<int64_t>(100000, bytes / 1536) : bytes / 1536) {}
  int64_t take(int64_t available) const { return std::min(next_, available); }
  int64_t flows() const { return flows_; }
  bool shrink(int64_t taken) {
    if (taken <= 1)
      return false;
    next_ = taken / 2;
    return true;
  }
  void observe(int64_t taken, int64_t emitted) {
    const auto target = std::min<int64_t>(flows_ / 2, 16384);
    next_ = std::clamp<int64_t>(target * taken / std::max<int64_t>(1, emitted), 1,
                                std::min(limit_, taken * 2));
  }

private:
  int64_t limit_, next_, flows_;
};
} // namespace cashflow
