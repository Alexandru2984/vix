#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "GameRules.hpp"
#include "Player.hpp"
#include "Persistence.hpp"
#include "Records.hpp"
#include "World.hpp"

namespace arena
{
  class GameServer
  {
  public:
    struct Limits
    {
      std::size_t maxConnections{2048};
      std::size_t maxPlayersPerRoom{64};
      std::size_t maxActiveRooms{128};
      std::size_t maxConnectionsPerIp{16};
      std::size_t maxRoomsPerIp{4};
      int unjoinedTimeoutSeconds{60};
      int stalePlayerSeconds{20};
      int resumeGraceSeconds{45};
      double wsMessageBurst{36.0};
      double wsMessageRefillPerSecond{14.0};
      std::uint32_t maxInvalidMessagesPerConnection{5};
      std::vector<std::string> benchmarkSourceIps;
      std::size_t benchmarkMaxPlayersPerRoom{256};
      std::size_t benchmarkMaxConnectionsPerIp{128};
      double benchmarkWsMessageBurst{120.0};
      double benchmarkWsMessageRefillPerSecond{60.0};
      bool runDatabaseMigrations{true};
      int roundSeconds{180};
      int intermissionSeconds{12};
      // "auto" follows the calendar; "off" or an event id overrides it.
      std::string weeklyEvent{"off"};
    };

    explicit GameServer(std::filesystem::path dataDir = {}, std::string databaseUrl = {}, std::filesystem::path migrationsDir = {});
    GameServer(std::filesystem::path dataDir, std::string databaseUrl, std::filesystem::path migrationsDir, Limits limits);
    ~GameServer();

    GameServer(const GameServer &) = delete;
    GameServer &operator=(const GameServer &) = delete;

    void start();
    void stop();

    [[nodiscard]] bool onOpen(const std::shared_ptr<ClientConnection> &session);
    void onClose(ClientConnection *session);
    void onMessage(ClientConnection *session, const std::string &payload);

    [[nodiscard]] nlohmann::json healthJson() const;
    [[nodiscard]] nlohmann::json readyJson() const;
    [[nodiscard]] nlohmann::json stateJson(const std::string &roomCode = {}) const;
    [[nodiscard]] nlohmann::json statsJson(const std::string &roomCode = {}) const;
    [[nodiscard]] nlohmann::json roomsJson() const;
    [[nodiscard]] nlohmann::json leaderboardJson(const std::string &roomCode = {}, int days = 0) const;
    [[nodiscard]] nlohmann::json matchesJson(const std::string &roomCode = {}) const;
    // `scoreId` adds the place of that official result.
    [[nodiscard]] nlohmann::json dailyJson(const std::string &scoreId = {}) const;
    [[nodiscard]] std::optional<nlohmann::json> challengeJson(const std::string &id) const;
    [[nodiscard]] std::string metricsText() const;

    [[nodiscard]] int tickRateTarget() const noexcept { return tickRateTarget_; }

  private:
    struct Orb
    {
      std::string id;
      double x{0.0};
      double y{0.0};
      int value{5};
      std::string color{"#66ccff"};
      bool golden{false};
    };

    struct Powerup
    {
      std::string id;
      std::string kind{"speed"};
      double x{0.0};
      double y{0.0};
      double durationSeconds{0.0};
      std::string color{"#c9a7ff"};
    };

    struct Hazard
    {
      std::string id;
      double x{0.0};
      double y{0.0};
      double radius{46.0};
      double penaltyPerSecond{3.0};
      std::string color{"#ff5c8a"};
    };

    struct GameEvent
    {
      std::uint64_t id{0};
      std::string type{};
      std::string text{};
      std::string timestamp{};
      // Structured form of `text`, so that clients can localise the feed.
      std::string actorId{};
      std::string actor{};
      std::string target{};
      int value{0};
    };

