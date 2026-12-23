// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

// Co-op through Steam (see SteamLink.h). The game's steam_api64.dll is used through its exported
// flat API ("SteamAPI_<Interface>_<Method>(self, ...)"); interface accessors are found by their
// name's prefix, so a newer Steam library with other interface versions still works.
#include "SteamLink.h"
#include "Log.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_set>

namespace SteamLink {
namespace {
    // ---- Steam's types, as the flat API takes them ---------------------------------------------

    // SteamNetworkingIdentity (steamnetworkingtypes.h): 136 bytes, type 16 = a SteamID.
    struct Identity {
        int32_t type = 0;
        int32_t size = 0;
        uint8_t data[128] = {};
    };
    static_assert(sizeof(Identity) == 136);

    // SteamNetworkingMessage_t: what ReceiveMessagesOnChannel hands out (released with its Release).
    struct Message {
        void* data;
        int32_t size;
        uint32_t connection;
        Identity peer;
        int64_t connectionUserData;
        int64_t receivedAt; // microseconds, on Steam's own clock (GetLocalTimestamp)
    };
    static_assert(offsetof(Message, receivedAt) == 160);

    // GameRichPresenceJoinRequested_t (k_iSteamFriendsCallbacks + 37): a friend's "Join Game", or an
    // invite we accepted while the game was running.
    struct JoinRequested {
        uint64_t friendId;
        char connect[256];
    };
    constexpr int c_JoinRequestedId = 337;
    // SteamNetworkingMessagesSessionRequest_t (k_iSteamNetworkingMessagesCallbacks + 1).
    struct SessionRequest {
        Identity remote;
    };
    constexpr int c_SessionRequestId = 1251;

    // FriendGameInfo_t.
    struct GameInfo {
        uint64_t gameId;
        uint32_t ip;
        uint16_t port, queryPort;
        uint64_t lobby;
    };

    // CCallbackBase, declared in Valve's order so MSVC lays out the vtable as steam_api64 expects.
    class CallbackBase {
    public:
        CallbackBase() = default;
        virtual void Run(void* p_Param) = 0;
        virtual void Run(void* p_Param, bool p_IoFailure, uint64_t p_Call) = 0;
        virtual int GetCallbackSizeBytes() = 0;
        uint8_t m_Flags = 0;
        int m_Id = 0;
    };

    template <class T, class F>
    class Callback final : public CallbackBase {
    public:
        explicit Callback(F p_Handler) : m_Handler(p_Handler) {}
        void Run(void* p_Param) override { m_Handler(*static_cast<T*>(p_Param)); }
        void Run(void* p_Param, bool, uint64_t) override { m_Handler(*static_cast<T*>(p_Param)); }
        int GetCallbackSizeBytes() override { return static_cast<int>(sizeof(T)); }
    private:
        F m_Handler;
    };

    // ---- The functions we use ------------------------------------------------------------------
    struct Api {
        HMODULE dll = nullptr;
        void* friends = nullptr;
        void* user = nullptr;
        void* utils = nullptr;
        void* apps = nullptr;
        void* messages = nullptr;
        void* netUtils = nullptr;

