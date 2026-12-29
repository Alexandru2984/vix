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
      recordsReady_ = false;
      mergeStoredRecordsLocked();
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
    session->addressKey = clientAddressKey(session->remoteAddress);
    const std::string &key = session->addressKey;
    const auto now = std::chrono::steady_clock::now();
    if (!key.empty())
    {
      const auto known = addresses_.find(key);
      if (known != addresses_.end() && known->second.connections >= maxConnectionsForIpLocked(key))
      {
        ++totalRejectedConnections_;
        return false;
      }
      AddressState &address = known != addresses_.end()
                                  ? known->second
                                  : addresses_.emplace(key, AddressState{0, addressChatBurst_, now}).first->second;
      ++address.connections;
    }

    SessionAbuseState abuse;
    abuse.messageTokens = wsMessageBurstForIpLocked(key);
    abuse.lastRefill = now;
    abuse.lastChat = now - std::chrono::seconds(10);
    abuse.joinTokens = joinBurst_;
    abuse.lastJoinRefill = now;
    abuse.idleSince = now;
    sessionAbuse_[session.get()] = abuse;
    ++totalConnections_;
    return true;
  }

  void GameServer::onClose(ClientConnection *session)
  {
    nlohmann::json left;
    std::string roomCode = "public";

    {
      std::lock_guard<std::mutex> lock(mutex_);
      // Failed handshakes and refused connections were never registered.
      // Their teardown must not free a slot belonging to another connection.
      if (sessionAbuse_.erase(session) == 0)
        return;
      if (const auto address = addresses_.find(session->addressKey); address != addresses_.end() && --address->second.connections == 0)
      {
        addresses_.erase(address);
      }

      sessionProtocol_.erase(session);
      spectators_.erase(session);
      const auto it = sessionToPlayer_.find(session);
      if (it == sessionToPlayer_.end())
      {
        return;
      }

      const std::string id = it->second;
      sessionToPlayer_.erase(it);
      if (const auto playerIt = players_.find(id); playerIt != players_.end())
      {
        roomCode = playerIt->second.roomCode;
        if (limits_.resumeGraceSeconds > 0)
        {
          // Keep the player record around so a reconnect with the resume
          // token can reclaim it; cleanup removes it after the grace period.
          const std::string ownerKey = playerIt->second.ownerKey;
          detachPlayerLocked(playerIt->second, std::chrono::steady_clock::now());
          trimDetachedForOwnerLocked(ownerKey);
        }
        else
        {
          erasePlayerLocked(playerIt);
        }
      }
      left = {{"type", "player_left"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", id}, {"room", roomCode}};
      if (humanCountLocked(roomCode) == 0)
      {
        removeBotsLocked(roomCode);
        pruneEmptyRoomLocked(roomCode);
      }
    }

    broadcastRoom(roomCode, left);
  }

  void GameServer::onMessage(ClientConnection *session, const std::string &payload)
  {
    // Runs on a network thread: an escaping exception would end the process
    // for every player, so a failing message only costs its own connection.
    try
    {
      dispatchMessage(session, payload);
    }
    catch (const std::exception &e)
    {
      ++totalProtocolViolations_;
      std::cerr << "message handling failed: " << e.what() << '\n';
      closeSession(session, "internal error");
    }
  }

  void GameServer::dispatchMessage(ClientConnection *session, const std::string &payload)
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
    else if (type == "emote")
    {
      handleEmote(session, message);
    }
    else if (type == "vote")
    {
      handleVote(session, message);
    }
    else if (type == "share")
    {
      handleShare(session);
    }
    else if (type == "replay")
    {
      handleReplay(session);
    }
    else if (type == "reserve_name")
    {
      handleReserveName(session, message);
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
    const std::string ip = session ? session->addressKey : "";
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

  bool GameServer::consumeJoinTokenLocked(SessionAbuseState &abuse) const
  {
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<double> elapsed = now - abuse.lastJoinRefill;
    abuse.lastJoinRefill = now;
    abuse.joinTokens = std::min(joinBurst_, abuse.joinTokens + elapsed.count() * joinRefillPerSecond_);
    if (abuse.joinTokens < 1.0)
    {
      return false;
    }
    abuse.joinTokens -= 1.0;
    return true;
  }

  bool GameServer::consumeChatTokenLocked(const std::string &addressKey)
  {
    const auto it = addresses_.find(addressKey);
    if (it == addresses_.end() || benchmarkSourceLocked(addressKey))
    {
      return true;
    }
    AddressState &address = it->second;
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<double> elapsed = now - address.lastChatRefill;
    address.lastChatRefill = now;
    address.chatTokens = std::min(addressChatBurst_, address.chatTokens + elapsed.count() * addressChatRefillPerSecond_);
    if (address.chatTokens < 1.0)
    {
      return false;
    }
    address.chatTokens -= 1.0;
    return true;
  }

  nlohmann::json GameServer::attachSnapshotLocked(ClientConnection *session, const std::string &roomCode)
  {
    nlohmann::json snapshot = snapshotLocked(currentTick_, nextSnapshotId_++, roomCode);
    if (const auto state = sessionProtocol_.find(session); state != sessionProtocol_.end())
    {
      state->second.lastSnapshotId = snapshot.value("snapshotId", 0ULL);
      state->second.lastSnapshot = std::make_shared<const nlohmann::json>(snapshot);
    }
    return snapshot;
  }

  std::vector<nlohmann::json> GameServer::chatHistoryLocked(const std::string &roomCode) const
  {
    const auto it = chatHistoryByRoom_.find(roomCode);
    return it == chatHistoryByRoom_.end() ? std::vector<nlohmann::json>{} : std::vector<nlohmann::json>(it->second.begin(), it->second.end());
  }

  void GameServer::trimDetachedForOwnerLocked(const std::string &ownerKey)
  {
    if (ownerKey.empty())
    {
      return;
    }
    // A client may hold as many slots, live or detached, as it may hold
    // connections. Beyond that its oldest disconnected players are released.
    const std::size_t budget = maxConnectionsForIpLocked(ownerKey);
    while (true)
    {
      std::size_t held = 0;
      auto oldest = players_.end();
      for (auto it = players_.begin(); it != players_.end(); ++it)
      {
        if (it->second.bot || it->second.ownerKey != ownerKey)
        {
          continue;
        }
        ++held;
        if (it->second.detached() && (oldest == players_.end() || it->second.disconnectedAt < oldest->second.disconnectedAt))
        {
          oldest = it;
        }
      }
      if (held <= budget || oldest == players_.end())
      {
        return;
      }
      const std::string roomCode = oldest->second.roomCode;
      erasePlayerLocked(oldest);
      if (humanCountLocked(roomCode) == 0)
      {
        removeBotsLocked(roomCode);
        pruneEmptyRoomLocked(roomCode);
      }
    }
  }

  bool GameServer::evictOldestDetachedLocked(const std::string &roomCode)
  {
    auto oldest = players_.end();
    for (auto it = players_.begin(); it != players_.end(); ++it)
    {
      if (!it->second.bot && it->second.roomCode == roomCode && it->second.detached() &&
          (oldest == players_.end() || it->second.disconnectedAt < oldest->second.disconnectedAt))
      {
        oldest = it;
      }
    }
    if (oldest == players_.end())
    {
      return false;
    }
    erasePlayerLocked(oldest);
    return true;
  }

  bool GameServer::evictAbandonedRoomLocked(const std::string &ownerKey)
  {
    for (const auto &[code, room] : rooms_)
    {
      if (officialRoomMode(code) || (!ownerKey.empty() && room.ownerKey != ownerKey) || spectatorCountLocked(code) > 0)
      {
        continue;
      }
      const bool live = std::any_of(players_.begin(), players_.end(), [&code](const auto &entry)
                                    { return !entry.second.bot && entry.second.roomCode == code && !entry.second.detached(); });
      if (live)
      {
        continue;
      }
      const std::string abandoned = code;
      erasePlayersLocked([&abandoned](const Player &player)
                         { return player.roomCode == abandoned; });
      pruneEmptyRoomLocked(abandoned);
      return true;
    }
    return false;
  }

  std::string GameServer::roomAdmissionErrorLocked(const std::string &roomCode, const std::string &ownerKey)
  {
    if (humanCountLocked(roomCode) >= maxPlayersForIpLocked(ownerKey) && !evictOldestDetachedLocked(roomCode))
    {
      return "arena full";
    }
    if (rooms_.contains(roomCode) || officialRoomMode(roomCode))
    {
      return {};
    }
    if (!ownerKey.empty() && !benchmarkSourceLocked(ownerKey))
    {
      // Runs are counted apart: many players may share one mobile address.
      const bool run = isRunRoom(roomCode);
      const auto owned = static_cast<std::size_t>(std::count_if(rooms_.begin(), rooms_.end(), [&](const auto &entry)
                                                               { return entry.second.ownerKey == ownerKey && isRunRoom(entry.first) == run; }));
      if (owned >= (run ? maxRunsPerIp_ : limits_.maxRoomsPerIp) && !evictAbandonedRoomLocked(ownerKey))
      {
        return "too many rooms from your network";
      }
    }
    if (!canCreateRoomLocked(roomCode) && !evictAbandonedRoomLocked())
    {
      return "too many active rooms";
    }
    return {};
  }

  bool GameServer::nameTakenLocked(const std::string &name, const std::string &roomCode) const
  {
    return std::any_of(players_.begin(), players_.end(), [&](const auto &entry)
                       { return entry.second.roomCode == roomCode && equalsIgnoreAsciiCase(entry.second.name, name); });
  }

  std::string GameServer::uniqueNameLocked(const std::string &requested, const std::string &roomCode, std::uint64_t number, const std::string &owner) const
  {
    std::string base = sanitizeDisplayName(requested);
    if (base.empty() || isReservedDisplayName(base))
    {
      base = makeGuestName(number);
    }
    std::string name = base;
    for (int suffix = 2; nameTakenLocked(name, roomCode) || !names_.usableBy(name, owner); ++suffix)
    {
      const std::string tail = " " + std::to_string(suffix);
      name = sanitizeDisplayName(truncateUtf8(base, maxNameLength - tail.size())) + tail;
    }
    return name;
  }

  void GameServer::handleJoin(ClientConnection *session, const nlohmann::json &message)
  {
    const auto stringField = [&message](const char *key)
    {
      return message.contains(key) && message[key].is_string() ? message[key].get<std::string>() : std::string{};
    };
    const std::string requestedName = stringField("name");
    const std::string requestedRoom = stringField("room");
    std::string roomCode = requestedRoom.empty() ? "public" : sanitizeRoomCode(requestedRoom);
    std::string resumeToken = stringField("resume");
    if (resumeToken.size() > 64)
    {
      resumeToken.clear();
    }
    const bool spectate = jsonBool(message, "spectate");
    const std::string challenge = stringField("challenge");
    const std::string owner = ownerFromCode(stringField("key")).value_or("");
    // Cosmetics and mode are picked from closed lists; anything else is ignored.
    const std::string requestedSkin = stringField("skin");
    const GameMode requestedMode = modeFromId(stringField("mode")).value_or(GameMode::Rush);
    std::optional<std::size_t> requestedColor;
    if (message.contains("color") && message["color"].is_number_unsigned() && message["color"].get<std::uint64_t>() < playerColors.size())
    {
      requestedColor = message["color"].get<std::size_t>();
    }

    ClientProtocolState protocolState;
    if (message.contains("protocolVersion") && message["protocolVersion"].is_number_integer())
    {
      protocolState.version = message["protocolVersion"].get<int>();
    }
    protocolState.supportsSnapshotDelta = protocolState.version >= protocolVersion && message.contains("supports") &&
                                          jsonArrayContainsString(message["supports"], protocolFeatureSnapshotDelta);

    nlohmann::json welcome = {
        {"type", "welcome"},
        {"protocolVersion", protocolVersion},
        {"serverTimeMs", unixTimeMs()},
        {"features", nlohmann::json::array({std::string(protocolFeatureSnapshotDelta)})},
        // What a client needs to predict its own movement between snapshots.
        {"rules", {
                      {"playerRadius", World::playerRadius},
                      {"speed", playerSpeed_},
                      {"boostMultiplier", speedBoostMultiplier_},
                      {"frostMultiplier", frostMultiplier_},
                      {"crownMultiplier", crownHolderMultiplier_},
                      {"magnetRadius", magnetRadius_},
                      {"dashDistance", dashDistance_},
                      {"dashCooldownMs", dashCooldownMs_},
                      {"shieldCooldownMs", shieldCooldownMs_},
                      {"magnetCooldownMs", magnetCooldownMs_},
                      {"iceGrip", iceGrip_},
                      {"turboDashCooldownMs", turboDashCooldownMs_},
                  }},
        {"maps", nlohmann::json::array()}};
    for (const World &world : World::maps())
    {
      welcome["maps"].push_back(worldSummary(world));
    }
    std::string error;
    nlohmann::json joined;

    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto abuseIt = sessionAbuse_.find(session);
      if (abuseIt == sessionAbuse_.end())
      {
        return;
      }
      const auto now = std::chrono::steady_clock::now();
      const auto existing = sessionToPlayer_.find(session);
      const auto current = existing == sessionToPlayer_.end() ? players_.end() : players_.find(existing->second);

      if (current != players_.end())
      {
        // Repeated joins on a connection that already plays are a no-op.
        roomCode = current->second.roomCode;
        welcome["id"] = current->second.id;
      }
      else if (spectate)
      {
        if (!spectators_.contains(session) && spectatorCountLocked(roomCode) >= limits_.maxPlayersPerRoom)
        {
          error = "too many spectators";
        }
        else
        {
          spectators_[session] = session->weak_from_this();
          sessionProtocol_[session] = protocolState;
          session->roomCode = roomCode;
          welcome["spectator"] = true;
        }
      }
      else
      {
        Player *player = nullptr;
        if (!resumeToken.empty())
        {
          for (auto &[_, candidate] : players_)
          {
            if (!candidate.bot && candidate.detached() && (candidate.roomCode == roomCode || isRunRoom(candidate.roomCode)) && candidate.resumeToken == resumeToken)
            {
              player = &candidate;
              break;
            }
          }
        }

        const bool resumed = player != nullptr;
        std::optional<RunState> run;
        if (resumed)
        {
          roomCode = player->roomCode;
        }
        else if (!consumeJoinTokenLocked(abuseIt->second))
        {
          ++totalRateLimitRejects_;
          error = "joining too fast";
        }
        else if (!names_.usableBy(requestedName, owner))
        {
          error = "name reserved";
        }
        else if (!challenge.empty() && !(run = findRunLocked(challenge)))
        {
          error = "challenge not found";
        }
        else
        {
          if (run)
          {
            roomCode = makeRunRoomCode();
          }
          error = roomAdmissionErrorLocked(roomCode, session->addressKey);
        }

        if (error.empty())
        {
          if (!resumed)
          {
            const std::uint64_t n = nextPlayerNumber_++;
            const bool createdRoom = !rooms_.contains(roomCode);
            RoomState &room = roomStateLocked(roomCode);
            if (createdRoom && !officialRoomMode(roomCode))
            {
              room.mode = requestedMode;
              room.ownerKey = session->addressKey;
            }
            if (run)
            {
              room.run = std::move(run);
              beginRunRoundLocked(room, owner);
              resetRoomObjectsLocked(room, now);
            }
            // People come first: a bot gives its name up and returns with another.
            const std::string wanted = sanitizeDisplayName(requestedName);
            erasePlayersLocked([&](const Player &other)
                               { return other.bot && other.roomCode == roomCode && equalsIgnoreAsciiCase(other.name, wanted); });
            const auto [x, y] = worldFor(room).randomSpawn(room.rng);
            Player fresh;
            fresh.id = makePlayerId(n);
            fresh.name = uniqueNameLocked(requestedName, roomCode, n, owner);
            fresh.owner = owner;
            fresh.team = room.mode == GameMode::Teams ? balancedTeamLocked(roomCode, false) : -1;
            fresh.color = fresh.team >= 0 ? std::string(teamColors[static_cast<std::size_t>(fresh.team)])
                          : requestedColor ? std::string(playerColors[*requestedColor])
                                           : randomColor(rng_);
            if (listContains(playerSkins, requestedSkin))
            {
              fresh.skin = requestedSkin;
            }
            fresh.resumeToken = makeResumeToken();
            fresh.roomCode = roomCode;
            fresh.x = x;
            fresh.y = y;
            player = &(players_[fresh.id] = std::move(fresh));
          }
          // A spectator can promote itself to a player with a plain join.
          spectators_.erase(session);
          player->session = session->shared_from_this();
          player->ownerKey = session->addressKey;
          player->disconnectedAt = {};
          player->lastSeen = now;
          player->input = {};
          player->vx = player->vy = 0.0;
          sessionToPlayer_[session] = player->id;
          sessionProtocol_[session] = protocolState;
          session->roomCode = roomCode;
          addEventLocked(roomCode, {.type = resumed ? "rejoin" : "join",
                                    .text = player->name + (resumed ? " reconnected" : " joined the arena"),
                                    .actorId = player->id,
                                    .actor = player->name});

          welcome["id"] = player->id;
          welcome["resumeToken"] = player->resumeToken;
          if (resumed)
          {
            welcome["resumed"] = true;
          }
          joined = {{"type", "player_joined"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", player->id}, {"name", player->name}, {"room", roomCode}};
          trimDetachedForOwnerLocked(session->addressKey);
          // Inserts and erases players: `player` must not be used after this.
          ensureBotsLocked(now);
        }
      }

      if (error.empty())
      {
        welcome["room"] = roomCode;
        const RoomState *room = std::as_const(*this).roomStateLocked(roomCode);
        const RoomState vacant;
        welcome["world"] = worldSummary(worldFor(room ? *room : vacant));
        welcome["mode"] = modeId(room ? room->mode : officialRoomMode(roomCode).value_or(GameMode::Rush));
        // Queued under the lock, which does not block: otherwise the simulation
        // could send a delta before the snapshot that it is based on.
        send(session, welcome);
        if (const auto history = chatHistoryLocked(roomCode); !history.empty())
        {
          send(session, {{"type", "chat_history"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"messages", history}});
        }
        send(session, attachSnapshotLocked(session, roomCode));
      }
    }

    if (!error.empty())
    {
      send(session, errorMessage(error));
      return;
    }
    if (!joined.empty())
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
        if (const auto player = players_.find(id); player != players_.end())
        {
          erasePlayerLocked(player);
        }
        sessionToPlayer_.erase(it);
        left = {{"type", "player_left"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"id", id}, {"room", roomCode}};
      }
      spectators_.erase(session);
      sessionProtocol_.erase(session);
      if (const auto abuse = sessionAbuse_.find(session); abuse != sessionAbuse_.end())
      {
        abuse->second.idleSince = std::chrono::steady_clock::now();
      }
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
    // The per-connection token bucket already bounds the message rate. Dropping
    // a close second input here would lose key releases and leave players
    // running into walls.
    PlayerInput &input = pit->second.input;
    input.up = jsonBool(message, "up");
    input.down = jsonBool(message, "down");
    input.left = jsonBool(message, "left");
    input.right = jsonBool(message, "right");
    const auto axis = [&message](const char *key)
    {
      const auto it = message.find(key);
      return it != message.end() && it->is_number() ? std::clamp(it->get<double>(), -1.0, 1.0) : 0.0;
    };
    input.analog = message.contains("ax") || message.contains("ay");
    input.ax = axis("ax");
    input.ay = axis("ay");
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
      const auto abuse = sessionAbuse_.find(session);
      if (abuse == sessionAbuse_.end() ||
          now - abuse->second.lastChat < std::chrono::milliseconds(chatCooldownMs_) ||
          !consumeChatTokenLocked(session->addressKey))
      {
        ++totalRateLimitRejects_;
        send(session, errorMessage("chat rate limit"));
        return;
      }

      abuse->second.lastChat = now;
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
    if (message.contains("t") && message["t"].is_number())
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
      if (roomStateLocked(player.roomCode).intermission)
      {
        // The round is already recorded; a dash must not move points now.
        return;
      }

      if (ability == "dash")
      {
        if (now < player.dashReadyAt)
        {
          send(session, errorMessage("dash cooldown"));
          return;
        }
        const bool turbo = roomStateLocked(player.roomCode).event == WeeklyEvent::Turbo;
        player.dashReadyAt = now + std::chrono::milliseconds(turbo ? turboDashCooldownMs_ : dashCooldownMs_);
        applyDashLocked(player, now);
        ++player.roundAbilitiesUsed;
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

  Player *GameServer::sessionPlayerLocked(ClientConnection *session)
  {
    const auto id = sessionToPlayer_.find(session);
    const auto player = id == sessionToPlayer_.end() ? players_.end() : players_.find(id->second);
    if (player == players_.end())
    {
      return nullptr;
    }
    player->second.lastSeen = std::chrono::steady_clock::now();
    return &player->second;
  }

  void GameServer::handleEmote(ClientConnection *session, const nlohmann::json &message)
  {
    const auto emote = message.find("emote");
    if (emote == message.end() || !emote->is_string() || !listContains(emotes, emote->get_ref<const std::string &>()))
    {
      send(session, errorMessage("unknown emote"));
      return;
    }

    nlohmann::json outgoing;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const Player *player = sessionPlayerLocked(session);
      const auto abuse = sessionAbuse_.find(session);
      if (player == nullptr || abuse == sessionAbuse_.end())
      {
        return;
      }
      const auto now = std::chrono::steady_clock::now();
      if (now - abuse->second.lastEmote < std::chrono::milliseconds(emoteCooldownMs_))
      {
        ++totalRateLimitRejects_;
        return;
      }
      abuse->second.lastEmote = now;
      outgoing = {{"type", "emote"}, {"protocolVersion", protocolVersion}, {"serverTimeMs", unixTimeMs()}, {"room", player->roomCode}, {"id", player->id}, {"emote", *emote}};
    }
    broadcastRoom(outgoing.at("room").get<std::string>(), outgoing);
  }

  void GameServer::handleVote(ClientConnection *session, const nlohmann::json &message)
  {
    const auto map = message.find("map");
    if (map == message.end() || !map->is_string())
    {
      send(session, errorMessage("map must be a string"));
      return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    Player *player = sessionPlayerLocked(session);
    if (player == nullptr)
    {
      return;
    }
    const auto &options = roomStateLocked(player->roomCode).voteOptions;
    if (const auto choice = std::find(options.begin(), options.end(), map->get_ref<const std::string &>()); choice != options.end())
    {
      player->mapVote = *choice;
    }
  }

  void GameServer::handleResync(ClientConnection *session)
  {
    std::lock_guard<std::mutex> lock(mutex_);
    // Only attached clients (players and spectators alike) have a baseline.
    if (!sessionProtocol_.contains(session))
    {
      return;
    }
    if (const auto sit = sessionToPlayer_.find(session); sit != sessionToPlayer_.end())
    {
      if (const auto pit = players_.find(sit->second); pit != players_.end())
      {
        pit->second.lastSeen = std::chrono::steady_clock::now();
      }
    }
    // Queued under the lock for the same reason as in handleJoin.
    send(session, attachSnapshotLocked(session, session->roomCode));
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
      std::string persistentState;

      {
        std::lock_guard<std::mutex> lock(mutex_);
        ++currentTick_;
        mergeStoredRecordsLocked();
        step(std::min(elapsed.count(), 0.2));
        cleanupStaleLocked(leftEvents);
        closeIdleSessionsLocked(now);
        if (stateDirty_)
        {
          stateDirty_ = false;
          persistentState = persistentStateLocked();
        }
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
      if (!persistentState.empty())
      {
        writePersistentState(persistentState);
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
      room.mode = officialRoomMode(roomCode).value_or(GameMode::Rush);
      room.roundStartedAt = now;
      room.roundId = makeResumeToken();
      room.intermissionUntil = now;
      room.rng.seed(rng_());
      resetRoomObjectsLocked(room, now);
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

  void GameServer::closeIdleSessionsLocked(std::chrono::steady_clock::time_point now)
  {
    if (currentTick_ % static_cast<std::uint64_t>(tickRateTarget_) != 0)
    {
      return;
    }
    // Sockets that never join would otherwise hold connection slots forever.
    // Entries are erased by onClose, which needs this mutex, so the raw keys
    // stay valid for the duration of the loop.
    for (const auto &[session, abuse] : sessionAbuse_)
    {
      if (!sessionToPlayer_.contains(session) && !spectators_.contains(session) &&
          now - abuse.idleSince > std::chrono::seconds(limits_.unjoinedTimeoutSeconds))
      {
        closeSession(session, "idle");
      }
    }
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
          it = erasePlayerLocked(it);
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
          it = erasePlayerLocked(it);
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
