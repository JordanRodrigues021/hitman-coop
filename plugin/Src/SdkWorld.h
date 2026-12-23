// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "coop/Session.h"
#include "coop/StandInPlace.h"
#include "coop/TreeWalk.h"

#include "Log.h"
#include "PartnerPuppet.h"
#include "PoseHook.h"
#include "WorldScript.h"

#include "Glacier/EntityFactory.h"
#include "Glacier/Enums.h"
#include "Glacier/ZEntity.h"
#include "Glacier/ZMath.h"
#include "Glacier/ZResource.h"

class ZActor;
class ZGlobalOutfitKit;
class ZTemplateEntityFactory;
class IItem;
class IItemBase;

// IGameWorld backed by the running game through ZHMModSDK. Game thread only,
// except the toast list which the render thread reads under m_ToastMutex.
class SdkWorld final : public coop::IGameWorld {
public:
    SdkWorld();

    // coop::IGameWorld
    bool IsInScene() const override { return m_InScene; }
    bool LogEnabled(coop::LogLevel p_Level) const override { return CoopLog::On(p_Level); }
    void Log(coop::LogLevel p_Level, const char* p_Category, const std::string& p_Text) override { CoopLog::Write(p_Level, p_Category, p_Text); }
    coop::SceneDesc CurrentScene() const override { return m_Scene; }
    bool GetLocalAvatar(coop::Transform& p_Out) const override;
    bool GetLocalSight(coop::Sight& p_Out) const override;
    mutable int m_ZoomTold = -1; // what the log last heard: nothing yet in this mission, plain, zoomed
    bool GetLocalOutfit(coop::OutfitDesc& p_Out) const override;
    void ShowRemoteAvatar(const coop::Transform& p_Xf) override;
    void HideRemoteAvatar() override;
    void SetRemoteOutfit(const coop::OutfitDesc& p_Outfit) override;
    bool GetLocalPose(coop::Pose& p_Out) override;
    void ShowRemotePose(const coop::Pose& p_Pose) override;
    bool GetLocalSkeleton(std::vector<int16_t>& p_Out) override;
    void SetRemoteSkeleton(const std::vector<int16_t>& p_Parents) override;
    bool GetLocalVictim(uint64_t& p_Id, coop::Transform& p_Xf, coop::Pose& p_Pose, uint8_t& p_Flags) override;
    void ShowRemoteVictim(uint64_t p_Id, const coop::Transform& p_Xf, const coop::Pose& p_Pose, uint8_t p_Flags) override;
    void ReleaseRemoteVictim() override;
    void ListNpcs(std::vector<coop::NpcState>& p_Out) const override;
    void SetNpcTransform(uint64_t p_Id, const coop::Transform& p_Xf) override;
    void SetNpcPuppet(uint64_t p_Id, bool p_Puppet) override;
    bool IsLocallyPaused() const override;
    void SetPartnerPaused(bool p_Paused) override;
    void RestartMission() override;
    // A restart we made for the partner: not told back to them (see HitmanCoop's scene load).
    bool TakeRestartForPartner() {
        const bool s_Was = m_RestartForPartner;
        m_RestartForPartner = false;
        return s_Was;
    }
    bool m_RestartForPartner = false;
    // The partner's restart, made from the frame update once our mission is playing and nothing of
    // ours holds it paused (see UpdateRestart).
    void UpdateRestart(bool p_Playing);
    double m_RestartAskedAt = -1.0;
    void ShowNpcPose(uint64_t p_Id, const coop::Pose& p_Pose) override;
    void ClearNpcPose(uint64_t p_Id) override;
    void WatchNpcPoses(const std::vector<uint64_t>& p_Ids) override;
    bool GetNpcPose(uint64_t p_Id, coop::Pose& p_Out) override;
    // Puppets asked for before the mission has run a few seconds (their AI must have set itself
    // up first, like the stand-in's), applied once it has.
    std::unordered_map<uint64_t, bool> m_PendingPuppets;
    // NPCs the session made puppets (run by the partner's game), so letting go of the partner's
    // victim leaves one of them a puppet.
    std::unordered_set<uint64_t> m_SessionPuppets;
    // Alert levels we raised for the partner's alerts (see ApplyPeerAlerts): let down again once
    // their alert ends, and never told back as ours.
    std::unordered_map<uint64_t, int32_t> m_RaisedForPeer;
    double m_PeerAlertsAt = -100.0;
    double m_SceneReadyAt = 0.0;
    void ApplyPendingPuppets();
    std::vector<PoseHook::Bone> m_NpcPoseBones;
    void KillNpc(uint64_t p_Id) override;
    void OnPeerMissionEvent(const std::string& p_Name, const std::string& p_Json) override;
    void CollectItemChanges(std::vector<coop::ItemChange>& p_Out) override;
    void ApplyPeerItem(const coop::ItemChange& p_Change) override;
    void ResetItems() override;
    void CollectAlerts(std::vector<coop::NpcAlert>& p_Out) override;
    void ApplyPeerAlerts(const std::vector<coop::NpcAlert>& p_Alerts) override;
    size_t m_PeerAlertCount = 0; // NPCs kept alert for the partner (test channel)
    void Notify(const std::string& p_Text) override;
    void KnockOutNpc(uint64_t p_Id) override;
    void WakeNpc(uint64_t p_Id) override;
    void OnPeerChat(const std::string& p_Text, bool p_Quick) override;
    void OnPeerMark(uint64_t p_Id, const coop::Vec3& p_Pos, uint8_t p_Kind) override;

    // Notifications come in kinds, each its own colour; the same line again within a few seconds
    // counts up instead of stacking.
    enum class ToastKind { Info, Partner, Chat, Warning };
    void NotifyAs(ToastKind p_Kind, const std::string& p_Text);