    // A room for one person on a court that others play as well.
    struct RunState
    {
      std::string seed;
      GameMode mode{GameMode::Rush};
      std::size_t map{0};
      // Whether the current round is somebody's one attempt of the day.
      bool official{false};
      // Opened through a link: the target stays the score behind it.
      bool linked{false};
      std::string targetName;
      int targetScore{0};
    };

    struct RoomState
    {
      // Decides everything that is placed on the court, so that rooms with the
      // same seed look the same. Bots think with the shared generator.
      std::mt19937 rng;
      std::string roundId;
      // Budget identity of the client whose join created a private room.
      std::string ownerKey;
      std::vector<Orb> orbs;
      std::vector<Powerup> powerups;
      std::vector<Hazard> hazards;
      std::deque<GameEvent> eventHistory;
      std::uint64_t nextOrbNumber{1};
      std::uint64_t nextPowerupNumber{1};
      std::uint64_t nextHazardNumber{1};
      std::uint64_t nextEventNumber{1};
      std::uint64_t roundNumber{1};
      std::uint64_t totalRoundsCompleted{0};
      std::chrono::steady_clock::time_point roundStartedAt;
      std::chrono::steady_clock::time_point intermissionUntil;
      bool intermission{false};
      std::string lastWinnerId;
      std::string lastWinnerName{"No winner yet"};
      int lastWinnerScore{0};
      int lastWinnerTeam{-1};

      GameMode mode{GameMode::Rush};
      std::size_t map{0};
      std::optional<WeeklyEvent> event;
      std::optional<RunState> run;
      double zoneX{controlZoneX_};
      double zoneY{controlZoneY_};
      std::chrono::steady_clock::time_point zoneMovesAt;
      std::chrono::steady_clock::time_point goldenOrbAt;
      bool frenzy{false};
      double crownX{0.0};
      double crownY{0.0};
      // Empty while the crown lies on the floor.
      std::string crownHolder;
      int botLevel{normalBotLevel};
      std::chrono::steady_clock::time_point botLevelCheckAt;
      // Points of players who left, so quitting cannot hurt a team.
      std::array<int, 2> teamCarry{};
      std::vector<std::string> voteOptions;
      // Final standings and awards, shown until the next round starts.
      nlohmann::json results;
    };

    struct ClientProtocolState
    {
      int version{1};
      bool supportsSnapshotDelta{false};
      std::uint64_t lastSnapshotId{0};
      // Shared, immutable baseline snapshot. Every client that acknowledged the
      // same snapshot id points at the same object, so advancing a client's
      // baseline is a pointer copy rather than a deep JSON copy.
      std::shared_ptr<const nlohmann::json> lastSnapshot;
    };

    struct LeaderboardEntry
    {
      std::string name;
      std::uint64_t rounds{0};
      std::uint64_t wins{0};
      std::uint64_t totalScore{0};
      int bestScore{0};
      std::string lastPlayedAt;
    };

    struct SessionAbuseState
    {
      double messageTokens{0.0};
      std::chrono::steady_clock::time_point lastRefill;
      std::uint32_t invalidMessages{0};
      // Cooldowns live on the connection, not the player, so leaving and
      // rejoining cannot reset them.
      std::chrono::steady_clock::time_point lastChat;
      std::chrono::steady_clock::time_point lastEmote;
      double joinTokens{4.0};
      std::chrono::steady_clock::time_point lastJoinRefill;
      std::chrono::steady_clock::time_point idleSince;
    };

    struct AddressState
    {
      std::size_t connections{0};
      double chatTokens{0.0};
      std::chrono::steady_clock::time_point lastChatRefill;
    };

    struct CachedJson
    {
      std::chrono::steady_clock::time_point expiresAt;
      nlohmann::json value;
    };

    using SessionPtr = std::shared_ptr<ClientConnection>;
    using PreparedPayload = std::pair<SessionPtr, std::string>;

