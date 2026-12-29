#include "Persistence.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <utility>

#include <pqxx/pqxx>

#include "Utils.hpp"

namespace arena
{
  namespace
  {
    constexpr std::size_t maxQueuedWrites = 512;
    // Names and scores can be written again safely, so an outage of a few
    // minutes loses none of them.
    constexpr int maxWriteFailures = 60;
    constexpr std::size_t maxMigrationFiles = 128;
    constexpr std::uintmax_t maxMigrationFileBytes = 256 * 1024;

    std::string limitString(std::size_t limit, std::size_t fallback)
    {
      const std::size_t clamped = std::clamp(limit == 0 ? fallback : limit, std::size_t{1}, std::size_t{100});
      return std::to_string(clamped);
    }

    std::string readTextFile(const std::filesystem::path &path)
    {
      std::error_code ec;
      const auto size = std::filesystem::file_size(path, ec);
      if (ec)
      {
        throw std::runtime_error("failed to inspect migration file: " + path.string());
      }
      if (size > maxMigrationFileBytes)
      {
        throw std::runtime_error("migration file is too large: " + path.string());
      }

      std::ifstream in(path, std::ios::binary);
      if (!in)
      {
        throw std::runtime_error("failed to read migration file: " + path.string());
      }
      return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

    std::uint64_t migrationVersion(const std::filesystem::path &path)
    {
      const std::string name = path.filename().string();
      std::size_t i = 0;
      while (i < name.size() && std::isdigit(static_cast<unsigned char>(name[i])))
      {
        ++i;
      }
      if (i == 0 || i >= name.size() || name[i] != '_')
      {
        return 0;
      }
      try
      {
        return std::stoull(name.substr(0, i));
      }
      catch (...)
      {
        return 0;
      }
    }
  }

  PersistenceStore::PersistenceStore(
      std::string databaseUrl,
      std::filesystem::path migrationsDir,
      std::size_t matchHistoryLimit,
      bool runMigrations)
      : databaseUrl_(std::move(databaseUrl)),
        migrationsDir_(std::move(migrationsDir)),
        matchHistoryLimit_(matchHistoryLimit)
  {
    configured_ = !databaseUrl_.empty();
    if (!configured_.load())
    {
      return;
    }

    try
    {
      if (runMigrations)
      {
        migrate();
      }
      else
      {
        loadSchemaVersion();
      }
      loadRecords();
      enabled_ = true;
      std::cout << "PostgreSQL persistence enabled\n";
    }
    catch (const std::exception &e)
    {
      enabled_ = false;
      setLastError(e.what());
      std::cerr << "PostgreSQL persistence disabled: " << e.what() << '\n';
    }
    // Runtime identities only read an existing schema. A database starting
    // after this process must not leave persistence disabled until a restart.
    // Migration failures remain explicit; never retry DDL in the web worker.
    if (enabled_.load() || !runMigrations)
      worker_ = std::thread(&PersistenceStore::workerLoop, this);
  }

  PersistenceStore::~PersistenceStore()
  {
    stopping_ = true;
    cv_.notify_all();
    if (worker_.joinable())
    {
      worker_.join();
    }
  }

  PersistenceStatus PersistenceStore::status() const
  {
    std::lock_guard<std::mutex> lock(mutex_);
    return {
        configured_.load(),
        enabled_.load(),
        static_cast<std::uint64_t>(queue_.size()),
        savedMatches_.load(),
        failedWrites_.load(),
        schemaVersion_.load(),
        lastError_};
  }

  void PersistenceStore::enqueue(std::variant<MatchRecord, NameClaim, ScoreRecord> record)
  {
    if (!configured_.load() || !worker_.joinable())
    {
      return;
    }

    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (queue_.size() >= maxQueuedWrites)
      {
        ++failedWrites_;
        lastError_ = "persistence queue full";
        return;
      }
      queue_.push_back({std::move(record)});
    }
    cv_.notify_one();
  }

