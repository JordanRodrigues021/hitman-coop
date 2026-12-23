// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "coop/Session.h"
#include "coop/GameEvents.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <limits>

namespace coop {

namespace {
// Hunting, arresting or fighting (EGameTension 6 and up): after a 47, not just looking around.
constexpr uint8_t c_ChasingTension = 6;
}


// NPCs that haven't moved are still resent this often, so a lost snapshot can't leave one stale forever.
static constexpr double c_NpcRefreshInterval = 2.0;
static constexpr float c_NpcMoveThreshold = 0.05f;
static constexpr float c_NpcTurnThreshold = 0.035f; // about 2 degrees
static constexpr double c_HandshakeTimeout = 5.0;
// A newcomer may take the place of a partner silent this long (they are likely the same player
// reconnecting, whose old address the host still holds).
static constexpr double c_ReplaceSilence = 2.5;
// A frame gap this long is our own stall: the partner isn't timed out for what we didn't read.
static constexpr double c_StallGap = 1.5;
static constexpr double c_PoseHold = 1.5; // a puppet keeps its last pose this long without a new one

// Tools (the connection test, the bot) send no game version, so they never trigger the warning.
static bool VersionsDiffer(const std::string& p_A, const std::string& p_B) {
    return !p_A.empty() && !p_B.empty() && p_A != p_B;
}

const char* SessionStateName(SessionState p_State) {
    switch (p_State) {
        case SessionState::Idle: return "Idle";
        case SessionState::Listening: return "Hosting, waiting for a friend";
        case SessionState::Connecting: return "Connecting";
        case SessionState::Connected: return "Connected";
        case SessionState::Failed: return "Failed";
        default: return "Unknown";
    }
}

Session::Session(IGameWorld& p_World, SessionConfig p_Config) :
    m_World(p_World),
    m_Config(std::move(p_Config)),
    m_RemoteAvatar(m_Config.interpolationDelay),
    m_RemotePose(m_Config.interpolationDelay, 16),
    m_VictimXf(m_Config.interpolationDelay),
    m_VictimPose(m_Config.interpolationDelay, 16) {}

void Session::ResetVictim() {
    if (m_VictimShown)
        m_World.ReleaseRemoteVictim();

    m_VictimShown = false;
    m_VictimId = 0;
    m_VictimXf.Clear();
    m_VictimPose.Clear();
}

Session::~Session() = default;

void Session::Host(std::unique_ptr<IDatagramSocket> p_Socket) {
    m_Socket = std::move(p_Socket);
    m_Conn.reset();
    m_Role = SessionRole::Host;
    m_State = SessionState::Listening;
    m_Message = "Hosting. Waiting for a friend to join.";
    m_PeerHandshaken = false;
    m_PeerReadyEpoch = 0;

    // The host may already be in a mission when it starts hosting.
    m_LocalInScene = m_World.IsInScene();
    m_LocalSite = m_LocalInScene ? FreelancerSiteOf(m_World.CurrentScene().scene) : FreelancerSite::None;

    if (m_LocalInScene && ++m_Epoch == 0)
        ++m_Epoch;

    Log(LogLevel::Info, "net", "hosting (mod %s, protocol %u, game %s, %s)", m_Config.modVersion.c_str(), kProtocolVersion,
        m_Config.gameVersion.c_str(), m_LocalInScene ? "already in a mission" : "not in a mission yet");
}

void Session::Join(std::unique_ptr<IDatagramSocket> p_Socket, const Endpoint& p_Host, double p_Now) {
    m_Socket = std::move(p_Socket);
    m_Conn = std::make_unique<Connection>(p_Host);
    m_Role = SessionRole::Client;
    m_State = SessionState::Connecting;
    m_Message = "Connecting to " + p_Host.ToString() + "...";
    m_ConnectStart = p_Now;
    m_LostConnection = false;
    m_PeerStateAt = -1.0;
    m_PeerBusyUntil = 0.0;
    m_Epoch = 0;
    m_HostScene = {};
    m_HostFreelancer.reset();
    m_PeerPlan = {};
    m_ToldGap.clear();
    m_LocalReadyEpoch = 0;
    m_LocalInScene = m_World.IsInScene();
    m_LocalSite = m_LocalInScene ? FreelancerSiteOf(m_World.CurrentScene().scene) : FreelancerSite::None;

    Log(LogLevel::Info, "net", "joining %s %s (mod %s, protocol %u, game %s)", p_Host.IsSteam() ? "through Steam," : p_Host.IsRelay() ? "through the co-op server," : "directly,",
        p_Host.ToString().c_str(), m_Config.modVersion.c_str(), kProtocolVersion, m_Config.gameVersion.c_str());

    MsgHello s_Hello;
    s_Hello.modVersion = m_Config.modVersion;
    s_Hello.gameVersion = m_Config.gameVersion;
    s_Hello.playerName = m_Config.playerName;
    m_Conn->SendReliable(MsgType::Hello, Encode(s_Hello));

    FlushTo(p_Now);
}

void Session::Leave(const std::string& p_Reason, double p_Now) {
    Log(LogLevel::Info, "net", "leaving: %s%s", p_Reason.c_str(), LinkSummary().c_str());

    if (m_Conn) {
        MsgReject s_Bye { p_Reason };
        m_Conn->SendReliable(MsgType::Disconnect, Encode(s_Bye));
        FlushTo(p_Now);
    }

    ResetSceneState();
    m_Conn.reset();
    m_Socket.reset();
    m_Role = SessionRole::None;
    m_State = SessionState::Idle;
    m_Message = p_Reason;
    m_LostConnection = false;
    m_PeerStateAt = -1.0;
    m_PeerName.clear();
    m_PeerGameVersion.clear();
    m_PeerHandshaken = false;
    m_Epoch = 0;
    m_HostScene = {};
    m_HostFreelancer.reset();
    m_PeerPlan = {};
    m_ToldGap.clear();
    m_PeerReadyEpoch = 0;
    m_LocalReadyEpoch = 0;
    m_HasRemoteOutfit = false;
}

void Session::KickPeer(const std::string& p_Reason, double p_Now) {
    if (m_Role != SessionRole::Host || !m_Conn || !m_PeerHandshaken)
        return;

    const std::string s_Name = m_PeerName;
    m_Conn->SendReliable(MsgType::Disconnect, Encode(MsgReject { p_Reason }));
    FlushTo(p_Now);
    DropPeer("You removed " + s_Name + ".");
}

void Session::Fail(const std::string& p_Reason) {
    Log(LogLevel::Warn, "net", "session ended: %s%s", p_Reason.c_str(), LinkSummary().c_str());
    ResetSceneState();
    m_Conn.reset();
    m_Socket.reset();
    m_Role = SessionRole::None;
    m_State = SessionState::Failed;
    m_Message = p_Reason;
    m_PeerStateAt = -1.0;
    m_PeerHandshaken = false;
    m_HasRemoteOutfit = false;
    m_World.Notify(p_Reason);
}

void Session::DropPeer(const std::string& p_Reason) {
    Log(LogLevel::Info, "net", "partner gone: %s%s", p_Reason.c_str(), LinkSummary().c_str());
    ResetSceneState();
    m_PeerScene = {};
    m_Conn.reset();
    m_State = SessionState::Listening;
    m_Message = p_Reason + " Waiting for a friend to join.";
    m_PeerStateAt = -1.0;
    m_PeerBusyUntil = 0.0;
    m_PeerName.clear();
    m_PeerGameVersion.clear();
    m_PeerHandshaken = false;
    m_PeerReadyEpoch = 0;
    m_HasRemoteOutfit = false;
    m_World.Notify(p_Reason);
}

void Session::ResetSceneState() {
    if (m_WasSynced)
        OnSyncChanged(false);

    m_WasSynced = false;
    m_RemoteAvatar.Clear();
    m_RemotePose.Clear();
    ResetVictim();
    m_HostNpcAlive.clear();
    m_DeadSince.clear();
    m_HostNpcs.clear();
    m_HostDead.clear();
    m_ClientNpcAlive.clear();
    m_KillRequested.clear();
    m_NpcSent.clear();
    m_KnownDown.clear();
    m_WantLife.clear();
    m_DownSeen.clear();
    m_UpSince.clear();
    m_WokeAt.clear();
    m_DeadKnown.clear();
    m_Doubted.clear();
    m_LifeOffSince.clear();
    m_LifeListAt = 0;
    m_PoseSent.clear();
    m_NpcCacheValid = false;
    m_ToldAboutMismatch = false;
}

void Session::OnLocalSceneLoaded() {
    ResetSceneState();
    m_Items.clear();
    m_LocalInScene = true;
    m_LocalSite = FreelancerSiteOf(m_World.CurrentScene().scene);

    if (m_Role == SessionRole::Host) {
        ++m_Epoch;

        if (m_Epoch == 0)
            ++m_Epoch;

        SendSceneInfo();

        if (!m_PeerScene.Empty() && !m_PeerScene.SameLocationAs(m_World.CurrentScene())) {
            m_World.Notify(m_PeerName + " is in " + LocationDisplayName(m_PeerScene.Location()) +
                ", a different location. Pick a location you both own.");
        }
    }
    else if (m_Role == SessionRole::Client) {
        m_LocalReadyEpoch = 0;
    }

    TellFreelancerGap();

    // Our load is done: the partner stops waiting.
    if (m_Conn && m_State == SessionState::Connected)
        m_Conn->SendReliable(MsgType::Busy, Encode(MsgBusy { 0 }));
}

void Session::OnLocalSceneUnloaded() {
    ResetSceneState();
    m_Items.clear();
    m_LocalInScene = false;
    m_LocalSite = FreelancerSite::None;

    if (m_Role == SessionRole::Host) {
        SendSceneInfo();
    }
    else if (m_Role == SessionRole::Client) {
        if (m_LocalReadyEpoch != 0) {
            SendSceneReady(0);
            m_LocalReadyEpoch = 0;
        }

        SendClientScene(); // back in the menus
    }
}

void Session::SendMissionEvent(const std::string& p_Name, const std::string& p_Json) {
    if (m_State != SessionState::Connected || !m_Conn)
        return;

    MsgMissionEvent s_Event { p_Name, p_Json.size() > kMaxEventJson ? p_Json.substr(0, kMaxEventJson) : p_Json };
    m_Conn->SendReliable(MsgType::MissionEvent, Encode(s_Event));
}

void Session::ClaimNpc(uint64_t p_Id, double p_Now, double p_Seconds, const char* p_Why) {
    if (p_Id == 0 || !IsSynced() || !m_Conn)
        return;

    p_Seconds = std::clamp(p_Seconds, 0.5, 120.0);
    const bool s_New = !Claimed(p_Id);
    double& s_Until = m_ClaimedUntil[p_Id];
    s_Until = std::max(s_Until, p_Now + p_Seconds);
    const bool s_Theirs = OwnerOf(p_Id) != MyOwner();

    // Client: the host hears of a new claim, and of one kept going before what it knows runs out.
    if (m_Role == SessionRole::Client) {
        double& s_Told = m_ClaimToldUntil[p_Id];

        if (s_New || s_Told < p_Now + 1.5 || s_Until > s_Told + 5.0) {
            const double s_For = std::clamp(s_Until - p_Now, 0.5, 120.0);
            m_Conn->SendReliable(MsgType::NpcClaim, Encode(MsgNpcClaim { m_Epoch, p_Id, static_cast<uint16_t>(s_For * 10.0) }));
            s_Told = s_Until;
        }
    }

    if (!s_New)
        return;

    ++m_LogCount.claims;
    Log(LogLevel::Debug, "npc", "%016llx %s%s (ours for %.0f s)", static_cast<unsigned long long>(p_Id), p_Why ? p_Why : "claimed",
        s_Theirs ? ": ours to run from now" : "", p_Seconds);

    // A puppet here: its own AI back at once, before the hit's reaction is decided.
    if (m_Puppeted.count(p_Id))
        ReconcilePuppets();

    // Host: the owners are looked at now, so the client's game hears straight away that this NPC
    // is ours (both games ran it until the next look).
    if (m_Role == SessionRole::Host && s_Theirs)
        m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);

    // Old claims go (a long fight keeps renewing its own).
    std::erase_if(m_ClaimedUntil, [&](const auto& p_Claim) { return p_Claim.second < p_Now - 10.0; });
    std::erase_if(m_ClaimToldUntil, [&](const auto& p_Claim) { return p_Claim.second < p_Now - 10.0; });
}

void Session::SendChat(const std::string& p_Text, bool p_Quick) {
    if (m_State != SessionState::Connected || !m_Conn || p_Text.empty())
        return;

    m_Conn->SendReliable(MsgType::Chat, Encode(MsgChat { static_cast<uint8_t>(p_Quick ? 1 : 0), p_Text.substr(0, kMaxChatLen) }));
}

void Session::SendMark(uint64_t p_Id, const Vec3& p_Pos, uint8_t p_Kind) {
    if (IsSynced())
        m_Conn->SendReliable(MsgType::Mark, Encode(MsgMark { m_Epoch, p_Id, p_Pos, p_Kind }));
}

void Session::NotifyBusy(double p_Now, uint16_t p_Seconds, uint8_t p_Stage, const std::string& p_Scene) {
    if (m_State != SessionState::Connected || !m_Conn)
        return;

    MsgBusy s_Busy { p_Seconds, p_Seconds == 0 ? static_cast<uint8_t>(LoadStage_None) : p_Stage, p_Seconds == 0 ? std::string() : p_Scene.substr(0, 256) };
    m_Conn->SendReliable(MsgType::Busy, Encode(s_Busy));
    FlushTo(p_Now); // now: the stall may come before the next tick
}

bool Session::Admit(RateGate& p_Gate, double p_Now, double p_PerSecond, double p_Burst) {
    if (p_Gate.Take(p_Now, p_PerSecond, p_Burst))
        return true;

    ++m_FloodDropped;

    if (p_Now - m_FloodToldAt > 30.0) {
        m_FloodToldAt = p_Now;
        m_World.Notify("Too many messages from " + (m_PeerName.empty() ? std::string("your partner") : m_PeerName) +
            " at once: some were left out.");
    }

    return false;
}

void Session::UpdatePlayerState(double p_Now) {
    if (!m_Conn)
        return;

    // Twice a second, and soon after a change (unreliable: a lost one is replaced by the next).
    const bool s_Changed = !(m_LocalState == m_LocalStateSent);

    if (p_Now < m_NextStateSend && !(s_Changed && p_Now - m_LastStateSend > 0.15))
        return;

    m_Conn->SendUnreliable(MsgType::PlayerState, Encode(m_LocalState));
    m_LocalStateSent = m_LocalState;
    m_LastStateSend = p_Now;
    m_NextStateSend = p_Now + 0.5;
}

bool Session::GetHostScene(SceneDesc& p_Out) const {
    if (m_Role != SessionRole::Client || m_State != SessionState::Connected || m_HostScene.Empty())
        return false;

    p_Out = m_HostScene;
    return true;
}

void Session::GetHostNpcs(std::vector<NpcState>& p_Out) const {
    for (const auto& [s_Id, s_Npc] : m_HostNpcs) {
        NpcState s_State = s_Npc;

        if (m_HostDead.count(s_Id))
            s_State.flags &= ~NpcFlag_Alive;

        p_Out.push_back(s_State);
    }
}

