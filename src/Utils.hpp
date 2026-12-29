#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace arena
{
  [[nodiscard]] std::string isoTimestampUtc(std::chrono::system_clock::time_point time = std::chrono::system_clock::now());
  [[nodiscard]] std::int64_t unixTimeMs();
  [[nodiscard]] std::int64_t uptimeSeconds(std::chrono::steady_clock::time_point startedAt);
  [[nodiscard]] std::string makePlayerId(std::uint64_t n);
  [[nodiscard]] std::string makeGuestName(std::uint64_t n);

  // Identity used for per-client budgets. A single IPv6 subscriber normally
  // controls a whole /64, so individual IPv6 addresses are not distinct clients.
  [[nodiscard]] std::string clientAddressKey(const std::string &address);
}
