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

  nlohmann::json GameServer::healthJson() const
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto detachedHumans = static_cast<std::size_t>(std::count_if(players_.begin(), players_.end(), [](const auto &entry)
                                                                       { return !entry.second.bot && entry.second.detached(); }));
    return {
        {"status", "ok"},
        {"service", "vix-arena"},
        {"players", players_.size()},
        {"humans", humanCountLocked()},
        {"detachedHumans", detachedHumans},
        {"bots", botCountLocked()},
        {"uptimeSeconds", uptimeSeconds(startedAt_)}};
  }

  nlohmann::json GameServer::readyJson() const
  {
    const PersistenceStatus persistenceStatus = persistence_ ? persistence_->status() : PersistenceStatus{};
    const bool persistenceReady = !persistenceStatus.configured || persistenceStatus.enabled;
    return {
        {"status", persistenceReady ? "ok" : "degraded"},
        {"service", "vix-arena"},
        {"ready", persistenceReady},
        {"persistence", {
                            {"postgresConfigured", persistenceStatus.configured},
                            {"postgresEnabled", persistenceStatus.enabled},
                            {"postgresSchemaVersion", persistenceStatus.schemaVersion},
                            {"postgresQueuedWrites", persistenceStatus.queuedWrites},
                            {"postgresFailedWrites", persistenceStatus.failedWrites},
                            {"postgresLastError", persistenceStatus.lastError.empty() ? "" : "see service logs"},
                        }}};
  }

  nlohmann::json GameServer::stateJson(const std::string &roomCode) const
  {
    const std::string roomCodeNormalized = roomCode.empty() ? "public" : sanitizeRoomCode(roomCode);
    std::lock_guard<std::mutex> lock(mutex_);
    const RoomState *room = roomStateLocked(roomCodeNormalized);
    const RoomState emptyRoom;
    const RoomState &roomRef = room ? *room : emptyRoom;
    std::size_t players = 0;
    std::size_t humans = 0;
    std::size_t bots = 0;
    for (const auto &[_, player] : players_)
    {
      if (player.roomCode != roomCodeNormalized || player.detached())
      {
        continue;
      }
      ++players;
      player.bot ? ++bots : ++humans;
    }
    return {
        {"service", "vix-arena"},
        {"room", roomCodeNormalized},
        {"players", players},
        {"humans", humans},
        {"bots", bots},
        {"world", worldSummary(worldFor(roomRef))},
        {"orbs", orbsJsonLocked(roomRef)},
        {"powerups", powerupsJsonLocked(roomRef)},
        {"hazards", hazardsJsonLocked(roomRef)},
        {"controlZone", controlZoneJson(roomRef)},
        {"crown", crownJsonLocked(roomRef)},
        {"round", roundJsonLocked(roomRef, roomCodeNormalized)},
        {"events", eventsJsonLocked(roomRef)}};
  }

  nlohmann::json GameServer::statsJson(const std::string &roomCode) const
  {
    const std::string roomCodeNormalized = roomCode.empty() ? "" : sanitizeRoomCode(roomCode);
    const bool roomScoped = !roomCodeNormalized.empty();
    std::vector<std::uint64_t> tickSamples;
    tickSamples.reserve(tickDurationSampleLimit_);
    const PersistenceStatus persistenceStatus = persistence_ ? persistence_->status() : PersistenceStatus{};
    std::lock_guard<std::mutex> lock(mutex_);
    tickSamples.assign(recentTickDurationsUs_.begin(), recentTickDurationsUs_.end());
    const RoomState *room = roomStateLocked(roomScoped ? roomCodeNormalized : "public");
    const std::uint64_t roundNumber = room ? room->roundNumber : 1;
    const std::size_t humanPlayers = roomScoped ? humanCountLocked(roomCodeNormalized) : humanCountLocked();
    const std::size_t botPlayers = roomScoped ? botCountLocked(roomCodeNormalized) : botCountLocked();
    const std::size_t connectedPlayers = roomScoped ? humanPlayers + botPlayers : players_.size();
    return {
        {"service", "vix-arena"},
        {"scope", roomScoped ? "room" : "global"},
        {"room", roomScoped ? nlohmann::json(roomCodeNormalized) : nlohmann::json(nullptr)},
        {"connectedPlayers", connectedPlayers},
        {"humanPlayers", humanPlayers},
        {"botPlayers", botPlayers},
        {"spectators", roomScoped ? spectatorCountLocked(roomCodeNormalized) : spectators_.size()},
        {"globalConnectedPlayers", players_.size()},
        {"globalHumanPlayers", humanCountLocked()},
        {"globalBotPlayers", botCountLocked()},
        {"maxPlayers", limits_.maxPlayersPerRoom},
        {"maxActiveRooms", limits_.maxActiveRooms},
        {"uptimeSeconds", uptimeSeconds(startedAt_)},
        {"tickRateTarget", tickRateTarget_},
        {"protocolVersion", protocolVersion},
        {"totalConnectionsSinceStart", totalConnections_},
        {"totalChatMessagesSinceStart", totalChatMessages_},
        {"totalOrbPickupsSinceStart", totalOrbPickups_},
        {"totalControlZonePointsSinceStart", totalControlZonePoints_},
        {"totalPowerupsSinceStart", totalPowerupsSinceStart_},
        {"totalHazardDamageSinceStart", totalHazardDamage_},
        {"totalQuestsCompletedSinceStart", totalQuestsCompleted_},
        {"totalBumpsSinceStart", totalBumpsSinceStart_},
        {"roundNumber", roundNumber},
        {"totalRoundsCompletedSinceStart", totalRoundsCompleted_},
        {"persistence", {
                            {"enabled", !stateFile_.empty() || persistenceStatus.enabled},
                            {"jsonFileEnabled", !stateFile_.empty()},
                            {"postgresConfigured", persistenceStatus.configured},
                            {"postgresEnabled", persistenceStatus.enabled},
                            {"postgresQueuedWrites", persistenceStatus.queuedWrites},
                            {"postgresSavedMatches", persistenceStatus.savedMatches},
                            {"postgresFailedWrites", persistenceStatus.failedWrites},
                            {"postgresSchemaVersion", persistenceStatus.schemaVersion},
                            {"postgresLastError", persistenceStatus.lastError.empty() ? "" : "see service logs"},
                            {"leaderboardEntries", leaderboard_.size()},
                            {"matchHistorySize", matchHistory_.size()},
                        }},
        {"totalTicksSinceStart", totalTicks_},
        {"tickDurationUs", {
                               {"p50", percentile(tickSamples, 50.0)},
                               {"p95", percentile(tickSamples, 95.0)},
                               {"p99", percentile(tickSamples, 99.0)},
                               {"max", maxTickDurationUs_},
                           }},
        {"websocket", {
                          {"activeConnections", sessionAbuse_.size()},
                          {"activeRemoteAddresses", addresses_.size()},
                          {"activeSpectators", spectators_.size()},
                          {"activeRooms", rooms_.size()},
                          {"maxPlayersPerRoom", limits_.maxPlayersPerRoom},
                          {"maxActiveRooms", limits_.maxActiveRooms},
                          {"benchmarkMaxPlayersPerRoom", limits_.benchmarkMaxPlayersPerRoom},
                          {"maxConnectionsPerIp", limits_.maxConnectionsPerIp},
                          {"maxRoomsPerIp", limits_.maxRoomsPerIp},
                          {"messageBurst", limits_.wsMessageBurst},
                          {"messageRefillPerSecond", limits_.wsMessageRefillPerSecond},
                          {"maxInvalidMessagesPerConnection", limits_.maxInvalidMessagesPerConnection},
                          {"benchmarkSourceIps", limits_.benchmarkSourceIps.size()},
                          {"benchmarkMaxConnectionsPerIp", limits_.benchmarkMaxConnectionsPerIp},
                          {"benchmarkMessageBurst", limits_.benchmarkWsMessageBurst},
                          {"benchmarkMessageRefillPerSecond", limits_.benchmarkWsMessageRefillPerSecond},
                          {"messagesReceived", totalMessagesReceived_.load()},
                          {"messageBytesReceived", totalMessageBytesReceived_.load()},
                          {"messagesSent", totalMessagesSent_.load()},
                          {"messageBytesSent", totalMessageBytesSent_.load()},
                          {"snapshotsSent", totalSnapshotsSent_.load()},
                          {"snapshotBytesSent", totalSnapshotBytesSent_.load()},
                          {"snapshotDeltasSent", totalSnapshotDeltasSent_.load()},
                          {"snapshotDeltaBytesSent", totalSnapshotDeltaBytesSent_.load()},
                          {"rejectedMessages", totalRejectedMessages_.load()},
                          {"rateLimitRejects", totalRateLimitRejects_.load()},
                          {"rejectedConnections", totalRejectedConnections_.load()},
                          {"protocolViolations", totalProtocolViolations_.load()},
                          {"sendFailures", totalSendFailures_.load()},
                      }}};
  }

  nlohmann::json GameServer::roomsJson() const
  {
    std::lock_guard<std::mutex> lock(mutex_);
    struct RoomCounts
    {
      int players{0};
      int humans{0};
      int bots{0};
    };

    nlohmann::json officialRooms = nlohmann::json::array();
    std::unordered_map<std::string, RoomCounts> rooms;
    for (const auto &[_, player] : players_)
    {
      if (player.detached())
      {
        continue;
      }
      auto &room = rooms[player.roomCode.empty() ? "public" : player.roomCode];
      ++room.players;
      if (player.bot)
      {
        ++room.bots;
      }
      else
      {
        ++room.humans;
      }
    }

    // Official rooms are always offered, even while nobody is inside.
    for (const auto &info : gameModes)
    {
      const std::string code(info.officialRoom);
      const RoomCounts counts = rooms.contains(code) ? rooms.at(code) : RoomCounts{};
      const RoomState *state = roomStateLocked(code);
      officialRooms.push_back({
          {"code", code},
          {"mode", info.id},
          {"map", worldFor(state ? *state : RoomState{}).id()},
          {"listed", true},
          {"players", counts.players},
          {"humans", counts.humans},
          {"bots", counts.bots},
      });
    }

    RoomCounts privateCounts;
    std::size_t privateRooms = 0;
    nlohmann::json result = {
        {"service", "vix-arena"},
        {"updatedAt", isoTimestampUtc()},
        {"activeRooms", rooms.size()},
        {"listedRooms", 0},
        {"hiddenRooms", 0},
        {"rooms", std::move(officialRooms)},
    };
    for (const auto &[code, room] : rooms)
    {
      if (officialRoomMode(code))
      {
        continue;
      }

      ++privateRooms;
      privateCounts.players += room.players;
      privateCounts.humans += room.humans;
      privateCounts.bots += room.bots;
    }

    if (privateRooms > 0)
    {
      result["rooms"].push_back({
          {"code", nullptr},
          {"label", privateRooms == 1 ? "private room" : "private rooms"},
          {"listed", false},
          {"roomCount", privateRooms},
          {"players", privateCounts.players},
          {"humans", privateCounts.humans},
          {"bots", privateCounts.bots},
      });
    }
    result["listedRooms"] = std::count_if(result["rooms"].begin(), result["rooms"].end(), [](const nlohmann::json &room)
                                          { return room.value("listed", false); });
    result["hiddenRooms"] = privateRooms;
    if (limits_.weeklyEvent == "auto")
    {
      const auto now = std::chrono::system_clock::now();
      const EventWindow window = eventWindow(now);
      result["event"] = {{"id", eventId(window.event)},
                         {"active", window.active(now)},
                         {"startsAt", isoTimestampUtc(window.startsAt)},
                         {"endsAt", isoTimestampUtc(window.endsAt)}};
    }
    else if (const auto event = currentEvent())
    {
      result["event"] = {{"id", eventId(*event)}, {"active", true}, {"startsAt", nullptr}, {"endsAt", nullptr}};
    }
    std::sort(result["rooms"].begin(), result["rooms"].end(), [](const nlohmann::json &left, const nlohmann::json &right)
              {
                if (left.value("listed", false) != right.value("listed", false))
                  return left.value("listed", false);
                const std::string leftCode = left.contains("code") && left.at("code").is_string() ? left.at("code").get<std::string>() : "";
                const std::string rightCode = right.contains("code") && right.at("code").is_string() ? right.at("code").get<std::string>() : "";
                return leftCode < rightCode;
              });
    return result;
  }

  nlohmann::json GameServer::cachedQuery(const std::string &key, const std::function<nlohmann::json()> &query) const
  {
    // Aggregates scan the whole match table; one result serves every visitor
    // for a few seconds. Holding the lock also collapses concurrent misses.
    std::lock_guard<std::mutex> lock(queryCacheMutex_);
    const auto now = std::chrono::steady_clock::now();
    if (const auto hit = queryCache_.find(key); hit != queryCache_.end() && now < hit->second.expiresAt)
    {
      return hit->second.value;
    }
    nlohmann::json value = query();
    if (queryCache_.size() >= queryCacheLimit_)
    {
      queryCache_.clear();
    }
    queryCache_[key] = {now + std::chrono::seconds(queryCacheSeconds_), value};
    return value;
  }

  nlohmann::json GameServer::leaderboardJson(const std::string &roomCode, int days) const
  {
    const std::string room = roomCode.empty() ? "" : sanitizeRoomCode(roomCode);
    if (persistence_ && persistence_->enabled())
    {
      try
      {
        return cachedQuery("leaderboard:" + std::to_string(days) + ':' + room, [&]
                           { return persistence_->leaderboardJson(10, room, days); });
      }
      catch (const std::exception &e)
      {
        std::cerr << "PostgreSQL leaderboard read failed, falling back to JSON state: " << e.what() << '\n';
      }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    return leaderboardJsonLocked(10, room, days > 0 ? isoTimestampUtc(std::chrono::system_clock::now() - std::chrono::hours(24 * days)) : "");
  }

  nlohmann::json GameServer::matchesJson(const std::string &roomCode) const
  {
    const std::string room = roomCode.empty() ? "" : sanitizeRoomCode(roomCode);
    nlohmann::json result;
    if (persistence_ && persistence_->enabled())
    {
      try
      {
        result = cachedQuery("matches:" + room, [&]
                             { return persistence_->matchesJson(20, room); });
      }
      catch (const std::exception &e)
      {
        std::cerr << "PostgreSQL matches read failed, falling back to JSON state: " << e.what() << '\n';
      }
    }
    if (result.is_null())
    {
      std::lock_guard<std::mutex> lock(mutex_);
      result = matchesJsonLocked(20, room);
    }
    if (room.empty())
    {
      // A room code is the invitation to that room. Only callers that already
      // name a room may see it; the global history must not hand codes out.
      for (auto &match : result.at("matches"))
      {
        const bool listed = officialRoomMode(match.value("room", "public")).has_value();
        match["private"] = !listed;
        if (!listed)
        {
          match["room"] = nullptr;
        }
      }
    }
    return result;
  }

  std::string GameServer::metricsText() const
  {
    std::vector<std::uint64_t> tickSamples;
    std::size_t connectedPlayers = 0;
    std::size_t humanPlayers = 0;
    std::size_t botPlayers = 0;
    std::uint64_t uptime = 0;
    std::uint64_t totalTicks = 0;
    std::uint64_t maxTickDurationUs = 0;
    std::uint64_t totalConnections = 0;
    std::uint64_t totalChatMessages = 0;
    std::uint64_t totalOrbPickups = 0;
    std::uint64_t totalPowerups = 0;
    std::uint64_t totalQuests = 0;
    std::uint64_t totalBumps = 0;
    std::uint64_t totalRounds = 0;
    std::uint64_t totalControlPoints = 0;
    std::uint64_t totalHazardDamage = 0;
    std::size_t leaderboardEntries = 0;
    std::size_t matchHistorySize = 0;
    std::size_t activeWsConnections = 0;
    std::size_t activeRemoteAddresses = 0;
    PersistenceStatus persistenceStatus = persistence_ ? persistence_->status() : PersistenceStatus{};

    {
      std::lock_guard<std::mutex> lock(mutex_);
      connectedPlayers = players_.size();
      humanPlayers = humanCountLocked();
      botPlayers = botCountLocked();
      uptime = static_cast<std::uint64_t>(uptimeSeconds(startedAt_));
      totalTicks = totalTicks_;
      maxTickDurationUs = maxTickDurationUs_;
      totalConnections = totalConnections_;
      totalChatMessages = totalChatMessages_;
      totalOrbPickups = totalOrbPickups_;
      totalPowerups = totalPowerupsSinceStart_;
      totalQuests = totalQuestsCompleted_;
      totalBumps = totalBumpsSinceStart_;
      totalRounds = totalRoundsCompleted_;
      totalControlPoints = totalControlZonePoints_;
      totalHazardDamage = totalHazardDamage_;
      leaderboardEntries = leaderboard_.size();
      matchHistorySize = matchHistory_.size();
      activeWsConnections = sessionAbuse_.size();
      activeRemoteAddresses = addresses_.size();
      tickSamples.assign(recentTickDurationsUs_.begin(), recentTickDurationsUs_.end());
    }

    std::ostringstream out;
    appendMetric(out, "vix_arena_up", "Service health, 1 when process is responding.", "gauge", std::uint64_t{1});
    appendMetric(out, "vix_arena_uptime_seconds", "Seconds since process start.", "counter", uptime);
    appendMetric(out, "vix_arena_players_connected", "Current connected players including bots.", "gauge", static_cast<std::uint64_t>(connectedPlayers));
    appendMetric(out, "vix_arena_players_human", "Current connected human players.", "gauge", static_cast<std::uint64_t>(humanPlayers));
    appendMetric(out, "vix_arena_players_bot", "Current connected bot players.", "gauge", static_cast<std::uint64_t>(botPlayers));
    appendMetric(out, "vix_arena_connections_total", "Total WebSocket connections opened.", "counter", totalConnections);
    appendMetric(out, "vix_arena_ws_active_connections", "Current accepted WebSocket connections.", "gauge", static_cast<std::uint64_t>(activeWsConnections));
    appendMetric(out, "vix_arena_ws_active_remote_addresses", "Current distinct remote addresses with accepted WebSocket connections.", "gauge", static_cast<std::uint64_t>(activeRemoteAddresses));
    appendMetric(out, "vix_arena_ws_rejected_connections_total", "Total WebSocket connections rejected before entering the arena.", "counter", totalRejectedConnections_.load());
    appendMetric(out, "vix_arena_ws_messages_received_total", "Total WebSocket messages received.", "counter", totalMessagesReceived_.load());
    appendMetric(out, "vix_arena_ws_message_bytes_received_total", "Total WebSocket message bytes received.", "counter", totalMessageBytesReceived_.load());
    appendMetric(out, "vix_arena_ws_messages_sent_total", "Total WebSocket messages sent.", "counter", totalMessagesSent_.load());
    appendMetric(out, "vix_arena_ws_message_bytes_sent_total", "Total WebSocket message bytes sent.", "counter", totalMessageBytesSent_.load());
    appendMetric(out, "vix_arena_ws_snapshots_sent_total", "Total WebSocket snapshots sent.", "counter", totalSnapshotsSent_.load());
    appendMetric(out, "vix_arena_ws_snapshot_bytes_sent_total", "Total WebSocket snapshot bytes sent.", "counter", totalSnapshotBytesSent_.load());
    appendMetric(out, "vix_arena_ws_snapshot_deltas_sent_total", "Total WebSocket snapshot deltas sent.", "counter", totalSnapshotDeltasSent_.load());
    appendMetric(out, "vix_arena_ws_snapshot_delta_bytes_sent_total", "Total WebSocket snapshot delta bytes sent.", "counter", totalSnapshotDeltaBytesSent_.load());
    appendMetric(out, "vix_arena_ws_rejected_messages_total", "Total rejected WebSocket messages that returned an error.", "counter", totalRejectedMessages_.load());
    appendMetric(out, "vix_arena_ws_protocol_violations_total", "Total invalid WebSocket protocol messages.", "counter", totalProtocolViolations_.load());
    appendMetric(out, "vix_arena_rate_limit_rejections_total", "Total input or chat messages rejected by rate limits.", "counter", totalRateLimitRejects_.load());
    appendMetric(out, "vix_arena_send_failures_total", "Total WebSocket send failures.", "counter", totalSendFailures_.load());
    appendMetric(out, "vix_arena_ticks_total", "Total authoritative game loop ticks.", "counter", totalTicks);
    appendMetric(out, "vix_arena_tick_duration_microseconds_p50", "Recent tick duration p50 in microseconds.", "gauge", percentile(tickSamples, 50.0));
    appendMetric(out, "vix_arena_tick_duration_microseconds_p95", "Recent tick duration p95 in microseconds.", "gauge", percentile(tickSamples, 95.0));
    appendMetric(out, "vix_arena_tick_duration_microseconds_p99", "Recent tick duration p99 in microseconds.", "gauge", percentile(tickSamples, 99.0));
    appendMetric(out, "vix_arena_tick_duration_microseconds_max", "Maximum tick duration observed in microseconds.", "gauge", maxTickDurationUs);
    appendMetric(out, "vix_arena_chat_messages_total", "Total accepted chat messages.", "counter", totalChatMessages);
    appendMetric(out, "vix_arena_orb_pickups_total", "Total orb pickups.", "counter", totalOrbPickups);
    appendMetric(out, "vix_arena_powerup_pickups_total", "Total powerup pickups.", "counter", totalPowerups);
    appendMetric(out, "vix_arena_quests_completed_total", "Total Orb Run quests completed.", "counter", totalQuests);
    appendMetric(out, "vix_arena_bumps_total", "Total dash bumps that stole points.", "counter", totalBumps);
    appendMetric(out, "vix_arena_rounds_completed_total", "Total rounds completed.", "counter", totalRounds);
    appendMetric(out, "vix_arena_control_zone_points_total", "Total points awarded by control zone.", "counter", totalControlPoints);
    appendMetric(out, "vix_arena_hazard_damage_total", "Total score points removed by danger zones.", "counter", totalHazardDamage);
    appendMetric(out, "vix_arena_leaderboard_entries", "Current persistent leaderboard entries.", "gauge", static_cast<std::uint64_t>(leaderboardEntries));
    appendMetric(out, "vix_arena_match_history_entries", "Current persistent match history entries.", "gauge", static_cast<std::uint64_t>(matchHistorySize));
    appendMetric(out, "vix_arena_postgres_configured", "PostgreSQL persistence is configured.", "gauge", persistenceStatus.configured ? 1 : 0);
    appendMetric(out, "vix_arena_postgres_enabled", "PostgreSQL persistence is enabled.", "gauge", persistenceStatus.enabled ? 1 : 0);
    appendMetric(out, "vix_arena_postgres_queued_writes", "Queued PostgreSQL match writes.", "gauge", persistenceStatus.queuedWrites);
    appendMetric(out, "vix_arena_postgres_saved_matches_total", "Matches saved to PostgreSQL.", "counter", persistenceStatus.savedMatches);
    appendMetric(out, "vix_arena_postgres_failed_writes_total", "Failed PostgreSQL writes.", "counter", persistenceStatus.failedWrites);
    appendMetric(out, "vix_arena_postgres_schema_version", "Current PostgreSQL schema migration version.", "gauge", persistenceStatus.schemaVersion);

    return out.str();
  }
}