    // Marks: an NPC (followed as it moves) or a place, by our player or the partner, shown on
    // both screens for a while (Settings: how long, and how many each).
    void SetMarkRules(double p_Seconds, int p_Max) { m_MarkSeconds = p_Seconds; m_MaxMarks = p_Max; }
    double MarkSeconds() const { return m_MarkSeconds; }
    // What our player is aiming at (the screen centre): the NPC nearest the line of sight, or the
    // floor where that line meets it. False if neither.
    bool PickAimed(uint64_t& p_Id, coop::Vec3& p_Pos, std::string& p_Label);
    void AddMark(uint64_t p_Id, const coop::Vec3& p_Pos, bool p_Ours, const std::string& p_Label, bool p_Danger = false);
    // Our own mark on that NPC (or, for a place, within a few metres of it), if one is up: how
    // long ago it was made and whether it warns of danger.
    bool OurMarkOn(uint64_t p_Id, const coop::Vec3& p_Pos, double& p_Age, bool& p_Danger) const;
    // That one mark of ours or the partner's taken away.
    void RemoveMark(bool p_Ours, uint64_t p_Id, const coop::Vec3& p_Pos);
    // Once a frame: a marked NPC that went down takes its mark with it (and both are told).
    void UpdateMarks();
    void SetViewSize(float p_Width, float p_Height) { m_ViewWidth = p_Width; m_ViewHeight = p_Height; }
    // The partner's disguise as the game names it ("Kitchen Assistant"), or "their suit".
    std::string PartnerDisguise() const;
    // Our partner's pause holds ours this long at most (an AFK partner can't freeze our game).
    static constexpr double c_PauseHoldMax = 120.0;
    void UpdatePauseCap();
    // Soft system sounds for the partner's chat, marks and alerts.
    void SetSounds(bool p_On) { m_Sounds = p_On; }
    // The partner asked where we are (or we asked): their name tag and arrow pulse a few seconds.
    void Pulse() { m_PulseUntil = m_Now + 5.0; }
    // Distances said in feet instead of metres.
    void SetFeet(bool p_On) { m_Feet = p_On; }
    std::string Distance(float p_Metres) const;
    // Which partner notifications show (the chat log and history keep everything).
    void SetToastFilter(bool p_KillFeed, bool p_Challenges, bool p_Alerts, bool p_Chat) {
        m_ToastKillFeed = p_KillFeed;
        m_ToastChallenges = p_Challenges;
        m_ToastAlerts = p_Alerts;
        m_ToastChat = p_Chat;
    }
    // The partner's pause holds ours unless it is only their map or notebook and we said so.
    void SetPartnerMenuIgnored(bool p_Ignored) { m_PartnerMenuIgnored = p_Ignored; }
    // Mission events of ours first (ready checks, countdowns ...): true when it handled one.
    std::function<bool(const std::string&, const std::string&)> m_EventHook;
    // The partner's signal (Signal_*) over their head, and since when.
    int m_PartnerSignal = -1;
    double m_PartnerSignalAt = -100.0;
    // Living mission targets, for the radar's target assist.
    bool m_ListTargets = false;
    // Freelancer: the partner's own targets and suspects, shown to us too.
    void SetPartnerPeople(const coop::FreelancerPlan& p_Plan);
    std::string TestPartnerPeople(size_t p_Count);

    // What the overlay draws, gathered on the game thread each frame for the render thread.
    struct Overlay {
        bool inMission = false;
        bool hidden = false;        // a game menu or a cutscene: nothing drawn over it
        bool partnerShown = false;
        coop::Vec3 partnerHead;
        coop::Vec3 partnerFeet;
        float partnerDistance = 0.f;
        float partnerHeight = 0.f;  // metres above our 47 (below: negative)
        std::string partnerDisguise;
        // The partner's silhouette while our Instinct is held: their stand-in's bones in the world,
        // each with its parent's index (-1 for the root).
        bool instinct = false;
        bool gameGlow = false;      // the game's own Instinct glow shows the partner: nothing drawn over it
        std::vector<coop::Vec3> partnerBones;
        std::vector<int32_t> partnerParents;
        bool pulse = false;         // "where are you?": the partner's tag stands out
        int signal = -1;            // the partner's signal over their head (Signal_*), -1: none
        float signalAge = 0.f;
        float markSeconds = 20.f;
        std::vector<coop::Vec3> targets; // target assist (radar), if on
        struct Person {
            coop::Vec3 head, feet;
            float distance = 0.f;
            bool suspect = false;
        };
        std::vector<Person> partnerPeople; // the partner's Freelancer targets and suspects
        coop::Vec3 camera;
        coop::Vec3 cameraForward;
        coop::Vec3 cameraRight;     // the screen's right, in the world (the radar's sideways)
        coop::Vec3 local;
        struct Marker {
            coop::Vec3 pos;
            coop::Vec3 ground;      // where it is on the ground (the radar)
            std::string label;
            bool ours = false;
            bool danger = false;
            bool target = false;
            float age = 0.f;
            float distance = 0.f;
        };
        std::vector<Marker> marks;
    };
    Overlay BuildOverlay() const;

    // Our 47 just behind the partner's stand-in, facing their way. False (and why) if it can't.
    bool RegroupToPartner(std::string& p_Why);
    // Off: the partner's pause menu doesn't pause our game (they are told it is open).
    void SetPauseTogether(bool p_On);
    // Whether our game should be held for the partner now (their pause, and our settings).
    bool WantPartnerHold() const { return m_PartnerWantsPause && m_PauseTogether && !m_PauseCapped && !m_PartnerMenuIgnored; }
    bool PartnerHoldsPause() const { return m_PartnerWantsPause; }
    double PartnerPausedFor() const { return m_PartnerWantsPause && m_PartnerPauseSince >= 0.0 ? m_Now - m_PartnerPauseSince : 0.0; }

    struct ChatLine {
        std::string text;
        bool ours = false;
        bool quick = false;
        double time = 0.0;
    };
    void AddChat(const std::string& p_Text, bool p_Ours, bool p_Quick);
    std::deque<ChatLine> CopyChat() const;
    void ClearChat();
    // The partner's lines so far (all of them, not just those kept): what is new since the Chat tab was seen.
    size_t PartnerChatCount() const;
    size_t m_PartnerChatCount = 0; // under m_ToastMutex

    // Called by the plugin.
    // Before the game loads a scene, and right after it has begun to.
    void OnSceneLoading(const coop::SceneDesc& p_Scene);
    void OnSceneLoadStarted();
    void ReleaseTemplates();
    void OnSceneCleared();

    // Polls whether the local 47 now exists. Returns true on the frame the mission becomes playable.
    bool UpdateSceneState();

