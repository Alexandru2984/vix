#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "GameServer.hpp"
#include "Protocol.hpp"
#include "RateLimiter.hpp"
#include "Utils.hpp"
#include "Validation.hpp"
#include "World.hpp"

namespace
{
  struct TestFailure : std::runtime_error
  {
    using std::runtime_error::runtime_error;
  };

  int testsRun = 0;

  void require(bool condition, std::string_view message)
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

  void run(std::string_view name, void (*fn)())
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

  void validationCleansAndCapsText()
  {
    requireEq(arena::sanitizeDisplayName("  Alice\t\nBob  "), std::string("Alice Bob"), "display name whitespace should collapse");
    requireEq(arena::sanitizeChatMessage("hi\x01\x02 there"), std::string("hi there"), "control characters should be replaced by one space");
    requireEq(arena::sanitizeDisplayName(std::string(80, 'a')).size(), arena::maxNameLength, "display name should be capped");
    requireEq(arena::sanitizeChatMessage(std::string(400, 'b')).size(), arena::maxChatLength, "chat message should be capped");
  }

  void unicodeBoundariesRemainSerializable()
  {
    for (const std::string glyph : {"ș", "界", "😀"})
    {
      for (std::size_t prefix = 14; prefix < 19; ++prefix)
      {
        const auto name = arena::sanitizeDisplayName(std::string(prefix, 'a') + glyph);
        require(name.size() <= arena::maxNameLength, "Unicode name must fit byte budget");
        require(!nlohmann::json{{"name", name}}.dump().empty(), "truncated name must remain valid UTF-8");
        const auto text = arena::sanitizeChatMessage(std::string(219, 'a') + glyph);
        require(!nlohmann::json{{"text", text}}.dump().empty(), "truncated chat must remain valid UTF-8");
      }
    }
    requireEq(arena::sanitizeDisplayName("A\xE2\x80\xAE" "B"), std::string("A B"), "bidi controls must not disguise names");
    require(!nlohmann::json{{"name", arena::sanitizeDisplayName("bad\xFF\xC0\xAF")}}.dump().empty(), "invalid local text must be cleaned");
    arena::GameServer server;
    CapturedClient client;
    require(server.onOpen(client.connection), "Unicode client opens");
    server.onMessage(client.connection.get(), nlohmann::json{{"type", "join"}, {"name", std::string(17, 'a') + "😀"}}.dump());
    require(client.sawType("welcome"), "Unicode boundary join must not throw");
  }

  void httpLimiterExhaustionAndMemoryBound()
  {
    arena::HttpRateLimiter limiter;
    limiter.configure(2, 1, {"benchmark"}, 4, 2);
    const auto now = arena::HttpRateLimiter::Clock::now();
    require(limiter.allow("client", now), "first request allowed");
    require(limiter.allow("client", now), "last burst token allowed");
    for (int i = 0; i < 10; ++i)
      require(!limiter.allow("client", now), "zero tokens must never reset the burst");
    require(!limiter.allow("client", now + std::chrono::milliseconds(500)), "fractional refill cannot fund a request");
    require(limiter.allow("client", now + std::chrono::seconds(1)), "elapsed time refills exactly one token");
    for (int i = 0; i < 4; ++i)
      require(limiter.allow("benchmark", now), "benchmark allowance is independent");
    require(!limiter.allow("benchmark", now), "benchmark budget also exhausts");
    limiter.configure(1, 1);
    for (std::size_t i = 0; i < arena::HttpRateLimiter::maxBuckets; ++i)
      require(limiter.allow(std::to_string(i), now), "table accepts bounded identities");
    require(!limiter.allow("overflow", now), "new keys fail closed when full");
    require(limiter.allow("0", now + std::chrono::seconds(1)), "existing key still refills when full");
    require(limiter.allow("overflow", now + std::chrono::minutes(11)), "idle identities expire");
  }

  void connectionAccountingIsIdempotent()
  {
    arena::GameServer::Limits limits;
    limits.maxConnectionsPerIp = 1;
    limits.maxConnections = 2;
    arena::GameServer server({}, "", {}, limits);
    CapturedClient one, refused, other, overflow;
    one.connection->remoteAddress = refused.connection->remoteAddress = "198.51.100.1";
    other.connection->remoteAddress = "198.51.100.2";
    overflow.connection->remoteAddress = "198.51.100.3";
    require(server.onOpen(one.connection), "first client opens");
    require(server.onOpen(one.connection), "duplicate registration is idempotent");
    require(!server.onOpen(refused.connection), "same IP at limit is refused");
    server.onClose(refused.connection.get());
    require(!server.onOpen(refused.connection), "refused teardown must not release another slot");
    require(server.onOpen(other.connection), "second distinct IP opens");
    require(!server.onOpen(overflow.connection), "global cap applies across IPs");
    server.onClose(one.connection.get());
    server.onClose(one.connection.get());
    require(server.onOpen(refused.connection), "legitimate close releases slot once");
    require(!server.onOpen(overflow.connection), "duplicate close must not bypass global cap");
  }

  void explicitLeaveReleasesPlayerAndRoom()
  {
    arena::GameServer server;
    CapturedClient client;
    require(server.onOpen(client.connection), "leave test client opens");
    const auto join = R"({"type":"join","name":"Traveler","room":"leave-test"})";
    server.onMessage(client.connection.get(), join);
    const auto previousId = client.firstType("welcome")->at("id");
    const auto previousRound = client.firstType("snapshot")->at("round").at("id");
    require(!previousRound.get<std::string>().empty(), "round has a stable identity");
    client.messages.clear();
    server.onMessage(client.connection.get(), R"({"type":"leave"})");
    require(client.sawType("left"), "leave is acknowledged");
    requireEq(server.healthJson().value("humans", -1), 0, "explicit leave removes player immediately");
    requireEq(server.healthJson().value("detachedHumans", -1), 0, "explicit leave does not consume a reconnect slot");
    requireEq(server.healthJson().value("bots", -1), 0, "empty room bots leave");
    server.onMessage(client.connection.get(), R"({"type":"leave"})");
    client.messages.clear();
    server.onMessage(client.connection.get(), join);
    require(client.firstType("welcome")->at("id") != previousId, "rejoin gets a fresh player");
    require(client.firstType("snapshot")->at("round").at("id") != previousRound, "recreated room has a new round identity");
    server.onClose(client.connection.get());
  }

  nlohmann::json joinMessage(const std::string &name, const std::string &room)
  {
    return {{"type", "join"}, {"name", name}, {"room", room}, {"protocolVersion", 2}, {"supports", {"snapshot_delta"}}};
  }

  void joinRoom(arena::GameServer &server, CapturedClient &client, const std::string &address, const std::string &name, const std::string &room)
  {
    client.connection->remoteAddress = address;
    require(server.onOpen(client.connection), "client should open");
    server.onMessage(client.connection.get(), joinMessage(name, room).dump());
  }

  std::string playerName(const CapturedClient &client)
  {
    const auto id = client.firstType("welcome")->at("id");
    for (const auto &player : client.firstType("snapshot")->at("players"))
    {
      if (player.at("id") == id)
        return player.at("name").get<std::string>();
    }
    return {};
  }