bool Session::RedirectFor(const SceneDesc& p_Loading, SceneDesc& p_Out) const {
    SceneDesc s_Host;

    if (!GetHostScene(s_Host) || s_Host.SameAs(p_Loading) || !s_Host.SameLocationAs(p_Loading))
        return false;

    // Out of a Freelancer mission the player's campaign would count it as abandoned, and into one
    // there is no campaign for it.
    if (s_Host.freelancer || p_Loading.freelancer)
        return false;

    p_Out = s_Host;
    return true;
}

SessionStatus Session::Status() const {
    SessionStatus s_Status;
    s_Status.role = m_Role;
    s_Status.state = m_State;
    s_Status.message = m_Message;
    s_Status.peerName = m_PeerName;
    s_Status.peerGameVersion = m_PeerGameVersion;
    s_Status.peerModVersion = m_PeerModVersion;
    s_Status.synced = IsSynced();
    s_Status.epoch = m_Epoch;
    s_Status.hostScene = m_Role == SessionRole::Client ? m_HostScene : SceneDesc {};
    s_Status.peerScene = m_Role == SessionRole::Host ? m_PeerScene : SceneDesc {};
    s_Status.npcsTracked = m_Role == SessionRole::Host ? m_HostNpcAlive.size() : m_HostNpcs.size();
    s_Status.posesReceived = m_PosesReceived;

    if (m_Conn) {
        s_Status.stats = m_Conn->Stats();
        s_Status.peerAddress = m_Conn->Remote().ToString();
    }

    s_Status.npcsPuppeted = m_Puppeted.size();
    s_Status.ownerCheck = m_OwnerCheck;
    s_Status.npcCheck = m_LastCheck;

    for (const auto& [s_Id, s_Owner] : m_NpcOwner)
        s_Status.npcsOwnedByClient += s_Owner == NpcOwner_Client ? 1 : 0;

    s_Status.peerBusy = m_PeerBusyUntil > m_LastTick;
    s_Status.peerPaused = m_PartnerPaused;
    s_Status.congested = m_Congested;
    s_Status.lostConnection = m_LostConnection;
    s_Status.playbackDelayMs = m_RemoteAvatar.Delay() * 1000.0;
    s_Status.sendKbps = m_SendKbps;
    s_Status.receiveKbps = m_ReceiveKbps;
    s_Status.livesRepaired = m_LivesRepaired;
    s_Status.itemsRepaired = m_ItemsRepaired;
    s_Status.livesPending = m_WantLife.size();
    s_Status.itemsTracked = m_Items.size();
    s_Status.lastRepair = m_LastRepair;
    s_Status.lastRepairAgo = m_LastRepairAt >= 0.0 ? m_TickNow - m_LastRepairAt : -1.0;

    if (s_Status.peerBusy) {
        s_Status.peerBusyStage = m_PeerBusyStage;
        s_Status.peerBusyScene = m_PeerBusyScene;
    }

    s_Status.peerStateKnown = m_State == SessionState::Connected && m_PeerStateAt >= 0.0 && m_LastTick - m_PeerStateAt < 3.0;

    if (s_Status.peerStateKnown)
        s_Status.peerState = m_PeerState;

    if (m_Conn && m_State == SessionState::Connected && m_Conn->HasReceived())
        s_Status.peerSilence = std::max(0.0, m_LastTick - m_Conn->LastReceiveTime());

    s_Status.floodDropped = m_FloodDropped;
    return s_Status;
}

bool Session::IsSynced() const {
    if (m_State != SessionState::Connected || !m_LocalInScene || m_Epoch == 0 || !m_World.IsInScene())
        return false;

    if (m_Role == SessionRole::Host)
        return m_PeerReadyEpoch == m_Epoch;

    return !m_HostScene.Empty() && m_LocalReadyEpoch == m_Epoch;
}

uint32_t Session::SyncedEpoch() const {
    return IsSynced() ? m_Epoch : 0;
}

void Session::Tick(double p_Now, float p_Dt) {
    m_TickNow = p_Now;

    if (m_Role == SessionRole::None) {
        // Cut off, and about to be tried again: what our player does meanwhile isn't forgotten.
        if (m_LostConnection)
            RecordItems();

        return;
    }

    // What our player changed, before the partner's word is read: a change of theirs to the same thing,
    // read first, was laid over ours in the world while the ledger had ours down as the later one.
    if (IsSynced())
        UpdateItems();
    else
        RecordItems(); // the partner is still loading, or away for a moment

    // A long gap since the last tick is our own stall (a load): what the partner sent meanwhile is
    // only being read now, so their silence isn't counted until it has been.
    if (m_LastTick >= 0.0 && p_Now - m_LastTick > c_StallGap)
        m_StallGraceUntil = p_Now + 3.0;

    m_LastTick = p_Now;
    m_NpcCacheValid = false;
    ReceivePackets(p_Now);
    m_LastTickAt = p_Now;

    if (m_Role == SessionRole::None)
        return;

    if (m_Role == SessionRole::Client && m_State == SessionState::Connecting &&
        p_Now - m_ConnectStart > m_Config.connectTimeout) {
        if (m_Conn && m_Conn->Remote().IsSteam())
            Fail("No answer from your friend through Steam. Check that their game is still hosting, and that they have this HITMAN Co-op version too.");
        else if (m_Conn && m_Conn->Remote().IsRelay())
            Fail("No answer from the host through the co-op server. Check the join code, and that the host's game is still hosting.");
        else
            Fail("No answer from the host. Check the address, and that the host forwarded UDP port " +
                std::to_string(m_Conn ? m_Conn->Remote().port : kDefaultPort) + " or that you share a VPN like Tailscale.");

        m_LostConnection = true; // no answer, not a refusal: worth another try if this host was reachable before
        return;
    }

    if (m_Conn) {
        const bool s_Handshaken = m_Role == SessionRole::Client || m_PeerHandshaken;
        const double s_Silence = p_Now - m_Conn->LastReceiveTime();

        if (m_Role == SessionRole::Host && !m_PeerHandshaken && p_Now - m_PeerAcceptedAt > c_HandshakeTimeout) {
            DropPeer("A connection attempt did not complete.");
        }
        else if (m_Conn->Overflowed()) {
            if (m_Role == SessionRole::Host)
                DropPeer("Connection to your friend was overloaded.");
            else {
                Fail("Connection to the host was overloaded.");
                m_LostConnection = true;
            }

            return;
        }
        else if (s_Handshaken && m_State == SessionState::Connected && m_Conn->HasReceived() &&
            s_Silence > m_Config.timeout && p_Now >= m_StallGraceUntil && p_Now >= m_PeerBusyUntil) {
            if (m_Role == SessionRole::Host)
                DropPeer(m_PeerName + " timed out.");
            else {
                Fail("Lost connection to the host.");
                m_LostConnection = true;
            }

            return;
        }
    }

    if (m_State == SessionState::Connected) {
        LogStats(p_Now);
        UpdateLink(p_Now);
        UpdatePlayerState(p_Now);
        UpdateScene();
        UpdateOutfit();
        UpdateSkeleton(p_Now);
        UpdateAvatar(p_Now);
        UpdateAlerts(p_Now);
        UpdateSharedNpcs(p_Now);
        SendNpcCheck(p_Now);
        UpdatePause();

        // Walking every actor in the level is the most expensive thing the mod does, so it runs at
        // npcScanRate instead of every frame. The client's blend uses the time since the last scan.
        m_NpcScanDt += p_Dt;

        if (p_Now >= m_NextNpcScan) {
            m_NextNpcScan = std::max(m_NextNpcScan + 1.0 / m_Config.npcScanRate, p_Now);

            if (m_Role == SessionRole::Host)
                UpdateNpcsHost(p_Now);
            else
                UpdateNpcsClient(std::min(m_NpcScanDt, 0.25f));

            UpdateLives(p_Now);

            m_NpcScanDt = 0.f;
        }
    }

    FlushTo(p_Now);
}

void Session::FlushTo(double p_Now) {
    if (!m_Conn || !m_Socket)
        return;

    m_OutScratch.clear();
    m_Conn->Flush(p_Now, m_OutScratch);

    for (const auto& s_Datagram : m_OutScratch)
        m_Socket->SendTo(m_Conn->Remote(), s_Datagram.data(), s_Datagram.size());
}

void Session::ReceivePackets(double p_Now) {
    uint8_t s_Buffer[2048];
    Endpoint s_From;

    for (int s_Guard = 0; s_Guard < 512 && m_Socket; ++s_Guard) {
        const int s_Size = m_Socket->RecvFrom(s_From, s_Buffer, sizeof(s_Buffer));

        if (s_Size < 0)
            break;

        if (!Connection::IsPacket(s_Buffer, static_cast<size_t>(s_Size)))
            continue;

        if (m_Role == SessionRole::Host) {
            if (!m_Conn) {
                m_Conn = std::make_unique<Connection>(s_From);
                m_PeerAcceptedAt = p_Now;
                m_PeerHandshaken = false;
            }
            else if (s_From != m_Conn->Remote()) {
                // Our partner, silent a while, is most likely this newcomer reconnecting from a new
                // address: make room (a partner who said they are loading keeps their place).
                if (p_Now - m_Conn->LastReceiveTime() > c_ReplaceSilence && p_Now >= m_PeerBusyUntil) {
                    DropPeer((m_PeerName.empty() ? std::string("Your friend") : m_PeerName) + " lost connection.");
                    m_Conn = std::make_unique<Connection>(s_From);
                    m_PeerAcceptedAt = p_Now;
                    m_PeerHandshaken = false;
                }
                else {
                    RejectStranger(s_From, "This session already has two players.");
                    continue;
                }
            }
        }
        else if (!m_Conn || s_From != m_Conn->Remote()) {
            continue;
        }

        // When it arrived, not when this frame got round to it: a slow frame here is no jitter on
        // the link. (Never before the last tick, which took everything there was.)
        m_ArrivedAt = std::clamp(p_Now - m_Socket->LastWaited(), std::min(m_LastTickAt, p_Now), p_Now);

        if (!m_Conn->Receive(s_Buffer, static_cast<size_t>(s_Size), m_ArrivedAt))
            continue;

        Message s_Msg;

        while (m_Conn && m_Conn->PopMessage(s_Msg))
            HandleMessage(s_Msg, p_Now);
    }
}

void Session::RejectStranger(const Endpoint& p_From, const std::string& p_Reason) {
    Connection s_Temp(p_From);
    s_Temp.SendReliable(MsgType::Reject, Encode(MsgReject { p_Reason }));

    std::vector<std::vector<uint8_t>> s_Out;
    s_Temp.Flush(0.0, s_Out);

    for (const auto& s_Datagram : s_Out)
        m_Socket->SendTo(p_From, s_Datagram.data(), s_Datagram.size());
}

// The safehouse is the player's own: its gear wall is what they own for good. Only the partner themself
// is let in there (who they are, where they stand, what they say), and only by this list: whatever is
// added to the protocol later stays out until it is put here.
bool Session::MayTouchOurs(MsgType p_Type) const {
    if (!IsFreelancer(m_LocalSite))
        return true;

    if (p_Type == MsgType::Item || p_Type == MsgType::ItemHashes)
        return m_LocalSite != FreelancerSite::Safehouse && !m_Config.freelancerOwnLoot;

    if (m_LocalSite != FreelancerSite::Safehouse)
        return true;

    switch (p_Type) {
        case MsgType::Hello:
        case MsgType::Welcome:
        case MsgType::Reject:
        case MsgType::Disconnect:
        case MsgType::SceneInfo:
        case MsgType::SceneReady:
        case MsgType::AvatarState:
        case MsgType::Outfit:
        case MsgType::MissionEvent: // each by its name, below
        case MsgType::Pose:
        case MsgType::Skeleton:
        case MsgType::Pause:
        case MsgType::Chat:
        case MsgType::Mark:
        case MsgType::Busy:
        case MsgType::PlayerState:
        case MsgType::Freelancer:
        case MsgType::FreelancerPlan:
            return true;
        default:
            return false;
    }
}

bool Session::MayTouchOurs(const std::string& p_Event) const {
    if (!IsFreelancer(m_LocalSite))
        return true;

    if (m_LocalSite != FreelancerSite::Safehouse)
        return p_Event != "Coop_ItemSpawn" || !m_Config.freelancerOwnLoot;

    static constexpr const char* c_Teamwork[] = { "Coop_Ping", "Coop_Ready", "Coop_ReadyCheck", "Coop_ComeHere", "Coop_Countdown", "Coop_Signal" };
    return std::any_of(std::begin(c_Teamwork), std::end(c_Teamwork), [&](const char* p_Name) { return p_Event == p_Name; });
}