    bool IsPartnerActor(const void* p_Character) const;
    void SetPartnerName(const std::string& p_Name) { m_PartnerName = p_Name; }
    // The partner's silhouette in Instinct: the game's own glow on their stand-in (a type of
    // ERenderGlowTypes; 0 off), shown only while our Instinct is held, like the game's targets.
    // -1: automatic (the game's own glow, allies type, once its colour is the partner's; the mod's
    // drawn silhouette until then or when the game's settings can't be found). 0: always drawn.
    // 1..29: that glow type of the game's (tests).
    void SetPartnerGlow(int p_Type) { m_PartnerGlow = p_Type; m_PartnerGlowAt = -100.0; }
    int PartnerGlow() const { return m_PartnerGlow < 0 ? (m_GlowColoured > 0 ? 2 : 0) : m_PartnerGlow; }
    void UpdatePartnerGlow(bool p_Show = true);
    void UpdateLevelWalks();
    bool InstinctHeld() const;
    // Instinct set to toggle in the game's options: each press turns it on or off ([partner] instinct_toggle).
    void SetInstinctToggle(bool p_Toggle) { m_InstinctToggle = p_Toggle; }
    bool m_InstinctToggle = false;
    mutable bool m_InstinctOn = false, m_InstinctWasDown = false;
    // Test: every property of the scene's entities whose name mentions glow, instinct or outline.
    std::string DescribeGlowProperties() const;
    // The game's own Instinct colours (its render settings entities, m_Glow<Type>Color...): which
    // class holds them, how many are loaded, and the colours of the types co-op may take over.
    std::string DescribeGlowSettings() const;
    // The "allies" glow type (no mission uses it) recoloured in the game's render settings, so the
    // partner glows in the game's own Instinct, in the partner colour. Number of settings changed.
    int ApplyPartnerGlowColour();
    void SetPartnerGlowColour(float p_R, float p_G, float p_B) { m_GlowColour[0] = p_R; m_GlowColour[1] = p_G; m_GlowColour[2] = p_B; m_GlowColouredAt = -100.0; m_GlowColoured = 0; }
    int GlowColoured() const { return m_GlowColoured; }
    // Test: the stand-in's raw pose (each bone's rotation, position and parent) and world matrix.
    std::string DumpStandInPose() const;
    void UpdatePeerAlerts();

    // For the test channel.
    bool HasPartner() const { return static_cast<bool>(m_Partner) && !m_PartnerHidden; }
    bool PartnerSpawnFailed() const { return m_PartnerSpawnFailed; }
    // For diagnostics: the stand-in's state, and why it isn't shown if it isn't.
    std::string DescribeStandIn() const;
    std::string ItemOwnersTest() const;
    size_t LastNpcCount() const { return m_NpcsById.size(); }
    bool GetPartnerPosition(coop::Vec3& p_Out) const;
    coop::Vec3 PartnerWanted() const { return m_PartnerWanted; }
    std::string DescribeNotAliveNpcs() const;
    std::string DescribePartner() const;
    std::string DumpRemoteBones(size_t p_Count) const; // test: the partner's pose as last given
    // Test channel: the stand-in's actor disabled or enabled the way level scripts do it
    // (ZActorPickerEffectState), or its geometry shown.
    std::string StandInTest(const std::string& p_What);
    // Test channel: the next stand-in spawns without its behaviour tree (1), its HTN domain (2) or both (3).
    void SetBrainless(int p_Mask) { m_Brainless = p_Mask; }
    int m_Brainless = 0;
    // Test channel: animation data of 47, the stand-in and one NPC.
    std::string DumpBones(size_t p_Bytes) const;
    std::string DumpAnimators();
    // Test channel: KillActor on the nearest NPC with a given damage event and death behaviour,
    // then what state it ended in.
    std::string TakedownTest(int p_DamageEvent, int p_DeathBehavior);
    // Tests: the mission's targets with their ids; one of them killed by our 47.
    std::string DescribeTargets() const;
    std::string KillTest(uint64_t p_Id);
    std::string RoomTest() const; // what is around our 47, for the stand-in to step aside to
    std::string DescribeNearestNpc() const;
    std::string DescribeVictim() const;
    std::string KnockOutTest(uint32_t p_DeathType, uint32_t p_DeathContext);
    // Test channel: the stand-in copies the local 47's skeleton pose every frame.
    void SetMirror(bool p_On) { m_Mirror = p_On; m_PoseIdentity = false; }
    // Test: the partner's victim (the bot echoing our own takedown) is played by the nearest other
    // NPC whose skeleton fits, since our own victim is busy being ours.
    void SetVictimTest(bool p_On) { m_VictimTest = p_On; }
    // Test: 0 applies both the partner's victim transform and pose, 1 the pose only, 2 the move only.
    void SetVictimTestApply(int p_Mode) { m_VictimTestApply = p_Mode; }
    // Test: stops sending our victim, as walking away from the body would.
    void SetVictimSend(bool p_On) { m_VictimSendOff = !p_On; }
    void AddPartnerGuards() { GuardPartnerAi(true); }
    void SetGuardOnSpawn(bool p_On) { m_GuardOnSpawn = p_On; }
    // Test: the stand-in wears 47's own suit when the partner does (crashed before the AI guards).
    void SetHeroSuitStandIn(bool p_On) { m_HeroSuitStandIn = p_On; }
    bool m_HeroSuitStandIn = false;
    // Test: the nearest item as if the partner took it (true), or put it back (false).
    std::string ItemTest(bool p_Take);
    std::string DoorTest();
    std::string RigScanTest();
    std::string DoorToggleTest();
    std::string DoorState();
    std::string GoToDoorTest();

    // Doors (sent along with items, see coop::ItemFlag_Door), by their scene key.
    struct Door {
        ZEntityRef ref;
        bool open = false;
        bool known = false;
    };
    std::unordered_map<uint64_t, Door> m_Doors;
    bool m_DoorsFound = false;
    double m_DoorsSearchAt = 0.0;
    void FindDoors();
    void BeginFindDoors();
    void DropLevelWalks();
    void StepFindDoors(double p_Ms);
    bool StepGlow(double p_Ms);
    bool ColourGlow(const ZEntityRef& p_Ref);
    struct LevelWalks;
    std::shared_ptr<LevelWalks> m_Walks;
    // The partner's doors and items from before ours were found.
    static constexpr size_t c_MostEarlyItems = 1024;
    std::vector<coop::ItemChange> m_EarlyItems;
    void CollectDoorChanges(std::vector<coop::ItemChange>& p_Out);
    void ApplyPeerDoor(const coop::ItemChange& p_Change);
    void ForEachSceneEntity(const std::function<void(uint64_t, const ZEntityRef&)>& p_Do) const;

