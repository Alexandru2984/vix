#pragma once

// Assertions and an in-process client shared by the unit test files.

#include <algorithm>
#include <atomic>
#include <deque>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "GameServer.hpp"

namespace arena::testing
{
  struct TestFailure : std::runtime_error
  {
    using std::runtime_error::runtime_error;
  };

  inline int testsRun = 0;

  inline void require(bool condition, std::string_view message)
  {
    if (!condition)
    {
      throw TestFailure(std::string(message));
    }
  }

  template <typename L, typename R>
  void requireEq(const L &left, const R &right, std::string_view message)
  {
    if (!(left == right))
    {
      throw TestFailure(std::string(message));
    }
  }

  inline void run(std::string_view name, void (*fn)())
  {
    ++testsRun;
    try
    {
      fn();
      std::cout << "ok - " << name << '\n';
    }
    catch (const std::exception &e)
    {
      std::cerr << "not ok - " << name << ": " << e.what() << '\n';
      throw;
    }
  }

  struct CapturedClient
  {
    std::shared_ptr<arena::ClientConnection> connection{std::make_shared<arena::ClientConnection>()};
    // The simulation thread delivers here too; a deque keeps earlier messages in place.
    mutable std::mutex mutex;
    std::deque<nlohmann::json> messages;
    std::atomic<bool> closed{false};

    CapturedClient()
    {
      connection->send = [this](const std::string &payload)
      {
        const std::lock_guard lock(mutex);
        messages.push_back(nlohmann::json::parse(payload));
      };
      connection->close = [this](const std::string &)
      {
        closed = true;
      };
    }

    [[nodiscard]] bool sawType(const std::string &type) const
    {
      return firstType(type) != nullptr;
    }

    [[nodiscard]] const nlohmann::json *firstType(const std::string &type) const
    {
      const std::lock_guard lock(mutex);
      const auto it = std::find_if(messages.begin(), messages.end(), [&](const nlohmann::json &message)
                                   { return message.value("type", "") == type; });
      return it == messages.end() ? nullptr : &*it;
    }
  };
}

// Defined in challenge_tests.cpp.
void runChallengeTests();
