#include "GameServer.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "GameInternal.hpp"

namespace arena
{
  using namespace detail;

  void GameServer::ensureBotsLocked(std::chrono::steady_clock::time_point now)
  {
    std::unordered_map<std::string, std::size_t> humanRooms;
    for (const auto &[_, player] : players_)
    {
      if (!player.bot)
      {
        ++humanRooms[player.roomCode];
      }
    }

    erasePlayersLocked([&humanRooms](const Player &player)
                       { return player.bot && !humanRooms.contains(player.roomCode); });

    for (const auto &[roomCode, humans] : humanRooms)
    {
      std::size_t desiredBots = std::min(maxBots_, targetPlayersWithBots_ > humans ? targetPlayersWithBots_ - humans : 0);
      if (roomStateLocked(roomCode).mode == GameMode::Teams && humans > targetPlayersWithBots_)
      {
        // Keep sides even once humans no longer need bots for company.
        desiredBots = humans % 2;
      }
      while (botCountLocked(roomCode) < desiredBots && humans + botCountLocked(roomCode) < limits_.maxPlayersPerRoom)
      {
        Player bot = spawnBotLocked(now, roomCode);
        const std::string id = bot.id;
        players_[id] = std::move(bot);
      }
      while (botCountLocked(roomCode) > desiredBots)
      {
        // Retire from the larger side so that the remaining teams stay even.
        std::array<int, 2> sizes{};
        for (const auto &[_, player] : players_)
        {
          if (player.roomCode == roomCode && player.team >= 0)
            ++sizes[static_cast<std::size_t>(player.team)];
        }
        const int larger = sizes[0] == sizes[1] ? -1 : sizes[0] > sizes[1] ? 0 : 1;
        auto retiring = players_.end();
        for (auto it = players_.begin(); it != players_.end(); ++it)
        {
          if (it->second.bot && it->second.roomCode == roomCode && (retiring == players_.end() || it->second.team == larger))
            retiring = it;
        }
        erasePlayerLocked(retiring);
      }
    }
  }

  void GameServer::removeBotsLocked(const std::string &roomCode)
  {
    erasePlayersLocked([&roomCode](const Player &player)
                       { return player.bot && (roomCode.empty() || player.roomCode == roomCode); });
  }

  Player GameServer::spawnBotLocked(std::chrono::steady_clock::time_point now, const std::string &roomCode)
  {
    const RoomState &room = roomStateLocked(roomCode);
    const auto [x, y] = worldFor(room).randomSpawn(rng_);
    const std::uint64_t n = nextBotNumber_++;

    Player bot;
    bot.id = "bot-" + std::to_string(n);
    bot.name = uniqueNameLocked(std::string(botNames[n % botNames.size()]), roomCode, n);
    bot.team = room.mode == GameMode::Teams ? balancedTeamLocked(roomCode, true) : -1;
    bot.color = bot.team >= 0 ? std::string(teamColors[static_cast<std::size_t>(bot.team)]) : randomColor();
    bot.roomCode = roomCode;
    bot.bot = true;
    bot.x = bot.botTargetX = bot.botLastX = x;
    bot.y = bot.botTargetY = bot.botLastY = y;
    bot.lastSeen = bot.nextBotDecisionAt = now;
    // Staggered so that a fresh lobby does not dash in unison.
    bot.dashReadyAt = now + std::chrono::milliseconds(700 + static_cast<int>((n % 4) * 220));
    bot.shieldReadyAt = now + std::chrono::milliseconds(1800 + static_cast<int>((n % 3) * 500));
    bot.magnetReadyAt = now + std::chrono::milliseconds(1200 + static_cast<int>((n % 5) * 350));
    return bot;
  }

  void GameServer::chooseBotTargetLocked(Player &bot, std::chrono::steady_clock::time_point now)
  {
    const RoomState &room = roomStateLocked(bot.roomCode);
    const World &world = worldFor(room);
    std::uniform_int_distribution<int> roll(0, 99);
    std::uniform_int_distribution<int> delay(550, 1500);
    bot.nextBotDecisionAt = now + std::chrono::milliseconds(delay(rng_));

    const auto wander = [&]
    {
      const auto [x, y] = world.randomSpawn(rng_);
      bot.botTargetX = x;
      bot.botTargetY = y;
    };

    if (room.crownHolder == bot.id)
    {
      wander();
      return;
    }
    if (room.mode == GameMode::Crown && roll(rng_) < 55)
    {
      const auto holder = players_.find(room.crownHolder);
      bot.botTargetX = holder == players_.end() ? room.crownX : holder->second.x;
      bot.botTargetY = holder == players_.end() ? room.crownY : holder->second.y;
      bot.nextBotDecisionAt = now + std::chrono::milliseconds(350);
      return;
    }

    const int mode = roll(rng_);
    if (!room.orbs.empty() && mode < 66)
    {
      // Value per distance, so a golden orb is worth crossing the court for.
      const auto best = std::max_element(room.orbs.begin(), room.orbs.end(), [&bot](const Orb &a, const Orb &b)
                                         { return a.value / (80.0 + std::sqrt(distanceSq(bot.x, bot.y, a.x, a.y))) <
                                                  b.value / (80.0 + std::sqrt(distanceSq(bot.x, bot.y, b.x, b.y))); });
      bot.botTargetX = best->x;
      bot.botTargetY = best->y;
    }
    else if (!room.powerups.empty() && mode < 82)
    {
      std::uniform_int_distribution<std::size_t> dist(0, room.powerups.size() - 1);
      const auto &powerup = room.powerups[dist(rng_)];
      bot.botTargetX = powerup.x;
      bot.botTargetY = powerup.y;
    }
    else if (room.mode != GameMode::Crown && mode < 94)
    {
      bot.botTargetX = room.zoneX;
      bot.botTargetY = room.zoneY;
    }
    else
    {
      wander();
    }
  }

