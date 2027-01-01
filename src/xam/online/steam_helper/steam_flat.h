/**
 * @file        xam/online/steam_helper/steam_flat.h
 * @brief       The few Steamworks flat API declarations the Steam helper uses
 *
 * @license     BSD 3-Clause License, as the rest of the SDK (LICENSE in the project root). Added on
 *              the recomp branch of ElGuslml/rexglue-sdk (RECOMP.md, change 93).
 *
 * Written from Valve's public steam_api_flat.h (SDK 1.6x) so that the SDK builds without the
 * Steamworks SDK: the functions are resolved one by one from steam_api64.dll (libsteam_api.so on
 * Linux) at run time, and the structures below are the callbacks'. Valve packs them to 8 bytes on
 * Windows (VALVE_CALLBACK_PACK_LARGE) and to 4 on Linux and macOS (VALVE_CALLBACK_PACK_SMALL), so
 * several have another size there; the sizes of both are checked.
 */

#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::xam::online::steam_flat {

using HSteamPipe = int32_t;
using HSteamUser = int32_t;
using SteamAPICall = uint64_t;
using SteamId = uint64_t;

struct ISteamUser;
struct ISteamFriends;
struct ISteamUtils;
struct ISteamMatchmaking;
struct ISteamNetworkingMessages;
struct ISteamNetworkingUtils;

constexpr int kSteamApiInitOk = 0;
constexpr int kResultOk = 1;
constexpr int kLobbyTypeFriendsOnly = 1;
constexpr int kFriendFlagImmediate = 0x04;
constexpr int kFriendRelationshipFriend = 3;
constexpr int kChatRoomEnterSuccess = 1;
constexpr int kIdentityTypeSteamId = 16;
constexpr int kSendUnreliable = 0;
constexpr int kSendNoNagle = 1;
constexpr int kSendReliable = 8;
constexpr int kSendAutoRestartBrokenSession = 32;
constexpr int kConfigIceEnable = 104;  // k_ESteamNetworkingConfig_P2P_Transport_ICE_Enable
constexpr int kConfigScopeGlobal = 1;
constexpr int kConfigTypeInt32 = 1;

/** A structure's size in Valve's library of the system this builds for. */
constexpr size_t Sized([[maybe_unused]] size_t windows, [[maybe_unused]] size_t others) {
#if defined(_WIN32)
  return windows;
#else
  return others;
#endif
}

#if defined(_WIN32)
#pragma pack(push, 8)
#else
#pragma pack(push, 4)
#endif
struct CallbackMsg {
  HSteamUser user;
  int callback;
  uint8_t* param;
  int param_size;
};
static_assert(sizeof(CallbackMsg) == Sized(24, 20));

// SteamAPICallCompleted_t
struct ApiCallCompleted {
  static constexpr int kId = 703;
  SteamAPICall call;
  int callback;
  uint32_t param_size;
};
static_assert(sizeof(ApiCallCompleted) == 16);

// SteamNetworkingIdentity
struct NetworkingIdentity {
  int type;
  int size;
  union {
    uint64_t steam_id;
    uint32_t reserved[32];
  };
};
static_assert(sizeof(NetworkingIdentity) == 136);

// SteamNetworkingMessage_t, up to what the helper reads.
struct NetworkingMessage {
  void* data;
  int size;
  uint32_t connection;
  NetworkingIdentity peer;
};
static_assert(offsetof(NetworkingMessage, peer) == 16);

// FriendGameInfo_t
struct FriendGameInfo {
  uint64_t game_id;
  uint32_t game_ip;
  uint16_t game_port;
  uint16_t query_port;
  SteamId lobby;
};
static_assert(sizeof(FriendGameInfo) == 24);

// PersonaStateChange_t
struct PersonaStateChange {
  static constexpr int kId = 304;
  uint64_t steam_id;
  int flags;
};
static_assert(sizeof(PersonaStateChange) == Sized(16, 12));
// GameLobbyJoinRequested_t
struct GameLobbyJoinRequested {
  static constexpr int kId = 333;
  SteamId lobby;
  SteamId friend_id;
};
static_assert(sizeof(GameLobbyJoinRequested) == 16);
// FriendRichPresenceUpdate_t
struct FriendRichPresenceUpdate {
  static constexpr int kId = 336;
  SteamId friend_id;
  uint32_t app_id;
};
static_assert(offsetof(FriendRichPresenceUpdate, app_id) == 8);
// GameRichPresenceJoinRequested_t
struct GameRichPresenceJoinRequested {
  static constexpr int kId = 337;
  SteamId friend_id;
  char connect[256];
};
static_assert(sizeof(GameRichPresenceJoinRequested) == 264);
// LobbyEnter_t
struct LobbyEnter {
  static constexpr int kId = 504;
  uint64_t lobby;
  uint32_t chat_permissions;
  bool locked;
  uint32_t response;
};
static_assert(sizeof(LobbyEnter) == Sized(24, 20));
// LobbyDataUpdate_t
struct LobbyDataUpdate {
  static constexpr int kId = 505;
  uint64_t lobby;
  uint64_t member;
  uint8_t success;
};
static_assert(sizeof(LobbyDataUpdate) == Sized(24, 20));
// LobbyChatUpdate_t
struct LobbyChatUpdate {
  static constexpr int kId = 506;
  uint64_t lobby;
  uint64_t user_changed;
  uint64_t making_change;
  uint32_t state_change;
};
static_assert(sizeof(LobbyChatUpdate) == Sized(32, 28));
// LobbyCreated_t
struct LobbyCreated {
  static constexpr int kId = 513;
  int result;
  uint64_t lobby;
};
static_assert(sizeof(LobbyCreated) == Sized(16, 12));
static_assert(offsetof(LobbyCreated, lobby) == Sized(8, 4));
// SteamNetworkingMessagesSessionRequest_t
struct SessionRequest {
  static constexpr int kId = 1251;
  NetworkingIdentity remote;
};
static_assert(sizeof(SessionRequest) == 136);
// SteamNetworkingMessagesSessionFailed_t: its SteamNetConnectionInfo_t starts with the identity.
struct SessionFailed {
  static constexpr int kId = 1252;
  NetworkingIdentity remote;
};
static_assert(sizeof(SessionFailed) == 136);
#pragma pack(pop)

