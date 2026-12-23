// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <algorithm>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "Connection.h"
#include "Interpolation.h"
#include "Log.h"
#include "Protocol.h"
#include "Socket.h"

namespace coop {

// Everything the session needs from the game. The real implementation talks to ZHMModSDK;
// the tests use a fake world, so the sync logic runs and is tested without the game.
class IGameWorld {
public:
    virtual ~IGameWorld() = default;

    // The mod's log. The session asks LogEnabled first, so a quiet log costs no formatting.
    // p_Category is one word (net, sync, npc, ...), for filtering.
    virtual bool LogEnabled(LogLevel /*p_Level*/) const { return false; }
    virtual void Log(LogLevel /*p_Level*/, const char* /*p_Category*/, const std::string& /*p_Text*/) {}

    // True once the local 47 exists in a loaded mission scene.
    virtual bool IsInScene() const = 0;
    virtual SceneDesc CurrentScene() const = 0;

    virtual bool GetLocalAvatar(Transform& p_Out) const = 0;
    // Where our player looks; false (or not told): the plain view.
    virtual bool GetLocalSight(Sight&) const { return false; }
    virtual bool GetLocalOutfit(OutfitDesc& p_Out) const = 0;

    // Spawns the partner's stand-in on first call, then moves it.
    virtual void ShowRemoteAvatar(const Transform& p_Xf) = 0;
    virtual void HideRemoteAvatar() = 0;
    virtual void SetRemoteOutfit(const OutfitDesc& p_Outfit) = 0;

    // Skeleton pose of the local 47 / for the partner's stand-in. Optional: a world without
    // skeletons (the connection test) keeps the defaults.
    virtual bool GetLocalPose(Pose& /*p_Out*/) { return false; }
    // Our 47's skeleton (each bone's parent), the layout GetLocalPose is in; false if not known.
    virtual bool GetLocalSkeleton(std::vector<int16_t>& /*p_Out*/) { return false; }
    // The partner's, whenever it changes (empty: not known).
    virtual void SetRemoteSkeleton(const std::vector<int16_t>& /*p_Parents*/) {}
    virtual void ShowRemotePose(const Pose& /*p_Pose*/) {}

    // An NPC the local 47 is choking, killing or dragging (flags are NpcFlag_*), and the partner's
    // one shown here. Release comes once the partner's stream stops.
    virtual bool GetLocalVictim(uint64_t& /*p_Id*/, Transform& /*p_Xf*/, Pose& /*p_Pose*/, uint8_t& /*p_Flags*/) { return false; }
    virtual void ShowRemoteVictim(uint64_t /*p_Id*/, const Transform& /*p_Xf*/, const Pose& /*p_Pose*/, uint8_t /*p_Flags*/) {}
    virtual void ReleaseRemoteVictim() {}

    // Mission NPCs only; the partner's stand-in must not be listed.
    virtual void ListNpcs(std::vector<NpcState>& p_Out) const = 0;
    virtual void SetNpcTransform(uint64_t p_Id, const Transform& p_Xf) = 0;
    virtual void KillNpc(uint64_t p_Id) = 0;
    // The game itself said the NPC was killed here, a moment ago (its Kill event). A world that
    // can't tell says yes.
    virtual bool KilledHere(uint64_t p_Id) const { (void)p_Id; return true; }

    // Shared NPCs. A puppet is an NPC the partner's game runs: its AI is off here and it is
    // placed and posed from their stream; released, its AI runs here again (we own it now).
    virtual void SetNpcPuppet(uint64_t /*p_Id*/, bool /*p_Puppet*/) {}
    virtual void ShowNpcPose(uint64_t /*p_Id*/, const Pose& /*p_Pose*/) {}
    virtual void ClearNpcPose(uint64_t /*p_Id*/) {}
    // NPCs we own whose skeleton poses we send (near the partner): recorded from now on, and
    // their latest pose read back. Optional.
    virtual void WatchNpcPoses(const std::vector<uint64_t>& /*p_Ids*/) {}
    virtual bool GetNpcPose(uint64_t /*p_Id*/, Pose& /*p_Out*/) { return false; }

    virtual void OnPeerMissionEvent(const std::string& p_Name, const std::string& p_Json) = 0;

