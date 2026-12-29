#include "Validation.hpp"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <string_view>

namespace arena
{
  namespace
  {
    // Characters that render as nothing (or as blank space) and can therefore
    // produce empty-looking or visually identical names.
    bool isBlankOrInvisible(unsigned int p)
    {
      return p < 0x20 || (p >= 0x7F && p <= 0xA0) || p == 0xAD || p == 0x34F || p == 0x61C ||
             (p >= 0x115F && p <= 0x1160) || p == 0x1680 || (p >= 0x17B4 && p <= 0x17B5) ||
             (p >= 0x180B && p <= 0x180F) || (p >= 0x2000 && p <= 0x200F) || (p >= 0x2028 && p <= 0x202F) ||
             (p >= 0x205F && p <= 0x206F) || p == 0x2800 || p == 0x3000 || p == 0x3164 ||
             p == 0xFEFF || p == 0xFFA0 || (p >= 0xFFF0 && p <= 0xFFFB) ||
             (p >= 0x1D173 && p <= 0x1D17A) || (p >= 0xE0000 && p <= 0xE0FFF);
    }

    bool isVariationSelector(unsigned int p)
    {
      return p >= 0xFE00 && p <= 0xFE0F;
    }

    bool isCombiningMark(unsigned int p)
    {
      return (p >= 0x300 && p <= 0x36F) || (p >= 0x483 && p <= 0x489) || (p >= 0x1AB0 && p <= 0x1AFF) ||
             (p >= 0x1DC0 && p <= 0x1DFF) || (p >= 0x20D0 && p <= 0x20FF) || (p >= 0xFE20 && p <= 0xFE2F);
    }

    std::string cleanText(const std::string &input, std::size_t maxLen)
    {
      std::string out;
      out.reserve(std::min(input.size(), maxLen));

      bool lastWasSpace = false;
      int stackedMarks = 0;
      for (std::size_t i = 0; i < input.size();)
      {
        const auto c = static_cast<unsigned char>(input[i]);
        std::size_t bytes = 1;
        unsigned int point = c;
        bool valid = true;
        if (c >= 0x80)
        {
          bytes = c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
          valid = bytes != 0 && i + bytes <= input.size();
          point = bytes == 2 ? c & 0x1F : bytes == 3 ? c & 0x0F : c & 0x07;
          for (std::size_t j = 1; valid && j < bytes; ++j)
          {
            const auto next = static_cast<unsigned char>(input[i + j]);
            valid = (next & 0xC0) == 0x80;
            point = (point << 6) | (next & 0x3F);
          }
          valid = valid && (bytes != 2 || point >= 0x80) && (bytes != 3 || point >= 0x800) &&
                  (bytes != 4 || point >= 0x10000) && point <= 0x10FFFF && !(point >= 0xD800 && point <= 0xDFFF);
        }
        if (valid && isVariationSelector(point))
        {
          i += bytes;
          continue;
        }
        // Two marks per base character cover real orthographies; more is noise
        // that spills over neighbouring lines.
        stackedMarks = valid && isCombiningMark(point) ? stackedMarks + 1 : 0;
        if (stackedMarks > 2 || (stackedMarks > 0 && out.empty()))
        {
          i += bytes;
          continue;
        }
        // Control, bidi and invisible characters can disguise names.
        if (!valid || isBlankOrInvisible(point) || (bytes == 1 && std::isspace(c)))
        {
          if (!lastWasSpace && !out.empty() && out.size() < maxLen)
          {
            out.push_back(' ');
            lastWasSpace = true;
          }
          i += valid ? bytes : 1;
          continue;
        }
        // Bounds are in bytes, but a Unicode scalar must be copied atomically.
        if (out.size() + bytes > maxLen)
          break;
        out.append(input, i, bytes);
        i += bytes;
        lastWasSpace = false;
      }

      while (!out.empty() && out.back() == ' ')
      {
        out.pop_back();
      }

      return out;
    }
  }

  std::string sanitizeDisplayName(const std::string &input)
  {
    return cleanText(input, maxNameLength);
  }

  std::string sanitizeChatMessage(const std::string &input)
  {
    return cleanText(input, maxChatLength);
  }

  std::string sanitizeRoomCode(const std::string &input)
  {
    std::string out;
    out.reserve(24);
    for (unsigned char c : input)
    {
      if (std::isalnum(c))
      {
        out.push_back(static_cast<char>(std::tolower(c)));
      }
      else if (!out.empty() && out.back() != '-')
      {
        out.push_back('-');
      }
      if (out.size() >= 24)
      {
        break;
      }
    }

    while (!out.empty() && out.front() == '-')
      out.erase(out.begin());
    while (!out.empty() && out.back() == '-')
      out.pop_back();
    return out.size() < 3 ? "public" : out;
  }

  bool isReservedDisplayName(const std::string &name)
  {
    static constexpr std::string_view reserved[] = {
        "admin", "administrator", "moderator", "mod", "server", "system", "vixarena", "vix arena", "bot"};
    std::string lower(name);
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c)
                   { return static_cast<char>(std::tolower(c)); });
    return std::find(std::begin(reserved), std::end(reserved), lower) != std::end(reserved);
  }
}
