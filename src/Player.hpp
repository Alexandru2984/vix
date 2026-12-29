#pragma once

#include <chrono>
#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "GameRules.hpp"

namespace arena
{
  struct ClientConnection : public std::enable_shared_from_this<ClientConnection>
  {
    using SendFn = std::function<void(const std::string &)>;
    using CloseFn = std::function<void(const std::string &)>;
    SendFn send;
    CloseFn close;
    std::atomic<bool> open{true};
    std::string remoteAddress;
    // Budget identity derived from remoteAddress (see clientAddressKey).
    std::string addressKey;
    std::string roomCode{"public"};
  };

  struct PlayerInput
  {
    bool up{false};
    bool down{false};
    bool left{false};
    bool right{false};
    // Sticks and gamepads send a direction vector; keyboards use the flags.
    bool analog{false};
    double ax{0.0};
    double ay{0.0};
    std::uint64_t seq{0};
  };

  struct Player
  {
    std::string id;
    std::string name;
    std::string color;
    std::string skin{"plain"};
    // Index into teamNames, or -1 outside team mode.
    int team{-1};
    std::string roomCode{"public"};
    // Bearer token that lets a reconnecting client reclaim this player
    // while it is detached (disconnected but within the resume grace).
    std::string resumeToken;
    // Budget identity of the client holding this slot, kept while detached so
    // disconnected players still count against whoever created them.
    std::string ownerKey;
    // Digest of the player code sent with the join, or empty.
    std::string owner;
    // Id under which this round's score can be challenged, once there is one.
    std::string sharedScore;
    std::chrono::steady_clock::time_point disconnectedAt{};
    bool bot{false};

    [[nodiscard]] bool detached() const
    {
      return disconnectedAt != std::chrono::steady_clock::time_point{};
    }

    // Someone who only left the tab open is not part of the round's record.
    [[nodiscard]] bool playedRound() const
    {
      return score > 0 || roundOrbPickups > 0 || roundAbilitiesUsed > 0;
    }

    int score{0};
    int orbQuestProgress{0};
    int roundOrbPickups{0};
    int roundPowerups{0};
    int roundQuests{0};
    int roundControlZonePoints{0};
    int roundHazardDamage{0};
    int roundAbilitiesUsed{0};
    int roundSteals{0};
    int roundCrownPoints{0};
    int combo{0};
    std::string mapVote;
    double crownCarry{0.0};
    double controlCarry{0.0};
    double hazardCarry{0.0};
    double x{0.0};
    double y{0.0};
    // Only used on ice, where a player keeps sliding.
    double vx{0.0};
    double vy{0.0};
    PlayerInput input;
    std::weak_ptr<ClientConnection> session;
    std::chrono::steady_clock::time_point lastSeen;
    std::chrono::steady_clock::time_point lastHazardHit;
    std::chrono::steady_clock::time_point speedBoostUntil;
    std::chrono::steady_clock::time_point doubleUntil;
    std::chrono::steady_clock::time_point slowedUntil;
    std::chrono::steady_clock::time_point comboUntil;
    std::chrono::steady_clock::time_point dashReadyAt;
    std::chrono::steady_clock::time_point shieldUntil;
    std::chrono::steady_clock::time_point shieldReadyAt;
    std::chrono::steady_clock::time_point magnetUntil;
    std::chrono::steady_clock::time_point magnetReadyAt;
    std::chrono::steady_clock::time_point bumpProtectedUntil;
    std::chrono::steady_clock::time_point nextBotDecisionAt;
    double facingX{1.0};
    double facingY{0.0};
    double botTargetX{0.0};
    double botTargetY{0.0};
    double botLastX{0.0};
    double botLastY{0.0};
    int botStuckTicks{0};
    BotStyle botStyle{BotStyle::Collector};
    // Set while the bot stays in the zone instead of re-planning on arrival.
    bool botHolding{false};
  };
}