        void (*RegisterCallback)(CallbackBase*, int) = nullptr;
        void (*UnregisterCallback)(CallbackBase*) = nullptr;
        uint64_t (*GetSteamID)(void*) = nullptr;
        const char* (*GetPersonaName)(void*) = nullptr;
        int (*GetFriendCount)(void*, int) = nullptr;
        uint64_t (*GetFriendByIndex)(void*, int, int) = nullptr;
        const char* (*GetFriendPersonaName)(void*, uint64_t) = nullptr;
        int (*GetFriendPersonaState)(void*, uint64_t) = nullptr;
        bool (*GetFriendGamePlayed)(void*, uint64_t, GameInfo*) = nullptr;
        const char* (*GetFriendRichPresence)(void*, uint64_t, const char*) = nullptr;
        bool (*HasFriend)(void*, uint64_t, int) = nullptr;
        bool (*SetRichPresence)(void*, const char*, const char*) = nullptr;
        bool (*InviteUserToGame)(void*, uint64_t, const char*) = nullptr;
        void (*ActivateInviteDialog)(void*, const char*) = nullptr;
        bool (*IsOverlayEnabled)(void*) = nullptr;
        uint32_t (*GetAppID)(void*) = nullptr;
        int (*GetLaunchCommandLine)(void*, char*, int) = nullptr;
        int (*SendMessageToUser)(void*, const Identity*, const void*, uint32_t, int, int) = nullptr;
        int (*ReceiveMessagesOnChannel)(void*, int, Message**, int) = nullptr;
        bool (*AcceptSessionWithUser)(void*, const Identity*) = nullptr;
        bool (*CloseSessionWithUser)(void*, const Identity*) = nullptr;
        void (*MessageRelease)(Message*) = nullptr;
        void (*InitRelayNetworkAccess)(void*) = nullptr;
        int64_t (*GetLocalTimestamp)(void*) = nullptr; // not needed: without it, arrival times are the frame's
        void (*IdentitySetSteamID64)(Identity*, uint64_t) = nullptr;
        uint64_t (*IdentityGetSteamID64)(const Identity*) = nullptr;
    };

    constexpr int c_FriendFlagImmediate = 0x04;
    constexpr int c_SendUnreliableNoNagle = 0x01 | 0x20; // NoNagle | AutoRestartBrokenSession
    constexpr int c_Channel = 0;
    constexpr const char* c_JoinPrefix = "+hitmancoop_join ";

    Api g_Api;
    std::atomic<bool> g_Started = false;
    std::string g_Why = "not started";
    std::mutex g_Mutex; // everything below
    uint64_t g_Self = 0;
    std::string g_SelfName;
    bool g_Hosting = false;
    uint64_t g_Expected = 0;
    std::deque<uint64_t> g_JoinRequests;
    std::vector<Friend> g_Friends;
    std::vector<uint64_t> g_PlayedWith;
    std::unordered_set<uint64_t> g_WasHosting;
    bool g_FriendsSeen = false; // the first list sets what "was hosting" means, without news
    std::deque<std::string> g_HostingNews;
    double g_FriendsAt = -100.0;
    double g_PresenceAt = -100.0;
    Stats g_Stats;
    std::unique_ptr<CallbackBase> g_OnJoin, g_OnSession;

    template <class T>
    bool Find(T& p_Out, const char* p_Name) {
        p_Out = reinterpret_cast<T>(GetProcAddress(g_Api.dll, p_Name));
        return p_Out != nullptr;
    }

    // An interface accessor by prefix ("SteamAPI_SteamFriends_v"): whatever version this library has.
    void* Accessor(const char* p_Prefix) {
        auto* s_Base = reinterpret_cast<uint8_t*>(g_Api.dll);
        auto* s_Dos = reinterpret_cast<IMAGE_DOS_HEADER*>(s_Base);
        auto* s_Nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(s_Base + s_Dos->e_lfanew);
        const auto& s_Dir = s_Nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];

        if (!s_Dir.VirtualAddress)
            return nullptr;

        auto* s_Exports = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(s_Base + s_Dir.VirtualAddress);
        auto* s_Names = reinterpret_cast<uint32_t*>(s_Base + s_Exports->AddressOfNames);
        const size_t s_Len = std::strlen(p_Prefix);
        const char* s_Best = nullptr;

        for (DWORD i = 0; i < s_Exports->NumberOfNames; ++i) {
            const char* s_Name = reinterpret_cast<const char*>(s_Base + s_Names[i]);

            // The highest version present (names sort that way: v017 < v018).
            if (std::strncmp(s_Name, p_Prefix, s_Len) == 0 && (!s_Best || std::strcmp(s_Name, s_Best) > 0))
                s_Best = s_Name;
        }

