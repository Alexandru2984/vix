#include "Protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <utility>

#include "Utils.hpp"

namespace arena
{
  double roundCoordinate(double value)
  {
    return std::round(value * 10.0) / 10.0;
  }

  nlohmann::json playerToJson(const Player &player)
  {
    const auto now = std::chrono::steady_clock::now();
    // Timers that are not running are omitted: they are the common case and
    // every client reads a missing timer as zero.
    const auto addTimer = [now](nlohmann::json &target, const char *key, std::chrono::steady_clock::time_point until)
    {
      if (const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(until - now).count(); ms > 0)
      {
        target[key] = ms;
      }
    };

    nlohmann::json abilities = nlohmann::json::object();
    addTimer(abilities, "dashCooldownMs", player.dashReadyAt);
    addTimer(abilities, "shieldMs", player.shieldUntil);
    addTimer(abilities, "shieldCooldownMs", player.shieldReadyAt);
    addTimer(abilities, "magnetMs", player.magnetUntil);
    addTimer(abilities, "magnetCooldownMs", player.magnetReadyAt);

    nlohmann::json json = {
        {"id", player.id},
        {"name", player.name},
        {"x", roundCoordinate(player.x)},
        {"y", roundCoordinate(player.y)},
        {"color", player.color},
        {"skin", player.skin},
        {"bot", player.bot},
        {"score", player.score},
        {"inputSeq", player.input.seq},
        {"quest", {
                      {"name", "Orb Run"},
                      {"progress", player.orbQuestProgress},
                      {"goal", 3},
                      {"reward", 20},
                  }},
        {"abilities", std::move(abilities)}};
    addTimer(json, "boostMs", player.speedBoostUntil);
    addTimer(json, "doubleMs", player.doubleUntil);
    addTimer(json, "slowMs", player.slowedUntil);
    if (player.bot)
    {
      json["style"] = styleInfo(player.botStyle).id;
    }
    if (player.vx != 0.0 || player.vy != 0.0)
    {
      json["vx"] = roundCoordinate(player.vx);
      json["vy"] = roundCoordinate(player.vy);
    }
    if (player.team >= 0)
    {
      json["team"] = player.team;
    }
    if (player.combo > 1 && now < player.comboUntil)
    {
      json["combo"] = player.combo;
    }
    return json;
  }

  nlohmann::json errorMessage(const std::string &message)
  {
    return {
        {"type", "error"},
        {"protocolVersion", protocolVersion},
        {"serverTimeMs", unixTimeMs()},
        {"message", message}};
  }

  nlohmann::json worldSummary(const World &world)
  {
    return world.toJson();
  }
}
