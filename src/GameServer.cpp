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

  GameServer::GameServer(std::filesystem::path dataDir, std::string databaseUrl, std::filesystem::path migrationsDir)
      : GameServer(std::move(dataDir), std::move(databaseUrl), std::move(migrationsDir), Limits{})
  {
  }

  GameServer::GameServer(std::filesystem::path dataDir, std::string databaseUrl, std::filesystem::path migrationsDir, Limits limits)
      : rng_(std::random_device{}()),
        dataDir_(std::move(dataDir)),
        startedAt_(std::chrono::steady_clock::now()),
        limits_(limits)
  {
    if (!databaseUrl.empty())
    {
      persistence_ = std::make_unique<PersistenceStore>(
          std::move(databaseUrl),
          std::move(migrationsDir),
          matchHistoryLimit_,
          limits_.runDatabaseMigrations);
    }
    if (!dataDir_.empty())
    {
      stateFile_ = dataDir_ / "vix-arena-state.json";
      loadPersistentStateLocked();
    }
    RoomState &publicRoom = roomStateLocked("public");
    ensureOrbsLocked(publicRoom);
    ensurePowerupsLocked(publicRoom);
    ensureHazardsLocked(publicRoom);
  }

  GameServer::~GameServer()
  {
    stop();
  }

  void GameServer::start()
  {
    bool expected = false;
    if (!running_.compare_exchange_strong(expected, true))
    {
      return;
    }
    startSerializationPool();
    tickThread_ = std::thread(&GameServer::tickLoop, this);
  }

  void GameServer::stop()
  {
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false))
    {
      return;
    }
    if (tickThread_.joinable())
    {
      tickThread_.join();
    }
    // No more snapshot jobs will be submitted once the tick thread has joined.
    stopSerializationPool();
    // The tick thread has joined, so no snapshot broadcast can race this.
    // Tell connected clients the server is going away so they can show a
    // banner instead of silently churning through reconnect attempts.
    broadcast({{"type", "server_shutdown"},
               {"protocolVersion", protocolVersion},
               {"serverTimeMs", unixTimeMs()},
               {"message", "Server is restarting - reconnecting shortly"}});
  }

  bool GameServer::onOpen(const std::shared_ptr<ClientConnection> &session)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!session)
      return false;
    if (sessionAbuse_.contains(session.get()))
      return true;
    if (sessionAbuse_.size() >= limits_.maxConnections)
    {
      ++totalRejectedConnections_;
      return false;
    }
    const std::string ip = session ? session->remoteAddress : "";
    if (!ip.empty() && connectionsByIp_[ip] >= maxConnectionsForIpLocked(ip))
    {
      ++totalRejectedConnections_;
      return false;
    }

    if (!ip.empty())
    {
      ++connectionsByIp_[ip];
    }
    SessionAbuseState abuse;
    abuse.messageTokens = wsMessageBurstForIpLocked(ip);
    abuse.lastRefill = std::chrono::steady_clock::now();
    sessionAbuse_[session.get()] = abuse;
    ++totalConnections_;
    return true;
  }

  void GameServer::onClose(ClientConnection *session)
  {
    nlohmann::json left;
    bool hasLeft = false;
    std::string roomCode = "public";

    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto it = sessionToPlayer_.find(session);
      // Failed handshakes and refused connections were never registered.
      // Their teardown must not free a slot belonging to another connection.
      if (sessionAbuse_.erase(session) == 0)
        return;
      if (session && !session->remoteAddress.empty())
      {
        auto ipIt = connectionsByIp_.find(session->remoteAddress);
        if (ipIt != connectionsByIp_.end())
        {
          if (ipIt->second > 1)
          {
            --ipIt->second;
          }
          else
          {
            connectionsByIp_.erase(ipIt);
          }
        }
      }
      if (it == sessionToPlayer_.end())
      {
        // Spectators have no player record; drop their bookkeeping so they
        // stop receiving snapshots and free the room's spectator slot.
        if (spectators_.erase(session) > 0)
        {
          sessionProtocol_.erase(session);
        }
        return;
      }
      else
      {
        const std::string id = it->second;
        sessionToPlayer_.erase(it);
        sessionProtocol_.erase(session);
        auto playerIt = players_.find(id);
        if (playerIt != players_.end())
        {
          roomCode = playerIt->second.roomCode;
          if (limits_.resumeGraceSeconds > 0)
          {
            // Keep the player record around so a reconnect with the
            // resume token can reclaim it; cleanup removes it after
            // the grace period expires.
            detachPlayerLocked(playerIt->second, std::chrono::steady_clock::now());
          }
          else
          {
            players_.erase(playerIt);
          }
        }
        left = {{"type", "player_left"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", id}, {"room", roomCode}};
        hasLeft = true;
        if (humanCountLocked(roomCode) == 0)
        {
          removeBotsLocked(roomCode);
          pruneEmptyRoomLocked(roomCode);
        }
      }
    }

    if (hasLeft)
    {
      broadcastRoom(roomCode, left);
    }
  }

  void GameServer::onMessage(ClientConnection *session, const std::string &payload)
  {
    ++totalMessagesReceived_;
    totalMessageBytesReceived_ += payload.size();

    if (!consumeMessageToken(session))
    {
      send(session, errorMessage("message rate limit"));
      return;
    }

    if (payload.size() > maxWsPayloadBytes)
    {
      send(session, errorMessage("message too large"));
      if (recordInvalidMessage(session))
      {
        closeSession(session, "too many invalid messages");
      }
      return;
    }

    auto message = nlohmann::json::parse(payload, nullptr, false);
    if (message.is_discarded() || !message.is_object())
    {
      send(session, errorMessage("invalid JSON object"));
      if (recordInvalidMessage(session))
      {
        closeSession(session, "too many invalid messages");
      }
      return;
    }

    if (!message.contains("type") || !message["type"].is_string())
    {
      send(session, errorMessage("missing message type"));
      if (recordInvalidMessage(session))
      {
        closeSession(session, "too many invalid messages");
      }
      return;
    }

    const std::string type = message["type"].get<std::string>();
    if (type == "join")
    {
      handleJoin(session, message);
    }
    else if (type == "leave")
    {
      handleLeave(session);
    }
    else if (type == "input")
    {
      handleInput(session, message);
    }
    else if (type == "chat")
    {
      handleChat(session, message);
    }
    else if (type == "ping")
    {
      handlePing(session, message);
    }
    else if (type == "ability")
    {
      handleAbility(session, message);
    }
    else if (type == "resync")
    {
      handleResync(session);
    }
    else
    {
      send(session, errorMessage("unknown message type"));
      if (recordInvalidMessage(session))
      {
        closeSession(session, "too many invalid messages");
      }
    }
  }

  bool GameServer::consumeMessageToken(ClientConnection *session)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessionAbuse_.find(session);
    if (it == sessionAbuse_.end())
    {
      return false;
    }

    const auto now = std::chrono::steady_clock::now();
    SessionAbuseState &abuse = it->second;
    const std::string ip = session ? session->remoteAddress : "";
    const std::chrono::duration<double> elapsed = now - abuse.lastRefill;
    abuse.lastRefill = now;
    const double burst = wsMessageBurstForIpLocked(ip);
    abuse.messageTokens = std::min(burst, abuse.messageTokens + elapsed.count() * wsMessageRefillForIpLocked(ip));
    if (abuse.messageTokens < 1.0)
    {
      ++totalRateLimitRejects_;
      return false;
    }

    abuse.messageTokens -= 1.0;
    return true;
  }

  bool GameServer::recordInvalidMessage(ClientConnection *session)
  {
    ++totalProtocolViolations_;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessionAbuse_.find(session);
    if (it == sessionAbuse_.end())
    {
      return false;
    }
    ++it->second.invalidMessages;
    return it->second.invalidMessages >= limits_.maxInvalidMessagesPerConnection;
  }

  bool GameServer::benchmarkSourceLocked(const std::string &ip) const
  {
    return !ip.empty() && std::find(limits_.benchmarkSourceIps.begin(), limits_.benchmarkSourceIps.end(), ip) != limits_.benchmarkSourceIps.end();
  }

  std::size_t GameServer::maxConnectionsForIpLocked(const std::string &ip) const
  {
    return benchmarkSourceLocked(ip) ? limits_.benchmarkMaxConnectionsPerIp : limits_.maxConnectionsPerIp;
  }

  std::size_t GameServer::maxPlayersForIpLocked(const std::string &ip) const
  {
    return benchmarkSourceLocked(ip) ? limits_.benchmarkMaxPlayersPerRoom : limits_.maxPlayersPerRoom;
  }

  double GameServer::wsMessageBurstForIpLocked(const std::string &ip) const
  {
    return benchmarkSourceLocked(ip) ? limits_.benchmarkWsMessageBurst : limits_.wsMessageBurst;
  }

  double GameServer::wsMessageRefillForIpLocked(const std::string &ip) const
  {
    return benchmarkSourceLocked(ip) ? limits_.benchmarkWsMessageRefillPerSecond : limits_.wsMessageRefillPerSecond;
  }

  void GameServer::detachPlayerLocked(Player &player, std::chrono::steady_clock::time_point now)
  {
    player.session.reset();
    player.disconnectedAt = now;
    player.input = {};
  }

  std::string GameServer::makeResumeToken()
  {
    static const char hexDigits[] = "0123456789abcdef";
    std::random_device rd;
    std::string token;
    token.reserve(32);
    for (int i = 0; i < 8; ++i)
    {
      const auto value = rd();
      for (int shift = 0; shift < 16; shift += 4)
      {
        token.push_back(hexDigits[(value >> shift) & 0xF]);
      }
    }
    return token;
  }

  void GameServer::closeSession(ClientConnection *session, const std::string &reason)
  {
    if (session && session->close)
    {
      session->close(reason);
    }
  }

  void GameServer::handleJoin(ClientConnection *session, const nlohmann::json &message)
  {
    std::string requested;
    if (message.contains("name") && message["name"].is_string())
    {
      requested = message["name"].get<std::string>();
    }
    std::string roomCode = "public";
    if (message.contains("room") && message["room"].is_string())
    {
      roomCode = sanitizeRoomCode(message["room"].get<std::string>());
    }
    std::string resumeToken;
    if (message.contains("resume") && message["resume"].is_string())
    {
      resumeToken = message["resume"].get<std::string>();
      if (resumeToken.size() > 64)
      {
        resumeToken.clear();
      }
    }
    const bool spectate = jsonBool(message, "spectate");

    std::vector<nlohmann::json> history;
    nlohmann::json welcome;
    nlohmann::json joined;
    nlohmann::json snapshot;
    bool newPlayer = false;

    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto existing = sessionToPlayer_.find(session);
      if (existing != sessionToPlayer_.end())
      {
        const auto pit = players_.find(existing->second);
        if (pit != players_.end())
        {
          welcome = {
              {"type", "welcome"},
              {"protocolVersion", protocolVersion},
              {"serverTimeMs", unixTimeMs()},
              {"id", pit->second.id},
              {"room", pit->second.roomCode},
              {"features", nlohmann::json::array({std::string(protocolFeatureSnapshotDelta)})},
              {"world", worldSummary(world_)}};
          snapshot = snapshotLocked(currentTick_, nextSnapshotId_++, pit->second.roomCode);
          auto state = sessionProtocol_.find(session);
          if (state != sessionProtocol_.end())
          {
            state->second.lastSnapshotId = snapshot.value("snapshotId", 0ULL);
            state->second.lastSnapshot = std::make_shared<const nlohmann::json>(snapshot);
          }
          auto historyIt = chatHistoryByRoom_.find(pit->second.roomCode);
          if (historyIt != chatHistoryByRoom_.end())
            history.assign(historyIt->second.begin(), historyIt->second.end());
        }
      }
      else
      {
        ClientProtocolState protocolState;
        if (message.contains("protocolVersion") && message["protocolVersion"].is_number_integer())
        {
          protocolState.version = message["protocolVersion"].get<int>();
        }
        if (message.contains("supports"))
        {
          protocolState.supportsSnapshotDelta = protocolState.version >= protocolVersion &&
                                                jsonArrayContainsString(message["supports"], protocolFeatureSnapshotDelta);
        }

        if (spectate)
        {
          if (spectatorCountLocked(roomCode) >= limits_.maxPlayersPerRoom)
          {
            welcome = errorMessage("too many spectators");
          }
          else
          {
            spectators_[session] = session->weak_from_this();
            sessionProtocol_[session] = protocolState;
            session->roomCode = roomCode;
            welcome = {
                {"type", "welcome"},
                {"protocolVersion", protocolVersion},
                {"serverTimeMs", unixTimeMs()},
                {"spectator", true},
                {"room", roomCode},
                {"features", nlohmann::json::array({std::string(protocolFeatureSnapshotDelta)})},
                {"world", worldSummary(world_)}};
            snapshot = snapshotLocked(currentTick_, nextSnapshotId_++, roomCode);
            if (auto state = sessionProtocol_.find(session); state != sessionProtocol_.end())
            {
              state->second.lastSnapshotId = snapshot.value("snapshotId", 0ULL);
              state->second.lastSnapshot = std::make_shared<const nlohmann::json>(snapshot);
            }
            auto historyIt = chatHistoryByRoom_.find(roomCode);
            if (historyIt != chatHistoryByRoom_.end())
              history.assign(historyIt->second.begin(), historyIt->second.end());
          }
        }
        else
        {
        // A spectator can promote itself to a player with a plain join.
        spectators_.erase(session);

        Player *resumable = nullptr;
        if (!resumeToken.empty())
        {
          for (auto &[_, candidate] : players_)
          {
            if (!candidate.bot && candidate.detached() && candidate.roomCode == roomCode && candidate.resumeToken == resumeToken)
            {
              resumable = &candidate;
              break;
            }
          }
        }

        if (resumable != nullptr)
        {
          const auto now = std::chrono::steady_clock::now();
          resumable->session = session->shared_from_this();
          resumable->disconnectedAt = {};
          resumable->lastSeen = now;
          resumable->lastInput = now;
          resumable->input = {};
          sessionToPlayer_[session] = resumable->id;
          sessionProtocol_[session] = protocolState;
          session->roomCode = roomCode;
          addEventLocked("join", resumable->name + " reconnected", roomCode);

          welcome = {
              {"type", "welcome"},
              {"protocolVersion", protocolVersion},
              {"serverTimeMs", unixTimeMs()},
              {"id", resumable->id},
              {"room", roomCode},
              {"resumeToken", resumable->resumeToken},
              {"resumed", true},
              {"features", nlohmann::json::array({std::string(protocolFeatureSnapshotDelta)})},
              {"world", worldSummary(world_)}};
          joined = {{"type", "player_joined"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", resumable->id}, {"name", resumable->name}, {"room", roomCode}};
          snapshot = snapshotLocked(currentTick_, nextSnapshotId_++, roomCode);
          if (auto state = sessionProtocol_.find(session); state != sessionProtocol_.end())
          {
            state->second.lastSnapshotId = snapshot.value("snapshotId", 0ULL);
            state->second.lastSnapshot = std::make_shared<const nlohmann::json>(snapshot);
          }
          auto historyIt = chatHistoryByRoom_.find(roomCode);
          if (historyIt != chatHistoryByRoom_.end())
            history.assign(historyIt->second.begin(), historyIt->second.end());
          newPlayer = true;
        }
        else if (humanCountLocked(roomCode) >= maxPlayersForIpLocked(session ? session->remoteAddress : ""))
        {
          welcome = errorMessage("arena full");
          history.clear();
          snapshot.clear();
          newPlayer = false;
        }
        else if (!canCreateRoomLocked(roomCode))
        {
          welcome = errorMessage("too many active rooms");
          history.clear();
          snapshot.clear();
          newPlayer = false;
        }
        else
        {
          const std::uint64_t n = nextPlayerNumber_++;
          std::string name = sanitizeDisplayName(requested);
          if (name.empty())
          {
            name = makeGuestName(n);
          }

          auto [x, y] = world_.randomSpawn(rng_);
          Player player;
          player.id = makePlayerId(n);
          player.name = name;
          player.color = randomColor();
          player.resumeToken = makeResumeToken();
          player.roomCode = roomCode;
          player.x = x;
          player.y = y;
          player.bot = false;
          player.session = session->shared_from_this();
          player.lastSeen = std::chrono::steady_clock::now();
          player.lastInput = player.lastSeen - std::chrono::seconds(1);
          player.lastChat = player.lastSeen - std::chrono::seconds(10);
          player.speedBoostUntil = player.lastSeen;
          player.dashReadyAt = player.lastSeen;
          player.shieldUntil = player.lastSeen;
          player.shieldReadyAt = player.lastSeen;
          player.magnetUntil = player.lastSeen;
          player.magnetReadyAt = player.lastSeen;

          const std::string id = player.id;
          const std::string playerName = player.name;
          const std::string playerResumeToken = player.resumeToken;
          sessionToPlayer_[session] = id;
          sessionProtocol_[session] = protocolState;
          players_[id] = std::move(player);
          session->roomCode = roomCode;
          addEventLocked("join", playerName + " joined the arena", roomCode);
          ensureBotsLocked(std::chrono::steady_clock::now());

          welcome = {
              {"type", "welcome"},
              {"protocolVersion", protocolVersion},
              {"serverTimeMs", unixTimeMs()},
              {"id", id},
              {"room", roomCode},
              {"resumeToken", playerResumeToken},
              {"features", nlohmann::json::array({std::string(protocolFeatureSnapshotDelta)})},
              {"world", worldSummary(world_)}};
          joined = {{"type", "player_joined"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", id}, {"name", playerName}, {"room", roomCode}};
          snapshot = snapshotLocked(currentTick_, nextSnapshotId_++, roomCode);
          if (auto state = sessionProtocol_.find(session); state != sessionProtocol_.end())
          {
            state->second.lastSnapshotId = snapshot.value("snapshotId", 0ULL);
            state->second.lastSnapshot = std::make_shared<const nlohmann::json>(snapshot);
          }
          auto historyIt = chatHistoryByRoom_.find(roomCode);
          if (historyIt != chatHistoryByRoom_.end())
            history.assign(historyIt->second.begin(), historyIt->second.end());
          newPlayer = true;
        }
        }
      }
    }

    if (!welcome.empty())
    {
      send(session, welcome);
      if (!history.empty())
      {
        send(session, {{"type", "chat_history"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"messages", history}});
      }
      if (!snapshot.empty())
      {
        send(session, snapshot);
      }
    }

    if (newPlayer)
    {
      broadcastRoom(roomCode, joined);
    }
  }

  void GameServer::handleLeave(ClientConnection *session)
  {
    nlohmann::json left;
    const std::string roomCode = session->roomCode;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = sessionToPlayer_.find(session);
      if (it != sessionToPlayer_.end())
      {
        const std::string id = it->second;
        players_.erase(id);
        sessionToPlayer_.erase(it);
        left = {{"type", "player_left"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", id}, {"room", roomCode}};
      }
      spectators_.erase(session);
      sessionProtocol_.erase(session);
      if (humanCountLocked(roomCode) == 0)
        removeBotsLocked(roomCode);
      pruneEmptyRoomLocked(roomCode);
    }
    if (!left.empty())
      broadcastRoom(roomCode, left);
    send(session, {{"type", "left"}, {"protocolVersion", protocolVersion}, {"room", roomCode}});
  }

  void GameServer::handleInput(ClientConnection *session, const nlohmann::json &message)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto sit = sessionToPlayer_.find(session);
    if (sit == sessionToPlayer_.end())
    {
      return;
    }

    auto pit = players_.find(sit->second);
    if (pit == players_.end())
    {
      return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (now - pit->second.lastInput < std::chrono::milliseconds(35))
    {
      ++totalRateLimitRejects_;
      pit->second.lastSeen = now;
      return;
    }
    pit->second.lastInput = now;
    pit->second.input.up = jsonBool(message, "up");
    pit->second.input.down = jsonBool(message, "down");
    pit->second.input.left = jsonBool(message, "left");
    pit->second.input.right = jsonBool(message, "right");
    if (message.contains("seq") && message["seq"].is_number_unsigned())
    {
      pit->second.input.seq = message["seq"].get<std::uint64_t>();
    }
    pit->second.lastSeen = now;
  }

  void GameServer::handleChat(ClientConnection *session, const nlohmann::json &message)
  {
    if (!message.contains("message") || !message["message"].is_string())
    {
      send(session, errorMessage("chat message must be a string"));
      return;
    }

    const std::string text = sanitizeChatMessage(message["message"].get<std::string>());
    if (text.empty())
    {
      return;
    }

    nlohmann::json outgoing;
    bool accepted = false;

    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto sit = sessionToPlayer_.find(session);
      if (sit == sessionToPlayer_.end())
      {
        return;
      }
      auto pit = players_.find(sit->second);
      if (pit == players_.end())
      {
        return;
      }

      const auto now = std::chrono::steady_clock::now();
      if (now - pit->second.lastChat < std::chrono::milliseconds(800))
      {
        ++totalRateLimitRejects_;
        send(session, errorMessage("chat rate limit"));
        return;
      }

      pit->second.lastChat = now;
      pit->second.lastSeen = now;
      const std::string roomCode = pit->second.roomCode;
      outgoing = {
          {"type", "chat"},
          {"protocolVersion", protocolVersion},
          {"serverTimeMs", unixTimeMs()},
          {"room", roomCode},
          {"from", pit->second.name},
          {"message", text},
          {"timestamp", isoTimestampUtc()}};
      auto &history = chatHistoryByRoom_[roomCode];
      history.push_back(outgoing);
      while (history.size() > 50)
      {
        history.pop_front();
      }
      ++totalChatMessages_;
      accepted = true;
    }

    if (accepted)
    {
      broadcastRoom(outgoing.value("room", "public"), outgoing);
    }
  }

  void GameServer::handlePing(ClientConnection *session, const nlohmann::json &message)
  {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto sit = sessionToPlayer_.find(session);
      if (sit != sessionToPlayer_.end())
      {
        auto pit = players_.find(sit->second);
        if (pit != players_.end())
        {
          pit->second.lastSeen = std::chrono::steady_clock::now();
        }
      }
    }

    nlohmann::json pong = {{"type", "pong"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}};
    if (message.contains("t"))
    {
      pong["t"] = message["t"];
    }
    send(session, pong);
  }

  void GameServer::handleAbility(ClientConnection *session, const nlohmann::json &message)
  {
    if (!message.contains("ability") || !message["ability"].is_string())
    {
      send(session, errorMessage("ability must be a string"));
      return;
    }

    const std::string ability = message["ability"].get<std::string>();
    nlohmann::json outgoing;
    bool accepted = false;

    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto sit = sessionToPlayer_.find(session);
      if (sit == sessionToPlayer_.end())
      {
        return;
      }
      auto pit = players_.find(sit->second);
      if (pit == players_.end())
      {
        return;
      }

      Player &player = pit->second;
      const auto now = std::chrono::steady_clock::now();
      player.lastSeen = now;

      if (ability == "dash")
      {
        if (now < player.dashReadyAt)
        {
          send(session, errorMessage("dash cooldown"));
          return;
        }
        player.dashReadyAt = now + std::chrono::milliseconds(dashCooldownMs_);
        applyDashLocked(player, now);
        ++player.roundAbilitiesUsed;
        addEventLocked("dash", player.name + " dashed", player.roomCode);
        outgoing = {{"type", "ability"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", player.id}, {"room", player.roomCode}, {"ability", "dash"}, {"timestamp", isoTimestampUtc()}};
        accepted = true;
      }
      else if (ability == "shield")
      {
        if (now < player.shieldReadyAt)
        {
          send(session, errorMessage("shield cooldown"));
          return;
        }
        player.shieldUntil = now + std::chrono::milliseconds(shieldDurationMs_);
        player.shieldReadyAt = now + std::chrono::milliseconds(shieldCooldownMs_);
        ++player.roundAbilitiesUsed;
        addEventLocked("shield", player.name + " phased through obstacles", player.roomCode);
        outgoing = {{"type", "ability"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", player.id}, {"room", player.roomCode}, {"ability", "shield"}, {"timestamp", isoTimestampUtc()}};
        accepted = true;
      }
      else if (ability == "magnet")
      {
        if (now < player.magnetReadyAt)
        {
          send(session, errorMessage("magnet cooldown"));
          return;
        }
        player.magnetUntil = now + std::chrono::milliseconds(magnetDurationMs_);
        player.magnetReadyAt = now + std::chrono::milliseconds(magnetCooldownMs_);
        ++player.roundAbilitiesUsed;
        addEventLocked("magnet", player.name + " activated magnet", player.roomCode);
        outgoing = {{"type", "ability"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", player.id}, {"room", player.roomCode}, {"ability", "magnet"}, {"timestamp", isoTimestampUtc()}};
        accepted = true;
      }
      else
      {
        send(session, errorMessage("unknown ability"));
        return;
      }
    }

    if (accepted)
    {
      broadcastRoom(outgoing.value("room", "public"), outgoing);
    }
  }

  void GameServer::handleResync(ClientConnection *session)
  {
    nlohmann::json snapshot;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      auto sit = sessionToPlayer_.find(session);
      if (sit == sessionToPlayer_.end())
      {
        return;
      }
      auto pit = players_.find(sit->second);
      if (pit == players_.end())
      {
        return;
      }
      pit->second.lastSeen = std::chrono::steady_clock::now();
      snapshot = snapshotLocked(currentTick_, nextSnapshotId_++, pit->second.roomCode);
      if (auto state = sessionProtocol_.find(session); state != sessionProtocol_.end())
      {
        state->second.lastSnapshotId = snapshot.value("snapshotId", 0ULL);
        state->second.lastSnapshot = std::make_shared<const nlohmann::json>(snapshot);
      }
    }
    send(session, snapshot);
  }

  void GameServer::tickLoop()
  {
    using clock = std::chrono::steady_clock;
    auto last = clock::now();
    const auto interval = std::chrono::milliseconds(1000 / tickRateTarget_);

    while (running_.load())
    {
      const auto now = clock::now();
      const auto workStarted = now;
      const std::chrono::duration<double> elapsed = now - last;
      last = now;

      std::vector<nlohmann::json> leftEvents;
      std::vector<SessionPtr> sessions;
      std::vector<RoomSerializationJob> jobs;

      {
        std::lock_guard<std::mutex> lock(mutex_);
        ++currentTick_;
        step(std::min(elapsed.count(), 0.2));
        cleanupStaleLocked(leftEvents);
        sessions = liveSessionsLocked();
        std::unordered_map<std::string, std::vector<SessionPtr>> sessionsByRoom;
        for (const auto &session : sessions)
        {
          sessionsByRoom[session && !session->roomCode.empty() ? session->roomCode : "public"].push_back(session);
        }
        jobs.reserve(sessionsByRoom.size());
        for (const auto &[roomCode, roomSessions] : sessionsByRoom)
        {
          auto snapshot = std::make_shared<const nlohmann::json>(snapshotLocked(currentTick_, nextSnapshotId_++, roomCode));
          jobs.push_back(captureRoomBaselinesLocked(roomSessions, snapshot));
        }
      }

      // Serialization (full dump + per-baseline deltas) runs off the game mutex
      // and in parallel across rooms, so joins/inputs/chat are not blocked by it.
      std::vector<PreparedPayload> snapshotPayloads = serializeJobs(jobs);

      {
        std::lock_guard<std::mutex> lock(mutex_);
        recordTickDurationLocked(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - workStarted).count()));
      }

      sendPrepared(snapshotPayloads, true);
      for (const auto &event : leftEvents)
      {
        broadcastRoom(event.value("room", "public"), event);
      }

      std::this_thread::sleep_until(now + interval);
    }
  }

  void GameServer::recordTickDurationLocked(std::uint64_t durationUs)
  {
    ++totalTicks_;
    maxTickDurationUs_ = std::max(maxTickDurationUs_, durationUs);
    recentTickDurationsUs_.push_back(durationUs);
    while (recentTickDurationsUs_.size() > tickDurationSampleLimit_)
    {
      recentTickDurationsUs_.pop_front();
    }
  }

  GameServer::RoomState &GameServer::roomStateLocked(const std::string &roomCode)
  {
    RoomState &room = rooms_[roomCode.empty() ? "public" : roomCode];
    if (room.roundStartedAt == std::chrono::steady_clock::time_point{})
    {
      const auto now = std::chrono::steady_clock::now();
      room.roundStartedAt = now;
      room.roundId = makeResumeToken();
      room.intermissionUntil = now;
      ensureOrbsLocked(room);
      ensurePowerupsLocked(room);
      ensureHazardsLocked(room);
    }
    return room;
  }

  const GameServer::RoomState *GameServer::roomStateLocked(const std::string &roomCode) const
  {
    auto it = rooms_.find(roomCode.empty() ? "public" : roomCode);
    return it == rooms_.end() ? nullptr : &it->second;
  }

  std::vector<std::string> GameServer::activeRoomCodesLocked() const
  {
    std::vector<std::string> rooms;
    std::unordered_map<std::string, bool> seen;
    for (const auto &[_, player] : players_)
    {
      if (!seen.contains(player.roomCode))
      {
        seen[player.roomCode] = true;
        rooms.push_back(player.roomCode);
      }
    }
    if (rooms.empty())
    {
      rooms.push_back("public");
    }
    return rooms;
  }

  void GameServer::cleanupStaleLocked(std::vector<nlohmann::json> &leftEvents)
  {
    const auto now = std::chrono::steady_clock::now();
    std::vector<std::string> affectedRooms;
    for (auto it = players_.begin(); it != players_.end();)
    {
      if (it->second.bot)
      {
        ++it;
        continue;
      }
      Player &player = it->second;

      if (player.detached())
      {
        // player_left was already broadcast when the player detached.
        if (now - player.disconnectedAt > std::chrono::seconds(limits_.resumeGraceSeconds))
        {
          affectedRooms.push_back(player.roomCode);
          it = players_.erase(it);
          continue;
        }
        ++it;
        continue;
      }

      const bool expiredSession = player.session.expired();
      const bool stale = now - player.lastSeen > std::chrono::seconds(limits_.stalePlayerSeconds);
      if (expiredSession || stale)
      {
        const std::string roomCode = player.roomCode;
        leftEvents.push_back({{"type", "player_left"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", player.id}, {"room", roomCode}});
        if (auto session = player.session.lock())
        {
          closeSession(session.get(), "inactive");
        }
        for (auto sit = sessionToPlayer_.begin(); sit != sessionToPlayer_.end();)
        {
          if (sit->second == player.id)
          {
            sessionProtocol_.erase(sit->first);
            sit = sessionToPlayer_.erase(sit);
          }
          else
          {
            ++sit;
          }
        }
        if (limits_.resumeGraceSeconds > 0)
        {
          detachPlayerLocked(player, now);
          ++it;
        }
        else
        {
          affectedRooms.push_back(roomCode);
          it = players_.erase(it);
        }
      }
      else
      {
        ++it;
      }
    }

    for (const std::string &roomCode : affectedRooms)
    {
      if (humanCountLocked(roomCode) == 0)
      {
        removeBotsLocked(roomCode);
        pruneEmptyRoomLocked(roomCode);
      }
    }
  }

  void GameServer::send(ClientConnection *session, const nlohmann::json &message)
  {
    try
    {
      if (session && session->open.load() && session->send)
      {
        const std::string payload = message.dump();
        ++totalMessagesSent_;
        totalMessageBytesSent_ += payload.size();
        if (message.value("type", "") == "error")
        {
          ++totalRejectedMessages_;
        }
        if (message.value("type", "") == "snapshot")
        {
          ++totalSnapshotsSent_;
          totalSnapshotBytesSent_ += payload.size();
        }
        else if (message.value("type", "") == "snapshot_delta")
        {
          ++totalSnapshotDeltasSent_;
          totalSnapshotDeltaBytesSent_ += payload.size();
        }
        session->send(payload);
      }
    }
    catch (const std::exception &e)
    {
      ++totalSendFailures_;
      std::cerr << "send failed: " << e.what() << '\n';
    }
  }

  void GameServer::broadcast(const nlohmann::json &message)
  {
    std::vector<SessionPtr> sessions;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      sessions = liveSessionsLocked();
    }
    broadcastTo(sessions, message);
  }

  void GameServer::broadcastRoom(const std::string &roomCode, const nlohmann::json &message)
  {
    std::vector<SessionPtr> sessions;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      sessions = liveSessionsLocked(roomCode.empty() ? "public" : roomCode);
    }
    broadcastTo(sessions, message);
  }

  void GameServer::broadcastTo(const std::vector<SessionPtr> &sessions, const nlohmann::json &message)
  {
    const std::string payload = message.dump();
    const std::string type = message.value("type", "");
    const bool snapshot = type == "snapshot";
    const bool snapshotDelta = type == "snapshot_delta";
    for (const auto &session : sessions)
    {
      if (session && session->open.load() && session->send)
      {
        try
        {
          ++totalMessagesSent_;
          totalMessageBytesSent_ += payload.size();
          if (snapshot)
          {
            ++totalSnapshotsSent_;
            totalSnapshotBytesSent_ += payload.size();
          }
          else if (snapshotDelta)
          {
            ++totalSnapshotDeltasSent_;
            totalSnapshotDeltaBytesSent_ += payload.size();
          }
          session->send(payload);
        }
        catch (const std::exception &e)
        {
          ++totalSendFailures_;
          std::cerr << "broadcast failed: " << e.what() << '\n';
        }
      }
    }
  }

  void GameServer::sendPrepared(const std::vector<PreparedPayload> &payloads, bool snapshotLike)
  {
    for (const auto &[session, payload] : payloads)
    {
      if (!session || !session->open.load() || !session->send)
      {
        continue;
      }

      try
      {
        ++totalMessagesSent_;
        totalMessageBytesSent_ += payload.size();
        if (snapshotLike)
        {
          if (payload.find("\"type\":\"snapshot_delta\"") != std::string::npos)
          {
            ++totalSnapshotDeltasSent_;
            totalSnapshotDeltaBytesSent_ += payload.size();
          }
          else
          {
            ++totalSnapshotsSent_;
            totalSnapshotBytesSent_ += payload.size();
          }
        }
        session->send(payload);
      }
      catch (const std::exception &e)
      {
        ++totalSendFailures_;
        std::cerr << "send failed: " << e.what() << '\n';
      }
    }
  }
}
