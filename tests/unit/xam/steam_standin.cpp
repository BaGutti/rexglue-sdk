/**
 * @file        tests/unit/xam/steam_standin.cpp
 * @brief       A stand-in for Valve's libsteam_api.so, for the tests of the Steam helper process
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root).
 *
 * The functions of the flat API that rexsteam uses, over a file two or more processes share: users
 * who are all friends, their lobbies, rich presence and messages. No Steam, no network; only the
 * tests use it, and no package has it. Its structures are written apart from the helper's
 * (steam_flat.h), by their byte offsets on Linux, so that a wrong layout there fails the tests.
 *
 * REX_STEAM_STANDIN_STATE names the file, REX_STEAM_STANDIN_USER is the user's number (0 to 3).
 * Without the file's name Steam "is not running". REX_STEAM_STANDIN_INCOMPLETE builds one that
 * lacks a function. RexStandinJoinGame is the tests': a click on "Join game" in Steam's friends
 * list.
 *
 * Steam slow or failing, for the tests: REX_STEAM_STANDIN_START_MS is how long the start takes,
 * REX_STEAM_STANDIN_LOBBY_MS how long a lobby's creation takes to be answered, and
 * REX_STEAM_STANDIN_LOBBY_FAILS how many creations of this user fail first (k_EResultTimeout).
 * RexStandinLobbiesAsked counts the creations asked for.
 */

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define STEAM_API extern "C" __attribute__((visibility("default")))

namespace {

constexpr int kUsers = 4;
constexpr int kKeys = 16;
constexpr int kEvents = 64;
constexpr int kMessages = 512;
constexpr uint64_t kFirstUser = 0x0110000100000501ull;
constexpr uint64_t kFirstLobby = 0x0186000000000001ull;

struct Pair {
  char key[32];
  char value[256];
};
struct Event {
  int id;
  int size;
  uint64_t call;
  uint64_t due;  // not handed out before this time, in ms; events stay in their order
  uint8_t data[264];
};
struct Message {
  uint64_t from;
  int channel;
  uint32_t size;
  uint8_t data[2048];
};
struct User {
  int process;
  uint64_t lobby;
  uint8_t accepted[kUsers];
  uint8_t asked[kUsers];
  Pair presence[kKeys];
  uint32_t event_read, event_write;
  Event events[kEvents];
  uint32_t message_count;
  Message messages[kMessages];
};
struct Lobby {
  uint64_t owner;
  Pair data[kKeys];
};
struct State {
  std::atomic<int> lock;
  uint64_t next_call;
  uint32_t lobby_count;
  uint32_t lobbies_asked;
  User users[kUsers];
  Lobby lobbies[64];
};

State* g_state = nullptr;
int g_self = 0;
Event g_event;
int g_lobby_ms = 0;
int g_lobby_fails = 0;
uint64_t g_due = 0;

uint64_t NowMs() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return uint64_t(now.tv_sec) * 1000 + uint64_t(now.tv_nsec) / 1000000;
}
int Number(const char* name) {
  const char* text = std::getenv(name);
  return text ? std::atoi(text) : 0;
}

struct Lock {
  Lock() {
    while (g_state->lock.exchange(1)) {
      sched_yield();
    }
  }
  ~Lock() { g_state->lock = 0; }
};

User& Self() {
  return g_state->users[g_self];
}
uint64_t IdOf(int user) {
  return kFirstUser + uint64_t(user);
}
int UserOf(uint64_t id) {
  return id >= kFirstUser && id < kFirstUser + kUsers ? int(id - kFirstUser) : -1;
}
bool Running(int user) {
  const int process = g_state->users[user].process;
  return process && kill(process, 0) == 0;
}
Lobby* LobbyOf(uint64_t id) {
  return id >= kFirstLobby && id < kFirstLobby + g_state->lobby_count
             ? &g_state->lobbies[id - kFirstLobby]
             : nullptr;
}
const char* Get(const Pair* pairs, const char* key) {
  for (int i = 0; i < kKeys; ++i) {
    if (!std::strcmp(pairs[i].key, key)) {
      return pairs[i].value;
    }
  }
  return "";
}
void Set(Pair* pairs, const char* key, const char* value) {
  for (int i = 0; i < kKeys; ++i) {
    if (!pairs[i].key[0] || !std::strcmp(pairs[i].key, key)) {
      std::snprintf(pairs[i].key, sizeof(pairs[i].key), "%s", key);
      std::snprintf(pairs[i].value, sizeof(pairs[i].value), "%s", value);
      return;
    }
  }
}

