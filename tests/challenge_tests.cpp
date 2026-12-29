#include <chrono>
#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "GameServer.hpp"
#include "Records.hpp"
#include "Utils.hpp"
#include "support.hpp"

using namespace arena::testing;

namespace
{
  const std::string anaCode = "7KQ2M-9XPDT-VHC4N-R8WB3";
  const std::string danCode = "0000000000000000000A";

  arena::ScoreRecord score(const std::string &id, int points, const std::string &day = {}, const std::string &owner = {})
  {
    return {id, day.empty() ? id : day, "rush", "center", "Player " + id, points, day, owner, arena::isoTimestampUtc()};
  }

  void playerCodesIdentifyTheirHolder()
  {
    const auto owner = arena::ownerFromCode(anaCode);
    require(owner && owner->size() == 64, "a code becomes a SHA-256 digest");
    requireEq(arena::ownerFromCode("7kq2m9xpdtvhc4nr8wb3"), owner, "case and dashes do not matter");
    requireEq(arena::ownerFromCode("OOOOO-OOOOO-OOOOO-OOOOA"), arena::ownerFromCode(danCode), "letters that look like digits are read as digits");
    require(owner->find("7KQ2M") == std::string::npos, "the digest does not reveal the code");
    for (const std::string wrong : {"", "7KQ2M", "7KQ2M-9XPDT-VHC4N-R8WB3-1", "7KQ2M-9XPDT-VHC4N-R8WB!", "7KQ2M-9XPDT-VHC4N-R8WBU"})
      require(!arena::ownerFromCode(wrong), "anything else is not a code");
  }

  void reservedNamesCoverLookalikes()
  {
    const std::string ana = *arena::ownerFromCode(anaCode);
    const std::string dan = *arena::ownerFromCode(danCode);
    using Result = arena::NameBook::Result;
    arena::NameBook names;
    require(names.usableBy("Ștefan", dan), "a free name is usable by anybody");
    requireEq(names.claim("Ștefan", ana), Result::Reserved, "a free name can be reserved");
    requireEq(names.claim("Ștefan", ana), Result::Reserved, "reserving again changes nothing");
    requireEq(names.claim("Ștefan", dan), Result::Taken, "one owner per name");
    for (const std::string alike : {"ștefan", "Ș.t e-f_a.n", "ȘTEFAN", "Ștеfаn"})
      require(!names.usableBy(alike, dan) && !names.usableBy(alike, "") && names.usableBy(alike, ana), "lookalikes belong to the same owner");
    require(names.usableBy("Stefania", dan), "other names stay free");
    for (const std::string unsuitable : {"", "A", "---", "Admin", "Guest 1234", "Bolt", "b o l t"})
      requireEq(names.claim(unsuitable, dan), Result::Unsuitable, "service, guest and bot names stay available");
    requireEq(names.claim("Dan", ""), Result::Unsuitable, "a reservation needs a code");
    requireEq(names.claim("Second", ana), Result::Reserved, "two names");
    requireEq(names.claim("Third", ana), Result::Reserved, "three names");
    requireEq(names.claim("Fourth", ana), Result::TooMany, "names per owner are bounded");

    arena::NameBook restored;
    for (const auto &claim : names.all())
      restored.restore(claim);
    requireEq(restored.size(), std::size_t{3}, "all names survive a restart");
    requireEq(restored.claim("Fifth", ana), Result::TooMany, "the bound survives a restart too");
  }