  void addressKeysGroupIpv6Subscribers()
  {
    requireEq(arena::clientAddressKey("198.51.100.7"), std::string("198.51.100.7"), "IPv4 is its own key");
    requireEq(arena::clientAddressKey("::ffff:198.51.100.7"), std::string("198.51.100.7"), "mapped IPv4 matches plain IPv4");
    requireEq(arena::clientAddressKey("2001:db8:1:2::1"), arena::clientAddressKey("2001:db8:1:2:ffff::9"), "one /64 is one client");
    require(arena::clientAddressKey("2001:db8:1:2::1") != arena::clientAddressKey("2001:db8:1:3::1"), "different /64 networks stay separate");

    arena::GameServer::Limits limits;
    limits.maxConnectionsPerIp = 2;
    arena::GameServer server({}, "", {}, limits);
    std::vector<std::shared_ptr<arena::ClientConnection>> clients;
    int accepted = 0;
    for (int i = 1; i <= 6; ++i)
    {
      auto client = std::make_shared<arena::ClientConnection>();
      client->remoteAddress = "2001:db8:1:1::" + std::to_string(i);
      clients.push_back(client);
      accepted += server.onOpen(client) ? 1 : 0;
    }
    requireEq(accepted, 2, "rotating addresses inside a /64 must not multiply the cap");
  }

  void saturatedLimiterRecoversWithoutForgivingDebt()
  {
    arena::HttpRateLimiter limiter;
    limiter.configure(2, 1);
    const auto now = arena::HttpRateLimiter::Clock::now();
    require(limiter.allow("debtor", now + std::chrono::seconds(2)), "debtor spends one token");
    require(limiter.allow("debtor", now + std::chrono::seconds(2)), "debtor spends its burst");
    for (std::size_t i = 1; i < arena::HttpRateLimiter::maxBuckets; ++i)
      require(limiter.allow(std::to_string(i), now), "table fills");
    require(limiter.allow("newcomer", now + std::chrono::seconds(2)), "refilled buckets make room for new clients");
    require(!limiter.allow("debtor", now + std::chrono::seconds(2)), "eviction must not reset an exhausted client");
  }

  void disconnectedPlayersCannotLockOutLiveOnes()
  {
    arena::GameServer::Limits limits;
    limits.maxPlayersPerRoom = 4;
    limits.maxActiveRooms = 4;
    limits.maxRoomsPerIp = 2;
    limits.maxConnectionsPerIp = 3;
    arena::GameServer server({}, "", {}, limits);
    for (int i = 0; i < 12; ++i)
    {
      CapturedClient ghost;
      joinRoom(server, ghost, "198.51.100.1", "Ghost", "victim-room");
      require(ghost.sawType("welcome"), "ghost joins");
      server.onClose(ghost.connection.get());
    }
    require(server.healthJson().value("detachedHumans", 99) <= 3, "one client keeps at most its connection budget of slots");
    for (int address = 2; address < 8; ++address)
    {
      CapturedClient ghost;
      joinRoom(server, ghost, "198.51.100." + std::to_string(address), "Ghost", "victim-room");
      server.onClose(ghost.connection.get());
    }
    CapturedClient live;
    joinRoom(server, live, "198.51.100.50", "Live", "victim-room");
    require(live.sawType("welcome"), "a room full of disconnected players admits a live one");

    for (int i = 0; i < 6; ++i)
    {
      CapturedClient ghost;
      joinRoom(server, ghost, "198.51.100.60", "Ghost", "flood-" + std::to_string(i));
      server.onClose(ghost.connection.get());
    }
    CapturedClient creator;
    joinRoom(server, creator, "198.51.100.51", "Creator", "fresh-room");
    require(creator.sawType("welcome"), "abandoned rooms do not block new ones");

    CapturedClient first, second, third;
    joinRoom(server, first, "198.51.100.70", "A", "owned-one");
    joinRoom(server, second, "198.51.100.70", "B", "owned-two");
    joinRoom(server, third, "198.51.100.70", "C", "owned-three");
    require(!third.sawType("welcome"), "live rooms per client are capped");
  }

  void namesAreVisibleAndUniquePerRoom()
  {
    for (const std::string blank : {"\u3164", "\u2800\u2800", "\u200B\uFEFF", "\U000E0041", "\u0301\u0301"})
      require(arena::sanitizeDisplayName(blank).empty(), "names that render as nothing are empty");
    requireEq(arena::sanitizeDisplayName("Z\u0301\u0302\u0303\u0304\u0305"), std::string("Z\u0301\u0302"), "stacked marks are bounded");
    require(arena::isReservedDisplayName("ADMIN") && !arena::isReservedDisplayName("Admiral"), "only exact service names are reserved");

    arena::GameServer server;
    CapturedClient alice, twin, blank, admin, longOne, longTwo, elsewhere;
    joinRoom(server, alice, "198.51.100.1", "Alice", "names-room");
    joinRoom(server, twin, "198.51.100.2", "aLICE", "names-room");
    joinRoom(server, blank, "198.51.100.3", "\u3164", "names-room");
    joinRoom(server, admin, "198.51.100.4", "Admin", "names-room");
    const std::string wide = "ășțășțășț";
    joinRoom(server, longOne, "198.51.100.5", wide, "names-room");
    joinRoom(server, longTwo, "198.51.100.6", wide, "names-room");
    joinRoom(server, elsewhere, "198.51.100.7", "Alice", "other-room");
    requireEq(playerName(alice), std::string("Alice"), "first name is kept");
    requireEq(playerName(twin), std::string("aLICE 2"), "a second Alice is distinguishable");
    require(playerName(blank).starts_with("Guest "), "blank names become guests");
    require(playerName(admin).starts_with("Guest "), "service names cannot be claimed");
    require(playerName(longTwo) != playerName(longOne) && playerName(longTwo).size() <= arena::maxNameLength, "suffix fits the byte budget");
    requireEq(playerName(elsewhere), std::string("Alice"), "names are only unique within a room");
  }

  void rejoiningDoesNotResetCooldowns()
  {
    arena::GameServer server;
    CapturedClient listener, spammer;
    joinRoom(server, listener, "198.51.100.1", "Listener", "spam-room");
    joinRoom(server, spammer, "198.51.100.2", "Spammer", "spam-room");
    for (int i = 0; i < 8; ++i)
    {
      server.onMessage(spammer.connection.get(), R"({"type":"chat","message":"spam"})");
      server.onMessage(spammer.connection.get(), R"({"type":"leave"})");
      server.onMessage(spammer.connection.get(), joinMessage("Spammer", "spam-room").dump());
    }
    const auto chats = std::count_if(listener.messages.begin(), listener.messages.end(), [](const nlohmann::json &m)
                                     { return m.value("type", "") == "chat"; });
    requireEq(chats, 1, "leave and rejoin must not bypass the chat cooldown");
    require(spammer.messages.back().value("message", "") == "joining too fast", "join churn is bounded");
  }

  void deltasCarryEventsAndSpectatorsResync()
  {
    arena::GameServer server;
    CapturedClient player, spectator;
    joinRoom(server, player, "198.51.100.1", "Player", "event-room");
    spectator.connection->remoteAddress = "198.51.100.2";
    require(server.onOpen(spectator.connection), "spectator opens");
    auto watch = joinMessage("", "event-room");
    watch["spectate"] = true;
    server.onMessage(spectator.connection.get(), watch.dump());
    server.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CapturedClient friendly;
    joinRoom(server, friendly, "198.51.100.3", "Friend", "event-room");
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    server.stop();
    const bool delivered = std::any_of(player.messages.begin(), player.messages.end(), [](const nlohmann::json &m)
                                       { return m.value("type", "") == "snapshot_delta" && !m.at("events").empty(); });
    require(delivered, "events must reach clients that use deltas");

    spectator.messages.clear();
    server.onMessage(spectator.connection.get(), R"({"type":"resync"})");
    require(spectator.sawType("snapshot"), "spectators can recover a lost baseline");
  }

