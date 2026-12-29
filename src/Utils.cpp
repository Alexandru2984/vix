#include "Utils.hpp"

#include <algorithm>
#include <array>
#include <arpa/inet.h>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace arena
{
  std::string isoTimestampUtc(std::chrono::system_clock::time_point time)
  {
    const std::time_t now = std::chrono::system_clock::to_time_t(time);
    std::tm tm{};
    gmtime_r(&now, &tm);

    std::ostringstream out;
    out << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return out.str();
  }

  std::int64_t unixTimeMs()
  {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
  }

  std::int64_t uptimeSeconds(std::chrono::steady_clock::time_point startedAt)
  {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now() - startedAt)
        .count();
  }

  std::string makePlayerId(std::uint64_t n)
  {
    return "p-" + std::to_string(n);
  }

  std::string makeGuestName(std::uint64_t n)
  {
    return "Guest " + std::to_string(1000 + (n % 9000));
  }

  std::string clientAddressKey(const std::string &address)
  {
    std::array<unsigned char, 16> bytes{};
    if (inet_pton(AF_INET6, address.c_str(), bytes.data()) != 1)
    {
      return address;
    }

    std::array<char, INET6_ADDRSTRLEN> text{};
    const bool mapped = std::all_of(bytes.begin(), bytes.begin() + 10, [](unsigned char b)
                                    { return b == 0; }) &&
                        bytes[10] == 0xFF && bytes[11] == 0xFF;
    if (mapped)
    {
      return inet_ntop(AF_INET, bytes.data() + 12, text.data(), text.size()) ? text.data() : address;
    }
    std::fill(bytes.begin() + 8, bytes.end(), static_cast<unsigned char>(0));
    return inet_ntop(AF_INET6, bytes.data(), text.data(), text.size()) ? std::string(text.data()) + "/64" : address;
  }
}