    // Scene items our player took or put back since the last call (see ItemChange).
    virtual void CollectItemChanges(std::vector<ItemChange>& p_Out) { (void)p_Out; }
    // The partner took one (hide it here) or put it back (show it there).
    virtual void ApplyPeerItem(const ItemChange& p_Change) { (void)p_Change; }
    // Out of sync (the partner left, restarted, went elsewhere): what they held is back here, and
    // what we hold gets reported again next time.
    virtual void ResetItems() {}
    // NPCs alert in our game by its own doing (not alerts we copied from the partner).
    virtual void CollectAlerts(std::vector<NpcAlert>& p_Out) { (void)p_Out; }
    // The partner's: the full set, replacing the last (empty: none, or the link is gone).
    virtual void ApplyPeerAlerts(const std::vector<NpcAlert>& p_Alerts) { (void)p_Alerts; }
    virtual void Notify(const std::string& p_Text) = 0;

    // Our player has paused (a pause menu is open); the partner has, so hold ours paused too.
    virtual bool IsLocallyPaused() const { return false; }
    virtual void SetPartnerPaused(bool /*p_Paused*/) {}
    // The partner restarted the mission we are both in: restart ours the way the pause menu does.
    virtual void RestartMission() {}

    // An NPC knocked out in the partner's game (by any means): knock ours out too.
    virtual void KnockOutNpc(uint64_t /*p_Id*/) {}
    // It is up in the partner's game (woken there, or only read as dead here): up here too. Like the
    // two above it may be asked again until the NPC reads that way.
    virtual void WakeNpc(uint64_t /*p_Id*/) {}
    // The partner's chat line or quick message, and an NPC (id) or place (id 0) they marked
    // (p_Kind: MarkKind_*, MarkKind_Remove when they took it back).
    virtual void OnPeerChat(const std::string& /*p_Text*/, bool /*p_Quick*/) {}
    virtual void OnPeerMark(uint64_t /*p_Id*/, const Vec3& /*p_Pos*/, uint8_t /*p_Kind*/) {}
};

struct SessionConfig {
    std::string playerName = "Agent";
    std::string modVersion = "0.16.0";
    std::string gameVersion = "unknown";

    double connectTimeout = 10.0;
    double timeout = 10.0;
    double avatarInterval = 1.0 / 30.0;
    double alertInterval = 0.2;
    double npcInterval = 1.0 / 15.0;
    double ownerCheckInterval = 0.5;
    double itemHashInterval = 3.0;   // the ledgers of items, doors and bodies are compared this often
    double itemHashQuiet = 2.5;      // not a group that changed this recently: the word of it may be on its way
    // Metres nearer the other player before an NPC changes hands, and the least time it then stays:
    // every change wakes an AI whose orders are as old as the hand-over (4 m and no wait had NPCs
    // between the players flip back and forth, sliding and walking through walls on resuming).
    float ownerHysteresis = 8.f;
    double ownerHoldTime = 8.0;
    // Who runs an NPC by where the players stand (the host leads): within ownerHostKeepRange of the
    // host's 47 it is the host's. The client runs those within ownerClaimRange of its own 47 that
    // aren't, and gives them back beyond ownerReleaseRange or once the host comes within
    // ownerHostTakeRange. "Whoever is nearer" (any distance) had every NPC a line between the two
    // players swept over change hands as they moved: puppets went 1, 117, 24, 163, 212 from one ten
    // seconds to the next in Paris, each change restarting an NPC's routine (seen in a live session's log).
    float ownerHostKeepRange = 40.f;
    float ownerClaimRange = 25.f;
    float ownerReleaseRange = 36.f;
    float ownerHostTakeRange = 32.f;
    // A puppet this far from where it was put, three checks running, runs its own AI for
    // unfollowTime, doubling each time it happens again up to unfollowTimeMax. 3 m let go 41 of a
    // session's 64 puppets for being 4 to 5 m off, though the pose pins draw a puppet where the
    // partner has it whatever its body does; let go for good after 20 s, 70 times (seen in live sessions).
    float unfollowDrift = 10.f;
    // A death is told once the NPC has read as dead this long (a knock-out reads as dead at first,
    // until the game's Pacify event comes: told as a death, the partner's game killed it), or
    // deathConfirmDown for one already known knocked out or dead at first sight. It is a game's to
    // tell only when that game runs the NPC, or the game itself said it was killed there (its Kill
    // event); otherwise it waits killEvidenceWait for that event and tells nothing: a puppet that
    // reads as dead for a moment is this game's mistake, and "the target randomly got eliminated"
    // in the game where it was fine.
    double deathConfirm = 0.25;
    double deathConfirmDown = 1.0;
    double killEvidenceWait = 3.0;
    // What the partner's game says of an NPC (dead, down, up again) is asked of ours until it shows:
    // again after this long, twice as long each time, at most lifeRetryMax. An actor not there yet,
    // or busy in an act, ignores the first call.
    double lifeRetry = 2.0;
    double lifeRetryMax = 10.0;
    // Each game lists who is down or dead in it this often; ours better off than that for lifeOffTime
    // (a kill on its way takes a moment) is put in the same state.
    double lifeListInterval = 2.0;
    double lifeOffTime = 3.0;
    double unfollowTime = 20.0;
    double unfollowTimeMax = 160.0;
    // An NPC at this alert level or above stays with the game that runs it (2: agitated, so
    // anything but calm): its search or fight is in that game's AI only, and handed over
    // mid-search it stood where it was with the other game's AI knowing nothing (was 4: alerted).
    uint8_t ownerBusyTension = 2;
    // A puppet whose stream has stopped this long runs its own AI again (the partner's copy isn't
    // in their mission yet, or no longer: frozen here it stood or slid where nobody put it).
    double puppetDataTimeout = 5.0;
    double npcPoseInterval = 1.0 / 12.0;
    // Poses are sent for owned NPCs this near the other player, the nearest this many: an NPC
    // without one walks on its puppet's own legs (its last orders), moonwalking and sliding.
    float npcPoseRange = 50.f;
    size_t npcPoseMax = 32;
    float npcPoseNear = 15.f;        // the nearest few within this get every round, within npcPoseMid every
    float npcPoseMid = 30.f;         // other round, the rest every third
    double npcPoseFullEvery = 2.0;   // a whole pose this often (between, only the bones that changed)
    float puppetNearRange = 150.f;   // puppets nearer the local player are placed every frame
    double npcScanRate = 30.0;      // local NPC scans per second (deaths, drift correction)
    double interpolationDelay = 0.2; // 0.1 froze and jumped over the internet (Tailscale) whenever packets bunched up
    // Playback delay follows the link between these: about 70 ms on a LAN, more when packets bunch up.
    bool adaptiveDelay = true;
    double interpolationMin = 0.08;
    double interpolationMax = 0.35;
    float npcFarRange = 60.f;        // owned NPCs farther than this from the partner are sent at a quarter of the rate
    size_t npcPoseFullRate = 8;      // at most this many poses at the full rate
    // Waiting this long, at most, for a partner whose game said it is loading.
    double busyGraceMax = 180.0;