        if (!s_Best)
            return nullptr;

        using AccessorFn = void* (*)();
        auto s_Fn = reinterpret_cast<AccessorFn>(GetProcAddress(g_Api.dll, s_Best));
        return s_Fn ? s_Fn() : nullptr;
    }

    Identity IdentityOf(uint64_t p_Id) {
        Identity s_Identity;
        g_Api.IdentitySetSteamID64(&s_Identity, p_Id);
        return s_Identity;
    }

    bool ParseConnect(const char* p_Text, uint64_t& p_Id) {
        const char* s_At = std::strstr(p_Text, c_JoinPrefix);
        return s_At && ParseAddress(std::string("steam:") + (s_At + std::strlen(c_JoinPrefix)), p_Id);
    }

    void QueueJoin(uint64_t p_Id, const char* p_Why) {
        std::lock_guard s_Lock(g_Mutex);
        g_JoinRequests.push_back(p_Id);
        ++g_Stats.joinRequests;
        CoopLog::Fmt(coop::LogLevel::Info, "steam", "asked to join %016llx (%s)", static_cast<unsigned long long>(p_Id), p_Why);
    }

    void OnJoinRequested(const JoinRequested& p_Request) {
        uint64_t s_Id = 0;

        if (ParseConnect(p_Request.connect, s_Id))
            QueueJoin(s_Id, "Steam: invite taken or Join Game");
        else
            CoopLog::Fmt(coop::LogLevel::Info, "steam", "a join request that isn't ours (from %016llx), ignored",
                static_cast<unsigned long long>(p_Request.friendId));
    }

    // Someone's game opened a Steam session to ours: only friends, and only while we host or are
    // joining them.
    void OnSessionRequest(const SessionRequest& p_Request) {
        const uint64_t s_Id = g_Api.IdentityGetSteamID64(&p_Request.remote);
        bool s_Accept;
        {
            std::lock_guard s_Lock(g_Mutex);
            const bool s_Wanted = g_Hosting || (g_Expected && g_Expected == s_Id);
            s_Accept = s_Id && s_Wanted && g_Api.HasFriend(g_Api.friends, s_Id, c_FriendFlagImmediate);
            ++(s_Accept ? g_Stats.sessionsAccepted : g_Stats.sessionsRefused);
        }

        if (s_Accept)
            g_Api.AcceptSessionWithUser(g_Api.messages, &p_Request.remote);

        CoopLog::Fmt(coop::LogLevel::Info, "steam", "%016llx asked to connect: %s", static_cast<unsigned long long>(s_Id),
            s_Accept ? "accepted" : "ignored (we aren't hosting, or they aren't a Steam friend)");
    }

    // The socket: unreliable messages on channel 0 (our protocol has its own acks and resends).
    class Socket final : public coop::IDatagramSocket {
    public:
        ~Socket() override {
            for (int i = m_Next; i < m_Count; ++i)
                g_Api.MessageRelease(m_Batch[i]);
        }

        bool SendTo(const coop::Endpoint& p_To, const uint8_t* p_Data, size_t p_Size) override {
            if (!p_To.IsSteam() || !Available())
                return false;

            const Identity s_To = IdentityOf(p_To.steamId);
            const int s_Result = g_Api.SendMessageToUser(g_Api.messages, &s_To, p_Data, static_cast<uint32_t>(p_Size), c_SendUnreliableNoNagle, c_Channel);
            std::lock_guard s_Lock(g_Mutex);
            ++(s_Result == 1 ? g_Stats.sent : g_Stats.sendFailed); // k_EResultOK
            return s_Result == 1;
        }

