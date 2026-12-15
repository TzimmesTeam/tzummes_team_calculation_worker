#pragma once
#include "cashflow/application/process_batch.hpp"
#include <chrono>
#include <memory>
namespace service {
struct BrokerConfig {
  std::string url, stream, prefix, consumer;
  int64_t ack_wait_ms;
  bool drop_ack;
  bool native = false;
};
class Broker {
public:
  explicit Broker(BrokerConfig);
  ~Broker();
  void consume(const ExecuteTask &execute, std::string_view engine_version,
               std::chrono::milliseconds pause, const std::atomic<bool> &stopping,
               const std::function<void()> &after_message);

private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};
} // namespace service