    // Different game builds can still play together; NPCs whose ids differ simply don't sync.
    // Freelancer missions: what lies about is each player's own to take home, so the partner taking a
    // thing leaves it in our game, and what they brought never appears in ours.
    bool freelancerOwnLoot = true;
    bool allowGameVersionMismatch = true;

    NpcCorrectionPolicy npcPolicy;
};

enum class SessionRole { None, Host, Client };
enum class SessionState { Idle, Listening, Connecting, Connected, Failed };

const char* SessionStateName(SessionState p_State);

// The last sync check (MsgNpcCheck): the partner's NPC positions against ours.
struct NpcSyncReport {
    double at = -1.0;          // session time it was made; below 0: none yet
    bool complete = true;      // every part of the partner's check arrived
    size_t compared = 0;       // NPCs alive (or dead) in both games
    size_t same = 0;           // within 1 m of each other
    size_t fewMetres = 0;  // 1 to 5 m apart
    size_t outOfPlace = 0; // more than 5 m apart
    size_t onlyTheirs = 0;     // the partner's game lists it, ours doesn't
    size_t onlyOurs = 0;
    size_t lifeDiffers = 0;    // alive in one game, dead or knocked out in the other
    std::string worst;         // the worst few, with why
};

struct SessionStatus {
    SessionRole role = SessionRole::None;
    SessionState state = SessionState::Idle;
    std::string message;
    std::string peerName;
    std::string peerGameVersion;
    std::string peerModVersion;
    std::string peerAddress;
    bool synced = false;
    uint32_t epoch = 0;
    SceneDesc hostScene;
    SceneDesc peerScene; // host: the mission the client last said it is in, if it isn't ours
    size_t npcsTracked = 0;
    uint64_t posesReceived = 0;
    // Shared NPCs: how many each game runs, and the last ownership check (host).
    size_t npcsPuppeted = 0;
    size_t npcsOwnedByClient = 0;
    std::string ownerCheck;
    NpcSyncReport npcCheck;
    ConnectionStats stats;
    bool peerBusy = false;       // the partner's game is loading
    bool peerPaused = false;     // the partner has their pause menu open
    bool congested = false;      // the link is struggling: NPC detail is sent less often
    bool lostConnection = false; // failed by a timeout or overload (worth reconnecting), not refused or ended
    double playbackDelayMs = 0.0;
    double sendKbps = 0.0;
    double receiveKbps = 0.0;
    // What had to be put right, and what is still being: NPCs whose life state differed, changes by the
    // partner to things we changed later.
    uint64_t livesRepaired = 0;
    uint64_t itemsRepaired = 0; // items, doors and bodies found to differ from the host's game and put right
    size_t livesPending = 0;
    size_t itemsTracked = 0;
    std::string lastRepair;
    double lastRepairAgo = -1.0;
    // What the partner's loading is at (LoadStage_*), and the scene, while peerBusy.
    uint8_t peerBusyStage = LoadStage_None;
    std::string peerBusyScene;
    // What the partner is up to (their alert level, menu, mission stats), if heard lately.
    bool peerStateKnown = false;
    MsgPlayerState peerState;
    // Seconds since the partner was last heard from (connected only).
    double peerSilence = 0.0;
    uint32_t floodDropped = 0; // chat lines, marks and events of theirs dropped as a flood
};

class Session {
public:
    Session(IGameWorld& p_World, SessionConfig p_Config);
    ~Session();

    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // Host on an already-bound socket.
    void Host(std::unique_ptr<IDatagramSocket> p_Socket);
    void Join(std::unique_ptr<IDatagramSocket> p_Socket, const Endpoint& p_Host, double p_Now);
    void Leave(const std::string& p_Reason, double p_Now);
    // Host: sends the partner away (they are told why) and waits for someone else.
    void KickPeer(const std::string& p_Reason, double p_Now);