  nlohmann::json PersistenceStore::leaderboardJson(std::size_t limit, const std::string &roomCode, int days) const
  {
    nlohmann::json result = {
        {"service", "vix-arena"},
        {"source", "postgresql"},
        {"room", roomCode.empty() ? nlohmann::json(nullptr) : nlohmann::json(roomCode)},
        {"updatedAt", isoTimestampUtc()},
        {"entries", nlohmann::json::array()},
    };

    std::lock_guard<std::mutex> readLock(readMutex_);
    try
    {
      pqxx::connection &connection = readConnectionLocked();
      pqxx::read_transaction tx(connection);
      // `days` is one of a few fixed windows and never carries client text.
      const std::string sql = std::string(R"sql(
SELECT
  name,
  count(*)::BIGINT AS rounds,
  count(*) FILTER (WHERE is_winner)::BIGINT AS wins,
  coalesce(sum(score), 0)::BIGINT AS total_score,
  coalesce(max(score), 0)::INTEGER AS best_score,
  coalesce(avg(score), 0)::DOUBLE PRECISION AS average_score,
  to_char(max(ended_at AT TIME ZONE 'UTC'), 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS last_played_at
FROM vix_match_players
WHERE NOT is_bot
)sql") + (days > 0 ? " AND ended_at >= now() - interval '" + std::to_string(days) + " days'" : "") +
                              (roomCode.empty() ? "" : " AND room_code = $2") + R"sql(
GROUP BY name
ORDER BY wins DESC, best_score DESC, total_score DESC, name ASC
LIMIT $1
)sql";
      const auto rows = roomCode.empty()
                            ? tx.exec_params(sql, limitString(limit, 10))
                            : tx.exec_params(sql, limitString(limit, 10), roomCode);

      std::size_t rank = 1;
      for (const auto &row : rows)
      {
        result["entries"].push_back({
            {"rank", rank++},
            {"name", row["name"].c_str()},
            {"rounds", row["rounds"].as<std::uint64_t>()},
            {"wins", row["wins"].as<std::uint64_t>()},
            {"totalScore", row["total_score"].as<std::uint64_t>()},
            {"averageScore", row["average_score"].as<double>()},
            {"bestScore", row["best_score"].as<int>()},
            {"lastPlayedAt", row["last_played_at"].c_str()},
        });
      }
      tx.commit();
      result["updatedAt"] = isoTimestampUtc();
      return result;
    }
    catch (const std::exception &e)
    {
      readConnection_.reset();
      setLastError(e.what());
      throw;
    }
  }

  nlohmann::json PersistenceStore::matchesJson(std::size_t limit, const std::string &roomCode) const
  {
    nlohmann::json result = {
        {"service", "vix-arena"},
        {"source", "postgresql"},
        {"room", roomCode.empty() ? nlohmann::json(nullptr) : nlohmann::json(roomCode)},
        {"updatedAt", ""},
        {"matches", nlohmann::json::array()},
    };

    std::lock_guard<std::mutex> readLock(readMutex_);
    try
    {
      pqxx::connection &connection = readConnectionLocked();
      pqxx::read_transaction tx(connection);
      const auto sql = roomCode.empty() ? R"sql(
SELECT
  room_code,
  mode,
  map,
  round_number,
  to_char(ended_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS ended_at,
  winner_id,
  winner_name,
  winner_score,
  participants::TEXT AS participants
FROM vix_matches
ORDER BY ended_at DESC, id DESC
LIMIT $1
)sql"
                                        : R"sql(
SELECT
  room_code,
  mode,
  map,
  round_number,
  to_char(ended_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS ended_at,
  winner_id,
  winner_name,
  winner_score,
  participants::TEXT AS participants
FROM vix_matches
WHERE room_code = $2
ORDER BY ended_at DESC, id DESC
LIMIT $1
)sql";
      const auto rows = roomCode.empty()
                            ? tx.exec_params(sql, limitString(limit, matchHistoryLimit_))
                            : tx.exec_params(sql, limitString(limit, matchHistoryLimit_), roomCode);

      for (const auto &row : rows)
      {
        nlohmann::json participants = nlohmann::json::array();
        const auto parsed = nlohmann::json::parse(row["participants"].c_str(), nullptr, false);
        if (parsed.is_array())
        {
          participants = parsed;
        }

        const std::string endedAt = row["ended_at"].c_str();
        if (result["updatedAt"].get<std::string>().empty())
        {
          result["updatedAt"] = endedAt;
        }
        result["matches"].push_back({
            {"room", row["room_code"].c_str()},
            {"mode", row["mode"].c_str()},
            {"map", row["map"].c_str()},
            {"round", row["round_number"].as<std::uint64_t>()},
            {"endedAt", endedAt},
            {"winner", {
                           {"id", row["winner_id"].c_str()},
                           {"name", row["winner_name"].c_str()},
                           {"score", row["winner_score"].as<int>()},
                       }},
            {"participants", participants},
        });
      }
      tx.commit();
      return result;
    }
    catch (const std::exception &e)
    {
      readConnection_.reset();
      setLastError(e.what());
      throw;
    }
  }

  pqxx::connection &PersistenceStore::readConnectionLocked() const
  {
    if (!readConnection_ || !readConnection_->is_open())
    {
      readConnection_ = std::make_unique<pqxx::connection>(databaseUrl_);
      // Reads run on network threads; a stuck query must not pin them.
      pqxx::nontransaction tx(*readConnection_);
      tx.exec("SET statement_timeout = '3s'");
    }
    return *readConnection_;
  }