    // A client's acknowledged baseline captured under the lock so the (heavy)
    // delta serialization can run afterwards without holding the game mutex.
    struct SessionBaseline
    {
      SessionPtr session;
      bool supportsDelta{false};
      std::uint64_t baselineId{0};
      std::shared_ptr<const nlohmann::json> baseline;
    };

    // One room's serialization work: the immutable snapshot plus the captured
    // baselines of every session that should receive it. Independent per room,
    // so jobs can be serialized in parallel off the game mutex.
    struct RoomSerializationJob
    {
      std::shared_ptr<const nlohmann::json> snapshot;
      std::vector<SessionBaseline> clients;
    };

    void handleJoin(ClientConnection *session, const nlohmann::json &message);
    void handleLeave(ClientConnection *session);
    [[nodiscard]] bool consumeJoinTokenLocked(SessionAbuseState &abuse) const;
    [[nodiscard]] bool consumeChatTokenLocked(const std::string &addressKey);
    // Sends the state a freshly attached client needs and resets its baseline.
    [[nodiscard]] nlohmann::json attachSnapshotLocked(ClientConnection *session, const std::string &roomCode);
    [[nodiscard]] std::vector<nlohmann::json> chatHistoryLocked(const std::string &roomCode) const;
    // Disconnected players keep a slot during the resume grace period. These
    // reclaim such slots so that they can never lock out a live player.
    void trimDetachedForOwnerLocked(const std::string &ownerKey);
    bool evictOldestDetachedLocked(const std::string &roomCode);
    bool evictAbandonedRoomLocked(const std::string &ownerKey = {});
    [[nodiscard]] std::string roomAdmissionErrorLocked(const std::string &roomCode, const std::string &ownerKey);
    [[nodiscard]] bool nameTakenLocked(const std::string &name, const std::string &roomCode) const;
    [[nodiscard]] std::string uniqueNameLocked(const std::string &requested, const std::string &roomCode, std::uint64_t number, const std::string &owner = {}) const;
    void closeIdleSessionsLocked(std::chrono::steady_clock::time_point now);
    void dispatchMessage(ClientConnection *session, const std::string &payload);
    [[nodiscard]] nlohmann::json cachedQuery(const std::string &key, const std::function<nlohmann::json()> &query) const;
    void handleInput(ClientConnection *session, const nlohmann::json &message);
    void handleChat(ClientConnection *session, const nlohmann::json &message);
    void handlePing(ClientConnection *session, const nlohmann::json &message);
    void handleAbility(ClientConnection *session, const nlohmann::json &message);
    void handleResync(ClientConnection *session);
    void handleEmote(ClientConnection *session, const nlohmann::json &message);
    void handleVote(ClientConnection *session, const nlohmann::json &message);
    void handleShare(ClientConnection *session);
    void handleReplay(ClientConnection *session);
    void handleReserveName(ClientConnection *session, const nlohmann::json &message);
    [[nodiscard]] static bool isRunRoom(const std::string &roomCode);
    [[nodiscard]] static std::string makeRunRoomCode();
    // "daily" or the id of a shared score.
    [[nodiscard]] std::optional<RunState> findRunLocked(const std::string &challenge) const;
    // Puts the room back to the first moment of its court.
    void beginRunRoundLocked(RoomState &room, const std::string &owner);
    void finishRunLocked(RoomState &room, Player &player);
    void finishRunRoundLocked(RoomState &room, const std::string &roomCode);
    [[nodiscard]] std::string recordScoreLocked(const RoomState &room, const Player &player, const std::string &seed, const std::string &day);
    [[nodiscard]] nlohmann::json runJsonLocked(const RunState &run) const;
    void mergeStoredRecordsLocked();
    [[nodiscard]] Player *sessionPlayerLocked(ClientConnection *session);
    [[nodiscard]] bool consumeMessageToken(ClientConnection *session);
    [[nodiscard]] bool recordInvalidMessage(ClientConnection *session);
    void closeSession(ClientConnection *session, const std::string &reason);