        int RecvFrom(coop::Endpoint& p_From, uint8_t* p_Buffer, size_t p_Capacity) override {
            if (!Available())
                return -1;

            if (m_Next >= m_Count) {
                m_Next = 0;
                m_Count = std::max(0, g_Api.ReceiveMessagesOnChannel(g_Api.messages, c_Channel, m_Batch, static_cast<int>(std::size(m_Batch))));

                if (!m_Count)
                    return -1;
            }

            Message* s_Message = m_Batch[m_Next++];
            const int s_Size = static_cast<int>(std::min<size_t>(static_cast<size_t>(std::max(0, s_Message->size)), p_Capacity));
            std::memcpy(p_Buffer, s_Message->data, static_cast<size_t>(s_Size));
            p_From = coop::Endpoint::Steam(g_Api.IdentityGetSteamID64(&s_Message->peer));
            // Steam's own thread took it in between two of our frames: when is what the playback needs
            // (a slow frame isn't a slow connection). Anything unlikely counts as not known.
            m_LastWaited = 0.0;

            if (g_Api.GetLocalTimestamp && s_Message->receivedAt > 0) {
                const double s_Waited = (g_Api.GetLocalTimestamp(g_Api.netUtils) - s_Message->receivedAt) / 1e6;

                if (s_Waited > 0.0 && s_Waited < 5.0)
                    m_LastWaited = s_Waited;
            }

            g_Api.MessageRelease(s_Message);
            {
                std::lock_guard s_Lock(g_Mutex);
                ++g_Stats.received;
            }
            return s_Size;
        }

        double LastWaited() const override { return m_LastWaited; }

    private:
        double m_LastWaited = 0.0;
        Message* m_Batch[32] = {};
        int m_Count = 0;
        int m_Next = 0;
    };

    void PublishPresence() {
        bool s_Hosting;
        uint64_t s_Self;
        {
            std::lock_guard s_Lock(g_Mutex);
            s_Hosting = g_Hosting;
            s_Self = g_Self;
        }
        const std::string s_Connect = s_Hosting ? std::string(c_JoinPrefix) + std::to_string(s_Self) : std::string();
        g_Api.SetRichPresence(g_Api.friends, "connect", s_Connect.c_str());
        g_Api.SetRichPresence(g_Api.friends, "hitmancoop", s_Hosting ? "hosting" : "");
    }

    void RefreshFriends() {
        std::vector<Friend> s_List;
        const int s_Count = g_Api.GetFriendCount(g_Api.friends, c_FriendFlagImmediate);

        for (int i = 0; i < s_Count && i < 2000; ++i) {
            Friend s_Friend;
            s_Friend.id = g_Api.GetFriendByIndex(g_Api.friends, i, c_FriendFlagImmediate);

            if (!s_Friend.id)
                continue;

            s_Friend.online = g_Api.GetFriendPersonaState(g_Api.friends, s_Friend.id) != 0;

            if (!s_Friend.online)
                continue;

            const char* s_Name = g_Api.GetFriendPersonaName(g_Api.friends, s_Friend.id);
            s_Friend.name = s_Name ? s_Name : "";
            GameInfo s_Game {};

            if (g_Api.GetFriendGamePlayed(g_Api.friends, s_Friend.id, &s_Game) && (s_Game.gameId & 0xFFFFFF) == c_AppId) {
                s_Friend.inHitman = true;
                const char* s_State = g_Api.GetFriendRichPresence(g_Api.friends, s_Friend.id, "hitmancoop");
                s_Friend.hosting = s_State && std::strcmp(s_State, "hosting") == 0;
            }

            s_List.push_back(std::move(s_Friend));
        }

        std::lock_guard s_Lock(g_Mutex);

        for (Friend& f : s_List)
            f.played = std::find(g_PlayedWith.begin(), g_PlayedWith.end(), f.id) != g_PlayedWith.end();

        // Hosting first, then in HITMAN, then those we've played with, then by name.
        std::sort(s_List.begin(), s_List.end(), [](const Friend& a, const Friend& b) {
            if (a.hosting != b.hosting) return a.hosting;
            if (a.inHitman != b.inHitman) return a.inHitman;
            if (a.played != b.played) return a.played;
            return _stricmp(a.name.c_str(), b.name.c_str()) < 0;
        });

        std::unordered_set<uint64_t> s_Hosting;

        for (const Friend& f : s_List) {
            if (!f.hosting)
                continue;

            s_Hosting.insert(f.id);

            if (g_FriendsSeen && !g_WasHosting.contains(f.id) && g_HostingNews.size() < 4)
                g_HostingNews.push_back(f.name);
        }

        g_WasHosting = std::move(s_Hosting);
        g_FriendsSeen = true;
        g_Friends = std::move(s_List);
    }
}