void Session::HandleMessage(const Message& p_Msg, double p_Now) {
    // Until the handshake is done, only handshake messages count.
    if (m_Role == SessionRole::Host && !m_PeerHandshaken && p_Msg.type != MsgType::Hello)
        return;

    if (m_Role == SessionRole::Client && m_State == SessionState::Connecting && p_Msg.type != MsgType::Welcome &&
        p_Msg.type != MsgType::Reject)
        return;

    // Overtaken on the way: only streams that carry their own time (each value is placed on the
    // sender's timeline, older ones than held are dropped there) take it. A player's state or the
    // alerts would go back to what they were.
    if (p_Msg.late && p_Msg.type != MsgType::NpcSnapshot && p_Msg.type != MsgType::NpcPose && p_Msg.type != MsgType::Pose &&
        p_Msg.type != MsgType::AvatarState && p_Msg.type != MsgType::VictimPose && p_Msg.type != MsgType::NpcCheck)
        return;

    if (!MayTouchOurs(p_Msg.type))
        return;

    switch (p_Msg.type) {
        case MsgType::Hello: {
            MsgHello s_Hello;

            if (m_Role == SessionRole::Host && Decode(p_Msg.payload, s_Hello))
                HandleHello(s_Hello, p_Now);

            break;
        }

        case MsgType::Welcome: {
            MsgWelcome s_Welcome;

            if (m_Role != SessionRole::Client || m_State != SessionState::Connecting || !Decode(p_Msg.payload, s_Welcome))
                break;

            m_State = SessionState::Connected;
            m_PeerName = s_Welcome.hostName;
            m_PeerGameVersion = s_Welcome.gameVersion;
            m_PeerModVersion = s_Welcome.modVersion;
            m_ConnectedAt = p_Now;
            m_NextStatsLog = p_Now + 10.0;
            m_LogCount = {};
            SendFreelancerPlan();
            Log(LogLevel::Info, "net", "connected to host '%s' in %.1f s: mod %s, game %s (ours %s)", m_PeerName.c_str(),
                p_Now - m_ConnectStart, s_Welcome.modVersion.c_str(), s_Welcome.gameVersion.c_str(), m_Config.gameVersion.c_str());
            m_Message = "Connected to " + m_PeerName + ".";
            m_World.Notify("Connected to " + m_PeerName + ".");

            if (VersionsDiffer(s_Welcome.gameVersion, m_Config.gameVersion)) {
                m_World.Notify("Game versions differ (host " + s_Welcome.gameVersion + ", you " + m_Config.gameVersion +
                    "). Some NPCs may not sync.");
            }

            break;
        }

        case MsgType::Reject: {
            MsgReject s_Reject;

            if (m_Role == SessionRole::Client && Decode(p_Msg.payload, s_Reject))
                Fail("The host refused the connection: " + s_Reject.reason);

            break;
        }

        case MsgType::Disconnect: {
            MsgReject s_Bye;
            Decode(p_Msg.payload, s_Bye);

            if (m_Role == SessionRole::Host)
                DropPeer(m_PeerName + " left (" + s_Bye.reason + ").");
            else
                Fail("The host ended the session (" + s_Bye.reason + ").");

            break;
        }

        case MsgType::SceneInfo: {
            MsgSceneInfo s_Info;

            if (!Decode(p_Msg.payload, s_Info))
                break;

            if (m_Role == SessionRole::Host) {
                // The client is somewhere other than our mission.
                const bool s_Changed = !s_Info.scene.SameAs(m_PeerScene);
                m_PeerScene = s_Info.scene;

                if (s_Changed && !m_PeerScene.Empty() && m_LocalInScene) {
                    const SceneDesc s_Mine = m_World.CurrentScene();

                    if (!m_PeerScene.SameLocationAs(s_Mine)) {
                        m_World.Notify(m_PeerName + " is in " + LocationDisplayName(m_PeerScene.Location()) + " and you are in " +
                            LocationDisplayName(s_Mine.Location()) + ". Pick a location you both own.");
                    }
                    else if (m_PeerScene.DiffersInDifficulty(s_Mine)) {
                        m_World.Notify(m_PeerName + " started this mission on a different difficulty. They have to start it again on yours.");
                    }

                    TellFreelancerGap();
                }

                break;
            }

            if (m_Role != SessionRole::Client)
                break;

            if (s_Info.epoch != m_Epoch || !s_Info.scene.SameAs(m_HostScene)) {
                ResetSceneState();
                m_Epoch = s_Info.epoch;
                m_HostScene = s_Info.scene;

                if (m_LocalReadyEpoch != 0) {
                    SendSceneReady(0);
                    m_LocalReadyEpoch = 0;
                }

                if (m_HostScene.Empty()) {
                    m_World.Notify(m_PeerName + " is in the menus.");
                }
                else {
                    const std::string s_Where = LocationDisplayName(m_HostScene.Location());
                    m_World.Notify(m_HostScene.freelancer ?
                        m_PeerName + " is in their Freelancer campaign (" + s_Where + "). Travel there from your own safehouse to play it together." :
                        m_PeerName + " started a mission in " + s_Where + ". Start any mission in " + s_Where + " to join them.");
                    TellFreelancerGap();
                }
            }

            break;
        }

        case MsgType::SceneReady: {
            MsgSceneReady s_Ready;

            if (m_Role == SessionRole::Host && Decode(p_Msg.payload, s_Ready)) {
                // Not while ours is reloading too (a restart takes both out of the mission a moment).
                if (s_Ready.epoch == 0 && m_PeerReadyEpoch != 0 && m_PeerReadyEpoch == m_Epoch && m_LocalInScene && m_World.IsInScene())
                    m_World.Notify(m_PeerName + " left the mission.");

                m_PeerReadyEpoch = s_Ready.epoch;

                if (s_Ready.epoch != 0)
                    m_PeerScene = {};
            }

            break;
        }

        case MsgType::AvatarState: {
            MsgAvatarState s_State;

            if (Decode(p_Msg.payload, s_State) && IsSynced() && s_State.epoch == m_Epoch) {
                m_RemoteAvatar.Push(m_ArrivedAt, s_State.timeMs, s_State.xf);

                if (!p_Msg.late) {
                    m_RemoteAvatarLast = s_State.xf;
                    m_RemoteSight = s_State.sight;
                    m_HaveRemoteAvatar = true;
                }
            }

            break;
        }

        case MsgType::Pose: {
            MsgPose s_Pose;

            if (Decode(p_Msg.payload, s_Pose) && IsSynced() && s_Pose.epoch == m_Epoch) {
                m_RemotePose.Push(m_ArrivedAt, s_Pose.timeMs, s_Pose.pose);
                ++m_PosesReceived;
            }

            break;
        }

        case MsgType::VictimPose: {
            MsgVictimPose s_Victim;

            if (Decode(p_Msg.payload, s_Victim) && IsSynced() && s_Victim.body.epoch == m_Epoch && (!p_Msg.late || s_Victim.id == m_VictimId)) {
                // A different NPC: start its playback afresh rather than blending between two.
                if (s_Victim.id != m_VictimId) {
                    ResetVictim();
                    m_VictimId = s_Victim.id;
                }

                m_VictimXf.Push(m_ArrivedAt, s_Victim.body.timeMs, s_Victim.xf);
                m_VictimPose.Push(m_ArrivedAt, s_Victim.body.timeMs, s_Victim.body.pose);

                if (!p_Msg.late)
                    m_VictimFlags = s_Victim.flags;
                m_VictimLastReceive = p_Now;

                // The client's 47 on a standing NPC: the client's game runs it (unless our 47 is
                // on it too: then ours does, see UpdateSharedNpcs).
                if (m_Role == SessionRole::Host && (s_Victim.flags & NpcFlag_Alive) && !(s_Victim.flags & NpcFlag_Pacified))
                    m_ClientChasedUntil[s_Victim.id] = p_Now + 1.5;
            }

            break;
        }

        case MsgType::Skeleton: {
            MsgSkeleton s_Skeleton;

            if (Decode(p_Msg.payload, s_Skeleton))
                m_World.SetRemoteSkeleton(s_Skeleton.parents);

            break;
        }

        case MsgType::Outfit: {
            MsgOutfit s_Outfit;

            if (!Decode(p_Msg.payload, s_Outfit))
                break;

            m_RemoteOutfit = s_Outfit.outfit;
            m_HasRemoteOutfit = true;

            if (IsSynced())
                m_World.SetRemoteOutfit(m_RemoteOutfit);

            break;
        }

        case MsgType::NpcSnapshot: {
            MsgNpcSnapshot s_Snapshot;

            if (!Decode(p_Msg.payload, s_Snapshot) || s_Snapshot.epoch != m_Epoch || !IsSynced())
                break;

            ++m_LogCount.snapshotsIn;
            m_LogCount.npcsIn += static_cast<uint32_t>(s_Snapshot.npcs.size());

            for (const auto& s_Npc : s_Snapshot.npcs) {
                // (A late one's state is older than what we have: only its position is placed.)
                if (m_Role == SessionRole::Client && !p_Msg.late)
                    m_HostNpcs[s_Npc.id] = s_Npc;

                // Only NPCs the sender runs are in it; one we took over since is ours to move.
                if (OwnerOf(s_Npc.id) != MyOwner()) {
                    auto& s_Puppet = m_Puppets[s_Npc.id];
                    s_Puppet.xf.Push(m_ArrivedAt, s_Snapshot.timeMs, s_Npc.xf);
                    s_Puppet.lastData = p_Now;
                }
            }

            break;
        }

        case MsgType::NpcCheck: {
            MsgNpcCheck s_Check;

            if (Decode(p_Msg.payload, s_Check) && s_Check.epoch == m_Epoch && IsSynced())
                OnNpcCheck(s_Check, p_Now);

            break;
        }

        case MsgType::Restart: {
            MsgRestart s_Restart;

            // Only the mission we were in together: the same map is not enough, two missions share it
            // (their story mission would restart our contract). Never Freelancer: that can't be
            // restarted, only lost.
            if (Decode(p_Msg.payload, s_Restart) && m_World.IsInScene() && m_World.CurrentScene().scene == s_Restart.scene &&
                m_TogetherIn.SameAs(m_World.CurrentScene()) && !m_World.CurrentScene().freelancer) {
                m_World.Notify(m_PeerName + " restarted the mission.");
                m_World.RestartMission();
            }

            break;
        }

        case MsgType::Busy: {
            MsgBusy s_Busy;

            if (Decode(p_Msg.payload, s_Busy)) {
                m_PeerBusyUntil = s_Busy.seconds == 0 ? 0.0 : p_Now + std::min<double>(s_Busy.seconds, m_Config.busyGraceMax);
                m_PeerBusyStage = s_Busy.seconds == 0 ? static_cast<uint8_t>(LoadStage_None) : s_Busy.stage;
                m_PeerBusyScene = s_Busy.seconds == 0 ? std::string() : s_Busy.scene;
            }

            break;
        }

        case MsgType::Chat: {
            MsgChat s_Chat;

            // At most 8 at once, then one a second.
            if (Decode(p_Msg.payload, s_Chat) && !s_Chat.text.empty() && Admit(m_ChatGate, p_Now, 1.0, 8.0))
                m_World.OnPeerChat(s_Chat.text, s_Chat.quick != 0);

            break;
        }

        case MsgType::Mark: {
            MsgMark s_Mark;

            if (Decode(p_Msg.payload, s_Mark) && s_Mark.epoch == m_Epoch && IsSynced() &&
                (s_Mark.kind == MarkKind_Remove || Admit(m_MarkGate, p_Now, 1.5, 5.0)))
                m_World.OnPeerMark(s_Mark.id, s_Mark.pos, s_Mark.kind);

            break;
        }

        case MsgType::NpcKnockedOut: {
            MsgNpcDied s_Down;

            if (!Decode(p_Msg.payload, s_Down) || s_Down.epoch != m_Epoch || !IsSynced() || !m_KnownDown.insert(s_Down.id).second)
                break;

            // A body isn't a puppet: it lies where it fell here (a drag comes as the partner's victim).
            if (m_Puppeted.erase(s_Down.id)) {
                m_World.ClearNpcPose(s_Down.id);
                m_World.SetNpcPuppet(s_Down.id, false);
                m_Puppets.erase(s_Down.id);
            }

            WantLife(s_Down.id, NpcLife::Down, "knocked out in the partner's game");
            break;
        }

        case MsgType::NpcWoke: {
            MsgNpcDied s_Up;

            if (Decode(p_Msg.payload, s_Up) && s_Up.epoch == m_Epoch && IsSynced())
                OnNpcWoke(s_Up.id);

            break;
        }

        case MsgType::NpcDoubt: {
            MsgNpcDied s_Doubt;

            if (Decode(p_Msg.payload, s_Doubt) && s_Doubt.epoch == m_Epoch && IsSynced())
                OnNpcDoubt(s_Doubt.id);

            break;
        }

        case MsgType::NpcLives: {
            MsgNpcLives s_Lives;

            if (Decode(p_Msg.payload, s_Lives) && s_Lives.epoch == m_Epoch && IsSynced())
                OnNpcLives(s_Lives, p_Now);

            break;
        }

        case MsgType::ItemHashes: {
            MsgItemHashes s_Hashes;

            if (Decode(p_Msg.payload, s_Hashes) && s_Hashes.epoch == m_Epoch && IsSynced())
                OnItemHashes(s_Hashes);

            break;
        }

        case MsgType::FreelancerPlan: {
            MsgFreelancerPlan s_Plan;

            if (Decode(p_Msg.payload, s_Plan))
                OnFreelancerPlan(std::move(s_Plan.plan));

            break;
        }

        case MsgType::Freelancer: {
            MsgFreelancer s_Campaign;

            if (m_Role == SessionRole::Client && Decode(p_Msg.payload, s_Campaign))
                m_HostFreelancer = s_Campaign.inputs;

            break;
        }

        case MsgType::PlayerState: {
            MsgPlayerState s_State;

            if (Decode(p_Msg.payload, s_State)) {
                m_PeerState = s_State;
                m_PeerStateAt = p_Now;
            }

            break;
        }

        case MsgType::Pause: {
            MsgPause s_Pause;

            if (Decode(p_Msg.payload, s_Pause) && IsSynced() && (s_Pause.paused != 0) != m_PartnerPaused) {
                m_PartnerPaused = s_Pause.paused != 0;
                m_World.SetPartnerPaused(m_PartnerPaused);
                m_World.Notify(m_PartnerPaused ? m_PeerName + " paused the game." : m_PeerName + " is back.");
            }

            break;
        }

        case MsgType::NpcOwners: {
            MsgNpcOwners s_Owners;

            if (m_Role == SessionRole::Client && Decode(p_Msg.payload, s_Owners) && s_Owners.epoch == m_Epoch && IsSynced())
                SetOwners(s_Owners.owners);

            break;
        }

        case MsgType::NpcPose: {
            MsgNpcPose s_Pose;

            if (!Decode(p_Msg.payload, s_Pose) || s_Pose.epoch != m_Epoch || !IsSynced() || OwnerOf(s_Pose.id) == MyOwner())
                break;

            auto& s_Puppet = m_Puppets[s_Pose.id];

            // Older than one already laid down (packets overtake each other): its changes are stale.
            if (s_Puppet.hasPoseTime && static_cast<int32_t>(s_Pose.timeMs - s_Puppet.poseTimeMs) <= 0)
                break;

            // Changes to a pose we haven't got (its full one lost, or the NPC new to us): wait for
            // the next full one.
            if (!s_Pose.ApplyTo(s_Puppet.poseNow)) {
                ++m_LogCount.posesWaiting;
                break;
            }

            s_Puppet.poseTimeMs = s_Pose.timeMs;
            s_Puppet.hasPoseTime = true;
            s_Puppet.pose.Push(m_ArrivedAt, s_Pose.timeMs, s_Puppet.poseNow);
            s_Puppet.lastPose = p_Now;
            ++m_LogCount.posesIn;
            break;
        }

        case MsgType::NpcDied: {
            MsgNpcDied s_Died;

            if (m_Role == SessionRole::Client && Decode(p_Msg.payload, s_Died) && s_Died.epoch == m_Epoch) {
                m_HostDead.insert(s_Died.id);
                m_DeadKnown.insert(s_Died.id);
                WantLife(s_Died.id, NpcLife::Dead, "dead in the host's game");
                Log(LogLevel::Debug, "npc", "host says %016llx is dead", static_cast<unsigned long long>(s_Died.id));
            }

            break;
        }

        case MsgType::NpcKillRequest: {
            MsgNpcDied s_Request;

            if (m_Role != SessionRole::Host || !Decode(p_Msg.payload, s_Request) || s_Request.epoch != m_Epoch ||
                !IsSynced())
                break;

            // The death is then announced back by UpdateNpcsHost.
            m_DeadKnown.insert(s_Request.id);

            if (const auto s_It = m_HostNpcAlive.find(s_Request.id); s_It == m_HostNpcAlive.end() || s_It->second) {
                Log(LogLevel::Debug, "npc", "client killed %016llx: killed here too", static_cast<unsigned long long>(s_Request.id));
                WantLife(s_Request.id, NpcLife::Dead, "killed in the client's game");
            }
            else
                Log(LogLevel::Debug, "npc", "client asked to kill %016llx, which isn't alive here", static_cast<unsigned long long>(s_Request.id));

            break;
        }

        case MsgType::Alerts: {
            MsgAlerts s_Alerts;

            if (Decode(p_Msg.payload, s_Alerts) && s_Alerts.epoch == m_Epoch && IsSynced()) {
                m_World.ApplyPeerAlerts(s_Alerts.alerts);

                if (m_Role == SessionRole::Host)
                    for (const auto& s_Alert : s_Alerts.alerts)
                        if (s_Alert.tension >= c_ChasingTension)
                            m_ClientChasedUntil[s_Alert.id] = p_Now + 2.0;
            }

            break;
        }

        case MsgType::Item: {
            MsgItem s_Item;

            if (Decode(p_Msg.payload, s_Item) && s_Item.epoch == m_Epoch && IsSynced())
                OnPeerItem(s_Item, p_Now);

            break;
        }

        case MsgType::NpcClaim: {
            MsgNpcClaim s_Claim;

            // The client's game has a reason to run this one (its 47 hit it, or it is looking into
            // something only that game knows of): the client's game runs it that long (as for a
            // takedown), unless our own 47 is on it too.
            if (m_Role == SessionRole::Host && Decode(p_Msg.payload, s_Claim) && s_Claim.epoch == m_Epoch && IsSynced()) {
                double& s_Until = m_ClientChasedUntil[s_Claim.id];
                s_Until = std::max(s_Until, p_Now + std::clamp(s_Claim.tenths / 10.0, 0.5, 120.0));
                m_NextOwnerCheck = std::min(m_NextOwnerCheck, p_Now);
                Log(LogLevel::Debug, "npc", "%016llx claimed by the client's game for %.1f s", static_cast<unsigned long long>(s_Claim.id),
                    s_Claim.tenths / 10.0);
            }

            break;
        }

        case MsgType::MissionEvent: {
            MsgMissionEvent s_Event;

            // A big explosion is a burst of kills: 60 at once, then 15 a second.
            if (Decode(p_Msg.payload, s_Event) && MayTouchOurs(s_Event.name) && Admit(m_EventGate, p_Now, 15.0, 60.0))
                m_World.OnPeerMissionEvent(s_Event.name, s_Event.json);

            break;
        }

        default:
            break;
    }
}

