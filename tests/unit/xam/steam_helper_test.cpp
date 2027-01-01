/**
 * @file        tests/unit/xam/steam_helper_test.cpp
 * @brief       Online play through Steam: the helper process itself, started as a title starts it,
 *              on a stand-in for Valve's library (steam_standin.cpp)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root).
 *
 * Never Steam itself. The folders are the build's: one with rexsteam and the stand-in, one with
 * rexsteam alone.
 */

#include "rex_test.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "xam/online/steam_launch.h"
#include "xam/online/steam_link.h"

using namespace rex::xam::online;
using namespace rex::xam::online::steam_link;

namespace {

constexpr uint64_t kToken = 0x1122334455667788ull;
constexpr uint64_t kSteamUser = 0x0110000100000501ull;
constexpr uint32_t kTitle = 0x41560830;

struct Friend {
  uint64_t steam_id = 0, xuid = 0, lobby = 0;
  std::string name, persona;
};

// The stand-in's state file, one for each test.
struct Steam {
  Steam() {
    char name[] = "/tmp/rex_steam_XXXXXX";
    const int file = mkstemp(name);
    REQUIRE(file >= 0);
    close(file);
    path = name;
    setenv("REX_STEAM_STANDIN_STATE", name, 1);
  }
  ~Steam() {
    unsetenv("REX_STEAM_STANDIN_STATE");
    std::error_code error;
    std::filesystem::remove(path, error);
  }
  std::string path;
};

// A title as its helper sees it: a socket on the loopback.
struct Title {
  Title() {
    socket = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    REQUIRE(socket >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    socklen_t size = sizeof(address);
    getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size);
    port = ntohs(address.sin_port);
  }
  ~Title() {
    Send(Writer(Message::kBye));
    close(socket);
  }

  bool Start(const char* folder, int user) {
    setenv("REX_STEAM_STANDIN_USER", std::to_string(user).c_str(), 1);
    return LaunchSteamHelper(folder, port, kToken, &error);
  }
  void Hello(uint64_t xuid, const std::string& name) {
    Writer w(Message::kHello);
    w.U32(kVersion);
    w.U64(kToken);
    w.U32(kTitle);
    w.U32(2);
    w.U64(xuid);
    w.Str(name);
    Send(w);
  }
  void Send(const Writer& w) {
    if (helper.sin_port) {
      sendto(socket, w.out.data(), w.out.size(), 0, reinterpret_cast<sockaddr*>(&helper),
             sizeof(helper));
    }
  }

  // Reads the helper's messages for up to a time, until a condition holds.
  bool Until(const std::function<bool()>& condition, int timeout_ms = 5000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!condition()) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            end - std::chrono::steady_clock::now())
                            .count();
      if (left <= 0) {
        return false;
      }
      pollfd readable{socket, POLLIN, 0};
      if (poll(&readable, 1, int(left < 20 ? left : 20)) > 0) {
        ReadOne();
      }
    }
    return true;
  }
  void ReadOne() {
    uint8_t data[4096];
    sockaddr_in from{};
    socklen_t from_size = sizeof(from);
    const ssize_t size =
        recvfrom(socket, data, sizeof(data), 0, reinterpret_cast<sockaddr*>(&from), &from_size);
    if (size <= 0) {
      return;
    }
    Reader r{data, size_t(size)};
    const auto type = Message(Reader::TypeOf(data, size_t(size)));
    if (r.U64() != kToken) {
      return;
    }
    helper = from;
    size_t n = 0;
    switch (type) {
      case Message::kAnnounce:
        ++announced;
        break;
      case Message::kStatus:
        status = int(r.U8());
        self = r.U64();
        persona = r.Str();
        reason = r.Str();
        break;
      case Message::kLobby:
        lobby = r.U64();
        owner = r.U64();
        break;
      case Message::kFriends: {
        friends.clear();
        const int count = r.U16();
        for (int i = 0; i < count && r.ok; ++i) {
          Friend f;
          f.steam_id = r.U64();
          f.xuid = r.U64();
          f.name = r.Str();
          f.persona = r.Str();
          f.lobby = r.U64();
          friends.push_back(f);
        }
        break;
      }
      case Message::kInvited: {
        invited_by = r.U64();
        invited_to = r.U64();
        const uint8_t* rest = r.Rest(&n);
        invite.assign(rest, rest + n);
        break;
      }
      case Message::kReceive: {
        const uint64_t sender = r.U64();
        const uint8_t* rest = r.Rest(&n);
        frames[sender].emplace_back(rest, rest + n);
        break;
      }
      default:
        break;
    }
  }

  int socket = -1;
  uint16_t port = 0;
  sockaddr_in helper{};
  std::string error;
  int announced = 0, status = 0;
  uint64_t self = 0, lobby = 0, owner = 0, invited_by = 0, invited_to = 0;
  std::string persona, reason;
  std::vector<Friend> friends;
  std::vector<uint8_t> invite;
  std::map<uint64_t, std::vector<std::vector<uint8_t>>> frames;
};

}  // namespace