    // Bodies (NPCs down), where each was last agreed to lie: moved in our game since (dragged,
    // dumped, put away), the partner is told once it rests. Moved by the partner, ours is moved
    // there (see MovedBody); put away by them, ours is hidden. A ragdoll set somewhere goes back to
    // where it lay (its matrix set once, every frame, or with the ragdoll off and on again in the
    // same frame: Paris, 3.280.0), so it is moved with its ragdoll off.
    struct Body {
        coop::Vec3 agreed;
        coop::Vec3 last;
        double stillSince = 0.0;
        double downAt = 0.0;
        bool hidden = false;
        bool gone = false;
        // What it wears: 47 taking its clothes changes it (the partner is told, see BodyOutfit).
        bool outfitKnown = false;
        const void* kit = nullptr;
        int32_t charset = -1;
        int32_t variation = -1;
        bool unseen = false; // the AI "unseen" switch pointed at it (see ApplyPeerBody)
        bool peerHidden = false; // put away in the partner's game: no drag, no knock-out icon here
        bool handled = false;    // dragged or dumped by our 47 since last told (only that is told)
        // Still in its clothes (ZActor's m_bHasClothOutfit), watched on every scan: however the
        // game strips a body, this goes off, and the partner is told.
        bool clothKnown = false;
        bool cloth = true;
        bool restTold = false; // where it came to lie, told once (it fell in our game: ours is the one that counts)
    };
    std::unordered_map<uint64_t, Body> m_Bodies;
    // Bodies we put down for the partner (their kill or knock-out, shown here): where theirs
    // lies is where ours should.
    std::unordered_set<uint64_t> m_DownForPartner;
    // Knocked out NPCs that read as down: when last (see GotUp).
    std::unordered_map<uint64_t, double> m_LayDown;
    bool GotUp(uint64_t p_Id, ZActor* p_Actor);
    void FindWhoGotUp();
    double m_NextGotUpCheck = 0.0;
    void ForgetDown(uint64_t p_Id, ZActor* p_Actor);