    void Tick(double p_Now, float p_Dt);

    // The game calls these when a mission finishes loading and when it is torn down.
    void OnLocalSceneLoaded();
    void OnLocalSceneUnloaded();

    void SendMissionEvent(const std::string& p_Name, const std::string& p_Json);
    void SendChat(const std::string& p_Text, bool p_Quick = false);
    // An NPC (id) or a place (id 0) our player marked for the partner (or took back: MarkKind_Remove).
    void SendMark(uint64_t p_Id, const Vec3& p_Pos, uint8_t p_Kind = MarkKind_Normal);
    // Our game is about to stall for up to p_Seconds (a load), or is done (0): the partner waits.
    // With what the load is at, and the scene it loads if known.
    void NotifyBusy(double p_Now, uint16_t p_Seconds, uint8_t p_Stage = LoadStage_Loading, const std::string& p_Scene = {});
    // What our player is up to, sent to the partner a few times a second (and soon after it changes).
    void SetLocalPlayerState(const MsgPlayerState& p_State) { m_LocalState = p_State; }
    // Our player restarted p_Scene (not one restarted for the partner): theirs restarts too.
    void OnLocalRestart(const std::string& p_Scene);

    // Our game has a reason to run an NPC itself: our 47 hit it (a shot, a thrown item, a blow),
    // or it started looking into something only our game knows of (a coin our 47 threw). If the
    // partner's game runs it (a puppet here, whose AI is off and ignores all that), ours runs it
    // from now on for p_Seconds, and the host is told (a client's claim). One we run already stays
    // ours that long too, however the players stand. Called again, it keeps the claim.
    void ClaimNpc(uint64_t p_Id, double p_Now, double p_Seconds = 3.0, const char* p_Why = "hit by our 47");

    // Client only: the mission the host is in.
    bool GetHostScene(SceneDesc& p_Out) const;

    // Freelancer: what our campaigns were last made from. Kept over a lost connection; the host's
    // reach a client that joins later too.
    void SetFreelancer(const FreelancerInputs& p_Inputs);
    // Client only: the host's, none if it hasn't been told.
    const std::optional<FreelancerInputs>& HostFreelancer() const { return m_HostFreelancer; }
    // Where we stand in our campaign, told to the partner whenever it changes; and where they do.
    void SetFreelancerPlan(const FreelancerPlan& p_Plan);
    const FreelancerPlan& PeerFreelancerPlan() const { return m_PeerPlan; }

    // Client only: when the client starts p_Loading, should it load the host's mission instead?
    // Only within the same location: players can each own different locations (for example
    // one has the full game and the other only Part One), and nobody is sent somewhere they
    // didn't start themselves.
    bool RedirectFor(const SceneDesc& p_Loading, SceneDesc& p_Out) const;

    SessionStatus Status() const;

    // Client only: the host's NPCs as last received (for tools such as the test bot).
    void GetHostNpcs(std::vector<NpcState>& p_Out) const;
    bool Active() const { return m_Role != SessionRole::None; }
    bool Synced() const { return IsSynced(); }

