// Solo runs on a fixed court: the daily challenge and scores shared as links.
#include "GameServer.hpp"

#include <algorithm>
#include <random>
#include <string>
#include <utility>

#include "GameInternal.hpp"
#include "Protocol.hpp"
#include "Utils.hpp"
#include "Validation.hpp"

namespace arena
{
  using namespace detail;

  namespace
  {
    // Contains a character that sanitizeRoomCode never lets through, so no
    // join, watch request or query can name somebody's run.
    constexpr std::string_view runRoomPrefix = "run:";

    std::string makeScoreId()
    {
      static constexpr std::string_view alphabet = "abcdefghjkmnpqrstuvwxyz234567890";
      std::random_device random;
      std::string id;
      for (int i = 0; i < 10; ++i)
      {
        id.push_back(alphabet[random() % alphabet.size()]);
      }
      return id;
    }

    // Score ids are shorter than a day and never contain a dash.
    bool isDay(const std::string &seed)
    {
      return seed.find('-') != std::string::npos;
    }

    nlohmann::json scoreJson(const ScoreRecord &record)
    {
      return {{"name", record.name}, {"score", record.score}};
    }
  }

  bool GameServer::isRunRoom(const std::string &roomCode)
  {
    return roomCode.starts_with(runRoomPrefix);
  }

  std::string GameServer::makeRunRoomCode()
  {
    return std::string(runRoomPrefix) + makeResumeToken().substr(0, 16);
  }

  std::optional<GameServer::RunState> GameServer::findRunLocked(const std::string &challenge) const
  {
    RunState run;
    if (challenge == "daily")
    {
      const DailyChallenge daily = dailyChallenge(std::chrono::system_clock::now());
      run.seed = daily.day;
      run.mode = daily.mode;
      run.map = daily.map;
      return run;
    }
    const ScoreRecord *record = scores_.find(challenge);
    const auto mode = record ? modeFromId(record->mode) : std::nullopt;
    const std::size_t map = record ? World::indexOf(record->map) : World::maps().size();
    if (!mode || map >= World::maps().size())
    {
      return std::nullopt;
    }
    run.seed = record->seed;
    run.mode = *mode;
    run.map = map;
    run.linked = true;
    run.targetName = record->name;
    run.targetScore = record->score;
    return run;
  }

  void GameServer::beginRunRoundLocked(RoomState &room, const std::string &owner)
  {
    RunState &run = *room.run;
    room.mode = run.mode;
    room.map = run.map;
    room.botLevel = normalBotLevel;
    std::seed_seq seed(run.seed.begin(), run.seed.end());
    room.rng.seed(seed);

    const std::string today = utcDay(std::chrono::system_clock::now());
    run.official = run.seed == today && recordsReady_ && !owner.empty() && !scores_.attempted(today, owner) &&
                   attemptQuota_.take(room.ownerKey, today);
    if (run.official)
    {
      scores_.markAttempt(today, owner);
    }
    if (!run.linked && isDay(run.seed))
    {
      const auto leader = scores_.top(run.seed, 1);
      run.targetName = leader.empty() ? "" : leader.front()->name;
      run.targetScore = leader.empty() ? 0 : leader.front()->score;
    }
  }

  void GameServer::finishRunLocked(RoomState &room, Player &player)
  {
    RunState &run = *room.run;
    if (!std::exchange(run.official, false))
    {
      return;
    }
    if (!player.playedRound())
    {
      // Opening the challenge by mistake does not cost the attempt.
      scores_.clearAttempt(run.seed, player.owner);
      return;
    }
    player.sharedScore = recordScoreLocked(room, player, run.seed, run.seed);
  }

  void GameServer::finishRunRoundLocked(RoomState &room, const std::string &roomCode)
  {
    const auto human = std::find_if(players_.begin(), players_.end(), [&roomCode](const auto &entry)
                                    { return !entry.second.bot && entry.second.roomCode == roomCode; });
    if (human == players_.end())
    {
      return;
    }
    room.results["run"] = runJsonLocked(*room.run);
    finishRunLocked(room, human->second);
    if (const ScoreRecord *record = scores_.find(human->second.sharedScore))
    {
      room.results["run"]["id"] = record->id;
      room.results["run"]["rank"] = scores_.rank(*record);
      room.results["run"]["players"] = scores_.players(record->day);
    }
  }

  std::string GameServer::recordScoreLocked(const RoomState &room, const Player &player, const std::string &seed, const std::string &day)
  {
    ScoreRecord record;
    record.id = makeScoreId();
    record.seed = seed.empty() ? record.id : seed;
    record.mode = modeId(room.mode);
    record.map = worldFor(room).id();
    record.name = player.name;
    record.score = player.score;
    record.day = day;
    record.owner = day.empty() ? "" : player.owner;
    record.createdAt = isoTimestampUtc();
    const std::string id = record.id;
    if (!scores_.add(record))
    {
      return {};
    }
    if (persistence_)
    {
      persistence_->enqueue(std::move(record));
    }
    stateDirty_ = !stateFile_.empty();
    return id;
  }

  nlohmann::json GameServer::runJsonLocked(const RunState &run) const
  {
    nlohmann::json json = {{"official", run.official}};
    if (isDay(run.seed))
    {
      json["day"] = run.seed;
    }
    if (!run.targetName.empty())
    {
      json["target"] = {{"name", run.targetName}, {"score", run.targetScore}};
    }
    return json;
  }