void Session::HandleHello(const MsgHello& p_Hello, double p_Now) {
    if (m_PeerHandshaken)
        return;

    std::string s_Reason;

    if (p_Hello.protocol != kProtocolVersion) {
        // The player's words first (versions as they see them), the protocol numbers after.
        s_Reason = "Different HITMAN Co-op versions: the host has " + m_Config.modVersion + ", you have " +
            (p_Hello.modVersion.empty() ? std::string("an older one") : p_Hello.modVersion) +
            ". Both players need the same version: get it from the HITMAN Co-op Discord or GitHub page and run its setup (mod protocol " +
            std::to_string(kProtocolVersion) + " vs " + std::to_string(p_Hello.protocol) + ").";
    }
    else if (!m_Config.allowGameVersionMismatch && p_Hello.gameVersion != m_Config.gameVersion) {
        s_Reason = "Game version mismatch (host " + m_Config.gameVersion + ", you " + p_Hello.gameVersion + ").";
    }

    if (!s_Reason.empty()) {
        Log(LogLevel::Warn, "net", "refused '%s' (mod %s, protocol %u, game %s): %s", p_Hello.playerName.c_str(),
            p_Hello.modVersion.c_str(), p_Hello.protocol, p_Hello.gameVersion.c_str(), s_Reason.c_str());
        m_Conn->SendReliable(MsgType::Reject, Encode(MsgReject { s_Reason }));
        FlushTo(p_Now);
        DropPeer("Refused " + p_Hello.playerName + ": " + s_Reason);
        return;
    }

    MsgWelcome s_Welcome;
    s_Welcome.hostName = m_Config.playerName;
    s_Welcome.gameVersion = m_Config.gameVersion;
    s_Welcome.modVersion = m_Config.modVersion;
    m_Conn->SendReliable(MsgType::Welcome, Encode(s_Welcome));

    m_PeerHandshaken = true;
    m_PeerName = p_Hello.playerName.empty() ? "Your friend" : p_Hello.playerName;
    m_PeerGameVersion = p_Hello.gameVersion;
    m_PeerModVersion = p_Hello.modVersion;
    m_PeerReadyEpoch = 0;
    m_State = SessionState::Connected;
    m_Message = m_PeerName + " joined.";
    m_ConnectedAt = p_Now;
    m_NextStatsLog = p_Now + 10.0;
    m_LogCount = {};
    Log(LogLevel::Info, "net", "'%s' joined from %s: mod %s, game %s (ours %s)", m_PeerName.c_str(),
        m_Conn->Remote().ToString().c_str(), p_Hello.modVersion.c_str(), p_Hello.gameVersion.c_str(), m_Config.gameVersion.c_str());
    m_World.Notify(m_PeerName + " joined.");

    if (VersionsDiffer(p_Hello.gameVersion, m_Config.gameVersion)) {
        m_World.Notify("Game versions differ (you " + m_Config.gameVersion + ", " + m_PeerName + " " +
            p_Hello.gameVersion + "). Some NPCs may not sync.");
    }

    SendSceneInfo();
    SendFreelancer();
    SendFreelancerPlan();
}

void Session::SetFreelancer(const FreelancerInputs& p_Inputs) {
    if (!p_Inputs.Valid())
        return;

    m_OwnFreelancer = p_Inputs;
    SendFreelancer();
}

void Session::SetFreelancerPlan(const FreelancerPlan& p_Plan) {
    if (p_Plan == m_OwnPlan || !p_Plan.Valid())
        return;

    m_OwnPlan = p_Plan;
    SendFreelancerPlan();
}

void Session::SendFreelancerPlan() {
    if (m_Conn && m_State == SessionState::Connected && (m_Role == SessionRole::Client || m_PeerHandshaken))
        m_Conn->SendReliable(MsgType::FreelancerPlan, Encode(MsgFreelancerPlan { m_OwnPlan }));
}

void Session::OnFreelancerPlan(FreelancerPlan p_Plan) {
    // Drawn as it is: plain letters only, whatever the other game sent.
    for (std::string* s_Text : { &p_Plan.campaign, &p_Plan.destination, &p_Plan.leader })
        *s_Text = GameEvents::PlainText(*s_Text, FreelancerPlan::kMaxText);

    const FreelancerPlan s_Before = std::move(m_PeerPlan);
    m_PeerPlan = std::move(p_Plan);

    if (m_PeerPlan.site != FreelancerSite::Safehouse)
        return;

    if (!m_PeerPlan.destination.empty() && m_PeerPlan.destination != s_Before.destination)
        m_World.Notify(m_PeerPlan.destination == m_OwnPlan.destination ? "You are both travelling to " + m_PeerPlan.destination + "." :
            m_PeerName + " is getting ready to travel to " + m_PeerPlan.destination + ". Pick the same place to meet them there.");
    else if (s_Before.site != FreelancerSite::Safehouse)
        m_World.Notify(m_PeerName + " is in their Freelancer safehouse.");
}

// Both in Freelancer at the same place, one in a showdown and one not: two different scenes, so they
// don't meet. Said once, or it looks like co-op not working.
void Session::TellFreelancerGap() {
    const SceneDesc& s_Theirs = m_Role == SessionRole::Host ? m_PeerScene : m_HostScene;

    if (!m_LocalInScene || s_Theirs.Empty())
        return;

    const SceneDesc s_Mine = m_World.CurrentScene();
    const FreelancerSite s_A = FreelancerSiteOf(s_Mine.scene), s_B = FreelancerSiteOf(s_Theirs.scene);

    if (!IsFreelancer(s_A) || !IsFreelancer(s_B) || s_A == s_B || !s_Mine.SameLocationAs(s_Theirs) || m_ToldGap == s_Mine.scene + s_Theirs.scene)
        return;

    m_ToldGap = s_Mine.scene + s_Theirs.scene;
    m_World.Notify(s_B == FreelancerSite::Showdown ? m_PeerName + " is on a showdown here and you are on an ordinary mission: the game sets the place up differently, so you can't meet." :
        m_PeerName + " is on an ordinary mission here and you are on a showdown: the game sets the place up differently, so you can't meet.");
}

void Session::SendFreelancer() {
    if (m_Role == SessionRole::Host && m_State == SessionState::Connected && m_Conn && m_PeerHandshaken && m_OwnFreelancer)
        m_Conn->SendReliable(MsgType::Freelancer, Encode(MsgFreelancer { *m_OwnFreelancer }));
}

void Session::SendSceneInfo() {
    if (m_Role != SessionRole::Host || m_State != SessionState::Connected || !m_Conn || !m_PeerHandshaken)
        return;

    MsgSceneInfo s_Info;
    s_Info.epoch = m_Epoch;

    if (m_LocalInScene)
        s_Info.scene = m_World.CurrentScene();

    m_Conn->SendReliable(MsgType::SceneInfo, Encode(s_Info));
}

// Client to host: "I'm in this mission, not yours", so the host can see why nobody is syncing.
void Session::SendClientScene() {
    if (m_Role != SessionRole::Client || m_State != SessionState::Connected || !m_Conn)
        return;

    MsgSceneInfo s_Info;
    s_Info.epoch = 0;

    if (m_LocalInScene && m_World.IsInScene())
        s_Info.scene = m_World.CurrentScene();

    m_Conn->SendReliable(MsgType::SceneInfo, Encode(s_Info));
}

void Session::SendSceneReady(uint32_t p_Epoch) {
    if (m_Conn && m_State == SessionState::Connected)
        m_Conn->SendReliable(MsgType::SceneReady, Encode(MsgSceneReady { p_Epoch }));
}

void Session::UpdateScene() {
    if (m_Role == SessionRole::Client && m_LocalInScene && m_World.IsInScene() && !m_HostScene.Empty()) {
        if (m_World.CurrentScene().SameAs(m_HostScene)) {
            if (m_LocalReadyEpoch != m_Epoch) {
                m_LocalReadyEpoch = m_Epoch;
                SendSceneReady(m_Epoch);
            }
        }
        else if (!m_ToldAboutMismatch) {
            m_ToldAboutMismatch = true;
            const SceneDesc s_Mine = m_World.CurrentScene();
            const std::string s_There = LocationDisplayName(m_HostScene.Location());

            if (s_Mine.DiffersInDifficulty(m_HostScene)) {
                m_World.Notify("You and " + m_PeerName + " picked different difficulties. Go back to the menu and start the mission "
                    "again on the same difficulty as them.");
            }
            else if (s_Mine.SameLocationAs(m_HostScene)) {
                m_World.Notify("You are in a different mission from " + m_PeerName + ". Go back to the menu and start any mission in " +
                    s_There + " to follow them.");
            }
            else {
                m_World.Notify("You are in " + LocationDisplayName(s_Mine.Location()) + " and " + m_PeerName + " is in " + s_There +
                    ". You can only play together at a location you both own.");
            }

            SendClientScene();
        }
    }

    const bool s_Synced = IsSynced();

    if (s_Synced != m_WasSynced) {
        m_WasSynced = s_Synced;
        OnSyncChanged(s_Synced);
    }
}

void Session::OnSyncChanged(bool p_Synced) {
    if (p_Synced) {
        m_TogetherIn = m_World.CurrentScene();
        m_HasLocalOutfitSent = false;
        m_HasLocalSkeletonSent = false;
        m_NextAvatarSend = 0.0;
        m_NextNpcSend = 0.0;

        if (m_HasRemoteOutfit)
            m_World.SetRemoteOutfit(m_RemoteOutfit);

        ResendItems();
        Log(LogLevel::Info, "sync", "together in the mission (epoch %u, %s)", m_Epoch, m_World.CurrentScene().scene.c_str());
        m_World.Notify("Co-op active: " + m_PeerName + " is in the mission with you.");
        return;
    }

    Log(LogLevel::Info, "sync", "no longer together in a mission (epoch %u): %zu puppets released", m_Epoch, m_Puppeted.size());

    if (m_RemoteAvatarShown) {
        m_World.HideRemoteAvatar();
        m_RemoteAvatarShown = false;
    }

    m_World.ResetItems();
    m_World.ApplyPeerAlerts({});
    ReleasePuppets();

    // Never left paused by a partner who is gone; their next pause is told again.
    if (m_PartnerPaused)
        m_World.SetPartnerPaused(false);

    m_PartnerPaused = false;
    m_SentPause = false;

    m_RemoteAvatar.Clear();
    m_RemotePose.Clear();
    ResetVictim();
    m_HostNpcs.clear();
    m_NpcSent.clear();
    m_CheckIn = {};
    m_LastCheck = {};
}

void Session::UpdateOutfit() {
    if (!IsSynced())
        return;

    OutfitDesc s_Outfit;

    if (!m_World.GetLocalOutfit(s_Outfit))
        return;

    if (!m_HasLocalOutfitSent || s_Outfit != m_LastSentOutfit) {
        m_Conn->SendReliable(MsgType::Outfit, Encode(MsgOutfit { s_Outfit }));
        m_LastSentOutfit = s_Outfit;
        m_HasLocalOutfitSent = true;
    }
}

void Session::UpdateSkeleton(double p_Now) {
    // A few times a second: an outfit change can bring another skeleton a moment after the outfit.
    if (!IsSynced() || p_Now < m_NextSkeletonCheck)
        return;

    m_NextSkeletonCheck = p_Now + 0.25;
    m_SkeletonScratch.clear();

    if (!m_World.GetLocalSkeleton(m_SkeletonScratch) || m_SkeletonScratch.empty())
        return;

    if (!m_HasLocalSkeletonSent || m_SkeletonScratch != m_LastSentSkeleton) {
        m_Conn->SendReliable(MsgType::Skeleton, Encode(MsgSkeleton { m_SkeletonScratch }));
        m_LastSentSkeleton = m_SkeletonScratch;
        m_HasLocalSkeletonSent = true;
    }
}

void Session::UpdateAvatar(double p_Now) {
    if (!IsSynced())
        return;

    if (p_Now >= m_NextAvatarSend) {
        MsgAvatarState s_State;
        s_State.epoch = m_Epoch;
        s_State.timeMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));

        if (m_World.GetLocalAvatar(s_State.xf)) {
            if (!m_World.GetLocalSight(s_State.sight))
                s_State.sight = {};

            m_Conn->SendUnreliable(MsgType::AvatarState, Encode(s_State));

            // The pose goes with the same timestamp, so both play back in step.
            MsgPose s_Pose;
            s_Pose.epoch = m_Epoch;
            s_Pose.timeMs = s_State.timeMs;

            if (m_World.GetLocalPose(s_Pose.pose))
                m_Conn->SendUnreliable(MsgType::Pose, Encode(s_Pose));

            m_VictimSend.body.epoch = m_Epoch;
            m_VictimSend.body.timeMs = s_State.timeMs;

            if (m_World.GetLocalVictim(m_VictimSend.id, m_VictimSend.xf, m_VictimSend.body.pose, m_VictimSend.flags)) {
                m_Conn->SendUnreliable(MsgType::VictimPose, Encode(m_VictimSend));

                // Standing (not yet down): ours to run while we are on it.
                if ((m_VictimSend.flags & NpcFlag_Alive) && !(m_VictimSend.flags & NpcFlag_Pacified)) {
                    const bool s_New = m_VictimSend.id != m_ContactId || !InContact(m_ContactId);
                    m_ContactId = m_VictimSend.id;
                    m_ContactUntil = p_Now + 1.5;

                    if (s_New && m_Role == SessionRole::Client)
                        ReconcilePuppets();
                }
            }
        }

        m_NextAvatarSend = std::max(m_NextAvatarSend + m_Config.avatarInterval, p_Now);
    }

    PlayPair(m_RemoteAvatar, m_RemotePose);
    PlayPair(m_VictimXf, m_VictimPose);
    Transform s_Xf;

    if (m_RemoteAvatar.Sample(p_Now, s_Xf)) {
        m_World.ShowRemoteAvatar(s_Xf);
        m_RemoteAvatarShown = true;

        if (m_RemotePose.Sample(p_Now, m_PoseScratch))
            m_World.ShowRemotePose(m_PoseScratch);
    }

    // The partner's takedown victim, played back on the same delay as the partner.
    if (m_VictimId != 0 && p_Now - m_VictimLastReceive > 0.6)
        ResetVictim();
    else if (m_VictimId != 0 && m_VictimXf.Sample(p_Now, m_VictimXfScratch) &&
             m_VictimPose.Sample(p_Now, m_VictimPoseScratch)) {
        m_World.ShowRemoteVictim(m_VictimId, m_VictimXfScratch, m_VictimPoseScratch, m_VictimFlags);
        m_VictimShown = true;
    }
}

