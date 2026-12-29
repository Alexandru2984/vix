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

  void GameServer::loadPersistentStateLocked()
  {
    if (stateFile_.empty() || !std::filesystem::exists(stateFile_))
    {
      return;
    }

    try
    {
      std::error_code sizeEc;
      const auto stateSize = std::filesystem::file_size(stateFile_, sizeEc);
      if (sizeEc)
      {
        std::cerr << "failed to inspect persistent state file " << stateFile_ << ": " << sizeEc.message() << '\n';
        return;
      }
      if (stateSize > maxPersistentStateBytes_)
      {
        std::cerr << "ignoring oversized persistent state file: " << stateFile_ << '\n';
        return;
      }

      std::ifstream in(stateFile_);
      if (!in)
      {
        return;
      }

      const nlohmann::json state = nlohmann::json::parse(in, nullptr, false);
      if (state.is_discarded() || !state.is_object())
      {
        std::cerr << "ignoring invalid persistent state: " << stateFile_ << '\n';
        return;
      }

      leaderboard_.clear();
      if (state.contains("leaderboard") && state.at("leaderboard").is_array())
      {
        for (const auto &item : state.at("leaderboard"))
        {
          if (!item.is_object() || !item.contains("name") || !item.at("name").is_string())
          {
            continue;
          }

          LeaderboardEntry entry;
          entry.name = sanitizeDisplayName(item.at("name").get<std::string>());
          if (entry.name.empty())
          {
            continue;
          }
          entry.rounds = jsonUInt(item, "rounds");
          entry.wins = jsonUInt(item, "wins");
          entry.totalScore = jsonUInt(item, "totalScore");
          entry.bestScore = std::max(0, jsonInt(item, "bestScore"));
          if (item.contains("lastPlayedAt") && item.at("lastPlayedAt").is_string())
          {
            entry.lastPlayedAt = item.at("lastPlayedAt").get<std::string>();
          }
          leaderboard_[entry.name] = std::move(entry);
          if (leaderboard_.size() >= maxPersistentLeaderboardEntries_)
          {
            break;
          }
        }
      }

      matchHistory_.clear();
      if (state.contains("matches") && state.at("matches").is_array())
      {
        for (const auto &item : state.at("matches"))
        {
          if (!item.is_object())
          {
            continue;
          }
          matchHistory_.push_back(item);
          if (matchHistory_.size() >= matchHistoryLimit_)
          {
            break;
          }
        }
      }

      // With a database configured, names and scores live only there.
      if (!persistence_ && state.contains("names") && state.at("names").is_array())
      {
        for (const auto &item : state.at("names"))
        {
          names_.restore({jsonString(item, "name"), jsonString(item, "owner")});
        }
      }
      if (!persistence_ && state.contains("scores") && state.at("scores").is_array())
      {
        for (const auto &item : state.at("scores"))
        {
          scores_.add({jsonString(item, "id"), jsonString(item, "seed"), jsonString(item, "mode"), jsonString(item, "map"),
                       sanitizeDisplayName(jsonString(item, "name")), std::max(0, jsonInt(item, "score")), jsonString(item, "day"),
                       jsonString(item, "owner"), jsonString(item, "createdAt")});
        }
      }
    }
    catch (const std::exception &e)
    {
      std::cerr << "failed to load persistent state from " << stateFile_ << ": " << e.what() << '\n';
    }
  }

  std::string GameServer::persistentStateLocked() const
  {
    if (stateFile_.empty())
    {
      return {};
    }
    nlohmann::json state = {
        {"schemaVersion", 1},
        {"service", "vix-arena"},
        {"updatedAt", isoTimestampUtc()},
        {"leaderboard", leaderboardJsonLocked(maxPersistentLeaderboardEntries_).at("entries")},
        {"matches", matchesJsonLocked(matchHistoryLimit_).at("matches")}};
    if (!persistence_)
    {
      state["names"] = nlohmann::json::array();
      for (const NameClaim &claim : names_.all())
      {
        state["names"].push_back({{"name", claim.name}, {"owner", claim.owner}});
      }
      state["scores"] = nlohmann::json::array();
      for (const ScoreRecord &record : scores_.newest(maxPersistentRecords_))
      {
        state["scores"].push_back({{"id", record.id}, {"seed", record.seed}, {"mode", record.mode}, {"map", record.map}, {"name", record.name},
                                   {"score", record.score}, {"day", record.day}, {"owner", record.owner}, {"createdAt", record.createdAt}});
      }
    }
    return state.dump(2) + '\n';
  }

  // Runs without the game mutex so a slow disk never stalls the simulation.
  void GameServer::writePersistentState(const std::string &payload) const
  {
    try
    {
      std::filesystem::create_directories(dataDir_);
      const std::filesystem::path tmp = stateFile_.string() + ".tmp";
      {
        std::ofstream out(tmp, std::ios::trunc);
        out << payload;
        if (!out.flush())
        {
          std::cerr << "failed to write persistent state temp file: " << tmp << '\n';
          return;
        }
      }
      std::filesystem::rename(tmp, stateFile_);
    }
    catch (const std::exception &e)
    {
      std::cerr << "failed to save persistent state to " << stateFile_ << ": " << e.what() << '\n';
    }
  }

  void GameServer::recordRoundLocked(RoomState &room, const std::string &roomCode)
  {
    if (humanCountLocked(roomCode) == 0 && botCountLocked(roomCode) == 0)
    {
      return;
    }

    const std::string endedAt = isoTimestampUtc();
    std::vector<nlohmann::json> participants;
    participants.reserve(players_.size());
    const MatchRecord dbRecord = matchRecordLocked(room, endedAt, roomCode);
    // Idle tabs would otherwise add rows every three minutes, forever.
    if (std::all_of(dbRecord.participants.begin(), dbRecord.participants.end(), [](const auto &participant)
                    { return participant.bot; }))
    {
      return;
    }

    for (const auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || (!player.bot && !player.playedRound()))
      {
        continue;
      }
      participants.push_back({
          {"id", player.id},
          {"name", player.name},
          {"score", player.score},
          {"bot", player.bot},
          {"winner", isWinner(room, player)},
          {"orbPickups", player.roundOrbPickups},
          {"powerups", player.roundPowerups},
          {"quests", player.roundQuests},
          {"controlZonePoints", player.roundControlZonePoints},
          {"hazardDamage", player.roundHazardDamage},
          {"abilitiesUsed", player.roundAbilitiesUsed},
      });

      if (!player.bot)
      {
        const std::string name = sanitizeDisplayName(player.name);
        if (name.empty())
        {
          continue;
        }
        LeaderboardEntry &entry = leaderboard_[name];
        entry.name = name;
        ++entry.rounds;
        if (isWinner(room, player))
        {
          ++entry.wins;
        }
        entry.totalScore += static_cast<std::uint64_t>(std::max(0, player.score));
        entry.bestScore = std::max(entry.bestScore, player.score);
        entry.lastPlayedAt = endedAt;
      }
    }
    pruneLeaderboardLocked();

    std::sort(participants.begin(), participants.end(), [](const nlohmann::json &left, const nlohmann::json &right)
              {
                const int leftScore = left.value("score", 0);
                const int rightScore = right.value("score", 0);
                if (leftScore != rightScore)
                  return leftScore > rightScore;
                return left.value("name", "") < right.value("name", "");
              });

    matchHistory_.push_front({
        {"round", room.roundNumber},
        {"room", roomCode},
        {"mode", modeId(room.mode)},
        {"map", worldFor(room).id()},
        {"endedAt", endedAt},
        {"winner", {
                       {"id", room.lastWinnerId},
                       {"name", room.lastWinnerName},
                       {"score", room.lastWinnerScore},
                   }},
        {"participants", participants},
    });
    while (matchHistory_.size() > matchHistoryLimit_)
    {
      matchHistory_.pop_back();
    }

    if (persistence_ && persistence_->enabled())
    {
      persistence_->enqueue(dbRecord);
    }
  }

  void GameServer::pruneLeaderboardLocked()
  {
    if (leaderboard_.size() <= maxPersistentLeaderboardEntries_)
    {
      return;
    }

    std::vector<LeaderboardEntry> entries;
    entries.reserve(leaderboard_.size());
    for (const auto &[_, entry] : leaderboard_)
    {
      entries.push_back(entry);
    }

    std::sort(entries.begin(), entries.end(), [](const LeaderboardEntry &left, const LeaderboardEntry &right)
              {
                if (left.wins != right.wins)
                  return left.wins > right.wins;
                if (left.bestScore != right.bestScore)
                  return left.bestScore > right.bestScore;
                if (left.totalScore != right.totalScore)
                  return left.totalScore > right.totalScore;
                return left.name < right.name;
              });

    leaderboard_.clear();
    const std::size_t keep = std::min(maxPersistentLeaderboardEntries_, entries.size());
    for (std::size_t i = 0; i < keep; ++i)
    {
      leaderboard_[entries[i].name] = std::move(entries[i]);
    }
  }

  MatchRecord GameServer::matchRecordLocked(const RoomState &room, const std::string &endedAt, const std::string &roomCode) const
  {
    MatchRecord record;
    record.roomCode = roomCode.empty() ? "public" : roomCode;
    record.round = room.roundNumber;
    record.endedAt = endedAt;
    record.winnerId = room.lastWinnerId;
    record.winnerName = room.lastWinnerName;
    record.winnerScore = room.lastWinnerScore;
    record.durationSeconds = limits_.roundSeconds;
    record.mode = modeId(room.mode);
    record.map = worldFor(room).id();
    record.participants.reserve(players_.size());

    for (const auto &[_, player] : players_)
    {
      if (player.roomCode != roomCode || (!player.bot && !player.playedRound()))
      {
        continue;
      }
      record.participants.push_back({
          player.id,
          player.name,
          player.bot,
          player.score,
          player.roundOrbPickups,
          player.roundPowerups,
          player.roundQuests,
          player.roundControlZonePoints,
          player.roundAbilitiesUsed,
          isWinner(room, player)});
    }

    std::sort(record.participants.begin(), record.participants.end(), [](const MatchParticipantRecord &left, const MatchParticipantRecord &right)
              {
                if (left.score != right.score)
                  return left.score > right.score;
                return left.name < right.name;
              });
    return record;
  }

  nlohmann::json GameServer::leaderboardJsonLocked(std::size_t limit, const std::string &roomCode, const std::string &since) const
  {
    std::unordered_map<std::string, LeaderboardEntry> roomEntries;
    const std::unordered_map<std::string, LeaderboardEntry> *source = &leaderboard_;
    if (!roomCode.empty() || !since.empty())
    {
      for (const auto &match : matchHistory_)
      {
        // ISO 8601 UTC timestamps order the same way as strings.
        if ((!roomCode.empty() && match.value("room", "public") != roomCode) || match.value("endedAt", "") < since || !match.contains("participants") || !match.at("participants").is_array())
        {
          continue;
        }
        const std::string endedAt = match.value("endedAt", "");
        for (const auto &participant : match.at("participants"))
        {
          if (participant.value("bot", false))
          {
            continue;
          }
          const std::string name = sanitizeDisplayName(participant.value("name", ""));
          if (name.empty())
          {
            continue;
          }
          LeaderboardEntry &entry = roomEntries[name];
          entry.name = name;
          ++entry.rounds;
          if (participant.value("winner", false))
          {
            ++entry.wins;
          }
          const int score = participant.value("score", 0);
          entry.totalScore += static_cast<std::uint64_t>(std::max(0, score));
          entry.bestScore = std::max(entry.bestScore, score);
          entry.lastPlayedAt = std::max(entry.lastPlayedAt, endedAt);
        }
      }
      source = &roomEntries;
    }

    std::vector<LeaderboardEntry> entries;
    entries.reserve(source->size());
    for (const auto &[_, entry] : *source)
    {
      entries.push_back(entry);
    }

    std::sort(entries.begin(), entries.end(), [](const LeaderboardEntry &left, const LeaderboardEntry &right)
              {
                if (left.wins != right.wins)
                  return left.wins > right.wins;
                if (left.bestScore != right.bestScore)
                  return left.bestScore > right.bestScore;
                if (left.totalScore != right.totalScore)
                  return left.totalScore > right.totalScore;
                return left.name < right.name;
              });

    nlohmann::json result = {
        {"service", "vix-arena"},
        {"source", "json"},
        {"room", roomCode.empty() ? nlohmann::json(nullptr) : nlohmann::json(roomCode)},
        {"updatedAt", isoTimestampUtc()},
        {"entries", nlohmann::json::array()},
    };
    const std::size_t count = std::min(limit, entries.size());
    for (std::size_t i = 0; i < count; ++i)
    {
      const auto &entry = entries[i];
      result["entries"].push_back({
          {"rank", i + 1},
          {"name", entry.name},
          {"rounds", entry.rounds},
          {"wins", entry.wins},
          {"totalScore", entry.totalScore},
          {"averageScore", entry.rounds == 0 ? 0.0 : static_cast<double>(entry.totalScore) / static_cast<double>(entry.rounds)},
          {"bestScore", entry.bestScore},
          {"lastPlayedAt", entry.lastPlayedAt},
      });
    }
    return result;
  }

  nlohmann::json GameServer::matchesJsonLocked(std::size_t limit, const std::string &roomCode) const
  {
    nlohmann::json result = {
        {"service", "vix-arena"},
        {"source", "json"},
        {"room", roomCode.empty() ? nlohmann::json(nullptr) : nlohmann::json(roomCode)},
        {"updatedAt", isoTimestampUtc()},
        {"matches", nlohmann::json::array()},
    };
    for (const auto &match : matchHistory_)
    {
      if (!roomCode.empty() && match.value("room", "public") != roomCode)
      {
        continue;
      }
      result["matches"].push_back(match);
      if (result["matches"].size() >= limit)
      {
        break;
      }
    }
    return result;
  }
}
