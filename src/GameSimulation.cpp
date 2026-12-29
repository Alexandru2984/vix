#include "GameServer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

#include "GameInternal.hpp"
#include "Utils.hpp"

namespace arena
{
  using namespace detail;

  const World &GameServer::worldFor(const RoomState &room)
  {
    return World::maps()[room.map];
  }

  void GameServer::step(double dt)
  {
    const auto now = std::chrono::steady_clock::now();
    const std::vector<std::string> activeRooms = activeRoomCodesLocked();
    for (const std::string &roomCode : activeRooms)
    {
      RoomState &room = roomStateLocked(roomCode);
      ensureOrbsLocked(room);
      ensurePowerupsLocked(room);
      ensureHazardsLocked(room);
      updateRoundLocked(room, roomCode);
      if (!room.intermission)
      {
        updateRoomFeaturesLocked(room, roomCode, now);
        adaptBotsLocked(room, roomCode, now);
      }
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
      if (player.input.analog)
      {
        dx = player.input.ax;
        dy = player.input.ay;
      }
      else
      {
        dx = (player.input.right ? 1.0 : 0.0) - (player.input.left ? 1.0 : 0.0);
        dy = (player.input.down ? 1.0 : 0.0) - (player.input.up ? 1.0 : 0.0);
      }

      const double len = std::sqrt(dx * dx + dy * dy);
      if (len > 1.0)
      {
        dx /= len;
        dy /= len;
      }
      if (len > 0.05)
      {
        player.facingX = dx / std::min(len, 1.0);
        player.facingY = dy / std::min(len, 1.0);
      }

      const RoomState &room = roomStateLocked(player.roomCode);
      const World &world = worldFor(room);
      const double speed = playerSpeed_ *
                           (now < player.speedBoostUntil ? speedBoostMultiplier_ : 1.0) *
                           (now < player.slowedUntil ? frostMultiplier_ : 1.0) *
                           (room.crownHolder == player.id ? crownHolderMultiplier_ : 1.0);
      const bool phasing = now < player.shieldUntil;

      double vx = dx * speed;
      double vy = dy * speed;
      if (room.event == WeeklyEvent::Ice)
      {
        const double grip = 1.0 - std::exp(-iceGrip_ * dt);
        vx = player.vx += (vx - player.vx) * grip;
        vy = player.vy += (vy - player.vy) * grip;
        if (std::abs(vx) + std::abs(vy) < 1.0)
        {
          // Nobody creeps along forever.
          player.vx = player.vy = 0.0;
        }
      }

      // Walls and the edge of the court stop a slide.
      const double aimedX = player.x + vx * dt;
      const double aimedY = player.y + vy * dt;
      double candidateX = aimedX;
      double candidateY = player.y;
      world.clampToBounds(candidateX, candidateY);
      if (phasing || !world.collides(candidateX, candidateY))
      {
        player.x = candidateX;
      }
      if (player.x != aimedX)
      {
        player.vx = 0.0;
      }

      candidateX = player.x;
      candidateY = aimedY;
      world.clampToBounds(candidateX, candidateY);
      if (phasing || !world.collides(candidateX, candidateY))
      {
        player.y = candidateY;
      }
      else if (world.collides(player.x, player.y))
      {
        // A shield that ends inside an obstacle would trap its owner.
        const auto [x, y] = world.randomSpawn(rng_);
        player.x = x;
        player.y = y;
      }
      if (player.y != aimedY)
      {
        player.vy = 0.0;
      }
    }

    for (const std::string &roomCode : activeRooms)
    {
      const auto it = rooms_.find(roomCode);
      if (it == rooms_.end() || it->second.intermission)
      {
        continue;
      }
      RoomState &room = it->second;
      handleOrbPickupsLocked(room, roomCode);
      handlePowerupPickupsLocked(room, roomCode);
      handleHazardsLocked(room, roomCode, dt);
      if (room.mode == GameMode::Crown)
      {
        handleCrownLocked(room, roomCode, dt);
      }
      else
      {
        handleControlZoneLocked(room, roomCode, dt);
      }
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

  std::optional<WeeklyEvent> GameServer::currentEvent() const
  {
    if (limits_.weeklyEvent != "auto")
    {
      return eventFromId(limits_.weeklyEvent);
    }
    const auto now = std::chrono::system_clock::now();
    const EventWindow window = eventWindow(now);
    return window.active(now) ? std::optional(window.event) : std::nullopt;
  }

  void GameServer::resetRoomObjectsLocked(RoomState &room, std::chrono::steady_clock::time_point now)
  {
    room.event = room.run ? std::nullopt : currentEvent();
    room.zoneX = controlZoneX_;
    room.zoneY = controlZoneY_;
    room.zoneMovesAt = now + std::chrono::seconds(zoneMoveSeconds_);
    room.goldenOrbAt = now + std::chrono::seconds(room.event == WeeklyEvent::Gold ? goldRushIntervalSeconds_ : goldenOrbIntervalSeconds_);
    room.botLevelCheckAt = now + std::chrono::seconds(botLevelCheckSeconds_);
    room.frenzy = false;
    room.crownHolder.clear();
    room.crownX = controlZoneX_;
    room.crownY = controlZoneY_;
    room.teamCarry = {};
    room.orbs.clear();
    ensureOrbsLocked(room);
    room.powerups.clear();
    ensurePowerupsLocked(room);
    room.hazards.clear();
    ensureHazardsLocked(room);
  }

  void GameServer::updateRoomFeaturesLocked(RoomState &room, const std::string &roomCode, std::chrono::steady_clock::time_point now)
  {
    if (!room.frenzy && now - room.roundStartedAt >= std::chrono::seconds(limits_.roundSeconds - std::min(frenzySeconds_, limits_.roundSeconds / 2)))
    {
      room.frenzy = true;
      addEventLocked(roomCode, {.type = "frenzy", .text = "Final stretch: orbs count double"});
    }

    const bool goldRush = room.event == WeeklyEvent::Gold;
    if (now >= room.goldenOrbAt && std::count_if(room.orbs.begin(), room.orbs.end(), [](const Orb &orb)
                                                 { return orb.golden; }) < (goldRush ? goldRushOrbs_ : 1))
    {
      Orb golden = spawnOrbLocked(room);
      golden.golden = true;
      golden.value = goldRush ? goldRushValue_ : goldenOrbValue_;
      golden.color = "#ffb300";
      room.orbs.push_back(std::move(golden));
      if (goldRush)
      {
        room.goldenOrbAt = now + std::chrono::seconds(goldRushIntervalSeconds_);
      }
      else
      {
        addEventLocked(roomCode, {.type = "golden", .text = "A golden orb appeared", .value = goldenOrbValue_});
      }
    }

    if (room.mode != GameMode::Crown && now >= room.zoneMovesAt)
    {
      room.zoneMovesAt = now + std::chrono::seconds(zoneMoveSeconds_);
      const World &world = worldFor(room);
      std::uniform_real_distribution<double> xdist(controlZoneRadius_ + 40.0, world.width() - controlZoneRadius_ - 40.0);
      std::uniform_real_distribution<double> ydist(controlZoneRadius_ + 40.0, world.height() - controlZoneRadius_ - 40.0);
      for (int attempt = 0; attempt < 80; ++attempt)
      {
        const double x = xdist(room.rng);
        const double y = ydist(room.rng);
        const bool near = distanceSq(x, y, room.zoneX, room.zoneY) < 420.0 * 420.0;
        const double clearance = controlZoneRadius_ + hazardRadius_ + 20.0;
        const bool dangerous = std::any_of(room.hazards.begin(), room.hazards.end(), [&](const Hazard &hazard)
                                           { return distanceSq(x, y, hazard.x, hazard.y) < clearance * clearance; });
        if (!near && !dangerous && !world.collides(x, y, controlZoneRadius_ * 0.6))
        {
          room.zoneX = x;
          room.zoneY = y;
          addEventLocked(roomCode, {.type = "zone_move", .text = "The control zone moved"});
          break;
        }
      }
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
    return rooms_.contains(roomCode) || rooms_.size() < limits_.maxActiveRooms;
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

  std::unordered_map<std::string, Player>::iterator GameServer::erasePlayerLocked(std::unordered_map<std::string, Player>::iterator it)
  {
    if (const auto room = rooms_.find(it->second.roomCode); room != rooms_.end())
    {
      if (room->second.run && !it->second.bot)
      {
        // Leaving ends the attempt with the points made so far.
        finishRunLocked(room->second, it->second);
      }
      if (room->second.crownHolder == it->first)
      {
        dropCrownLocked(room->second);
      }
      if (it->second.team >= 0 && !room->second.intermission)
      {
        room->second.teamCarry[static_cast<std::size_t>(it->second.team)] += it->second.score;
      }
    }
    return players_.erase(it);
  }

  void GameServer::erasePlayersLocked(const std::function<bool(const Player &)> &match)
  {
    for (auto it = players_.begin(); it != players_.end();)
    {
      it = match(it->second) ? erasePlayerLocked(it) : std::next(it);
    }
  }

  int GameServer::balancedTeamLocked(const std::string &roomCode, bool forBot) const
  {
    std::array<int, 2> humans{};
    std::array<int, 2> total{};
    for (const auto &[_, player] : players_)
    {
      if (player.roomCode == roomCode && player.team >= 0 && !player.detached())
      {
        ++total[static_cast<std::size_t>(player.team)];
        humans[static_cast<std::size_t>(player.team)] += player.bot ? 0 : 1;
      }
    }
    // Humans spread out over both sides first; bots only fill up the numbers.
    if (!forBot && humans[0] != humans[1])
    {
      return humans[0] < humans[1] ? 0 : 1;
    }
    return total[0] <= total[1] ? 0 : 1;
  }

  std::array<int, 2> GameServer::teamScoresLocked(const RoomState &room, const std::string &roomCode) const
  {
    std::array<int, 2> scores = room.teamCarry;
    for (const auto &[_, player] : players_)
    {
      if (player.roomCode == roomCode && player.team >= 0)
      {
        scores[static_cast<std::size_t>(player.team)] += player.score;
      }
    }
    return scores;
  }

  bool GameServer::isWinner(const RoomState &room, const Player &player)
  {
    return room.lastWinnerTeam >= 0 ? player.team == room.lastWinnerTeam : !room.lastWinnerId.empty() && player.id == room.lastWinnerId;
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

    if (now - room.roundStartedAt >= std::chrono::seconds(limits_.roundSeconds))
    {
      finishRoundLocked(room, now, roomCode);
    }
  }

  void GameServer::finishRoundLocked(RoomState &room, std::chrono::steady_clock::time_point now, const std::string &roomCode)
  {
    room.lastWinnerId.clear();
    room.lastWinnerName = "No winner";
    room.lastWinnerScore = 0;
    room.lastWinnerTeam = -1;

    if (room.mode == GameMode::Teams)
    {
      const auto scores = teamScoresLocked(room, roomCode);
      if (scores[0] != scores[1])
      {
        const std::size_t team = scores[0] > scores[1] ? 0 : 1;
        room.lastWinnerTeam = static_cast<int>(team);
        room.lastWinnerName = teamNames[team];
        room.lastWinnerScore = scores[team];
      }
    }
    else
    {
      const Player *best = nullptr;
      for (const auto &[_, player] : players_)
      {
        if (player.roomCode != roomCode || player.score <= 0)
        {
          continue;
        }
        // Ties go to whoever collected more, then to the earlier arrival.
        if (best == nullptr || player.score > best->score ||
            (player.score == best->score && (player.roundOrbPickups > best->roundOrbPickups ||
                                             (player.roundOrbPickups == best->roundOrbPickups && player.id < best->id))))
        {
          best = &player;
        }
      }
      if (best != nullptr)
      {
        room.lastWinnerId = best->id;
        room.lastWinnerName = best->name;
        room.lastWinnerScore = best->score;
      }
    }

    room.intermission = true;
    room.intermissionUntil = now + std::chrono::seconds(limits_.intermissionSeconds * (room.run ? runIntermissionFactor_ : 1));
    room.results = resultsJsonLocked(room, roomCode);
    room.voteOptions.clear();
    ++room.totalRoundsCompleted;
    ++totalRoundsCompleted_;
    if (room.run)
    {
      finishRunRoundLocked(room, roomCode);
      return;
    }
    for (const World &world : World::maps())
    {
      if (world.id() != worldFor(room).id())
      {
        room.voteOptions.push_back(world.id());
      }
    }
    for (auto &[_, player] : players_)
    {
      if (player.roomCode == roomCode)
      {
        player.mapVote.clear();
      }
    }
    recordRoundLocked(room, roomCode);
    stateDirty_ = !stateFile_.empty();
    addEventLocked(roomCode, {.type = "round_end",
                              .text = room.lastWinnerName + " won round " + std::to_string(room.roundNumber) + " with " + std::to_string(room.lastWinnerScore) + " points",
                              .actorId = room.lastWinnerId,
                              .actor = room.lastWinnerName,
                              .value = room.lastWinnerScore});
  }

  nlohmann::json GameServer::resultsJsonLocked(const RoomState &room, const std::string &roomCode) const
  {
    std::vector<const Player *> standings;
    for (const auto &[_, player] : players_)
    {
      if (player.roomCode == roomCode)
      {
        standings.push_back(&player);
      }
    }
    std::sort(standings.begin(), standings.end(), [](const Player *a, const Player *b)
              { return a->score != b->score ? a->score > b->score : a->name < b->name; });

    nlohmann::json rows = nlohmann::json::array();
    for (const Player *standing : standings)
    {
      const Player &player = *standing;
      nlohmann::json row = {
          {"id", player.id},
          {"name", player.name},
          {"color", player.color},
          {"skin", player.skin},
          {"bot", player.bot},
          {"score", player.score},
          {"orbs", player.roundOrbPickups},
          {"steals", player.roundSteals},
          {"zone", player.roundControlZonePoints},
          {"crown", player.roundCrownPoints},
          {"winner", isWinner(room, player)}};
      if (player.team >= 0)
      {
        row["team"] = player.team;
      }
      rows.push_back(std::move(row));
    }

    nlohmann::json awards = nlohmann::json::array();
    const auto award = [&](const char *key, int Player::*stat)
    {
      const auto best = std::max_element(standings.begin(), standings.end(), [stat](const Player *a, const Player *b)
                                         { return a->*stat < b->*stat; });
      if (best != standings.end() && (*best)->*stat > 0)
      {
        awards.push_back({{"key", key}, {"id", (*best)->id}, {"name", (*best)->name}, {"value", (*best)->*stat}});
      }
    };
    award("collector", &Player::roundOrbPickups);
    award("thief", &Player::roundSteals);
    if (room.mode == GameMode::Crown)
    {
      award("crown", &Player::roundCrownPoints);
    }
    else
    {
      award("zone", &Player::roundControlZonePoints);
    }
    return {{"standings", std::move(rows)}, {"awards", std::move(awards)}};
  }

  void GameServer::startNextRoundLocked(RoomState &room, std::chrono::steady_clock::time_point now, const std::string &roomCode)
  {
    if (room.run)
    {
      const auto human = std::find_if(players_.begin(), players_.end(), [&roomCode](const auto &entry)
                                      { return !entry.second.bot && entry.second.roomCode == roomCode; });
      beginRunRoundLocked(room, human == players_.end() ? "" : human->second.owner);
      // The same bots return in the same places once the person has theirs.
      removeBotsLocked(roomCode);
    }

    std::unordered_map<std::string, int> votes;
    for (const auto &[_, player] : players_)
    {
      if (player.roomCode == roomCode && !player.mapVote.empty())
      {
        ++votes[player.mapVote];
      }
    }
    int most = 0;
    for (const auto &[_, count] : votes)
    {
      most = std::max(most, count);
    }
    std::vector<std::string> favourites;
    std::copy_if(room.voteOptions.begin(), room.voteOptions.end(), std::back_inserter(favourites), [&](const std::string &id)
                 { return votes[id] == most; });
    if (!favourites.empty())
    {
      std::uniform_int_distribution<std::size_t> pick(0, favourites.size() - 1);
      room.map = World::indexOf(favourites[pick(room.rng)]) % World::maps().size();
    }

    room.intermission = false;
    room.results = nullptr;
    room.voteOptions.clear();
    room.roundStartedAt = now;
    room.roundId = makeResumeToken();
    ++room.roundNumber;
    resetRoomObjectsLocked(room, now);

    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode)
      {
        continue;
      }
      const auto [x, y] = worldFor(room).randomSpawn(room.rng);
      player.x = x;
      player.y = y;
      player.score = 0;
      player.orbQuestProgress = 0;
      player.combo = 0;
      player.sharedScore.clear();
      player.mapVote.clear();
      player.controlCarry = player.hazardCarry = player.crownCarry = 0.0;
      player.input = {};
      player.vx = player.vy = 0.0;
      player.speedBoostUntil = player.doubleUntil = player.slowedUntil = player.comboUntil = now;
      player.dashReadyAt = player.shieldUntil = player.shieldReadyAt = player.magnetUntil = player.magnetReadyAt = now;
      player.roundOrbPickups = player.roundPowerups = player.roundQuests = 0;
      player.roundControlZonePoints = player.roundHazardDamage = player.roundAbilitiesUsed = 0;
      player.roundSteals = player.roundCrownPoints = 0;
      player.facingX = 1.0;
      player.facingY = 0.0;
    }

    addEventLocked(roomCode, {.type = "round_start", .text = "Round " + std::to_string(room.roundNumber) + " started", .target = worldFor(room).id(), .value = static_cast<int>(room.roundNumber)});
  }

  void GameServer::collectOrbLocked(RoomState &room, Player &player, const Orb &orb, std::chrono::steady_clock::time_point now)
  {
    player.combo = now < player.comboUntil ? player.combo + 1 : 1;
    player.comboUntil = now + std::chrono::milliseconds(comboWindowMs_);
    const int multiplier = (room.frenzy ? 2 : 1) * (now < player.doubleUntil ? 2 : 1);
    const int points = orb.value * multiplier + std::min(player.combo - 1, comboMaxBonus_);
    player.score += points;
    ++player.orbQuestProgress;
    ++player.roundOrbPickups;
    ++totalOrbPickups_;
    // During a gold rush stars are ordinary: no announcement, no pause.
    if (orb.golden && room.event != WeeklyEvent::Gold)
    {
      room.goldenOrbAt = now + std::chrono::seconds(goldenOrbIntervalSeconds_);
      addEventLocked(player.roomCode, {.type = "golden_taken", .text = player.name + " took the golden orb +" + std::to_string(points), .actorId = player.id, .actor = player.name, .value = points});
    }
    if (player.orbQuestProgress >= orbQuestGoal_)
    {
      player.orbQuestProgress = 0;
      player.score += orbQuestReward_;
      ++player.roundQuests;
      ++totalQuestsCompleted_;
      addEventLocked(player.roomCode, {.type = "quest", .text = player.name + " completed Orb Run +" + std::to_string(orbQuestReward_), .actorId = player.id, .actor = player.name, .value = orbQuestReward_});
    }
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
      for (std::size_t i = 0; i < room.orbs.size(); ++i)
      {
        Orb &orb = room.orbs[i];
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

        if (distanceSq(player.x, player.y, orb.x, orb.y) > pickupRadiusSq)
        {
          continue;
        }
        collectOrbLocked(room, player, orb, now);
        if (orb.golden)
        {
          // Golden orbs are extra; ordinary ones keep the floor stocked.
          room.orbs.erase(room.orbs.begin() + static_cast<std::ptrdiff_t>(i));
          --i;
        }
        else
        {
          orb = spawnOrbLocked(room);
        }
      }
    }
  }

  void GameServer::applyPowerupLocked(Player &player, const Powerup &powerup, std::chrono::steady_clock::time_point now)
  {
    ++player.roundPowerups;
    ++totalPowerupsSinceStart_;
    if (powerup.kind == "double")
    {
      player.doubleUntil = now + std::chrono::milliseconds(doublePointsMs_);
    }
    else if (powerup.kind == "frost")
    {
      for (auto &[_, rival] : players_)
      {
        const bool ally = player.team >= 0 && rival.team == player.team;
        if (&rival == &player || ally || rival.roomCode != player.roomCode || rival.detached() || now < rival.shieldUntil)
        {
          continue;
        }
        if (distanceSq(player.x, player.y, rival.x, rival.y) <= frostRadius_ * frostRadius_)
        {
          rival.slowedUntil = now + std::chrono::milliseconds(frostMs_);
        }
      }
    }
    else
    {
      player.speedBoostUntil = now + std::chrono::milliseconds(speedBoostMs_);
    }
    addEventLocked(player.roomCode, {.type = "powerup", .text = player.name + " grabbed " + powerup.kind, .actorId = player.id, .actor = player.name, .target = powerup.kind});
  }

  void GameServer::handlePowerupPickupsLocked(RoomState &room, const std::string &roomCode)
  {
    const double pickupRadius = World::playerRadius + powerupRadius_;
    const auto now = std::chrono::steady_clock::now();
    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || player.detached())
      {
        continue;
      }
      for (auto &powerup : room.powerups)
      {
        if (distanceSq(player.x, player.y, powerup.x, powerup.y) <= pickupRadius * pickupRadius)
        {
          applyPowerupLocked(player, powerup, now);
          powerup = spawnPowerupLocked(room);
        }
      }
    }
  }

  void GameServer::handleHazardsLocked(RoomState &room, const std::string &roomCode, double dt)
  {
    const auto now = std::chrono::steady_clock::now();
    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || player.detached())
      {
        continue;
      }

      const bool exposed = std::any_of(room.hazards.begin(), room.hazards.end(), [&player](const Hazard &hazard)
                                       { const double radius = hazard.radius + World::playerRadius;
                                         return distanceSq(player.x, player.y, hazard.x, hazard.y) <= radius * radius; });
      if (!exposed || now < player.shieldUntil)
      {
        player.hazardCarry = 0.0;
        continue;
      }

      player.hazardCarry += dt * hazardPenaltyPerSecond_;
      const int wholeDamage = static_cast<int>(player.hazardCarry);
      player.hazardCarry -= wholeDamage;
      const int appliedDamage = std::min(player.score, wholeDamage);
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
        addEventLocked(player.roomCode, {.type = "hazard", .text = player.name + " hit a danger zone -" + std::to_string(appliedDamage), .actorId = player.id, .actor = player.name, .value = appliedDamage});
      }
    }
  }

  void GameServer::handleControlZoneLocked(RoomState &room, const std::string &roomCode, double dt)
  {
    std::vector<Player *> occupants;
    for (auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || player.detached())
      {
        continue;
      }
      if (distanceSq(player.x, player.y, room.zoneX, room.zoneY) > controlZoneRadius_ * controlZoneRadius_)
      {
        player.controlCarry = 0.0;
        continue;
      }
      occupants.push_back(&player);
    }

    // The zone pays only while uncontested: one player, or one team, inside.
    const bool contested = std::any_of(occupants.begin(), occupants.end(), [&occupants](const Player *player)
                                       { return player != occupants.front() && (player->team < 0 || player->team != occupants.front()->team); });
    if (contested)
    {
      for (Player *player : occupants)
      {
        player->controlCarry = 0.0;
      }
      return;
    }

    for (Player *holder : occupants)
    {
      holder->controlCarry += dt * controlPointsPerSecond_;
      const int wholePoints = static_cast<int>(holder->controlCarry);
      if (wholePoints > 0)
      {
        holder->score += wholePoints;
        holder->roundControlZonePoints += wholePoints;
        holder->controlCarry -= wholePoints;
        totalControlZonePoints_ += static_cast<std::uint64_t>(wholePoints);
      }
    }
  }

  void GameServer::dropCrownLocked(RoomState &room)
  {
    if (const auto holder = players_.find(room.crownHolder); holder != players_.end())
    {
      room.crownX = holder->second.x;
      room.crownY = holder->second.y;
      if (worldFor(room).collides(room.crownX, room.crownY))
      {
        // Dropped by a shielded player inside an obstacle: nobody could reach it.
        room.crownX = controlZoneX_;
        room.crownY = controlZoneY_;
      }
    }
    room.crownHolder.clear();
  }

  void GameServer::handleCrownLocked(RoomState &room, const std::string &roomCode, double dt)
  {
    if (!room.crownHolder.empty())
    {
      const auto holder = players_.find(room.crownHolder);
      if (holder == players_.end() || holder->second.detached())
      {
        dropCrownLocked(room);
        return;
      }
      Player &player = holder->second;
      player.crownCarry += dt * crownPointsPerSecond_;
      const int wholePoints = static_cast<int>(player.crownCarry);
      player.crownCarry -= wholePoints;
      player.score += wholePoints;
      player.roundCrownPoints += wholePoints;
      return;
    }

    const double reach = World::playerRadius + crownPickupRadius_;
    for (auto &[id, player] : players_)
    {
      if (player.roomCode == roomCode && !player.detached() && distanceSq(player.x, player.y, room.crownX, room.crownY) <= reach * reach)
      {
        room.crownHolder = id;
        player.crownCarry = 0.0;
        addEventLocked(roomCode, {.type = "crown", .text = player.name + " picked up the crown", .actorId = player.id, .actor = player.name});
        return;
      }
    }
  }

  void GameServer::applyDashLocked(Player &player, std::chrono::steady_clock::time_point now)
  {
    double dx = player.facingX;
    double dy = player.facingY;
    const double len = std::sqrt(dx * dx + dy * dy);
    dx = len > 0.0 ? dx / len : 1.0;
    dy = len > 0.0 ? dy / len : 0.0;

    const World &world = worldFor(roomStateLocked(player.roomCode));
    const bool phasing = now < player.shieldUntil;
    constexpr int steps = 8;
    const double step = dashDistance_ / static_cast<double>(steps);
    for (int i = 0; i < steps; ++i)
    {
      double candidateX = player.x + dx * step;
      double candidateY = player.y + dy * step;
      world.clampToBounds(candidateX, candidateY);
      if (!phasing && world.collides(candidateX, candidateY))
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
    RoomState &room = roomStateLocked(dasher.roomCode);
    const World &world = worldFor(room);

    for (auto &[_, victim] : players_)
    {
      if (&victim == &dasher || victim.roomCode != dasher.roomCode || victim.detached() ||
          (dasher.team >= 0 && victim.team == dasher.team) ||
          now < victim.bumpProtectedUntil || now < victim.shieldUntil ||
          distanceSq(dasher.x, dasher.y, victim.x, victim.y) > bumpRadius * bumpRadius)
      {
        continue;
      }

      victim.bumpProtectedUntil = now + std::chrono::milliseconds(bumpProtectionMs_);
      double knockedX = victim.x + dasher.facingX * bumpKnockback_;
      double knockedY = victim.y + dasher.facingY * bumpKnockback_;
      world.clampToBounds(knockedX, knockedY);
      if (!world.collides(knockedX, knockedY))
      {
        victim.x = knockedX;
        victim.y = knockedY;
      }

      const bool tookCrown = room.crownHolder == victim.id;
      if (tookCrown)
      {
        room.crownHolder = dasher.id;
        dasher.crownCarry = 0.0;
        addEventLocked(dasher.roomCode, {.type = "crown_steal", .text = dasher.name + " took the crown from " + victim.name, .actorId = dasher.id, .actor = dasher.name, .target = victim.name});
      }
      const int steal = std::min(victim.score, std::max(bumpMinSteal_, victim.score / 10));
      if (steal > 0)
      {
        victim.score -= steal;
        dasher.score += steal;
      }
      if (steal > 0 || tookCrown)
      {
        ++dasher.roundSteals;
        ++totalBumpsSinceStart_;
      }
      if (steal > 0)
      {
        addEventLocked(dasher.roomCode, {.type = "bump", .text = dasher.name + " bumped " + victim.name + " and stole " + std::to_string(steal), .actorId = dasher.id, .actor = dasher.name, .target = victim.name, .value = steal});
      }
    }
  }

  void GameServer::addEventLocked(const std::string &roomCode, GameEvent event)
  {
    RoomState &room = roomStateLocked(roomCode);
    event.id = room.nextEventNumber++;
    event.timestamp = isoTimestampUtc();
    room.eventHistory.push_back(std::move(event));
    while (room.eventHistory.size() > 24)
    {
      room.eventHistory.pop_front();
    }
  }

  std::string GameServer::randomColor(std::mt19937 &rng)
  {
    std::uniform_int_distribution<std::size_t> dist(0, playerColors.size() - 1);
    return std::string(playerColors[dist(rng)]);
  }

  GameServer::Orb GameServer::spawnOrbLocked(RoomState &room)
  {
    const World &world = worldFor(room);
    std::uniform_real_distribution<double> xdist(40.0, world.width() - 40.0);
    std::uniform_real_distribution<double> ydist(40.0, world.height() - 40.0);
    std::uniform_int_distribution<int> valueDist(0, 9);

    Orb orb;
    orb.id = "o-" + std::to_string(room.nextOrbNumber++);
    orb.value = valueDist(room.rng) == 0 ? 15 : 5;
    orb.color = orb.value > 5 ? "#ffffff" : "#dcff3c";

    for (int attempt = 0; attempt < 120; ++attempt)
    {
      const double x = xdist(room.rng);
      const double y = ydist(room.rng);
      if (!world.collides(x, y, orbRadius_ + 8.0))
      {
        orb.x = x;
        orb.y = y;
        return orb;
      }
    }

    orb.x = world.width() * 0.5;
    orb.y = world.height() * 0.5;
    return orb;
  }

  GameServer::Powerup GameServer::spawnPowerupLocked(RoomState &room)
  {
    struct Kind
    {
      std::string_view id;
      std::string_view color;
      double seconds;
    };
    static constexpr std::array<Kind, 3> kinds{{
        {"speed", "#ffd93b", speedBoostMs_ / 1000.0}, {"double", "#ff6ec7", doublePointsMs_ / 1000.0}, {"frost", "#8fe9ff", frostMs_ / 1000.0}}};
    const World &world = worldFor(room);
    std::uniform_real_distribution<double> xdist(60.0, world.width() - 60.0);
    std::uniform_real_distribution<double> ydist(60.0, world.height() - 60.0);
    std::uniform_int_distribution<std::size_t> kindDist(0, kinds.size() - 1);

    Powerup powerup;
    powerup.id = "u-" + std::to_string(room.nextPowerupNumber++);
    const Kind &kind = kinds[kindDist(room.rng)];
    powerup.kind = kind.id;
    powerup.color = kind.color;
    powerup.durationSeconds = kind.seconds;

    for (int attempt = 0; attempt < 120; ++attempt)
    {
      const double x = xdist(room.rng);
      const double y = ydist(room.rng);
      if (!world.collides(x, y, powerupRadius_ + 8.0))
      {
        powerup.x = x;
        powerup.y = y;
        return powerup;
      }
    }

    powerup.x = world.width() * 0.5;
    powerup.y = world.height() * 0.5;
    return powerup;
  }

  GameServer::Hazard GameServer::spawnHazardLocked(RoomState &room)
  {
    const World &world = worldFor(room);
    std::uniform_real_distribution<double> xdist(hazardRadius_ + 60.0, world.width() - hazardRadius_ - 60.0);
    std::uniform_real_distribution<double> ydist(hazardRadius_ + 60.0, world.height() - hazardRadius_ - 60.0);

    Hazard hazard;
    hazard.id = "h-" + std::to_string(room.nextHazardNumber++);
    hazard.radius = hazardRadius_;
    hazard.penaltyPerSecond = hazardPenaltyPerSecond_;

    const auto within = [](double x, double y, double ox, double oy, double limit)
    { return distanceSq(x, y, ox, oy) < limit * limit; };
    for (int attempt = 0; attempt < 200; ++attempt)
    {
      hazard.x = xdist(room.rng);
      hazard.y = ydist(room.rng);
      const double x = hazard.x;
      const double y = hazard.y;
      // Later attempts accept orbs nearby but never the zone or an obstacle.
      const bool strict = attempt < 120;
      if (world.collides(x, y, hazard.radius + 12.0) ||
          within(x, y, room.zoneX, room.zoneY, hazard.radius + controlZoneRadius_ + 40.0) ||
          std::any_of(room.hazards.begin(), room.hazards.end(), [&](const Hazard &other)
                      { return within(x, y, other.x, other.y, hazard.radius + other.radius + 95.0); }))
      {
        continue;
      }
      if (strict && (std::any_of(room.orbs.begin(), room.orbs.end(), [&](const Orb &orb)
                                 { return within(x, y, orb.x, orb.y, hazard.radius + orbRadius_ + 20.0); }) ||
                     std::any_of(room.powerups.begin(), room.powerups.end(), [&](const Powerup &powerup)
                                 { return within(x, y, powerup.x, powerup.y, hazard.radius + powerupRadius_ + 30.0); })))
      {
        continue;
      }
      break;
    }
    return hazard;
  }
}