    SessionConfig& Config() { return m_Config; }

private:
    void ReceivePackets(double p_Now);
    void HandleMessage(const Message& p_Msg, double p_Now);
    void HandleHello(const MsgHello& p_Hello, double p_Now);
    void RejectStranger(const Endpoint& p_From, const std::string& p_Reason);

    void UpdateScene();
    void UpdateAvatar(double p_Now);
    void UpdateOutfit();
    void UpdateSkeleton(double p_Now);
    void UpdateNpcsHost(double p_Now);
    void UpdateNpcsClient(float p_Dt);
    void UpdateItems();
    void RecordItems();
    void ResendItems();
    void OnPeerItem(const MsgItem& p_Msg, double p_Now);
    // Shared NPCs: ownership (host), sending ours, playing the partner's.
    void UpdateSharedNpcs(double p_Now);
    void SetOwners(const std::vector<NpcOwnership>& p_Changes);
    void ReconcilePuppets();
    bool Streaming(uint64_t p_Id) const; // the partner's positions for this NPC are arriving
    bool Unfollowing(uint64_t p_Id) const; // a puppet that wouldn't stay put, running its own AI a while
    void ReleasePuppets();
    void UpdatePuppets(double p_Now);
    uint8_t MyOwner() const { return m_Role == SessionRole::Client ? NpcOwner_Client : NpcOwner_Host; }
    uint8_t OwnerOf(uint64_t p_Id) const {
        const auto s_It = m_NpcOwner.find(p_Id);
        return s_It == m_NpcOwner.end() ? static_cast<uint8_t>(NpcOwner_Host) : s_It->second;
    }
    void UpdateAlerts(double p_Now);
    void UpdatePause();
    bool m_SentPause = false;
    bool m_PartnerPaused = false;

    // Every NPC, listed once a tick at most (each list walks every actor in the level).
    const std::vector<NpcState>& Npcs();
    std::vector<NpcState> m_NpcCache;
    bool m_NpcCacheValid = false;

    // The log (see IGameWorld::Log): printf-style, formatted only when that level is on.
    template <class... A>
    void Log(LogLevel p_Level, const char* p_Category, const char* p_Format, A... p_Args) const {
        if (!m_World.LogEnabled(p_Level))
            return;

        char s_Text[768];
        std::snprintf(s_Text, sizeof(s_Text), p_Format, p_Args...);
        m_World.Log(p_Level, p_Category, s_Text);
    }

    // What the 10-second health line (LogStats) reports, counted since the last one.
    struct LogCounters {
        uint32_t snapshotsOut = 0, npcsOut = 0, snapshotsIn = 0, npcsIn = 0;
        uint32_t posesOut = 0, posesIn = 0;
        uint32_t posesFullOut = 0, poseBonesOut = 0, posesWaiting = 0; // waiting: changes for a pose we hadn't got
        uint32_t unfollowing = 0; // puppets that didn't stay where they were put, given their AI back
        uint32_t claims = 0;      // NPCs our 47 hit, taken over from the partner's game
        uint32_t ownerChanges = 0, puppetsOn = 0, puppetsOff = 0, staleReleased = 0;
        // How far puppets had got from where we last put them (their legs keep walking).
        double driftSum = 0.0;
        uint32_t driftCount = 0;
        float driftMax = 0.f;
    };
    LogCounters m_LogCount;
    double m_NextStatsLog = 0.0;
    double m_ConnectedAt = -1.0;
    double m_LastStatsAt = -1.0;
    uint64_t m_StatsBytesIn = 0;
    uint64_t m_StatsBytesOut = 0;
    void LogStats(double p_Now);

    // The sync check: ours to the partner every 10 s, theirs put together and compared.
    void SendNpcCheck(double p_Now);
    void OnNpcCheck(const MsgNpcCheck& p_Msg, double p_Now);
    void FinishNpcCheck(double p_Now);
    double m_NextNpcCheck = 0.0;
    uint16_t m_NpcCheckRound = 0;
    struct CheckIn {
        uint16_t round = 0;
        uint8_t parts = 0;
        uint8_t got = 0;
        bool open = false;
        double startedAt = 0.0;
        std::vector<NpcCheckEntry> npcs;
    } m_CheckIn;
    NpcSyncReport m_LastCheck;
    uint16_t m_CheckDone = 0; // the last round finished
    void MeasurePuppetDrift();
    std::string LinkSummary() const;

