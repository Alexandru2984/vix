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

  inline int jsonInt(const nlohmann::json &object, const char *key)
  {
    if (!object.contains(key) || !object.at(key).is_number_integer())
    {
      return 0;
    }
    return object.at(key).get<int>();
  }

  inline nlohmann::json collectionDelta(const nlohmann::json &current, const nlohmann::json &previous)
  {
    std::unordered_map<std::string, nlohmann::json> previousById;
    if (previous.is_array())
    {
      for (const auto &item : previous)
      {
        if (item.contains("id") && item["id"].is_string())
        {
          previousById[item["id"].get<std::string>()] = item;
        }
      }
    }

    nlohmann::json upserts = nlohmann::json::array();
    std::unordered_map<std::string, bool> currentIds;
    if (current.is_array())
    {
      for (const auto &item : current)
      {
        if (!item.contains("id") || !item["id"].is_string())
        {
          continue;
        }
        const std::string id = item["id"].get<std::string>();
        currentIds[id] = true;
        const auto previousIt = previousById.find(id);
        if (previousIt == previousById.end() || previousIt->second != item)
        {
          upserts.push_back(item);
        }
      }
    }

    nlohmann::json removed = nlohmann::json::array();
    for (const auto &[id, _] : previousById)
    {
      if (!currentIds.contains(id))
      {
        removed.push_back(id);
      }
    }

    return {{"upserts", upserts}, {"removed", removed}};
  }
}