    void tickLoop();
    void step(double dt);
    void ensureBotsLocked(std::chrono::steady_clock::time_point now);
    void removeBotsLocked(const std::string &roomCode = {});
    void updateBotsLocked(std::chrono::steady_clock::time_point now);
    [[nodiscard]] Player spawnBotLocked(std::chrono::steady_clock::time_point now, const std::string &roomCode);
    void chooseBotTargetLocked(Player &bot, std::chrono::steady_clock::time_point now);
    // Moves the room's bots one level towards the strength of its best human.
    void adaptBotsLocked(RoomState &room, const std::string &roomCode, std::chrono::steady_clock::time_point now);
    [[nodiscard]] const Player *richestRivalLocked(const Player &bot) const;
    [[nodiscard]] std::size_t humanCountLocked() const;
    [[nodiscard]] std::size_t spectatorCountLocked(const std::string &roomCode) const;
    [[nodiscard]] std::size_t botCountLocked() const;
    [[nodiscard]] std::size_t humanCountLocked(const std::string &roomCode) const;
    [[nodiscard]] std::size_t botCountLocked(const std::string &roomCode) const;
    [[nodiscard]] bool canCreateRoomLocked(const std::string &roomCode) const;
    void pruneEmptyRoomLocked(const std::string &roomCode);
    [[nodiscard]] RoomState &roomStateLocked(const std::string &roomCode);
    [[nodiscard]] const RoomState *roomStateLocked(const std::string &roomCode) const;
    [[nodiscard]] std::vector<std::string> activeRoomCodesLocked() const;
    void ensureOrbsLocked(RoomState &room);
    void ensurePowerupsLocked(RoomState &room);
    void ensureHazardsLocked(RoomState &room);
    void updateRoundLocked(RoomState &room, const std::string &roomCode);
    void finishRoundLocked(RoomState &room, std::chrono::steady_clock::time_point now, const std::string &roomCode);
    void startNextRoundLocked(RoomState &room, std::chrono::steady_clock::time_point now, const std::string &roomCode);
    void loadPersistentStateLocked();
    [[nodiscard]] std::string persistentStateLocked() const;
    void writePersistentState(const std::string &payload) const;
    void recordRoundLocked(RoomState &room, const std::string &roomCode);
    void pruneLeaderboardLocked();
    [[nodiscard]] MatchRecord matchRecordLocked(const RoomState &room, const std::string &endedAt, const std::string &roomCode) const;
    [[nodiscard]] nlohmann::json leaderboardJsonLocked(std::size_t limit = 10, const std::string &roomCode = {}, const std::string &since = {}) const;
    [[nodiscard]] nlohmann::json matchesJsonLocked(std::size_t limit = 20, const std::string &roomCode = {}) const;
    void handleOrbPickupsLocked(RoomState &room, const std::string &roomCode);
    void handlePowerupPickupsLocked(RoomState &room, const std::string &roomCode);
    void handleHazardsLocked(RoomState &room, const std::string &roomCode, double dt);
    void handleControlZoneLocked(RoomState &room, const std::string &roomCode, double dt);
    void handleCrownLocked(RoomState &room, const std::string &roomCode, double dt);
    void dropCrownLocked(RoomState &room);
    void updateRoomFeaturesLocked(RoomState &room, const std::string &roomCode, std::chrono::steady_clock::time_point now);
    [[nodiscard]] std::optional<WeeklyEvent> currentEvent() const;
    void resetRoomObjectsLocked(RoomState &room, std::chrono::steady_clock::time_point now);
    void collectOrbLocked(RoomState &room, Player &player, const Orb &orb, std::chrono::steady_clock::time_point now);
    void applyPowerupLocked(Player &player, const Powerup &powerup, std::chrono::steady_clock::time_point now);
    void steerBotLocked(Player &bot, const RoomState &room, std::chrono::steady_clock::time_point now);
    [[nodiscard]] static const World &worldFor(const RoomState &room);
    [[nodiscard]] int balancedTeamLocked(const std::string &roomCode, bool forBot) const;
    [[nodiscard]] std::array<int, 2> teamScoresLocked(const RoomState &room, const std::string &roomCode) const;
    [[nodiscard]] static bool isWinner(const RoomState &room, const Player &player);
    [[nodiscard]] nlohmann::json resultsJsonLocked(const RoomState &room, const std::string &roomCode) const;
    // The only way players leave the simulation: releases what they held.
    std::unordered_map<std::string, Player>::iterator erasePlayerLocked(std::unordered_map<std::string, Player>::iterator it);
    void erasePlayersLocked(const std::function<bool(const Player &)> &match);
    void applyDashLocked(Player &player, std::chrono::steady_clock::time_point now);
    void resolveDashBumpsLocked(Player &dasher, std::chrono::steady_clock::time_point now);
    void addEventLocked(const std::string &roomCode, GameEvent event);
    void cleanupStaleLocked(std::vector<nlohmann::json> &leftEvents);
    [[nodiscard]] nlohmann::json snapshotLocked(std::uint64_t tick, std::uint64_t snapshotId, const std::string &roomCode) const;
    [[nodiscard]] nlohmann::json snapshotDeltaLocked(const nlohmann::json &current, const nlohmann::json &previous, std::uint64_t baseSnapshotId) const;
    [[nodiscard]] nlohmann::json orbsJsonLocked(const RoomState &room) const;
    [[nodiscard]] nlohmann::json powerupsJsonLocked(const RoomState &room) const;
    [[nodiscard]] nlohmann::json hazardsJsonLocked(const RoomState &room) const;
    [[nodiscard]] nlohmann::json controlZoneJson(const RoomState &room) const;
    [[nodiscard]] nlohmann::json crownJsonLocked(const RoomState &room) const;
    [[nodiscard]] nlohmann::json roundJsonLocked(const RoomState &room, const std::string &roomCode) const;
    [[nodiscard]] nlohmann::json eventsJsonLocked(const RoomState &room) const;
    [[nodiscard]] std::vector<SessionPtr> liveSessionsLocked(const std::string &roomCode = {}) const;
    // Phase 1 (under the game mutex): capture each session's baseline and
    // advance it to the new snapshot. Cheap: pointer copies, no serialization.
    [[nodiscard]] RoomSerializationJob captureRoomBaselinesLocked(const std::vector<SessionPtr> &sessions, const std::shared_ptr<const nlohmann::json> &snapshot);
    // Phase 2 (no lock held): turn a job into per-session wire payloads.
    [[nodiscard]] std::vector<PreparedPayload> serializeRoomPayloads(const RoomSerializationJob &job) const;
    // Serialize every room's job, spreading the work across the pool when there
    // is more than one job; falls back to inline serialization otherwise.
    [[nodiscard]] std::vector<PreparedPayload> serializeJobs(std::vector<RoomSerializationJob> &jobs);
    void startSerializationPool();
    void stopSerializationPool();

