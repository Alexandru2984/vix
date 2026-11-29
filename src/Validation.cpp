#include "Validation.hpp"

#include <algorithm>
#include <cctype>

namespace arena
{
  namespace
  {
    std::string cleanText(const std::string &input, std::size_t maxLen)
    {
      std::string out;
      out.reserve(std::min(input.size(), maxLen));

      bool lastWasSpace = false;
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
        // Strip control/bidi formatting characters that can disguise names.
        if (!valid || point < 32 || (point >= 0x7F && point <= 0x9F) ||
            (point >= 0x200B && point <= 0x200F) || (point >= 0x202A && point <= 0x202E) ||
            (point >= 0x2066 && point <= 0x2069) || (bytes == 1 && std::isspace(c)))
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

  bool isTruthyBoolJsonCompatible(bool value)
  {
    return value;
  }
}