  void GameServer::handleShare(ClientConnection *session)
  {
    nlohmann::json reply;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      Player *player = sessionPlayerLocked(session);
      if (player == nullptr)
      {
        return;
      }
      const RoomState &room = roomStateLocked(player->roomCode);
      if (!room.intermission || room.results.is_null() || !player->playedRound())
      {
        reply = errorMessage("nothing to share");
      }
      else
      {
        if (player->sharedScore.empty())
        {
          if (shareQuota_.take(session->addressKey, utcDay(std::chrono::system_clock::now())))
          {
            player->sharedScore = recordScoreLocked(room, *player, room.run ? room.run->seed : "", "");
          }
          else
          {
            ++totalRateLimitRejects_;
          }
        }
        reply = player->sharedScore.empty()
                    ? errorMessage("too many shared results")
                    : nlohmann::json{{"type", "shared"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", player->sharedScore}};
      }
    }
    send(session, reply);
  }

  void GameServer::handleReplay(ClientConnection *session)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (const Player *player = sessionPlayerLocked(session))
    {
      RoomState &room = roomStateLocked(player->roomCode);
      if (room.run && room.intermission)
      {
        room.intermissionUntil = std::chrono::steady_clock::now();
      }
    }
  }

  void GameServer::handleReserveName(ClientConnection *session, const nlohmann::json &message)
  {
    const auto field = [&message](const char *key)
    { return message.contains(key) && message[key].is_string() ? message[key].get<std::string>() : std::string{}; };
    const std::string name = sanitizeDisplayName(field("name"));
    const std::string owner = ownerFromCode(field("key")).value_or("");
    nlohmann::json reply;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!recordsReady_)
      {
        reply = errorMessage("reservations unavailable");
      }
      else if (!names_.ownedBy(name, owner) && !nameQuota_.take(session->addressKey, utcDay(std::chrono::system_clock::now())))
      {
        ++totalRateLimitRejects_;
        reply = errorMessage("too many reserved names");
      }
      else
      {
        const bool known = names_.ownedBy(name, owner);
        switch (names_.claim(name, owner))
        {
        case NameBook::Result::Reserved:
          reply = {{"type", "name_reserved"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"name", name}};
          if (!known)
          {
            if (persistence_)
            {
              persistence_->enqueue(NameClaim{name, owner});
            }
            stateDirty_ = !stateFile_.empty();
          }
          break;
        case NameBook::Result::Taken:
          reply = errorMessage("name reserved");
          break;
        case NameBook::Result::Unsuitable:
          reply = errorMessage("name cannot be reserved");
          break;
        case NameBook::Result::TooMany:
          reply = errorMessage("too many reserved names");
          break;
        }
      }
    }
    send(session, reply);
  }

  void GameServer::mergeStoredRecordsLocked()
  {
    if (recordsReady_)
    {
      return;
    }
    if (auto stored = persistence_->takeRecords())
    {
      for (const NameClaim &claim : stored->names)
      {
        names_.restore(claim);
      }
      for (ScoreRecord &record : stored->scores)
      {
        scores_.add(std::move(record));
      }
      recordsReady_ = true;
    }
  }

  nlohmann::json GameServer::dailyJson(const std::string &scoreId) const
  {
    const auto now = std::chrono::system_clock::now();
    const DailyChallenge daily = dailyChallenge(now);
    std::lock_guard<std::mutex> lock(mutex_);
    nlohmann::json entries = nlohmann::json::array();
    for (const ScoreRecord *record : scores_.top(daily.day, 10))
    {
      entries.push_back(scoreJson(*record));
      entries.back()["rank"] = entries.size();
    }
    nlohmann::json result = {
        {"service", "vix-arena"},
        {"day", daily.day},
        {"endsAt", isoTimestampUtc(daily.endsAt)},
        {"secondsRemaining", std::chrono::duration_cast<std::chrono::seconds>(daily.endsAt - now).count()},
        {"mode", modeId(daily.mode)},
        {"map", World::maps()[daily.map].id()},
        {"mapName", World::maps()[daily.map].name()},
        {"players", scores_.players(daily.day)},
        {"entries", std::move(entries)}};
    const std::string yesterday = utcDay(now - std::chrono::hours(24));
    if (const auto winner = scores_.top(yesterday, 1); !winner.empty())
    {
      result["yesterday"] = scoreJson(*winner.front());
      result["yesterday"]["players"] = scores_.players(yesterday);
    }
    if (const ScoreRecord *own = scores_.find(scoreId); own != nullptr && own->day == daily.day)
    {
      result["you"] = scoreJson(*own);
      result["you"]["rank"] = scores_.rank(*own);
    }
    return result;
  }

  std::optional<nlohmann::json> GameServer::challengeJson(const std::string &id) const
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const ScoreRecord *record = scores_.find(id);
    if (record == nullptr)
    {
      return std::nullopt;
    }
    nlohmann::json json = scoreJson(*record);
    json["id"] = record->id;
    json["mode"] = record->mode;
    json["map"] = record->map;
    if (const std::size_t map = World::indexOf(record->map); map < World::maps().size())
    {
      json["mapName"] = World::maps()[map].name();
    }
    json["createdAt"] = record->createdAt;
    if (isDay(record->seed))
    {
      json["day"] = record->seed;
      json["today"] = record->seed == utcDay(std::chrono::system_clock::now());
    }
    return json;
  }
}