    void send(ClientConnection *session, const nlohmann::json &message);
    void broadcast(const nlohmann::json &message);
    void broadcastRoom(const std::string &roomCode, const nlohmann::json &message);
    void broadcastTo(const std::vector<SessionPtr> &sessions, const nlohmann::json &message);
    void sendPrepared(const std::vector<PreparedPayload> &payloads, bool snapshotLike);
    void recordTickDurationLocked(std::uint64_t durationUs);
    [[nodiscard]] bool benchmarkSourceLocked(const std::string &ip) const;
    [[nodiscard]] std::size_t maxPlayersForIpLocked(const std::string &ip) const;
    [[nodiscard]] std::size_t maxConnectionsForIpLocked(const std::string &ip) const;
    [[nodiscard]] double wsMessageBurstForIpLocked(const std::string &ip) const;
    [[nodiscard]] double wsMessageRefillForIpLocked(const std::string &ip) const;

    [[nodiscard]] static std::string randomColor(std::mt19937 &rng);
    [[nodiscard]] static std::string makeResumeToken();
    void detachPlayerLocked(Player &player, std::chrono::steady_clock::time_point now);
    [[nodiscard]] Orb spawnOrbLocked(RoomState &room);
    [[nodiscard]] Powerup spawnPowerupLocked(RoomState &room);
    [[nodiscard]] Hazard spawnHazardLocked(RoomState &room);