    // The link: congestion (less NPC detail while it lasts) and the bandwidth we use.
    void UpdateLink(double p_Now);
    double RateScale() const { return m_Congested ? 2.0 : 1.0; }
    bool m_Congested = false;
    int m_StruggleChecks = 0;
    double m_CongestedSeen = -100.0;
    double m_NextLinkCheck = 0.0;
    double m_MinRtt = 1e9;
    uint64_t m_LinkBytes = 0;
    double m_LinkBytesAt = 0.0;
    double m_SendKbps = 0.0;
    double m_ReceiveKbps = 0.0;
    uint64_t m_LinkBytesIn = 0;
    double m_CongestionToldAt = -1000.0;

    // Our player's state for the partner, and theirs.
    void UpdatePlayerState(double p_Now);
    MsgPlayerState m_LocalState;
    MsgPlayerState m_LocalStateSent;
    double m_NextStateSend = 0.0;
    double m_LastStateSend = -100.0;
    MsgPlayerState m_PeerState;
    double m_PeerStateAt = -1.0;

    // A partner (or a stranger's game) flooding us: chat, marks and events past a sane rate are dropped.
    struct RateGate {
        double tokens = -1.0;
        double last = 0.0;

        bool Take(double p_Now, double p_PerSecond, double p_Burst) {
            if (tokens < 0.0)
                tokens = p_Burst;

            tokens = std::min(p_Burst, tokens + std::max(0.0, p_Now - last) * p_PerSecond);
            last = p_Now;

            if (tokens < 1.0)
                return false;

            tokens -= 1.0;
            return true;
        }
    };
    bool Admit(RateGate& p_Gate, double p_Now, double p_PerSecond, double p_Burst);
    RateGate m_ChatGate, m_MarkGate, m_EventGate;
    uint32_t m_FloodDropped = 0;
    double m_FloodToldAt = -100.0;

    // Stalls: the partner's announced load, and our own frame gaps (packets waited unread meanwhile).
    double m_PeerBusyUntil = 0.0;
    uint8_t m_PeerBusyStage = LoadStage_None;
    std::string m_PeerBusyScene;
    double m_LastTick = -1.0;
    double m_StallGraceUntil = 0.0;
    bool m_LostConnection = false;

    // NPCs known knocked out in either game (announced once).
    std::unordered_set<uint64_t> m_KnownDown;
    struct SentPose {
        Pose pose;           // as the partner has it (packed and unpacked, as on the wire)
        double time = -100.0;
        double fullAt = -100.0;
    };
    std::unordered_map<uint64_t, SentPose> m_PoseSent; // the last pose sent of each NPC we run
    uint32_t m_PoseRound = 0;
    // A transform stream and its pose stream played back on one delay, the one the worse needs.
    void PlayPair(SnapshotBuffer& p_Xf, PoseBuffer& p_Pose);

    void SendSceneInfo();
    void SendSceneReady(uint32_t p_Epoch);
    void SendClientScene();
    void OnSyncChanged(bool p_Synced);

    void DropPeer(const std::string& p_Reason);
    void Fail(const std::string& p_Reason);
    void ResetSceneState();
    void FlushTo(double p_Now);

    bool IsSynced() const;
    uint32_t SyncedEpoch() const;

    IGameWorld& m_World;
    SessionConfig m_Config;

    std::unique_ptr<IDatagramSocket> m_Socket;
    double m_ArrivedAt = 0.0;  // when the datagram being handled reached this PC
    double m_LastTickAt = 0.0;
    std::unique_ptr<Connection> m_Conn;

    SessionRole m_Role = SessionRole::None;
    SessionState m_State = SessionState::Idle;
    std::string m_Message;
    std::string m_PeerName;
    std::string m_PeerGameVersion;
    std::string m_PeerModVersion;
    double m_ConnectStart = 0.0;
    double m_PeerAcceptedAt = 0.0;
    bool m_PeerHandshaken = false;

    // Scene. The host owns the epoch counter; every mission load gets a new epoch so
    // late packets from a previous mission can never touch the current one.
    bool m_LocalInScene = false;
    uint32_t m_Epoch = 0;           // host: current scene epoch; client: host's epoch
    SceneDesc m_HostScene;          // client: host's mission (empty when host is in menus)
    uint32_t m_PeerReadyEpoch = 0;  // host: epoch the client reported ready for
    uint32_t m_LocalReadyEpoch = 0; // client: epoch we told the host we are ready for
    bool m_WasSynced = false;
    bool m_ToldAboutMismatch = false;
    SceneDesc m_PeerScene;          // host: where the client says it is when that isn't our mission

    // Avatar
    double m_NextAvatarSend = 0.0;
    SnapshotBuffer m_RemoteAvatar;
    PoseBuffer m_RemotePose;
    Pose m_PoseScratch;
    uint64_t m_PosesReceived = 0;
    SnapshotBuffer m_VictimXf;
    PoseBuffer m_VictimPose;
    uint64_t m_VictimId = 0;
    uint8_t m_VictimFlags = 0;
    double m_VictimLastReceive = -100.0;
    bool m_VictimShown = false;
    Transform m_VictimXfScratch;
    Pose m_VictimPoseScratch;
    MsgVictimPose m_VictimSend;