    // A body put where the partner has theirs: dragged on their screen (followed frame by frame),
    // or left lying somewhere else than ours fell. Pulled there by pushes on its ragdoll (nothing
    // else moves a body: see PullBody), then checked: one that won't come is hidden as before if it
    // was being moved out of sight.
    struct MovedBody {
        ZActor* actor = nullptr;
        coop::Transform want;
        double since = 0.0;        // when this stage began
        double lastHeld = -100.0;  // the partner's stream last placed it (a drag)
        enum Stage { Held, Settling, Waiting } stage = Held; // Waiting: a retry after a pull that stalled
        bool hiddenMove = false;   // moved out of sight (no one near): shown once it lies there
        bool placed = false;       // its rigid bodies were moved (RagdollMover), not pushed
        double jumpedAt = -1.0; // when it was last moved a long way at once
        bool drag = false;
        coop::Vec3 prev {}, vel {};
        bool hasPrev = false;
        float startOff = 0.f;
        coop::Vec3 startPos {}; // where it lay when the pull began (how far it really went)
        // The partner's drag: where their body is heading (their stream's speed), so ours follows
        // where it is going instead of trailing behind and being yanked.
        coop::Vec3 wantPrev {}, wantVel {};
        double wantAt = -1.0;
        // Unsticking: the best it got to, when it last got nearer, hops tried.
        float bestOff = 1e9f;
        double progressAt = 0.0, hopUntil = -1.0;
        int hops = 0, tries = 0;
    };
    std::unordered_map<uint64_t, MovedBody> m_MovedBodies;
    // Test: 0 as it should, 2 hidden as before (moved bodies hidden, drags not followed).
    int m_BodyMoveMode = 0;
    bool m_BodiesStuck = false;
    uint32_t m_BodyMovesOk = 0, m_BodyMovesFailed = 0, m_BodyHops = 0, m_BodyRetries = 0;
    double m_LastBodyPull = 0.0;
    double m_NextUnitCheck = 0.0;
    // Where on the body the pushes go (metres above its root) and on how many of its bones: tunable
    // from the test channel ("bodymove lever 0.3", "bodymove bones 12").
    float m_PullLever = 0.15f;
    uint32_t m_PullBoneCount = 12;
    bool CanMoveBodies() const;
    float PullBody(MovedBody& p_Body, float p_Dt);
    void HoldBody(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf);
    void LetGoBody(uint64_t p_Id);
    // Unseen to our AI (the switch the stand-in has): a body that lies elsewhere in the partner's
    // game, or is put away there, raises no alarm here.
    void MakeBodyUnseen(uint64_t p_Id, ZActor* p_Actor);
    // The shared id of one of the level's NPCs (0 if it isn't one, or is the stand-in).
    uint64_t NpcIdOf(ZActor* p_Actor) const;
    // A hit (an SHitInfo) dealt by our own 47: its weapon owner, read through the game's type info.
    bool HitByOurPlayer(const void* p_HitInfo) const;
    // Our 47 or the partner's stand-in within p_Range of p_Pos (someone would see a body move).
    bool SomeoneNear(const coop::Vec3& p_Pos, float p_Range) const;
    void MoveBodyTo(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf, bool p_Hidden = true);
    void UpdateMovedBodies();
    void ForgetMovedBody(uint64_t p_Id);
    void HideBodyForPartner(uint64_t p_Id, ZActor* p_Actor, bool p_PutAway);
    std::string DescribeMovedBodies() const;
    // Items the partner moved, held where they said for a moment (see ApplyPeerItem).
    struct PinnedItem {
        coop::Transform xf;
        double until = 0.0;
    };
    std::unordered_map<uint64_t, PinnedItem> m_PinnedItems;
    void HoldPinnedItems();
    uint64_t m_BodyDragTestId = 0;
    double m_BodyDragTestUntil = 0.0;
    void UpdateBodyDragTest();
    struct BodyProbe {
        bool active = false;
        uint64_t id = 0;
        ZActor* actor = nullptr;
        int method = 0;
        int frame = 0;
        coop::Transform from, to;
    } m_Probe;
    void UpdateBodyProbe();
    std::vector<ZEntityRef> m_BodyUnseen; // the scene's, freed with it
    void RememberBodyOutfit(Body& p_Body, ZActor* p_Actor);
    void CollectBodyChanges(std::vector<coop::ItemChange>& p_Out);
    void ApplyPeerBody(const coop::ItemChange& p_Change);
    void AgreeBody(uint64_t p_Id, ZActor* p_Actor);
    std::string BodyTest(const std::string& p_Arg);
    // Team events the world wants sent to the partner (name, text), taken each frame while synced.
    std::vector<std::pair<std::string, std::string>> TakeOutgoingEvents() { return std::exchange(m_OutgoingEvents, {}); }
    // A body's outfit changed in the partner's game (47 took its clothes): "id repositoryId charset
    // variation nude". Kept and tried again for a while when that body isn't down here yet.
    void ApplyPeerBodyOutfit(const std::string& p_Text);
    bool ApplyPeerBodyOutfitNow(const std::string& p_Text);
    std::vector<std::pair<double, std::string>> m_PendingBodyOutfits; // (until, text)
    void RetryPeerBodyOutfits();
    // What the partner's 47 carries on its back (a rifle, a shotgun), on the stand-in's back.
    void SetPartnerBackItem(const std::string& p_RepositoryId) { m_BackSlot.wanted = p_RepositoryId; }
    // An item the partner dropped that our game doesn't have (from their loadout, or one they
    // threw): a copy of it put where theirs lies. "id repositoryId x y z qx qy qz qw".
    void ApplyPeerItemSpawn(const std::string& p_Text);
    std::string ItemSyncTest() const;
    // The game set an actor's outfit (ZActor_SetOutfit, hooked): a body's, told to the partner.
    void OnActorOutfitSet(ZActor* p_Actor, ZGlobalOutfitKit* p_Kit, int32_t p_Charset, int32_t p_Variation, bool p_Nude);
    // What the partner's 47 has in hand, in the stand-in's: a copy of it made here (by repository id)
    // and given to the stand-in the way the game gives NPCs their items, in its right hand.
    void SetPartnerHeldItem(const std::string& p_RepositoryId);
    // What our own 47 has in hand: its repository id, empty if nothing.
    std::string LocalHeldItem() const;
    std::string HeldItemsTest() const;
    std::string StandInItemTest(const std::string& p_Arg);
    // An item made for the stand-in to carry: in its right hand, or on its back.
    struct StandInSlot {
        std::string wanted;
        std::string shown; // what it carries, or was asked for (ticket pending)
        TEntityRef<IItem> item;
        uint32_t ticket = 0;
        double askedAt = -1.0;
        double failedAt = -100.0;
        std::string failedFor;
        int attach = 0; // EAttachLocation
        bool weapon = false;
    };
    StandInSlot m_HandSlot;
    StandInSlot m_BackSlot { .attach = 3 }; // eALBack
    // Where each puppet was last put (see SetNpcTransform), for the pose hook's world pins.
    struct NpcPin {
        void* animator = nullptr;
        coop::Transform xf;
        double at = -100.0;
        double lookedUpAt = -100.0;
    };
    std::unordered_map<uint64_t, NpcPin> m_NpcPins;
    std::vector<PoseHook::Pin> m_PinScratch;
    float m_PinTestYaw = 0.f; // test: puppets are put down turned by this many degrees
    // The script sync (WorldScript.h): the level's interactions by their place in the scene.
    std::unordered_map<uint64_t, ZEntityRef> m_ScriptRefs;
    std::vector<WorldScript::Fired> m_ScriptFired;
    struct PendingPin {
        uint64_t key;
        uint32_t pin;
        double at;
        int kind = 0;
        uint32_t bits = 0;
    };
    std::vector<PendingPin> m_PendingPins;
    void UpdateScriptSync();
    void ApplyPeerScriptPin(const std::string& p_Text);
    void RetryPeerScriptPins();
    double m_NextNpcTable = 0.0;
    void NoteNpcTable();
    void FlushNpcPins();
    bool m_StandInItemsOff = false; // the game faulted attaching one: none until the next mission
    double m_StandInChangedAt = -100.0; // the stand-in last shown, hidden or given an item (see UpdateRestart)
    int ForgetStandInItem(const ZEntityRef& p_Item);
    void UpdateStandInItem();
    void UpdateStandInSlot(StandInSlot& p_Slot, const char* p_Where);
    void DropStandInItem(StandInSlot& p_Slot);
    void DropStandInItem() { DropStandInItem(m_HandSlot); }
    void OnStandInItemCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item);
    int m_StandInAttach = 0; // EAttachLocation (test: other places)
    bool m_StandInWeapon = false;
    mutable double m_HeldCheckAt = 0.0;
    mutable std::string m_HeldItem;
    mutable bool m_HeldScoped = false; // the weapon in hand has a scope
    mutable std::string m_BackItem; // on our 47's back (see LocalHeldItem)
    std::string m_BackItemSent;
    double m_BackItemSentAt = -100.0;
    uint64_t m_ItemTestId = 0;
    coop::Transform m_ItemTestXf;
    // True for an event about an NPC we killed only to mirror the partner's game.
    // p_EvenTargets: also a target's (which still count here, but aren't sent back to the partner).
    bool IsPartnerKillEvent(const std::string& p_EventJson, bool p_EvenTargets = false) const;
    // The NPCs, up and about, that one of the game's own events names (by repository id): our
    // game's AI is doing something with them. At most p_Max.
    std::vector<uint64_t> NpcsNamedIn(const std::string& p_EventJson, size_t p_Max = 6) const;
    // Calm NPCs in earshot of something our 47 threw since the last call.
    std::vector<uint64_t> TakeNoiseClaims();
    // Our 47 fired a weapon: the shot and where it lands are noises (see TakeNoiseClaims).
    void OnOwnShot();
    // "3 of 35 NPCs ..." for the diagnostics.
    std::string DescribeNpcIds() const;
    std::string ScriptTest(const std::string& p_Arg);
    std::string PinTest(const std::string& p_Arg);
    std::string GotoTest(const std::string& p_Arg);
    std::string PickupTest(const std::string& p_Arg);
    // The Kill or Pacify event of the partner's victim came: its repository id (which later events
    // name it by) is kept, for an NPC with a name of its own. A crowd's "John Doe" is waited for
    // once only: kept by name, every later John Doe of ours was taken for the partner's.
    void AddPartnerKillKey(const std::string& p_Key, const std::string& p_EventJson);
    void NotePartnerVictim(ZActor* p_Actor);
    bool SharedName(const std::string& p_Name) const;
    std::vector<std::pair<std::string, double>> m_PendingSharedKills; // (name, until)
    // A Pacify (true) or Kill (false) event from our game: that NPC is knocked out, or no longer
    // just knocked out. IsPacified() doesn't say so.
    void NotePacified(const std::string& p_EventJson, bool p_Pacified);
    bool KilledHere(uint64_t p_Id) const override;
    // The game's Kill events of the last seconds, by the victim's name (the event has no id).
    std::unordered_map<std::string, double> m_KillEventsByName;
    std::unordered_set<uint64_t> m_KilledHere; // by a kill event of this game, whenever
    // Test channel: every bone of the stand-in gets an identity rotation, to see the override.
    void SetPoseIdentity(bool p_On) { m_PoseIdentity = p_On; m_Mirror = p_On; }
    // Once a frame on the game thread: points the pose hook at the local 47 and the stand-in.
    void UpdatePoses();
    std::string BodyMoveTest(const std::string& p_Arg);
    std::string WakeTest();
    std::unordered_set<uint64_t> m_TestNpcsTried;
    std::string BodyProbeStart(const std::string& p_Arg);
    void SetBodyMoveMode(int p_Mode) { m_BodyMoveMode = p_Mode; m_BodiesStuck = false; }
    std::string DescribeVictims() const;
    // Test: puts our 47 that far behind the nearest standing NPC, facing the same way (ready to subdue).
    std::string StepBehindNearestNpc(float p_Distance, bool p_Loneliest = false);
    // 2 s of grace: a network gap must not hand the stand-in to its own AI (it walked off, then snapped back).
    bool PartnerPosed() const { return m_Now - m_RemotePoseTime < 2.0; }
    std::string DescribeActorAi() const;
    // Test channel trace: notifications and stand-in lifecycle, so a crash can be placed in time.
    void SetTrace(std::function<void(const std::string&)> p_Trace) { m_Trace = std::move(p_Trace); }
    // Test channel: "partner off" never spawns the stand-in, to tell its effects apart from the rest.
    void SetPartnerEnabled(bool p_Enabled) { m_PartnerEnabled = p_Enabled; }
    // Test channel: our 47's outfit can't be named (as on some players' PCs).
    void SetOutfitUnknownTest(bool p_On) { m_OutfitUnknownTest = p_On; }
    // Test channel: walk the stand-in with the game's AI instead of teleporting it.
    void SetPuppetMode(bool p_On) { m_PuppetMode = p_On; }
    PartnerPuppet& Puppet() { return m_Puppet; }
    // Test channel: log every frame of the stand-in's tracking to a CSV for a while.
    void StartTrackLog(const std::string& p_Path, double p_Seconds) { m_TrackPath = p_Path; m_TrackUntil = m_Now + p_Seconds; m_TrackStart = m_Now; }
    // The active camera's position and axes as JSON, for aiming test screenshots.
    std::string DescribeCamera() const;

    struct Toast {
        std::string text;
        double time;
        ToastKind kind = ToastKind::Info;
        int count = 1;
    };

    std::deque<Toast> CopyToasts() const;
    // Every notification of the session (the last 100), for the CO-OP window.
    std::deque<Toast> CopyHistory() const;
    void SetClock(double p_Now) { m_Now = p_Now; }

    static bool IsMissionScene(const std::string& p_Scene);
    bool IsSniperMap() const; // Sniper Assassin
    static coop::Transform ToTransform(const SMatrix& p_Matrix);
    static SMatrix ToMatrix(const coop::Transform& p_Xf);

