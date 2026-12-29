#include "Records.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <stdexcept>
#include <utility>

#include <openssl/evp.h>

#include "Utils.hpp"
#include "Validation.hpp"
#include "World.hpp"

namespace arena
{
  namespace
  {
    constexpr std::size_t codeLength = 20;

    // Lower case for the scripts that names commonly use, and one form for
    // letters that look the same in Latin and Cyrillic.
    char32_t foldLetter(char32_t c)
    {
      const auto pairs = [c](char32_t first, char32_t last)
      { return c >= first && c <= last && (c - first) % 2 == 0; };
      if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) || (c >= 0x410 && c <= 0x42F))
        c += 0x20;
      else if (c >= 0x400 && c <= 0x40F)
        c += 0x50;
      else if (pairs(0x100, 0x136) || pairs(0x139, 0x147) || pairs(0x14A, 0x176) || pairs(0x179, 0x17D) || pairs(0x218, 0x21A))
        c += 1;

      static constexpr std::array<std::pair<char32_t, char32_t>, 9> lookalikes{{
          {U'а', U'a'}, {U'е', U'e'}, {U'о', U'o'}, {U'р', U'p'}, {U'с', U'c'}, {U'у', U'y'}, {U'х', U'x'}, {U'і', U'i'}, {U'ο', U'o'}}};
      const auto same = std::find_if(lookalikes.begin(), lookalikes.end(), [c](const auto &pair)
                                     { return pair.first == c; });
      return same == lookalikes.end() ? c : same->second;
    }
  }

  std::string utcDay(std::chrono::system_clock::time_point time)
  {
    return isoTimestampUtc(time).substr(0, 10);
  }

  DailyChallenge dailyChallenge(std::chrono::system_clock::time_point now)
  {
    using namespace std::chrono;
    const sys_days today = floor<days>(now);
    const auto number = static_cast<std::size_t>(today.time_since_epoch().count());
    const std::size_t maps = World::maps().size();
    // Every court comes once per cycle, and with the other mode in the next.
    const bool crown = (number + number / maps) % 2 == 1;
    return {utcDay(now), crown ? GameMode::Crown : GameMode::Rush, number % maps, today + days(1)};
  }

  std::optional<std::string> ownerFromCode(std::string_view code)
  {
    static constexpr std::string_view alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    std::string normal = "vix-arena:";
    const std::size_t prefix = normal.size();
    for (char c : code)
    {
      if (c == '-' || c == ' ')
        continue;
      c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
      c = c == 'O' ? '0' : c == 'I' || c == 'L' ? '1' : c;
      if (alphabet.find(c) == std::string_view::npos || normal.size() == prefix + codeLength)
        return std::nullopt;
      normal.push_back(c);
    }
    if (normal.size() != prefix + codeLength)
      return std::nullopt;

    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int length = 0;
    if (EVP_Digest(normal.data(), normal.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1)
      throw std::runtime_error("SHA-256 is not available");
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (unsigned int i = 0; i < length; ++i)
    {
      out.push_back(hex[digest[i] >> 4]);
      out.push_back(hex[digest[i] & 0xF]);
    }
    return out;
  }

  std::string nameKey(std::string_view name)
  {
    std::string key;
    for (std::size_t i = 0; i < name.size();)
    {
      const auto lead = static_cast<unsigned char>(name[i]);
      if (lead < 0x80)
      {
        // Spaces and punctuation do not make a different name.
        if (lead >= 'A' && lead <= 'Z')
          key.push_back(static_cast<char>(lead - 'A' + 'a'));
        else if ((lead >= 'a' && lead <= 'z') || (lead >= '0' && lead <= '9'))
          key.push_back(static_cast<char>(lead));
        ++i;
        continue;
      }
      const std::size_t length = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
      if (length != 2 || i + 1 >= name.size())
      {
        key.append(name.substr(i, length));
        i += length;
        continue;
      }
      const char32_t folded = foldLetter(static_cast<char32_t>(((lead & 0x1Fu) << 6) | (static_cast<unsigned char>(name[i + 1]) & 0x3Fu)));
      if (folded < 0x80)
      {
        key.push_back(static_cast<char>(folded));
      }
      else
      {
        key.push_back(static_cast<char>(0xC0 | (folded >> 6)));
        key.push_back(static_cast<char>(0x80 | (folded & 0x3F)));
      }
      i += length;
    }
    return key;
  }

  NameBook::Result NameBook::claim(const std::string &name, const std::string &owner)
  {
    const std::string clean = sanitizeDisplayName(name);
    const std::string key = nameKey(clean);
    const auto isBot = [&key](std::string_view bot)
    { return nameKey(bot) == key; };
    // Guest names are handed out by the server and must stay available.
    if (owner.empty() || key.size() < 2 || key.starts_with("guest") || isReservedDisplayName(clean) ||
        std::any_of(botNames.begin(), botNames.end(), isBot))
    {
      return Result::Unsuitable;
    }
    if (const auto it = names_.find(key); it != names_.end())
    {
      return it->second.owner == owner ? Result::Reserved : Result::Taken;
    }
    if (names_.size() >= maxNames)
    {
      return Result::TooMany;
    }
    int &held = perOwner_[owner];
    if (held >= maxNamesPerOwner)
    {
      return Result::TooMany;
    }
    ++held;
    names_.emplace(key, NameClaim{clean, owner});
    return Result::Reserved;
  }

  void NameBook::restore(const NameClaim &claim)
  {
    const std::string key = nameKey(claim.name);
    if (!key.empty() && !claim.owner.empty() && names_.size() < maxNames && names_.emplace(key, claim).second)
    {
      ++perOwner_[claim.owner];
    }
  }

  bool NameBook::usableBy(const std::string &name, const std::string &owner) const
  {
    const auto it = names_.find(nameKey(sanitizeDisplayName(name)));
    return it == names_.end() || it->second.owner == owner;
  }

  bool NameBook::ownedBy(const std::string &name, const std::string &owner) const
  {
    const auto it = names_.find(nameKey(sanitizeDisplayName(name)));
    return it != names_.end() && it->second.owner == owner;
  }

  std::vector<NameClaim> NameBook::all() const
  {
    std::vector<NameClaim> claims;
    claims.reserve(names_.size());
    for (const auto &[_, claim] : names_)
    {
      claims.push_back(claim);
    }
    return claims;
  }

  bool ScoreBook::add(ScoreRecord record)
  {
    if (record.id.empty() || scores_.contains(record.id))
    {
      return false;
    }
    if (!record.day.empty())
    {
      Board &board = boards_[record.day];
      const auto known = [&](const std::string &id)
      { return scores_.at(id).owner == record.owner; };
      if (std::any_of(board.ranking.begin(), board.ranking.end(), known))
      {
        return false;
      }
      board.owners.insert(record.owner);
      // Equal scores keep the order in which they were reached.
      const auto place = std::upper_bound(board.ranking.begin(), board.ranking.end(), record.score, [this](int score, const std::string &id)
                                          { return score > scores_.at(id).score; });
      board.ranking.insert(place, record.id);
    }
    order_.push_back(record.id);
    const std::string id = record.id;
    const std::string oldest = isoTimestampUtc(std::chrono::system_clock::now() - std::chrono::days(keepDays));
    scores_.emplace(id, std::move(record));
    while (scores_.size() > maxScores || scores_.at(order_.front()).createdAt < oldest)
    {
      removeOldest();
      if (order_.empty())
        break;
    }
    // Yesterday's board is still shown, and a late attempt may still finish.
    while (boards_.size() > 3)
    {
      boards_.erase(boards_.begin());
    }
    return true;
  }

  void ScoreBook::removeOldest()
  {
    const auto it = scores_.find(order_.front());
    order_.pop_front();
    if (const auto board = boards_.find(it->second.day); board != boards_.end())
    {
      std::erase(board->second.ranking, it->first);
    }
    scores_.erase(it);
  }

  const ScoreRecord *ScoreBook::find(const std::string &id) const
  {
    const auto it = scores_.find(id);
    return it == scores_.end() ? nullptr : &it->second;
  }

  bool ScoreBook::attempted(const std::string &day, const std::string &owner) const
  {
    const auto board = boards_.find(day);
    return board != boards_.end() && board->second.owners.contains(owner);
  }

  void ScoreBook::markAttempt(const std::string &day, const std::string &owner)
  {
    boards_[day].owners.insert(owner);
  }

  void ScoreBook::clearAttempt(const std::string &day, const std::string &owner)
  {
    if (const auto board = boards_.find(day); board != boards_.end())
    {
      board->second.owners.erase(owner);
    }
  }

  std::vector<const ScoreRecord *> ScoreBook::top(const std::string &day, std::size_t limit) const
  {
    std::vector<const ScoreRecord *> best;
    if (const auto board = boards_.find(day); board != boards_.end())
    {
      for (std::size_t i = 0; i < std::min(limit, board->second.ranking.size()); ++i)
      {
        best.push_back(&scores_.at(board->second.ranking[i]));
      }
    }
    return best;
  }

  std::size_t ScoreBook::players(const std::string &day) const
  {
    const auto board = boards_.find(day);
    return board == boards_.end() ? 0 : board->second.ranking.size();
  }

  std::size_t ScoreBook::rank(const ScoreRecord &record) const
  {
    const auto board = boards_.find(record.day);
    if (board == boards_.end())
    {
      return 0;
    }
    const auto &ranking = board->second.ranking;
    const auto it = std::find(ranking.begin(), ranking.end(), record.id);
    return it == ranking.end() ? 0 : static_cast<std::size_t>(std::distance(ranking.begin(), it)) + 1;
  }

  std::vector<ScoreRecord> ScoreBook::newest(std::size_t limit) const
  {
    std::vector<ScoreRecord> records;
    for (std::size_t i = order_.size() - std::min(limit, order_.size()); i < order_.size(); ++i)
    {
      records.push_back(scores_.at(order_[i]));
    }
    return records;
  }

  bool DailyQuota::take(const std::string &key, const std::string &day)
  {
    if (day != day_)
    {
      used_.clear();
      day_ = day;
    }
    const auto it = used_.find(key);
    if (it == used_.end())
    {
      if (used_.size() >= maxKeys)
      {
        return false;
      }
      used_.emplace(key, 1);
      return limit_ > 0;
    }
    return it->second < limit_ && ++it->second > 0;
  }
}
