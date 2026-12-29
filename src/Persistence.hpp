#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

#include "Records.hpp"

namespace pqxx
{
  class connection;
}

namespace arena
{
  struct MatchParticipantRecord
  {
    std::string id;
    std::string name;
    bool bot{false};
    int score{0};
    int orbPickups{0};
    int powerups{0};
    int quests{0};
    int controlZonePoints{0};
    int abilitiesUsed{0};
    bool winner{false};
  };

  struct MatchRecord
  {
    std::string roomCode{"public"};
    std::uint64_t round{0};
    std::string endedAt;
    std::string winnerId;
    std::string winnerName;
    int winnerScore{0};
    int durationSeconds{0};
    std::string mode{"rush"};
    std::string map{"center"};
    std::vector<MatchParticipantRecord> participants;
  };

  struct PersistenceStatus
  {
    bool configured{false};
    bool enabled{false};
    std::uint64_t queuedWrites{0};
    std::uint64_t savedMatches{0};
    std::uint64_t failedWrites{0};
    std::uint64_t schemaVersion{0};
    std::string lastError;
  };

  class PersistenceStore
  {
  public:
    explicit PersistenceStore(
        std::string databaseUrl,
        std::filesystem::path migrationsDir = {},
        std::size_t matchHistoryLimit = 50,
        bool runMigrations = true);
    ~PersistenceStore();

    PersistenceStore(const PersistenceStore &) = delete;
    PersistenceStore &operator=(const PersistenceStore &) = delete;

    [[nodiscard]] PersistenceStatus status() const;
    [[nodiscard]] bool enabled() const noexcept { return enabled_.load(); }
    void enqueue(std::variant<MatchRecord, NameClaim, ScoreRecord> record);
    // Names and scores found in the database. Set once, as soon as it answers.
    [[nodiscard]] std::optional<StoredRecords> takeRecords();
    [[nodiscard]] nlohmann::json leaderboardJson(std::size_t limit = 10, const std::string &roomCode = {}, int days = 0) const;
    [[nodiscard]] nlohmann::json matchesJson(std::size_t limit = 20, const std::string &roomCode = {}) const;

  private:
    void migrate();
    void loadSchemaVersion();
    void loadRecords();
    void workerLoop();
    void save(const MatchRecord &record, pqxx::connection &connection);
    void save(const NameClaim &claim, pqxx::connection &connection);
    void save(const ScoreRecord &record, pqxx::connection &connection);
    [[nodiscard]] nlohmann::json participantsJson(const MatchRecord &record) const;
    void setLastError(std::string message) const;
    [[nodiscard]] pqxx::connection &readConnectionLocked() const;

    struct PendingWrite
    {
      std::variant<MatchRecord, NameClaim, ScoreRecord> record;
      int failures{0};
    };

    std::string databaseUrl_;
    std::filesystem::path migrationsDir_;
    std::size_t matchHistoryLimit_{50};
    std::atomic<bool> configured_{false};
    std::atomic<bool> enabled_{false};
    std::atomic<bool> stopping_{false};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<PendingWrite> queue_;
    std::optional<StoredRecords> records_;
    std::thread worker_;
    std::atomic<std::uint64_t> savedMatches_{0};
    std::atomic<std::uint64_t> failedWrites_{0};
    std::atomic<std::uint64_t> schemaVersion_{0};
    mutable std::string lastError_;
    mutable std::mutex readMutex_;
    mutable std::unique_ptr<pqxx::connection> readConnection_;
  };
}