  void scoreBoardsRankOneAttemptPerPlayer()
  {
    const std::string today = arena::utcDay(std::chrono::system_clock::now());
    arena::ScoreBook book;
    book.markAttempt(today, "ana");
    require(book.attempted(today, "ana") && !book.attempted(today, "dan"), "attempts are per player");
    requireEq(book.players(today), std::size_t{0}, "an attempt in progress is not ranked yet");
    book.clearAttempt(today, "ana");
    require(!book.attempted(today, "ana"), "an attempt can be given back");

    require(book.add(score("a", 120, today, "ana")) && book.add(score("b", 300, today, "dan")) && book.add(score("c", 120, today, "eva")), "results are accepted");
    require(!book.add(score("d", 900, today, "ana")), "a second result of the day is refused");
    require(!book.add(score("a", 5)), "ids are unique");
    require(book.add(score("free", 700)), "a shared score is not on the board");
    const auto top = book.top(today, 10);
    requireEq(top.size(), std::size_t{3}, "three players are ranked");
    require(top[0]->id == "b" && top[1]->id == "a" && top[2]->id == "c", "ties keep the order of arrival");
    requireEq(book.rank(*book.find("c")), std::size_t{3}, "the rank counts from one");
    requireEq(book.rank(*book.find("free")), std::size_t{0}, "shared scores have no rank");
    require(book.newest(2).size() == 2 && book.newest(2).back().id == "free", "the newest scores are kept");

    auto old = score("old", 10);
    old.createdAt = "2020-01-01T00:00:00Z";
    book.add(old);
    require(book.find("a") != nullptr, "an expired score does not take others with it");

    arena::DailyQuota quota(2);
    require(quota.take("x", today) && quota.take("x", today) && !quota.take("x", today), "a quota runs out");
    require(quota.take("y", today) && quota.take("x", "tomorrow"), "and is per key and day");
  }

  void dailyChallengesCoverEveryCourtAndMode()
  {
    using namespace std::chrono;
    std::set<std::pair<std::size_t, arena::GameMode>> seen;
    const system_clock::time_point start = sys_days(2027y / January / 1);
    for (int day = 0; day < 8; ++day)
    {
      const auto daily = arena::dailyChallenge(start + hours(24 * day + 5));
      seen.emplace(daily.map, daily.mode);
      requireEq(daily.endsAt, start + hours(24 * (day + 1)), "a challenge ends at midnight UTC");
      require(daily.mode != arena::GameMode::Teams, "a solo run is not a team match");
    }
    requireEq(seen.size(), std::size_t{8}, "eight days bring every court in both modes");
    requireEq(arena::dailyChallenge(start).day, std::string("2027-01-01"), "days are written as dates");
  }

  nlohmann::json runMessage(const std::string &name, const std::string &code, const std::string &challenge)
  {
    return {{"type", "join"}, {"name", name}, {"key", code}, {"challenge", challenge}, {"protocolVersion", 2}};
  }

  void open(arena::GameServer &server, CapturedClient &client, int address)
  {
    client.connection->remoteAddress = "203.0.113." + std::to_string(address);
    require(server.onOpen(client.connection), "client opens");
  }

  void say(arena::GameServer &server, CapturedClient &client, const nlohmann::json &message)
  {
    server.onMessage(client.connection.get(), message.dump());
  }

  std::string lastError(const CapturedClient &client)
  {
    const std::lock_guard lock(client.mutex);
    for (auto it = client.messages.rbegin(); it != client.messages.rend(); ++it)
    {
      if (it->value("type", "") == "error")
        return it->value("message", "");
    }
    return {};
  }