  void idleSocketsAreClosed()
  {
    arena::GameServer::Limits limits;
    limits.unjoinedTimeoutSeconds = 0;
    arena::GameServer server({}, "", {}, limits);
    CapturedClient idle, active;
    require(server.onOpen(idle.connection), "idle client opens");
    joinRoom(server, active, "198.51.100.2", "Active", "public");
    server.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    server.stop();
    require(idle.closed, "sockets that never join release their slot");
    require(!active.closed, "players are not idle sockets");
  }

  void matchHistoryHidesPrivateRoomCodes()
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() / ("vix-arena-private-" + std::to_string(stamp));
    std::filesystem::create_directories(dir);
    {
      std::ofstream out(dir / "vix-arena-state.json");
      out << R"({"schemaVersion":1,"leaderboard":[],"matches":[{"room":"secret-room","round":1},{"room":"public","round":2}]})";
    }
    arena::GameServer server(dir);
    const auto all = server.matchesJson();
    require(all.dump().find("secret-room") == std::string::npos, "global history must not reveal invitations");
    requireEq(all.at("matches").size(), std::size_t{2}, "private matches stay counted");
    require(all.at("matches").at(0).at("room").is_null() && all.at("matches").at(0).value("private", false), "private match is marked");
    requireEq(all.at("matches").at(1).value("room", ""), std::string("public"), "public room keeps its code");
    requireEq(server.matchesJson("secret-room").at("matches").size(), std::size_t{1}, "holders of the code can read the room");
    std::filesystem::remove_all(dir);
  }

  void everyMapIsPlayable()
  {
    require(arena::World::maps().size() >= 2, "voting needs alternatives");
    for (const arena::World &world : arena::World::maps())
    {
      requireEq(arena::World::maps()[arena::World::indexOf(world.id())].id(), world.id(), "map id resolves to itself");
      require(!world.collides(1000.0, 600.0, 50.0), world.id() + ": crown and first zone need a free centre");
      for (const auto &o : world.obstacles())
        require(o.x >= 0 && o.y >= 0 && o.x + o.w <= world.width() && o.y + o.h <= world.height(), world.id() + ": obstacle inside bounds");

      // Flood fill: every free cell must be reachable from the centre.
      constexpr int cell = 20;
      const int columns = static_cast<int>(world.width()) / cell;
      const int rows = static_cast<int>(world.height()) / cell;
      const auto open = [&](int c, int r)
      { return !world.collides((c + 0.5) * cell, (r + 0.5) * cell); };
      std::vector<bool> seen(static_cast<std::size_t>(columns * rows), false);
      std::vector<std::pair<int, int>> frontier{{columns / 2, rows / 2}};
      while (!frontier.empty())
      {
        const auto [c, r] = frontier.back();
        frontier.pop_back();
        if (c < 0 || r < 0 || c >= columns || r >= rows || seen[static_cast<std::size_t>(r * columns + c)] || !open(c, r))
          continue;
        seen[static_cast<std::size_t>(r * columns + c)] = true;
        for (const auto &[dc, dr] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}})
          frontier.emplace_back(c + dc, r + dr);
      }
      for (int r = 0; r < rows; ++r)
        for (int c = 0; c < columns; ++c)
          require(!open(c, r) || seen[static_cast<std::size_t>(r * columns + c)], world.id() + ": no enclosed pockets");
    }
    requireEq(arena::World::indexOf("nowhere"), arena::World::maps().size(), "unknown maps are reported");
  }

  void ruleVocabulariesAreClosed()
  {
    for (const auto &info : arena::gameModes)
    {
      require(arena::modeFromId(info.id) == info.mode && arena::modeId(info.mode) == info.id, "mode ids round-trip");
      require(arena::officialRoomMode(info.officialRoom) == info.mode, "official rooms have a fixed mode");
      requireEq(arena::sanitizeRoomCode(std::string(info.officialRoom)), std::string(info.officialRoom), "official codes are canonical");
    }
    require(!arena::modeFromId("RUSH") && !arena::officialRoomMode("public-other"), "unknown ids are refused");
    require(!arena::listContains(arena::emotes, "") && arena::listContains(arena::emotes, "gg"), "emotes are matched exactly");
    for (const auto name : arena::botNames)
      requireEq(arena::sanitizeDisplayName(std::string(name)), std::string(name), "bot names are valid display names");
  }

  void weekendEventsFollowTheCalendar()
  {
    using namespace std::chrono;
    const auto at = [](year_month_day day, int hour)
    { return system_clock::time_point(sys_days(day)) + hours(hour); };
    const auto friday = arena::eventWindow(at(2027y / January / 1, 23));
    require(!friday.active(at(2027y / January / 1, 23)), "Friday evening is not the weekend yet");
    requireEq(friday.startsAt, sys_days(2027y / January / 2), "the next event starts on Saturday");
    for (const int hour : {0, 24, 47})
    {
      const auto window = arena::eventWindow(at(2027y / January / 2, hour));
      require(window.active(at(2027y / January / 2, hour)) && window.event == friday.event && window.startsAt == friday.startsAt, "one event lasts the whole weekend");
    }
    const auto monday = arena::eventWindow(at(2027y / January / 4, 0));
    require(!monday.active(at(2027y / January / 4, 0)), "Monday is a normal day");
    std::set<arena::WeeklyEvent> seen;
    for (int week = 0; week < 3; ++week)
      seen.insert(arena::eventWindow(at(2027y / January / 2, week * 7 * 24)).event);
    requireEq(seen.size(), arena::weeklyEvents.size(), "every event gets its turn");
    require(!arena::eventFromId("auto") && arena::eventFromId("gold") == arena::WeeklyEvent::Gold, "event ids are a closed list");
  }

  void botsCoverEveryStyleAndAdapt()
  {
    requireEq(arena::adaptedBotLevel(1, 200, 100), 2, "a dominant player meets harder bots");
    requireEq(arena::adaptedBotLevel(1, 100, 200), 0, "a struggling player meets easier bots");
    requireEq(arena::adaptedBotLevel(1, 120, 100), 1, "a close match changes nothing");
    requireEq(arena::adaptedBotLevel(2, 900, 0), 2, "the hardest level is the last");
    requireEq(arena::adaptedBotLevel(0, 0, 900), 0, "the easiest level is the first");
    for (const auto &style : arena::botStyles)
    {
      require(style.orbs + style.powerups + style.zone + style.rivals <= 100, "decision shares fit in a hundred");
    }

    for (const std::string mode : {"rush", "crown"})
    {
      arena::GameServer server;
      CapturedClient client;
      require(server.onOpen(client.connection), "bot client opens");
      server.onMessage(client.connection.get(), nlohmann::json{{"type", "join"}, {"name", "Mango"}, {"room", "bots-" + mode}, {"mode", mode}}.dump());
      std::set<std::string> styles;
      std::set<std::string> names;
      require(client.sawType("snapshot"), "the first snapshot arrives with the join");
      for (const auto &player : client.firstType("snapshot")->at("players"))
      {
        names.insert(player.at("name").get<std::string>());
        requireEq(player.contains("style"), player.at("bot").get<bool>(), "only bots have a style");
        if (player.at("bot").get<bool>())
          styles.insert(player.at("style").get<std::string>());
      }
      requireEq(names.size(), std::size_t{4}, "three bots with different names keep one person company");
      require(names.contains("Mango"), "a person keeps the name even when bots like it");
      requireEq(styles, std::set<std::string>{"collector", "thief", mode == "crown" ? "hunter" : "guardian"}, "one bot of each style");
      server.onClose(client.connection.get());
    }
  }

  void leaderboardPeriodsFilterOldMatches()
  {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto dir = std::filesystem::temp_directory_path() / ("vix-arena-period-" + std::to_string(stamp));
    std::filesystem::create_directories(dir);
    const auto match = [](const std::string &name, int hoursAgo)
    {
      return nlohmann::json{{"room", "public"}, {"endedAt", arena::isoTimestampUtc(std::chrono::system_clock::now() - std::chrono::hours(hoursAgo))}, {"participants", nlohmann::json::array({nlohmann::json{{"name", name}, {"score", 10}, {"winner", true}}})}};
    };
    {
      std::ofstream out(dir / "vix-arena-state.json");
      out << nlohmann::json{{"schemaVersion", 1}, {"leaderboard", nlohmann::json::array({nlohmann::json{{"name", "Veteran"}, {"wins", 9}}})}, {"matches", nlohmann::json::array({match("Today", 1), match("Monday", 72), match("Ancient", 24 * 30)})}}.dump();
    }
    arena::GameServer server(dir);
    const auto names = [&server](int days)
    {
      std::string joined;
      const auto board = server.leaderboardJson("", days);
      for (const auto &entry : board.at("entries"))
        joined += entry.value("name", "") + ";";
      return joined;
    };
    requireEq(names(1), std::string("Today;"), "day covers the last 24 hours");
    requireEq(names(7), std::string("Monday;Today;"), "week covers seven days");
    requireEq(names(0), std::string("Veteran;"), "all time uses the running totals");
    std::filesystem::remove_all(dir);
  }

  void worldBoundsCollisionsAndSpawnsAreStable()
  {
    arena::World world;
    requireEq(world.width(), 2000.0, "world width");
    requireEq(world.height(), 1200.0, "world height");
    require(!world.obstacles().empty(), "world should expose static obstacles");
    require(world.collides(1.0, 1.0), "near origin should collide with bounds");
    require(world.collides(430.0, 270.0), "known obstacle should collide");
    require(!world.collides(1000.0, 100.0), "known open point should not collide");

    double x = -100.0;
    double y = 3000.0;
    world.clampToBounds(x, y);
    requireEq(x, arena::World::playerRadius, "clamp x lower bound");
    requireEq(y, world.height() - arena::World::playerRadius, "clamp y upper bound");

    std::mt19937 rng(123);
    for (int i = 0; i < 50; ++i)
    {
      const auto [sx, sy] = world.randomSpawn(rng);
      require(!world.collides(sx, sy), "random spawn should avoid blocked space");
    }
  }

  void protocolSerializesPlayerSafely()
  {
    arena::Player player;
    const auto now = std::chrono::steady_clock::now();
    player.id = "p-7";
    player.name = "Micu";
    player.color = "#66ccff";
    player.x = 12.5;
    player.y = 44.0;
    player.score = 42;
    player.input.seq = 123;
    player.orbQuestProgress = 2;
    player.speedBoostUntil = now + std::chrono::milliseconds(1500);
    player.dashReadyAt = now;
    player.shieldUntil = now;
    player.shieldReadyAt = now + std::chrono::milliseconds(2500);
    player.magnetUntil = now;
    player.magnetReadyAt = now + std::chrono::milliseconds(3500);

    const auto json = arena::playerToJson(player);
    requireEq(json.value("id", ""), std::string("p-7"), "player id should serialize");
    requireEq(json.value("score", 0), 42, "player score should serialize");
    requireEq(json.value("inputSeq", 0), 123, "input sequence should serialize");
    requireEq(json.at("quest").value("progress", 0), 2, "quest progress should serialize");
    require(json.at("boostMs").get<std::int64_t>() > 0, "boost should be active");
    require(json.at("abilities").at("shieldCooldownMs").get<std::int64_t>() > 0, "shield cooldown should be positive");
    const auto error = arena::errorMessage("bad");
    requireEq(error.value("type", ""), std::string("error"), "error type should stay stable");
    requireEq(error.value("message", ""), std::string("bad"), "error message should stay stable");
    requireEq(error.value("protocolVersion", 0), arena::protocolVersion, "error should expose protocol version");
    requireEq(arena::makePlayerId(9), std::string("p-9"), "player id helper");
    requireEq(arena::makeGuestName(9), std::string("Guest 1009"), "guest helper");
    requireEq(arena::sanitizeRoomCode("  Duel Room!! "), std::string("duel-room"), "room code should normalize");
  }

  void gameServerRejectsBadPayloads()
  {
    arena::GameServer server;
    CapturedClient client;
    require(server.onOpen(client.connection), "client should open");

    server.onMessage(client.connection.get(), "{");
    require(client.sawType("error"), "invalid JSON should return error");
    requireEq(client.messages.back().value("message", ""), std::string("invalid JSON object"), "invalid JSON error message");

    server.onMessage(client.connection.get(), std::string(arena::maxWsPayloadBytes + 1, 'x'));
    requireEq(client.messages.back().value("message", ""), std::string("message too large"), "oversized payload should be rejected");
  }

  void gameServerJoinChatAndRateLimitFlow()
  {
    arena::GameServer::Limits limits;
    limits.resumeGraceSeconds = 0;
    arena::GameServer server({}, "", {}, limits);
    CapturedClient client;
    require(server.onOpen(client.connection), "client should open");

    server.onMessage(client.connection.get(), R"({"type":"join","name":"  Test Pilot  ","protocolVersion":2,"supports":["snapshot_delta"]})");
    const auto *welcome = client.firstType("welcome");
    require(welcome != nullptr, "join should send welcome");
    requireEq(welcome->value("id", ""), std::string("p-1"), "first player id should be stable");
    requireEq(welcome->value("protocolVersion", 0), arena::protocolVersion, "welcome should expose protocol version");
    require(client.sawType("snapshot"), "join should send snapshot");
    const auto *initialSnapshot = client.firstType("snapshot");
    require(initialSnapshot != nullptr && initialSnapshot->value("full", false), "initial snapshot should be full");
    require(initialSnapshot != nullptr && initialSnapshot->value("snapshotId", 0) > 0, "snapshot should have id");
    require(initialSnapshot != nullptr && initialSnapshot->value("tick", -1) >= 0, "snapshot should have tick");
    require(initialSnapshot != nullptr && initialSnapshot->contains("hazards"), "snapshot should expose hazards");
    require(initialSnapshot != nullptr && initialSnapshot->at("hazards").is_array(), "hazards should be an array");

    const auto health = server.healthJson();
    requireEq(health.value("humans", 0), 1, "one human should be joined");
    requireEq(health.value("bots", 0), 3, "bots should fill solo arena");

    server.onMessage(client.connection.get(), R"({"type":"chat","message":"hello arena"})");
    requireEq(client.messages.back().value("type", ""), std::string("chat"), "accepted chat should broadcast");
    requireEq(client.messages.back().value("message", ""), std::string("hello arena"), "chat text should be sanitized and broadcast");

    server.onMessage(client.connection.get(), R"({"type":"chat","message":"too soon"})");
    requireEq(client.messages.back().value("type", ""), std::string("error"), "rapid chat should be rate limited");
    requireEq(client.messages.back().value("message", ""), std::string("chat rate limit"), "chat rate limit message");

    const auto stats = server.statsJson();
    requireEq(stats.value("totalConnectionsSinceStart", 0), 1, "connection counter");
    requireEq(stats.value("totalChatMessagesSinceStart", 0), 1, "accepted chat counter");
    requireEq(stats.value("protocolVersion", 0), arena::protocolVersion, "stats should expose protocol version");

    server.onClose(client.connection.get());
    const auto afterClose = server.healthJson();
    requireEq(afterClose.value("humans", 0), 0, "close should remove human");
    requireEq(afterClose.value("bots", 0), 0, "bots should leave when no humans remain");
  }

  void gameServerExposesStatsAndMetrics()
  {
    arena::GameServer server;
    CapturedClient client;
    require(server.onOpen(client.connection), "client should open");
    server.onMessage(client.connection.get(), R"({"type":"join","name":"Metrics"})");
    server.onMessage(client.connection.get(), R"({"type":"chat","message":"hello metrics"})");
    server.onMessage(client.connection.get(), R"({"type":"chat","message":"rate limited"})");

    const auto stats = server.statsJson();
    require(stats.contains("websocket"), "stats should expose websocket counters");
    require(stats.contains("tickDurationUs"), "stats should expose tick durations");
    require(stats.contains("totalHazardDamageSinceStart"), "stats should expose hazard damage counter");
    require(stats.at("websocket").value("messagesReceived", 0) >= 3, "stats should count received messages");
    require(stats.at("websocket").value("rejectedMessages", 0) >= 1, "stats should count rejected messages");
    require(stats.at("websocket").value("rateLimitRejects", 0) >= 1, "stats should count rate limit rejects");

    const std::string metrics = server.metricsText();
    require(metrics.find("# HELP vix_arena_up") != std::string::npos, "metrics should include HELP lines");
    require(metrics.find("vix_arena_up 1") != std::string::npos, "metrics should include up gauge");
    require(metrics.find("vix_arena_ws_messages_received_total") != std::string::npos, "metrics should include websocket counters");
    require(metrics.find("vix_arena_tick_duration_microseconds_p95") != std::string::npos, "metrics should include tick duration gauges");
    require(metrics.find("vix_arena_hazard_damage_total") != std::string::npos, "metrics should include hazard damage counter");
  }

  void gameServerLimitsConnectionAndProtocolAbuse()
  {
    arena::GameServer server;
    std::vector<std::shared_ptr<arena::ClientConnection>> clients;
    for (int i = 0; i < 16; ++i)
    {
      auto client = std::make_shared<arena::ClientConnection>();
      client->remoteAddress = "198.51.100.7";
      clients.push_back(client);
      require(server.onOpen(client), "connection should fit per-IP cap");
    }

    auto rejected = std::make_shared<arena::ClientConnection>();
    rejected->remoteAddress = "198.51.100.7";
    require(!server.onOpen(rejected), "connection above per-IP cap should be rejected");

    server.onClose(clients.back().get());
    require(server.onOpen(rejected), "connection should be accepted after one closes");

    CapturedClient abusive;
    require(server.onOpen(abusive.connection), "abusive test client should open");
    for (int i = 0; i < 5; ++i)
    {
      server.onMessage(abusive.connection.get(), "{");
    }
    require(abusive.closed, "too many invalid messages should close the session");

    CapturedClient burst;
    require(server.onOpen(burst.connection), "burst test client should open");
    for (int i = 0; i < 45; ++i)
    {
      server.onMessage(burst.connection.get(), R"({"type":"ping","t":1})");
    }
    const auto stats = server.statsJson();
    require(stats.at("websocket").value("rejectedConnections", 0) >= 1, "stats should count rejected connections");
    require(stats.at("websocket").value("protocolViolations", 0) >= 5, "stats should count protocol violations");
    require(stats.at("websocket").value("rateLimitRejects", 0) >= 1, "stats should count websocket message rate limits");

    const std::string metrics = server.metricsText();
    require(metrics.find("vix_arena_ws_rejected_connections_total") != std::string::npos, "metrics should expose connection rejects");
    require(metrics.find("vix_arena_ws_protocol_violations_total") != std::string::npos, "metrics should expose protocol violations");
  }

  void gameServerAppliesConfigurableLimits()
  {
    arena::GameServer::Limits limits;
    limits.maxPlayersPerRoom = 2;
    limits.maxActiveRooms = 3;
    limits.maxConnectionsPerIp = 2;
    limits.wsMessageBurst = 3.0;
    limits.wsMessageRefillPerSecond = 0.1;
    limits.maxInvalidMessagesPerConnection = 2;
    limits.benchmarkSourceIps = {"203.0.113.45"};
    limits.benchmarkMaxPlayersPerRoom = 4;
    limits.benchmarkMaxConnectionsPerIp = 4;
    limits.benchmarkWsMessageBurst = 10.0;
    limits.benchmarkWsMessageRefillPerSecond = 5.0;

    arena::GameServer server({}, "", {}, limits);
    std::vector<std::shared_ptr<arena::ClientConnection>> clients;
    for (int i = 0; i < 2; ++i)
    {
      auto client = std::make_shared<arena::ClientConnection>();
      client->remoteAddress = "203.0.113.44";
      clients.push_back(client);
      require(server.onOpen(client), "custom per-IP cap should allow configured slots");
    }

    auto rejected = std::make_shared<arena::ClientConnection>();
    rejected->remoteAddress = "203.0.113.44";
    require(!server.onOpen(rejected), "custom per-IP cap should reject above configured slots");

    std::vector<std::shared_ptr<arena::ClientConnection>> benchmarkClients;
    for (int i = 0; i < 4; ++i)
    {
      auto client = std::make_shared<arena::ClientConnection>();
      client->remoteAddress = "203.0.113.45";
      benchmarkClients.push_back(client);
      require(server.onOpen(client), "benchmark source should use benchmark connection cap");
    }
    auto benchmarkRejected = std::make_shared<arena::ClientConnection>();
    benchmarkRejected->remoteAddress = "203.0.113.45";
    require(!server.onOpen(benchmarkRejected), "benchmark source should still have a cap");

    CapturedClient abusive;
    require(server.onOpen(abusive.connection), "custom invalid-message test client should open");
    server.onMessage(abusive.connection.get(), "{");
    require(!abusive.closed, "custom invalid limit should not close before threshold");
    server.onMessage(abusive.connection.get(), "{");
    require(abusive.closed, "custom invalid limit should close at threshold");

    CapturedClient burst;
    require(server.onOpen(burst.connection), "custom burst test client should open");
    for (int i = 0; i < 6; ++i)
    {
      server.onMessage(burst.connection.get(), R"({"type":"ping","t":1})");
    }
    const auto stats = server.statsJson();
    requireEq(stats.value("maxPlayers", 0), 2, "stats should expose custom room player cap");
    requireEq(stats.value("maxActiveRooms", 0), 3, "stats should expose custom room cap");
    requireEq(stats.at("websocket").value("maxPlayersPerRoom", 0), 2, "websocket stats should expose custom room player cap");
    requireEq(stats.at("websocket").value("maxActiveRooms", 0), 3, "websocket stats should expose custom room cap");
    requireEq(stats.at("websocket").value("benchmarkMaxPlayersPerRoom", 0), 4, "websocket stats should expose benchmark room player cap");
    requireEq(stats.at("websocket").value("maxConnectionsPerIp", 0), 2, "stats should expose custom connection cap");
    requireEq(stats.at("websocket").value("benchmarkSourceIps", 0), 1, "stats should expose benchmark source count");
    requireEq(stats.at("websocket").value("benchmarkMaxConnectionsPerIp", 0), 4, "stats should expose benchmark connection cap");
    requireEq(stats.at("websocket").value("maxInvalidMessagesPerConnection", 0), 2, "stats should expose custom invalid-message cap");
    require(stats.at("websocket").value("rateLimitRejects", 0) >= 1, "custom websocket burst should rate limit");
  }

  void gameServerCapsActiveRooms()
  {
    arena::GameServer::Limits limits;
    limits.maxActiveRooms = 2;
    limits.resumeGraceSeconds = 0;
    arena::GameServer server({}, "", {}, limits);

    CapturedClient alpha;
    CapturedClient rejected;
    require(server.onOpen(alpha.connection), "alpha client should open");
    require(server.onOpen(rejected.connection), "rejected client should open");

    server.onMessage(alpha.connection.get(), R"({"type":"join","name":"Alpha","room":"alpha-room"})");
    require(alpha.sawType("welcome"), "first private room should fit active room cap");

    server.onMessage(rejected.connection.get(), R"({"type":"join","name":"Beta","room":"beta-room"})");
    requireEq(rejected.messages.back().value("type", ""), std::string("error"), "room above cap should be rejected");
    requireEq(rejected.messages.back().value("message", ""), std::string("too many active rooms"), "room cap error message");

    const auto cappedStats = server.statsJson();
    requireEq(cappedStats.at("websocket").value("activeRooms", 0), 2, "stats should count public plus alpha room");

    server.onClose(alpha.connection.get());

    CapturedClient beta;
    require(server.onOpen(beta.connection), "replacement client should open");
    server.onMessage(beta.connection.get(), R"({"type":"join","name":"Beta","room":"beta-room"})");
    const auto *welcome = beta.firstType("welcome");
    require(welcome != nullptr && welcome->value("room", "") == "beta-room", "empty private room should be pruned and replaced");
  }

  void gameServerIsolatesRooms()
  {
    arena::GameServer server;
    CapturedClient alpha;
    CapturedClient bravo;
    require(server.onOpen(alpha.connection), "alpha client should open");
    require(server.onOpen(bravo.connection), "bravo client should open");

    server.onMessage(alpha.connection.get(), R"({"type":"join","name":"Alice","room":"alpha-room","protocolVersion":2})");
    server.onMessage(bravo.connection.get(), R"({"type":"join","name":"Bob","room":"bravo-room","protocolVersion":2})");

    const auto *alphaWelcome = alpha.firstType("welcome");
    const auto *bravoWelcome = bravo.firstType("welcome");
    require(alphaWelcome != nullptr && alphaWelcome->value("room", "") == "alpha-room", "alpha welcome should include room");
    require(bravoWelcome != nullptr && bravoWelcome->value("room", "") == "bravo-room", "bravo welcome should include room");

    const auto *bravoSnapshot = bravo.firstType("snapshot");
    require(bravoSnapshot != nullptr, "bravo should receive snapshot");
    for (const auto &player : bravoSnapshot->at("players"))
    {
      require(player.value("name", "") != "Alice", "bravo room should not see alpha player");
    }

    const auto alphaState = server.stateJson("alpha-room");
    requireEq(alphaState.value("room", ""), std::string("alpha-room"), "room state should echo requested room");
    requireEq(alphaState.value("humans", 0), 1, "room state should count only requested room humans");
    require(alphaState.contains("hazards") && alphaState.at("hazards").is_array(), "room state should expose hazards");
    const auto publicState = server.stateJson();
    requireEq(publicState.value("room", ""), std::string("public"), "default state should remain public room");
    requireEq(publicState.value("humans", 0), 0, "default state should not count private room humans");
    const auto alphaStats = server.statsJson("alpha-room");
    requireEq(alphaStats.value("scope", ""), std::string("room"), "room stats should report room scope");
    requireEq(alphaStats.value("room", ""), std::string("alpha-room"), "room stats should echo requested room");
    requireEq(alphaStats.value("humanPlayers", 0), 1, "room stats should count only requested room humans");
    require(alphaStats.value("globalHumanPlayers", 0) >= 2, "room stats should keep global player counters visible");

    const std::size_t beforeBravoMessages = bravo.messages.size();
    server.onMessage(alpha.connection.get(), R"({"type":"chat","message":"alpha only"})");
    require(bravo.messages.size() == beforeBravoMessages, "chat should stay inside source room");

    const auto rooms = server.roomsJson();
    require(rooms.value("hiddenRooms", 0) >= 2, "rooms endpoint should count private rooms");
    for (const auto &room : rooms.at("rooms"))
    {
      const std::string code = room.contains("code") && room.at("code").is_string() ? room.at("code").get<std::string>() : "";
      require(code != "alpha-room", "rooms endpoint should not leak alpha room code");
      require(code != "bravo-room", "rooms endpoint should not leak bravo room code");
    }
  }

  void gameServerClosesStaleSessionsAndPrunesRooms()
  {
    arena::GameServer::Limits limits;
    limits.stalePlayerSeconds = 0;
    limits.resumeGraceSeconds = 0;
    arena::GameServer server({}, "", {}, limits);
    CapturedClient client;
    require(server.onOpen(client.connection), "stale test client should open");
    server.onMessage(client.connection.get(), R"({"type":"join","name":"Sleepy","room":"stale-room"})");
    require(client.sawType("welcome"), "stale test client should join");

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    server.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    server.stop();

    require(client.closed, "stale player session should be closed by the server");
    const auto health = server.healthJson();
    requireEq(health.value("humans", 0), 0, "stale player should be removed");
    requireEq(health.value("bots", 0), 0, "bots should leave a stale-pruned room");
    const auto stats = server.statsJson();
    requireEq(stats.at("websocket").value("activeRooms", 0), 1, "stale private room should be pruned back to public only");
  }

  void gameServerNegotiatesSnapshotDeltas()
  {
    arena::GameServer server;
    CapturedClient client;
    require(server.onOpen(client.connection), "client should open");
    server.onMessage(client.connection.get(), R"({"type":"join","name":"Delta","protocolVersion":2,"supports":["snapshot_delta"]})");

    server.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    server.stop();

    require(client.sawType("snapshot"), "delta client should receive initial full snapshot");
    require(client.sawType("snapshot_delta"), "delta client should receive negotiated snapshot deltas");

    const auto stats = server.statsJson();
    require(stats.at("websocket").value("snapshotDeltasSent", 0) > 0, "stats should count snapshot deltas");
    const std::string metrics = server.metricsText();
    require(metrics.find("vix_arena_ws_snapshot_deltas_sent_total") != std::string::npos, "metrics should expose snapshot deltas");
  }

  void gameServerResumesDetachedPlayers()
  {
    arena::GameServer server;
    CapturedClient first;
    require(server.onOpen(first.connection), "resume client should open");
    server.onMessage(first.connection.get(), R"({"type":"join","name":"Comeback"})");
    const auto *welcome = first.firstType("welcome");
    require(welcome != nullptr, "resume test should join");
    const std::string playerId = welcome->value("id", "");
    const std::string token = welcome->value("resumeToken", "");
    require(!token.empty(), "welcome should carry a resume token");

    server.onClose(first.connection.get());
    auto health = server.healthJson();
    requireEq(health.value("humans", 0), 1, "detached player should stay within grace");
    requireEq(health.value("detachedHumans", 0), 1, "health should report detached players");
    const auto snapshotState = server.stateJson();
    requireEq(snapshotState.value("humans", 0), 0, "detached player should be hidden from room state");

    CapturedClient second;
    require(server.onOpen(second.connection), "second client should open");
    nlohmann::json resumeJoin = {{"type", "join"}, {"name", "Ignored"}, {"resume", token}};
    server.onMessage(second.connection.get(), resumeJoin.dump());
    const auto *resumed = second.firstType("welcome");
    require(resumed != nullptr, "resume join should be welcomed");
    require(resumed->value("resumed", false), "resume join should be flagged as resumed");
    requireEq(resumed->value("id", ""), playerId, "resume should return the original player id");

    health = server.healthJson();
    requireEq(health.value("humans", 0), 1, "resume should not duplicate the player");
    requireEq(health.value("detachedHumans", 0), 0, "resume should clear the detached state");

    CapturedClient stranger;
    require(server.onOpen(stranger.connection), "stranger client should open");
    server.onMessage(stranger.connection.get(), R"({"type":"join","name":"Fresh","resume":"bogus-token"})");
    const auto *fresh = stranger.firstType("welcome");
    require(fresh != nullptr, "bogus resume should fall back to a fresh join");
    require(fresh->value("id", "") != playerId, "bogus resume must not steal an attached player");
  }

  void joinDeliversTheFirstSnapshotBeforeAnyDelta()
  {
    arena::GameServer server;
    CapturedClient client;
    const auto deliver = client.connection->send;
    client.connection->send = [deliver](const std::string &payload)
    {
      deliver(payload);
      // Leave the simulation several ticks to overtake the rest of the join.
      if (payload.find(R"("type":"welcome")") != std::string::npos)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
    };
    server.start();
    require(server.onOpen(client.connection), "client should open");
    server.onMessage(client.connection.get(), R"({"type":"join","name":"Racer","protocolVersion":2,"supports":["snapshot_delta"]})");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    server.stop();

    std::uint64_t applied = 0;
    std::size_t deltas = 0;
    for (const nlohmann::json &message : client.messages)
    {
      const std::string type = message.value("type", "");
      if (type == "snapshot_delta")
      {
        requireEq(message.at("baseSnapshotId").get<std::uint64_t>(), applied, "a delta must follow the state the client has");
        ++deltas;
      }
      if (type == "snapshot" || type == "snapshot_delta")
      {
        applied = message.at("snapshotId").get<std::uint64_t>();
      }
    }
    require(deltas > 0, "the running simulation should send deltas");
  }

  void gameServerResendsFullSnapshotOnResync()
  {
    arena::GameServer server;
    CapturedClient client;
    require(server.onOpen(client.connection), "resync client should open");
    server.onMessage(client.connection.get(), R"({"type":"join","name":"Resync","protocolVersion":2,"supports":["snapshot_delta"]})");
    require(client.sawType("snapshot"), "join should send initial snapshot");
    const auto joinSnapshotId = client.firstType("snapshot")->value("snapshotId", 0ULL);

    server.onMessage(client.connection.get(), R"({"type":"resync"})");
    const auto &resynced = client.messages.back();
    requireEq(resynced.value("type", ""), std::string("snapshot"), "resync should send a full snapshot");
    require(resynced.value("full", false), "resync snapshot should be full");
    require(resynced.value("snapshotId", 0ULL) > joinSnapshotId, "resync snapshot should advance the snapshot id");
  }

  void gameServerSupportsSpectators()
  {
    arena::GameServer server;
    CapturedClient player;
    require(server.onOpen(player.connection), "player client should open");
    server.onMessage(player.connection.get(), R"({"type":"join","name":"Star","room":"watch-room"})");
    require(player.sawType("welcome"), "player should join the watched room");

    CapturedClient watcher;
    require(server.onOpen(watcher.connection), "spectator client should open");
    server.onMessage(watcher.connection.get(), R"({"type":"join","name":"Watcher","room":"watch-room","spectate":true})");
    const auto *watcherWelcome = watcher.firstType("welcome");
    require(watcherWelcome != nullptr, "spectator should receive a welcome");
    require(watcherWelcome->value("spectator", false), "spectator welcome should be flagged");
    require(!watcherWelcome->contains("id"), "spectator welcome should not assign a player id");
    require(watcher.sawType("snapshot"), "spectator should receive an initial snapshot");

    auto stats = server.statsJson("watch-room");
    requireEq(stats.value("spectators", 0), 1, "room stats should count the spectator");
    requireEq(stats.value("humanPlayers", 0), 1, "spectator must not count as a human player");

    const std::size_t beforeChat = watcher.messages.size();
    server.onMessage(player.connection.get(), R"({"type":"chat","message":"welcome watchers"})");
    require(watcher.messages.size() > beforeChat, "spectator should receive room chat");
    require(watcher.sawType("chat"), "spectator should see the chat message type");

    // Promote the spectator to a real player with a plain join.
    server.onMessage(watcher.connection.get(), R"({"type":"join","name":"Watcher","room":"watch-room"})");
    const auto *promoted = watcher.firstType("welcome");
    require(promoted != nullptr, "promotion should re-send welcome");
    stats = server.statsJson("watch-room");
    requireEq(stats.value("spectators", 0), 0, "promotion should free the spectator slot");
    requireEq(stats.value("humanPlayers", 0), 2, "promoted spectator should now count as a player");

    // A spectator that disconnects should release its slot.
    CapturedClient leaver;
    require(server.onOpen(leaver.connection), "leaving spectator should open");
    server.onMessage(leaver.connection.get(), R"({"type":"join","name":"Bye","room":"watch-room","spectate":true})");
    requireEq(server.statsJson("watch-room").value("spectators", 0), 1, "second spectator should register");
    server.onClose(leaver.connection.get());
    requireEq(server.statsJson("watch-room").value("spectators", 0), 0, "spectator disconnect should free the slot");
  }

  void gameServerBroadcastsShutdown()
  {
    arena::GameServer server;
    CapturedClient client;
    require(server.onOpen(client.connection), "shutdown test client should open");
    server.onMessage(client.connection.get(), R"({"type":"join","name":"Leaver"})");
    require(client.sawType("welcome"), "shutdown test client should join");

    server.start();
    server.stop();

    const auto *shutdown = client.firstType("server_shutdown");
    require(shutdown != nullptr, "stop() should broadcast a server_shutdown notice");
    require(!shutdown->value("message", "").empty(), "shutdown notice should carry a message");
  }

  void gameServerLoadsPersistentLeaderboard()
  {
    const auto dir = std::filesystem::temp_directory_path() / ("vix-arena-test-" + std::to_string(arena::unixTimeMs()));
    std::filesystem::create_directories(dir);
    {
      std::ofstream out(dir / "vix-arena-state.json");
      out << R"({
        "schemaVersion": 1,
        "leaderboard": [
          {"name":"Micu","rounds":3,"wins":2,"totalScore":180,"bestScore":90,"lastPlayedAt":"2026-05-17T10:00:00Z"},
          {"name":"Ana","rounds":2,"wins":1,"totalScore":140,"bestScore":75,"lastPlayedAt":"2026-05-17T09:00:00Z"}
        ],
        "matches": [
          {"round":7,"room":"duel-room","endedAt":"2026-05-17T10:00:00Z","winner":{"id":"p-1","name":"Micu","score":90},"participants":[
            {"id":"p-1","name":"Micu","score":90,"bot":false,"winner":true},
            {"id":"p-2","name":"Ana","score":70,"bot":false,"winner":false}
          ]},
          {"round":8,"room":"public","endedAt":"2026-05-17T11:00:00Z","winner":{"id":"p-3","name":"Public","score":50},"participants":[
            {"id":"p-3","name":"Public","score":50,"bot":false,"winner":true}
          ]}
        ]
      })";
    }

    arena::GameServer server(dir);
    const auto leaderboard = server.leaderboardJson();
    requireEq(leaderboard.at("entries").size(), std::size_t{2}, "leaderboard should load persisted entries");
    requireEq(leaderboard.at("entries").at(0).value("name", ""), std::string("Micu"), "leaderboard should sort by wins");
    requireEq(leaderboard.at("entries").at(0).value("wins", 0), 2, "leaderboard wins should load");

    const auto matches = server.matchesJson();
    requireEq(matches.at("matches").size(), std::size_t{2}, "match history should load persisted entries");
    requireEq(matches.at("matches").at(0).at("winner").value("name", ""), std::string("Micu"), "match winner should load");
    const auto roomMatches = server.matchesJson("duel-room");
    requireEq(roomMatches.at("room").get<std::string>(), std::string("duel-room"), "room match filter should echo room");
    requireEq(roomMatches.at("matches").size(), std::size_t{1}, "room match filter should only include requested room");
    const auto roomLeaderboard = server.leaderboardJson("duel-room");
    requireEq(roomLeaderboard.at("room").get<std::string>(), std::string("duel-room"), "room leaderboard should echo room");
    requireEq(roomLeaderboard.at("entries").size(), std::size_t{2}, "room leaderboard should aggregate match participants");
    requireEq(roomLeaderboard.at("entries").at(0).value("name", ""), std::string("Micu"), "room leaderboard should sort winner first");

    const auto stats = server.statsJson();
    require(stats.at("persistence").value("enabled", false), "persistence should be enabled when data dir is configured");
    requireEq(stats.at("persistence").value("leaderboardEntries", 0), 2, "stats should expose persistent leaderboard size");

    std::filesystem::remove_all(dir);
  }

  void gameServerBoundsPersistentState()
  {
    const auto oversizedDir = std::filesystem::temp_directory_path() / ("vix-arena-oversized-state-" + std::to_string(arena::unixTimeMs()));
    std::filesystem::create_directories(oversizedDir);
    {
      std::ofstream out(oversizedDir / "vix-arena-state.json", std::ios::binary);
      out << std::string(2 * 1024 * 1024, ' ');
    }

    arena::GameServer oversizedServer(oversizedDir);
    requireEq(oversizedServer.leaderboardJson().at("entries").size(), std::size_t{0}, "oversized persistent state should be ignored");
    std::filesystem::remove_all(oversizedDir);

    const auto cappedDir = std::filesystem::temp_directory_path() / ("vix-arena-capped-state-" + std::to_string(arena::unixTimeMs()));
    std::filesystem::create_directories(cappedDir);
    {
      std::ofstream out(cappedDir / "vix-arena-state.json");
      out << R"({"schemaVersion":1,"leaderboard":[)";
      for (int i = 0; i < 650; ++i)
      {
        if (i > 0)
        {
          out << ',';
        }
        out << R"({"name":"Player )" << i << R"(","rounds":1,"wins":0,"totalScore":)" << i << R"(,"bestScore":)" << i << R"(,"lastPlayedAt":"2026-05-17T10:00:00Z"})";
      }
      out << R"(],"matches":[]})";
    }

    arena::GameServer cappedServer(cappedDir);
    requireEq(cappedServer.statsJson().at("persistence").value("leaderboardEntries", 0), 500, "persistent leaderboard should be capped");
    std::filesystem::remove_all(cappedDir);
  }
}