/** A callback's bytes, its fields put at their offsets. */
struct Bytes {
  uint8_t data[264] = {};
  template <typename T>
  Bytes& Put(size_t at, T value) {
    std::memcpy(data + at, &value, sizeof(value));
    return *this;
  }
};

void Post(int user, int id, const Bytes& bytes, int size, uint64_t call = 0) {
  User& u = g_state->users[user];
  Event& e = u.events[u.event_write++ % kEvents];
  e.id = id;
  e.size = size;
  e.call = call;
  e.due = g_due;
  std::memcpy(e.data, bytes.data, sizeof(e.data));
}

// LobbyEnter_t: the lobby at 0, permissions 8, locked 12, response 16; 20 bytes.
Bytes LobbyEntered(uint64_t lobby, bool ok) {
  return Bytes().Put(0, lobby).Put(16, uint32_t(ok ? 1 : 2));
}

// LobbyChatUpdate_t: lobby 0, changed 8, by 16, change 24; 28 bytes.
void TellMembers(uint64_t lobby, uint32_t change) {
  for (int i = 0; i < kUsers; ++i) {
    if (i != g_self && g_state->users[i].lobby == lobby) {
      Post(i, 506, Bytes().Put(0, lobby).Put(8, IdOf(g_self)).Put(16, IdOf(g_self)).Put(24, change),
           28);
    }
  }
}

void Leave() {
  const uint64_t lobby = Self().lobby;
  Self().lobby = 0;
  Lobby* l = LobbyOf(lobby);
  if (!l) {
    return;
  }
  if (l->owner == IdOf(g_self)) {
    l->owner = 0;
    for (int i = 0; i < kUsers && !l->owner; ++i) {
      if (g_state->users[i].lobby == lobby) {
        l->owner = IdOf(i);
      }
    }
  }
  TellMembers(lobby, 2);
}

// SteamNetworkingIdentity: type 0, size 4, the Steam ID 8; 136 bytes.
int UserOfIdentity(const uint8_t* identity) {
  int type = 0;
  uint64_t id = 0;
  std::memcpy(&type, identity, 4);
  std::memcpy(&id, identity + 8, 8);
  return type == 16 ? UserOf(id) : -1;
}

}  // namespace

namespace {

bool Map(const char* path) {
  const int file = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (file < 0) {
    return false;
  }
  void* memory = ftruncate(file, sizeof(State)) == 0
                     ? mmap(nullptr, sizeof(State), PROT_READ | PROT_WRITE, MAP_SHARED, file, 0)
                     : MAP_FAILED;
  close(file);
  if (memory == MAP_FAILED) {
    return false;
  }
  g_state = static_cast<State*>(memory);
  return true;
}

}  // namespace

STEAM_API int SteamAPI_InitFlat(char* error) {
  const char* path = std::getenv("REX_STEAM_STANDIN_STATE");
  const char* user = std::getenv("REX_STEAM_STANDIN_USER");
  const char* app = std::getenv("SteamAppId");
  if (!path || !user || !app || std::strcmp(app, "480")) {
    std::snprintf(error, 1024, "stand-in: not running");
    return 2;
  }
  if (!Map(path)) {
    std::snprintf(error, 1024, "stand-in: no state file");
    return 1;
  }
  g_self = std::atoi(user) % kUsers;
  g_lobby_ms = Number("REX_STEAM_STANDIN_LOBBY_MS");
  g_lobby_fails = Number("REX_STEAM_STANDIN_LOBBY_FAILS");
  if (const int start_ms = Number("REX_STEAM_STANDIN_START_MS")) {
    usleep(useconds_t(start_ms) * 1000);
  }
  Lock lock;
  std::memset(static_cast<void*>(&Self()), 0, sizeof(User));
  Self().process = getpid();
  return 0;
}
// GameLobbyJoinRequested_t: lobby 0, friend 8; 16 bytes. GameRichPresenceJoinRequested_t: friend 0,
// the connect text 8; 264 bytes.
STEAM_API bool RexStandinJoinGame(const char* path, int user, uint64_t lobby, bool by_presence) {
  if (!Map(path)) {
    return false;
  }
  {
    Lock lock;
    Bytes bytes;
    if (by_presence) {
      std::snprintf(reinterpret_cast<char*>(bytes.data) + 8, 256, "+connect_lobby %llu",
                    static_cast<unsigned long long>(lobby));
      Post(user, 337, bytes, 264);
    } else {
      Post(user, 333, bytes.Put(0, lobby).Put(8, kFirstUser), 16);
    }
  }
  munmap(static_cast<void*>(g_state), sizeof(State));
  g_state = nullptr;
  return true;
}
STEAM_API void SteamAPI_Shutdown() {
  Lock lock;
  Leave();
  Self().process = 0;
}
STEAM_API int RexStandinLobbiesAsked(const char* path) {
  if (!Map(path)) {
    return -1;
  }
  const int asked = int(g_state->lobbies_asked);
  munmap(static_cast<void*>(g_state), sizeof(State));
  g_state = nullptr;
  return asked;
}
STEAM_API int SteamAPI_GetHSteamPipe() {
  return 1;
}

