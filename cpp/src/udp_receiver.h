#pragma once

#include "ring_buffer.h"
#include <atomic>
#include <functional>
#include <thread>
#include <string>

struct UdpConfig {
  std::string host = "0.0.0.0";
  uint16_t port = 9001;
};

// Minimal UDP listener that parses JSON epochs and pushes channel averages into a ring buffer.
class UdpReceiver {
public:
  using OnEpoch = std::function<void(const std::string &)>;

  UdpReceiver(const UdpConfig &cfg, RingBuffer &buffer);
  ~UdpReceiver();

  void start();
  void stop();

private:
  void run();

  UdpConfig cfg_;
  RingBuffer &buffer_;
  std::thread thread_;
  std::atomic<bool> running_{false};
};