REX_TEST_CASE("Steam helper: without Valve's library it says so", "[xam][online]") {
  Title title;
  REQUIRE(title.Start(REX_TEST_STEAM_EMPTY, 0));
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  REQUIRE(title.Until([&] { return title.status != 0; }));
  CHECK(title.status == int(Status::kFailed));
  CHECK(title.reason == "no libsteam_api.so next to rexsteam");
}

REX_TEST_CASE("Steam helper: without Steam running it gives Steam's reason", "[xam][online]") {
  Title title;
  unsetenv("REX_STEAM_STANDIN_STATE");
  REQUIRE(title.Start(REX_TEST_STEAM_STANDIN, 0));
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  REQUIRE(title.Until([&] { return title.status != 0; }));
  CHECK(title.status == int(Status::kFailed));
  CHECK(title.reason == "Steam: stand-in: not running");
}

REX_TEST_CASE("Steam helper: a folder without it is an error at the start", "[xam][online]") {
  std::string error;
  CHECK_FALSE(LaunchSteamHelper("/nonexistent", 3074, kToken, &error));
  CHECK(error == "No such file or directory");
  // Nothing of the attempt is left for the title to wait for.
  CHECK(waitpid(-1, nullptr, WNOHANG) == -1);
}

REX_TEST_CASE("Steam helper: it ends with its title", "[xam][online]") {
  Title title;
  const pid_t child = fork();
  if (child == 0) {
    std::string error;
    const bool started = LaunchSteamHelper(REX_TEST_STEAM_EMPTY, title.port, kToken, &error);
    usleep(300000);
    _exit(started ? 0 : 1);
  }
  int result = 0;
  REQUIRE(waitpid(child, &result, 0) == child);
  REQUIRE(result == 0);
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  // It looks every half second and announces itself every second.
  title.Until([] { return false; }, 1000);
  const int before = title.announced;
  title.Until([] { return false; }, 1500);
  CHECK(title.announced == before);
}

REX_TEST_CASE("Steam helper: two players meet by an invite and exchange frames", "[xam][online]") {
  Steam steam;
  Title host, guest;
  REQUIRE(host.Start(REX_TEST_STEAM_STANDIN, 0));
  REQUIRE(guest.Start(REX_TEST_STEAM_STANDIN, 1));
  REQUIRE(host.Until([&] { return host.announced > 0; }));
  REQUIRE(guest.Until([&] { return guest.announced > 0; }));
  host.Hello(0x0009000000000501ull, "host");
  guest.Hello(0x0009000000000502ull, "guest");

  REQUIRE(host.Until([&] { return host.status != 0; }));
  REQUIRE(guest.Until([&] { return guest.status != 0; }));
  REQUIRE(host.status == int(Status::kReady));
  CHECK(host.self == kSteamUser);
  CHECK(host.persona == "persona0");
  CHECK(guest.self == kSteamUser + 1);

  // Each has a lobby of its own.
  REQUIRE(host.Until([&] { return host.lobby != 0; }));
  REQUIRE(guest.Until([&] { return guest.lobby != 0; }));
  CHECK(host.owner == host.self);
  CHECK(guest.owner == guest.self);
  CHECK(host.lobby != guest.lobby);

  REQUIRE(host.Until([&] { return host.friends.size() == 1 && host.friends[0].lobby; }, 8000));
  CHECK(host.friends[0].steam_id == guest.self);
  CHECK(host.friends[0].xuid == 0x0009000000000502ull);
  CHECK(host.friends[0].name == "guest");
  CHECK(host.friends[0].persona == "persona1");
  CHECK(host.friends[0].lobby == guest.lobby);

  const std::vector<uint8_t> party = {1, 2, 3, 4, 5};
  Writer invite(Message::kInvite);
  invite.U64(guest.self);
  invite.Bytes(party.data(), party.size());
  host.Send(invite);
  REQUIRE(guest.Until([&] { return guest.invited_to != 0; }));
  CHECK(guest.invited_by == host.self);
  CHECK(guest.invited_to == host.lobby);
  CHECK(guest.invite == party);

  Writer join(Message::kJoinLobby);
  join.U64(guest.invited_to);
  guest.Send(join);
  REQUIRE(guest.Until([&] { return guest.lobby == host.lobby; }));
  CHECK(guest.owner == host.self);

  // Frames both ways, the longest the network sends among them.
  const std::vector<uint8_t> small = {0xAA}, large(1400, 0x5C);
  for (auto [from, to] : {std::pair(&host, &guest), std::pair(&guest, &host)}) {
    for (const auto* frame : {&small, &large}) {
      Writer w(Message::kSend);
      w.U64(to->self);
      w.Bytes(frame->data(), frame->size());
      from->Send(w);
    }
    REQUIRE(to->Until([&] { return to->frames[from->self].size() == 2; }));
    CHECK(to->frames[from->self][0] == small);
    CHECK(to->frames[from->self][1] == large);
  }

  // The host leaves: the lobby is the guest's now.
  host.Send(Writer(Message::kBye));
  REQUIRE(guest.Until([&] { return guest.owner == guest.self; }));
}