#define REX_INTERFACE(name) \
  STEAM_API void* name() {  \
    return &g_self;         \
  }
REX_INTERFACE(SteamAPI_SteamUser_v023)
REX_INTERFACE(SteamAPI_SteamFriends_v018)
REX_INTERFACE(SteamAPI_SteamUtils_v010)
REX_INTERFACE(SteamAPI_SteamMatchmaking_v009)
REX_INTERFACE(SteamAPI_SteamNetworkingMessages_SteamAPI_v002)
REX_INTERFACE(SteamAPI_SteamNetworkingUtils_SteamAPI_v004)

STEAM_API void SteamAPI_ManualDispatch_Init() {}
STEAM_API void SteamAPI_ManualDispatch_RunFrame(int) {}
// CallbackMsg_t: user 0, id 4, data 8, size 16; 20 bytes.
STEAM_API bool SteamAPI_ManualDispatch_GetNextCallback(int, uint8_t* message) {
  Lock lock;
  User& self = Self();
  if (self.event_read == self.event_write || self.events[self.event_read % kEvents].due > NowMs()) {
    return false;
  }
  g_event = self.events[self.event_read++ % kEvents];
  static uint8_t data[264];
  int id = g_event.id, size = g_event.size;
  std::memcpy(data, g_event.data, sizeof(data));
  if (g_event.call) {
    // SteamAPICallCompleted_t: call 0, id 8, size 12; 16 bytes.
    std::memcpy(data, &g_event.call, 8);
    std::memcpy(data + 8, &id, 4);
    std::memcpy(data + 12, &size, 4);
    id = 703;
    size = 16;
  }
  const int user = 1;
  const uint8_t* at = data;
  std::memcpy(message, &user, 4);
  std::memcpy(message + 4, &id, 4);
  std::memcpy(message + 8, &at, 8);
  std::memcpy(message + 16, &size, 4);
  return true;
}
STEAM_API void SteamAPI_ManualDispatch_FreeLastCallback(int) {}
STEAM_API bool SteamAPI_ManualDispatch_GetAPICallResult(int, uint64_t call, void* out, int size,
                                                        int id, bool* failed) {
  if (call != g_event.call || id != g_event.id || size != g_event.size) {
    return false;
  }
  std::memcpy(out, g_event.data, size_t(size));
  *failed = false;
  return true;
}

STEAM_API uint64_t SteamAPI_ISteamUser_GetSteamID(void*) {
  return IdOf(g_self);
}
STEAM_API bool SteamAPI_ISteamUser_BLoggedOn(void*) {
  return true;
}
STEAM_API uint32_t SteamAPI_ISteamUtils_GetAppID(void*) {
  return 480;
}

