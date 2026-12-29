#pragma once

// Closed vocabularies shared by the simulation, the protocol and persistence.
// Client input is only ever matched against these lists, never echoed.

#include <algorithm>
#include <array>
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

  inline constexpr std::array<std::string_view, 20> botNames{
      "Bolt", "Pixel", "Turbo", "Domino", "Comet", "Waffle", "Ziggy", "Moxie", "Rocket", "Biscuit",
      "Jinx", "Tango", "Nacho", "Echo", "Pogo", "Dizzy", "Mango", "Sprocket", "Widget", "Fidget"};
}