  // Waits for a state that satisfies the check and returns it.
  nlohmann::json waitForSnapshot(const CapturedClient &client, const std::function<bool(const nlohmann::json &)> &check, std::string_view what)
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline)
    {
      {
        const std::lock_guard lock(client.mutex);
        for (auto it = client.messages.rbegin(); it != client.messages.rend(); ++it)
        {
          if (it->value("type", "") == "snapshot" && check(*it))
            return *it;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    throw TestFailure("timed out waiting for " + std::string(what));
  }

  // Everything a player can see at the start, without names and counters.
  nlohmann::json courtOf(const nlohmann::json &snapshot)
  {
    nlohmann::json court = {{"map", snapshot.at("round").at("map")}, {"mode", snapshot.at("round").at("mode")}, {"things", nlohmann::json::array()}, {"bots", nlohmann::json::array()}};
    for (const char *kind : {"orbs", "powerups", "hazards"})
      for (const auto &item : snapshot.at(kind))
        court["things"].push_back({kind, item.at("x"), item.at("y"), item.value("value", 0), item.value("kind", "")});
    std::set<nlohmann::json> bots;
    for (const auto &player : snapshot.at("players"))
    {
      if (player.at("bot").get<bool>())
        bots.insert({player.at("name"), player.at("style"), player.at("color"), player.at("x"), player.at("y")});
      else
        court["start"] = {player.at("x"), player.at("y")};
    }
    court["bots"] = bots;
    return court;
  }

  void everybodyGetsTheSameDailyCourt()
  {
    arena::GameServer server;
    CapturedClient ana, dan, again, nobody;
    int address = 1;
    for (auto *client : {&ana, &dan, &again, &nobody})
      open(server, *client, address++);
    say(server, ana, runMessage("Ana", anaCode, "daily"));
    say(server, dan, runMessage("Dan", danCode, "daily"));
    say(server, again, runMessage("Ana", anaCode, "daily"));
    say(server, nobody, runMessage("Nobody", "", "daily"));

    const auto first = *ana.firstType("snapshot");
    const auto second = *dan.firstType("snapshot");
    require(first.at("room") != second.at("room"), "everybody plays alone");
    requireEq(first.at("players").size(), std::size_t{4}, "with three bots");
    requireEq(courtOf(first), courtOf(second), "court, balls, bots and starting places are the same");
    requireEq(courtOf(*again.firstType("snapshot")), courtOf(first), "a practice round is played on the same court");

    const auto official = [](const CapturedClient &client)
    { return client.firstType("snapshot")->at("round").at("run").at("official").get<bool>(); };
    require(official(ana) && official(dan), "the first attempt counts");
    require(!official(again), "the second one is practice");
    require(!official(nobody), "without a code nothing can count");
    require(!first.at("round").contains("event"), "weekend rules never change a challenge");

    // A run cannot be entered or watched, not even with its exact code.
    CapturedClient intruder;
    open(server, intruder, address++);
    say(server, intruder, {{"type", "join"}, {"name", "Eve"}, {"room", first.at("room")}, {"spectate", true}});
    require(intruder.firstType("welcome")->at("room") != first.at("room"), "a run is out of reach for others");
    require(server.roomsJson().dump().find("run:") == std::string::npos, "runs are not listed");
    require(server.stateJson(first.at("room").get<std::string>()).at("humans") == 0, "their state is not public");
  }

  void runsAreRankedAndCanBeChallenged()
  {
    const auto dir = std::filesystem::temp_directory_path() / ("vix-runs-" + std::to_string(arena::unixTimeMs()));
    arena::GameServer::Limits limits;
    limits.roundSeconds = 1;
    limits.intermissionSeconds = 2;
    std::string id;
    {
      arena::GameServer server(dir, {}, {}, limits);
      CapturedClient ana, idle, friendly;
      open(server, ana, 1);
      open(server, idle, 2);
      open(server, friendly, 3);
      say(server, idle, runMessage("Idle", danCode, "daily"));
      say(server, ana, runMessage("Ana", anaCode, "daily"));
      say(server, ana, {{"type", "share"}});
      requireEq(lastError(ana), std::string("nothing to share"), "a round in progress cannot be shared");
      server.start();
      say(server, ana, {{"type", "ability"}, {"ability", "dash"}});

      const auto finished = [](const nlohmann::json &state)
      { return !state.at("results").is_null(); };
      const auto results = waitForSnapshot(ana, finished, "results").at("results");
      const auto &run = results.at("run");
      require(run.at("official") == true && run.at("rank") == 1 && run.at("players") == 1, "the attempt is ranked");
      id = run.at("id").get<std::string>();
      const auto daily = server.dailyJson(id);
      requireEq(daily.at("entries").size(), std::size_t{1}, "the board shows it");
      requireEq(daily.at("entries").at(0).at("name"), nlohmann::json("Ana"), "under the player's name");
      requireEq(daily.at("you").at("rank"), nlohmann::json(1), "and tells the player the place");
      require(daily.dump().find(*arena::ownerFromCode(anaCode)) == std::string::npos, "owners are never published");
      require(waitForSnapshot(idle, finished, "idle results").at("results").at("run").at("official") == true, "the idle round ended");
      CapturedClient second;
      open(server, second, 4);
      say(server, second, runMessage("Idle", danCode, "daily"));
      require(second.firstType("snapshot")->at("round").at("run").at("official") == true, "an idle round does not cost the attempt");

      say(server, ana, {{"type", "share"}});
      require(ana.sawType("shared") && ana.firstType("shared")->at("id") == id, "sharing an official result reuses its id");
      const auto challenge = server.challengeJson(id);
      require(challenge && challenge->at("name") == "Ana" && challenge->at("today") == true, "the link describes the challenge");
      require(!server.challengeJson("nope") && !server.challengeJson(""), "unknown links are recognised");

      say(server, friendly, runMessage("Friend", "", id));
      const auto state = *friendly.firstType("snapshot");
      requireEq(state.at("round").at("run").at("target"), nlohmann::json({{"name", "Ana"}, {"score", challenge->at("score")}}), "the friend sees the score to beat");
      requireEq(courtOf(state), courtOf(*ana.firstType("snapshot")), "on the same court");

      say(server, ana, {{"type", "replay"}});
      const auto practice = waitForSnapshot(ana, [](const nlohmann::json &state)
                                            { return state.at("round").at("number") == 2 && state.at("round").at("phase") == "active"; },
                                            "practice round");
      require(practice.at("round").at("run").at("official") == false, "the next round is practice");
      requireEq(server.leaderboardJson().at("entries").size(), std::size_t{0}, "runs stay out of the main leaderboard");
      for (auto *client : {&ana, &idle, &friendly, &second})
        server.onClose(client->connection.get());
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
      server.stop();
    }

    // What counts must survive a restart, also without a database.
    arena::GameServer restarted(dir, {}, {}, limits);
    CapturedClient ana;
    open(restarted, ana, 1);
    say(restarted, ana, runMessage("Ana", anaCode, "daily"));
    require(ana.firstType("snapshot")->at("round").at("run").at("official") == false, "a restart does not give a second attempt");
    require(restarted.challengeJson(id).has_value(), "links keep working");
    std::filesystem::remove_all(dir);
  }

  void leavingEndsTheAttempt()
  {
    arena::GameServer server;
    CapturedClient ana, dan;
    open(server, ana, 1);
    open(server, dan, 2);
    say(server, ana, runMessage("Ana", anaCode, "daily"));
    say(server, ana, {{"type", "ability"}, {"ability", "dash"}});
    say(server, ana, {{"type", "leave"}});
    requireEq(server.dailyJson().at("entries").size(), std::size_t{1}, "the score so far counts");
    say(server, ana, runMessage("Ana", anaCode, "daily"));
    const std::lock_guard lock(ana.mutex);
    const auto last = std::find_if(ana.messages.rbegin(), ana.messages.rend(), [](const nlohmann::json &message)
                                   { return message.value("type", "") == "snapshot"; });
    require(last->at("round").at("run").at("official") == false, "leaving early does not give another attempt");
  }

  void droppedRunsCanBeResumed()
  {
    arena::GameServer server;
    CapturedClient ana, back;
    open(server, ana, 1);
    say(server, ana, runMessage("Ana", anaCode, "daily"));
    const auto welcome = *ana.firstType("welcome");
    server.onClose(ana.connection.get());
    open(server, back, 1);
    auto message = runMessage("Ana", anaCode, "daily");
    message["room"] = welcome.at("room");
    message["resume"] = welcome.at("resumeToken");
    say(server, back, message);
    require(back.firstType("welcome")->value("resumed", false) && back.firstType("welcome")->at("room") == welcome.at("room"), "the same run continues");
    require(back.firstType("snapshot")->at("round").at("run").at("official") == true, "and still counts");
  }

  void reservedNamesAreRefusedToOthers()
  {
    const auto dir = std::filesystem::temp_directory_path() / ("vix-names-" + std::to_string(arena::unixTimeMs()));
    arena::GameServer::Limits limits;
    limits.maxConnectionsPerIp = 64;
    {
      arena::GameServer server(dir, {}, {}, limits);
      CapturedClient ana, dan, early;
      open(server, early, 9);
      say(server, early, {{"type", "join"}, {"name", "Ana"}, {"room", "names-room"}});
      open(server, ana, 1);
      say(server, ana, {{"type", "reserve_name"}, {"name", "Ana"}, {"key", "nonsense"}});
      requireEq(lastError(ana), std::string("name cannot be reserved"), "a reservation needs a valid code");
      say(server, ana, {{"type", "reserve_name"}, {"name", "Ana"}, {"key", anaCode}});
      require(ana.sawType("name_reserved"), "a name can be reserved without joining");

      open(server, dan, 2);
      say(server, dan, {{"type", "reserve_name"}, {"name", "ANA"}, {"key", danCode}});
      requireEq(lastError(dan), std::string("name reserved"), "somebody else cannot take it");
      say(server, dan, {{"type", "join"}, {"name", "a n a"}, {"room", "names-room"}, {"key", danCode}});
      require(!dan.sawType("welcome") && lastError(dan) == "name reserved", "nor play under it");
      say(server, dan, {{"type", "join"}, {"name", "Dan"}, {"room", "names-room"}, {"key", danCode}});
      require(dan.sawType("welcome"), "another name is accepted at once");
      say(server, ana, {{"type", "join"}, {"name", "Ana"}, {"room", "other-room"}, {"key", anaCode}});
      require(ana.sawType("welcome"), "the owner plays under the name");

      // Attempts are limited per address, whatever code they carry.
      CapturedClient greedy;
      open(server, greedy, 3);
      for (int i = 0; i < 25; ++i)
        say(server, greedy, {{"type", "reserve_name"}, {"name", "Squatter " + std::to_string(i)}, {"key", std::string(18, '0') + std::to_string(10 + i)}});
      requireEq(lastError(greedy), std::string("too many reserved names"), "one address cannot collect names");
      server.start();
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      server.stop();
    }
    arena::GameServer restarted(dir, {}, {}, limits);
    CapturedClient dan;
    open(restarted, dan, 2);
    say(restarted, dan, {{"type", "join"}, {"name", "Ana"}, {"key", danCode}});
    requireEq(lastError(dan), std::string("name reserved"), "reservations survive a restart");
    std::filesystem::remove_all(dir);
  }
}

void runChallengeTests()
{
  run("player codes identify their holder", playerCodesIdentifyTheirHolder);
  run("reserved names cover lookalikes", reservedNamesCoverLookalikes);
  run("score boards rank one attempt per player", scoreBoardsRankOneAttemptPerPlayer);
  run("daily challenges cover every court and mode", dailyChallengesCoverEveryCourtAndMode);
  run("everybody gets the same daily court", everybodyGetsTheSameDailyCourt);
  run("runs are ranked and can be challenged", runsAreRankedAndCanBeChallenged);
  run("leaving ends the attempt", leavingEndsTheAttempt);
  run("dropped runs can be resumed", droppedRunsCanBeResumed);
  run("reserved names are refused to others", reservedNamesAreRefusedToOthers);
}