    void ResetVictim();
    bool m_RemoteAvatarShown = false;
    bool m_HasLocalOutfitSent = false;
    OutfitDesc m_LastSentOutfit;
    bool m_HasRemoteOutfit = false;
    std::vector<int16_t> m_LastSentSkeleton;
    bool m_HasLocalSkeletonSent = false;
    double m_NextSkeletonCheck = 0.0;
    std::vector<int16_t> m_SkeletonScratch;
    OutfitDesc m_RemoteOutfit;

    // NPCs
    uint32_t m_NpcTick = 0;
    double m_NextNpcSend = 0.0;
    double m_NextNpcScan = 0.0;
    float m_NpcScanDt = 0.f;
    std::unordered_map<uint64_t, bool> m_HostNpcAlive;      // host: last seen alive state
    std::unordered_map<uint64_t, NpcState> m_HostNpcs;      // client: latest host state
    std::unordered_set<uint64_t> m_HostDead;                // client: deaths announced by the host
    std::unordered_map<uint64_t, bool> m_ClientNpcAlive;    // client: last seen local alive state
    // The latest change to each item, door and moved body in this level, by either game. What a lost
    // connection swallowed is told again from here, and of two changes to one thing the later stands
    // in both games. Kept over a reconnect, gone with the level.
    struct ItemRecord {
        ItemChange change;
        double at = 0.0;
        bool ours = false;
    };
    static uint64_t ItemKey(const ItemChange& p_Change);
    std::unordered_map<uint64_t, ItemRecord> m_Items;
    // Every now and then the two ledgers are compared by hashes, a group at a time.
    static size_t ItemGroup(uint64_t p_Key) { return static_cast<size_t>((p_Key * 0x9E3779B97F4A7C15ull) >> 58); }
    std::array<uint32_t, kItemHashGroups> HashItems() const;
    void SendItemHashes(double p_Now);
    void OnItemHashes(const MsgItemHashes& p_Msg);
    void SendFreelancer();
    void SendFreelancerPlan();
    void OnFreelancerPlan(FreelancerPlan p_Plan);
    void TellFreelancerGap();
    // Whether something from the partner may touch our world where we are now (see Session.cpp).
    bool MayTouchOurs(MsgType p_Type) const;
    bool MayTouchOurs(const std::string& p_Event) const;
    FreelancerSite m_LocalSite = FreelancerSite::None;
    SceneDesc m_TogetherIn; // the mission we were last both in
    std::optional<FreelancerInputs> m_OwnFreelancer;
    std::optional<FreelancerInputs> m_HostFreelancer;
    FreelancerPlan m_OwnPlan, m_PeerPlan;
    std::string m_ToldGap; // the two scenes last said not to meet
    std::array<double, kItemHashGroups> m_ItemGroupTouched {};
    std::array<uint8_t, kItemHashGroups> m_ItemGroupOff {}; // differed this many times in a row
    double m_NextItemHash = 0.0;
    // NPCs' life states, kept the same in both games (see UpdateLives).
    struct WantedLife {
        NpcLife life = NpcLife::Down;
        double nextTry = 0.0;
        int tries = 0;
    };
    static NpcLife LifeOf(const NpcState& p_Npc);
    void WantLife(uint64_t p_Id, NpcLife p_Life, const char* p_Why);
    bool WantsUp(uint64_t p_Id) const;
    void UpdateLives(double p_Now);
    void SendLives(double p_Now);
    void OnNpcWoke(uint64_t p_Id);
    void OnNpcDoubt(uint64_t p_Id);
    void OnNpcLives(const MsgNpcLives& p_Msg, double p_Now);
    std::unordered_map<uint64_t, WantedLife> m_WantLife;    // the partner's word, not shown here yet
    std::unordered_set<uint64_t> m_DownSeen;                // knocked out here, really
    std::unordered_map<uint64_t, double> m_UpSince;         // of those, up again: since when
    std::unordered_map<uint64_t, double> m_WokeAt;          // when it last woke, in either game
    std::unordered_set<uint64_t> m_DeadKnown;               // dead by both games' word
    std::unordered_set<uint64_t> m_Doubted;                 // reads as dead here, asked the partner about
    std::unordered_map<uint64_t, double> m_LifeOffSince;    // worse in the partner's list: since when
    double m_NextLifeList = 0.0;
    size_t m_LifeListAt = 0;
    uint64_t m_LivesRepaired = 0;
    uint64_t m_ItemsRepaired = 0;
    std::string m_LastRepair;
    double m_LastRepairAt = -1.0;
    std::unordered_map<uint64_t, double> m_DeadSince;      // NPCs reading as dead here, not told yet: since when
    // Whether this game may tell the partner an NPC died (see deathConfirm); false = not yet.
    // p_Decided is set when it is settled either way.
    bool MayTellDeath(uint64_t p_Id, bool p_FirstSight, double p_Now, uint8_t p_Ours, bool& p_Decided);
    std::unordered_set<uint64_t> m_KillRequested;           // client: kill requests already sent

