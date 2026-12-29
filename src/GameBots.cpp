#include "GameServer.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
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
    RoomState &room = roomStateLocked(roomCode);
    const auto [x, y] = worldFor(room).randomSpawn(room.rng);
    const std::uint64_t n = nextBotNumber_++;

    Player bot;
    bot.id = "bot-" + std::to_string(n);
    std::size_t name = room.rng() % botNames.size();
    for (std::size_t tried = 0; tried < botNames.size() && nameTakenLocked(std::string(botNames[name]), roomCode); ++tried)
    {
      name = (name + 1) % botNames.size();
    }
    bot.name = uniqueNameLocked(std::string(botNames[name]), roomCode, n);
    // Fill the line-up from the front with whichever style is missing most.
    std::array<int, botStyles.size()> styles{};
    for (const auto &[_, other] : players_)
    {
      if (other.bot && other.roomCode == roomCode)
        ++styles[static_cast<std::size_t>(other.botStyle)];
    }
    const auto lineup = botLineup(room.mode);
    bot.botStyle = *std::min_element(lineup.begin(), lineup.end(), [&styles](BotStyle a, BotStyle b)
                                     { return styles[static_cast<std::size_t>(a)] < styles[static_cast<std::size_t>(b)]; });
    bot.team = room.mode == GameMode::Teams ? balancedTeamLocked(roomCode, true) : -1;
    bot.color = bot.team >= 0 ? std::string(teamColors[static_cast<std::size_t>(bot.team)]) : randomColor(room.rng);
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

  const Player *GameServer::richestRivalLocked(const Player &bot) const
  {
    const Player *richest = nullptr;
    for (const auto &[_, other] : players_)
    {
      if (&other != &bot && other.roomCode == bot.roomCode && !other.detached() && other.score > 0 &&
          (bot.team < 0 || other.team != bot.team) && (richest == nullptr || other.score > richest->score))
      {
        richest = &other;
      }
    }
    return richest;
  }

  void GameServer::adaptBotsLocked(RoomState &room, const std::string &roomCode, std::chrono::steady_clock::time_point now)
  {
    // On a shared court everybody meets the same bots.
    if (now < room.botLevelCheckAt || room.run)
    {
      return;
    }
    room.botLevelCheckAt = now + std::chrono::seconds(botLevelCheckSeconds_);

    int human = -1;
    int bot = -1;
    for (const auto &[_, player] : players_)
    {
      // Someone who only watches from an open tab says nothing about skill.
      if (player.roomCode == roomCode && !player.detached() && (player.bot || player.playedRound()))
      {
        int &best = player.bot ? bot : human;
        best = std::max(best, player.score);
      }
    }
    if (human < 0 || bot < 0)
    {
      return;
    }
    if (const int level = adaptedBotLevel(room.botLevel, human, bot); level != room.botLevel)
    {
      addEventLocked(roomCode, {.type = level > room.botLevel ? "bots_up" : "bots_down",
                                .text = level > room.botLevel ? "The bots play harder now" : "The bots ease off",
                                .value = level});
      room.botLevel = level;
    }
  }

  void GameServer::chooseBotTargetLocked(Player &bot, std::chrono::steady_clock::time_point now)
  {
    const RoomState &room = roomStateLocked(bot.roomCode);
    const World &world = worldFor(room);
    const BotStyleInfo &style = styleInfo(bot.botStyle);
    const BotLevel &level = botLevels[static_cast<std::size_t>(room.botLevel)];
    std::uniform_int_distribution<int> roll(0, 99);
    std::uniform_int_distribution<int> delay(550, 1500);
    bot.nextBotDecisionAt = now + std::chrono::milliseconds(static_cast<int>(delay(rng_) * level.patience));
    bot.botHolding = false;

    const auto aim = [&bot](double x, double y)
    {
      bot.botTargetX = x;
      bot.botTargetY = y;
    };
    const auto wander = [&]
    {
      const auto [x, y] = world.randomSpawn(rng_);
      aim(x, y);
    };

    if (room.crownHolder == bot.id)
    {
      wander();
      return;
    }
    if (room.mode == GameMode::Crown && roll(rng_) < style.crown)
    {
      const auto holder = players_.find(room.crownHolder);
      if (holder == players_.end())
        aim(room.crownX, room.crownY);
      else
        aim(holder->second.x, holder->second.y);
      bot.nextBotDecisionAt = now + std::chrono::milliseconds(350);
      return;
    }

    int choice = roll(rng_);
    const auto chosen = [&choice](int share)
    {
      choice -= share;
      return choice < 0;
    };
    if (chosen(style.orbs))
    {
      if (roll(rng_) < level.mistakes)
      {
        std::uniform_int_distribution<std::size_t> any(0, room.orbs.size() - 1);
        const Orb &orb = room.orbs[any(rng_)];
        aim(orb.x, orb.y);
        return;
      }
      // Value per distance, so a golden orb is worth crossing the court for.
      const auto best = std::max_element(room.orbs.begin(), room.orbs.end(), [&bot](const Orb &a, const Orb &b)
                                         { return a.value / (80.0 + std::sqrt(distanceSq(bot.x, bot.y, a.x, a.y))) <
                                                  b.value / (80.0 + std::sqrt(distanceSq(bot.x, bot.y, b.x, b.y))); });
      aim(best->x, best->y);
    }
    else if (chosen(style.powerups))
    {
      std::uniform_int_distribution<std::size_t> dist(0, room.powerups.size() - 1);
      const auto &powerup = room.powerups[dist(rng_)];
      aim(powerup.x, powerup.y);
    }
    else if (const Player *rival = richestRivalLocked(bot); chosen(style.rivals) && rival != nullptr)
    {
      aim(rival->x, rival->y);
      bot.nextBotDecisionAt = now + std::chrono::milliseconds(350);
    }
    else if (chosen(style.zone) && room.mode != GameMode::Crown)
    {
      std::uniform_real_distribution<double> spread(-controlZoneRadius_ * 0.5, controlZoneRadius_ * 0.5);
      aim(room.zoneX + spread(rng_), room.zoneY + spread(rng_));
      bot.botHolding = true;
      bot.nextBotDecisionAt += std::chrono::milliseconds(2500);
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
    const double pace = botLevels[static_cast<std::size_t>(room.botLevel)].pace;
    bot.input.ax = dx / len * pace;
    bot.input.ay = dy / len * pace;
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
      if ((dist < 36.0 && !bot.botHolding) || now >= bot.nextBotDecisionAt)
      {
        chooseBotTargetLocked(bot, now);
      }
      steerBotLocked(bot, room, now);

      const BotLevel &level = botLevels[static_cast<std::size_t>(room.botLevel)];
      std::uniform_int_distribution<int> roll(0, 99);
      const auto inReach = [&](const Player &other)
      {
        return &other != &bot && other.roomCode == bot.roomCode && !other.detached() &&
               (bot.team < 0 || other.team != bot.team) && distanceSq(bot.x, bot.y, other.x, other.y) < 150.0 * 150.0;
      };
      // Worth protecting: the crown, or enough points to be robbed of.
      if (now >= bot.shieldReadyAt && (room.crownHolder == bot.id || bot.score >= 60) && roll(rng_) < level.shield &&
          std::any_of(players_.begin(), players_.end(), [&](const auto &entry)
                      { return inReach(entry.second) && now >= entry.second.dashReadyAt; }))
      {
        bot.shieldUntil = now + std::chrono::milliseconds(shieldDurationMs_);
        bot.shieldReadyAt = now + std::chrono::milliseconds(shieldCooldownMs_ + 900);
        ++bot.roundAbilitiesUsed;
      }
      if (now >= bot.dashReadyAt)
      {
        const auto worth = [&](const Player &other)
        { return room.crownHolder == other.id ? std::numeric_limits<int>::max() : other.score; };
        const Player *rival = nullptr;
        for (const auto &[_id, other] : players_)
        {
          if (inReach(other) && worth(other) > (rival ? worth(*rival) : 0))
          {
            rival = &other;
          }
        }
        const bool eager = rival != nullptr && (room.crownHolder == rival->id || bot.botStyle == BotStyle::Thief);
        const bool attack = rival != nullptr && roll(rng_) < level.attack * (eager ? 3 : 1);
        if (attack)
        {
          bot.facingX = rival->x - bot.x;
          bot.facingY = rival->y - bot.y;
        }
        if (attack || (dist > 380.0 && roll(rng_) < 5))
        {
          bot.dashReadyAt = now + std::chrono::milliseconds((room.event == WeeklyEvent::Turbo ? turboDashCooldownMs_ : dashCooldownMs_) + 700);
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