// An item, a door and a body can share an id.
uint64_t Session::ItemKey(const ItemChange& p_Change) {
    return p_Change.id ^ (static_cast<uint64_t>(p_Change.flags & (ItemFlag_Door | ItemFlag_Body)) << 56);
}

// What our player changed since the last time, written down.
void Session::RecordItems() {
    m_ItemScratch.clear();

    if (!m_LocalInScene)
        return;

    m_World.CollectItemChanges(m_ItemScratch);

    for (const auto& s_Change : m_ItemScratch) {
        const uint64_t s_Key = ItemKey(s_Change);
        m_Items[s_Key] = { s_Change, m_TickNow, true };
        m_ItemGroupTouched[ItemGroup(s_Key)] = m_TickNow;
    }
}

void Session::UpdateItems() {
    if (!IsSynced())
        return;

    RecordItems();

    for (const auto& s_Change : m_ItemScratch)
        m_Conn->SendReliable(MsgType::Item, Encode(MsgItem { m_Epoch, s_Change, 0 }));
}

// Together (again): everything our player last changed, with how long ago. A partner who joins late
// sees it too.
void Session::ResendItems() {
    size_t s_Count = 0;

    for (const auto& [s_Key, s_Item] : m_Items) {
        if (!s_Item.ours)
            continue;

        const double s_Age = std::clamp((m_TickNow - s_Item.at) * 1000.0, 0.0, 4.0e9);
        m_Conn->SendReliable(MsgType::Item, Encode(MsgItem { m_Epoch, s_Item.change, static_cast<uint32_t>(s_Age) }));
        ++s_Count;
    }

    if (s_Count)
        Log(LogLevel::Info, "sync", "%zu changes to items, doors and bodies told again", s_Count);
}

// The same in both games for the same thing in the same place. (Not which way it is turned: that is
// rounded on its way, and can come out a hair different.)
static uint32_t HashItem(const ItemChange& p_Change) {
    ByteWriter s_Writer;
    s_Writer.U64(p_Change.id);
    s_Writer.U8(p_Change.flags);
    s_Writer.F32(p_Change.xf.pos.x);
    s_Writer.F32(p_Change.xf.pos.y);
    s_Writer.F32(p_Change.xf.pos.z);
    uint64_t s_Hash = 0xCBF29CE484222325ull;

    for (const uint8_t s_Byte : s_Writer.Data())
        s_Hash = (s_Hash ^ s_Byte) * 0x100000001B3ull;

    s_Hash ^= s_Hash >> 29;
    return static_cast<uint32_t>(s_Hash * 0xBF58476D1CE4E5B9ull >> 32);
}

std::array<uint32_t, kItemHashGroups> Session::HashItems() const {
    std::array<uint32_t, kItemHashGroups> s_Groups {};

    for (const auto& [s_Key, s_Item] : m_Items)
        s_Groups[ItemGroup(s_Key)] += HashItem(s_Item.change);

    for (size_t i = 0; i < kItemHashGroups; ++i)
        s_Groups[i] = m_TickNow - m_ItemGroupTouched[i] < m_Config.itemHashQuiet ? 0 : std::max(1u, s_Groups[i]);

    return s_Groups;
}

void Session::SendItemHashes(double p_Now) {
    if (p_Now < m_NextItemHash)
        return;

    m_NextItemHash = p_Now + m_Config.itemHashInterval;
    m_Conn->SendUnreliable(MsgType::ItemHashes, Encode(MsgItemHashes { m_Epoch, HashItems() }));
}

void Session::OnItemHashes(const MsgItemHashes& p_Msg) {
    const auto s_Ours = HashItems();
    std::array<bool, kItemHashGroups> s_Tell {};
    size_t s_Groups = 0;

    for (size_t i = 0; i < kItemHashGroups; ++i) {
        if (!s_Ours[i] || !p_Msg.groups[i])
            continue; // still changing: compared again later

        if (s_Ours[i] == p_Msg.groups[i])
            m_ItemGroupOff[i] = 0;
        else if (++m_ItemGroupOff[i] >= 2) {
            m_ItemGroupOff[i] = 0;
            s_Tell[i] = true;
            ++s_Groups;
        }
    }

    if (!s_Groups)
        return;

    size_t s_Count = 0;

    for (const auto& [s_Key, s_Item] : m_Items) {
        if (!s_Tell[ItemGroup(s_Key)])
            continue;

        const double s_Age = std::clamp((m_TickNow - s_Item.at) * 1000.0, 0.0, 4.0e9);
        m_Conn->SendReliable(MsgType::Item, Encode(MsgItem { m_Epoch, s_Item.change, static_cast<uint32_t>(s_Age), true }));
        ++s_Count;
    }

    Log(LogLevel::Info, "sync", "items, doors and bodies differ in %zu groups: %zu told again", s_Groups, s_Count);
}

void Session::OnPeerItem(const MsgItem& p_Msg, double p_Now) {
    // When it happened, by our clock. Our own later change to the same thing stands (it is on its way
    // to them); too close to call, the host's does.
    const double s_At = p_Now - p_Msg.ageMs / 1000.0 - (m_Conn ? m_Conn->Stats().pingMs / 2000.0 : 0.0);
    constexpr double c_TooClose = 0.05;

    const uint64_t s_Key = ItemKey(p_Msg.change);
    const auto s_Have = m_Items.find(s_Key);

    if (m_Items.size() >= 8192 && s_Have == m_Items.end())
        return;

    // The two games were found to differ: what the host has stands. The host takes only what it had
    // never heard of; we don't give up a change made a moment ago, nor do again what is so already.
    if (p_Msg.repair && s_Have != m_Items.end()) {
        if (m_Role == SessionRole::Host || p_Now - s_Have->second.at < m_Config.itemHashQuiet || HashItem(s_Have->second.change) == HashItem(p_Msg.change))
            return;

        s_Have->second = { p_Msg.change, s_At, false };
        m_ItemGroupTouched[ItemGroup(s_Key)] = p_Now;
        ++m_ItemsRepaired;
        Log(LogLevel::Info, "sync", "%016llx was not as in the host's game: put right", static_cast<unsigned long long>(p_Msg.change.id));
        m_World.ApplyPeerItem(p_Msg.change);
        return;
    }

    ItemRecord& s_Item = m_Items[s_Key];
    m_ItemGroupTouched[ItemGroup(s_Key)] = p_Now;

    if (s_Item.ours && s_Item.at > s_At + (m_Role == SessionRole::Host ? -c_TooClose : c_TooClose)) {
        Log(LogLevel::Debug, "items", "%016llx: the partner's change is older than ours (%.2f s)", static_cast<unsigned long long>(p_Msg.change.id),
            s_Item.at - s_At);
        return;
    }

    s_Item = { p_Msg.change, s_At, false };
    m_World.ApplyPeerItem(p_Msg.change);
}

void Session::UpdateAlerts(double p_Now) {
    if (!IsSynced() || p_Now < m_NextAlertSend)
        return;

    m_NextAlertSend = p_Now + m_Config.alertInterval;
    m_AlertSend.epoch = m_Epoch;
    m_AlertSend.alerts.clear();
    m_World.CollectAlerts(m_AlertSend.alerts);
    m_Conn->SendUnreliable(MsgType::Alerts, Encode(m_AlertSend));
}

const std::vector<NpcState>& Session::Npcs() {
    if (!m_NpcCacheValid) {
        m_NpcCache.clear();
        m_World.ListNpcs(m_NpcCache);
        m_NpcCacheValid = true;
    }

    return m_NpcCache;
}

// Knocked out here by any means (a takedown, a thrown object, a sedative): the partner's copy
// goes down too. Either game announces it; the other only applies it.
static bool KnockedOut(const NpcState& p_Npc) { return p_Npc.Alive() && (p_Npc.flags & NpcFlag_Pacified) != 0; }

// Far more than any level has: past this, ids only the partner's packets know of aren't kept.
static constexpr size_t c_MaxTracked = 8192;

// NPCs' life states. Each change is told as it happens (NpcDied, NpcKillRequest, NpcKnockedOut,
// NpcWoke), and the partner's word stays wanted here until our copy shows it: the engine ignores the
// call for an actor that isn't there yet or is busy, and it used to be made once ("kills don't
// count", bodies up and about in one game). What still ends up different is found by the lists.
NpcLife Session::LifeOf(const NpcState& p_Npc) {
    return !p_Npc.Alive() ? NpcLife::Dead : KnockedOut(p_Npc) ? NpcLife::Down : NpcLife::Up;
}

bool Session::WantsUp(uint64_t p_Id) const {
    const auto s_It = m_WantLife.find(p_Id);
    return s_It != m_WantLife.end() && s_It->second.life == NpcLife::Up;
}

void Session::WantLife(uint64_t p_Id, NpcLife p_Life, const char* p_Why) {
    if (m_WantLife.size() >= c_MaxTracked && !m_WantLife.count(p_Id))
        return;

    const auto [s_It, s_New] = m_WantLife.try_emplace(p_Id);

    // Dead stays dead: a knock-out or wake-up told before the death can't take it back.
    if (!s_New && s_It->second.life == NpcLife::Dead)
        return;

    s_It->second = { p_Life, 0.0, 0 };
    Log(LogLevel::Debug, "npc", "%016llx should be %s here: %s", static_cast<unsigned long long>(p_Id),
        p_Life == NpcLife::Dead ? "dead" : p_Life == NpcLife::Down ? "knocked out" : "up", p_Why);
}

void Session::UpdateLives(double p_Now) {
    if (!IsSynced())
        return;

    for (const auto& s_Npc : Npcs()) {
        const NpcLife s_Life = LifeOf(s_Npc);
        const auto s_Want = m_WantLife.find(s_Npc.id);

        if (s_Want != m_WantLife.end()) {
            WantedLife& w = s_Want->second;

            if (w.life == NpcLife::Up ? s_Life == NpcLife::Up : s_Life >= w.life) {
                if (w.tries > 1)
                    Log(LogLevel::Info, "npc", "%016llx is as in the partner's game after %d tries", static_cast<unsigned long long>(s_Npc.id), w.tries);

                m_WantLife.erase(s_Want);
            }
            else if (p_Now >= w.nextTry) {
                if (w.life == NpcLife::Dead)
                    m_World.KillNpc(s_Npc.id);
                else if (w.life == NpcLife::Down)
                    m_World.KnockOutNpc(s_Npc.id);
                else
                    m_World.WakeNpc(s_Npc.id);

                w.nextTry = p_Now + std::min(m_Config.lifeRetryMax, m_Config.lifeRetry * (1 << std::min(w.tries, 6)));

                if (++w.tries == 5)
                    Log(LogLevel::Warn, "npc", "%016llx still isn't as in the partner's game after %d tries (wanted %d, is %d)",
                        static_cast<unsigned long long>(s_Npc.id), w.tries, static_cast<int>(w.life), static_cast<int>(s_Life));
            }
        }

        // Woken up here (found by a guard, say): up in the partner's game too, and a later knock-out
        // is news again.
        if (s_Life == NpcLife::Down) {
            if (!WantsUp(s_Npc.id))
                m_DownSeen.insert(s_Npc.id);

            m_UpSince.erase(s_Npc.id);
        }
        else if (s_Life == NpcLife::Dead) {
            m_DownSeen.erase(s_Npc.id);
            m_UpSince.erase(s_Npc.id);
        }
        else {
            m_Doubted.erase(s_Npc.id);

            if (!m_WantLife.count(s_Npc.id) && m_DeadKnown.erase(s_Npc.id))
                m_KillRequested.erase(s_Npc.id);

            if (m_DownSeen.count(s_Npc.id) && p_Now - m_UpSince.try_emplace(s_Npc.id, p_Now).first->second > 0.5) {
                m_DownSeen.erase(s_Npc.id);
                m_UpSince.erase(s_Npc.id);

                if (!m_WantLife.count(s_Npc.id)) {
                    m_KnownDown.erase(s_Npc.id);
                    m_WokeAt[s_Npc.id] = p_Now;
                    Log(LogLevel::Debug, "npc", "%016llx woke up here: told", static_cast<unsigned long long>(s_Npc.id));
                    m_Conn->SendReliable(MsgType::NpcWoke, Encode(MsgNpcDied { m_Epoch, s_Npc.id }));
                }
            }
        }
    }

    SendLives(p_Now);
    SendItemHashes(p_Now);
}

void Session::SendLives(double p_Now) {
    if (p_Now < m_NextLifeList)
        return;

    m_NextLifeList = p_Now + m_Config.lifeListInterval;
    MsgNpcLives s_Msg;
    s_Msg.epoch = m_Epoch;
    std::vector<NpcLifeEntry> s_All;

    // Deaths only once they are settled as real (see MayTellDeath), and nothing we still mean to undo.
    for (const auto& s_Npc : Npcs()) {
        const NpcLife s_Life = LifeOf(s_Npc);

        if (!WantsUp(s_Npc.id) && ((s_Life == NpcLife::Down && m_KnownDown.count(s_Npc.id)) || (s_Life == NpcLife::Dead && m_DeadKnown.count(s_Npc.id))))
            s_All.push_back({ s_Npc.id, s_Life });
    }

    if (s_All.empty())
        return;

    // More than fit a message: the next ones next time.
    for (size_t i = 0; i < std::min(s_All.size(), kMaxLivesPerMsg); ++i)
        s_Msg.npcs.push_back(s_All[(m_LifeListAt + i) % s_All.size()]);

    m_LifeListAt = s_All.size() > kMaxLivesPerMsg ? (m_LifeListAt + kMaxLivesPerMsg) % s_All.size() : 0;
    m_Conn->SendUnreliable(MsgType::NpcLives, Encode(s_Msg));
}

void Session::OnNpcWoke(uint64_t p_Id) {
    // Dead here for a reason: stays dead, and the list tells the partner so.
    if (m_DeadKnown.count(p_Id) || m_HostDead.count(p_Id))
        return;

    m_KnownDown.erase(p_Id);
    m_DownSeen.erase(p_Id);
    m_UpSince.erase(p_Id);
    m_WokeAt[p_Id] = m_TickNow;
    WantLife(p_Id, NpcLife::Up, "up in the partner's game");
}