private:
    std::vector<std::pair<std::string, std::string>> m_OutgoingEvents;
    // Queued for the partner (at most 256 waiting: the oldest go first while nobody takes them).
    void Tell(const char* p_Name, std::string p_Text);
    bool m_ApplyingBodyOutfit = false; // our own ZActor_SetOutfit call, not told back
    enum class Spawn { Done, Waiting, Failed };

    Spawn SpawnPartner(const coop::Transform& p_Xf);
    static const TEntityRef<ZGlobalOutfitKit>* FindOutfitKit(const std::string& p_RepositoryId);
    coop::OutfitDesc StandInOutfit(const coop::OutfitDesc& p_Wanted);
    ZTemplateEntityFactory* PartnerTemplate(bool& p_Failed);
    void ApplyPartnerOutfit();
    ZActor* FindNpc(uint64_t p_Id) const;
    ZActor* NearestNpc(float* p_Distance) const;
    std::string OutfitKitToRepositoryId(ZGlobalOutfitKit* p_Kit) const;

    bool m_InScene = false;
    bool m_SceneLoading = false;
    coop::SceneDesc m_Scene;

    ZEntityRef m_Partner;
    ZActor* m_PartnerActor = nullptr;
    bool m_PartnerSpawnFailed = false;
    bool m_PartnerHidden = false;
    bool m_PartnerEnabled = true;
    bool m_OutfitUnknownTest = false;
    // Without poses from the partner (an older game build the hook can't attach to), the
    // stand-in walks by the game's AI instead.
    bool m_PuppetMode = true;
    bool m_PuppetFailed = false;
    double m_PuppetRequestStart = -1.0;
    TResourcePtr<ZTemplateEntityFactory> m_VrAnimatorFactory;
    ZEntityRef m_VrAnimator;
    ZActor* m_TakedownVictim = nullptr;
    bool m_Mirror = false;
    bool m_VictimTest = false;
    int m_VictimTestApply = 0;
    bool m_VictimSendOff = false;
    bool m_PoseIdentity = false;
    bool m_PoseHookFailed = false;
    std::vector<PoseHook::Bone> m_PoseScratch;
    std::vector<PoseHook::Bone> m_LocalBones;
    std::vector<PoseHook::Bone> m_RemoteBones;
    // The NPC our 47 is choking, killing or dragging, streamed to the partner.
    void PickLocalVictim();
    ZActor* m_LocalVictim = nullptr;
    uint64_t m_LocalVictimId = 0;
    double m_LocalVictimDownAt = -1.0;
    std::vector<PoseHook::Bone> m_VictimBones;
    // The partner's victim, posed and placed as on their screen.
    ZActor* m_RemoteVictim = nullptr;
    uint64_t m_RemoteVictimId = 0;
    uint8_t m_RemoteVictimFlags = 0;
    std::vector<PoseHook::Bone> m_RemoteVictimBones;
    uint64_t m_VictimPosesShown = 0;
    int m_RemoteVictimRig = 0; // 0: not checked yet, 1: its skeleton fits the pose, -1: it doesn't
    int m_RemoteVictimRigDiffer = 0;
    std::unordered_set<ZActor*> m_RigRejected; // test only
    // Not inside our own 47, and not before our scope (coop/StandInPlace.h). Only what we see.
    coop::Transform BesideUs(const coop::Transform& p_Sent);
    bool CanStandAt(coop::Vec3 p_From, coop::Vec3 p_Place, std::string* p_Why = nullptr) const;
    void KeepOutOfSight(coop::Vec3 p_Feet);
    void ShowStandInBody(bool p_Shown);
    coop::StepAside m_StepAside;
    double m_StepAsideAt = -1.0;
    double m_SteerFineAt = 0.0; // the walking stand-in was last near enough to where it should be
    bool m_SteerHeld = false; // its AI doesn't keep it where the partner stands: we do
    coop::Vec3 m_SteerHeldAt;
    bool m_SteppedAside = false;
    bool m_InOurSight = false;
    double m_SightCheckAt = 0.0;
    coop::Transform m_PartnerSentXf; // where the partner said they are, before the stand-in follows
    bool m_HasPartnerSentXf = false;

    // Scene items (see coop::ItemChange). Ours: what our 47 holds, and ones it let go of, followed
    // while they move. The partner's: hidden here while they hold them.
    struct TrackedItem {
        bool ours = false;
        double followUntil = 0.0;
        coop::Transform sent;
        coop::Vec3 from {};  // where our 47 let go of it
        coop::Vec3 last {};  // where it was at the last look
        bool landed = false; // thrown, and come down: its noise was told (see TakeNoiseClaims)
    };
    // Where things our 47 threw are flying and landing: NPCs in earshot are ours to run.
    std::vector<coop::Vec3> m_NoiseSpots;
    // Each NPC's repository id (the game's own events name NPCs by it), and back.
    mutable std::unordered_map<std::string, uint64_t> m_NpcByRepo;
    std::vector<std::string> m_PartnerTargets, m_PartnerSuspects; // by repository id
    bool m_PartnerPeopleFixed = false; // made up by a test
    mutable double m_NpcByRepoAt = -100.0;
    mutable size_t m_NpcByRepoFor = 0;
    mutable const char* m_RepoProperty = nullptr;
    void RefreshNpcRepoIds() const;
    std::unordered_map<uint64_t, TrackedItem> m_Items;
    std::unordered_set<uint64_t> m_PeerHeldItems;
    double m_NextItemScan = 0.0;
    class ZHM5Item* FindItem(uint64_t p_Id, ZEntityRef& p_Ref) const;
    // Every item placed in the scene, by its place in the scene (as doors are, see
    // ForEachSceneEntity): an item's own entity id repeats for each copy of its template (the
    // tools on the table at the start of Freeform Training share theirs), and those weren't synced
    // at all. Found once a mission, with the doors.
    std::unordered_map<const void*, uint64_t> m_ItemKeys;
    std::unordered_set<uint64_t> m_SceneItemKeys;
    bool m_ItemKeysReady = false;
    uint64_t ItemKeyOf(const ZEntityRef& p_Ref) const;
    template <class F>
    void ForEachItem(F&& p_Do, bool p_All = false) const;
    // Placed items within reach of our 47 at the last scan: one gone from the world since (picked
    // up into a stack, used up) was taken by us.
    std::unordered_map<uint64_t, coop::Vec3> m_NearItems;
    // Our own items that the partner's game doesn't have (our loadout's, thrown ones): told with
    // their repository id when we let go of them, so a copy appears there.
    std::unordered_map<uint64_t, std::string> m_DynamicTold;
    // Copies of the partner's such items, by the partner's id for them.
    struct ItemCopy {
        uint32_t ticket = 0; // the game making it (as the stand-in's own items are made)
        ZEntityRef item;
        coop::Transform xf;
        std::string repo;
        double askedAt = 0.0;
        bool hidden = false;
    };
    std::unordered_map<uint64_t, ItemCopy> m_Copies;
    // Spawns waiting for the stand-in (copies are made through it), with until when.
    std::vector<std::pair<double, std::string>> m_PendingSpawns;
    void OnCopyCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item);
    std::unordered_map<const void*, uint64_t> m_CopyByItem;
    void UpdateCopies();
    void RemoveCopy(uint64_t p_Id);
    std::string ItemRepository(const class ZHM5Item* p_Item) const;

    // The stand-in's skeleton against the partner's pose, after each outfit change.
    void CheckPartnerSkeleton();

    // Makes the stand-in deaf, blind and unseen to the AI (see SdkWorld.cpp).
    void GuardPartnerAi(bool p_Unseen);
    bool m_GuardOnSpawn = true; // test: off with "noguards", added later with "guards"
    ZEntityRef m_PartnerAi;
    ZEntityRef m_PartnerUnseen;
    // Their templates, loaded once a scene (see SpawnQn, OnSceneCleared).
    struct QnFactories {
        TResourcePtr<ZTemplateEntityBlueprintFactory> blueprint;
        TResourcePtr<ZTemplateEntityFactory> factory;
        bool loaded = false;
    };
    QnFactories m_AiFactories;
    QnFactories m_UnseenFactories;
    static bool BuildQn(const char* p_Json, QnFactories& p_Keep);
    bool SignalAction(ZEntityRef p_Action, uint32_t p_Pin, int32_t p_Type);
    bool m_ActionInfoTold = false;
    int m_GlowLooks = 0;
    static ZEntityRef SpawnQn(const char* p_Json, const char* p_Name, ZEntityRef p_Parent, QnFactories& p_Keep);
    int m_PartnerRig = 0; // 0: skeletons not compared yet, 1: compared (m_BoneMap)
    std::vector<int32_t> m_RigParents; // the stand-in's skeleton
    std::vector<int32_t> m_BoneMap;    // its bone -> the partner's 47 bone (empty: the same)
    double m_PartnerRigCheckAt = 0.0;
    // Hidden until its skeleton is matched and posed: a new body (joining, or a disguise change,
    // which rebuilds it) first shows in its raw arms-out pose, and the old match no longer fits.
    bool m_RigHidden = false;
    // Since when it waits for a match. Never more than a few seconds: a player saw no partner at
    // all, so after that it is shown as it is.
    double m_RigHiddenSince = -1.0;
    double m_PartnerRigReadyAt = 0.0;
    const void* m_RigBody = nullptr;     // the animated actor and animator the match was made for
    const void* m_RigAnimator = nullptr;
    const void* m_RigSkeleton = nullptr;  // its animator's rig (+0x50), which a new outfit replaces
    uint32_t m_RigBones = 0;              // and its bone count when matched
    int m_SkeletonRematches = 0;          // since spawn or the last outfit: more than a few, stop watching
    // The partner's 47's skeleton (its poses are in that layout), as they sent it. Matched against
    // ours only when they haven't: our 47's isn't theirs when they wear another outfit (a
    // disguise's has 231 bones, the suit's 233), and that twisted the stand-in's arms up.
    std::vector<int32_t> m_RemoteParents;
    double m_LayoutMismatchSince = -1.0;
    // Ours, sent to them; found again when our rig changes.
    std::vector<int16_t> m_LocalParents;
    const void* m_LocalParentsRig = nullptr;
    uint32_t m_LocalParentsBones = 0;
    void ResetPartnerRig(double p_CheckIn);
    std::unordered_set<std::string> m_PartnerKills; // actor names and repository ids, for this mission
    void KillForPartner(ZActor* p_Actor, EDamageEvent p_Event, EDeathBehavior p_Behavior);
    bool PacifyForPartner(ZActor* p_Actor);
    // Knocks out (alive) or kills the partner's victim here, as it is on their screen.
    void PutDown(ZActor* p_Actor, uint64_t p_Id, uint8_t p_Flags);
    bool m_RemoteVictimDowned = false; // put down here already
    bool m_RemoteVictimDragged = false; // and moved since (a drag), so posed again
    // Its AI held still while the partner has it: standing beside our 47's takedown, it saw that
    // and raised the alarm, though the partner was taking it down at the same moment.
    bool m_RemoteVictimStilled = false;
    coop::Vec3 m_RemoteVictimDownPos;
    // Knocked out by the partner. There is no way to knock an NPC out on command, so here it is
    // killed without a ragdoll and held in the partner's last pose, but still reported as alive.
    std::unordered_set<uint64_t> m_HeldDown;
    double m_RemotePoseTime = -100.0;
    double m_PartnerShownTime = 0.0;
    std::string m_TrackPath;
    double m_TrackUntil = 0.0;
    double m_TrackStart = 0.0;
    coop::Vec3 m_PartnerWanted {};
    double m_PartnerWantedTime = 0.0;
    float m_PartnerSpeed = 0.f;
    coop::Vec3 m_PartnerVelocity {};
    PartnerPuppet m_Puppet;
    // Held as long as the scene, so the template is only requested once in it (see ReleaseTemplates).
    // (ZResourcePtr has no safe copy-assignment, so it is never reassigned.)
    TResourcePtr<ZTemplateEntityFactory> m_PartnerTemplate;
    bool m_PartnerTemplateRequested = false;
    double m_PartnerTemplateRequestTime = 0.0;
    bool m_HasPartnerOutfit = false;
    double m_PartnerOutfitWaitStart = -1.0;
    // What the stand-in waits for before it can be spawned (logged and told if it takes long), or
    // why it couldn't be; and the outfit it wears.
    Spawn WaitFor(const char* p_What);
    const char* m_SpawnWait = nullptr;
    double m_SpawnWaitSince = -1.0;
    int m_SpawnWaitTold = 0; // 1: logged, 2: told too
    std::string m_SpawnFailure;
    std::string m_StandInWears;
    bool m_StandInShownLogged = false;
    bool m_ToldCivilianStandIn = false;
    bool m_HasCivilianOutfit = false;
    double m_CivilianSearchAt = -100.0;
    bool m_CivilianNoneTold = false;
    coop::OutfitDesc m_CivilianOutfit;
    coop::OutfitDesc m_PartnerOutfit;
    std::string m_PartnerName = "Partner";
    int m_PartnerGlow = -1;
    double m_PartnerGlowAt = -100.0;
    int m_PartnerGlowSet = -1;
    float m_GlowColour[3] { 0.71f, 0.40f, 1.0f };
    int m_GlowColoured = 0;          // render settings recoloured in this scene
    double m_GlowColouredAt = -100.0;
    coop::Vec3 m_VictimPickPrev {};  // our 47 at the last victim pick (its speed)
    double m_VictimPickAt = -100.0;
    mutable std::vector<int32_t> m_SilhouetteParents;
    mutable const void* m_SilhouetteParentsOf = nullptr;
    mutable std::string m_SilhouetteWhy, m_SilhouetteTold; // why the partner's silhouette is or isn't drawn (the log)
    void* m_PartnerGlowOn = nullptr;

    mutable std::unordered_map<uint64_t, ZActor*> m_NpcsById;
    mutable std::unordered_map<uint64_t, int> m_IdCountScratch; // kept to avoid reallocating every scan
    // What the NPC list leaves out (told in the log when it changes, at most every 10 s): actors
    // sharing an id (never synced), and disabled ones (not in the mission yet).
    mutable size_t m_ListLogged[3] = { SIZE_MAX, SIZE_MAX, SIZE_MAX };
    mutable double m_NextListLog = 0.0;
    mutable std::unordered_map<ZGlobalOutfitKit*, std::string> m_OutfitIdCache;
    mutable std::unordered_set<ZGlobalOutfitKit*> m_OutfitIdTold; // traced once: named another way, or not at all

    // "Viktor Novikov (guard)", or just "a guard" for the crowd's "John Doe".
    static std::string NpcLabel(const ZActor* p_Actor);
    struct MarkState {
        uint64_t id = 0;
        coop::Vec3 pos;
        double time = 0.0;
        bool ours = false;
        std::string label;
        bool danger = false;
        bool target = false;
        bool down = false; // marked already down (a body): not cleared for being down
    };
    bool m_Sounds = true;
    bool m_Feet = false;
    bool m_ToastKillFeed = true, m_ToastChallenges = true, m_ToastAlerts = true, m_ToastChat = true;
    bool m_PartnerMenuIgnored = false;
    double m_MarkSeconds = 20.0;
    int m_MaxMarks = 1;
    double m_PulseUntil = 0.0;
    double m_PartnerPauseSince = -1.0;
    bool m_PauseCapped = false;
    std::deque<Toast> m_History; // under m_ToastMutex
    std::vector<MarkState> m_Marks;
    float m_ViewWidth = 0.f;
    float m_ViewHeight = 0.f;
    bool m_PauseTogether = true;
    bool m_PartnerWantsPause = false;
    std::deque<ChatLine> m_Chat; // under m_ToastMutex

    double m_Now = 0.0;
    std::function<void(const std::string&)> m_Trace;
    mutable std::mutex m_ToastMutex;
    std::deque<Toast> m_Toasts;
};