  void PersistenceStore::migrate()
  {
    pqxx::connection connection(databaseUrl_);
    pqxx::work tx(connection);
    tx.exec(R"sql(
CREATE TABLE IF NOT EXISTS schema_migrations (
  version BIGINT PRIMARY KEY,
  name TEXT NOT NULL,
  applied_at TIMESTAMPTZ NOT NULL DEFAULT now()
)
)sql");

    std::map<std::uint64_t, std::filesystem::path> migrations;
    if (!migrationsDir_.empty() && std::filesystem::exists(migrationsDir_))
    {
      for (const auto &entry : std::filesystem::directory_iterator(migrationsDir_))
      {
        if (!entry.is_regular_file() || entry.path().extension() != ".sql")
        {
          continue;
        }
        const std::uint64_t version = migrationVersion(entry.path());
        if (version == 0)
        {
          continue;
        }
        migrations.emplace(version, entry.path());
        if (migrations.size() > maxMigrationFiles)
        {
          throw std::runtime_error("too many migration files");
        }
      }
    }

    for (const auto &[version, path] : migrations)
    {
      const auto existing = tx.exec_params(
          "SELECT 1 FROM schema_migrations WHERE version = $1",
          version);
      if (!existing.empty())
      {
        continue;
      }
      tx.exec(readTextFile(path));
      tx.exec_params(
          "INSERT INTO schema_migrations (version, name) VALUES ($1, $2)",
          version,
          path.filename().string());
    }

    const auto current = tx.exec("SELECT coalesce(max(version), 0) FROM schema_migrations");
    if (!current.empty())
    {
      schemaVersion_ = current.front().front().as<std::uint64_t>();
    }
    tx.commit();
  }

  void PersistenceStore::loadSchemaVersion()
  {
    pqxx::connection connection(databaseUrl_);
    pqxx::read_transaction tx(connection);
    const auto current = tx.exec("SELECT coalesce(max(version), 0) FROM schema_migrations");
    if (current.empty())
    {
      throw std::runtime_error("schema version query returned no rows");
    }
    schemaVersion_ = current.front().front().as<std::uint64_t>();
    tx.commit();
  }

