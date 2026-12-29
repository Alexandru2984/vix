#pragma once

// Helpers shared by the GameServer translation units. Not part of its API.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

namespace arena::detail
{
  inline bool jsonBool(const nlohmann::json &j, const char *key)
  {
    return j.contains(key) && j.at(key).is_boolean() && j.at(key).get<bool>();
  }

  template <typename Clock>
  std::int64_t remainingMs(std::chrono::time_point<Clock> until, std::chrono::time_point<Clock> now)
  {
    return std::max<std::int64_t>(
        0,
        std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count());
  }

  inline bool equalsIgnoreAsciiCase(std::string_view a, std::string_view b)
  {
    const auto lower = [](char c)
    { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y)
                                              { return lower(x) == lower(y); });
  }

  // Cuts valid UTF-8 to at most maxBytes without splitting a code point.
  inline std::string truncateUtf8(const std::string &text, std::size_t maxBytes)
  {
    std::size_t end = std::min(text.size(), maxBytes);
    while (end > 0 && end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
    {
      --end;
    }
    return text.substr(0, end);
  }

  inline double distanceSq(double ax, double ay, double bx, double by)
  {
    const double dx = ax - bx;
    const double dy = ay - by;
    return dx * dx + dy * dy;
  }

  inline std::uint64_t percentile(std::vector<std::uint64_t> values, double p)
  {
    if (values.empty())
    {
      return 0;
    }
    std::sort(values.begin(), values.end());
    const auto index = static_cast<std::size_t>(std::ceil((p / 100.0) * static_cast<double>(values.size())) - 1.0);
    return values[std::min(index, values.size() - 1)];
  }

  inline void appendMetric(std::ostringstream &out, const char *name, const char *help, const char *type, std::uint64_t value)
  {
    out << "# HELP " << name << ' ' << help << '\n';
    out << "# TYPE " << name << ' ' << type << '\n';
    out << name << ' ' << value << '\n';
  }

  inline bool jsonArrayContainsString(const nlohmann::json &array, std::string_view value)
  {
    if (!array.is_array())
    {
      return false;
    }
    return std::any_of(array.begin(), array.end(), [&](const nlohmann::json &item)
                       { return item.is_string() && item.get<std::string>() == value; });
  }

  inline std::uint64_t jsonUInt(const nlohmann::json &object, const char *key)
  {
    if (!object.contains(key))
    {
      return 0;
    }
    const auto &value = object.at(key);
    if (value.is_number_unsigned())
    {
      return value.get<std::uint64_t>();
    }
    if (value.is_number_integer())
    {
      const auto signedValue = value.get<std::int64_t>();
      return signedValue > 0 ? static_cast<std::uint64_t>(signedValue) : 0;
    }
    return 0;
  }

  inline std::string jsonString(const nlohmann::json &object, const char *key)
  {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>() : std::string{};
  }

  inline int jsonInt(const nlohmann::json &object, const char *key)
  {
    if (!object.contains(key) || !object.at(key).is_number_integer())
    {
      return 0;
    }
    return object.at(key).get<int>();
  }

  // Entities use string ids, events use numeric ids; both key a delta.
  inline std::string idKey(const nlohmann::json &item)
  {
    const auto it = item.find("id");
    if (it == item.end())
    {
      return {};
    }
    return it->is_string() ? it->get<std::string>() : it->is_number_unsigned() ? std::to_string(it->get<std::uint64_t>()) : std::string{};
  }

  struct CollectionDelta
  {
    nlohmann::json upserts = nlohmann::json::array();
    nlohmann::json removed = nlohmann::json::array();
  };

  // Compares two snapshots' arrays by id without copying unchanged entities.
  inline CollectionDelta collectionDelta(const nlohmann::json &current, const nlohmann::json &previous, const char *key)
  {
    static const nlohmann::json none = nlohmann::json::array();
    const auto list = [&](const nlohmann::json &snapshot) -> const nlohmann::json &
    {
      const auto it = snapshot.find(key);
      return it != snapshot.end() && it->is_array() ? *it : none;
    };

    std::unordered_map<std::string, const nlohmann::json *> remaining;
    for (const auto &item : list(previous))
    {
      if (std::string id = idKey(item); !id.empty())
      {
        remaining.emplace(std::move(id), &item);
      }
    }

    CollectionDelta delta;
    for (const auto &item : list(current))
    {
      const std::string id = idKey(item);
      if (id.empty())
      {
        continue;
      }
      const auto known = remaining.find(id);
      if (known == remaining.end() || *known->second != item)
      {
        delta.upserts.push_back(item);
      }
      if (known != remaining.end())
      {
        remaining.erase(known);
      }
    }
    for (const auto &[_, item] : remaining)
    {
      delta.removed.push_back(item->at("id"));
    }
    return delta;
  }
}
