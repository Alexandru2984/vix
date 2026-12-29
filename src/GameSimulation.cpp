#include "GameServer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <latch>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <utility>

#include "GameInternal.hpp"
#include "Protocol.hpp"
#include "Utils.hpp"
#include "Validation.hpp"

namespace arena
{
  using namespace detail;

  void GameServer::step(double dt)
  {
    const auto now = std::chrono::steady_clock::now();
    for (const std::string &roomCode : activeRoomCodesLocked())
    {
      RoomState &room = roomStateLocked(roomCode);
      ensureOrbsLocked(room);
      ensurePowerupsLocked(room);
      ensureHazardsLocked(room);
      updateRoundLocked(room, roomCode);
    }

    ensureBotsLocked(now);
    updateBotsLocked(now);

    for (auto &[_, player] : players_)
    {
      if (player.detached())
      {
        continue;
      }
      double dx = 0.0;
      double dy = 0.0;

      if (player.input.left)
        dx -= 1.0;
      if (player.input.right)
        dx += 1.0;
      if (player.input.up)
        dy -= 1.0;
      if (player.input.down)
        dy += 1.0;

      const double len = std::sqrt(dx * dx + dy * dy);
      if (len > 0.0)
      {
        dx /= len;
        dy /= len;
        player.facingX = dx;
        player.facingY = dy;
      }

      const double speed = playerSpeed_ * (now < player.speedBoostUntil ? speedBoostMultiplier_ : 1.0);
      const double nextX = player.x + dx * speed * dt;
      const double nextY = player.y + dy * speed * dt;
      const bool phasing = now < player.shieldUntil;

      double candidateX = nextX;
      double candidateY = player.y;
      world_.clampToBounds(candidateX, candidateY);
      if (phasing || !world_.collides(candidateX, candidateY))
      {
        player.x = candidateX;
      }

      candidateX = player.x;
      candidateY = nextY;
      world_.clampToBounds(candidateX, candidateY);
      if (phasing || !world_.collides(candidateX, candidateY))
      {
        player.y = candidateY;
      }
    }

    for (const std::string &roomCode : activeRoomCodesLocked())
    {
      RoomState &room = roomStateLocked(roomCode);
      if (room.intermission)
      {
        continue;
      }
      handleOrbPickupsLocked(room, roomCode);
      handlePowerupPickupsLocked(room, roomCode);
      handleHazardsLocked(room, roomCode, dt);
      handleControlZoneLocked(room, roomCode, dt);
    }
  }

  void GameServer::ensureOrbsLocked(RoomState &room)
  {
    while (room.orbs.size() < targetOrbCount_)
    {
      room.orbs.push_back(spawnOrbLocked(room));
    }
  }

  void GameServer::ensurePowerupsLocked(RoomState &room)
  {
    while (room.powerups.size() < targetPowerupCount_)
    {
      room.powerups.push_back(spawnPowerupLocked(room));
    }
  }

  void GameServer::ensureHazardsLocked(RoomState &room)
  {
    while (room.hazards.size() < targetHazardCount_)
    {
      room.hazards.push_back(spawnHazardLocked(room));
    }
  }

  std::size_t GameServer::humanCountLocked() const
  {
    return static_cast<std::size_t>(std::count_if(players_.begin(), players_.end(), [](const auto &entry)
                                                 { return !entry.second.bot; }));
  }

  std::size_t GameServer::botCountLocked() const
  {
    return static_cast<std::size_t>(std::count_if(players_.begin(), players_.end(), [](const auto &entry)
                                                 { return entry.second.bot; }));
  }

  std::size_t GameServer::humanCountLocked(const std::string &roomCode) const
  {
    return static_cast<std::size_t>(std::count_if(players_.begin(), players_.end(), [&](const auto &entry)
                                                 { return !entry.second.bot && entry.second.roomCode == roomCode; }));
  }