  void PersistenceStore::workerLoop()
  {
    std::unique_ptr<pqxx::connection> connection;
    while (true)
    {
      if (!enabled_.load())
      {
        if (stopping_.load())
          break;
        try
        {
          loadSchemaVersion();
          loadRecords();
          enabled_ = true;
          setLastError("");
          std::cout << "PostgreSQL persistence recovered\n";
        }
        catch (const std::exception &e)
        {
          setLastError(e.what());
          std::unique_lock<std::mutex> lock(mutex_);
          cv_.wait_for(lock, std::chrono::seconds(5), [&] { return stopping_.load(); });
          continue;
        }
      }
      PendingWrite write;
      {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [&]
                 { return stopping_.load() || !queue_.empty(); });
        if (stopping_.load() && queue_.empty())
        {
          break;
        }
        write = std::move(queue_.front());
        queue_.pop_front();
      }

      // Reuse one write connection; on failure reconnect once before
      // counting the write as failed.
      for (int attempt = 0; attempt < 2; ++attempt)
      {
        try
        {
          if (!connection || !connection->is_open())
          {
            connection = std::make_unique<pqxx::connection>(databaseUrl_);
          }
          std::visit([&](const auto &record)
                     { save(record, *connection); },
                     write.record);
          if (std::holds_alternative<MatchRecord>(write.record))
          {
            ++savedMatches_;
          }
          break;
        }
        catch (const std::exception &e)
        {
          connection.reset();
          if (attempt == 1)
          {
            setLastError(e.what());
            std::unique_lock<std::mutex> lock(mutex_);
            if (!std::holds_alternative<MatchRecord>(write.record) && ++write.failures < maxWriteFailures && !stopping_.load())
            {
              queue_.push_back(std::move(write));
              cv_.wait_for(lock, std::chrono::seconds(5), [&] { return stopping_.load(); });
              break;
            }
            ++failedWrites_;
            std::cerr << "failed to persist a record: " << e.what() << '\n';
          }
        }
      }
    }
  }

  void PersistenceStore::save(const MatchRecord &record, pqxx::connection &connection)
  {
    int humanPlayers = 0;
    int botPlayers = 0;
    for (const auto &participant : record.participants)
    {
      participant.bot ? ++botPlayers : ++humanPlayers;
    }

    pqxx::work tx(connection);
    const auto inserted = tx.exec_params(
        R"sql(
INSERT INTO vix_matches (
  room_code, round_number, ended_at, winner_id, winner_name, winner_score, duration_seconds,
  human_players, bot_players, total_players, participant_count, participants, mode, map
) VALUES ($1, $2, $3::timestamptz, $4, $5, $6, $7, $8, $9, $10, $11, $12::jsonb, $13, $14)
RETURNING id
)sql",
        record.roomCode,
        record.round,
        record.endedAt,
        record.winnerId,
        record.winnerName,
        record.winnerScore,
        record.durationSeconds,
        humanPlayers,
        botPlayers,
        humanPlayers + botPlayers,
        static_cast<int>(record.participants.size()),
        participantsJson(record).dump(),
        record.mode,
        record.map);

    if (inserted.empty())
    {
      throw std::runtime_error("match insert returned no id");
    }
    const auto matchId = inserted.front().front().as<std::uint64_t>();

    for (const auto &participant : record.participants)
    {
      tx.exec_params(
          R"sql(
INSERT INTO vix_match_players (
  match_id, room_code, round_number, ended_at, player_id, name, is_bot, is_winner,
  score, orb_pickups, powerups, quests, control_zone_points, abilities_used
) VALUES ($1, $2, $3, $4::timestamptz, $5, $6, $7, $8, $9, $10, $11, $12, $13, $14)
)sql",
          matchId,
          record.roomCode,
          record.round,
          record.endedAt,
          participant.id,
          participant.name,
          // As 0 or 1: a libpqxx built as C++17 (Ubuntu 24.04) lacks a symbol
          // that its headers need to convert bool in C++20.
          static_cast<int>(participant.bot),
          static_cast<int>(participant.winner),
          participant.score,
          participant.orbPickups,
          participant.powerups,
          participant.quests,
          participant.controlZonePoints,
          participant.abilitiesUsed);
    }

    tx.commit();
  }

  void PersistenceStore::save(const NameClaim &claim, pqxx::connection &connection)
  {
    pqxx::work tx(connection);
    tx.exec_params("INSERT INTO vix_names (name_key, name, owner) VALUES ($1, $2, $3) ON CONFLICT DO NOTHING",
                   nameKey(claim.name), claim.name, claim.owner);
    tx.commit();
  }

  void PersistenceStore::save(const ScoreRecord &record, pqxx::connection &connection)
  {
    pqxx::work tx(connection);
    tx.exec_params(R"sql(
INSERT INTO vix_scores (id, seed, mode, map, name, score, daily_day, owner, created_at)
VALUES ($1, $2, $3, $4, $5, $6, nullif($7, '')::date, nullif($8, ''), $9::timestamptz)
ON CONFLICT DO NOTHING
)sql",
                   record.id, record.seed, record.mode, record.map, record.name, record.score, record.day, record.owner, record.createdAt);
    tx.commit();
  }

  void PersistenceStore::loadRecords()
  {
    StoredRecords records;
    pqxx::connection connection(databaseUrl_);
    pqxx::read_transaction tx(connection);
    for (const auto &row : tx.exec_params("SELECT name, owner FROM vix_names ORDER BY claimed_at LIMIT $1", std::to_string(NameBook::maxNames)))
    {
      records.names.push_back({row["name"].c_str(), row["owner"].c_str()});
    }
    const auto scores = tx.exec_params(R"sql(
SELECT id, seed, mode, map, name, score, coalesce(daily_day::TEXT, '') AS daily_day, coalesce(owner, '') AS owner,
  to_char(created_at AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS"Z"') AS created_at
FROM (SELECT * FROM vix_scores WHERE created_at > now() - make_interval(days => $1::int) ORDER BY created_at DESC, id DESC LIMIT $2) recent
ORDER BY recent.created_at, recent.id
)sql",
                                       std::to_string(ScoreBook::keepDays), std::to_string(ScoreBook::maxScores));
    for (const auto &row : scores)
    {
      records.scores.push_back({row["id"].c_str(), row["seed"].c_str(), row["mode"].c_str(), row["map"].c_str(), row["name"].c_str(),
                                row["score"].as<int>(), row["daily_day"].c_str(), row["owner"].c_str(), row["created_at"].c_str()});
    }
    tx.commit();
    std::lock_guard<std::mutex> lock(mutex_);
    records_ = std::move(records);
  }

  std::optional<StoredRecords> PersistenceStore::takeRecords()
  {
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(records_, std::nullopt);
  }

  nlohmann::json PersistenceStore::participantsJson(const MatchRecord &record) const
  {
    nlohmann::json participants = nlohmann::json::array();
    for (const auto &participant : record.participants)
    {
      participants.push_back({
          {"id", participant.id},
          {"name", participant.name},
          {"score", participant.score},
          {"bot", participant.bot},
          {"winner", participant.winner},
          {"orbPickups", participant.orbPickups},
          {"powerups", participant.powerups},
          {"quests", participant.quests},
          {"controlZonePoints", participant.controlZonePoints},
          {"abilitiesUsed", participant.abilitiesUsed},
      });
    }
    return participants;
  }

  void PersistenceStore::setLastError(std::string message) const
  {
    std::lock_guard<std::mutex> lock(mutex_);
    lastError_ = std::move(message);
  }
}