STEAM_API const char* SteamAPI_ISteamFriends_GetFriendPersonaName(void*, uint64_t id) {
  static char name[32];
  std::snprintf(name, sizeof(name), "persona%d", UserOf(id));
  return name;
}
STEAM_API const char* SteamAPI_ISteamFriends_GetPersonaName(void* self) {
  return SteamAPI_ISteamFriends_GetFriendPersonaName(self, IdOf(g_self));
}
STEAM_API int SteamAPI_ISteamFriends_GetFriendCount(void*, int) {
  return kUsers - 1;
}
STEAM_API uint64_t SteamAPI_ISteamFriends_GetFriendByIndex(void*, int index, int) {
  return IdOf(index < g_self ? index : index + 1);
}
STEAM_API int SteamAPI_ISteamFriends_GetFriendRelationship(void*, uint64_t id) {
  return UserOf(id) >= 0 && UserOf(id) != g_self ? 3 : 0;
}
// FriendGameInfo_t: game 0, address 8, ports 12 and 14, lobby 16; 24 bytes.
STEAM_API bool SteamAPI_ISteamFriends_GetFriendGamePlayed(void*, uint64_t id, uint8_t* info) {
  Lock lock;
  const int user = UserOf(id);
  if (user < 0 || !Running(user)) {
    return false;
  }
  const uint64_t game = 480;
  std::memset(info, 0, 24);
  std::memcpy(info, &game, 8);
  std::memcpy(info + 16, &g_state->users[user].lobby, 8);
  return true;
}
STEAM_API const char* SteamAPI_ISteamFriends_GetFriendRichPresence(void*, uint64_t id,
                                                                   const char* key) {
  static char value[256];
  Lock lock;
  const int user = UserOf(id);
  std::snprintf(value, sizeof(value), "%s",
                user < 0 ? "" : Get(g_state->users[user].presence, key));
  return value;
}
STEAM_API void SteamAPI_ISteamFriends_RequestFriendRichPresence(void*, uint64_t) {}
STEAM_API bool SteamAPI_ISteamFriends_SetRichPresence(void*, const char* key, const char* value) {
  Lock lock;
  Set(Self().presence, key, value);
  for (int i = 0; i < kUsers; ++i) {
    if (i != g_self) {
      // FriendRichPresenceUpdate_t: friend 0, app 8; 12 bytes.
      Post(i, 336, Bytes().Put(0, IdOf(g_self)).Put(8, uint32_t(480)), 12);
    }
  }
  return true;
}
STEAM_API void SteamAPI_ISteamFriends_ClearRichPresence(void*) {
  Lock lock;
  std::memset(Self().presence, 0, sizeof(Self().presence));
}

STEAM_API uint64_t SteamAPI_ISteamMatchmaking_CreateLobby(void*, int, int) {
  Lock lock;
  ++g_state->lobbies_asked;
  const uint64_t call = ++g_state->next_call;
  // The answer comes when Steam has made the lobby, or has given up.
  g_due = g_lobby_ms ? NowMs() + uint64_t(g_lobby_ms) : 0;
  if (g_lobby_fails > 0) {
    --g_lobby_fails;
    // LobbyCreated_t with k_EResultTimeout and no lobby.
    Post(g_self, 513, Bytes().Put(0, 16).Put(4, uint64_t(0)), 12, call);
    g_due = 0;
    return call;
  }
  const uint32_t index = g_state->lobby_count++ % 64;
  const uint64_t lobby = kFirstLobby + index;
  std::memset(static_cast<void*>(&g_state->lobbies[index]), 0, sizeof(Lobby));
  g_state->lobbies[index].owner = IdOf(g_self);
  Self().lobby = lobby;
  // LobbyCreated_t: result 0, lobby 4; 12 bytes. Then the same lobby entered, told to all.
  Post(g_self, 513, Bytes().Put(0, 1).Put(4, lobby), 12, call);
  Post(g_self, 504, LobbyEntered(lobby, true), 20);
  g_due = 0;
  return call;
}
STEAM_API uint64_t SteamAPI_ISteamMatchmaking_JoinLobby(void*, uint64_t lobby) {
  Lock lock;
  const uint64_t call = ++g_state->next_call;
  Lobby* l = LobbyOf(lobby);
  const bool ok = l && l->owner;
  if (ok) {
    Self().lobby = lobby;
    TellMembers(lobby, 1);
  }
  Post(g_self, 504, LobbyEntered(lobby, ok), 20, call);
  return call;
}
STEAM_API void SteamAPI_ISteamMatchmaking_LeaveLobby(void*, uint64_t lobby) {
  Lock lock;
  if (Self().lobby == lobby) {
    Leave();
  }
}
STEAM_API int SteamAPI_ISteamMatchmaking_GetNumLobbyMembers(void*, uint64_t lobby) {
  Lock lock;
  int count = 0;
  for (const User& user : g_state->users) {
    count += user.lobby == lobby;
  }
  return count;
}
STEAM_API uint64_t SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex(void*, uint64_t lobby,
                                                                    int index) {
  Lock lock;
  for (int i = 0; i < kUsers; ++i) {
    if (g_state->users[i].lobby == lobby && index-- == 0) {
      return IdOf(i);
    }
  }
  return 0;
}
STEAM_API const char* SteamAPI_ISteamMatchmaking_GetLobbyData(void*, uint64_t lobby,
                                                              const char* key) {
  static char value[256];
  Lock lock;
  const Lobby* l = LobbyOf(lobby);
  std::snprintf(value, sizeof(value), "%s", l ? Get(l->data, key) : "");
  return value;
}
STEAM_API bool SteamAPI_ISteamMatchmaking_SetLobbyData(void*, uint64_t lobby, const char* key,
                                                       const char* value) {
  Lock lock;
  Lobby* l = LobbyOf(lobby);
  if (!l || l->owner != IdOf(g_self)) {
    return false;
  }
  Set(l->data, key, value);
  for (int i = 0; i < kUsers; ++i) {
    if (g_state->users[i].lobby == lobby) {
      // LobbyDataUpdate_t: lobby 0, member 8, success 16; 20 bytes.
      Post(i, 505, Bytes().Put(0, lobby).Put(8, lobby).Put(16, uint8_t(1)), 20);
    }
  }
  return true;
}
STEAM_API uint64_t SteamAPI_ISteamMatchmaking_GetLobbyOwner(void*, uint64_t lobby) {
  Lock lock;
  const Lobby* l = LobbyOf(lobby);
  return l ? l->owner : 0;
}