    mutable std::mutex mutex_;
    std::unordered_map<std::string, Player> players_;
    std::unordered_map<ClientConnection *, std::string> sessionToPlayer_;
    std::unordered_map<ClientConnection *, std::weak_ptr<ClientConnection>> spectators_;
    std::unordered_map<ClientConnection *, ClientProtocolState> sessionProtocol_;
    std::unordered_map<ClientConnection *, SessionAbuseState> sessionAbuse_;
    std::unordered_map<std::string, AddressState> addresses_;
    std::unordered_map<std::string, std::deque<nlohmann::json>> chatHistoryByRoom_;
    std::unordered_map<std::string, RoomState> rooms_;
    std::unordered_map<std::string, LeaderboardEntry> leaderboard_;
    std::deque<nlohmann::json> matchHistory_;
    NameBook names_;
    ScoreBook scores_;
    // False until the database has delivered what it knows.
    bool recordsReady_{true};
    DailyQuota nameQuota_{20};
    DailyQuota attemptQuota_{60};
    DailyQuota shareQuota_{200};
    std::mt19937 rng_;
    std::filesystem::path dataDir_;
    std::filesystem::path stateFile_;
    std::unique_ptr<PersistenceStore> persistence_;
    bool stateDirty_{false};
    mutable std::mutex queryCacheMutex_;
    mutable std::unordered_map<std::string, CachedJson> queryCache_;

    std::atomic<bool> running_{false};
    std::thread tickThread_;

    // Worker pool that serializes room snapshots off the game mutex. Separate
    // from the network IO threads so heavy JSON work never starves socket IO.
    std::vector<std::thread> serializationPool_;
    std::queue<std::function<void()>> serializationTasks_;
    std::mutex serializationMutex_;
    std::condition_variable serializationCv_;
    bool serializationStop_{false};

    std::chrono::steady_clock::time_point startedAt_;
    std::uint64_t nextPlayerNumber_{1};
    std::uint64_t totalConnections_{0};
    std::uint64_t totalChatMessages_{0};
    std::uint64_t totalOrbPickups_{0};
    std::uint64_t totalControlZonePoints_{0};
    std::uint64_t totalPowerupsSinceStart_{0};
    std::uint64_t totalHazardDamage_{0};
    std::uint64_t totalQuestsCompleted_{0};
    std::uint64_t totalBumpsSinceStart_{0};
    std::uint64_t nextBotNumber_{1};
    std::uint64_t totalRoundsCompleted_{0};
    std::uint64_t currentTick_{0};
    std::uint64_t nextSnapshotId_{1};
    std::deque<std::uint64_t> recentTickDurationsUs_;
    std::uint64_t totalTicks_{0};
    std::uint64_t maxTickDurationUs_{0};
    Limits limits_;

