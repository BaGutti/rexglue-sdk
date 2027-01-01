/**
 * @file        tests/unit/xam/steam_helper_test.cpp
 * @brief       Online play through Steam: the helper process itself, started as a title starts it,
 *              on a stand-in for Valve's library (steam_standin.cpp)
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root).
 *
 * Never Steam itself. The folders are the build's: rexsteam with the stand-in, with one that lacks
 * a function, and alone.
 */

#include "rex_test.h"

#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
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
    std::string name = (std::filesystem::temp_directory_path() / "rex_steam_XXXXXX").string();
    const int file = mkstemp(name.data());
    REQUIRE(file >= 0);
    close(file);
    path = name;
    setenv("REX_STEAM_STANDIN_STATE", name.c_str(), 1);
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

/** The process number of a title's helper, by its port on the command line; 0 when there is none.
 */
pid_t HelperOf(const Title& title) {
  const std::string wanted = "--port" + std::string(1, '\0') + std::to_string(title.port) +
                             std::string(1, '\0') + "--token";
  std::error_code error;
  for (const auto& entry : std::filesystem::directory_iterator("/proc", error)) {
    const pid_t pid = pid_t(std::atoi(entry.path().filename().c_str()));
    std::ifstream file(entry.path() / "cmdline", std::ios::binary);
    const std::string line((std::istreambuf_iterator<char>(file)), {});
    if (pid > 0 && line.find(wanted) != std::string::npos) {
      return pid;
    }
  }
  return 0;
}

/** A line of a process's /proc status, after its name. */
std::string StatusOf(pid_t pid, const std::string& name) {
  std::ifstream file("/proc/" + std::to_string(pid) + "/status");
  for (std::string line; std::getline(file, line);) {
    if (line.rfind(name + ":", 0) == 0) {
      return line.substr(line.find_first_not_of(" \t", name.size() + 1));
    }
  }
  return {};
}

/** This process's children, one line a thread; other tests may have left some. */
std::string Children() {
  std::string all;
  for (const auto& entry : std::filesystem::directory_iterator("/proc/self/task")) {
    std::ifstream file(entry.path() / "children");
    all.append(std::istreambuf_iterator<char>(file), {});
  }
  return all;
}

/** A setting of the stand-in's, for the helpers started while it lives. */
struct Setting {
  Setting(const char* name, int value) : name(name) {
    setenv(name, std::to_string(value).c_str(), 1);
  }
  ~Setting() { unsetenv(name); }
  const char* name;
};

/** How many lobbies the stand-in was asked to create. */
int LobbiesAsked(const Steam& steam) {
  void* library = dlopen(REX_TEST_STEAM_STANDIN "/libsteam_api.so", RTLD_NOW | RTLD_LOCAL);
  REQUIRE(library);
  const auto asked =
      reinterpret_cast<int (*)(const char*)>(dlsym(library, "RexStandinLobbiesAsked"));
  REQUIRE(asked);
  const int count = asked(steam.path.c_str());
  dlclose(library);
  return count;
}

/** Two players, each with a lobby of its own. */
struct Pair {
  Pair() {
    REQUIRE(host.Start(REX_TEST_STEAM_STANDIN, 0));
    REQUIRE(guest.Start(REX_TEST_STEAM_STANDIN, 1));
    REQUIRE(host.Until([&] { return host.announced > 0; }));
    REQUIRE(guest.Until([&] { return guest.announced > 0; }));
    host.Hello(0x0009000000000501ull, "host");
    guest.Hello(0x0009000000000502ull, "guest");
    REQUIRE(host.Until([&] { return host.lobby != 0; }));
    REQUIRE(guest.Until([&] { return guest.lobby != 0; }));
  }
  Steam steam;
  Title host, guest;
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
  const std::string before = Children();
  std::string error;
  CHECK_FALSE(LaunchSteamHelper("/nonexistent", 3074, kToken, &error));
  CHECK(error == "No such file or directory");
  // Nothing of the attempt is left for the title to wait for.
  CHECK(Children() == before);
}