int main()
{
  try
  {
    run("validation cleans and caps text", validationCleansAndCapsText);
    run("Unicode boundaries remain serializable", unicodeBoundariesRemainSerializable);
    run("HTTP limiter exhaustion and memory bound", httpLimiterExhaustionAndMemoryBound);
    run("connection accounting is idempotent", connectionAccountingIsIdempotent);
    run("explicit leave releases player and room", explicitLeaveReleasesPlayerAndRoom);
    run("address keys group IPv6 subscribers", addressKeysGroupIpv6Subscribers);
    run("saturated limiter recovers without forgiving debt", saturatedLimiterRecoversWithoutForgivingDebt);
    run("disconnected players cannot lock out live ones", disconnectedPlayersCannotLockOutLiveOnes);
    run("names are visible and unique per room", namesAreVisibleAndUniquePerRoom);
    run("rejoining does not reset cooldowns", rejoiningDoesNotResetCooldowns);
    run("deltas carry events and spectators resync", deltasCarryEventsAndSpectatorsResync);
    run("join delivers the first snapshot before any delta", joinDeliversTheFirstSnapshotBeforeAnyDelta);
    run("idle sockets are closed", idleSocketsAreClosed);
    run("match history hides private room codes", matchHistoryHidesPrivateRoomCodes);
    run("every map is playable", everyMapIsPlayable);
    run("rule vocabularies are closed", ruleVocabulariesAreClosed);
    run("weekend events follow the calendar", weekendEventsFollowTheCalendar);
    run("bots cover every style and adapt", botsCoverEveryStyleAndAdapt);
    run("leaderboard periods filter old matches", leaderboardPeriodsFilterOldMatches);
    run("world bounds, collisions, and spawns are stable", worldBoundsCollisionsAndSpawnsAreStable);
    run("protocol serializes player safely", protocolSerializesPlayerSafely);
    run("game server rejects bad payloads", gameServerRejectsBadPayloads);
    run("game server join, chat, and rate limit flow", gameServerJoinChatAndRateLimitFlow);
    run("game server exposes stats and metrics", gameServerExposesStatsAndMetrics);
    run("game server limits connection and protocol abuse", gameServerLimitsConnectionAndProtocolAbuse);
    run("game server applies configurable limits", gameServerAppliesConfigurableLimits);
    run("game server caps active rooms", gameServerCapsActiveRooms);
    run("game server isolates rooms", gameServerIsolatesRooms);
    run("game server closes stale sessions and prunes rooms", gameServerClosesStaleSessionsAndPrunesRooms);
    run("game server negotiates snapshot deltas", gameServerNegotiatesSnapshotDeltas);
    run("game server resumes detached players", gameServerResumesDetachedPlayers);
    run("game server resends full snapshot on resync", gameServerResendsFullSnapshotOnResync);
    run("game server supports spectators", gameServerSupportsSpectators);
    run("game server broadcasts shutdown", gameServerBroadcastsShutdown);
    run("game server loads persistent leaderboard", gameServerLoadsPersistentLeaderboard);
    run("game server bounds persistent state", gameServerBoundsPersistentState);
  }
  catch (const std::exception &)
  {
    return 1;
  }

  std::cout << testsRun << " tests passed\n";
  return 0;
}