// The exports, as steam_api_flat.h declares them (references are pointers in the C ABI).
#define REX_STEAM_FLAT_FUNCTIONS(X)                                                                \
  X(SteamAPI_Shutdown, void, ())                                                                   \
  X(SteamAPI_GetHSteamPipe, HSteamPipe, ())                                                        \
  X(SteamAPI_ManualDispatch_Init, void, ())                                                        \
  X(SteamAPI_ManualDispatch_RunFrame, void, (HSteamPipe))                                          \
  X(SteamAPI_ManualDispatch_GetNextCallback, bool, (HSteamPipe, CallbackMsg*))                     \
  X(SteamAPI_ManualDispatch_FreeLastCallback, void, (HSteamPipe))                                  \
  X(SteamAPI_ManualDispatch_GetAPICallResult, bool,                                                \
    (HSteamPipe, SteamAPICall, void*, int, int, bool*))                                            \
  X(SteamAPI_ISteamUser_GetSteamID, SteamId, (ISteamUser*))                                        \
  X(SteamAPI_ISteamUser_BLoggedOn, bool, (ISteamUser*))                                            \
  X(SteamAPI_ISteamUtils_GetAppID, uint32_t, (ISteamUtils*))                                       \
  X(SteamAPI_ISteamFriends_GetPersonaName, const char*, (ISteamFriends*))                          \
  X(SteamAPI_ISteamFriends_GetFriendCount, int, (ISteamFriends*, int))                             \
  X(SteamAPI_ISteamFriends_GetFriendByIndex, SteamId, (ISteamFriends*, int, int))                  \
  X(SteamAPI_ISteamFriends_GetFriendRelationship, int, (ISteamFriends*, SteamId))                  \
  X(SteamAPI_ISteamFriends_GetFriendPersonaName, const char*, (ISteamFriends*, SteamId))           \
  X(SteamAPI_ISteamFriends_GetFriendGamePlayed, bool, (ISteamFriends*, SteamId, FriendGameInfo*))  \
  X(SteamAPI_ISteamFriends_GetFriendRichPresence, const char*,                                     \
    (ISteamFriends*, SteamId, const char*))                                                        \
  X(SteamAPI_ISteamFriends_RequestFriendRichPresence, void, (ISteamFriends*, SteamId))             \
  X(SteamAPI_ISteamFriends_SetRichPresence, bool, (ISteamFriends*, const char*, const char*))      \
  X(SteamAPI_ISteamFriends_ClearRichPresence, void, (ISteamFriends*))                              \
  X(SteamAPI_ISteamMatchmaking_CreateLobby, SteamAPICall, (ISteamMatchmaking*, int, int))          \
  X(SteamAPI_ISteamMatchmaking_JoinLobby, SteamAPICall, (ISteamMatchmaking*, SteamId))             \
  X(SteamAPI_ISteamMatchmaking_LeaveLobby, void, (ISteamMatchmaking*, SteamId))                    \
  X(SteamAPI_ISteamMatchmaking_GetNumLobbyMembers, int, (ISteamMatchmaking*, SteamId))             \
  X(SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex, SteamId, (ISteamMatchmaking*, SteamId, int)) \
  X(SteamAPI_ISteamMatchmaking_GetLobbyData, const char*,                                          \
    (ISteamMatchmaking*, SteamId, const char*))                                                    \
  X(SteamAPI_ISteamMatchmaking_SetLobbyData, bool,                                                 \
    (ISteamMatchmaking*, SteamId, const char*, const char*))                                       \
  X(SteamAPI_ISteamMatchmaking_GetLobbyOwner, SteamId, (ISteamMatchmaking*, SteamId))              \
  X(SteamAPI_ISteamNetworkingMessages_SendMessageToUser, int,                                      \
    (ISteamNetworkingMessages*, const NetworkingIdentity*, const void*, uint32_t, int, int))       \
  X(SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel, int,                               \
    (ISteamNetworkingMessages*, int, NetworkingMessage**, int))                                    \
  X(SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser, bool,                                 \
    (ISteamNetworkingMessages*, const NetworkingIdentity*))                                        \
  X(SteamAPI_SteamNetworkingMessage_t_Release, void, (NetworkingMessage*))                         \
  X(SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess, void, (ISteamNetworkingUtils*))         \
  X(SteamAPI_ISteamNetworkingUtils_SetConfigValue, bool,                                           \
    (ISteamNetworkingUtils*, int, int, intptr_t, int, const void*))

}  // namespace rex::xam::online::steam_flat