  void GameServer::steerBotLocked(Player &bot, const RoomState &room, std::chrono::steady_clock::time_point now)
  {
    // Blocked by an obstacle: leave sideways for a moment, then re-plan.
    const bool moved = distanceSq(bot.x, bot.y, bot.botLastX, bot.botLastY) > 4.0;
    bot.botStuckTicks = moved ? 0 : bot.botStuckTicks + 1;
    bot.botLastX = bot.x;
    bot.botLastY = bot.y;
    if (bot.botStuckTicks > 3)
    {
      std::uniform_real_distribution<double> offset(-320.0, 320.0);
      bot.botTargetX = bot.x + offset(rng_);
      bot.botTargetY = bot.y + offset(rng_);
      bot.nextBotDecisionAt = now + std::chrono::milliseconds(600);
      bot.botStuckTicks = 0;
    }

    double dx = bot.botTargetX - bot.x;
    double dy = bot.botTargetY - bot.y;
    const double dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 14.0)
    {
      bot.input.analog = true;
      bot.input.ax = bot.input.ay = 0.0;
      return;
    }
    dx /= dist;
    dy /= dist;
    for (const Hazard &hazard : room.hazards)
    {
      const double hx = bot.x - hazard.x;
      const double hy = bot.y - hazard.y;
      const double range = std::sqrt(hx * hx + hy * hy);
      const double reach = hazard.radius + 90.0;
      if (range < reach && range > 1.0)
      {
        const double push = 1.6 * (reach - range) / reach;
        dx += hx / range * push;
        dy += hy / range * push;
      }
    }
    const double len = std::max(0.001, std::sqrt(dx * dx + dy * dy));
    bot.input.analog = true;
    bot.input.ax = dx / len;
    bot.input.ay = dy / len;
  }

  void GameServer::updateBotsLocked(std::chrono::steady_clock::time_point now)
  {
    for (auto &[_, bot] : players_)
    {
      if (!bot.bot)
        continue;

      bot.lastSeen = now;
      RoomState &room = roomStateLocked(bot.roomCode);
      if (room.intermission)
      {
        bot.input = {};
        continue;
      }
      const double dist = std::sqrt(distanceSq(bot.botTargetX, bot.botTargetY, bot.x, bot.y));
      if (dist < 36.0 || now >= bot.nextBotDecisionAt)
      {
        chooseBotTargetLocked(bot, now);
      }
      steerBotLocked(bot, room, now);

      if (now >= bot.dashReadyAt)
      {
        const Player *rival = nullptr;
        for (const auto &[_id, other] : players_)
        {
          const double range = distanceSq(bot.x, bot.y, other.x, other.y);
          if (&other != &bot && other.roomCode == bot.roomCode && !other.detached() && range < 150.0 * 150.0 &&
              (bot.team < 0 || other.team != bot.team) && (other.score > 0 || room.crownHolder == other.id))
          {
            rival = &other;
            break;
          }
        }
        std::uniform_int_distribution<int> roll(0, 99);
        const bool attack = rival != nullptr && roll(rng_) < (room.crownHolder == rival->id ? 12 : 4);
        if (attack)
        {
          bot.facingX = rival->x - bot.x;
          bot.facingY = rival->y - bot.y;
        }
        if (attack || (dist > 380.0 && roll(rng_) < 5))
        {
          bot.dashReadyAt = now + std::chrono::milliseconds(dashCooldownMs_ + 700);
          applyDashLocked(bot, now);
          ++bot.roundAbilitiesUsed;
        }
      }
      if (now >= bot.magnetReadyAt)
      {
        const auto nearby = std::count_if(room.orbs.begin(), room.orbs.end(), [&bot](const Orb &orb)
                                          { return distanceSq(bot.x, bot.y, orb.x, orb.y) < magnetRadius_ * magnetRadius_; });
        if (nearby >= 2)
        {
          bot.magnetUntil = now + std::chrono::milliseconds(magnetDurationMs_);
          bot.magnetReadyAt = now + std::chrono::milliseconds(magnetCooldownMs_ + 900);
          ++bot.roundAbilitiesUsed;
        }
      }
    }
  }
}