  std::size_t GameServer::botCountLocked(const std::string &roomCode) const
  {
    return static_cast<std::size_t>(std::count_if(players_.begin(), players_.end(), [&](const auto &entry)
                                                 { return entry.second.bot && entry.second.roomCode == roomCode; }));
  }

  bool GameServer::canCreateRoomLocked(const std::string &roomCode) const
  {
    const std::string normalized = roomCode.empty() ? "public" : roomCode;
    if (rooms_.contains(normalized))
    {
      return true;
    }
    return rooms_.size() < limits_.maxActiveRooms;
  }

  void GameServer::pruneEmptyRoomLocked(const std::string &roomCode)
  {
    if (roomCode.empty() || roomCode == "public")
    {
      return;
    }
    if (humanCountLocked(roomCode) != 0 || botCountLocked(roomCode) != 0)
    {
      return;
    }
    rooms_.erase(roomCode);
    chatHistoryByRoom_.erase(roomCode);
  }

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

    if (humanRooms.empty())
    {
      removeBotsLocked();
      return;
    }

    for (const auto &[roomCode, humans] : humanRooms)
    {
      const std::size_t desiredBots = std::min(maxBots_, targetPlayersWithBots_ > humans ? targetPlayersWithBots_ - humans : 0);
      while (botCountLocked(roomCode) < desiredBots && humanCountLocked(roomCode) + botCountLocked(roomCode) < limits_.maxPlayersPerRoom)
      {
        Player bot = spawnBotLocked(now, roomCode);
        const std::string id = bot.id;
        const std::string name = bot.name;
        players_[id] = std::move(bot);
        addEventLocked("bot", name + " booted into the arena", roomCode);
      }

      while (botCountLocked(roomCode) > desiredBots)
      {
        auto it = std::find_if(players_.begin(), players_.end(), [&](const auto &entry)
                               { return entry.second.bot && entry.second.roomCode == roomCode; });
        if (it == players_.end())
          break;
        addEventLocked("bot", it->second.name + " left the arena", roomCode);
        players_.erase(it);
      }
    }