// The partner's copy reads as dead with nothing having killed it: how is ours?
void Session::OnNpcDoubt(uint64_t p_Id) {
    for (const auto& s_Npc : Npcs()) {
        if (s_Npc.id != p_Id)
            continue;

        const NpcLife s_Life = LifeOf(s_Npc);
        // Ours is knocked out, and theirs died of it (drowned, say): dead in both.
        if (s_Life == NpcLife::Down) {
            m_DeadKnown.insert(p_Id);
            WantLife(p_Id, NpcLife::Dead, "knocked out here, dead in the partner's game");
        }

        const MsgType s_Answer = s_Life == NpcLife::Up ? MsgType::NpcWoke :
            m_Role == SessionRole::Host                ? MsgType::NpcDied :
                                                         MsgType::NpcKillRequest;

        if (s_Life == NpcLife::Dead)
            m_DeadKnown.insert(p_Id);

        m_Conn->SendReliable(s_Answer, Encode(MsgNpcDied { m_Epoch, p_Id }));
        return;
    }
}

void Session::OnNpcLives(const MsgNpcLives& p_Msg, double p_Now) {
    std::unordered_map<uint64_t, NpcLife> s_Ours;

    for (const auto& s_Npc : Npcs())
        s_Ours[s_Npc.id] = LifeOf(s_Npc);

    for (const auto& s_Theirs : p_Msg.npcs) {
        const auto s_It = s_Ours.find(s_Theirs.id);

        if (s_It == s_Ours.end())
            continue;

        if (s_It->second == NpcLife::Dead && s_Theirs.life == NpcLife::Dead)
            m_DeadKnown.insert(s_Theirs.id);

        const auto s_Woke = m_WokeAt.find(s_Theirs.id);
        const bool s_JustWoke = s_Theirs.life == NpcLife::Down && s_Woke != m_WokeAt.end() && p_Now - s_Woke->second < 2 * m_Config.lifeOffTime;

        if (s_It->second >= s_Theirs.life || m_WantLife.count(s_Theirs.id) || s_JustWoke) {
            m_LifeOffSince.erase(s_Theirs.id);
            continue;
        }

        if (p_Now - m_LifeOffSince.try_emplace(s_Theirs.id, p_Now).first->second < m_Config.lifeOffTime)
            continue;

        m_LifeOffSince.erase(s_Theirs.id);
        ++m_LivesRepaired;
        m_LastRepair = std::string(s_Theirs.life == NpcLife::Dead ? "dead" : "knocked out") + " only in the partner's game";
        m_LastRepairAt = p_Now;
        Log(LogLevel::Info, "npc", "%016llx was %s: put right", static_cast<unsigned long long>(s_Theirs.id), m_LastRepair.c_str());

        if (s_Theirs.life == NpcLife::Dead) {
            m_DeadKnown.insert(s_Theirs.id);

            if (m_Role == SessionRole::Client)
                m_HostDead.insert(s_Theirs.id);
        }
        else
            m_KnownDown.insert(s_Theirs.id);

        WantLife(s_Theirs.id, s_Theirs.life, "the partner's list");
    }
}

bool Session::MayTellDeath(uint64_t p_Id, bool p_FirstSight, double p_Now, uint8_t p_Ours, bool& p_Decided) {
    p_Decided = false;
    const double s_Since = m_DeadSince.try_emplace(p_Id, p_Now).first->second;
    const double s_Confirm = p_FirstSight || m_KnownDown.count(p_Id) ? m_Config.deathConfirmDown : m_Config.deathConfirm;

    if (p_Now - s_Since < s_Confirm)
        return false;

    const bool s_Ours = OwnerOf(p_Id) == p_Ours;

    if (s_Ours || m_World.KilledHere(p_Id)) {
        p_Decided = true;
        m_DeadSince.erase(p_Id);
        m_DeadKnown.insert(p_Id);
        return true;
    }

    if (p_Now - s_Since > m_Config.killEvidenceWait) {
        p_Decided = true;
        m_DeadSince.erase(p_Id);
        Log(LogLevel::Info, "npc", "%016llx reads as dead here, but the partner's game runs it and nothing killed it here: not told, their game decides",
            static_cast<unsigned long long>(p_Id));
        m_Doubted.insert(p_Id);
        m_Conn->SendReliable(MsgType::NpcDoubt, Encode(MsgNpcDied { m_Epoch, p_Id }));
    }

    return false;
}

void Session::UpdateNpcsHost(double p_Now) {
    if (!IsSynced())
        return;

    for (const auto& s_Npc : Npcs()) {
        const bool s_Alive = s_Npc.Alive();
        // Alive until a death is told (or settled as not ours to tell); one dead at first sight too.
        auto [s_It, s_Inserted] = m_HostNpcAlive.try_emplace(s_Npc.id, true);

        if (s_Alive) {
            s_It->second = true;
            m_DeadSince.erase(s_Npc.id);
        }
        else if (s_It->second) {
            bool s_Decided = false;

            if (MayTellDeath(s_Npc.id, s_Inserted, p_Now, NpcOwner_Host, s_Decided))
                m_Conn->SendReliable(MsgType::NpcDied, Encode(MsgNpcDied { m_Epoch, s_Npc.id }));

            if (s_Decided)
                s_It->second = false;
        }

        if (KnockedOut(s_Npc) && !WantsUp(s_Npc.id) && m_KnownDown.insert(s_Npc.id).second)
            m_Conn->SendReliable(MsgType::NpcKnockedOut, Encode(MsgNpcDied { m_Epoch, s_Npc.id }));
    }
}

void Session::UpdateNpcsClient(float p_Dt) {
    if (!IsSynced())
        return;

    (void)p_Dt;

    for (const auto& s_Npc : Npcs()) {
        const bool s_Alive = s_Npc.Alive();
        const bool s_HostDead = m_HostDead.count(s_Npc.id) != 0;

        if (!s_HostDead) {
            // Dead at first sight too: our player may have killed them while the connection was down.
            const auto [s_Prev, s_First] = m_ClientNpcAlive.try_emplace(s_Npc.id, true);

            // Killed here: ask the host, who owns NPCs, to make it official (once it is ours to
            // tell: see MayTellDeath).
            if (s_Prev->second && !s_Alive) {
                bool s_Decided = false;

                if (MayTellDeath(s_Npc.id, s_First, m_TickNow, NpcOwner_Client, s_Decided) && m_KillRequested.insert(s_Npc.id).second)
                    m_Conn->SendReliable(MsgType::NpcKillRequest, Encode(MsgNpcDied { m_Epoch, s_Npc.id }));

                if (!s_Decided)
                    continue; // still alive to us until settled
            }
        }

        if (s_Alive)
            m_DeadSince.erase(s_Npc.id);

        m_ClientNpcAlive[s_Npc.id] = s_Alive;

        if (KnockedOut(s_Npc) && !WantsUp(s_Npc.id) && m_KnownDown.insert(s_Npc.id).second)
            m_Conn->SendReliable(MsgType::NpcKnockedOut, Encode(MsgNpcDied { m_Epoch, s_Npc.id }));
    }
}

void Session::UpdateLink(double p_Now) {
    if (!m_Conn || p_Now < m_NextLinkCheck)
        return;

    m_NextLinkCheck = p_Now + 0.5;
    const ConnectionStats s_Stats = m_Conn->Stats();

    if (s_Stats.rttMs > 0.0)
        m_MinRtt = std::min(m_MinRtt, s_Stats.rttMs);

    // Reliable messages piling up, or the round trip well above its best, for 1.5 s on end: the
    // link can't carry what we send (a mission's first moments send a burst, and a hitch delays
    // one ack: neither counts). NPC detail goes at half the rate until it has been fine for 4 s.
    const bool s_Struggling = s_Stats.reliablePending > 48 ||
        (s_Stats.rttMs > 0.0 && m_MinRtt < 1e8 && s_Stats.rttMs > m_MinRtt * 2.0 + 120.0);
    m_StruggleChecks = s_Struggling ? m_StruggleChecks + 1 : 0;

    if (m_StruggleChecks >= 3) {
        m_CongestedSeen = p_Now;

        if (!m_Congested)
            Log(LogLevel::Info, "net", "link struggling, sending less NPC detail:%s", LinkSummary().c_str());

        if (!m_Congested && IsSynced() && p_Now - m_CongestionToldAt > 60.0) {
            m_CongestionToldAt = p_Now;
            m_World.Notify("The connection is struggling: sending less NPC detail until it recovers.");
        }

        m_Congested = true;
    }
    else if (m_Congested && p_Now - m_CongestedSeen > 4.0) {
        m_Congested = false;
        Log(LogLevel::Info, "net", "link recovered:%s", LinkSummary().c_str());
    }

    if (p_Now - m_LinkBytesAt >= 1.0) {
        if (m_LinkBytesAt > 0.0)
        {
            // (A new connection starts its counts again.)
            const auto s_Rate = [&](uint64_t p_Is, uint64_t p_Was) {
                return static_cast<double>(p_Is >= p_Was ? p_Is - p_Was : p_Is) * 8.0 / 1000.0 / (p_Now - m_LinkBytesAt);
            };
            m_SendKbps = s_Rate(s_Stats.bytesSent, m_LinkBytes);
            m_ReceiveKbps = s_Rate(s_Stats.bytesReceived, m_LinkBytesIn);
        }

        m_LinkBytes = s_Stats.bytesSent;
        m_LinkBytesIn = s_Stats.bytesReceived;
        m_LinkBytesAt = p_Now;
    }
}

void Session::OnLocalRestart(const std::string& p_Scene) {
    if (m_Conn && m_State == SessionState::Connected)
        m_Conn->SendReliable(MsgType::Restart, Encode(MsgRestart { p_Scene }));
}

void Session::UpdatePause() {
    if (!IsSynced())
        return;

    if (const bool s_Paused = m_World.IsLocallyPaused(); s_Paused != m_SentPause) {
        m_SentPause = s_Paused;
        m_Conn->SendReliable(MsgType::Pause, Encode(MsgPause { static_cast<uint8_t>(s_Paused ? 1 : 0) }));
    }
}

void Session::SetOwners(const std::vector<NpcOwnership>& p_Changes) {
    m_LogCount.ownerChanges += static_cast<uint32_t>(p_Changes.size());

    if (!p_Changes.empty() && m_World.LogEnabled(LogLevel::Debug)) {
        size_t s_ToClient = 0;
        std::string s_Ids;

        for (const auto& s_Change : p_Changes) {
            s_ToClient += s_Change.owner == NpcOwner_Client ? 1 : 0;

            if (s_Ids.size() < 200) {
                char s_Id[24];
                std::snprintf(s_Id, sizeof(s_Id), " %llx%s", static_cast<unsigned long long>(s_Change.id), s_Change.owner == NpcOwner_Client ? ">c" : ">h");
                s_Ids += s_Id;
            }
        }

        Log(LogLevel::Debug, "npc", "%zu NPCs change hands (%zu to the client, %zu to the host):%s%s", p_Changes.size(), s_ToClient,
            p_Changes.size() - s_ToClient, s_Ids.c_str(), s_Ids.size() >= 200 ? " ..." : "");
    }

    for (const auto& s_Change : p_Changes) {
        m_NpcOwner[s_Change.id] = s_Change.owner;
        m_OwnerChangedAt[s_Change.id] = m_TickNow;

        // Ours now: what the partner streamed is stale.
        if (s_Change.owner == MyOwner())
            m_Puppets.erase(s_Change.id);
    }

    ReconcilePuppets();
}

bool Session::Streaming(uint64_t p_Id) const {
    const auto s_It = m_Puppets.find(p_Id);
    return s_It != m_Puppets.end() && m_TickNow - s_It->second.lastData < m_Config.puppetDataTimeout;
}

// Every listed NPC that is alive and standing is a puppet exactly when the partner runs it and its
// positions are arriving. A knocked out one lies where it fell in each game. One the partner runs
// but doesn't send (not in their mission yet: pooled NPCs come in at different times) keeps its
// own AI here; made a puppet with no positions it stood frozen or slid on its last orders.
void Session::ReconcilePuppets() {
    for (const auto& s_Npc : Npcs()) {
        const bool s_Want = s_Npc.Alive() && !KnockedOut(s_Npc) && OwnerOf(s_Npc.id) != MyOwner() && !InContact(s_Npc.id) &&
            Streaming(s_Npc.id) && !Unfollowing(s_Npc.id);
        const bool s_Is = m_Puppeted.count(s_Npc.id) != 0;

        if (s_Want == s_Is)
            continue;

        if (s_Want) {
            m_Puppeted.insert(s_Npc.id);
            ++m_LogCount.puppetsOn;
        }
        else {
            // Why, for the log: the partner's stream for it stopped (all else still wanted it).
            const bool s_Stale = s_Npc.Alive() && !KnockedOut(s_Npc) && OwnerOf(s_Npc.id) != MyOwner() && !InContact(s_Npc.id);
            m_LogCount.staleReleased += s_Stale ? 1 : 0;
            ++m_LogCount.puppetsOff;
            Log(LogLevel::Debug, "npc", "%016llx runs its own AI again: %s", static_cast<unsigned long long>(s_Npc.id),
                s_Stale ? "no positions from the partner for 5 s" : !s_Npc.Alive() ? "dead" : KnockedOut(s_Npc) ? "knocked out" :
                InContact(s_Npc.id) ? "our 47 is on it" : "ours to run now");
            m_Puppeted.erase(s_Npc.id);
            m_World.ClearNpcPose(s_Npc.id);
            m_Puppets.erase(s_Npc.id);
        }

        if (s_Want)
            Log(LogLevel::Debug, "npc", "%016llx is a puppet of the partner's game now", static_cast<unsigned long long>(s_Npc.id));

        m_World.SetNpcPuppet(s_Npc.id, s_Want);
    }
}

void Session::ReleasePuppets() {
    for (const uint64_t s_Id : m_Puppeted) {
        m_World.ClearNpcPose(s_Id);
        m_World.SetNpcPuppet(s_Id, false);
    }

    m_Puppeted.clear();
    m_Puppets.clear();
    m_UnfollowingUntil.clear();
    m_UnfollowCount.clear();
    m_NpcOwner.clear();
    m_OwnerChangedAt.clear();
    m_ClientChasedUntil.clear();
    m_ClaimedUntil.clear();
    m_ClaimToldUntil.clear();
    m_ContactId = 0;
    m_ContactUntil = -1.0;
    m_NpcSent.clear();
    m_PoseSent.clear();
    m_HaveRemoteAvatar = false;
    m_World.WatchNpcPoses({});
}

