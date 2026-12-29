#pragma once

// Reserved names and scores to beat. Kept in memory and written through to
// PostgreSQL or to the state file; nothing here locks, the owner does.

#include <chrono>
#include <cstddef>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "GameRules.hpp"

namespace arena
{
  struct NameClaim
  {
    std::string name;
    std::string owner;
  };

  struct ScoreRecord
  {
    std::string id;
    // Rounds with the same seed are played on the same court. A day for the
    // daily challenge, otherwise the id of the first score of that court.
    std::string seed;
    std::string mode;
    std::string map;
    std::string name;
    int score{0};
    // Day whose official attempt this is, or empty.
    std::string day;
    std::string owner;
    std::string createdAt;
  };

  struct StoredRecords
  {
    std::vector<NameClaim> names;
    std::vector<ScoreRecord> scores;
  };

  // "2026-12-29", in UTC.
  [[nodiscard]] std::string utcDay(std::chrono::system_clock::time_point time);

  struct DailyChallenge
  {
    std::string day;
    GameMode mode{GameMode::Rush};
    std::size_t map{0};
    std::chrono::system_clock::time_point endsAt;
  };
  [[nodiscard]] DailyChallenge dailyChallenge(std::chrono::system_clock::time_point now);

  // Players are recognised by a random code that stays in their browser: twenty
  // characters of Crockford's base 32, a hundred bits. Returns the digest that
  // identifies its holder, or nothing for anything that is not a code.
  [[nodiscard]] std::optional<std::string> ownerFromCode(std::string_view code);

  // Names that people would read as the same one share a key.
  [[nodiscard]] std::string nameKey(std::string_view name);

  class NameBook
  {
  public:
    enum class Result
    {
      Reserved,
      Taken,
      Unsuitable,
      TooMany
    };

    static constexpr std::size_t maxNames = 50'000;
    static constexpr int maxNamesPerOwner = 3;

    // Reserving a name again is fine for its owner and changes nothing.
    [[nodiscard]] Result claim(const std::string &name, const std::string &owner);
    void restore(const NameClaim &claim);
    [[nodiscard]] bool usableBy(const std::string &name, const std::string &owner) const;
    [[nodiscard]] bool ownedBy(const std::string &name, const std::string &owner) const;
    [[nodiscard]] std::vector<NameClaim> all() const;
    [[nodiscard]] std::size_t size() const { return names_.size(); }

  private:
    std::unordered_map<std::string, NameClaim> names_;
    std::unordered_map<std::string, int> perOwner_;
  };

  class ScoreBook
  {
  public:
    static constexpr std::size_t maxScores = 20'000;
    static constexpr int keepDays = 30;

    // Refuses a known id and a second official result of one owner and day.
    bool add(ScoreRecord record);
    [[nodiscard]] const ScoreRecord *find(const std::string &id) const;
    [[nodiscard]] bool attempted(const std::string &day, const std::string &owner) const;
    void markAttempt(const std::string &day, const std::string &owner);
    void clearAttempt(const std::string &day, const std::string &owner);
    [[nodiscard]] std::vector<const ScoreRecord *> top(const std::string &day, std::size_t limit) const;
    [[nodiscard]] std::size_t players(const std::string &day) const;
    // 1 for the best; 0 when the record is not on its day's board.
    [[nodiscard]] std::size_t rank(const ScoreRecord &record) const;
    // The newest `limit` records, oldest first.
    [[nodiscard]] std::vector<ScoreRecord> newest(std::size_t limit) const;

  private:
    struct Board
    {
      std::vector<std::string> ranking;
      std::unordered_set<std::string> owners;
    };
    void removeOldest();

    std::unordered_map<std::string, ScoreRecord> scores_;
    std::deque<std::string> order_;
    std::map<std::string, Board> boards_;
  };

  // At most `limit` uses per key and day, with bounded memory.
  class DailyQuota
  {
  public:
    explicit DailyQuota(int limit) : limit_(limit) {}
    [[nodiscard]] bool take(const std::string &key, const std::string &day);

  private:
    static constexpr std::size_t maxKeys = 50'000;
    int limit_;
    std::string day_;
    std::unordered_map<std::string, int> used_;
  };
}