    static constexpr int tickRateTarget_{20};
    static constexpr std::size_t targetPlayersWithBots_{4};
    static constexpr std::size_t maxBots_{3};
    static constexpr std::size_t maxRunsPerIp_{8};
    // Longer than a normal intermission: there is a result to look at and share.
    static constexpr int runIntermissionFactor_{3};
    static constexpr int botLevelCheckSeconds_{30};
    static constexpr int orbQuestGoal_{3};
    static constexpr int orbQuestReward_{20};
    static constexpr double playerSpeed_{235.0};
    static constexpr std::size_t targetOrbCount_{18};
    static constexpr std::size_t targetPowerupCount_{5};
    static constexpr std::size_t targetHazardCount_{5};
    static constexpr double orbRadius_{12.0};
    static constexpr double powerupRadius_{14.0};
    static constexpr double hazardRadius_{46.0};
    static constexpr double hazardPenaltyPerSecond_{3.0};
    static constexpr int hazardEventCooldownMs_{1300};
    static constexpr double speedBoostMultiplier_{1.55};
    static constexpr double dashDistance_{170.0};
    static constexpr int dashCooldownMs_{2600};
    static constexpr int bumpProtectionMs_{1500};
    static constexpr int bumpMinSteal_{4};
    static constexpr double bumpKnockback_{56.0};
    static constexpr int shieldDurationMs_{3200};
    static constexpr int shieldCooldownMs_{10000};
    static constexpr int magnetDurationMs_{5200};
    static constexpr int magnetCooldownMs_{12000};
    static constexpr double magnetRadius_{210.0};
    static constexpr double controlZoneX_{1000.0};
    static constexpr double controlZoneY_{600.0};
    static constexpr double controlZoneRadius_{150.0};
    static constexpr double controlPointsPerSecond_{2.0};
    static constexpr int queryCacheSeconds_{5};
    static constexpr std::size_t queryCacheLimit_{256};
    static constexpr int chatCooldownMs_{800};
    static constexpr double addressChatBurst_{8.0};
    static constexpr double addressChatRefillPerSecond_{2.0};
    static constexpr double joinBurst_{4.0};
    static constexpr double joinRefillPerSecond_{0.5};
    static constexpr int emoteCooldownMs_{1000};
    static constexpr int frenzySeconds_{30};
    static constexpr int goldenOrbValue_{40};
    static constexpr int goldenOrbIntervalSeconds_{40};
    // Gold event: more stars, worth less each.
    static constexpr std::ptrdiff_t goldRushOrbs_{8};
    static constexpr int goldRushValue_{20};
    static constexpr int goldRushIntervalSeconds_{1};
    static constexpr int turboDashCooldownMs_{1300};
    // How quickly a player on ice takes up a new direction, per second.
    static constexpr double iceGrip_{2.4};
    static constexpr int zoneMoveSeconds_{45};
    static constexpr int comboWindowMs_{2500};
    static constexpr int comboMaxBonus_{5};
    static constexpr int speedBoostMs_{6000};
    static constexpr int doublePointsMs_{8000};
    static constexpr int frostMs_{3000};
    static constexpr double frostRadius_{340.0};
    static constexpr double frostMultiplier_{0.55};
    static constexpr double crownPointsPerSecond_{3.0};
    static constexpr double crownHolderMultiplier_{0.92};
    static constexpr double crownPickupRadius_{16.0};
    static constexpr std::size_t tickDurationSampleLimit_{512};
    static constexpr std::size_t matchHistoryLimit_{50};
    static constexpr std::uintmax_t maxPersistentStateBytes_{4 * 1024 * 1024};
    static constexpr std::size_t maxPersistentRecords_{2000};
    static constexpr std::size_t maxPersistentLeaderboardEntries_{500};

    std::atomic<std::uint64_t> totalMessagesReceived_{0};
    std::atomic<std::uint64_t> totalMessageBytesReceived_{0};
    std::atomic<std::uint64_t> totalMessagesSent_{0};
    std::atomic<std::uint64_t> totalMessageBytesSent_{0};
    std::atomic<std::uint64_t> totalSnapshotsSent_{0};
    std::atomic<std::uint64_t> totalSnapshotBytesSent_{0};
    std::atomic<std::uint64_t> totalSnapshotDeltasSent_{0};
    std::atomic<std::uint64_t> totalSnapshotDeltaBytesSent_{0};
    std::atomic<std::uint64_t> totalRejectedMessages_{0};
    std::atomic<std::uint64_t> totalRateLimitRejects_{0};
    std::atomic<std::uint64_t> totalSendFailures_{0};
    std::atomic<std::uint64_t> totalRejectedConnections_{0};
    std::atomic<std::uint64_t> totalProtocolViolations_{0};
  };
}
