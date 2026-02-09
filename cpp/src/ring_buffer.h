// Simple lock-free-ish single-producer/single-consumer ring buffer for EEG samples.
#pragma once

#include <atomic>
#include <vector>

class RingBuffer {
public:
  RingBuffer(size_t channels, size_t capacity)
      : channels_(channels), capacity_(capacity),
        data_(channels * capacity, 0.0f), write_index_(0) {}

  // Push one frame of channel-major samples (size == channels).
  void push(const std::vector<float> &frame) {
    if (frame.size() != channels_) return;
    const size_t idx = write_index_.fetch_add(1, std::memory_order_relaxed);
    const size_t slot = idx % capacity_;
    for (size_t ch = 0; ch < channels_; ++ch) {
      data_[ch * capacity_ + slot] = frame[ch];
    }
  }

  // Copy latest N samples per channel into out (shape channels x n).
  void latest(size_t n, std::vector<float> &out) const {
    if (n > capacity_) n = capacity_;
    out.assign(channels_ * n, 0.0f);
    const size_t end = write_index_.load(std::memory_order_relaxed);
    for (size_t i = 0; i < n; ++i) {
      size_t src = (end + capacity_ - n + i) % capacity_;
      for (size_t ch = 0; ch < channels_; ++ch) {
        out[ch * n + i] = data_[ch * capacity_ + src];
      }
    }
  }

  size_t write_count() const { return write_index_.load(std::memory_order_relaxed); }
  size_t channels() const { return channels_; }
  size_t capacity() const { return capacity_; }

private:
  size_t channels_;
  size_t capacity_;
  std::vector<float> data_;
  std::atomic<size_t> write_index_;
};