void Session::UpdateSharedNpcs(double p_Now) {
    if (!IsSynced())
        return;

    // Host: who runs what. An NPC goes to the client once the client is clearly nearer (some
    // slack, so NPCs don't flip back and forth) and comes back once it is only a little nearer, so
    // players standing together leave everything with the host. An alert NPC stays with the game
    // it is alert in (its search or fight goes on there), and a body with the game it fell in.
    if (p_Now >= m_NextOwnerCheck) {
        m_NextOwnerCheck = p_Now + m_Config.ownerCheckInterval;
        Transform s_Local;

        if (m_Role == SessionRole::Host && m_HaveRemoteAvatar && m_World.GetLocalAvatar(s_Local)) {
            const auto& s_Npcs = Npcs();
            std::vector<NpcOwnership> s_Changes;

            for (const auto& s_Npc : s_Npcs) {
                if (!s_Npc.Alive() || KnockedOut(s_Npc))
                    continue;

                // Our own 47 is on it: ours.
                if (InContact(s_Npc.id)) {
                    if (OwnerOf(s_Npc.id) != NpcOwner_Host)
                        s_Changes.push_back({ s_Npc.id, NpcOwner_Host });

                    continue;
                }

                // After the client's 47 in the client's game (arresting them, say): the client's
                // game runs it, wherever the players stand. Run here it was a puppet there, frozen
                // halfway through the arrest, and the client's game crashed (seen with both
                // players standing together, when everything else stays with the host).
                if (const auto s_It = m_ClientChasedUntil.find(s_Npc.id); s_It != m_ClientChasedUntil.end() && s_It->second > p_Now) {
                    if (OwnerOf(s_Npc.id) != NpcOwner_Client)
                        s_Changes.push_back({ s_Npc.id, NpcOwner_Client });

                    continue;
                }

                if (s_Npc.tension >= m_Config.ownerBusyTension)
                    continue;

                // Changed hands a moment ago: it stays put a while (see ownerHoldTime).
                if (const auto s_It = m_OwnerChangedAt.find(s_Npc.id);
                    s_It != m_OwnerChangedAt.end() && p_Now - s_It->second < m_Config.ownerHoldTime)
                    continue;

                const float s_ToHost = Distance(s_Local.pos, s_Npc.xf.pos);
                const float s_ToClient = Distance(m_RemoteAvatarLast.pos, s_Npc.xf.pos);
                const uint8_t s_Owner = OwnerOf(s_Npc.id);

                // The host leads (see ownerHostKeepRange): the client only runs what is near its own
                // 47 and away from the host's, and nearer the client by a margin.
                const bool s_HostKeeps = s_ToHost <= m_Config.ownerHostKeepRange;

                if (s_Owner == NpcOwner_Host && !s_HostKeeps && s_ToClient <= m_Config.ownerClaimRange &&
                    s_ToClient + m_Config.ownerHysteresis < s_ToHost)
                    s_Changes.push_back({ s_Npc.id, NpcOwner_Client });
                else if (s_Owner == NpcOwner_Client && (s_ToClient > m_Config.ownerReleaseRange || s_ToHost <= m_Config.ownerHostTakeRange))
                    s_Changes.push_back({ s_Npc.id, NpcOwner_Host });
            }

            {
                float s_Nearest = 1e9f;
                size_t s_Alert = 0;
                Vec3 s_Spot {};
                float s_SpotFrom = 1e9f;
                for (const auto& s_Npc : s_Npcs) {
                    s_Nearest = std::min(s_Nearest, Distance(m_RemoteAvatarLast.pos, s_Npc.xf.pos));
                    s_Alert += s_Npc.tension >= 4 ? 1 : 0;

                    // A calm NPC some way from our player, past ownerHostKeepRange (where a partner
                    // standing there would take it and those around it over): for the in-game test.
                    const float s_Want = m_Config.ownerHostKeepRange + 15.f;

                    if (const float s_D = Distance(s_Local.pos, s_Npc.xf.pos); s_Npc.Alive() && s_Npc.tension < 4 && s_D > m_Config.ownerHostKeepRange + 5.f &&
                        std::abs(s_D - s_Want) < std::abs(s_SpotFrom - s_Want)) {
                        s_Spot = s_Npc.xf.pos;
                        s_SpotFrom = s_D;
                    }
                }
                char s_Text[220];
                std::snprintf(s_Text, sizeof(s_Text), "%zu npcs, %zu alert, nearest to partner %.1f m, partner at %.1f %.1f %.1f, %zu changes, spot %.1f %.1f %.1f",
                    s_Npcs.size(), s_Alert, s_Nearest, m_RemoteAvatarLast.pos.x, m_RemoteAvatarLast.pos.y, m_RemoteAvatarLast.pos.z,
                    s_Changes.size(), s_Spot.x, s_Spot.y, s_Spot.z);
                m_OwnerCheck = s_Text;
            }

            for (size_t i = 0; i < s_Changes.size(); i += kMaxOwnershipsPerMsg) {
                MsgNpcOwners s_Msg;
                s_Msg.epoch = m_Epoch;
                s_Msg.owners.assign(s_Changes.begin() + i, s_Changes.begin() + std::min(s_Changes.size(), i + kMaxOwnershipsPerMsg));
                m_Conn->SendReliable(MsgType::NpcOwners, Encode(s_Msg));
            }

            SetOwners(s_Changes);
        }
        else
            ReconcilePuppets(); // NPCs that appeared or died since
    }

    // The NPCs we run, to the partner: those that moved, and every one now and then. Those far
    // from the partner (who only sees them from afar) a quarter as often.
    if (p_Now >= m_NextNpcSend) {
        m_NextNpcSend = std::max(m_NextNpcSend + m_Config.npcInterval * RateScale(), p_Now);

        MsgNpcSnapshot s_Snapshot;
        s_Snapshot.epoch = m_Epoch;
        s_Snapshot.tick = ++m_NpcTick;
        s_Snapshot.timeMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));

        const auto s_SendChunk = [&] {
            if (!s_Snapshot.npcs.empty()) {
                m_Conn->SendUnreliable(MsgType::NpcSnapshot, Encode(s_Snapshot));
                ++m_LogCount.snapshotsOut;
                m_LogCount.npcsOut += static_cast<uint32_t>(s_Snapshot.npcs.size());
            }

            s_Snapshot.npcs.clear();
        };

        for (const auto& s_Npc : Npcs()) {
            if (!s_Npc.Alive() || KnockedOut(s_Npc) || OwnerOf(s_Npc.id) != MyOwner())
                continue;

            auto s_Sent = m_NpcSent.find(s_Npc.id);
            const bool s_RefreshDue = s_Sent == m_NpcSent.end() || p_Now - s_Sent->second.time >= c_NpcRefreshInterval;

            if (!s_RefreshDue && Distance(s_Sent->second.xf.pos, s_Npc.xf.pos) < c_NpcMoveThreshold &&
                AngleBetween(s_Sent->second.xf.rot, s_Npc.xf.rot) < c_NpcTurnThreshold)
                continue;

            if (!s_RefreshDue && m_HaveRemoteAvatar && SeenDistance(m_RemoteAvatarLast.pos, m_RemoteSight, s_Npc.xf.pos) > m_Config.npcFarRange &&
                (m_NpcTick + static_cast<uint32_t>(s_Npc.id)) % 4 != 0)
                continue;

            m_NpcSent[s_Npc.id] = { s_Npc.xf, p_Now };
            s_Snapshot.npcs.push_back(s_Npc);

            if (s_Snapshot.npcs.size() == kMaxNpcsPerSnapshot)
                s_SendChunk();
        }

        s_SendChunk();
    }

    // Skeleton poses of the NPCs we run that are near the partner, so they animate there too.
    // Without one a puppet walks on its own legs (the orders it had when it became a puppet):
    // standing still while placed along a path it slid, walking while held in place it walked on
    // the spot ("moonwalking"). So every NPC near the partner gets them: the nearest few every
    // round, those further every other or third, and only the bones that changed (a whole pose
    // every couple of seconds). One a little past the edge stays in a while, so an NPC there
    // doesn't flick between its pose and its own legs.
    if (p_Now >= m_NextNpcPoseSend && m_HaveRemoteAvatar) {
        m_NextNpcPoseSend = p_Now + m_Config.npcPoseInterval * RateScale();
        ++m_PoseRound;
        std::vector<std::pair<float, uint64_t>> s_Near;
        const std::unordered_set<uint64_t> s_Before(m_PoseIds.begin(), m_PoseIds.end());

        for (const auto& s_Npc : Npcs()) {
            if (!s_Npc.Alive() || KnockedOut(s_Npc) || OwnerOf(s_Npc.id) != MyOwner())
                continue;

            const bool s_Had = s_Before.count(s_Npc.id) != 0;
            const float s_D = SeenDistance(m_RemoteAvatarLast.pos, m_RemoteSight, s_Npc.xf.pos);

            if (s_D < m_Config.npcPoseRange + (s_Had ? 5.f : 0.f))
                s_Near.emplace_back(s_Had ? std::max(0.f, s_D - 3.f) : s_D, s_Npc.id);
        }

        std::sort(s_Near.begin(), s_Near.end());
        const size_t s_Max = m_Congested ? std::max<size_t>(4, m_Config.npcPoseMax / 3) : m_Config.npcPoseMax;

        if (s_Near.size() > s_Max)
            s_Near.resize(s_Max);

        m_PoseIds.clear();

        for (const auto& [s_D, s_Id] : s_Near)
            m_PoseIds.push_back(s_Id);

        m_World.WatchNpcPoses(m_PoseIds);
        m_NpcPoseSend.epoch = m_Epoch;
        m_NpcPoseSend.timeMs = static_cast<uint32_t>(static_cast<uint64_t>(p_Now * 1000.0));
        int s_FullBudget = m_Congested ? 2 : 5;

        for (size_t i = 0; i < s_Near.size(); ++i) {
            const auto [s_D, s_Id] = s_Near[i];
            uint32_t s_Every = s_D < m_Config.npcPoseNear && i < m_Config.npcPoseFullRate ? 1 : s_D < m_Config.npcPoseMid ? 2 : 3;

            if (m_Congested)
                s_Every *= 2;

            if ((m_PoseRound + static_cast<uint32_t>(s_Id)) % s_Every != 0)
                continue;

            if (!m_World.GetNpcPose(s_Id, m_NpcPoseRead) || m_NpcPoseRead.rotations.empty() ||
                m_NpcPoseRead.rotations.size() > kMaxPoseBones)
                continue;

            auto& s_Last = m_PoseSent[s_Id];
            const size_t s_Count = m_NpcPoseRead.rotations.size();
            // A whole pose when the partner may not have one (new, silent a while), else now and
            // then. Only a few whole ones a round: all at once they overflowed what goes out in a
            // frame, and the same NPCs lost theirs every time. One that needs its first waits a
            // round; one due a refresh sends its changes meanwhile.
            const bool s_Needs = s_Last.pose.rotations.size() != s_Count || p_Now - s_Last.time > c_PoseHold * 0.5;
            const bool s_Full = (s_Needs || p_Now - s_Last.fullAt >= m_Config.npcPoseFullEvery) && s_FullBudget > 0;

            if (s_Needs && !s_Full)
                continue;

            s_FullBudget -= s_Full ? 1 : 0;

            m_NpcPoseSend.id = s_Id;
            m_NpcPoseSend.full = s_Full;
            m_NpcPoseSend.boneCount = static_cast<uint16_t>(s_Count);
            m_NpcPoseSend.rootPos = m_NpcPoseRead.rootPos;
            m_NpcPoseSend.pelvisPos = m_NpcPoseRead.pelvisPos;
            m_NpcPoseSend.rotations.clear();
            m_NpcPoseSend.changed.assign(s_Full ? 0 : (s_Count + 7) / 8, 0);

            // What the partner will have of it, so what isn't sent is measured against that.
            Pose s_Have = s_Last.pose;
            s_Have.rotations.resize(s_Count);

            for (size_t b = 0; b < s_Count; ++b) {
                const Quat s_Q = UnpackQuat(PackQuat(m_NpcPoseRead.rotations[b]));

                if (s_Full) {
                    m_NpcPoseSend.rotations.push_back(s_Q);
                    s_Have.rotations[b] = s_Q;
                }
                // A bone that turned more than about half a degree since they last got it.
                else if (std::fabs(Dot(s_Q, s_Have.rotations[b])) < 0.99999f) {
                    m_NpcPoseSend.changed[b / 8] |= static_cast<uint8_t>(1u << (b % 8));
                    m_NpcPoseSend.rotations.push_back(s_Q);
                    s_Have.rotations[b] = s_Q;
                }
            }

            // Standing still: not again for a while (it holds its last pose there meanwhile).
            if (!s_Full && m_NpcPoseSend.rotations.empty() && Distance(s_Last.pose.rootPos, m_NpcPoseRead.rootPos) < 0.01f &&
                Distance(s_Last.pose.pelvisPos, m_NpcPoseRead.pelvisPos) < 0.01f && p_Now - s_Last.time < c_PoseHold * 0.3)
                continue;

            s_Last.pose = std::move(s_Have);
            s_Last.pose.rootPos = m_NpcPoseRead.rootPos;
            s_Last.pose.pelvisPos = m_NpcPoseRead.pelvisPos;
            s_Last.time = p_Now;

            if (s_Full)
                s_Last.fullAt = p_Now;

            m_Conn->SendUnreliable(MsgType::NpcPose, Encode(m_NpcPoseSend));
            ++m_LogCount.posesOut;
            m_LogCount.posesFullOut += s_Full ? 1 : 0;
            m_LogCount.poseBonesOut += static_cast<uint32_t>(m_NpcPoseSend.rotations.size());
        }
    }

    UpdatePuppets(p_Now);
}

void Session::PlayPair(SnapshotBuffer& p_Xf, PoseBuffer& p_Pose) {
    if (!m_Config.adaptiveDelay)
        return;

    const double s_Delay = std::max(p_Xf.Wanted(m_Config.interpolationMin, m_Config.interpolationMax),
        p_Pose.Empty() ? 0.0 : p_Pose.Wanted(m_Config.interpolationMin, m_Config.interpolationMax));
    p_Xf.Retarget(s_Delay);
    p_Pose.Retarget(s_Delay);
}

// Every frame: the partner's NPCs where and how they are there (a moment ago, played back smoothly).
void Session::UpdatePuppets(double p_Now) {
    Transform s_Local;
    const bool s_HaveLocal = m_World.GetLocalAvatar(s_Local);
    Sight s_LocalSight;

    if (!m_World.GetLocalSight(s_LocalSight))
        s_LocalSight = {};
    ++m_PuppetFrame;

    // (Every half second or so, logging or not: it also finds puppets that won't stay put.)
    if (m_PuppetFrame % 30 == 0)
        MeasurePuppetDrift();

    for (auto& [s_Id, s_Puppet] : m_Puppets) {
        // The partner's takedown victim is placed by that stream (see UpdateAvatar).
        if (s_Id == m_VictimId || !m_Puppeted.count(s_Id))
            continue;

        PlayPair(s_Puppet.xf, s_Puppet.pose);
        Transform s_Xf;

        if (!s_Puppet.xf.Sample(p_Now, s_Xf))
            continue;

        // Every frame within sight: a puppet's legs keep its last orders, so left alone for a frame
        // it walked off its path and was put back the next (placed every other frame, far ones
        // shook). Only those far beyond sight every other frame.
        const bool s_Near = !s_HaveLocal || SeenDistance(s_Local.pos, s_LocalSight, s_Xf.pos) < m_Config.puppetNearRange;

        if (s_Near || (m_PuppetFrame + static_cast<uint32_t>(s_Id)) % 2 == 0) {
            m_World.SetNpcTransform(s_Id, s_Xf);
            s_Puppet.placed = s_Xf;
            s_Puppet.hasPlaced = true;
        }

        if (p_Now - s_Puppet.lastPose < c_PoseHold && s_Puppet.pose.Sample(p_Now, m_NpcPoseScratch)) {
            m_World.ShowNpcPose(s_Id, m_NpcPoseScratch);
            s_Puppet.posed = true;
        }
        else if (s_Puppet.posed) {
            m_World.ClearNpcPose(s_Id);
            s_Puppet.posed = false;
        }
    }
}