REX_TEST_CASE("Steam helper: a library that does not load gives the loader's reason",
              "[xam][online]") {
  std::string folder = (std::filesystem::temp_directory_path() / "rex_steam_bad_XXXXXX").string();
  REQUIRE(mkdtemp(folder.data()));
  const std::filesystem::path path = folder;
  std::filesystem::copy(std::filesystem::path(REX_TEST_STEAM_EMPTY) / "rexsteam", path);
  std::ofstream(path / "libsteam_api.so") << "not a library";
  {
    Title title;
    REQUIRE(title.Start(folder.c_str(), 0));
    REQUIRE(title.Until([&] { return title.announced > 0; }));
    title.Hello(0x0009000000000501ull, "one");
    REQUIRE(title.Until([&] { return title.status != 0; }));
    CHECK(title.status == int(Status::kFailed));
    CHECK(title.reason.find("libsteam_api.so: ") != std::string::npos);
    CHECK(title.reason.find("next to rexsteam") == std::string::npos);
  }
  std::filesystem::remove_all(path);
}

REX_TEST_CASE("Steam helper: a library without a function names it", "[xam][online]") {
  Title title;
  REQUIRE(title.Start(REX_TEST_STEAM_INCOMPLETE, 0));
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  REQUIRE(title.Until([&] { return title.status != 0; }));
  CHECK(title.status == int(Status::kFailed));
  CHECK(title.reason ==
        "libsteam_api.so has no SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess");
}

REX_TEST_CASE("Steam helper: it keeps nothing of the thread that started it", "[xam][online]") {
  Title title;
  const int file = open("/dev/zero", O_RDONLY);  // Not closed by exec, as a library's may be.
  REQUIRE(file >= 0);
  cpu_set_t before, one;
  REQUIRE(sched_getaffinity(0, sizeof(before), &before) == 0);
  CPU_ZERO(&one);
  for (int core = 0; core < CPU_SETSIZE && !CPU_COUNT(&one); ++core) {
    if (CPU_ISSET(core, &before)) {
      CPU_SET(core, &one);
    }
  }
  const auto old = signal(SIGTERM, SIG_IGN);
  bool started = false;
  // The title's other threads are pinned, not its main one.
  std::thread([&] {
    sched_setaffinity(0, sizeof(one), &one);
    started = title.Start(REX_TEST_STEAM_EMPTY, 0);
  }).join();
  signal(SIGTERM, old);
  close(file);
  REQUIRE(started);
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  const pid_t helper = HelperOf(title);
  REQUIRE(helper > 0);
  CHECK(StatusOf(helper, "Cpus_allowed_list") == StatusOf(getpid(), "Cpus_allowed_list"));
  CHECK(std::strtoull(StatusOf(helper, "SigIgn").c_str(), nullptr, 16) == 0);
  CHECK(sched_getscheduler(helper) == SCHED_OTHER);
  for (const auto& entry :
       std::filesystem::directory_iterator("/proc/" + std::to_string(helper) + "/fd")) {
    CHECK(std::filesystem::read_symlink(entry).string() != "/dev/zero");
  }
  CHECK(waitpid(helper, nullptr, WNOHANG) == -1);
}

REX_TEST_CASE("Steam helper: it ends with a title that is killed, out of its lobby",
              "[xam][online]") {
  Steam steam;
  Title title, other;
  const pid_t child = fork();
  if (child == 0) {
    std::string error;
    setenv("REX_STEAM_STANDIN_USER", "0", 1);
    LaunchSteamHelper(REX_TEST_STEAM_STANDIN, title.port, kToken, &error);
    pause();
    _exit(0);
  }
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  REQUIRE(title.Until([&] { return title.lobby != 0; }));
  REQUIRE(other.Start(REX_TEST_STEAM_STANDIN, 1));
  REQUIRE(other.Until([&] { return other.announced > 0; }));
  other.Hello(0x0009000000000502ull, "two");
  REQUIRE(other.Until([&] { return other.friends.size() == 1; }, 8000));
  const pid_t helper = HelperOf(title);
  REQUIRE(helper > 0);

  // Killed and, for now, not waited for: a zombie has ended too.
  kill(child, SIGKILL);
  CHECK(other.Until([&] { return kill(helper, 0) != 0; }, 3000));
  CHECK(other.Until([&] { return other.friends.empty(); }, 20000));
  int result = 0;
  waitpid(child, &result, 0);
}