    struct SentNpc {
        Transform xf;
        double time;
    };

    std::unordered_map<uint64_t, SentNpc> m_NpcSent;        // what the partner last got of the NPCs we run

    std::vector<NpcState> m_NpcScratch;

    // Shared NPCs
    std::unordered_map<uint64_t, uint8_t> m_NpcOwner; // both: who runs each NPC (absent: the host)
    struct Puppet {
        // NPCs are sent only while they move (and every 2 s): a longer gap means it stood still.
        Puppet() { xf.SetHoldGap(0.6); }
        SnapshotBuffer xf { 0.2 };
        PoseBuffer pose { 0.2 };
        Pose poseNow;               // the stream's latest whole pose (changes laid over the last full one)
        uint32_t poseTimeMs = 0;
        bool hasPoseTime = false;
        double lastPose = -100.0;
        double lastData = -100.0; // when its last position arrived
        Transform placed;         // where we last put it (for the log's drift figure)
        bool hasPlaced = false;
        int offPlace = 0;           // drift checks in a row it was far from where we put it
        bool posed = false;
    };
    std::unordered_map<uint64_t, double> m_OwnerChangedAt; // host: when each NPC last changed hands
    double m_TickNow = 0.0;                                 // the time of the tick under way
    std::unordered_map<uint64_t, Puppet> m_Puppets;   // NPCs the partner runs, as they stream them
    std::unordered_set<uint64_t> m_Puppeted;          // NPCs the world has as puppets now
    // Puppets that don't stay where they're put (the game moves them itself: a scripted walk, a
    // ladder, a vehicle): their own AI runs until then, so at least their legs match their path.
    std::unordered_map<uint64_t, double> m_UnfollowingUntil;
    std::unordered_map<uint64_t, int> m_UnfollowCount; // times each was let go (the next time doubles)
    Transform m_RemoteAvatarLast;
    Sight m_RemoteSight;
    bool m_HaveRemoteAvatar = false;
    double m_NextOwnerCheck = 0.0;
    // Host: NPCs the client's game says are after the client's 47 (hunting, arresting, fighting),
    // and until when (the client sends its alerts a few times a second).
    std::unordered_map<uint64_t, double> m_ClientChasedUntil;
    // The NPC our 47 is in contact with (fighting, choking, subduing), standing, and until when:
    // it must be run by our own game. On the client it was a puppet whose AI the partner's game
    // ran, and fists went through it without a reaction. The host keeps its own; a client's is
    // handed to it (and its own copy stops being a puppet at once).
    uint64_t m_ContactId = 0;
    double m_ContactUntil = -1.0;
    // NPCs our 47 hit (ClaimNpc), ours to run until then.
    std::unordered_map<uint64_t, double> m_ClaimedUntil;
    std::unordered_map<uint64_t, double> m_ClaimToldUntil; // client: what the host was last told
    bool Claimed(uint64_t p_Id) const {
        const auto s_It = m_ClaimedUntil.find(p_Id);
        return s_It != m_ClaimedUntil.end() && m_LastTick < s_It->second;
    }
    bool InContact(uint64_t p_Id) const { return p_Id != 0 && ((p_Id == m_ContactId && m_LastTick < m_ContactUntil) || Claimed(p_Id)); }
    double m_NextNpcPoseSend = 0.0;
    uint32_t m_PuppetFrame = 0;
    std::vector<uint64_t> m_PoseIds;
    MsgNpcPose m_NpcPoseSend;
    Pose m_NpcPoseScratch;
    Pose m_NpcPoseRead;
    std::vector<NpcState> m_SharedScratch;
    std::string m_OwnerCheck;
    std::vector<ItemChange> m_ItemScratch;
    MsgAlerts m_AlertSend;
    double m_NextAlertSend = 0.0;
    std::vector<std::vector<uint8_t>> m_OutScratch;
};

} // namespace coop