// Every 10 s while together (5 s after it starts): where our game has each NPC it lists, so the
// partner's game can measure how far apart the two are (see FinishNpcCheck).
void Session::SendNpcCheck(double p_Now) {
    // The partner's last check, a part of it lost: done with what came (their positions are a
    // second old by now; any later and walking NPCs would look out of place).
    if (m_CheckIn.open && p_Now - m_CheckIn.startedAt > 1.0)
        FinishNpcCheck(p_Now);

    if (!IsSynced()) {
        m_NextNpcCheck = p_Now + 5.0;
        return;
    }

    if (p_Now < m_NextNpcCheck)
        return;

    m_NextNpcCheck = p_Now + 10.0;
    const auto& s_Npcs = Npcs();
    MsgNpcCheck s_Msg;
    s_Msg.epoch = m_Epoch;
    s_Msg.round = ++m_NpcCheckRound;
    s_Msg.total = static_cast<uint16_t>(std::min<size_t>(s_Npcs.size(), 65535));
    s_Msg.parts = static_cast<uint8_t>(std::min<size_t>((s_Npcs.size() + kMaxNpcChecksPerMsg - 1) / kMaxNpcChecksPerMsg, 255));

    if (s_Msg.parts == 0)
        s_Msg.parts = 1;

    for (size_t i = 0; i < s_Msg.parts; ++i) {
        s_Msg.part = static_cast<uint8_t>(i);
        s_Msg.npcs.clear();

        for (size_t j = i * kMaxNpcChecksPerMsg; j < std::min(s_Npcs.size(), (i + 1) * kMaxNpcChecksPerMsg); ++j) {
            const auto& s_Npc = s_Npcs[j];
            NpcCheckEntry s_Entry;
            s_Entry.id = s_Npc.id;
            s_Entry.pos = s_Npc.xf.pos;
            s_Entry.flags = static_cast<uint8_t>((s_Npc.Alive() ? NpcCheck_Alive : 0) | (KnockedOut(s_Npc) ? NpcCheck_Pacified : 0) |
                (OwnerOf(s_Npc.id) == MyOwner() ? NpcCheck_SenderRuns : 0) | (m_Puppeted.count(s_Npc.id) ? NpcCheck_Puppet : 0));
            s_Msg.npcs.push_back(s_Entry);
        }

        m_Conn->SendUnreliable(MsgType::NpcCheck, Encode(s_Msg));
    }
}

void Session::OnNpcCheck(const MsgNpcCheck& p_Msg, double p_Now) {
    // A new round: the last one is done with whatever of it arrived.
    if (m_CheckIn.open && p_Msg.round != m_CheckIn.round)
        FinishNpcCheck(p_Now);

    if (!m_CheckIn.open) {
        if (p_Msg.round == m_CheckDone)
            return; // a part of a check already done (it came late)

        m_CheckIn = {};
        m_CheckIn.open = true;
        m_CheckIn.round = p_Msg.round;
        m_CheckIn.parts = p_Msg.parts;
        m_CheckIn.startedAt = p_Now;
    }

    ++m_CheckIn.got;
    m_CheckIn.npcs.insert(m_CheckIn.npcs.end(), p_Msg.npcs.begin(), p_Msg.npcs.end());

    if (m_CheckIn.got >= m_CheckIn.parts)
        FinishNpcCheck(p_Now);
}

// The partner's positions against ours. Played-back puppets lag their owner by the playback delay
// and the trip, so a walking NPC is a few tenths of a metre apart even when all is well: 1 m is
// "the same place". Over 5 m is out of sync, and the worst are logged with what each game does
// with them, which says why.
void Session::FinishNpcCheck(double p_Now) {
    if (!m_CheckIn.open)
        return;

    m_CheckIn.open = false;
    m_CheckDone = m_CheckIn.round;
    NpcSyncReport r;
    r.at = p_Now;
    r.complete = m_CheckIn.got >= m_CheckIn.parts;

    std::unordered_map<uint64_t, const NpcState*> s_Ours;

    for (const auto& s_Npc : Npcs())
        s_Ours[s_Npc.id] = &s_Npc;

    struct Off {
        float distance;
        uint64_t id;
        std::string why;
    };
    std::vector<Off> s_Worst;
    std::unordered_set<uint64_t> s_Seen;

    for (const auto& s_Theirs : m_CheckIn.npcs) {
        s_Seen.insert(s_Theirs.id);
        const auto s_It = s_Ours.find(s_Theirs.id);

        if (s_It == s_Ours.end()) {
            ++r.onlyTheirs;
            continue;
        }

        const NpcState& s_Mine = *s_It->second;
        const bool s_TheirsUp = (s_Theirs.flags & NpcCheck_Alive) && !(s_Theirs.flags & NpcCheck_Pacified);
        const bool s_MineUp = s_Mine.Alive() && !KnockedOut(s_Mine);

        if (s_TheirsUp != s_MineUp) {
            ++r.lifeDiffers;
            continue;
        }

        ++r.compared;
        const float s_D = Distance(s_Mine.xf.pos, s_Theirs.pos);

        if (s_D < 1.f) {
            ++r.same;
            continue;
        }

        if (s_D <= 5.f)
            ++r.fewMetres;
        else
            ++r.outOfPlace;

        // Why: who runs it, and what the other game does with it.
        std::string s_Why;

        if (!s_TheirsUp)
            s_Why = "a body";
        else if (s_Theirs.flags & NpcCheck_SenderRuns)
            s_Why = std::string("partner runs it; here ") +
                (m_Puppeted.count(s_Theirs.id) ? "a puppet" : Streaming(s_Theirs.id) ? "positions arriving, not a puppet yet" :
                                                    InContact(s_Theirs.id) ? "our 47 is on it" : "no positions, our AI runs it");
        else
            s_Why = std::string("we run it; there ") + ((s_Theirs.flags & NpcCheck_Puppet) ? "a puppet" : "not a puppet, their AI runs it");

        s_Worst.push_back({ s_D, s_Theirs.id, s_Why });
    }

    for (const auto& [s_Id, s_Npc] : s_Ours)
        r.onlyOurs += s_Seen.count(s_Id) ? 0 : 1;

    std::sort(s_Worst.begin(), s_Worst.end(), [](const Off& a, const Off& b) { return a.distance > b.distance; });

    for (size_t i = 0; i < std::min<size_t>(s_Worst.size(), 6); ++i) {
        char s_Line[160];
        std::snprintf(s_Line, sizeof(s_Line), "%s%016llx %.1f m (%s)", i ? "; " : "", static_cast<unsigned long long>(s_Worst[i].id),
            s_Worst[i].distance, s_Worst[i].why.c_str());
        r.worst += s_Line;
    }

    m_LastCheck = r;
    const LogLevel s_Level = r.outOfPlace > 0 ? LogLevel::Info : LogLevel::Debug;
    Log(s_Level, "check",
        "sync check: %zu NPCs in both games: %zu in the same place, %zu 1-5 m apart, %zu over 5 m; %zu only in the partner's game, "
        "%zu only in ours, %zu alive in one and down in the other%s%s%s",
        r.compared, r.same, r.fewMetres, r.outOfPlace, r.onlyTheirs, r.onlyOurs, r.lifeDiffers, r.complete ? "" : " (part of the check was lost)",
        r.worst.empty() ? "" : ". Worst: ", r.worst.c_str());

    // The whole list, for chasing one NPC (trace only: a few hundred lines).
    if (m_World.LogEnabled(LogLevel::Trace))
        for (const auto& s_Off : s_Worst)
            Log(LogLevel::Trace, "check", "%016llx %.2f m apart (%s)", static_cast<unsigned long long>(s_Off.id), s_Off.distance, s_Off.why.c_str());
}

// How far each puppet got from where we last put it, in this tick's NPC list (taken before this
// frame's placing). The game keeps a puppet's legs going on its last orders: this says how much.
void Session::MeasurePuppetDrift() {
    for (const auto& s_Npc : Npcs()) {
        const auto s_It = m_Puppets.find(s_Npc.id);

        if (s_It == m_Puppets.end() || !s_It->second.hasPlaced || !m_Puppeted.count(s_Npc.id))
            continue;

        const float s_Drift = Distance(s_Npc.xf.pos, s_It->second.placed.pos);
        m_LogCount.driftSum += s_Drift;
        ++m_LogCount.driftCount;
        m_LogCount.driftMax = std::max(m_LogCount.driftMax, s_Drift);

        // Far from where it was put, check after check (seen in game: one went 30 m off while
        // placed every frame, then came back): the game moves it itself. Its own AI runs a while.
        s_It->second.offPlace = s_Drift > m_Config.unfollowDrift ? s_It->second.offPlace + 1 : 0;

        if (s_It->second.offPlace >= 3) {
            const int s_Times = m_UnfollowCount[s_Npc.id]++;
            const double s_For = std::min(m_Config.unfollowTimeMax, m_Config.unfollowTime * static_cast<double>(1u << std::min(s_Times, 8)));
            m_UnfollowingUntil[s_Npc.id] = m_TickNow + s_For;
            s_It->second.offPlace = 0;
            ++m_LogCount.unfollowing;
            Log(LogLevel::Info, "npc", "%016llx doesn't stay where it is put (%.1f m off): its own AI runs it here for %.0f s",
                static_cast<unsigned long long>(s_Npc.id), s_Drift, s_For);
        }
    }
}

bool Session::Unfollowing(uint64_t p_Id) const {
    const auto s_It = m_UnfollowingUntil.find(p_Id);
    return s_It != m_UnfollowingUntil.end() && m_TickNow < s_It->second;
}

std::string Session::LinkSummary() const {
    if (!m_Conn)
        return {};

    const ConnectionStats s_Stats = m_Conn->Stats();
    char s_Text[256];
    std::snprintf(s_Text, sizeof(s_Text), " (rtt %.0f ms, loss %.1f%%, jitter %.0f ms, %llu packets out, %llu in, %llu resent, %zu waiting for an ack%s)",
        s_Stats.rttMs, s_Stats.lossPercent, s_Stats.jitterMs, static_cast<unsigned long long>(s_Stats.packetsSent),
        static_cast<unsigned long long>(s_Stats.packetsReceived), static_cast<unsigned long long>(s_Stats.resends), s_Stats.reliablePending,
        m_ConnectedAt >= 0.0 ? (", connected " + std::to_string(static_cast<int>(m_TickNow - m_ConnectedAt)) + " s").c_str() : "");
    return s_Text;
}

// Every 10 s while connected: the link, and how NPC sharing is doing. The first thing to read in
// a bug report about lag, NPCs out of place or sliding.
void Session::LogStats(double p_Now) {
    if (p_Now < m_NextStatsLog || !m_Conn)
        return;

    const double s_Span = m_LastStatsAt >= 0.0 ? std::max(0.5, p_Now - m_LastStatsAt) : 10.0;
    m_NextStatsLog = p_Now + 10.0;
    m_LastStatsAt = p_Now;
    const ConnectionStats s_Stats = m_Conn->Stats();
    const double s_InKbps = s_Stats.bytesReceived >= m_StatsBytesIn ? (s_Stats.bytesReceived - m_StatsBytesIn) * 8.0 / 1000.0 / s_Span : 0.0;
    const double s_OutKbps = s_Stats.bytesSent >= m_StatsBytesOut ? (s_Stats.bytesSent - m_StatsBytesOut) * 8.0 / 1000.0 / s_Span : 0.0;
    m_StatsBytesIn = s_Stats.bytesReceived;
    m_StatsBytesOut = s_Stats.bytesSent;
    const LogCounters c = m_LogCount;
    m_LogCount = {};

    if (!m_World.LogEnabled(LogLevel::Info))
        return;

    size_t s_Listed = 0, s_Ours = 0, s_Waiting = 0;

    if (IsSynced()) {
        for (const auto& s_Npc : Npcs()) {
            ++s_Listed;

            if (!s_Npc.Alive() || KnockedOut(s_Npc))
                continue;

            if (OwnerOf(s_Npc.id) == MyOwner())
                ++s_Ours;
            else if (!Streaming(s_Npc.id))
                ++s_Waiting;
        }
    }

    double s_DelaySum = 0.0;
    size_t s_DelayCount = 0;
    size_t s_Posed = 0;

    for (const auto& [s_Id, s_Puppet] : m_Puppets)
        if (m_Puppeted.count(s_Id)) {
            s_DelaySum += s_Puppet.xf.Delay();
            ++s_DelayCount;
            s_Posed += s_Puppet.posed ? 1 : 0;
        }

    Log(LogLevel::Info, "stats",
        "%s | link rtt %.0f ms (best %.0f), ping %.0f ms, loss %.1f%%, jitter %.0f ms, out %.0f kbps, in %.0f kbps, %zu unacked, %llu held a frame, %llu dropped, %llu came late%s"
        " | npcs %zu listed, %zu ours, %zu puppets, %zu theirs without data"
        " | sent %.1f snapshots/s (%.0f npcs/s), %.1f poses/s (%.1f whole, %.0f bones each), %zu posed"
        " | got %.1f snapshots/s (%.0f npcs/s), %.1f poses/s, %u waiting for a whole one, %zu puppets posed"
        " | %u changed hands, puppets +%u -%u (%u for no data, %u didn't stay put, %u hit by our 47) | puppet drift avg %.2f m, max %.2f m"
        " | playback delay npcs %.0f ms, partner %.0f ms",
        IsSynced() ? "together" : "connected, not together", s_Stats.rttMs, m_MinRtt < 1e8 ? m_MinRtt : 0.0, s_Stats.pingMs, s_Stats.lossPercent,
        s_Stats.jitterMs, s_OutKbps, s_InKbps, s_Stats.reliablePending, static_cast<unsigned long long>(s_Stats.unreliableDeferred),
        static_cast<unsigned long long>(s_Stats.unreliableDropped), static_cast<unsigned long long>(s_Stats.unreliableLate),
        m_Congested ? ", struggling" : "",
        s_Listed, s_Ours, m_Puppeted.size(), s_Waiting,
        c.snapshotsOut / s_Span, c.npcsOut / s_Span, c.posesOut / s_Span, c.posesFullOut / s_Span,
        c.posesOut ? static_cast<double>(c.poseBonesOut) / c.posesOut : 0.0, m_PoseIds.size(),
        c.snapshotsIn / s_Span, c.npcsIn / s_Span, c.posesIn / s_Span, c.posesWaiting, s_Posed,
        c.ownerChanges, c.puppetsOn, c.puppetsOff, c.staleReleased, c.unfollowing, c.claims,
        c.driftCount ? c.driftSum / c.driftCount : 0.0, c.driftMax,
        s_DelayCount ? s_DelaySum / s_DelayCount * 1000.0 : 0.0, m_RemoteAvatar.Delay() * 1000.0);
}

} // namespace coop
