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

  nlohmann::json GameServer::snapshotLocked(std::uint64_t tick, std::uint64_t snapshotId, const std::string &roomCode) const
  {
    nlohmann::json players = nlohmann::json::array();
    for (const auto &[_, player] : players_)
    {
      if (player.roomCode == roomCode && !player.detached())
      {
        players.push_back(playerToJson(player));
      }
    }
    const RoomState *room = roomStateLocked(roomCode);
    const RoomState emptyRoom;
    const RoomState &roomRef = room ? *room : emptyRoom;

    return {
        {"type", "snapshot"},
        {"protocolVersion", protocolVersion},
        {"snapshotId", snapshotId},
        {"baseSnapshotId", nullptr},
        {"tick", tick},
        {"full", true},
        {"room", roomCode},
        {"players", players},
        {"orbs", orbsJsonLocked(roomRef)},
        {"powerups", powerupsJsonLocked(roomRef)},
        {"hazards", hazardsJsonLocked(roomRef)},
        {"controlZone", controlZoneJson(roomRef)},
        {"crown", crownJsonLocked(roomRef)},
        {"round", roundJsonLocked(roomRef, roomCode)},
        {"results", roomRef.results},
        {"events", eventsJsonLocked(roomRef)},
        {"serverTimeMs", unixTimeMs()},
        {"serverTime", isoTimestampUtc()}};
  }

  nlohmann::json GameServer::snapshotDeltaLocked(const nlohmann::json &current, const nlohmann::json &previous, std::uint64_t baseSnapshotId) const
  {
    nlohmann::json delta = {
        {"type", "snapshot_delta"},
        {"protocolVersion", protocolVersion},
        {"snapshotId", current.value("snapshotId", 0ULL)},
        {"baseSnapshotId", baseSnapshotId},
        {"tick", current.value("tick", 0ULL)},
        {"full", false},
        {"room", current.value("room", "public")},
        {"serverTimeMs", current.value("serverTimeMs", unixTimeMs())}};

    static constexpr std::pair<const char *, const char *> collections[] = {
        {"players", "removedPlayers"},
        {"orbs", "removedOrbs"},
        {"powerups", "removedPowerups"},
        {"hazards", "removedHazards"},
        {"events", "removedEvents"}};
    for (const auto &[key, removedKey] : collections)
    {
      auto [upserts, removed] = collectionDelta(current, previous, key);
      delta[key] = std::move(upserts);
      delta[removedKey] = std::move(removed);
    }

    // Sent only when changed; null means the object no longer exists.
    for (const char *key : {"controlZone", "crown", "round", "results"})
    {
      const auto before = previous.find(key);
      if (const auto &value = current.at(key); before == previous.end() || *before != value)
      {
        delta[key] = value;
      }
    }

    return delta;
  }

  nlohmann::json GameServer::orbsJsonLocked(const RoomState &room) const
  {
    nlohmann::json orbs = nlohmann::json::array();
    for (const auto &orb : room.orbs)
    {
      orbs.push_back({
          {"id", orb.id},
          {"x", roundCoordinate(orb.x)},
          {"y", roundCoordinate(orb.y)},
          {"value", orb.value},
          {"color", orb.color}});
      if (orb.golden)
      {
        orbs.back()["golden"] = true;
      }
    }
    return orbs;
  }

  nlohmann::json GameServer::powerupsJsonLocked(const RoomState &room) const
  {
    nlohmann::json powerups = nlohmann::json::array();
    for (const auto &powerup : room.powerups)
    {
      powerups.push_back({
          {"id", powerup.id},
          {"kind", powerup.kind},
          {"x", roundCoordinate(powerup.x)},
          {"y", roundCoordinate(powerup.y)},
          {"durationSeconds", powerup.durationSeconds},
          {"color", powerup.color}});
    }
    return powerups;
  }

  nlohmann::json GameServer::hazardsJsonLocked(const RoomState &room) const
  {
    nlohmann::json hazards = nlohmann::json::array();
    for (const auto &hazard : room.hazards)
    {
      hazards.push_back({
          {"id", hazard.id},
          {"x", roundCoordinate(hazard.x)},
          {"y", roundCoordinate(hazard.y)},
          {"radius", hazard.radius},
          {"penaltyPerSecond", hazard.penaltyPerSecond},
          {"color", hazard.color}});
    }
    return hazards;
  }

  nlohmann::json GameServer::controlZoneJson(const RoomState &room) const
  {
    if (room.mode == GameMode::Crown)
    {
      return nullptr;
    }
    return {
        {"x", roundCoordinate(room.zoneX)},
        {"y", roundCoordinate(room.zoneY)},
        {"radius", controlZoneRadius_},
        {"pointsPerSecond", controlPointsPerSecond_}};
  }

  nlohmann::json GameServer::crownJsonLocked(const RoomState &room) const
  {
    if (room.mode != GameMode::Crown)
    {
      return nullptr;
    }
    if (!room.crownHolder.empty())
    {
      return {{"holder", room.crownHolder}};
    }
    return {{"holder", nullptr}, {"x", roundCoordinate(room.crownX)}, {"y", roundCoordinate(room.crownY)}};
  }

  nlohmann::json GameServer::roundJsonLocked(const RoomState &room, const std::string &roomCode) const
  {
    const auto now = std::chrono::steady_clock::now();
    int secondsRemaining = 0;
    std::string phase = "active";

    if (room.intermission)
    {
      phase = "intermission";
      secondsRemaining = static_cast<int>(
          std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::seconds>(room.intermissionUntil - now).count()));
    }
    else
    {
      const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - room.roundStartedAt).count();
      secondsRemaining = static_cast<int>(std::max<std::int64_t>(0, limits_.roundSeconds - elapsed));
    }

    nlohmann::json round = {
        {"id", room.roundId},
        {"number", room.roundNumber},
        {"mode", modeId(room.mode)},
        {"map", worldFor(room).id()},
        {"botLevel", room.botLevel},
        {"phase", phase},
        {"secondsRemaining", secondsRemaining},
        {"durationSeconds", limits_.roundSeconds},
        {"intermissionSeconds", limits_.intermissionSeconds},
        {"lastWinner", {
                           {"id", room.lastWinnerId},
                           {"name", room.lastWinnerName},
                           {"score", room.lastWinnerScore},
                       }}};
    if (room.lastWinnerTeam >= 0)
    {
      round["lastWinner"]["team"] = room.lastWinnerTeam;
    }
    if (room.frenzy && !room.intermission)
    {
      round["frenzy"] = true;
    }
    if (room.run)
    {
      round["intermissionSeconds"] = limits_.intermissionSeconds * runIntermissionFactor_;
      round["run"] = runJsonLocked(*room.run);
    }
    if (room.event)
    {
      round["event"] = eventId(*room.event);
    }
    if (room.mode == GameMode::Teams)
    {
      round["teams"] = teamScoresLocked(room, roomCode);
    }
    if (room.intermission)
    {
      nlohmann::json votes = nlohmann::json::object();
      for (const std::string &option : room.voteOptions)
      {
        votes[option] = std::count_if(players_.begin(), players_.end(), [&](const auto &entry)
                                      { return entry.second.roomCode == roomCode && entry.second.mapVote == option; });
      }
      round["votes"] = std::move(votes);
    }
    return round;
  }

  nlohmann::json GameServer::eventsJsonLocked(const RoomState &room) const
  {
    nlohmann::json events = nlohmann::json::array();
    for (const auto &event : room.eventHistory)
    {
      events.push_back({
          {"id", event.id},
          {"type", event.type},
          {"text", event.text},
          {"timestamp", event.timestamp}});
      nlohmann::json &json = events.back();
      if (!event.actor.empty())
      {
        json["actor"] = event.actor;
      }
      if (!event.actorId.empty())
      {
        json["actorId"] = event.actorId;
      }
      if (!event.target.empty())
      {
        json["target"] = event.target;
      }
      if (event.value != 0)
      {
        json["value"] = event.value;
      }
    }
    return events;
  }

  std::vector<GameServer::SessionPtr> GameServer::liveSessionsLocked(const std::string &roomCode) const
  {
    std::vector<SessionPtr> sessions;
    sessions.reserve(players_.size() + spectators_.size());
    for (const auto &[_, player] : players_)
    {
      if (!roomCode.empty() && player.roomCode != roomCode)
      {
        continue;
      }
      if (auto s = player.session.lock())
      {
        sessions.push_back(std::move(s));
      }
    }
    // Spectators are not simulated players but still receive snapshots and
    // room broadcasts (chat, events) for the room they are watching.
    for (const auto &[_, weak] : spectators_)
    {
      if (auto s = weak.lock())
      {
        if (roomCode.empty() || s->roomCode == roomCode)
        {
          sessions.push_back(std::move(s));
        }
      }
    }
    return sessions;
  }

  std::size_t GameServer::spectatorCountLocked(const std::string &roomCode) const
  {
    std::size_t count = 0;
    for (const auto &[_, weak] : spectators_)
    {
      if (auto s = weak.lock())
      {
        if (s->roomCode == roomCode)
        {
          ++count;
        }
      }
    }
    return count;
  }

  GameServer::RoomSerializationJob GameServer::captureRoomBaselinesLocked(const std::vector<SessionPtr> &sessions, const std::shared_ptr<const nlohmann::json> &snapshot)
  {
    RoomSerializationJob job;
    job.snapshot = snapshot;
    job.clients.reserve(sessions.size());
    const std::uint64_t currentSnapshotId = snapshot->value("snapshotId", 0ULL);

    for (const auto &session : sessions)
    {
      if (!session)
      {
        continue;
      }

      SessionBaseline entry;
      entry.session = session;
      auto stateIt = sessionProtocol_.find(session.get());
      if (stateIt != sessionProtocol_.end())
      {
        ClientProtocolState &state = stateIt->second;
        entry.supportsDelta = state.supportsSnapshotDelta;
        entry.baselineId = state.lastSnapshotId;
        entry.baseline = state.lastSnapshot;
        // Advance the client's baseline to the snapshot it is about to receive.
        // This is only a pointer copy, so it stays cheap under the game mutex.
        state.lastSnapshotId = currentSnapshotId;
        state.lastSnapshot = snapshot;
      }
      job.clients.push_back(std::move(entry));
    }

    return job;
  }

  std::vector<GameServer::PreparedPayload> GameServer::serializeRoomPayloads(const RoomSerializationJob &job) const
  {
    std::vector<PreparedPayload> payloads;
    if (!job.snapshot)
    {
      return payloads;
    }
    payloads.reserve(job.clients.size());
    const std::string fullPayload = job.snapshot->dump();

    // Clients that acknowledged the same snapshot share an identical baseline,
    // so the delta to the current snapshot is the same for all of them. Memoize
    // the serialized delta by baseline id to turn O(clients) delta work into
    // O(distinct baselines), which is 1 in steady state.
    std::unordered_map<std::uint64_t, std::string> deltaByBaseline;

    for (const auto &client : job.clients)
    {
      if (!client.session)
      {
        continue;
      }

      std::string payload = fullPayload;
      if (client.supportsDelta && client.baselineId > 0 && client.baseline && client.baseline->is_object())
      {
        auto memo = deltaByBaseline.find(client.baselineId);
        if (memo == deltaByBaseline.end())
        {
          const nlohmann::json delta = snapshotDeltaLocked(*job.snapshot, *client.baseline, client.baselineId);
          memo = deltaByBaseline.emplace(client.baselineId, delta.dump()).first;
        }
        if (memo->second.size() < fullPayload.size())
        {
          payload = memo->second;
        }
      }

      payloads.emplace_back(client.session, std::move(payload));
    }

    return payloads;
  }

  std::vector<GameServer::PreparedPayload> GameServer::serializeJobs(std::vector<RoomSerializationJob> &jobs)
  {
    std::vector<PreparedPayload> out;
    if (jobs.empty())
    {
      return out;
    }

    // A single room (or no pool) is cheaper to serialize inline than to hand
    // off to workers.
    if (jobs.size() == 1 || serializationPool_.empty())
    {
      for (const auto &job : jobs)
      {
        auto part = serializeRoomPayloads(job);
        out.insert(out.end(), std::make_move_iterator(part.begin()), std::make_move_iterator(part.end()));
      }
      return out;
    }

    // Rooms are independent: serialize them in parallel across the pool and
    // block until every job finishes. Referenced locals outlive the wait.
    std::vector<std::vector<PreparedPayload>> results(jobs.size());
    std::latch done(static_cast<std::ptrdiff_t>(jobs.size()));
    {
      std::lock_guard<std::mutex> lk(serializationMutex_);
      for (std::size_t i = 0; i < jobs.size(); ++i)
      {
        serializationTasks_.push([this, &jobs, &results, &done, i]() {
          try
          {
            results[i] = serializeRoomPayloads(jobs[i]);
          }
          catch (...)
          {
            // A failed room leaves an empty payload set; never skip count_down.
          }
          done.count_down();
        });
      }
    }
    serializationCv_.notify_all();
    done.wait();

    std::size_t total = 0;
    for (const auto &result : results)
    {
      total += result.size();
    }
    out.reserve(total);
    for (auto &result : results)
    {
      out.insert(out.end(), std::make_move_iterator(result.begin()), std::make_move_iterator(result.end()));
    }
    return out;
  }

  void GameServer::startSerializationPool()
  {
    if (!serializationPool_.empty())
    {
      return;
    }
    const unsigned hw = std::thread::hardware_concurrency();
    std::size_t poolSize = hw > 4 ? hw / 2 : 2;
    poolSize = std::min<std::size_t>(std::max<std::size_t>(poolSize, 1), 8);

    {
      std::lock_guard<std::mutex> lk(serializationMutex_);
      serializationStop_ = false;
    }
    for (std::size_t i = 0; i < poolSize; ++i)
    {
      serializationPool_.emplace_back([this]() {
        for (;;)
        {
          std::function<void()> task;
          {
            std::unique_lock<std::mutex> lk(serializationMutex_);
            serializationCv_.wait(lk, [this]() { return serializationStop_ || !serializationTasks_.empty(); });
            if (serializationStop_ && serializationTasks_.empty())
            {
              return;
            }
            task = std::move(serializationTasks_.front());
            serializationTasks_.pop();
          }
          try
          {
            task();
          }
          catch (...)
          {
            // Workers never propagate; a failed task already counted down.
          }
        }
      });
    }
  }

  void GameServer::stopSerializationPool()
  {
    {
      std::lock_guard<std::mutex> lk(serializationMutex_);
      serializationStop_ = true;
    }
    serializationCv_.notify_all();
    for (auto &worker : serializationPool_)
    {
      if (worker.joinable())
      {
        worker.join();
      }
    }
    serializationPool_.clear();
    std::queue<std::function<void()>> empty;
    std::swap(serializationTasks_, empty);
  }
}
