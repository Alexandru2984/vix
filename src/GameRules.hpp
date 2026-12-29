#pragma once

// Closed vocabularies shared by the simulation, the protocol and persistence.
// Client input is only ever matched against these lists, never echoed.

#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <string_view>

namespace arena
{
  enum class GameMode
  {
    Rush,
    Crown,
    Teams
  };

  struct ModeInfo
  {
    GameMode mode;
    std::string_view id;
    // Always-listed room that runs this mode.
    std::string_view officialRoom;
  };

  inline constexpr std::array<ModeInfo, 3> gameModes{{
      {GameMode::Rush, "rush", "public"},
      {GameMode::Crown, "crown", "public-crown"},
      {GameMode::Teams, "teams", "public-teams"},
  }};

  [[nodiscard]] constexpr std::string_view modeId(GameMode mode)
  {
    return gameModes[static_cast<std::size_t>(mode)].id;
  }

  [[nodiscard]] constexpr std::optional<GameMode> modeFromId(std::string_view id)
  {
    for (const auto &info : gameModes)
    {
      if (info.id == id)
        return info.mode;
    }
    return std::nullopt;
  }

  [[nodiscard]] constexpr std::optional<GameMode> officialRoomMode(std::string_view room)
  {
    for (const auto &info : gameModes)
    {
      if (info.officialRoom == room)
        return info.mode;
    }
    return std::nullopt;
  }

  // Special rule for the weekend. They take turns in this order.
  enum class WeeklyEvent
  {
    Ice,
    Gold,
    Turbo
  };

  inline constexpr std::array<std::string_view, 3> weeklyEvents{"ice", "gold", "turbo"};

  [[nodiscard]] constexpr std::string_view eventId(WeeklyEvent event)
  {
    return weeklyEvents[static_cast<std::size_t>(event)];
  }

  [[nodiscard]] constexpr std::optional<WeeklyEvent> eventFromId(std::string_view id)
  {
    const auto it = std::find(weeklyEvents.begin(), weeklyEvents.end(), id);
    return it == weeklyEvents.end() ? std::nullopt : std::optional(static_cast<WeeklyEvent>(it - weeklyEvents.begin()));
  }

  // The current weekend's event, or the next one while no weekend is on.
  struct EventWindow
  {
    WeeklyEvent event;
    std::chrono::sys_days startsAt;
    std::chrono::sys_days endsAt;

    [[nodiscard]] constexpr bool active(std::chrono::system_clock::time_point now) const
    {
      return now >= startsAt && now < endsAt;
    }
  };

  // Saturday and Sunday, UTC.
  [[nodiscard]] constexpr EventWindow eventWindow(std::chrono::system_clock::time_point now)
  {
    using namespace std::chrono;
    const sys_days today = floor<days>(now);
    const sys_days start = weekday(today) == Sunday ? today - days(1) : today + (Saturday - weekday(today));
    const auto week = static_cast<std::size_t>(start.time_since_epoch().count() / 7);
    return {static_cast<WeeklyEvent>(week % weeklyEvents.size()), start, start + days(2)};
  }

  template <std::size_t N>
  [[nodiscard]] constexpr bool listContains(const std::array<std::string_view, N> &list, std::string_view value)
  {
    return std::find(list.begin(), list.end(), value) != list.end();
  }

  inline constexpr std::array<std::string_view, 8> playerSkins{
      "plain", "ring", "split", "stripes", "star", "bolt", "fox", "target"};

  inline constexpr std::array<std::string_view, 6> emotes{
      "hi", "gg", "nice", "oops", "help", "catch"};

  inline constexpr std::array<std::string_view, 10> playerColors{
      "#ff5a4e", "#ff9f1c", "#ffd93b", "#37d67a", "#19c9c0",
      "#4aa8ff", "#8f6bff", "#ff6ec7", "#f4f4f0", "#2a2140"};

  inline constexpr std::array<std::string_view, 2> teamColors{"#ff5a4e", "#4aa8ff"};
  inline constexpr std::array<std::string_view, 2> teamNames{"Team Coral", "Team Sky"};

  // What a bot prefers to do. Shown next to its name, so players can plan for it.
  enum class BotStyle
  {
    Collector,
    Thief,
    Guardian,
    Hunter
  };

  // Shares of a bot's decisions in percent; the rest is wandering.
  struct BotStyleInfo
  {
    std::string_view id;
    int orbs;
    int powerups;
    int zone;
    int rivals;
    // Crown mode only: how often it goes for the crown before anything else.
    int crown;
  };

  inline constexpr std::array<BotStyleInfo, 4> botStyles{{
      {"collector", 80, 14, 2, 0, 25},
      {"thief", 42, 10, 4, 40, 50},
      {"guardian", 38, 8, 50, 0, 45},
      {"hunter", 62, 24, 0, 8, 85},
  }};

  [[nodiscard]] constexpr const BotStyleInfo &styleInfo(BotStyle style)
  {
    return botStyles[static_cast<std::size_t>(style)];
  }

  // One bot of each style per room; the crown replaces the zone in its mode.
  [[nodiscard]] constexpr std::array<BotStyle, 3> botLineup(GameMode mode)
  {
    return {BotStyle::Collector, BotStyle::Thief, mode == GameMode::Crown ? BotStyle::Hunter : BotStyle::Guardian};
  }

  struct BotLevel
  {
    // Fraction of a player's speed.
    double pace;
    // Scales the pause between two decisions.
    double patience;
    // Chance in percent that it goes for a random ball instead of the best one.
    int mistakes;
    // Chances in percent per tick, once a rival is in reach.
    int attack;
    int shield;
  };

  inline constexpr std::array<BotLevel, 3> botLevels{{
      {0.70, 1.9, 60, 1, 0},
      {0.93, 1.0, 12, 4, 2},
      {1.00, 0.55, 0, 9, 8},
  }};
  inline constexpr int normalBotLevel{1};

  // One step towards the best human, and only when somebody is clearly ahead.
  [[nodiscard]] constexpr int adaptedBotLevel(int level, int bestHuman, int bestBot)
  {
    const auto clearlyAhead = [](int a, int b)
    { return a > b + b / 2 + 20; };
    const int change = clearlyAhead(bestHuman, bestBot) ? 1 : clearlyAhead(bestBot, bestHuman) ? -1 : 0;
    return std::clamp(level + change, 0, static_cast<int>(botLevels.size()) - 1);
  }

  inline constexpr std::array<std::string_view, 20> botNames{
      "Bolt", "Pixel", "Turbo", "Domino", "Comet", "Waffle", "Ziggy", "Moxie", "Rocket", "Biscuit",
      "Jinx", "Tango", "Nacho", "Echo", "Pogo", "Dizzy", "Mango", "Sprocket", "Widget", "Fidget"};
}