REX_TEST_CASE("Steam helper: \"Join game\" in Steam takes the player to the friend's lobby",
              "[xam][online]") {
  const bool by_presence = GENERATE(false, true);
  Pair two;
  void* library = dlopen(REX_TEST_STEAM_STANDIN "/libsteam_api.so", RTLD_NOW | RTLD_LOCAL);
  REQUIRE(library);
  const auto join = reinterpret_cast<bool (*)(const char*, int, uint64_t, bool)>(
      dlsym(library, "RexStandinJoinGame"));
  REQUIRE(join);
  REQUIRE(join(two.steam.path.c_str(), 1, two.host.lobby, by_presence));
  CHECK(two.guest.Until([&] { return two.guest.lobby == two.host.lobby; }));
  CHECK(two.guest.owner == two.host.self);
  dlclose(library);
}

REX_TEST_CASE("Steam helper: a Steam that is slow to start is waited for", "[xam][online]") {
  Steam steam;
  Setting slow("REX_STEAM_STANDIN_START_MS", 1500);
  Title title;
  REQUIRE(title.Start(REX_TEST_STEAM_STANDIN, 0));
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  // Nothing is said while Steam starts: neither ready nor failed.
  title.Until([] { return false; }, 1000);
  CHECK(title.status == 0);
  REQUIRE(title.Until([&] { return title.status != 0; }));
  CHECK(title.status == int(Status::kReady));
  CHECK(title.self == kSteamUser);
  REQUIRE(title.Until([&] { return title.lobby != 0; }));
  CHECK(title.owner == title.self);
}

REX_TEST_CASE("Steam helper: a Steam that never answers does not keep it after the title",
              "[xam][online]") {
  Steam steam;
  Setting never("REX_STEAM_STANDIN_START_MS", 60000);
  Title title;
  const pid_t child = fork();
  if (child == 0) {
    std::string error;
    setenv("REX_STEAM_STANDIN_USER", "0", 1);
    LaunchSteamHelper(REX_TEST_STEAM_STANDIN, title.port, kToken, &error);
    pause();
    _exit(0);
  }
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  const pid_t helper = HelperOf(title);
  REQUIRE(helper > 0);
  title.Until([] { return false; }, 500);
  kill(child, SIGKILL);
  CHECK(title.Until([&] { return kill(helper, 0) != 0; }, 6000));
  int result = 0;
  waitpid(child, &result, 0);
}

REX_TEST_CASE("Steam helper: a lobby that Steam is slow to make is asked for once",
              "[xam][online]") {
  Steam steam;
  Setting slow("REX_STEAM_STANDIN_LOBBY_MS", 1500);
  Title title;
  REQUIRE(title.Start(REX_TEST_STEAM_STANDIN, 0));
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  REQUIRE(title.Until([&] { return title.status != 0; }));
  REQUIRE(title.status == int(Status::kReady));
  // Ready, and no lobby yet: the title is not told of one that does not exist.
  title.Until([] { return false; }, 1000);
  CHECK(title.lobby == 0);
  REQUIRE(title.Until([&] { return title.lobby != 0; }));
  CHECK(title.owner == title.self);
  CHECK(LobbiesAsked(steam) == 1);
}

REX_TEST_CASE("Steam helper: a first lobby that fails is tried again", "[xam][online][slow]") {
  Steam steam;
  Setting fails("REX_STEAM_STANDIN_LOBBY_FAILS", 1);
  Title title;
  REQUIRE(title.Start(REX_TEST_STEAM_STANDIN, 0));
  REQUIRE(title.Until([&] { return title.announced > 0; }));
  title.Hello(0x0009000000000501ull, "one");
  REQUIRE(title.Until([&] { return title.status != 0; }));
  // Steam itself is ready; only the lobby failed.
  CHECK(title.status == int(Status::kReady));
  title.Until([] { return false; }, 2000);
  CHECK(title.lobby == 0);
  CHECK(LobbiesAsked(steam) == 1);
  // The helper waits 10 s before the next try.
  REQUIRE(title.Until([&] { return title.lobby != 0; }, 13000));
  CHECK(title.owner == title.self);
  CHECK(LobbiesAsked(steam) == 2);
}

REX_TEST_CASE("Steam helper: a lobby that is gone leaves the player in one of their own",
              "[xam][online]") {
  Pair two;
  const uint64_t before = two.guest.lobby;
  Writer join(Message::kJoinLobby);
  join.U64(0x0186000000000030ull);
  two.guest.Send(join);
  REQUIRE(two.guest.Until([&] { return two.guest.lobby != before; }));
  CHECK(two.guest.owner == two.guest.self);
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