    for (auto it = players_.begin(); it != players_.end();)
    {
      if (it->second.bot && !humanRooms.contains(it->second.roomCode))
      {
        addEventLocked("bot", it->second.name + " left the arena", it->second.roomCode);
        it = players_.erase(it);
      }
      else
      {
        ++it;
      }
    }
  }

  void GameServer::removeBotsLocked(const std::string &roomCode)
  {
    for (auto it = players_.begin(); it != players_.end();)
    {
      if (it->second.bot && (roomCode.empty() || it->second.roomCode == roomCode))
      {
        it = players_.erase(it);
      }
      else
      {
        ++it;
      }
    }
  }

  Player GameServer::spawnBotLocked(std::chrono::steady_clock::time_point now, const std::string &roomCode)
  {
    auto [x, y] = world_.randomSpawn(rng_);
    const std::uint64_t n = nextBotNumber_++;

    Player bot;
    bot.id = "bot-" + std::to_string(n);
    bot.name = "Bot " + std::to_string(n);
    bot.color = randomColor();
    bot.roomCode = roomCode;
    bot.bot = true;
    bot.x = x;
    bot.y = y;
    bot.lastSeen = now;
    bot.lastInput = now;
    bot.lastChat = now;
    bot.speedBoostUntil = now;
    bot.dashReadyAt = now + std::chrono::milliseconds(700 + static_cast<int>((n % 4) * 220));
    bot.shieldUntil = now;
    bot.shieldReadyAt = now + std::chrono::milliseconds(1800 + static_cast<int>((n % 3) * 500));
    bot.magnetUntil = now;
    bot.magnetReadyAt = now + std::chrono::milliseconds(1200 + static_cast<int>((n % 5) * 350));
    bot.nextBotDecisionAt = now;
    bot.botTargetX = x;
    bot.botTargetY = y;
    chooseBotTargetLocked(bot, now);
    return bot;
  }

  void GameServer::chooseBotTargetLocked(Player &bot, std::chrono::steady_clock::time_point now)
  {
    RoomState &room = roomStateLocked(bot.roomCode);
    std::uniform_int_distribution<int> modeDist(0, 99);
    const int mode = modeDist(rng_);

    if (!room.orbs.empty() && mode < 68)
    {
      const auto best = std::min_element(room.orbs.begin(), room.orbs.end(), [&bot](const Orb &a, const Orb &b)
                                         { return distanceSq(bot.x, bot.y, a.x, a.y) < distanceSq(bot.x, bot.y, b.x, b.y); });
      bot.botTargetX = best->x;
      bot.botTargetY = best->y;
    }
    else if (!room.powerups.empty() && mode < 86)
    {
      std::uniform_int_distribution<std::size_t> dist(0, room.powerups.size() - 1);
      const auto &powerup = room.powerups[dist(rng_)];
      bot.botTargetX = powerup.x;
      bot.botTargetY = powerup.y;
    }
    else if (mode < 96)
    {
      bot.botTargetX = controlZoneX_;
      bot.botTargetY = controlZoneY_;
    }
    else
    {
      std::uniform_real_distribution<double> xdist(World::playerRadius + 20.0, world_.width() - World::playerRadius - 20.0);
      std::uniform_real_distribution<double> ydist(World::playerRadius + 20.0, world_.height() - World::playerRadius - 20.0);
      bot.botTargetX = xdist(rng_);
      bot.botTargetY = ydist(rng_);
    }

    std::uniform_int_distribution<int> delayDist(550, 1500);
    bot.nextBotDecisionAt = now + std::chrono::milliseconds(delayDist(rng_));
  }

  void GameServer::updateBotsLocked(std::chrono::steady_clock::time_point now)
  {
    for (auto &[_, bot] : players_)
    {
      if (!bot.bot)
        continue;

      bot.lastSeen = now;
      const double dx = bot.botTargetX - bot.x;
      const double dy = bot.botTargetY - bot.y;
      const double dist = std::sqrt(dx * dx + dy * dy);

      if (dist < 36.0 || now >= bot.nextBotDecisionAt)
      {
        chooseBotTargetLocked(bot, now);
      }

      const double tx = bot.botTargetX - bot.x;
      const double ty = bot.botTargetY - bot.y;
      bot.input.left = tx < -18.0;
      bot.input.right = tx > 18.0;
      bot.input.up = ty < -18.0;
      bot.input.down = ty > 18.0;

      if (dist > 300.0 && now >= bot.dashReadyAt)
      {
        bot.dashReadyAt = now + std::chrono::milliseconds(dashCooldownMs_ + 700);
        applyDashLocked(bot, now);
        ++bot.roundAbilitiesUsed;
        addEventLocked("dash", bot.name + " dashed", bot.roomCode);
      }
      RoomState &room = roomStateLocked(bot.roomCode);
      if (!room.orbs.empty() && now >= bot.magnetReadyAt)
      {
        const auto nearby = std::count_if(room.orbs.begin(), room.orbs.end(), [&bot](const Orb &orb)
                                          { return distanceSq(bot.x, bot.y, orb.x, orb.y) < magnetRadius_ * magnetRadius_; });
        if (nearby >= 2)
        {
          bot.magnetUntil = now + std::chrono::milliseconds(magnetDurationMs_);
          bot.magnetReadyAt = now + std::chrono::milliseconds(magnetCooldownMs_ + 900);
          ++bot.roundAbilitiesUsed;
          addEventLocked("magnet", bot.name + " activated magnet", bot.roomCode);
        }
      }
    }
  }

  void GameServer::updateRoundLocked(RoomState &room, const std::string &roomCode)
  {
    const auto now = std::chrono::steady_clock::now();
    if (room.intermission)
    {
      if (now >= room.intermissionUntil)
      {
        startNextRoundLocked(room, now, roomCode);
      }
      return;
    }

    if (now - room.roundStartedAt >= std::chrono::seconds(roundDurationSeconds_))
    {
      finishRoundLocked(room, now, roomCode);
    }
  }

  void GameServer::finishRoundLocked(RoomState &room, std::chrono::steady_clock::time_point now, const std::string &roomCode)
  {
    room.lastWinnerId.clear();
    room.lastWinnerName = "No winner";
    room.lastWinnerScore = 0;

    for (const auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode)
      {
        continue;
      }
      if (room.lastWinnerId.empty() || player.score > room.lastWinnerScore)
      {
        room.lastWinnerId = player.id;
        room.lastWinnerName = player.name;
        room.lastWinnerScore = player.score;
      }
    }

    room.intermission = true;
    room.intermissionUntil = now + std::chrono::seconds(intermissionSeconds_);
    ++room.totalRoundsCompleted;
    ++totalRoundsCompleted_;
    recordRoundLocked(room, roomCode);
    savePersistentStateLocked();
    addEventLocked("round_end", room.lastWinnerName + " won round " + std::to_string(room.roundNumber) + " with " + std::to_string(room.lastWinnerScore) + " points", roomCode);
  }

  void GameServer::startNextRoundLocked(RoomState &room, std::chrono::steady_clock::time_point now, const std::string &roomCode)
  {
    room.intermission = false;
    room.roundStartedAt = now;
    room.roundId = makeResumeToken();
    ++room.roundNumber;
    room.orbs.clear();
    ensureOrbsLocked(room);
    room.powerups.clear();
    ensurePowerupsLocked(room);
    room.hazards.clear();
    ensureHazardsLocked(room);

    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode)
      {
        continue;
      }
      player.score = 0;
      player.orbQuestProgress = 0;
      player.controlCarry = 0.0;
      player.hazardCarry = 0.0;
      auto [x, y] = world_.randomSpawn(rng_);
      player.x = x;
      player.y = y;
      player.input = {};
      player.speedBoostUntil = now;
      player.dashReadyAt = now;
      player.shieldUntil = now;
      player.shieldReadyAt = now;
      player.magnetUntil = now;
      player.magnetReadyAt = now;
      player.roundOrbPickups = 0;
      player.roundPowerups = 0;
      player.roundQuests = 0;
      player.roundControlZonePoints = 0;
      player.roundHazardDamage = 0;
      player.roundAbilitiesUsed = 0;
      player.facingX = 1.0;
      player.facingY = 0.0;
    }

    addEventLocked("round_start", "Round " + std::to_string(room.roundNumber) + " started", roomCode);
  }

  void GameServer::handleOrbPickupsLocked(RoomState &room, const std::string &roomCode)
  {
    const double pickupRadius = World::playerRadius + orbRadius_;
    const double pickupRadiusSq = pickupRadius * pickupRadius;
    const double magnetRadiusSq = magnetRadius_ * magnetRadius_;
    const auto now = std::chrono::steady_clock::now();

    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || player.detached())
      {
        continue;
      }
      for (auto &orb : room.orbs)
      {
        const double dx = player.x - orb.x;
        const double dy = player.y - orb.y;
        const double distSq = dx * dx + dy * dy;
        if (now < player.magnetUntil && distSq < magnetRadiusSq && distSq > pickupRadiusSq)
        {
          const double dist = std::sqrt(distSq);
          const double pull = std::min(18.0, dist);
          orb.x += (dx / dist) * pull;
          orb.y += (dy / dist) * pull;
        }

        const double pickupDx = player.x - orb.x;
        const double pickupDy = player.y - orb.y;
        if (pickupDx * pickupDx + pickupDy * pickupDy <= pickupRadiusSq)
        {
          player.score += orb.value;
          player.orbQuestProgress += 1;
          ++player.roundOrbPickups;
          ++totalOrbPickups_;
          addEventLocked("orb", player.name + " collected +" + std::to_string(orb.value), player.roomCode);
          if (player.orbQuestProgress >= orbQuestGoal_)
          {
            player.orbQuestProgress = 0;
            player.score += orbQuestReward_;
            ++player.roundQuests;
            ++totalQuestsCompleted_;
            addEventLocked("quest", player.name + " completed Orb Run +" + std::to_string(orbQuestReward_), player.roomCode);
          }
          orb = spawnOrbLocked(room);
        }
      }
    }
  }

  void GameServer::handlePowerupPickupsLocked(RoomState &room, const std::string &roomCode)
  {
    const double pickupRadius = World::playerRadius + powerupRadius_;
    const double pickupRadiusSq = pickupRadius * pickupRadius;
    const auto now = std::chrono::steady_clock::now();

    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || player.detached())
      {
        continue;
      }
      for (auto &powerup : room.powerups)
      {
        const double dx = player.x - powerup.x;
        const double dy = player.y - powerup.y;
        if (dx * dx + dy * dy <= pickupRadiusSq)
        {
          player.speedBoostUntil = now + std::chrono::milliseconds(
                                             static_cast<int>(powerup.durationSeconds * 1000.0));
          ++player.roundPowerups;
          ++totalPowerupsSinceStart_;
          addEventLocked("powerup", player.name + " grabbed speed boost", player.roomCode);
          powerup = spawnPowerupLocked(room);
        }
      }
    }
  }

  void GameServer::handleHazardsLocked(RoomState &room, const std::string &roomCode, double dt)
  {
    if (room.hazards.empty())
    {
      return;
    }

    const auto now = std::chrono::steady_clock::now();
    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || player.detached())
      {
        continue;
      }

      bool exposed = false;
      for (const auto &hazard : room.hazards)
      {
        const double radius = hazard.radius + World::playerRadius;
        if (distanceSq(player.x, player.y, hazard.x, hazard.y) <= radius * radius)
        {
          exposed = true;
          break;
        }
      }

      if (!exposed || now < player.shieldUntil)
      {
        player.hazardCarry = 0.0;
        continue;
      }

      player.hazardCarry += dt * hazardPenaltyPerSecond_;
      const int wholeDamage = static_cast<int>(player.hazardCarry);
      if (wholeDamage <= 0)
      {
        continue;
      }

      const int appliedDamage = std::min(player.score, wholeDamage);
      player.hazardCarry -= wholeDamage;
      if (appliedDamage <= 0)
      {
        continue;
      }

      player.score -= appliedDamage;
      player.roundHazardDamage += appliedDamage;
      totalHazardDamage_ += static_cast<std::uint64_t>(appliedDamage);

      if (now - player.lastHazardHit >= std::chrono::milliseconds(hazardEventCooldownMs_))
      {
        player.lastHazardHit = now;
        addEventLocked("hazard", player.name + " hit a danger zone -" + std::to_string(appliedDamage), player.roomCode);
      }
    }
  }

  void GameServer::handleControlZoneLocked(RoomState &, const std::string &roomCode, double dt)
  {
    const double zoneSq = controlZoneRadius_ * controlZoneRadius_;
    std::unordered_map<std::string, std::vector<Player *>> occupantsByRoom;

    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || player.detached())
      {
        continue;
      }
      const double dx = player.x - controlZoneX_;
      const double dy = player.y - controlZoneY_;
      if (dx * dx + dy * dy > zoneSq)
      {
        player.controlCarry = 0.0;
        continue;
      }
      occupantsByRoom[player.roomCode].push_back(&player);
    }

    for (auto &[_, occupants] : occupantsByRoom)
    {
      if (occupants.size() != 1)
      {
        for (Player *player : occupants)
        {
          player->controlCarry = 0.0;
        }
        continue;
      }

      Player &holder = *occupants.front();
      holder.controlCarry += dt * controlPointsPerSecond_;
      const int wholePoints = static_cast<int>(holder.controlCarry);
      if (wholePoints > 0)
      {
        holder.score += wholePoints;
        totalControlZonePoints_ += static_cast<std::uint64_t>(wholePoints);
        holder.roundControlZonePoints += wholePoints;
        holder.controlCarry -= wholePoints;
      }
    }
  }

  void GameServer::applyDashLocked(Player &player, std::chrono::steady_clock::time_point now)
  {
    double dx = player.facingX;
    double dy = player.facingY;
    const double len = std::sqrt(dx * dx + dy * dy);
    if (len <= 0.0)
    {
      dx = 1.0;
      dy = 0.0;
    }
    else
    {
      dx /= len;
      dy /= len;
    }

    const bool phasing = now < player.shieldUntil;
    constexpr int steps = 8;
    const double step = dashDistance_ / static_cast<double>(steps);
    for (int i = 0; i < steps; ++i)
    {
      double candidateX = player.x + dx * step;
      double candidateY = player.y + dy * step;
      world_.clampToBounds(candidateX, candidateY);
      if (!phasing && world_.collides(candidateX, candidateY))
      {
        break;
      }
      player.x = candidateX;
      player.y = candidateY;
      resolveDashBumpsLocked(player, now);
    }
  }

  void GameServer::resolveDashBumpsLocked(Player &dasher, std::chrono::steady_clock::time_point now)
  {
    const double bumpRadius = World::playerRadius * 2.0;
    const double bumpRadiusSq = bumpRadius * bumpRadius;

    for (auto &[_, victim] : players_)
    {
      if (&victim == &dasher || victim.roomCode != dasher.roomCode || victim.detached())
      {
        continue;
      }
      if (now < victim.bumpProtectedUntil || now < victim.shieldUntil)
      {
        continue;
      }
      if (distanceSq(dasher.x, dasher.y, victim.x, victim.y) > bumpRadiusSq)
      {
        continue;
      }

      victim.bumpProtectedUntil = now + std::chrono::milliseconds(bumpProtectionMs_);
      double knockedX = victim.x + dasher.facingX * bumpKnockback_;
      double knockedY = victim.y + dasher.facingY * bumpKnockback_;
      world_.clampToBounds(knockedX, knockedY);
      if (!world_.collides(knockedX, knockedY))
      {
        victim.x = knockedX;
        victim.y = knockedY;
      }

      const int steal = std::min(victim.score, std::max(bumpMinSteal_, victim.score / 10));
      if (steal > 0)
      {
        victim.score -= steal;
        dasher.score += steal;
        ++totalBumpsSinceStart_;
        addEventLocked("bump", dasher.name + " bumped " + victim.name + " and stole " + std::to_string(steal), dasher.roomCode);
      }
    }
  }

  void GameServer::addEventLocked(std::string type, std::string text, std::string roomCode)
  {
    RoomState &room = roomStateLocked(roomCode);
    const std::string code = roomCode.empty() ? "public" : roomCode;
    room.eventHistory.push_back({
        room.nextEventNumber++,
        code,
        std::move(type),
        std::move(text),
        isoTimestampUtc(),
    });

    while (room.eventHistory.size() > 24)
    {
      room.eventHistory.pop_front();
    }
  }

  std::string GameServer::randomColor()
  {
    static const std::vector<std::string> palette = {
        "#66ccff", "#ffcc66", "#7af59b", "#ff7aa8", "#c9a7ff",
        "#f5f06b", "#62e6d8", "#ff9d66", "#a6ff66", "#e6e6e6"};
    std::uniform_int_distribution<std::size_t> dist(0, palette.size() - 1);
    return palette[dist(rng_)];
  }

  GameServer::Orb GameServer::spawnOrbLocked(RoomState &room)
  {
    static const std::vector<std::string> colors = {
        "#66ccff", "#ffcc66", "#7af59b", "#ff7aa8", "#f5f06b"};

    std::uniform_real_distribution<double> xdist(40.0, world_.width() - 40.0);
    std::uniform_real_distribution<double> ydist(40.0, world_.height() - 40.0);
    std::uniform_int_distribution<int> valueDist(0, 9);
    std::uniform_int_distribution<std::size_t> colorDist(0, colors.size() - 1);

    Orb orb;
    orb.id = "o-" + std::to_string(room.nextOrbNumber++);
    orb.value = valueDist(rng_) == 0 ? 15 : 5;
    orb.color = orb.value > 5 ? "#f5f06b" : colors[colorDist(rng_)];

    for (int attempt = 0; attempt < 120; ++attempt)
    {
      const double x = xdist(rng_);
      const double y = ydist(rng_);
      if (!world_.collides(x, y, orbRadius_ + 8.0))
      {
        orb.x = x;
        orb.y = y;
        return orb;
      }
    }

    orb.x = world_.width() * 0.5;
    orb.y = world_.height() * 0.5 - 220.0;
    return orb;
  }

  GameServer::Powerup GameServer::spawnPowerupLocked(RoomState &room)
  {
    std::uniform_real_distribution<double> xdist(60.0, world_.width() - 60.0);
    std::uniform_real_distribution<double> ydist(60.0, world_.height() - 60.0);

    Powerup powerup;
    powerup.id = "u-" + std::to_string(room.nextPowerupNumber++);

    for (int attempt = 0; attempt < 120; ++attempt)
    {
      const double x = xdist(rng_);
      const double y = ydist(rng_);
      if (!world_.collides(x, y, powerupRadius_ + 8.0))
      {
        powerup.x = x;
        powerup.y = y;
        return powerup;
      }
    }

    powerup.x = world_.width() * 0.5 + 260.0;
    powerup.y = world_.height() * 0.5;
    return powerup;
  }

  GameServer::Hazard GameServer::spawnHazardLocked(RoomState &room)
  {
    static const std::vector<std::string> colors = {
        "#ff5c8a", "#ff7a5c", "#f54768"};

    std::uniform_real_distribution<double> xdist(hazardRadius_ + 60.0, world_.width() - hazardRadius_ - 60.0);
    std::uniform_real_distribution<double> ydist(hazardRadius_ + 60.0, world_.height() - hazardRadius_ - 60.0);
    std::uniform_int_distribution<std::size_t> colorDist(0, colors.size() - 1);

    Hazard hazard;
    hazard.id = "h-" + std::to_string(room.nextHazardNumber++);
    hazard.radius = hazardRadius_;
    hazard.penaltyPerSecond = hazardPenaltyPerSecond_;
    hazard.color = colors[colorDist(rng_)];

    for (int attempt = 0; attempt < 160; ++attempt)
    {
      const double x = xdist(rng_);
      const double y = ydist(rng_);
      if (world_.collides(x, y, hazard.radius + 12.0))
      {
        continue;
      }

      const bool overlapsOrb = std::any_of(room.orbs.begin(), room.orbs.end(), [&](const Orb &orb)
                                           { return distanceSq(x, y, orb.x, orb.y) < (hazard.radius + orbRadius_ + 30.0) * (hazard.radius + orbRadius_ + 30.0); });
      const bool overlapsPowerup = std::any_of(room.powerups.begin(), room.powerups.end(), [&](const Powerup &powerup)
                                               { return distanceSq(x, y, powerup.x, powerup.y) < (hazard.radius + powerupRadius_ + 40.0) * (hazard.radius + powerupRadius_ + 40.0); });
      const bool overlapsControl = distanceSq(x, y, controlZoneX_, controlZoneY_) < (hazard.radius + controlZoneRadius_ + 70.0) * (hazard.radius + controlZoneRadius_ + 70.0);
      const bool overlapsHazard = std::any_of(room.hazards.begin(), room.hazards.end(), [&](const Hazard &other)
                                              { return distanceSq(x, y, other.x, other.y) < (hazard.radius + other.radius + 95.0) * (hazard.radius + other.radius + 95.0); });
      if (!overlapsOrb && !overlapsPowerup && !overlapsControl && !overlapsHazard)
      {
        hazard.x = x;
        hazard.y = y;
        return hazard;
      }
    }

    hazard.x = world_.width() * 0.5 - 330.0 + static_cast<double>(room.hazards.size()) * 115.0;
    hazard.y = world_.height() * 0.5 + 260.0;
    return hazard;
  }
}
