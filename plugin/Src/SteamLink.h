// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

// Co-op through Steam: invites, "Join Game" from the friends list, and the game's traffic carried
// by Steam (ISteamNetworkingMessages: peer to peer, through Valve's relays when a direct path isn't
// there), so two Steam friends play together with no address, code, VPN or port forward.
//
// Everything goes through the game's own steam_api64.dll (the copy HITMAN loaded and signed in),
// found by its exported flat functions: nothing of Steam is shipped with the mod, and on an Epic
// copy (no Steam library) all of this is simply off. Only Steam friends are let in, and only while
// we host (or are joining that friend).
#include <coop/Socket.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace SteamLink {
    // The game's Steam app id (HITMAN World of Assassination).
    constexpr uint32_t c_AppId = 1659040;

    // Finds the game's Steam library and what co-op needs in it, and registers for invites. Safe to
    // call again (does nothing once started). False when Steam isn't there or isn't signed in.
    bool Start();
    void Stop();

    // Started and usable.
    bool Available();
    // Why it isn't (or "ready"), for the log and diagnostics.
    std::string Describe();
    // Our SteamID64 (0 when not available) and Steam name.
    uint64_t SelfId();
    std::string SelfName();

    struct Friend {
        uint64_t id = 0;
        std::string name;
        bool online = false;
        bool inHitman = false;   // playing HITMAN World of Assassination now
        bool hosting = false;    // hosting co-op (their rich presence says so)
        bool played = false;     // we have played co-op together before
    };
    // Steam friends, in HITMAN and hosting first, then in HITMAN, then online. Cached; refreshed
    // by Update every few seconds.
    std::vector<Friend> Friends();
    std::string NameOf(uint64_t p_Id);

    // Our state as friends see it: hosting (they can join us from the friends list, "Join Game")
    // or not. Set again periodically (the game may clear rich presence).
    void SetHosting(bool p_Hosting);
    // A game invite to a friend: taking it starts their game (if needed) and joins ours.
    bool Invite(uint64_t p_Friend);
    // Steam's own invite window (the overlay), when the overlay is on.
    bool OverlayEnabled();
    bool OpenInviteWindow();

    // A friend's game we were asked to join (an invite we took, "Join Game" in the friends list, or
    // the game started from one): their SteamID64, once.
    std::optional<uint64_t> TakeJoinRequest();

    // Friends we have played co-op with (remembered in the settings), listed first.
    void SetPlayedWith(const std::vector<uint64_t>& p_Ids);
    // A friend who just started hosting co-op while playing HITMAN: their name, once.
    std::optional<std::string> TakeHostingNews();

    // Periodic work (game thread): presence, the friends list.
    void Update(double p_Now);

    // The socket for coop::MultiSocket's Steam transport (endpoints with steamId set). Null when not
    // available. Only one is open at a time.
    std::unique_ptr<coop::IDatagramSocket> OpenSocket();
    // Who we're joining (their session requests are accepted even though we don't host).
    void ExpectPeer(uint64_t p_Id);

    // "steam:<id64>" and back.
    std::string Address(uint64_t p_Id);
    bool ParseAddress(const std::string& p_Text, uint64_t& p_Id);

    // Counts for diagnostics.
    struct Stats {
        uint64_t sent = 0, received = 0, sendFailed = 0, sessionsAccepted = 0, sessionsRefused = 0, joinRequests = 0, invites = 0;
    };
    Stats GetStats();
}
