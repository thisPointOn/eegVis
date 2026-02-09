#include "udp_receiver.h"
#include <chrono>
#include <cstring>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "Ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using json = nlohmann::json;

namespace {
int create_socket(uint16_t port) {
#ifdef _WIN32
  WSADATA wsaData;
  WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif
  int fd = static_cast<int>(::socket(AF_INET, SOCK_DGRAM, 0));
  if (fd < 0) {
    perror("socket");
    return -1;
  }
  sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
    perror("bind");
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
    return -1;
  }
  return fd;
}

void close_socket(int fd) {
#ifdef _WIN32
  closesocket(fd);
  WSACleanup();
#else
  close(fd);
#endif
}
} // namespace

UdpReceiver::UdpReceiver(const UdpConfig &cfg, RingBuffer &buffer)
    : cfg_(cfg), buffer_(buffer) {}

UdpReceiver::~UdpReceiver() { stop(); }

void UdpReceiver::start() {
  if (running_.exchange(true)) return;
  thread_ = std::thread(&UdpReceiver::run, this);
}

void UdpReceiver::stop() {
  if (!running_.exchange(false)) return;
  if (thread_.joinable()) thread_.join();
}

void UdpReceiver::run() {
  int fd = create_socket(cfg_.port);
  if (fd < 0) {
    std::cerr << "Failed to create UDP socket on port " << cfg_.port << "\n";
    running_ = false;
    return;
  }

  std::vector<char> buf(32 * 1024);
  size_t epoch_count = 0;
  while (running_) {
    sockaddr_in src {};
    socklen_t slen = sizeof(src);
    ssize_t n =
        recvfrom(fd, buf.data(), static_cast<int>(buf.size()), 0,
                 reinterpret_cast<sockaddr *>(&src), &slen);
    if (n <= 0) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
      continue;
    }
    try {
      auto j = json::parse(buf.data(), buf.data() + n);
      if (!j.contains("data")) continue;
      // Epoch data is [channels][samples]. Compute per-channel mean sample as a placeholder.
      const auto &data = j["data"];
      std::vector<float> frame;
      for (const auto &channel : data) {
        float sum = 0.0f;
        size_t count = 0;
        for (const auto &s : channel) {
          sum += s.get<float>();
          ++count;
        }
        frame.push_back(count ? sum / static_cast<float>(count) : 0.0f);
      }
      buffer_.push(frame);
      if (++epoch_count % 50 == 0) {
        std::cout << "Received epochs: " << epoch_count
                  << " | frame[0..1]: "
                  << (frame.empty() ? 0.0f : frame[0]) << ", "
                  << (frame.size() > 1 ? frame[1] : 0.0f) << std::endl;
      }
    } catch (const std::exception &e) {
      std::cerr << "Failed to parse epoch: " << e.what() << "\n";
    }
  }

  close_socket(fd);
}