STEAM_API int SteamAPI_ISteamNetworkingMessages_SendMessageToUser(void*, const uint8_t* identity,
                                                                  const void* data, uint32_t size,
                                                                  int, int channel) {
  Lock lock;
  const int to = UserOfIdentity(identity);
  if (to < 0 || size > sizeof(Message::data)) {
    return 2;
  }
  if (!Running(to)) {
    return 1;  // As Steam: taken, and lost later.
  }
  User& user = g_state->users[to];
  Self().accepted[to] = 1;
  if (user.message_count == kMessages) {
    return 25;  // k_EResultLimitExceeded
  }
  Message& m = user.messages[user.message_count++];
  m.from = IdOf(g_self);
  m.channel = channel;
  m.size = size;
  std::memcpy(m.data, data, size);
  if (!user.accepted[g_self] && !user.asked[g_self]) {
    user.asked[g_self] = 1;
    // SteamNetworkingMessagesSessionRequest_t: the identity; 136 bytes.
    Post(to, 1251, Bytes().Put(0, 16).Put(4, 8).Put(8, IdOf(g_self)), 136);
  }
  return 1;
}
// SteamNetworkingMessage_t: data 0, size 8, connection 12, the sender's identity 16; 216 bytes.
STEAM_API int SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel(void*, int channel,
                                                                         uint8_t** out, int most) {
  Lock lock;
  User& self = Self();
  int count = 0;
  uint32_t kept = 0;
  for (uint32_t i = 0; i < self.message_count; ++i) {
    const Message& m = self.messages[i];
    if (count == most || m.channel != channel || !self.accepted[UserOf(m.from)]) {
      if (kept != i) {
        self.messages[kept] = m;
      }
      ++kept;
      continue;
    }
    auto* message = static_cast<uint8_t*>(std::calloc(1, 216 + sizeof(m.data)));
    const uint8_t* data = message + 216;
    const int type = 16, id_size = 8;
    std::memcpy(message + 216, m.data, m.size);
    std::memcpy(message, &data, 8);
    std::memcpy(message + 8, &m.size, 4);
    std::memcpy(message + 16, &type, 4);
    std::memcpy(message + 20, &id_size, 4);
    std::memcpy(message + 24, &m.from, 8);
    out[count++] = message;
  }
  self.message_count = kept;
  return count;
}
STEAM_API bool SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser(void*,
                                                                       const uint8_t* identity) {
  Lock lock;
  const int user = UserOfIdentity(identity);
  if (user < 0) {
    return false;
  }
  Self().accepted[user] = 1;
  return true;
}
STEAM_API void SteamAPI_SteamNetworkingMessage_t_Release(void* message) {
  std::free(message);
}
#if !defined(REX_STEAM_STANDIN_INCOMPLETE)
STEAM_API void SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess(void*) {}
#endif
STEAM_API bool SteamAPI_ISteamNetworkingUtils_SetConfigValue(void*, int, int, intptr_t, int,
                                                             const void*) {
  return true;
}