bool Start() {
    if (g_Started)
        return true;

    g_Api.dll = GetModuleHandleW(L"steam_api64.dll");

    if (!g_Api.dll) {
        g_Why = "not a Steam copy of HITMAN (no Steam library loaded)";
        return false;
    }

    bool s_Ok = Find(g_Api.RegisterCallback, "SteamAPI_RegisterCallback") && Find(g_Api.UnregisterCallback, "SteamAPI_UnregisterCallback") &&
        Find(g_Api.GetSteamID, "SteamAPI_ISteamUser_GetSteamID") && Find(g_Api.GetPersonaName, "SteamAPI_ISteamFriends_GetPersonaName") &&
        Find(g_Api.GetFriendCount, "SteamAPI_ISteamFriends_GetFriendCount") && Find(g_Api.GetFriendByIndex, "SteamAPI_ISteamFriends_GetFriendByIndex") &&
        Find(g_Api.GetFriendPersonaName, "SteamAPI_ISteamFriends_GetFriendPersonaName") &&
        Find(g_Api.GetFriendPersonaState, "SteamAPI_ISteamFriends_GetFriendPersonaState") &&
        Find(g_Api.GetFriendGamePlayed, "SteamAPI_ISteamFriends_GetFriendGamePlayed") &&
        Find(g_Api.GetFriendRichPresence, "SteamAPI_ISteamFriends_GetFriendRichPresence") &&
        Find(g_Api.HasFriend, "SteamAPI_ISteamFriends_HasFriend") && Find(g_Api.SetRichPresence, "SteamAPI_ISteamFriends_SetRichPresence") &&
        Find(g_Api.InviteUserToGame, "SteamAPI_ISteamFriends_InviteUserToGame") &&
        Find(g_Api.ActivateInviteDialog, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialogConnectString") &&
        Find(g_Api.IsOverlayEnabled, "SteamAPI_ISteamUtils_IsOverlayEnabled") && Find(g_Api.GetAppID, "SteamAPI_ISteamUtils_GetAppID") &&
        Find(g_Api.GetLaunchCommandLine, "SteamAPI_ISteamApps_GetLaunchCommandLine") &&
        Find(g_Api.SendMessageToUser, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser") &&
        Find(g_Api.ReceiveMessagesOnChannel, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel") &&
        Find(g_Api.AcceptSessionWithUser, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser") &&
        Find(g_Api.CloseSessionWithUser, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser") &&
        Find(g_Api.MessageRelease, "SteamAPI_SteamNetworkingMessage_t_Release") &&
        Find(g_Api.InitRelayNetworkAccess, "SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess") &&
        Find(g_Api.IdentitySetSteamID64, "SteamAPI_SteamNetworkingIdentity_SetSteamID64") &&
        Find(g_Api.IdentityGetSteamID64, "SteamAPI_SteamNetworkingIdentity_GetSteamID64");

    if (!s_Ok) {
        g_Why = "this game's Steam library lacks something co-op through Steam needs";
        return false;
    }

    Find(g_Api.GetLocalTimestamp, "SteamAPI_ISteamNetworkingUtils_GetLocalTimestamp");

    g_Api.friends = Accessor("SteamAPI_SteamFriends_v");
    g_Api.user = Accessor("SteamAPI_SteamUser_v");
    g_Api.utils = Accessor("SteamAPI_SteamUtils_v");
    g_Api.apps = Accessor("SteamAPI_SteamApps_v");
    g_Api.messages = Accessor("SteamAPI_SteamNetworkingMessages_SteamAPI_v");
    g_Api.netUtils = Accessor("SteamAPI_SteamNetworkingUtils_SteamAPI_v");

    if (!g_Api.friends || !g_Api.user || !g_Api.utils || !g_Api.apps || !g_Api.messages || !g_Api.netUtils) {
        g_Why = "Steam isn't signed in yet (its interfaces aren't there)";
        return false;
    }

    const uint64_t s_Self = g_Api.GetSteamID(g_Api.user);

    if (!s_Self) {
        g_Why = "Steam isn't signed in";
        return false;
    }

    {
        std::lock_guard s_Lock(g_Mutex);
        g_Self = s_Self;
        const char* s_Name = g_Api.GetPersonaName(g_Api.friends);
        g_SelfName = s_Name ? s_Name : "";
    }

    g_Api.InitRelayNetworkAccess(g_Api.netUtils);

    auto s_Join = std::make_unique<Callback<JoinRequested, void (*)(const JoinRequested&)>>(&OnJoinRequested);
    auto s_Session = std::make_unique<Callback<SessionRequest, void (*)(const SessionRequest&)>>(&OnSessionRequest);
    g_Api.RegisterCallback(s_Join.get(), c_JoinRequestedId);
    g_Api.RegisterCallback(s_Session.get(), c_SessionRequestId);
    g_OnJoin = std::move(s_Join);
    g_OnSession = std::move(s_Session);

    // Started from an invite while the game wasn't running: Steam passes the connect string.
    char s_Line[512] = {};

    if (g_Api.GetLaunchCommandLine(g_Api.apps, s_Line, sizeof(s_Line)) > 0) {
        uint64_t s_Id = 0;

        if (ParseConnect(s_Line, s_Id))
            QueueJoin(s_Id, "the game was started for an invite");
    }

    g_Why = "ready";
    g_Started = true;
    CoopLog::Fmt(coop::LogLevel::Info, "steam", "co-op through Steam is ready (app %u, overlay %s)", g_Api.GetAppID(g_Api.utils),
        g_Api.IsOverlayEnabled(g_Api.utils) ? "on" : "off");
    return true;
}

void Stop() {
    if (!g_Started)
        return;

    SetHosting(false);
    PublishPresence();

    if (g_OnJoin)
        g_Api.UnregisterCallback(g_OnJoin.get());

    if (g_OnSession)
        g_Api.UnregisterCallback(g_OnSession.get());

    g_Started = false;
    g_Why = "stopped";
}

bool Available() { return g_Started; }

std::string Describe() { return g_Why; }

uint64_t SelfId() {
    std::lock_guard s_Lock(g_Mutex);
    return g_Self;
}

std::string SelfName() {
    std::lock_guard s_Lock(g_Mutex);
    return g_SelfName;
}

std::vector<Friend> Friends() {
    std::lock_guard s_Lock(g_Mutex);
    return g_Friends;
}

std::string NameOf(uint64_t p_Id) {
    {
        std::lock_guard s_Lock(g_Mutex);
        for (const Friend& s_Friend : g_Friends)
            if (s_Friend.id == p_Id)
                return s_Friend.name;
    }

    if (Available()) {
        const char* s_Name = g_Api.GetFriendPersonaName(g_Api.friends, p_Id);
        if (s_Name && *s_Name)
            return s_Name;
    }

    return "a Steam friend";
}

void SetHosting(bool p_Hosting) {
    {
        std::lock_guard s_Lock(g_Mutex);
        if (g_Hosting == p_Hosting)
            return;
        g_Hosting = p_Hosting;
        g_PresenceAt = -100.0; // published on the next Update
    }

    CoopLog::Info("steam", p_Hosting ? "hosting: Steam friends can join (invite, or Join Game in the friends list)" : "not hosting through Steam any more");
}

bool Invite(uint64_t p_Friend) {
    if (!Available())
        return false;

    SetHosting(true);
    PublishPresence();
    const std::string s_Connect = std::string(c_JoinPrefix) + std::to_string(SelfId());
    const bool s_Ok = g_Api.InviteUserToGame(g_Api.friends, p_Friend, s_Connect.c_str());
    {
        std::lock_guard s_Lock(g_Mutex);
        if (s_Ok)
            ++g_Stats.invites;
    }
    CoopLog::Fmt(coop::LogLevel::Info, "steam", "invite to %016llx: %s", static_cast<unsigned long long>(p_Friend), s_Ok ? "sent" : "Steam refused it");
    return s_Ok;
}

bool OverlayEnabled() { return Available() && g_Api.IsOverlayEnabled(g_Api.utils); }

bool OpenInviteWindow() {
    if (!OverlayEnabled())
        return false;

    SetHosting(true);
    PublishPresence();
    const std::string s_Connect = std::string(c_JoinPrefix) + std::to_string(SelfId());
    g_Api.ActivateInviteDialog(g_Api.friends, s_Connect.c_str());
    return true;
}

void SetPlayedWith(const std::vector<uint64_t>& p_Ids) {
    std::lock_guard s_Lock(g_Mutex);
    g_PlayedWith = p_Ids;
}

std::optional<std::string> TakeHostingNews() {
    std::lock_guard s_Lock(g_Mutex);

    if (g_HostingNews.empty())
        return std::nullopt;

    std::string s_Name = g_HostingNews.front();
    g_HostingNews.pop_front();
    return s_Name;
}

std::optional<uint64_t> TakeJoinRequest() {
    std::lock_guard s_Lock(g_Mutex);

    if (g_JoinRequests.empty())
        return std::nullopt;

    const uint64_t s_Id = g_JoinRequests.front();
    g_JoinRequests.pop_front();
    return s_Id;
}

void Update(double p_Now) {
    if (!Available())
        return;

    bool s_Presence = false, s_Friends = false;
    {
        std::lock_guard s_Lock(g_Mutex);
        if (p_Now - g_PresenceAt > 15.0) {
            g_PresenceAt = p_Now;
            s_Presence = true;
        }
        if (p_Now - g_FriendsAt > 4.0) {
            g_FriendsAt = p_Now;
            s_Friends = true;
        }
    }

    if (s_Presence)
        PublishPresence();

    if (s_Friends)
        RefreshFriends();
}

std::unique_ptr<coop::IDatagramSocket> OpenSocket() {
    if (!Available())
        return nullptr;

    return std::make_unique<Socket>();
}

void ExpectPeer(uint64_t p_Id) {
    std::lock_guard s_Lock(g_Mutex);
    g_Expected = p_Id;
}

std::string Address(uint64_t p_Id) { return "steam:" + std::to_string(p_Id); }

bool ParseAddress(const std::string& p_Text, uint64_t& p_Id) {
    size_t s_At = p_Text.find_first_not_of(" \t\r\n");

    if (s_At == std::string::npos || p_Text.compare(s_At, 6, "steam:") != 0)
        return false;

    s_At += 6;
    uint64_t s_Id = 0;
    size_t s_Digits = 0;

    for (; s_At < p_Text.size() && p_Text[s_At] >= '0' && p_Text[s_At] <= '9' && s_Digits < 20; ++s_At, ++s_Digits)
        s_Id = s_Id * 10 + static_cast<uint64_t>(p_Text[s_At] - '0');

    // A SteamID64 of an individual account is 17 digits, starting 7656119.
    if (s_Digits < 15 || !s_Id)
        return false;

    p_Id = s_Id;
    return true;
}

Stats GetStats() {
    std::lock_guard s_Lock(g_Mutex);
    return g_Stats;
}
}
