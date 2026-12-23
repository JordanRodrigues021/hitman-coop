// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "SdkWorld.h"
#include "OwnEntities.h"

#include "CrashGuards.h"
#include "BlackBox.h"
#include "WorldScript.h"
#include "Log.h"
#include "GamePause.h"
#include "EngineCalls.h"
#include "RagdollMover.h"
#include "RigScan.h"
#include "Hooks.h"
#include "BoneProbe.h"

#include "coop/PinJudge.h"
#include "coop/GameEvents.h"
#include "coop/Math.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <malloc.h>
#include <sstream>

#include "Functions.h"
#include "Globals.h"
#include "IModSDK.h"
#include "Logging.h"

#include <Glacier/Pins.h>
#include <Glacier/ZInput.h>
#include <Glacier/CompileReflection.h>
#include <Glacier/EntityFactory.h>
#include <Glacier/SExternalReferences.h>
#include <Glacier/ZActor.h>
#include <Glacier/ZAction.h>
#include <Glacier/ZItem.h>
#include <Glacier/ZInventory.h>
#include <Glacier/ZPhysics.h>
#include <Glacier/EDynamicEntityType.h>
#include <Glacier/ZWorldInventory.h>
#include <Glacier/ZCameraEntity.h>
#include <Glacier/ZCollision.h>
#include <Glacier/ZApplicationEngineWin32.h>
#include <Glacier/ZContentKitManager.h>
#include <Glacier/ZDelegate.h>
#include <Glacier/SColorRGB.h>
#include <Glacier/SColorRGBA.h>
#include <Glacier/ZTypeRegistry.h>
#include <Glacier/ZEntityManager.h>
#include <Glacier/ZHitman5.h>
#include <Glacier/ZModule.h>
#include <Glacier/ZOutfit.h>
#include <Glacier/ZResource.h>
#include <Glacier/ZScene.h>
#include <Glacier/ZSpatialEntity.h>

#include <DirectXMath.h>

namespace {
// Knocked out NPCs, from the game's Pacify events: IsPacified() stays false for a knocked out NPC
// in 3.280.0 (and no actor state bit changes either). By actor, not by name: every crowd NPC is a
// "John Doe", and one knocked out made all of them count as down (the partner's game then knocked
// them all out too).
std::unordered_set<const void*> g_Pacified;
// Knocked out NPCs the partner killed: the game won't kill one twice, so they are dead by the mod's
// word (reported dead, their AI kept off so they never wake up).
std::unordered_set<const void*> g_KilledDown;
}

static constexpr size_t c_MaxToasts = 6;
static constexpr size_t c_MaxHistory = 100;


coop::Transform SdkWorld::ToTransform(const SMatrix& p_Matrix) {
    coop::Transform s_Xf;
    s_Xf.pos = { p_Matrix.Trans.x, p_Matrix.Trans.y, p_Matrix.Trans.z };

    // Strip any scale before extracting the rotation.
    DirectX::XMVECTOR s_Scale, s_Rot, s_Pos;

    if (DirectX::XMMatrixDecompose(&s_Scale, &s_Rot, &s_Pos, p_Matrix.DX())) {
        DirectX::XMFLOAT4 s_Q;
        DirectX::XMStoreFloat4(&s_Q, s_Rot);
        s_Xf.rot = coop::Normalize({ s_Q.x, s_Q.y, s_Q.z, s_Q.w });
    }

    return s_Xf;
}

SMatrix SdkWorld::ToMatrix(const coop::Transform& p_Xf) {
    const DirectX::XMVECTOR s_Q = DirectX::XMVectorSet(p_Xf.rot.x, p_Xf.rot.y, p_Xf.rot.z, p_Xf.rot.w);
    SMatrix s_Matrix(DirectX::XMMatrixRotationQuaternion(s_Q));
    s_Matrix.Trans = float4(p_Xf.pos.x, p_Xf.pos.y, p_Xf.pos.z, 1.f);
    return s_Matrix;
}

bool SdkWorld::IsSniperMap() const {
    std::string s_Lower = m_Scene.scene;
    std::transform(s_Lower.begin(), s_Lower.end(), s_Lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    for (const char* s_Sniper : { "/hawk/", "/salty/", "/caged/" })
        if (s_Lower.find(s_Sniper) != std::string::npos)
            return true;

    return false;
}

bool SdkWorld::IsMissionScene(const std::string& p_Scene) {
    std::string s_Lower = p_Scene;
    std::transform(s_Lower.begin(), s_Lower.end(), s_Lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    return !s_Lower.empty() && s_Lower.find("/scenes/frontend/") == std::string::npos &&
        s_Lower.find("boot.entity") == std::string::npos;
}

namespace {
// The partner's stand-in is an NPC to the game, and like any NPC it saw our crimes, panicked,
// counted as a witness and blew our disguise. These two engine entities stop that: an AI modifier
// making it deaf and blind to everything (and unkillable), and a perceptibility switch so other
// NPCs don't perceive it either. Both are pointed at the stand-in after it spawns.
constexpr const char* c_PartnerAiJson = "{\"tempHash\":\"00C0FFEE4A0D0001\",\"tbluHash\":\"00C0FFEE4A0D0002\",\"rootEntity\":\"feedc00f00000001\",\"entities\":{\"feedc00f00000001\":{\"parent\":null,\"name\":\"HitmanCoopPartnerAi\",\"factory\":\"[modules:/zaimodifieractor.class].pc_entitytype\",\"blueprint\":\"[modules:/zaimodifieractor.class].pc_entityblueprint\",\"properties\":{\"m_nScope\":{\"type\":\"EAIModifierScope\",\"value\":\"AIMS_Override\"},\"m_bIgnoreLowNoise\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreSillyHitman\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreAnnoyingHitman\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreDistractions\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreAccidents\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreDeadBodies\":{\"type\":\"bool\",\"value\":true},\"m_bDisableDeadBodySensor\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreWeapons\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreTrespassing\":{\"type\":\"bool\",\"value\":true},\"m_bIgnoreLockdown\":{\"type\":\"bool\",\"value\":true},\"m_bDisableHelpCivilian\":{\"type\":\"bool\",\"value\":true},\"m_bNeverSpectate\":{\"type\":\"bool\",\"value\":true},\"m_bDeafAndBlind\":{\"type\":\"bool\",\"value\":true},\"m_bBlockDeadlyThrow\":{\"type\":\"bool\",\"value\":true},\"m_bBlockMelee\":{\"type\":\"bool\",\"value\":true},\"m_bBlockDeath\":{\"type\":\"bool\",\"value\":true},\"m_bSuppressSocialGreeting\":{\"type\":\"bool\",\"value\":true}}}},\"propertyOverrides\":[],\"overrideDeletes\":[],\"pinConnectionOverrides\":[],\"pinConnectionOverrideDeletes\":[],\"externalScenes\":[],\"subType\":\"template\",\"quickEntityVersion\":3.1,\"extraFactoryDependencies\":[],\"extraBlueprintDependencies\":[],\"comments\":[]}";
constexpr const char* c_PartnerUnseenJson = "{\"tempHash\":\"00C0FFEE4A0D0003\",\"tbluHash\":\"00C0FFEE4A0D0004\",\"rootEntity\":\"feedc00f00000002\",\"entities\":{\"feedc00f00000002\":{\"parent\":null,\"name\":\"HitmanCoopPartnerUnseen\",\"factory\":\"[modules:/zactoraiperceptibilitydisable.class].pc_entitytype\",\"blueprint\":\"[modules:/zactoraiperceptibilitydisable.class].pc_entityblueprint\",\"properties\":{\"m_rEnableCondition\":{\"type\":\"SEntityTemplateReference\",\"value\":\"feedc00f00000003\"}}},\"feedc00f00000003\":{\"parent\":\"feedc00f00000002\",\"name\":\"Always\",\"factory\":\"[modules:/zvaluebool.class].pc_entitytype\",\"blueprint\":\"[modules:/zvaluebool.class].pc_entityblueprint\",\"properties\":{\"m_bValue\":{\"type\":\"bool\",\"value\":true}}}},\"propertyOverrides\":[],\"overrideDeletes\":[],\"pinConnectionOverrides\":[],\"pinConnectionOverrideDeletes\":[],\"externalScenes\":[],\"subType\":\"template\",\"quickEntityVersion\":3.1,\"extraFactoryDependencies\":[],\"extraBlueprintDependencies\":[],\"comments\":[]}";

}

// Lets go of a resource of the game's for good (ZResourcePtr can't be assigned to safely).
template <typename T>
void LetGo(TResourcePtr<T>& p_Resource) {
    p_Resource.~TResourcePtr<T>();
    new (&p_Resource) TResourcePtr<T>();
}

// The mod's templates come out of the game's packages, and loading another scene unloads the packages
// it doesn't need: one resource of them still held, and the game stops itself there and then ("has
// non-zero refcount when unmounting package"), without a crash report. The entities made from them went
// as the mission was cleared (see OwnEntities.h). The same scene again (Restart Mission) keeps its packages, and its
// entities, which still use the templates.
void SdkWorld::ReleaseTemplates() {
    // Entities left behind (their moment not found in this build) still use them.
    if (!OwnEntities::Installed())
        return;

    if (const std::string s_Report = OwnEntities::TakeReport(); m_Trace && !s_Report.empty())
        m_Trace("scene: " + s_Report);

    for (QnFactories* s_Keep : { &m_AiFactories, &m_UnseenFactories }) {
        LetGo(s_Keep->factory);
        LetGo(s_Keep->blueprint);
        s_Keep->loaded = false;
    }

    LetGo(m_PartnerTemplate);
    m_PartnerTemplateRequested = false;
    LetGo(m_VrAnimatorFactory);
    m_Puppet.ReleaseTemplates();
}

void SdkWorld::OnSceneLoading(const coop::SceneDesc& p_Scene) {
    if (p_Scene.scene != m_Scene.scene)
        ReleaseTemplates();

    m_Scene = p_Scene;
    m_SceneLoading = IsMissionScene(p_Scene.scene);
    m_InScene = false;
    m_ZoomTold = -1;
    m_GlowColoured = 0;
    m_GlowColouredAt = -100.0;
    m_GlowLooks = 0;

}

void SdkWorld::OnSceneLoadStarted() {
    // The packages are the new scene's now, so what is loaded from here on may stay as long as it does.
    // Building the mod's own entities takes over a second, once per scene: behind the loading screen,
    // rather than the moment the partner's 47 appears.
    if (m_SceneLoading) {
        BuildQn(c_PartnerAiJson, m_AiFactories);
        BuildQn(c_PartnerUnseenJson, m_UnseenFactories);
    }
}

void SdkWorld::OnSceneCleared() {
    // The scene owns every entity in it, including our stand-in. Deleting it here instead left the
    // game holding a freed actor (crash at +0x60a58c on Restart Mission, 3.280.0); see CrashGuards.
    // The "unseen" modifier is switched off (that ends its frame update, which otherwise ran on
    // against the torn-down actor: crash at +0x322f55 after a restart, 3.280.0) and let go of its
    // actor: Restart Mission rebuilds the mission with our entities still in it and switches them
    // on again, and it then read its long-freed actor (crash at +0x322e91 on the third restart).
    // With no actor both its start and its update do nothing.
    if (m_PartnerUnseen && m_PartnerUnseen.GetEntity()) {
        m_PartnerUnseen.GetEntity()->Deactivate(0);
        m_PartnerUnseen.SetProperty("m_rActor", TEntityRef<ZActor>());
    }

    // The same switch on bodies the partner put away (0.13.0 on): left pointing at its body, a
    // restart rebuilt it and it read the torn-down actor. Players' games went down when the partner
    // restarted, and on leaving the mission.
    for (auto& s_Unseen : m_BodyUnseen) {
        if (s_Unseen && s_Unseen.GetEntity()) {
            s_Unseen.GetEntity()->Deactivate(0);
            s_Unseen.SetProperty("m_rActor", TEntityRef<ZActor>());
        }
    }

    m_BodyUnseen.clear();

    // Copies of the partner's items, and the stand-in's, are the scene's: freed with it.
    m_Copies.clear();
    m_CopyByItem.clear();
    m_DynamicTold.clear();
    m_NearItems.clear();
    m_ItemKeys.clear();
    m_SceneItemKeys.clear();
    m_ItemKeysReady = false;
    m_PendingBodyOutfits.clear();
    m_PendingSpawns.clear();
    m_PendingSharedKills.clear();
    {
        // What the partner carries stays wanted (it is told only when it changes).
        const std::string s_Hand = m_HandSlot.wanted, s_Back = m_BackSlot.wanted;
        const int s_HandAttach = m_HandSlot.attach;
        const bool s_HandWeapon = m_HandSlot.weapon;
        m_HandSlot = { .wanted = s_Hand, .attach = s_HandAttach, .weapon = s_HandWeapon };
        m_BackSlot = { .wanted = s_Back, .attach = 3 };
    }
    m_BackItem.clear();
    m_BackItemSent.clear();
    m_BackItemSentAt = -100.0;
    m_StandInItemsOff = false;
    WorldScript::Clear();
    m_ScriptRefs.clear();
    m_NpcPins.clear();
    m_NoiseSpots.clear();

    if (m_Trace)
        m_Trace("scene: cleared");

    m_Partner = {};
    m_PartnerAi = {};
    m_PartnerUnseen = {};
    // m_AiFactories and m_UnseenFactories stay loaded until another scene (ReleaseTemplates).
    m_PartnerActor = nullptr;
    m_RigBody = m_RigAnimator = m_RigSkeleton = nullptr;
    GamePause::Forget();
    CrashGuards::ClearPuppets();
    m_PendingPuppets.clear();
    m_SessionPuppets.clear();
    m_RaisedForPeer.clear();
    m_KillEventsByName.clear();
    m_KilledHere.clear();
    m_RemoteVictimStilled = false;
    PoseHook::SetWatched({});
    m_RigBones = 0;
    m_RigHidden = false;
    CrashGuards::SetKnowledge(nullptr);
    m_Puppet.Forget();
    m_TakedownVictim = nullptr;
    PoseHook::SetSource(nullptr);
    PoseHook::SetTarget(nullptr);
    PoseHook::ClearTargetPose();
    PoseHook::SetSource(nullptr, 1);
    PoseHook::ClearExtraPoses();
    m_LocalVictim = nullptr;
    m_LocalVictimId = 0;
    m_RemoteVictim = nullptr;
    m_RemoteVictimId = 0;
    m_HeldDown.clear();
    m_LayDown.clear();
    m_RigRejected.clear();
    m_PartnerKills.clear();
    g_Pacified.clear();
    g_KilledDown.clear();
    m_Marks.clear();
    m_PartnerWantsPause = false;
    m_RestartAskedAt = -1.0;
    m_HasPartnerSentXf = false;
    m_Items.clear();
    m_PinnedItems.clear();
    m_PeerHeldItems.clear();
    m_Bodies.clear();
    m_MovedBodies.clear();
    m_DownForPartner.clear();
    m_BodyDragTestId = 0;
    // The scene owns the copies the stand-in carries and frees them with the stand-in (the slots
    // were reset above, keeping only what the partner holds: asked for again in the next mission).
    m_HeldItem.clear();
    m_Doors.clear();
    m_DoorsFound = false;
    m_DoorsSearchAt = 0.0;
    m_EarlyItems.clear();
    DropLevelWalks();
    m_PuppetFailed = false;
    m_PuppetRequestStart = -1.0;
    m_PartnerSpawnFailed = false;
    m_SpawnFailure.clear();
    m_SpawnWait = nullptr;
    m_StandInWears.clear();
    m_ToldCivilianStandIn = false;
    m_OutfitIdCache.clear(); // kits are the scene's, and their memory is reused
    m_BodyUnseen.clear();
    m_OutgoingEvents.clear();
    m_OutfitIdTold.clear();
    m_RigHiddenSince = -1.0;
    m_PartnerHidden = false;
    m_InOurSight = false;
    m_SteppedAside = false;
    m_StepAside.Reset();
    m_StepAsideAt = -1.0;
    m_SteerFineAt = m_Now;
    m_SteerHeld = false;
    m_PartnerOutfitWaitStart = -1.0;
    m_HasCivilianOutfit = false;
    m_CivilianSearchAt = -100.0;
    m_CivilianNoneTold = false;
    m_InScene = false;
    m_GlowColoured = 0;
    m_GlowColouredAt = -100.0;
    m_NpcsById.clear();
    // m_Scene and m_SceneLoading stay: the next scene's LoadScene may already have run.
}

void SdkWorld::UpdatePeerAlerts() {
    // The partner's alert lists stopped coming (they left, or the link dropped): what we raised for
    // them is let down as if their alerts had ended.
    if (!m_RaisedForPeer.empty() && m_Now - m_PeerAlertsAt > 2.0)
        ApplyPeerAlerts({});
}

// Instinct held right now (the game's own input actions: keyboard and mouse, and the controller's
// button, which is also reload).
// A property's name, its type's name and size, read under a guard: properties without a named
// info block (aliases) point their "name" anywhere (the scan read through one and the game went down).
static bool ReadPropertyNames(const SPropertyData* p_Prop, char* p_Name, size_t p_NameSize, char* p_Type, size_t p_TypeSize, uint16_t& p_Size) {
    __try {
        const char* s_Name = p_Prop->GetPropertyInfo()->m_pszPropertyName;
        size_t i = 0;

        for (; s_Name && i + 1 < p_NameSize && s_Name[i]; ++i)
            p_Name[i] = s_Name[i];

        p_Name[i] = 0;
        p_Type[0] = 0;
        p_Size = 0;

        if (const IType* s_Type = p_Prop->m_pPropertyInfo->m_Type ? p_Prop->m_pPropertyInfo->m_Type->GetTypeInfo() : nullptr) {
            p_Size = s_Type->m_nTypeSize;
            size_t k = 0;

            for (; s_Type->pszTypeName && k + 1 < p_TypeSize && s_Type->pszTypeName[k]; ++k)
                p_Type[k] = s_Type->pszTypeName[k];

            p_Type[k] = 0;
        }

        return i > 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool ReadFloats(const void* p_At, float* p_Out, int p_Count) {
    __try {
        for (int k = 0; k < p_Count; ++k)
            p_Out[k] = static_cast<const float*>(p_At)[k];

        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string SdkWorld::DescribeGlowProperties() const {
    std::string s_Out;
    std::unordered_set<std::string> s_Seen;
    int s_Lines = 0;

    ForEachSceneEntity([&](uint64_t p_Key, const ZEntityRef& p_Ref) {
        if (s_Lines >= 300 || !p_Ref.m_pObj)
            return;

        ZEntityType* s_Type = p_Ref->GetType();

        if (!s_Type || !s_Type->m_pPropertyData)
            return;

        for (uint32_t i = 0; i < s_Type->m_pPropertyData->size() && s_Lines < 300; ++i) {
            const SPropertyData& s_Prop = (*s_Type->m_pPropertyData)[i];
            char s_NameBuf[128], s_TypeBuf[96];
            uint16_t s_Size = 0;

            if (!s_Prop.m_pPropertyInfo || !ReadPropertyNames(&s_Prop, s_NameBuf, sizeof(s_NameBuf), s_TypeBuf, sizeof(s_TypeBuf), s_Size))
                continue;

            std::string s_Name = s_NameBuf;
            std::string s_Lower = s_Name;
            std::transform(s_Lower.begin(), s_Lower.end(), s_Lower.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });

            const bool s_Glowy = s_Lower.find("glow") != std::string::npos || s_Lower.find("instinct") != std::string::npos ||
                s_Lower.find("outline") != std::string::npos || s_Lower.find("highlight") != std::string::npos ||
                (s_Lower.find("colo") != std::string::npos && (s_Lower.find("npc") != std::string::npos || s_Lower.find("target") != std::string::npos ||
                    s_Lower.find("enem") != std::string::npos || s_Lower.find("civil") != std::string::npos));

            // Each name once; the per-actor glow selectors (hundreds of them) aren't what we look for.
            if (!s_Glowy || s_Name == "m_eGlowType" || s_Name == "m_eInstinctGlow" || s_Name == "m_bSetGlowTypeWhenChanged" || !s_Seen.insert(s_Name).second)
                continue;

            char s_Line[400];
            std::snprintf(s_Line, sizeof(s_Line), "%016llx %s (%s, %u bytes)", static_cast<unsigned long long>(p_Key), s_Name.c_str(), s_TypeBuf, s_Size);
            s_Out += s_Line;

            // Small values, as floats (colours are 3 or 4 of them), without a getter's side effects.
            float s_F[4];

            if (s_Size && s_Size <= 16 && s_Size % 4 == 0 && !(s_Prop.m_pPropertyInfo->m_Flags & E_HAS_GETTER_SETTER) &&
                ReadFloats(reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(p_Ref.m_pObj) + s_Prop.m_nPropertyOffset), s_F, s_Size / 4)) {
                s_Out += " =";

                for (int k = 0; k < s_Size / 4; ++k) {
                    std::snprintf(s_Line, sizeof(s_Line), " %.3f", s_F[k]);
                    s_Out += s_Line;
                }
            }

            s_Out += "\n";
            ++s_Lines;
        }
    });

    return s_Out.empty() ? "none found" : s_Out;
}

namespace {
const char* const c_GlowNames[] = { "Allies", "VSOpponent", "Camera", "Civilian", "ContractTarget", "Traversal" };

// Copies a property's bytes under a guard (render settings are plain data, but a stale entity isn't).
bool CopyGuarded(const void* p_From, void* p_To, size_t p_Size) {
    __try {
        std::memcpy(p_To, p_From, p_Size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The property's entry in an entity's type (by name), or null.
const SPropertyData* FindPropertyData(const ZEntityRef& p_Ref, const char* p_Name) {
    const auto* s_Entity = p_Ref.GetEntity();
    const auto* s_Type = s_Entity ? s_Entity->GetType() : nullptr;

    if (!s_Type || !s_Type->m_pPropertyData)
        return nullptr;

    const uint32_t s_Id = Hash::Crc32(p_Name, std::strlen(p_Name));

    for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i)
        if ((*s_Type->m_pPropertyData)[i].m_nPropertyID == s_Id)
            return &(*s_Type->m_pPropertyData)[i];

    return nullptr;
}

bool TypeOfPropertyGuarded(const SPropertyData* p_Prop, char* p_Name, size_t p_NameSize, uint16_t& p_Size) {
    __try {
        p_Name[0] = 0;
        p_Size = 0;
        const IType* s_Type = p_Prop->m_pPropertyInfo && p_Prop->m_pPropertyInfo->m_Type ? p_Prop->m_pPropertyInfo->m_Type->GetTypeInfo() : nullptr;

        if (!s_Type || !s_Type->pszTypeName)
            return false;

        size_t i = 0;

        for (; i + 1 < p_NameSize && s_Type->pszTypeName[i]; ++i)
            p_Name[i] = s_Type->pszTypeName[i];

        p_Name[i] = 0;
        p_Size = s_Type->m_nTypeSize;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::string TypeOfProperty(const SPropertyData* p_Prop) {
    char s_Name[96];
    uint16_t s_Size = 0;

    if (!p_Prop || !TypeOfPropertyGuarded(p_Prop, s_Name, sizeof(s_Name), s_Size))
        return "?";

    return std::string(s_Name) + "/" + std::to_string(s_Size);
}

bool ClassHasPropertyGuarded(const IClassType* p_Class, const char* p_Property) {
    __try {
        for (uint16_t i = 0; i < p_Class->m_nProperties; ++i) {
            const char* s_Name = p_Class->m_pProperties[i].m_pszPropertyName;

            if (s_Name && std::strcmp(s_Name, p_Property) == 0)
                return true;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
    }

    return false;
}

// The classes that declare a property (from the type registry), for the report.
std::string ClassDeclaring(const char* p_Property) {
    if (!Globals::TypeRegistry || !*Globals::TypeRegistry)
        return "?";

    std::string s_Found;

    for (const auto& s_Pair : (*Globals::TypeRegistry)->m_types) {
        const STypeID* s_Id = s_Pair.second;
        const IType* s_Type = s_Id ? s_Id->GetTypeInfo() : nullptr;

        if (!s_Type || !s_Type->IsClass() || !s_Type->pszTypeName)
            continue;

        if (ClassHasPropertyGuarded(reinterpret_cast<const IClassType*>(s_Type), p_Property)) {
            s_Found += s_Found.empty() ? "" : ",";
            s_Found += s_Type->pszTypeName;
        }
    }

    return s_Found.empty() ? "none" : s_Found;
}
}

namespace {
// The level's entities, as a tree the walk (coop/TreeWalk.h) goes through.
struct LevelTree {
    struct Node {
        ZEntityType** entity = nullptr;
        ZEntityBlueprintFactoryBase* blueprint = nullptr;
        bool operator==(const Node&) const = default;
    };

    static const TArray<SBrickAllocationInfo>* Bricks() {
        return Globals::Hitman5Module && Globals::Hitman5Module->m_pEntitySceneContext ? &Globals::Hitman5Module->m_pEntitySceneContext->m_aLoadedBricks : nullptr;
    }

    bool Lives(const Node& p_Root) const {
        if (const auto* s_Bricks = Bricks())
            for (const auto& s_Brick : *s_Bricks)
                if (s_Brick.m_EntityRef.m_pObj == p_Root.entity)
                    return true;

        return false;
    }

    int64_t Count(const Node& p_Node) const { return p_Node.entity && p_Node.blueprint ? p_Node.blueprint->GetSubEntitiesCount() : 0; }

    bool Child(const Node& p_Node, int64_t p_Index, Node& p_Out) const {
        p_Out.entity = p_Node.blueprint->GetSubEntity(p_Node.entity, static_cast<int>(p_Index));

        if (!p_Out.entity)
            return false;

        p_Out.blueprint = p_Node.blueprint->GetSubEntityBlueprint(static_cast<int>(p_Index));
        return true;
    }

    uint64_t ChildId(const Node& p_Node, int64_t p_Index) const { return p_Node.blueprint->GetSubEntityId(static_cast<int>(p_Index)); }
};

// Each entity's key is the chain of sub-entity ids down from its brick: the same on both machines for the
// same scene, and unique, where an entity's own id repeats per template copy.
class LevelWalk {
public:
    void Begin() {
        std::vector<std::pair<LevelTree::Node, uint64_t>> s_Roots;

        if (const auto* s_Bricks = LevelTree::Bricks())
            for (const auto& s_Brick : *s_Bricks)
                if (s_Brick.m_EntityRef.m_pObj)
                    s_Roots.push_back({ { s_Brick.m_EntityRef.m_pObj, s_Brick.m_EntityRef.GetBlueprintFactory() },
                        (static_cast<uint64_t>(s_Brick.m_RuntimeResourceID.GetID()) * 0x9E3779B97F4A7C15ull) | 1 });

        m_Walk.Begin(std::move(s_Roots));
    }

    template <typename TDo, typename TEnough>
    bool Step(TDo&& p_Do, TEnough&& p_Enough) {
        return m_Walk.Step(m_Tree, [&](uint64_t p_Key, const LevelTree::Node& p_Node) {
            ZEntityRef s_Ref;
            s_Ref.m_pObj = p_Node.entity;
            p_Do(p_Key, s_Ref);
        }, p_Enough);
    }

private:
    LevelTree m_Tree;
    coop::TreeWalk<LevelTree> m_Walk;
};

// What a walk may take of one frame. The clock is read every few dozen entities.
class FrameShare {
public:
    explicit FrameShare(double p_Ms) {
        LARGE_INTEGER s_Freq, s_Now;
        QueryPerformanceFrequency(&s_Freq);
        QueryPerformanceCounter(&s_Now);
        m_End = p_Ms <= 0.0 ? INT64_MAX : s_Now.QuadPart + static_cast<int64_t>(p_Ms * static_cast<double>(s_Freq.QuadPart) / 1000.0);
    }

    bool Used() {
        if (m_End == INT64_MAX || (++m_Asked & 63) != 0)
            return m_Used;

        LARGE_INTEGER s_Now;
        QueryPerformanceCounter(&s_Now);
        return m_Used = s_Now.QuadPart >= m_End;
    }

private:
    int64_t m_End = 0;
    uint32_t m_Asked = 0;
    bool m_Used = false;
};

constexpr double c_WalkMs = 2.0; // of a frame's 16.7
}

// The walks through the level that go on over many frames (UpdateLevelWalks).
struct SdkWorld::LevelWalks {
    struct Glow {
        LevelWalk walk;
        bool sceneDone = false;
        uint32_t bucket = 0; // then the entity manager's own table
        std::unordered_set<const void*> seen;
        int coloured = 0;
    };

    struct Doors {
        LevelWalk walk;
        const STypeID* single = nullptr;
        const STypeID* pair = nullptr;
        std::unordered_map<const void*, std::vector<std::pair<const void*, uint64_t>>> bySpawner; // spawner -> (item, own id)
        std::unordered_set<const void*> itemObjects;
        std::unordered_map<const void*, WorldScript::Watched> actions;
        std::vector<WorldScript::Watched> watch;
        int frames = 0;
    };

    std::optional<Glow> glow;
    std::optional<Doors> doors;
};

// Every entity carrying the game's glow colours: the scene's bricks, and every entity the entity
// manager knows by id.
static void ForEachGlowSettings(const SdkWorld& p_World, const std::function<void(uint64_t, const ZEntityRef&)>& p_Do) {
    std::unordered_set<const void*> s_Seen;
    auto s_Check = [&](uint64_t p_Key, const ZEntityRef& p_Ref) {
        if (p_Ref.m_pObj && FindPropertyData(p_Ref, "m_GlowAlliesColor") && s_Seen.insert(p_Ref.m_pObj).second)
            p_Do(p_Key, p_Ref);
    };

    p_World.ForEachSceneEntity(s_Check);

    if (Globals::EntityManager) {
        for (const auto& s_Pair : Globals::EntityManager->m_Entities)
            s_Check(s_Pair.first, s_Pair.second);
    }
}

std::string SdkWorld::DescribeGlowSettings() const {
    std::string s_Out = "declared by " + ClassDeclaring("m_GlowAlliesColor") + ";";
    int s_Count = 0;

    ForEachGlowSettings(*this, [&](uint64_t p_Key, const ZEntityRef& p_Ref) {
        if (++s_Count > 6)
            return;

        char s_Line[256];
        std::snprintf(s_Line, sizeof(s_Line), " [%016llx]", static_cast<unsigned long long>(p_Key));
        s_Out += s_Line;

        for (const char* s_Glow : c_GlowNames) {
            for (const char* s_Part : { "Color", "OutlineColor" }) {
                const std::string s_Name = std::string("m_Glow") + s_Glow + s_Part;
                const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Name.c_str());

                if (!s_Prop)
                    continue;

                float s_F[4] {};
                const bool s_Read = CopyGuarded(reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Prop->m_nPropertyOffset, s_F, sizeof(s_F));
                std::snprintf(s_Line, sizeof(s_Line), " %s%s=%s(%.2f %.2f %.2f %.2f)%s", s_Glow, s_Part[0] == 'O' ? "Out" : "",
                    TypeOfProperty(s_Prop).c_str(), s_F[0], s_F[1], s_F[2], s_F[3], s_Read ? "" : "!");
                s_Out += s_Line;
            }

            const std::string s_Width = std::string("m_fGlow") + s_Glow + "OutlineWidth";

            if (const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Width.c_str())) {
                float s_W = 0;
                CopyGuarded(reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Prop->m_nPropertyOffset, &s_W, 4);
                std::snprintf(s_Line, sizeof(s_Line), " w=%.2f", s_W);
                s_Out += s_Line;
            }
        }
    });

    // The fade distances (near, far) and vignettes of the partner's type and the targets'.
    ForEachGlowSettings(*this, [&](uint64_t, const ZEntityRef& p_Ref) {
        for (const char* s_Name : { "m_vGlowAlliesFadeNearFar", "m_vGlowContractFadeNearFar", "m_vGlowAlliesVignetteRadii", "m_vGlowContractVignetteRadii" }) {
            if (const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Name)) {
                float s_F[2] {};
                CopyGuarded(reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Prop->m_nPropertyOffset, s_F, sizeof(s_F));
                char s_Line[160];
                std::snprintf(s_Line, sizeof(s_Line), " %s=%s(%.1f %.1f)", s_Name + 7, TypeOfProperty(s_Prop).c_str(), s_F[0], s_F[1]);
                s_Out += s_Line;
            }
        }
    });

    s_Out += " total " + std::to_string(s_Count);
    return s_Out;
}

SdkWorld::SdkWorld() : m_Walks(std::make_shared<LevelWalks>()) {}

void SdkWorld::DropLevelWalks() {
    m_Walks->glow.reset();
    m_Walks->doors.reset();
}

int SdkWorld::ApplyPartnerGlowColour() {
    int s_Changed = 0;
    ForEachGlowSettings(*this, [&](uint64_t, const ZEntityRef& p_Ref) { s_Changed += ColourGlow(p_Ref) ? 1 : 0; });
    return s_Changed;
}

// The partner's colour, on one entity that carries the game's glow settings.
bool SdkWorld::ColourGlow(const ZEntityRef& p_Ref) {
    const float r = m_GlowColour[0], g = m_GlowColour[1], b = m_GlowColour[2];
    ZEntityRef s_Ref = p_Ref;
    bool s_Any = false;

    // Fill and outline, awake and unconscious (a knocked-out partner glows the same).
    for (const char* s_Name : { "m_GlowAlliesColor", "m_GlowAlliesOutlineColor", "m_GlowAlliesUnconsciousColor", "m_GlowAlliesUnconsciousOutlineColor" }) {
        const SPropertyData* s_Prop = FindPropertyData(p_Ref, s_Name);

        if (!s_Prop)
            continue;

        const std::string s_TypeName = TypeOfProperty(s_Prop);
        const bool s_Outline = std::strstr(s_Name, "Outline") != nullptr;
        // The fill is the soft body colour, the outline the bright rim (as the game's targets).
        // The game's own fills are faint (alpha 0.2 to 0.4), the outlines solid: the same here.
        const float k = s_Outline ? 1.0f : 0.8f;
        const float s_Alpha = s_Outline ? 1.0f : 0.3f;

        if (s_TypeName.rfind("SColorRGBA", 0) == 0)
            s_Any |= s_Ref.SetProperty(Hash::Crc32(s_Name, std::strlen(s_Name)), SColorRGBA { r * k, g * k, b * k, s_Alpha });
        else if (s_TypeName.rfind("SColorRGB", 0) == 0)
            s_Any |= s_Ref.SetProperty(Hash::Crc32(s_Name, std::strlen(s_Name)), SColorRGB { r * k, g * k, b * k });
    }

    // Seen as far, and through as much, as the game's targets: their fade distances, screen-edge
    // vignette, fade speed and outline width (the allies type's own fade it out at range).
    static constexpr const char* c_Copy[][2] = {
        { "m_vGlowContractFadeNearFar", "m_vGlowAlliesFadeNearFar" },
        { "m_vGlowContractVignetteRadii", "m_vGlowAlliesVignetteRadii" },
        { "m_nGlowContractFadeSpeed", "m_nGlowAlliesFadeSpeed" },
        { "m_fGlowContractTargetOutlineWidth", "m_fGlowAlliesOutlineWidth" },
    };

    for (const auto& s_Pair : c_Copy) {
        const SPropertyData* s_From = FindPropertyData(p_Ref, s_Pair[0]);
        const SPropertyData* s_To = FindPropertyData(p_Ref, s_Pair[1]);

        if (!s_From || !s_To || s_From->m_nPropertyOffset == s_To->m_nPropertyOffset)
            continue;

        const std::string s_Type = TypeOfProperty(s_From);
        const size_t s_Slash = s_Type.rfind('/');
        const size_t s_Size = s_Slash == std::string::npos ? 0 : static_cast<size_t>(std::atoi(s_Type.c_str() + s_Slash + 1));

        if (s_Type == "?" || s_Type != TypeOfProperty(s_To) || s_Size == 0 || s_Size > 16 ||
            (s_From->GetPropertyInfo() && (s_From->GetPropertyInfo()->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER)) ||
            (s_To->GetPropertyInfo() && (s_To->GetPropertyInfo()->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER)))
            continue;

        uint8_t* s_Base = reinterpret_cast<uint8_t*>(p_Ref.m_pObj);
        uint8_t s_Bytes[16];

        if (CopyGuarded(s_Base + s_From->m_nPropertyOffset, s_Bytes, s_Size))
            s_Any |= CopyGuarded(s_Bytes, s_Base + s_To->m_nPropertyOffset, s_Size);
    }

    return s_Any;
}

// One step of looking for the glow settings; true once all were seen.
bool SdkWorld::StepGlow(double p_Ms) {
    LevelWalks::Glow& s_Glow = *m_Walks->glow;
    FrameShare s_Share(p_Ms);
    auto s_Check = [&](uint64_t, const ZEntityRef& p_Ref) {
        if (p_Ref.m_pObj && FindPropertyData(p_Ref, "m_GlowAlliesColor") && s_Glow.seen.insert(p_Ref.m_pObj).second)
            s_Glow.coloured += ColourGlow(p_Ref) ? 1 : 0;
    };

    if (!s_Glow.sceneDone) {
        if (!s_Glow.walk.Step(s_Check, [&] { return s_Share.Used(); }))
            return false;

        s_Glow.sceneDone = true;
    }

    if (!Globals::EntityManager)
        return true;

    // Bucket by bucket: a table that grew meanwhile is only read differently, and looked at again next time.
    const auto& s_Table = Globals::EntityManager->m_Entities.m_info;

    for (; s_Glow.bucket < s_Table.m_nBuckets; ++s_Glow.bucket) {
        if (s_Share.Used())
            return false;

        for (uint32_t i = s_Table.m_pBuckets[s_Glow.bucket]; i != UINT32_MAX; i = static_cast<uint32_t>(s_Table.m_pNodes[i].m_iNext))
            s_Check(s_Table.m_pNodes[i].m_data.first, s_Table.m_pNodes[i].m_data.second);
    }

    return true;
}

std::string SdkWorld::DumpStandInPose() const {
    std::vector<PoseHook::Bone> s_Pose;
    float s_Rows[4][3];

    if (!PoseHook::TargetWorldPose(s_Pose, s_Rows))
        return "no pose";

    const std::vector<int32_t>& s_Parents = m_RigParents.empty() ? m_SilhouetteParents : m_RigParents;
    std::string s_Out;
    char s_Line[256];

    for (int r = 0; r < 4; ++r) {
        std::snprintf(s_Line, sizeof(s_Line), "W %.4f %.4f %.4f|", s_Rows[r][0], s_Rows[r][1], s_Rows[r][2]);
        s_Out += s_Line;
    }

    for (size_t i = 0; i < s_Pose.size(); ++i) {
        const auto& b = s_Pose[i];
        std::snprintf(s_Line, sizeof(s_Line), "B %zu %d %.5f %.5f %.5f %.5f %.5f %.5f %.5f %.5f|", i, i < s_Parents.size() ? s_Parents[i] : -9,
            b.rot[0], b.rot[1], b.rot[2], b.rot[3], b.pos[0], b.pos[1], b.pos[2], b.pos[3]);
        s_Out += s_Line;
    }

    return s_Out;
}

bool SdkWorld::InstinctHeld() const {
    static ZInputAction s_Kbm("eIAKBMInstinct");
    static ZInputAction s_Pad("eIAGCReloadInstinct_Hold");

    if (!Functions::ZInputAction_Digital->Exists())
        return false;

    const bool s_Down = Functions::ZInputAction_Digital->Call(&s_Kbm, -1) || Functions::ZInputAction_Digital->Call(&s_Pad, -1);

    if (!m_InstinctToggle)
        return s_Down;

    if (s_Down && !m_InstinctWasDown)
        m_InstinctOn = !m_InstinctOn;

    m_InstinctWasDown = s_Down;
    return m_InstinctOn;
}

void SdkWorld::UpdatePartnerGlow(bool p_Show) {
    if (m_Trace && m_SilhouetteWhy != m_SilhouetteTold) {
        m_SilhouetteTold = m_SilhouetteWhy;
        m_Trace("partner silhouette: " + m_SilhouetteWhy);
    }

    // The game's own Instinct colours: the allies type made the partner colour, once per scene (and
    // again now and then: a scene part streamed in may bring its own settings).
    // Looking takes 16 ms, a whole frame: less and less often, up to 5 minutes (once a minute while
    // there is none).
    const double s_Again = m_GlowColoured ? std::min(20.0 * (1 << std::min(m_GlowLooks, 4)), 300.0) : std::min(3.0 * (1 << std::min(m_GlowLooks, 5)), 60.0);

    if (m_InScene && !m_Walks->glow && m_Now - m_GlowColouredAt > s_Again) {
        m_Walks->glow.emplace();
        m_Walks->glow->walk.Begin();
    }

    // (The doors and items first, see UpdateLevelWalks: one walk at a time.)
    if (m_InScene && m_Walks->glow && !m_Walks->doors && StepGlow(c_WalkMs)) {
        const int s_Count = m_Walks->glow->coloured;
        m_Walks->glow.reset();
        m_GlowColouredAt = m_Now;
        ++m_GlowLooks;

        if (s_Count != m_GlowColoured && m_Trace)
            m_Trace("instinct colours: " + std::to_string(s_Count) + " render settings recoloured");

        if (s_Count != m_GlowColoured)
            m_GlowLooks = 0;

        m_GlowColoured = s_Count;
    }

    if (!m_PartnerActor || m_PartnerHidden)
        return;

    // Only while our Instinct is on, as the game shows its targets; nothing otherwise.
    const int s_Want = p_Show && PartnerGlow() > 0 && InstinctHeld() ? PartnerGlow() : 0;
    const bool s_Same = s_Want == m_PartnerGlowSet && m_PartnerGlowOn == m_PartnerActor;

    // Set again every second while on (the game resets an actor's glow when its state changes).
    if (s_Same && (s_Want == 0 || m_Now - m_PartnerGlowAt < 1.0))
        return;

    m_PartnerGlowAt = m_Now;
    m_PartnerGlowOn = m_PartnerActor;
    m_PartnerGlowSet = s_Want;
    m_PartnerActor->m_rCharacter.m_entityRef.SignalInputPin(static_cast<uint32_t>(ZHMPin::SetGlowType),
        ZObjectRef::From(static_cast<ERenderGlowTypes>(std::clamp(s_Want, 0, 29))));
}

bool SdkWorld::UpdateSceneState() {
    if (!m_SceneLoading || m_InScene)
        return false;

    if (!Globals::Hitman5Module->m_pEntitySceneContext->m_pScene || !*Globals::ApplicationEngineWin32 ||
        !(*Globals::ApplicationEngineWin32)->m_bSceneLoaded)
        return false;

    auto s_Player = SDK()->GetLocalPlayer();

    if (!s_Player || !s_Player.m_entityRef.QueryInterface<ZSpatialEntity>())
        return false;

    m_InScene = true;
    m_SceneReadyAt = m_Now;
    return true;
}

bool SdkWorld::GetLocalAvatar(coop::Transform& p_Out) const {
    if (!m_InScene)
        return false;

    auto s_Player = SDK()->GetLocalPlayer();

    if (!s_Player)
        return false;

    const auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return false;

    p_Out = ToTransform(s_Spatial->GetObjectToWorldMatrix());
    return true;
}

namespace {
std::string RepositoryIdText(const ZRepositoryID& p_Id) {
    const ZString s_Str = p_Id.ToString();
    std::string s_Text(s_Str.c_str(), s_Str.size());
    return s_Text.empty() || s_Text == "00000000-0000-0000-0000-000000000000" ? std::string() : s_Text;
}
}

// The kit's repository id: from the game's outfit repository, else the kit's own id, else its
// parent's. Players saw no partner at all, on both PCs, with nothing in either log: an outfit that
// couldn't be named was never sent, and the stand-in waited for it for good.
std::string SdkWorld::OutfitKitToRepositoryId(ZGlobalOutfitKit* p_Kit) const {
    if (const auto s_It = m_OutfitIdCache.find(p_Kit); s_It != m_OutfitIdCache.end())
        return s_It->second;

    std::string s_Id;

    for (const auto& s_Pair : Globals::ContentKitManager->m_repositoryGlobalOutfitKits) {
        if (s_Pair.second.m_pInterfaceRef == p_Kit) {
            s_Id = RepositoryIdText(s_Pair.first);
            break;
        }
    }

    const char* s_From = "repository";

    if (s_Id.empty() && p_Kit) {
        s_Id = RepositoryIdText(p_Kit->m_sId);
        s_From = "the kit's own id";
    }

    if (s_Id.empty() && p_Kit && p_Kit->m_pParentOutfit.m_pInterfaceRef) {
        s_Id = RepositoryIdText(p_Kit->m_pParentOutfit.m_pInterfaceRef->m_sId);
        s_From = "its parent kit";
    }

    if (m_Trace && (s_Id.empty() || std::string(s_From) != "repository") && m_OutfitIdTold.insert(p_Kit).second)
        m_Trace("outfit: " + std::string(p_Kit && p_Kit->m_sTitle.size() ? p_Kit->m_sTitle.c_str() : "a kit") +
            (s_Id.empty() ? " can't be named" : " named by " + std::string(s_From) + ": " + s_Id));

    // Not kept when not found: it may be known a moment later.
    if (!s_Id.empty())
        m_OutfitIdCache[p_Kit] = s_Id;

    return s_Id;
}

bool SdkWorld::GetLocalOutfit(coop::OutfitDesc& p_Out) const {
    if (!m_InScene || m_OutfitUnknownTest)
        return false;

    auto s_Player = SDK()->GetLocalPlayer();

    if (!s_Player || !s_Player.m_pInterfaceRef)
        return false;

    ZHitman5* s_Hitman = s_Player.m_pInterfaceRef;
    ZGlobalOutfitKit* s_Kit = s_Hitman->m_rOutfitKit.m_pInterfaceRef;

    if (!s_Kit)
        return false;

    p_Out.repositoryId = OutfitKitToRepositoryId(s_Kit);
    p_Out.charset = s_Hitman->m_nOutfitCharset;
    p_Out.variation = s_Hitman->m_nOutfitVariation;
    return !p_Out.repositoryId.empty();
}

ZTemplateEntityFactory* SdkWorld::PartnerTemplate(bool& p_Failed) {
    // The same generic NPC template the SDK's Assets mod uses to spawn actors. Missions with NPCs
    // already have it loaded; scenes without any (like the first-time ICA Facility intro) don't,
    // so it is requested the way the SDK's Player and Outfits mods load theirs.
    constexpr auto s_TemplateId = ResId<"[assembly:/templates/gameplay/ai2/actors.template?/npcactor.entitytemplate].pc_entitytype">;

    if (!m_PartnerTemplateRequested) {
        m_PartnerTemplateRequested = true;
        m_PartnerTemplateRequestTime = m_Now;
        const BlackBox::Scope s_Section("loading the NPC template");
        Globals::ResourceManager->LoadResource(m_PartnerTemplate, s_TemplateId);
    }

    if (m_PartnerTemplate.m_nResourceIndex.val < 0) {
        p_Failed = true;
        return nullptr;
    }

    const auto s_Status = m_PartnerTemplate.GetResourceInfo().status;

    if (s_Status == RESOURCE_STATUS_VALID && m_PartnerTemplate)
        return m_PartnerTemplate.GetResource();

    if (s_Status == RESOURCE_STATUS_FAILED || m_Now - m_PartnerTemplateRequestTime > 20.0)
        p_Failed = true;

    return nullptr;
}


// Each template is loaded once and its factories kept as long as the scene: released, the entity's data went
// with them and the game crashed reading the freed names, and a restart keeps the entities from
// before it in the rebuilt mission.
bool SdkWorld::BuildQn(const char* p_Json, QnFactories& p_Keep) {
    if (p_Keep.loaded)
        return true;

    const BlackBox::Scope s_Section("building one of the mod's own entities");
    return p_Keep.loaded = SDK()->LoadQnEntity(ZString(std::string_view(p_Json)), p_Keep.blueprint, p_Keep.factory);
}

ZEntityRef SdkWorld::SpawnQn(const char* p_Json, const char* p_Name, ZEntityRef p_Parent, QnFactories& p_Keep) {
    if (!BuildQn(p_Json, p_Keep))
        return {};

    ZEntityRef s_Entity;
    Functions::ZEntityManager_NewEntity->Call(Globals::EntityManager, s_Entity, ZString(std::string_view(p_Name)), p_Keep.factory, p_Parent, {}, -1);
    OwnEntities::Add(s_Entity);
    return s_Entity;
}

namespace {
}

void SdkWorld::GuardPartnerAi(bool p_Unseen) {
    const BlackBox::Scope s_Section("the stand-in's AI guards");
    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (!m_Partner || !s_Scene)
        return;

    std::string s_Done;

    // Pointed at the stand-in through the engine's property setter, so its change handlers run.
    // (Writing the field directly crashed the game a few seconds later.)
    if (!m_PartnerAi) {
        if (ZEntityRef s_Ai = SpawnQn(c_PartnerAiJson, "HitmanCoopPartnerAi", s_Scene.m_entityRef, m_AiFactories)) {
            if (s_Ai.SetProperty("m_pActor", TEntityRef<IActor>(m_Partner))) {
                s_Ai.GetEntity()->Activate(0);
                // As IOI's own templates do it (a role's OnGetIActor into SetIActor, then Set): the
                // property alone left the modifier without its actor, and the stand-in still noticed
                // a knock-out beside it at once (0.6.0 test).
                const TEntityRef<IActor> s_Actor(m_Partner);
                STypeID* s_Type = (*Globals::TypeRegistry)->GetTypeID(ZString("TEntityRef<IActor>"));

                if (s_Type && s_Type->GetTypeInfo() && s_Type->GetTypeInfo()->m_nTypeSize == sizeof(s_Actor)) {
                    ZObjectRef s_Value;
                    s_Value.Assign(s_Type, const_cast<TEntityRef<IActor>*>(&s_Actor));
                    s_Ai.SignalInputPin(ZString("SetIActor"), s_Value);
                    s_Done += " (actor passed)";
                }

                s_Ai.SignalInputPin(ZString("Set"));
                m_PartnerAi = s_Ai;
                s_Done += " deaf-and-blind";
            }
            else
                s_Done += " (deaf-and-blind: m_pActor not set)";
        }
    }

    if (p_Unseen && !m_PartnerUnseen) {
        if (ZEntityRef s_Unseen = SpawnQn(c_PartnerUnseenJson, "HitmanCoopPartnerUnseen", s_Scene.m_entityRef, m_UnseenFactories)) {
            if (s_Unseen.SetProperty("m_rActor", TEntityRef<ZActor>(m_Partner))) {
                s_Unseen.GetEntity()->Activate(0);
                m_PartnerUnseen = s_Unseen;
                s_Done += " unseen";
            }
            else
                s_Done += " (unseen: m_rActor not set)";
        }
    }

    Logger::Info("[HitmanCoop] Partner stand-in AI guards:{}", s_Done.empty() ? " none (could not be created)" : s_Done);

    if (m_Trace)
        m_Trace("partner: AI guards:" + (s_Done.empty() ? std::string(" none") : s_Done));
}

// Logged once it takes 10 s, and told once at 20 s: a player saw no partner at all, with nothing
// saying why.
SdkWorld::Spawn SdkWorld::WaitFor(const char* p_What) {
    if (m_SpawnWait != p_What) {
        m_SpawnWait = p_What;
        m_SpawnWaitSince = m_Now;
        m_SpawnWaitTold = 0;
    }

    if (m_SpawnWaitTold == 0 && m_Now - m_SpawnWaitSince > 10.0) {
        m_SpawnWaitTold = 1;
        Logger::Warn("[HitmanCoop] Partner stand-in still waiting after 10 s: {}.", p_What);

        if (m_Trace)
            m_Trace(std::string("partner: still waiting after 10 s for ") + p_What);
    }

    if (m_SpawnWaitTold == 1 && m_Now - m_SpawnWaitSince > 20.0) {
        m_SpawnWaitTold = 2;
        Notify(std::string("Your partner appears as soon as the mission is ready (waiting for ") + p_What + ").");
    }

    return Spawn::Waiting;
}

SdkWorld::Spawn SdkWorld::SpawnPartner(const coop::Transform& p_Xf) {
    const BlackBox::Scope s_Section("spawning the stand-in");
    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (!s_Scene)
        return WaitFor("the mission's scene");

    // The actor needs its outfit before it is activated, or it has no body to draw (this is the
    // order the SDK's Assets mod uses). The partner's outfit arrives right after joining; if it
    // hasn't, wear our own for now.
    if (!m_HasPartnerOutfit) {
        if (m_PartnerOutfitWaitStart < 0.0)
            m_PartnerOutfitWaitStart = m_Now;

        if (m_Now - m_PartnerOutfitWaitStart < 3.0)
            return WaitFor("your partner's outfit");
    }

    coop::OutfitDesc s_Outfit = m_PartnerOutfit;

    // Neither theirs nor ours known: an NPC outfit of the mission (see StandInOutfit) rather than
    // no partner at all.
    if (!m_HasPartnerOutfit && !GetLocalOutfit(s_Outfit))
        s_Outfit = {};

    const coop::OutfitDesc s_Wear = StandInOutfit(s_Outfit);

    if (s_Wear.repositoryId.empty() || !FindOutfitKit(s_Wear.repositoryId))
        return WaitFor("an outfit to dress the stand-in in (neither your partner's nor yours is known)");

    // An NPC in one of 47's suits crashes the game when it sees a kill: rather no stand-in yet
    // (a scene without NPCs, like an intro) than that. StandInOutfit looks again next frame.
    if (const auto* s_Kit = FindOutfitKit(s_Wear.repositoryId); s_Kit && s_Kit->m_pInterfaceRef &&
        s_Kit->m_pInterfaceRef->m_bIsHitmanSuit && !m_HeroSuitStandIn)
        return WaitFor("an NPC outfit to dress the stand-in in (your partner wears one of 47's suits)");

    bool s_TemplateFailed = false;
    ZTemplateEntityFactory* s_Template = PartnerTemplate(s_TemplateFailed);

    if (!s_Template) {
        if (!s_TemplateFailed)
            return WaitFor("the game's NPC template to load");

        Logger::Error("[HitmanCoop] The NPC actor template could not be loaded; cannot show partner.");
        NotifyAs(ToastKind::Warning, "Your partner can't be shown in this mission. Co-op still works: follow their marker and radar dot.");
        m_SpawnFailure = "the game's NPC template could not be loaded";
        return Spawn::Failed;
    }

    ZEntityRef s_Entity;
    SExternalReferences s_ExternalRefs;

    Functions::ZEntityManager_NewEntity->Call(
        Globals::EntityManager, s_Entity, "HitmanCoopPartner", m_PartnerTemplate, s_Scene.m_entityRef, s_ExternalRefs, -1
    );

    OwnEntities::Add(s_Entity);

    if (!s_Entity) {
        Logger::Error("[HitmanCoop] Could not spawn the partner actor.");
        NotifyAs(ToastKind::Warning, "Your partner can't be shown in this mission. Co-op still works: follow their marker and radar dot.");
        m_SpawnFailure = "the game refused to spawn it";
        return Spawn::Failed;
    }

    auto* s_Actor = s_Entity.QueryInterface<ZActor>();

    if (!s_Actor) {
        Logger::Error("[HitmanCoop] The partner actor spawned without an actor interface.");
        NotifyAs(ToastKind::Warning, "Your partner can't be shown in this mission. Co-op still works: follow their marker and radar dot.");
        m_SpawnFailure = "it spawned without an actor";
        return Spawn::Failed;
    }

    s_Actor->m_sActorName = ZString(m_PartnerName);
    s_Actor->m_bStartEnabled = true;
    s_Actor->m_nOutfitCharset = s_Wear.charset;
    s_Actor->m_nOutfitVariation = s_Wear.variation;
    s_Actor->m_OutfitRepositoryID = ZRepositoryID(ZString(s_Wear.repositoryId));
    s_Actor->m_eRequiredVoiceVariation = EActorVoiceVariation::eAVV_Undefined;
    s_Actor->m_bDisableBumpAnimations = true; // brushed past, it doesn't stagger
    s_Actor->m_bWeaponUnholstered = false;
    s_Actor->m_bBlockDisguisePickup = true; // its clothes can't be taken

    if (m_Brainless & 1)
        s_Actor->m_pCompiledBehaviorTree.m_nResourceIndex.val = -1;

    if (m_Brainless & 2)
        s_Actor->m_DomainConfig = {};

    {
        const BlackBox::Scope s_Activating("activating the stand-in");
        s_Actor->Activate(0);
    }

    s_Entity.SetProperty("m_eRoomBehaviour", ZSpatialEntity::ERoomBehaviour::ROOM_DYNAMIC);

    if (auto* s_Spatial = s_Entity.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Xf));

    m_Partner = s_Entity;
    m_PartnerActor = s_Actor;
    CrashGuards::SetActor(s_Actor);
    CrashGuards::SetKnowledge(s_Actor->m_pKnowledge);
    ResetPartnerRig(0.5);
    m_RigHidden = false; // spawned visible; hidden on its first pose until matched
    m_RigBody = m_RigAnimator = nullptr;
    m_RigHiddenSince = -1.0;
    m_SkeletonRematches = 0;
    m_SpawnWait = nullptr;
    m_StandInWears = s_Wear.repositoryId;
    m_StandInShownLogged = false;

    if (m_GuardOnSpawn)
        GuardPartnerAi(true);
    Logger::Info("[HitmanCoop] Spawned partner stand-in (outfit {}, partner's {}).", s_Wear.repositoryId,
        m_HasPartnerOutfit ? s_Outfit.repositoryId : std::string("not here yet"));

    if (m_Trace) {
        char s_Text[128];
        m_StandInChangedAt = m_Now;
        std::snprintf(s_Text, sizeof(s_Text), "partner: spawned, actor %p entity %p", static_cast<void*>(s_Actor),
            static_cast<void*>(s_Entity.m_pObj));
        m_Trace(s_Text);
        m_Trace("partner: stand-in wears " + s_Wear.repositoryId + ", partner's outfit " +
            (m_HasPartnerOutfit ? s_Outfit.repositoryId : std::string("not here yet")));
    }

    // Swap in 47's head (and our own outfit if the partner's hasn't arrived yet).
    if (!m_HasPartnerOutfit)
        m_PartnerOutfit = s_Outfit;

    ApplyPartnerOutfit();

    if (!m_HasPartnerOutfit && !m_ToldCivilianStandIn) {
        m_ToldCivilianStandIn = true;
        Notify(m_PartnerName + " shows in a stand-by outfit until theirs loads here. Their purple marker shows who they are.");
    }

    return Spawn::Done;
}

// Test channel: AI configuration of the stand-in next to a normal NPC of the mission.
std::string SdkWorld::DescribeActorAi() const {
    const auto s_Describe = [](const char* p_Label, ZActor* p_Actor) {
        const auto* s_Inventory = p_Actor->m_pInventoryHandler;
        char s_Text[512];
        std::snprintf(s_Text, sizeof(s_Text),
            "%s: vision=%p btree=%d domain=%p character=%p knowledge=%p weaponIndex=%d grenadeIndex=%d unholstered=%d "
            "keys=%zu enforced=%zu mainWeapon=%p items=%zu weaponId=%s\n",
            p_Label, static_cast<void*>(p_Actor->m_AgentVisionConfiguration.m_pInterfaceRef),
            p_Actor->m_pCompiledBehaviorTree.m_nResourceIndex.val, static_cast<void*>(p_Actor->m_DomainConfig.m_pInterfaceRef),
            static_cast<void*>(p_Actor->m_rCharacter.m_pInterfaceRef),
            static_cast<void*>(p_Actor->m_pKnowledge), p_Actor->m_nWeaponIndex, p_Actor->m_nGrenadeIndex,
            p_Actor->m_bWeaponUnholstered ? 1 : 0, static_cast<size_t>(p_Actor->m_InventoryItemKeys.size()),
            static_cast<size_t>(p_Actor->m_aEnforcedOutfits.size()),
            s_Inventory ? static_cast<void*>(s_Inventory->m_rMainWeapon.m_pInterfaceRef) : nullptr,
            s_Inventory ? static_cast<size_t>(s_Inventory->m_aInventory.size()) : 0,
            s_Inventory ? s_Inventory->m_rWeaponID.ToString().c_str() : "-");
        return std::string(s_Text);
    };

    std::string s_Out = m_PartnerActor ? s_Describe("partner", m_PartnerActor) : "partner: none\n";
    int s_Shown = 0;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor == m_PartnerActor || !s_Actor->m_bEnabled || !s_Actor->IsAlive())
            continue;

        s_Out += s_Describe("npc", s_Actor);

        if (++s_Shown == 8)
            break;
    }

    return s_Out;
}

std::string SdkWorld::DumpAnimators() {
    std::string s_Out;

    if (auto s_Player = SDK()->GetLocalPlayer()) {
        s_Out += BoneProbe::AnimatorTable("47 m_Animator", s_Player.m_pInterfaceRef->m_Animator);
        s_Out += BoneProbe::AnimatorTable("47 morpheme", s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef);
    }

    if (m_PartnerActor)
        s_Out += BoneProbe::AnimatorTable("stand-in morpheme", m_PartnerActor->m_pMorphemeEntity.m_entityRef);

    if (m_VrAnimatorFactory.m_nResourceIndex.val < 0)
        Globals::ResourceManager->LoadResource(m_VrAnimatorFactory, ResId<"[modules:/zvrboneanimator.class].pc_entitytype">);

    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (m_VrAnimatorFactory && s_Scene && !m_VrAnimator) {
        SExternalReferences s_ExternalRefs;
        Functions::ZEntityManager_NewEntity->Call(Globals::EntityManager, m_VrAnimator, "HitmanCoopProbeVR", m_VrAnimatorFactory,
            s_Scene.m_entityRef, s_ExternalRefs, -1);
        OwnEntities::Add(m_VrAnimator);
    }

    s_Out += BoneProbe::AnimatorTable("ZVRBoneAnimator", m_VrAnimator);
    return s_Out;
}

void SdkWorld::UpdatePoses() {
    void* s_Source = nullptr;
    void* s_Target = nullptr;

    UpdateStandInItem();
    FlushNpcPins();
    UpdateScriptSync();
    RetryPeerScriptPins();
    NoteNpcTable();

    // Once a second: the AI switched off for puppets still points at the right NPCs (see
    // CrashGuards::RefreshPuppetUnits), and puppets gone from the scene are let go.
    if (m_InScene && m_Now >= m_NextUnitCheck) {
        m_NextUnitCheck = m_Now + 1.0;
        std::unordered_set<void*> s_Alive;

        for (const auto& [s_Id, s_Npc] : m_NpcsById)
            if (s_Npc)
                s_Alive.insert(s_Npc);

        if (const size_t s_Changed = CrashGuards::RefreshPuppetUnits(
                [](void* p_Set, void* p_Actor) { return static_cast<std::unordered_set<void*>*>(p_Set)->contains(p_Actor); }, &s_Alive);
            s_Changed && m_Trace)
            m_Trace("npc: " + std::to_string(s_Changed) + " puppet AI switches pointed again (an NPC's runtime id changed, or it left)");
    }

    if (m_InScene) {
        if (auto s_Player = SDK()->GetLocalPlayer())
            s_Source = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();

        if (m_PartnerActor && !m_PartnerHidden && m_PartnerActor->m_pAnimatedActor)
            s_Target = m_PartnerActor->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();
    }

    if (s_Source && !PoseHook::Installed() && !m_PoseHookFailed) {
        m_PoseHookFailed = !PoseHook::Install(s_Source);

        if (m_Trace)
            m_Trace(m_PoseHookFailed ? "pose: could not install the hook" : "pose: hook installed");
    }

    PoseHook::SetSource(s_Source);

    if (m_Mirror && s_Target) {
        // Test: the stand-in copies our own 47.
        if (PoseHook::TakeSourcePose(m_PoseScratch)) {
            if (m_PoseIdentity) {
                for (auto& s_Bone : m_PoseScratch) {
                    s_Bone.rot[0] = s_Bone.rot[1] = s_Bone.rot[2] = 0.f;
                    s_Bone.rot[3] = 1.f;
                }
            }

            PoseHook::SetTargetPose(m_PoseScratch, false);
        }
    }
    else if (!PartnerPosed()) {
        // Still the target, unposed: its own pose is recorded (see CheckPartnerSkeleton).
        PoseHook::ClearTargetPose();
    }

    // The game rebuilt its body (an outfit change does, a little after the request): match again.
    if (m_PartnerActor && s_Target) {
        const void* s_Body = m_PartnerActor->m_pAnimatedActor;

        // A new outfit's skeleton streams in after the request, sometimes after our match: the old
        // match on the new skeleton twisted its arms up (seen on video). Its rig is watched too.
        const void* s_Skeleton = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(s_Target) + 0x50);
        const uint32_t s_Bones = PoseHook::TargetBoneCount();
        const bool s_SkeletonChanged = m_PartnerRig == 1 && m_SkeletonRematches < 4 &&
            ((m_RigSkeleton && s_Skeleton != m_RigSkeleton) || (m_RigBones && s_Bones != m_RigBones));
        m_SkeletonRematches += s_SkeletonChanged ? 1 : 0;

        if ((m_RigBody && s_Body != m_RigBody) || (m_RigAnimator && s_Target != m_RigAnimator) || s_SkeletonChanged) {
            ResetPartnerRig(0.3);

            if (m_Trace)
                m_Trace(s_SkeletonChanged ? "partner: new skeleton, matching it again" : "partner: new body, matching its skeleton again");
        }

        m_RigBody = s_Body;
        m_RigAnimator = s_Target;

        // Remembered as matched only once the match is made (see CheckPartnerSkeleton).
        if (m_PartnerRig != 1) {
            m_RigSkeleton = nullptr;
            m_RigBones = 0;
        }
        else if (!m_RigSkeleton) {
            m_RigSkeleton = s_Skeleton;
            m_RigBones = s_Bones;
        }
    }

    PoseHook::SetTarget(s_Target);
    PickLocalVictim();
    ApplyPendingPuppets();
    UpdateBodyDragTest();
    UpdateMovedBodies();
    FindWhoGotUp();
    UpdateBodyProbe();
}

namespace {
void* AnimatorOf(ZActor* p_Actor) {
    return p_Actor ? p_Actor->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>() : nullptr;
}

void BonesToPose(const std::vector<PoseHook::Bone>& p_Bones, coop::Pose& p_Out) {
    p_Out.rotations.resize(p_Bones.size());

    for (size_t i = 0; i < p_Bones.size(); ++i) {
        const auto& s_R = p_Bones[i].rot;
        p_Out.rotations[i] = { s_R[0], s_R[1], s_R[2], s_R[3] };
    }

    // (A capture that came back short, a skeleton not ready yet: no root to read, not a crash.)
    if (p_Bones.size() < 2) {
        p_Out.rootPos = p_Out.pelvisPos = {};
        return;
    }

    p_Out.rootPos = { p_Bones[0].pos[0], p_Bones[0].pos[1], p_Bones[0].pos[2] };
    p_Out.pelvisPos = { p_Bones[1].pos[0], p_Bones[1].pos[1], p_Bones[1].pos[2] };
}

void PoseToBones(const coop::Pose& p_Pose, std::vector<PoseHook::Bone>& p_Out) {
    p_Out.resize(p_Pose.rotations.size());

    for (size_t i = 0; i < p_Pose.rotations.size(); ++i) {
        const auto& s_Q = p_Pose.rotations[i];
        p_Out[i] = { { s_Q.x, s_Q.y, s_Q.z, s_Q.w }, { 0.f, 0.f, 0.f, 0.f } };
    }

    if (p_Out.size() >= 2) {
        p_Out[0].pos[0] = p_Pose.rootPos.x;
        p_Out[0].pos[1] = p_Pose.rootPos.y;
        p_Out[0].pos[2] = p_Pose.rootPos.z;
        p_Out[1].pos[0] = p_Pose.pelvisPos.x;
        p_Out[1].pos[1] = p_Pose.pelvisPos.y;
        p_Out[1].pos[2] = p_Pose.pelvisPos.z;
    }
}

// Bones whose rotations are more than ~90 degrees apart. Two NPCs with different skeleton
// layouts (same bone count) disagreed on about 100 of 231 even both standing; one pose against
// another on the same layout, far fewer.
int CountDisagreeing(const std::vector<PoseHook::Bone>& p_A, const std::vector<PoseHook::Bone>& p_B) {
    int s_Count = 0;

    for (size_t i = 0; i < p_A.size() && i < p_B.size(); ++i) {
        const auto& a = p_A[i].rot;
        const auto& b = p_B[i].rot;

        if (std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]) < 0.7f)
            ++s_Count;
    }

    return s_Count + static_cast<int>(p_A.size() > p_B.size() ? p_A.size() - p_B.size() : p_B.size() - p_A.size());
}

coop::Quat QMul(const coop::Quat& a, const coop::Quat& b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}

coop::Vec3 QRotate(const coop::Quat& q, const coop::Vec3& v) {
    const coop::Quat r = QMul(QMul(q, { v.x, v.y, v.z, 0.f }), { -q.x, -q.y, -q.z, q.w });
    return { r.x, r.y, r.z };
}

// p_Xf moved from where p_From is to where p_To is, keeping its place relative to it.
coop::Transform Rebase(const coop::Transform& p_Xf, const coop::Transform& p_From, const coop::Transform& p_To) {
    const coop::Quat s_Inv = { -p_From.rot.x, -p_From.rot.y, -p_From.rot.z, p_From.rot.w };
    coop::Transform s_Out = p_Xf;
    s_Out.pos = p_To.pos + QRotate(p_To.rot, QRotate(s_Inv, p_Xf.pos - p_From.pos));
    s_Out.rot = coop::Normalize(QMul(p_To.rot, QMul(s_Inv, p_Xf.rot)));
    return s_Out;
}

bool Pacified(ZActor* p_Actor) {
    return !g_KilledDown.contains(p_Actor) && (p_Actor->IsPacified() || g_Pacified.contains(p_Actor));
}

// IsDead() is true for a knocked out NPC too (3.280.0).
bool Dead(ZActor* p_Actor) {
    return g_KilledDown.contains(p_Actor) || (p_Actor->IsDead() && !Pacified(p_Actor));
}

// Matches two skeletons' bones by their place in the hierarchy (root to root, then each parent's
// children in order), for target bone -> source bone. 47's skeleton has a bone NPC ones lack (26,
// a child of 14), and everything after it was one index off: limbs got their neighbours' poses.
std::vector<int32_t> MatchBones(const std::vector<int32_t>& p_Source, const std::vector<int32_t>& p_Target) {
    std::vector<int32_t> s_Map(p_Target.size(), -1);
    std::vector<std::vector<int32_t>> s_SourceChildren(p_Source.size());
    std::vector<size_t> s_NextChild(p_Source.size(), 0);

    for (size_t i = 1; i < p_Source.size(); ++i)
        if (p_Source[i] >= 0)
            s_SourceChildren[p_Source[i]].push_back(static_cast<int32_t>(i));

    if (p_Source.empty() || p_Target.empty())
        return s_Map;

    s_Map[0] = 0;

    for (size_t j = 1; j < p_Target.size(); ++j) {
        const int32_t s_Parent = p_Target[j] >= 0 ? s_Map[p_Target[j]] : -1;

        if (s_Parent < 0)
            continue;

        if (auto& s_Next = s_NextChild[s_Parent]; s_Next < s_SourceChildren[s_Parent].size())
            s_Map[j] = s_SourceChildren[s_Parent][s_Next++];
    }

    return s_Map;
}

bool ActorDown(ZActor* p_Actor) {
    return p_Actor->IsDead() || Pacified(p_Actor);
}
}

void SdkWorld::PickLocalVictim() {
    coop::Transform s_Local;
    ZActor* s_Best = nullptr;
    uint64_t s_BestId = 0;
    float s_BestScore = 1e9f;

    // Whoever 47 is in contact with: an NPC within arm's reach (a choke, a melee kill, a push),
    // a body being dragged, and the last victim for a few seconds after it goes down, so the
    // fall plays out. Bodies lying near 47 aren't streamed.
    if (m_InScene && GetLocalAvatar(s_Local)) {
        // How fast our 47 moves: walking past an NPC isn't contact (a takedown or a fight has 47
        // all but stopped). Within arm's reach while walking held the NPC still in the partner's
        // game and passed it between the games.
        const double s_Dt = m_Now - m_VictimPickAt;
        const float s_Speed = s_Dt > 0.0 && s_Dt < 0.5 ? coop::Distance(s_Local.pos, m_VictimPickPrev) / static_cast<float>(s_Dt) : 0.f;
        m_VictimPickPrev = s_Local.pos;
        m_VictimPickAt = m_Now;

        for (const auto& [s_Id, s_Actor] : m_NpcsById) {
            if (!s_Actor || !s_Actor->m_bEnabled || m_HeldDown.count(s_Id) || s_Actor == m_RemoteVictim)
                continue;

            ZEntityRef s_Ref;
            s_Actor->GetID(s_Ref);
            const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

            if (!s_Spatial)
                continue;

            const float s_Distance = coop::Distance(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos, s_Local.pos);
            const bool s_Down = ActorDown(s_Actor);
            float s_Score;

            if (s_Actor->m_bIsBeingDragged && s_Distance < 3.f)
                s_Score = s_Distance - 10.f;
            // (No time yet on the frame it goes down: it was dropped right there, released standing
            // to the partner, whose copy then got up again.)
            else if (s_Actor == m_LocalVictim && s_Down && (m_LocalVictimDownAt < 0.0 || m_Now - m_LocalVictimDownAt < 4.0) &&
                     s_Distance < 3.f)
                s_Score = s_Distance - 5.f;
            // (A fist fight starts from a little further than a takedown.)
            else if (!s_Down && s_Distance < 1.25f && (s_Speed < 0.7f || s_Actor == m_LocalVictim))
                s_Score = s_Distance;
            else
                continue;

            if (s_Score < s_BestScore) {
                s_Best = s_Actor;
                s_BestId = s_Id;
                s_BestScore = s_Score;
            }
        }
    }

    if (s_Best != m_LocalVictim) {
        m_LocalVictim = s_Best;
        m_LocalVictimId = s_BestId;
        m_LocalVictimDownAt = -1.0;
        m_VictimBones.clear();
        PoseHook::SetSource(AnimatorOf(s_Best), 1);
        std::vector<PoseHook::Bone> s_Stale;
        PoseHook::TakeSourcePose(s_Stale, 1);
    }

    if (m_LocalVictim && m_LocalVictimDownAt < 0.0 && ActorDown(m_LocalVictim))
        m_LocalVictimDownAt = m_Now;
}

bool SdkWorld::GetLocalVictim(uint64_t& p_Id, coop::Transform& p_Xf, coop::Pose& p_Pose, uint8_t& p_Flags) {
    if (m_VictimSendOff)
        return false;

    if (!m_InScene || !m_LocalVictim)
        return false;

    std::vector<PoseHook::Bone> s_Fresh;

    if (PoseHook::TakeSourcePose(s_Fresh, 1))
        m_VictimBones = std::move(s_Fresh);

    if (m_VictimBones.size() < 2)
        return false;

    ZEntityRef s_Ref;
    m_LocalVictim->GetID(s_Ref);
    const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return false;

    p_Id = m_LocalVictimId;
    p_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());
    p_Flags = (Dead(m_LocalVictim) ? 0 : coop::NpcFlag_Alive) |
        (Pacified(m_LocalVictim) ? coop::NpcFlag_Pacified : 0);
    BonesToPose(m_VictimBones, p_Pose);
    return true;
}

void SdkWorld::ShowRemoteVictim(uint64_t p_Id, const coop::Transform& p_Xf, const coop::Pose& p_Pose, uint8_t p_Flags) {
    if (!m_InScene || m_Mirror)
        return;

    ZActor* s_Actor = FindNpc(p_Id);

    if (m_VictimTest) {
        // Test (the bot echoing our own takedown): another NPC near the echo plays the victim,
        // since ours is busy in our own takedown. One whose skeleton doesn't fit is passed over.
        s_Actor = m_RemoteVictim;

        for (float s_Best = 30.f; const auto& [s_Id, s_Npc] : m_NpcsById) {
            if (s_Actor || !s_Npc || s_Npc == m_LocalVictim || !s_Npc->m_bEnabled || ActorDown(s_Npc) || m_RigRejected.contains(s_Npc))
                continue;

            ZEntityRef s_Ref;
            s_Npc->GetID(s_Ref);
            const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

            if (!s_Spatial)
                continue;

            if (const float s_D = coop::Distance(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos, p_Xf.pos); s_D < s_Best) {
                s_Best = s_D;
                s_Actor = s_Npc;
                p_Id = s_Id;
            }
        }

        if (s_Actor == m_RemoteVictim)
            p_Id = m_RemoteVictimId;
    }

    if (!s_Actor || s_Actor == m_LocalVictim)
        return;

    if (s_Actor != m_RemoteVictim) {
        ReleaseRemoteVictim();
        m_RemoteVictim = s_Actor;
        m_RemoteVictimId = p_Id;
        m_RemoteVictimRig = 0;
        m_RemoteVictimDowned = m_HeldDown.count(p_Id) != 0;
        m_RemoteVictimDragged = false;
        m_RemoteVictimStilled = false;

        // In the partner's hands, it reacts to nothing here: a guard both players take down at
        // once otherwise saw our own takedown first and raised the alarm. Its AI comes back when
        // the partner lets go (or for the game's own knock-out, see PacifyForPartner).
        if (!ActorDown(s_Actor) && m_Now - m_SceneReadyAt > 3.0) {
            CrashGuards::SetPuppet(s_Actor, true);
            m_RemoteVictimStilled = true;

            if (m_Trace)
                m_Trace("victim: " + std::string(s_Actor->m_sActorName.c_str()) + " held still for the partner");
        }
    }

    m_RemoteVictimFlags = p_Flags;

    // Down on the partner's screen: knocked out or killed here too, at once, and left to fall the
    // game's own way. Its streamed pose is no use from here: a fall is a ragdoll, and an NPC's
    // animation pose stays standing under one (ours floated up, standing, while it fell). Only a
    // drag (an animation again) is posed from then on.
    if (!(p_Flags & coop::NpcFlag_Alive) || (p_Flags & coop::NpcFlag_Pacified)) {
        if (!m_RemoteVictimDowned) {
            PoseHook::ClearPoseFor(AnimatorOf(s_Actor));
            PutDown(s_Actor, p_Id, p_Flags);
            m_RemoteVictimDowned = true;
            m_RemoteVictimDownPos = p_Xf.pos;
            return;
        }

        if (!m_RemoteVictimDragged && coop::Distance(m_RemoteVictimDownPos, p_Xf.pos) < 0.75f)
            return;

        m_RemoteVictimDragged = true;
    }

    ZEntityRef s_Ref;
    s_Actor->GetID(s_Ref);

    // Held by the partner (a choke, a drag): placed against where the stand-in actually is, which
    // trails the partner a little while it walks, or the victim floated beside its arms.
    coop::Transform s_Xf = p_Xf;

    if (m_Partner && !m_PartnerHidden && m_HasPartnerSentXf && coop::Distance(p_Xf.pos, m_PartnerSentXf.pos) < 3.f) {
        if (const auto* s_Partner = m_Partner.QueryInterface<ZSpatialEntity>())
            s_Xf = Rebase(p_Xf, m_PartnerSentXf, ToTransform(s_Partner->GetObjectToWorldMatrix()));
    }

    // A body (down here already) being dragged: a ragdoll set somewhere stays where it lies, and
    // players saw the stand-in drag nothing while the body stayed put. It is pulled along instead
    // (see PullBody), limp, as a dragged body is. Standing, it is placed and posed.
    const bool s_Body = m_RemoteVictimDowned && CanMoveBodies();

    if (s_Body) {
        HoldBody(p_Id, s_Actor, s_Xf);
        ++m_VictimPosesShown;
        return;
    }

    if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>(); s_Spatial && m_VictimTestApply != 1 && !s_Body)
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Xf));

    PoseToBones(p_Pose, m_RemoteVictimBones);
    void* s_Animator = AnimatorOf(s_Actor);

    // The pose only goes on a skeleton laid out like the one it came from: the same NPC on both
    // machines should be, but on another layout it came out upside down. Until the NPC's own pose
    // has been seen (registering it with an empty pose records it), it is only moved.
    if (m_RemoteVictimRig == 0) {
        std::vector<PoseHook::Bone> s_Native;

        if (PoseHook::NativePoseOf(s_Animator, s_Native) == 0 || s_Native.empty()) {
            PoseHook::SetPoseFor(s_Animator, {});

            if (s_Body)
                HoldBody(p_Id, s_Actor, s_Xf);

            return;
        }

        // It is the same NPC as theirs, so the same skeleton: only its bone count is checked. Compared
        // bone by bone, a body's pose lying (and a standing victim's mid-takedown, 88 to 100 bones
        // apart in a live session's log) always "differed", and four of twenty takedowns were
        // never posed.
        if (!m_VictimTest) {
            m_RemoteVictimRigDiffer = static_cast<int>(s_Native.size() > m_RemoteVictimBones.size() ? s_Native.size() - m_RemoteVictimBones.size()
                                                                                                     : m_RemoteVictimBones.size() - s_Native.size());
            m_RemoteVictimRig = m_RemoteVictimRigDiffer == 0 ? 1 : -1;
        }
        else {
            m_RemoteVictimRigDiffer = CountDisagreeing(m_RemoteVictimBones, s_Native);
            m_RemoteVictimRig = m_RemoteVictimRigDiffer <= 60 ? 1 : -1;
        }

        if (m_Trace)
            m_Trace("victim: " + std::string(s_Actor->m_sActorName.c_str()) + " skeleton " + (m_RemoteVictimRig > 0 ? "fits" : "differs") +
                " (" + std::to_string(m_RemoteVictimRigDiffer) + " bones apart)");

        if (m_RemoteVictimRig < 0 && m_VictimTest) {
            m_RigRejected.insert(s_Actor);
            PoseHook::ClearPoseFor(s_Animator);
            m_RemoteVictim = nullptr;
            return;
        }
    }

    if (m_RemoteVictimRig > 0 && m_VictimTestApply != 2)
        PoseHook::SetPoseFor(s_Animator, m_RemoteVictimBones);
    else
        PoseHook::SetPoseFor(s_Animator, {});

    if (s_Body)
        HoldBody(p_Id, s_Actor, s_Xf);

    ++m_VictimPosesShown;
}

void SdkWorld::ReleaseRemoteVictim() {
    ZActor* s_Actor = m_RemoteVictim;
    m_RemoteVictim = nullptr;

    if (!s_Actor || !m_InScene)
        return;

    const bool s_Alive = (m_RemoteVictimFlags & coop::NpcFlag_Alive) != 0;
    const bool s_Down = !s_Alive || (m_RemoteVictimFlags & coop::NpcFlag_Pacified) != 0;

    if (m_Trace)
        m_Trace("victim: released " + std::string(s_Actor->m_sActorName.c_str()) + " flags " + std::to_string(m_RemoteVictimFlags));

    if (m_RemoteVictimStilled && !m_SessionPuppets.contains(m_RemoteVictimId))
        CrashGuards::SetPuppet(s_Actor, false);

    // Left by the partner where their stream put it: not ours to tell them about.
    AgreeBody(m_RemoteVictimId, s_Actor);

    m_RemoteVictimStilled = false;

    // Already put down here: a body dragged is let go of where the partner left it (its ragdoll
    // back on there, see UpdateMovedBodies), one that fell stays where it fell.
    if (m_RemoteVictimDowned) {
        LetGoBody(m_RemoteVictimId);
        return;
    }

    // Only brushed past it, its own AI takes over again; down (though never streamed so), put down.
    PoseHook::ClearPoseFor(AnimatorOf(s_Actor));

    if (s_Down)
        PutDown(s_Actor, m_RemoteVictimId, m_RemoteVictimFlags);
}

void SdkWorld::PutDown(ZActor* p_Actor, uint64_t p_Id, uint8_t p_Flags) {
    const bool s_Alive = (p_Flags & coop::NpcFlag_Alive) != 0;
    m_DownForPartner.insert(p_Id);

    if (s_Alive)
        m_HeldDown.insert(p_Id);

    if (!ActorDown(p_Actor)) {
        if (s_Alive)
            PacifyForPartner(p_Actor);
        else
            KillForPartner(p_Actor, EDamageEvent::eDE_UNDEFINED, EDeathBehavior::eDB_IMPACT_ANIM);
    }

    if (m_Trace)
        m_Trace(std::string("victim: ") + p_Actor->m_sActorName.c_str() + (s_Alive ? " knocked out" : " killed") + ", as on the partner's screen");
}

std::string SdkWorld::StepBehindNearestNpc(float p_Distance, bool p_Loneliest) {
    coop::Transform s_Local;
    auto s_Player = SDK()->GetLocalPlayer();

    if (!GetLocalAvatar(s_Local) || !s_Player)
        return "no 47";

    ZActor* s_Best = nullptr;
    float s_BestDistance = 30.f;
    float s_BestAlone = 0.f;
    SMatrix s_Matrix;

    // Loneliest: the civilian farthest from any other NPC, anywhere, so whatever happens there
    // has no witness but the stand-in.
    std::vector<coop::Vec3> s_Others;

    if (p_Loneliest) {
        for (const auto& [s_Id, s_Npc] : m_NpcsById) {
            ZEntityRef s_Ref;

            if (s_Npc && s_Npc->m_bEnabled && !ActorDown(s_Npc) && (s_Npc->GetID(s_Ref), s_Ref))
                if (const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>())
                    s_Others.push_back(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos);
        }
    }

    for (const auto& [s_Id, s_Npc] : m_NpcsById) {
        if (!s_Npc || !s_Npc->m_bEnabled || ActorDown(s_Npc))
            continue;

        // Someone else each time: a scripted one may shrug off everything done to them.
        if (m_TestNpcsTried.count(s_Id))
            continue;

        // A civilian: guards stand where 47 is trespassing (past the Paris checkpoint), and
        // appearing next to one there turned the whole mission hostile.
        if (const auto* s_Kit = s_Npc->m_rOutfit.m_pInterfaceRef; !s_Kit || s_Kit->m_eActorType != EActorType::eAT_Civilian)
            continue;

        ZEntityRef s_Ref;
        s_Npc->GetID(s_Ref);
        const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

        if (p_Loneliest) {
            const coop::Vec3 s_At = ToTransform(s_M).pos;
            float s_Alone = 1e9f;

            for (const auto& s_Other : s_Others)
                if (const float s_D = coop::Distance(s_Other, s_At); s_D > 0.05f)
                    s_Alone = std::min(s_Alone, s_D);

            if (s_Alone > s_BestAlone && s_Alone < 1e8f) {
                s_Best = s_Npc;
                s_BestAlone = s_Alone;
                s_BestDistance = coop::Distance(s_At, s_Local.pos);
                s_Matrix = s_M;
            }

            continue;
        }

        if (const float s_D = coop::Distance(ToTransform(s_M).pos, s_Local.pos); s_D < s_BestDistance) {
            s_Best = s_Npc;
            s_BestDistance = s_D;
            s_Matrix = s_M;
        }
    }

    if (!s_Best) {
        m_TestNpcsTried.clear();
        return "no civilian within 30 m";
    }

    if (const auto s_Tried = std::find_if(m_NpcsById.begin(), m_NpcsById.end(), [&](const auto& p) { return p.second == s_Best; });
        s_Tried != m_NpcsById.end())
        m_TestNpcsTried.insert(s_Tried->first);

    // Characters face -Y in their own frame, so "behind" is along +Y.
    s_Matrix.Trans.x += s_Matrix.YAxis.x * p_Distance;
    s_Matrix.Trans.y += s_Matrix.YAxis.y * p_Distance;

    if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(s_Matrix);

    return std::string(s_Best->m_sActorName.c_str()) + " was " + std::to_string(s_BestDistance) + " m away" +
        (p_Loneliest ? ", " + std::to_string(s_BestAlone) + " m from any other NPC" : std::string());
}

std::string SdkWorld::DescribeVictims() const {
    char s_Text[160];
    std::snprintf(s_Text, sizeof(s_Text), "local %llx%s | remote %llx shown %llu | held %zu",
        static_cast<unsigned long long>(m_LocalVictim ? m_LocalVictimId : 0), m_VictimBones.empty() ? "" : " (posed)",
        static_cast<unsigned long long>(m_RemoteVictim ? m_RemoteVictimId : 0),
        static_cast<unsigned long long>(m_VictimPosesShown), m_HeldDown.size());
    std::string s_Out = s_Text;

    for (const uint64_t s_Id : m_HeldDown) {
        if (ZActor* s_Held = FindNpc(s_Id)) {
            std::snprintf(s_Text, sizeof(s_Text), " | held %s dead=%d pacified=%d", s_Held->m_sActorName.c_str(), s_Held->IsDead(), s_Held->IsPacified());
            s_Out += s_Text;
        }
    }

    if (m_LocalVictim) {
        std::snprintf(s_Text, sizeof(s_Text), " | local %s dead=%d ko=%d dragged=%d | remote flags=%d | known ko %zu", m_LocalVictim->m_sActorName.c_str(),
            Dead(m_LocalVictim), Pacified(m_LocalVictim), m_LocalVictim->m_bIsBeingDragged, m_RemoteVictimFlags, g_Pacified.size());
        s_Out += s_Text;
    }

    // Root and pelvis of our 47 and of our victim, to compare the two skeletons' conventions.
    const auto s_Bones = [&](const char* p_Name, const std::vector<PoseHook::Bone>& p_Bones) {
        for (size_t i = 0; i < 2 && i < p_Bones.size(); ++i) {
            const auto& b = p_Bones[i];
            std::snprintf(s_Text, sizeof(s_Text), " | %s%zu r(%.2f %.2f %.2f %.2f) p(%.2f %.2f %.2f) n%zu", p_Name, i, b.rot[0], b.rot[1],
                b.rot[2], b.rot[3], b.pos[0], b.pos[1], b.pos[2], p_Bones.size());
            s_Out += s_Text;
        }
    };
    s_Bones("own", m_LocalBones);
    s_Bones("vic", m_VictimBones);
    s_Bones("shown", m_RemoteVictimBones);

    if (m_RemoteVictim) {
        std::vector<PoseHook::Bone> s_Native;
        const uint32_t s_Count = PoseHook::NativePoseOf(AnimatorOf(m_RemoteVictim), s_Native);
        s_Bones("native", s_Native);
        s_Out += " | native count " + std::to_string(s_Count);

        s_Out += " | rig " + std::to_string(m_RemoteVictimRig) + " apart " + std::to_string(m_RemoteVictimRigDiffer);
    }
    return s_Out;
}

bool SdkWorld::GetLocalPose(coop::Pose& p_Out) {
    if (!m_InScene)
        return false;

    std::vector<PoseHook::Bone> s_Fresh;

    if (PoseHook::TakeSourcePose(s_Fresh))
        m_LocalBones = std::move(s_Fresh);

    if (m_LocalBones.size() < 2)
        return false;

    p_Out.rotations.resize(m_LocalBones.size());

    for (size_t i = 0; i < m_LocalBones.size(); ++i) {
        const auto& s_R = m_LocalBones[i].rot;
        p_Out.rotations[i] = { s_R[0], s_R[1], s_R[2], s_R[3] };
    }

    p_Out.rootPos = { m_LocalBones[0].pos[0], m_LocalBones[0].pos[1], m_LocalBones[0].pos[2] };
    p_Out.pelvisPos = { m_LocalBones[1].pos[0], m_LocalBones[1].pos[1], m_LocalBones[1].pos[2] };
    return true;
}

void SdkWorld::ShowRemotePose(const coop::Pose& p_Pose) {
    m_RemoteBones.resize(p_Pose.rotations.size());

    for (size_t i = 0; i < p_Pose.rotations.size(); ++i) {
        const auto& s_Q = p_Pose.rotations[i];
        m_RemoteBones[i] = { { s_Q.x, s_Q.y, s_Q.z, s_Q.w }, { 0.f, 0.f, 0.f, 0.f } };
    }

    if (m_RemoteBones.size() >= 2) {
        m_RemoteBones[0].pos[0] = p_Pose.rootPos.x;
        m_RemoteBones[0].pos[1] = p_Pose.rootPos.y;
        m_RemoteBones[0].pos[2] = p_Pose.rootPos.z;
        m_RemoteBones[1].pos[0] = p_Pose.pelvisPos.x;
        m_RemoteBones[1].pos[1] = p_Pose.pelvisPos.y;
        m_RemoteBones[1].pos[2] = p_Pose.pelvisPos.z;
    }

    CheckPartnerSkeleton();

    // Posed once its skeleton is matched to 47's (half a second after it appears or changes
    // outfit): posed before that, bone for bone by index, its arms were twisted up for a moment.
    // Meanwhile it just stands (its AI reasoning is off, so nothing else shows).
    if (!m_Mirror) {
        if (m_PartnerRig == 1)
            PoseHook::SetTargetPose(m_RemoteBones, false);
        else
            PoseHook::ClearTargetPose();
    }

    // Shown a few frames after it is posed with the matched skeleton (not while away, see Hide).
    // Their poses in another layout than the skeleton they sent (in flight around an outfit
    // change): not posed, and hidden, until they agree (at most 2 s, then posed as they come).
    bool s_LayoutOk = m_RemoteParents.empty() || m_RemoteParents.size() == m_RemoteBones.size();

    if (s_LayoutOk)
        m_LayoutMismatchSince = -1.0;
    else if (m_LayoutMismatchSince < 0.0)
        m_LayoutMismatchSince = m_Now;
    else if (m_Now - m_LayoutMismatchSince > 2.0)
        s_LayoutOk = true;

    if (!s_LayoutOk && !m_Mirror)
        PoseHook::ClearTargetPose();

    // Every frame while not ready: the rebuilt body comes back visible on its own (seen on video,
    // its arms up against a wall for half a second after a disguise change).
    if (m_Partner && !m_PartnerHidden && !m_Mirror) {
        bool s_Ready = m_PartnerRig == 1 && s_LayoutOk && m_Now - m_PartnerRigReadyAt > 0.1;
        bool s_GaveUp = false;

        if (s_Ready)
            m_RigHiddenSince = -1.0;
        else if (m_RigHiddenSince < 0.0)
            m_RigHiddenSince = m_Now;
        else if (m_Now - m_RigHiddenSince > 3.0)
            s_Ready = s_GaveUp = true; // shown as it is (until the match is made) rather than not at all

        if (!s_Ready) {
            if (!m_RigHidden && m_Trace)
                m_Trace("partner: hidden until its skeleton is matched");

            m_Partner.SetProperty("m_bVisible", false);
            m_RigHidden = true;
        }
        else if (m_RigHidden) {
            m_Partner.SetProperty("m_bVisible", !m_InOurSight);
            m_RigHidden = false;

            if (s_GaveUp)
                Logger::Warn("[HitmanCoop] Partner stand-in shown before its skeleton was matched (rig {}, layout {}, {} bones from the partner, {} sent).",
                    m_PartnerRig, s_LayoutOk ? "ok" : "differs", m_RemoteBones.size(), m_RemoteParents.size());
            else if (!m_StandInShownLogged)
                Logger::Info("[HitmanCoop] Partner stand-in shown.");

            m_StandInShownLogged = true;

            if (m_Trace)
                m_Trace(s_GaveUp ? "partner: shown though its skeleton isn't matched yet" : "partner: shown, posed with the matched skeleton");
        }
    }

    m_RemotePoseTime = m_Now;
}

ZActor* SdkWorld::NearestNpc(float* p_Distance) const {
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return nullptr;

    ZActor* s_Best = nullptr;
    float s_BestDistance = 1e9f;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor == m_PartnerActor || !s_Actor->m_bEnabled || !s_Entry.m_entityRef)
            continue;

        const auto* s_Spatial = s_Entry.m_entityRef.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const float s_Distance = coop::Distance(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos, s_Local.pos);

        if (s_Distance < s_BestDistance) {
            s_Best = s_Actor;
            s_BestDistance = s_Distance;
        }
    }

    if (p_Distance)
        *p_Distance = s_BestDistance;

    return s_Best;
}

std::string SdkWorld::DescribeNearestNpc() const {
    float s_Distance = 0.f;
    ZActor* s_Actor = NearestNpc(&s_Distance);

    if (!s_Actor)
        return "none";

    char s_Text[200];
    std::snprintf(s_Text, sizeof(s_Text), "%s at %.1f m: alive=%d dead=%d pacified=%d dragged=%d enabled=%d",
        s_Actor->m_sActorName.c_str(), s_Distance, s_Actor->IsAlive() ? 1 : 0, s_Actor->IsDead() ? 1 : 0,
        s_Actor->IsPacified() ? 1 : 0, s_Actor->m_bIsBeingDragged ? 1 : 0, s_Actor->m_bEnabled ? 1 : 0);
    return s_Text;
}

std::string SdkWorld::DescribeTargets() const {
    std::string s_Text;
    size_t s_Count = 0;
    // Without a contract (a map swapped in offline) nobody is a target: then the first few people.
    const bool s_Any = std::none_of(m_NpcsById.begin(), m_NpcsById.end(), [](const auto& p_Npc) { return p_Npc.second && p_Npc.second->m_bContractTarget; });

    for (const auto& [s_Id, s_Npc] : m_NpcsById) {
        if (!s_Npc || (s_Any ? !s_Npc->m_bEnabled || s_Count >= 6 : !s_Npc->m_bContractTarget))
            continue;

        char s_One[64];
        std::snprintf(s_One, sizeof(s_One), " | %016llx %s ", static_cast<unsigned long long>(s_Id), ActorDown(s_Npc) ? "down" : "alive");
        s_Text += s_One + std::string(s_Npc->m_sActorName.c_str(), s_Npc->m_sActorName.size());
        ++s_Count;
    }

    return std::to_string(s_Count) + (s_Any ? " people, no targets" : " in the mission") + s_Text;
}

std::string SdkWorld::KillTest(uint64_t p_Id) {
    ZActor* s_Actor = FindNpc(p_Id);

    if (!s_Actor)
        return "no such NPC";

    TEntityRef<IItem> s_Item;
    TEntityRef<ZSetpieceEntity> s_Setpiece;
    Functions::ZActor_KillActor->Call(s_Actor, s_Item, s_Setpiece, static_cast<EDamageEvent>(2), static_cast<EDeathBehavior>(1));
    return std::string("called, ") + (ActorDown(s_Actor) ? "down" : "still up");
}

std::string SdkWorld::TakedownTest(int p_DamageEvent, int p_DeathBehavior) {
    ZActor* s_Actor = NearestNpc(nullptr);

    if (!s_Actor)
        return "takedown: no NPC";

    const std::string s_Before = DescribeNearestNpc();
    m_TakedownVictim = s_Actor;
    TEntityRef<IItem> s_Item;
    TEntityRef<ZSetpieceEntity> s_Setpiece;
    Functions::ZActor_KillActor->Call(s_Actor, s_Item, s_Setpiece, static_cast<EDamageEvent>(p_DamageEvent),
        static_cast<EDeathBehavior>(p_DeathBehavior));
    return "takedown: before " + s_Before + " | after " + DescribeVictim();
}

namespace {
// An engine struct built from its reflection data, so fields are found by name and the layout
// always matches the running game.
class ReflectedValue {
public:
    explicit ReflectedValue(const char* p_TypeName) {
        STypeID* s_Id = (*Globals::TypeRegistry)->GetTypeID(ZString(std::string_view(p_TypeName)));
        m_Id = s_Id;
        m_Type = s_Id ? s_Id->GetTypeInfo() : nullptr;

        if (!m_Type || !m_Type->IsClass() || !m_Type->m_pTypeFunctions)
            return;

        m_Data = _aligned_malloc(m_Type->m_nTypeSize, std::max<size_t>(16, m_Type->m_nTypeAlignment));
        std::memset(m_Data, 0, m_Type->m_nTypeSize);
        m_Type->m_pTypeFunctions->placementConstruct(m_Data);
    }

    ~ReflectedValue() {
        if (m_Data) {
            m_Type->m_pTypeFunctions->destruct(m_Data);
            _aligned_free(m_Data);
        }
    }

    ReflectedValue(const ReflectedValue&) = delete;
    ReflectedValue& operator=(const ReflectedValue&) = delete;

    bool Valid() const { return m_Data != nullptr; }
    void* Data() const { return m_Data; }
    STypeID* TypeId() const { return m_Id; }

    std::string FieldType(const char* p_Field) const {
        const auto* s_Class = reinterpret_cast<const IClassType*>(m_Type);

        for (uint16_t i = 0; m_Data && i < s_Class->m_nProperties; ++i) {
            const auto& s_Property = s_Class->m_pProperties[i];

            if (s_Property.m_pszPropertyName && std::strcmp(s_Property.m_pszPropertyName, p_Field) == 0) {
                const IType* s_Type = s_Property.m_propertyInfo.m_Type ? s_Property.m_propertyInfo.m_Type->GetTypeInfo() : nullptr;
                return s_Type && s_Type->pszTypeName ? s_Type->pszTypeName : "";
            }
        }

        return {};
    }

    template <class T>
    bool Set(const char* p_Field, const T& p_Value) {
        const auto* s_Class = reinterpret_cast<const IClassType*>(m_Type);

        for (uint16_t i = 0; m_Data && i < s_Class->m_nProperties; ++i) {
            const auto& s_Property = s_Class->m_pProperties[i];

            if (s_Property.m_pszPropertyName && std::strcmp(s_Property.m_pszPropertyName, p_Field) == 0) {
                const IType* s_FieldType = s_Property.m_propertyInfo.m_Type ? s_Property.m_propertyInfo.m_Type->GetTypeInfo() : nullptr;

                if (!s_FieldType || s_FieldType->m_nTypeSize != sizeof(T))
                    return false;

                std::memcpy(static_cast<uint8_t*>(m_Data) + s_Property.m_propertyInfo.m_nExtraData, &p_Value, sizeof(T));
                return true;
            }
        }

        return false;
    }

private:
    STypeID* m_Id = nullptr;
    IType* m_Type = nullptr;
    void* m_Data = nullptr;
};
}

uint64_t SdkWorld::NpcIdOf(ZActor* p_Actor) const {
    if (!p_Actor || !m_InScene || p_Actor == m_PartnerActor)
        return 0;

    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (!s_Ref || !s_Ref->GetType())
        return 0;

    const uint64_t s_Id = s_Ref->GetType()->m_nEntityID;
    const auto s_It = m_NpcsById.find(s_Id);
    return s_It != m_NpcsById.end() && s_It->second == p_Actor ? s_Id : 0;
}

bool SdkWorld::HitByOurPlayer(const void* p_HitInfo) const {
    // Where SHitInfo keeps m_rWeaponOwner, looked up once in the game's type registry.
    static int64_t s_Offset = -2;

    if (s_Offset == -2) {
        s_Offset = -1;
        STypeID* s_Id = (*Globals::TypeRegistry)->GetTypeID(ZString("SHitInfo"));
        const IType* s_Type = s_Id ? s_Id->GetTypeInfo() : nullptr;

        if (s_Type && s_Type->IsClass()) {
            const auto* s_Class = reinterpret_cast<const IClassType*>(s_Type);

            for (uint16_t i = 0; i < s_Class->m_nProperties; ++i) {
                const auto& s_Property = s_Class->m_pProperties[i];
                const IType* s_FieldType = s_Property.m_propertyInfo.m_Type ? s_Property.m_propertyInfo.m_Type->GetTypeInfo() : nullptr;

                if (s_Property.m_pszPropertyName && std::strcmp(s_Property.m_pszPropertyName, "m_rWeaponOwner") == 0 && s_FieldType &&
                    s_FieldType->m_nTypeSize == sizeof(ZEntityRef))
                    s_Offset = s_Property.m_propertyInfo.m_nExtraData;
            }
        }
    }

    auto s_Player = SDK()->GetLocalPlayer();

    if (s_Offset < 0 || !p_HitInfo || !s_Player)
        return false;

    ZEntityRef s_Owner;
    std::memcpy(&s_Owner, static_cast<const uint8_t*>(p_HitInfo) + s_Offset, sizeof(ZEntityRef));
    return s_Owner.GetEntity() && s_Owner.GetEntity() == s_Player.m_entityRef.GetEntity();
}

std::string SdkWorld::KnockOutTest(uint32_t p_DeathType, uint32_t p_DeathContext) {
    ZActor* s_Actor = NearestNpc(nullptr);

    if (!s_Actor)
        return "knockout: no NPC";

    m_TakedownVictim = s_Actor;
    const std::string s_Before = DescribeVictim();
    ReflectedValue s_Hit("SHitInfo");

    if (!s_Hit.Valid())
        return "knockout: SHitInfo isn't known";

    ZEntityRef s_Victim;
    s_Actor->GetID(s_Victim);
    ZEntityRef s_Owner;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Owner = s_Player.m_entityRef;

    const bool s_Ok = s_Hit.Set("m_rHitEntity", s_Victim) && s_Hit.Set("m_rWeaponOwner", s_Owner) &&
        s_Hit.Set("m_nDeathType", p_DeathType) && s_Hit.Set("m_nDeathContext", p_DeathContext);

    const bool s_Result = Hooks::ZActor_YouGotHit->Call(static_cast<IBaseCharacter*>(s_Actor), *static_cast<const SHitInfo*>(s_Hit.Data()));
    return std::string("knockout: fields ") + (s_Ok ? "set" : "NOT set") + ", hit returned " + (s_Result ? "true" : "false") +
        " | before " + s_Before + " | after " + DescribeVictim();
}

bool SdkWorld::PacifyForPartner(ZActor* p_Actor) {
    // A real knock-out: a hit with eDT_PACIFY, as from a thrown object, so the game has it
    // unconscious (not dead, no "non-target killed"). Its events are dropped like a kill's.
    NotePartnerVictim(p_Actor);
    g_Pacified.insert(p_Actor);
    CrashGuards::SetPuppet(p_Actor, false); // its AI back first, for the game's own knock-out handling

    ReflectedValue s_Hit("SHitInfo");

    if (!s_Hit.Valid())
        return false;

    ZEntityRef s_Victim;
    p_Actor->GetID(s_Victim);

    if (!s_Hit.Set("m_rHitEntity", s_Victim) || !s_Hit.Set("m_rWeaponOwner", m_Partner) ||
        !s_Hit.Set("m_nDeathType", static_cast<uint32_t>(EDeathType::eDT_PACIFY)) ||
        !s_Hit.Set("m_nDeathContext", static_cast<uint32_t>(EDeathContext::eDC_NOT_HERO)))
        return false;

    return Hooks::ZActor_YouGotHit->Call(static_cast<IBaseCharacter*>(p_Actor), *static_cast<const SHitInfo*>(s_Hit.Data()));
}

bool SdkWorld::KilledHere(uint64_t p_Id) const {
    const auto s_Actor = m_NpcsById.find(p_Id);

    if (s_Actor == m_NpcsById.end() || !s_Actor->second)
        return false;

    if (m_KilledHere.count(p_Id))
        return true;

    const auto s_Kill = m_KillEventsByName.find(s_Actor->second->m_sActorName.c_str());
    return s_Kill != m_KillEventsByName.end() && m_Now - s_Kill->second < 8.0;
}

void SdkWorld::NotePacified(const std::string& p_EventJson, bool p_Pacified) {
    const std::string c_Key = "\"ActorName\":\"";

    const size_t s_At = p_EventJson.find(c_Key);

    if (s_At == std::string::npos)
        return;

    const size_t s_Start = s_At + c_Key.size();
    const std::string s_Name = p_EventJson.substr(s_Start, p_EventJson.find('"', s_Start) - s_Start);

    if (!p_Pacified)
        m_KillEventsByName[s_Name] = m_Now;

    // The event names the NPC only by name, and many share theirs ("John Doe"): of those, the one
    // that just went down (a knock-out) or lay knocked out (a kill), nearest our 47 (whose doing it
    // nearly always is).
    coop::Transform s_Local;
    const bool s_HaveLocal = GetLocalAvatar(s_Local);
    ZActor* s_Best = nullptr;
    float s_BestDistance = 1e9f;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        if (!s_Actor || s_Name != s_Actor->m_sActorName.c_str() || !s_Actor->IsDead())
            continue;

        if (g_Pacified.contains(s_Actor) == p_Pacified)
            continue;

        coop::Transform s_Xf;
        ZEntityRef s_Ref;
        s_Actor->GetID(s_Ref);
        const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();
        const float s_Distance = s_Spatial && s_HaveLocal ? coop::Distance(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos, s_Local.pos) : 1e8f;

        if (s_Distance < s_BestDistance) {
            s_Best = s_Actor;
            s_BestDistance = s_Distance;
        }
    }

    if (!s_Best)
        return;

    if (p_Pacified)
        g_Pacified.insert(s_Best);
    else
        g_Pacified.erase(s_Best);
}

bool SdkWorld::SharedName(const std::string& p_Name) const {
    if (p_Name.empty())
        return true;

    int s_Count = 0;

    for (const auto& [s_Id, s_Actor] : m_NpcsById)
        if (s_Actor && p_Name == s_Actor->m_sActorName.c_str() && ++s_Count > 1)
            return true;

    return p_Name == "John Doe" || p_Name == "Jane Doe";
}

void SdkWorld::NotePartnerVictim(ZActor* p_Actor) {
    const std::string s_Name = p_Actor->m_sActorName.c_str();

    // A name of its own picks out this NPC's events for good. A shared one, only the next event
    // with it (its own Kill or Pacify, a moment later).
    if (!SharedName(s_Name))
        m_PartnerKills.insert(s_Name);
    else
        m_PendingSharedKills.emplace_back(s_Name, m_Now + 3.0);
}

void SdkWorld::AddPartnerKillKey(const std::string& p_Key, const std::string& p_EventJson) {
    std::string s_Name;
    coop::GameEvents::String(p_EventJson, "ActorName", s_Name);

    // A shared name's repository id is shared too (the crowd's), so it isn't kept.
    for (auto s_It = m_PendingSharedKills.begin(); s_It != m_PendingSharedKills.end(); ++s_It) {
        if (s_It->first == s_Name) {
            m_PendingSharedKills.erase(s_It);
            return;
        }
    }

    if (!p_Key.empty())
        m_PartnerKills.insert(p_Key);
}

std::string SdkWorld::DescribeVictim() const {
    ZActor* s_Actor = m_TakedownVictim;

    if (!s_Actor)
        return "no victim";

    char s_Text[200];
    std::snprintf(s_Text, sizeof(s_Text), "%s: alive=%d dead=%d pacified=%d dragged=%d enabled=%d", s_Actor->m_sActorName.c_str(),
        s_Actor->IsAlive() ? 1 : 0, s_Actor->IsDead() ? 1 : 0, s_Actor->IsPacified() ? 1 : 0, s_Actor->m_bIsBeingDragged ? 1 : 0,
        s_Actor->m_bEnabled ? 1 : 0);
    return s_Text;
}

std::string SdkWorld::DumpBones(size_t p_Bytes) const {
    std::string s_Out;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Out += BoneProbe::Dump("47", s_Player.m_pInterfaceRef, p_Bytes);

    s_Out += BoneProbe::Dump("stand-in", m_PartnerActor, p_Bytes);

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        if (s_Entry.m_pInterfaceRef && s_Entry.m_pInterfaceRef != m_PartnerActor && s_Entry.m_pInterfaceRef->m_bEnabled) {
            s_Out += BoneProbe::Dump("npc", s_Entry.m_pInterfaceRef, p_Bytes);
            break;
        }
    }

    return s_Out;
}

std::string SdkWorld::DescribeCamera() const {
    const auto s_Camera = Functions::GetCurrentCamera->Call();

    if (!s_Camera)
        return "null";

    const SMatrix s_M = s_Camera->GetObjectToWorldMatrix();
    char s_Text[320];
    std::snprintf(s_Text, sizeof(s_Text),
        "{\"pos\":[%.2f,%.2f,%.2f],\"x\":[%.3f,%.3f,%.3f],\"y\":[%.3f,%.3f,%.3f],\"z\":[%.3f,%.3f,%.3f]}",
        s_M.Trans.x, s_M.Trans.y, s_M.Trans.z, s_M.XAxis.x, s_M.XAxis.y, s_M.XAxis.z, s_M.YAxis.x, s_M.YAxis.y,
        s_M.YAxis.z, s_M.ZAxis.x, s_M.ZAxis.y, s_M.ZAxis.z);
    return s_Text;
}

std::string SdkWorld::StandInTest(const std::string& p_What) {
    if (!m_PartnerActor || !m_Partner)
        return "standin: none";

    // IActor (at ZActor +0x2E8): +0x08 enables, +0x10 disables (ZActorPickerEffectState, 3.280.0).
    using Fn = void (*)(void*);
    auto* s_Actor = reinterpret_cast<uint8_t*>(m_PartnerActor) + 0x2E8;
    void** s_Table = *reinterpret_cast<void***>(s_Actor);

    if (p_What == "disable" && m_PartnerActor->m_bEnabled)
        reinterpret_cast<Fn>(s_Table[2])(s_Actor);
    else if (p_What == "enable" && !m_PartnerActor->m_bEnabled)
        reinterpret_cast<Fn>(s_Table[1])(s_Actor);
    else if (p_What == "visible")
        m_Partner.SetProperty("m_bVisible", true);
    else if (p_What == "invisible")
        m_Partner.SetProperty("m_bVisible", false);

    return "standin " + p_What + ": " + DescribePartner();
}

bool SdkWorld::GetLocalSkeleton(std::vector<int16_t>& p_Out) {
    void* s_Ours = nullptr;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Ours = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();

    const uint32_t s_Bones = PoseHook::SourceBoneCount();

    if (!m_InScene || !s_Ours || s_Bones < 2)
        return false;

    // Looked for again only when our rig changes (an outfit can bring another).
    const void* s_Rig = *reinterpret_cast<void* const*>(static_cast<const uint8_t*>(s_Ours) + 0x50);

    if (s_Rig != m_LocalParentsRig || s_Bones != m_LocalParentsBones) {
        m_LocalParentsRig = s_Rig;
        m_LocalParentsBones = s_Bones;
        m_LocalParents.clear();
        const auto s_Found = RigScan::FindParents(s_Ours, s_Bones);

        if (!s_Found.empty())
            for (const int32_t s_Parent : s_Found[0].parents)
                m_LocalParents.push_back(static_cast<int16_t>(s_Parent));
    }

    p_Out = m_LocalParents;
    return !p_Out.empty();
}

void SdkWorld::SetRemoteSkeleton(const std::vector<int16_t>& p_Parents) {
    m_RemoteParents.assign(p_Parents.begin(), p_Parents.end());

    // Matched again (hidden meanwhile) as soon as their poses are in it.
    if (m_PartnerActor) {
        ResetPartnerRig(0.05);
        m_SkeletonRematches = 0;
    }

    if (m_Trace)
        m_Trace("partner: their 47's skeleton arrived (" + std::to_string(p_Parents.size()) + " bones)");
}

std::string SdkWorld::DumpRemoteBones(size_t p_Count) const {
    std::string s_Out;

    for (size_t i = 0; i < m_RemoteBones.size() && i < p_Count; ++i) {
        char s_Line[160];
        std::snprintf(s_Line, sizeof(s_Line), "remote %2zu %7.3f %7.3f %7.3f %7.3f  pos %7.3f %7.3f %7.3f\n", i, m_RemoteBones[i].rot[0],
            m_RemoteBones[i].rot[1], m_RemoteBones[i].rot[2], m_RemoteBones[i].rot[3], m_RemoteBones[i].pos[0], m_RemoteBones[i].pos[1],
            m_RemoteBones[i].pos[2]);
        s_Out += s_Line;
    }

    return s_Out;
}

std::string SdkWorld::DescribeStandIn() const {
    if (!m_InScene)
        return "not in a mission";

    if (!m_PartnerEnabled)
        return "turned off (test channel)";

    char s_Text[160];
    const double s_PositionAge = m_PartnerWantedTime > 0.0 ? m_Now - m_PartnerWantedTime : -1.0;

    if (!m_Partner) {
        if (m_PartnerSpawnFailed)
            return "couldn't be shown: " + m_SpawnFailure;

        if (s_PositionAge < 0.0)
            return "not shown: no position from the partner yet";

        std::snprintf(s_Text, sizeof(s_Text), " (%.0f s; their last position %.1f s ago)", m_SpawnWait ? m_Now - m_SpawnWaitSince : 0.0, s_PositionAge);
        return std::string("not shown yet, waiting for ") + (m_SpawnWait ? m_SpawnWait : "the next position") + s_Text;
    }

    std::string s_Out = m_PartnerHidden ? "hidden (partner away or loading)" : m_RigHidden ? "hidden while its skeleton is matched" : "shown";
    coop::Vec3 s_At;
    coop::Transform s_Local;
    const bool s_Distance = GetPartnerPosition(s_At) && GetLocalAvatar(s_Local);

    std::snprintf(s_Text, sizeof(s_Text), ", %.0f m away, position %.1f s ago, pose %s, skeleton %s%s, wears ", s_Distance ? coop::Distance(s_At, s_Local.pos) : -1.f,
        s_PositionAge, PartnerPosed() ? "arriving" : "none", m_PartnerRig == 1 ? (m_BoneMap.empty() ? "same" : "matched") : "not matched",
        m_RemoteParents.empty() ? "" : " (sent)");
    return s_Out + s_Text + (m_StandInWears.empty() ? std::string("?") : m_StandInWears);
}

std::string SdkWorld::DescribePartner() const {
    if (!m_PartnerActor)
        return "none";

    const int32_t s_Tension = CrashGuards::TensionOf(m_PartnerActor->m_pKnowledge);

    char s_Text[512];
    std::snprintf(s_Text, sizeof(s_Text),
        "anim=%p enabled=%d activated=%d alive=%d dead=%d hidden=%d outfit=%s tension=%d icon=%d enforcer=%d%d%d "
        "muted_lines=%u/%u calmed=%u highest_wanted=%d no_close_combat=%d no_drag=%d pose_updates=%llu skipped_thinks=%u puppets=%zu",
        static_cast<void*>(m_PartnerActor->m_pAnimatedActor),
        m_PartnerActor->m_bEnabled ? 1 : 0, m_PartnerActor->m_bActorActivated ? 1 : 0,
        m_PartnerActor->IsAlive() ? 1 : 0, m_PartnerActor->IsDead() ? 1 : 0, m_PartnerActor->m_bBodyHidden ? 1 : 0,
        m_PartnerActor->m_OutfitRepositoryID.ToString().c_str(), s_Tension, m_PartnerActor->m_bHasAIIcon ? 1 : 0,
        m_PartnerActor->m_bIsActiveEnforcer ? 1 : 0, m_PartnerActor->m_bIsPotentialEnforcer ? 1 : 0,
        m_PartnerActor->m_bIsDynamicEnforcer ? 1 : 0, CrashGuards::MutedLines(), CrashGuards::AllLines(), CrashGuards::Calmed(), CrashGuards::HighestWanted(),
        m_PartnerActor->m_bUnk38 ? 1 : 0, m_PartnerActor->m_bUnk39 ? 1 : 0, static_cast<unsigned long long>(PoseHook::TargetCalls()), CrashGuards::SkippedThinks(), CrashGuards::PuppetCount());
    return s_Text;
}

coop::Transform SdkWorld::BesideUs(const coop::Transform& p_Sent) {
    coop::Transform s_Ours;

    if (!GetLocalAvatar(s_Ours))
        return p_Sent;

    const float s_Dt = m_StepAsideAt < 0.0 ? 0.f : static_cast<float>(m_Now - m_StepAsideAt);
    m_StepAsideAt = m_Now;
    coop::Transform s_Out = p_Sent;
    s_Out.pos = m_StepAside.Place(s_Ours, p_Sent.pos, s_Dt, [&](coop::Vec3 p_Place) { return CanStandAt(s_Ours.pos, p_Place); });
    const bool s_Stepped = coop::Distance(s_Out.pos, p_Sent.pos) > 0.1f;

    if (s_Stepped != m_SteppedAside) {
        m_SteppedAside = s_Stepped;

        if (m_Trace)
            m_Trace(s_Stepped ? "partner: on our spot, shown beside us" : "partner: shown where they are again");
    }

    return s_Out;
}

// No wall on the way there, and something to stand on.
bool SdkWorld::CanStandAt(coop::Vec3 p_From, coop::Vec3 p_Place, std::string* p_Why) const {
    if (!Globals::CollisionManager || !*Globals::CollisionManager)
        return true;

    // (Its answer is whether it hit: m_bHasHit isn't where the SDK has it in 3.300.1.)
    const auto s_Hit = [](coop::Vec3 p_A, coop::Vec3 p_B, coop::Vec3& p_At) {
        ZRayQueryInput s_Input {
            .m_vFrom = float4(p_A.x, p_A.y, p_A.z, 1.f),
            .m_vTo = float4(p_B.x, p_B.y, p_B.z, 1.f),
            .m_nRayFilter = static_cast<uint32>(ERayLayer::eRayLayer_COLLIDE_WITH_STATIC), // walls and floors, not the two 47s
        };
        ZRayQueryOutput s_Output {};

        if (!(*Globals::CollisionManager)->RayCastClosestHit(s_Input, &s_Output))
            return false;

        p_At = { s_Output.m_vPosition.x, s_Output.m_vPosition.y, s_Output.m_vPosition.z };
        return true;
    };

    coop::Vec3 s_At;
    const coop::Vec3 s_Side = p_Place - p_From;
    const coop::Vec3 s_Chest { 0.f, 0.f, 1.1f };

    // From the edge of our own 47, to an arm past theirs.
    if (s_Hit(p_From + s_Side * 0.45f + s_Chest, p_From + s_Side * 1.35f + s_Chest, s_At)) {
        if (p_Why)
            *p_Why += " something " + std::to_string(coop::Distance(s_At, p_From + s_Chest)) + " m off;";

        return false;
    }

    const bool s_Floor = s_Hit(p_Place + coop::Vec3 { 0.f, 0.f, 0.7f }, p_Place - coop::Vec3 { 0.f, 0.f, 0.5f }, s_At);

    if (p_Why)
        *p_Why += s_Floor ? " floor " + std::to_string(s_At.z - p_From.z) + " m up;" : std::string(" no floor;");

    return s_Floor;
}

std::string SdkWorld::RoomTest() const {
    coop::Transform s_Ours;

    if (!GetLocalAvatar(s_Ours))
        return "no 47";

    std::string s_Text;

    for (int i = 0; i < 8; ++i) {
        const float s_Turn = 0.785398f * static_cast<float>(i);
        const coop::Vec3 s_Side { std::cos(s_Turn), std::sin(s_Turn), 0.f };
        std::string s_Why;
        const bool s_Free = CanStandAt(s_Ours.pos, s_Ours.pos + s_Side * coop::StepAside::c_Room, &s_Why);
        s_Text += " | " + std::to_string(i * 45) + (s_Free ? " free" : " no") + s_Why;
    }

    return s_Text;
}

// Zoomed in with the partner's 47 right before the scope: it would fill it.
void SdkWorld::KeepOutOfSight(coop::Vec3 p_Feet) {
    bool s_Blocks = false;
    coop::Sight s_Sight;
    SVector3 s_Origin, s_Dir;

    if (GetLocalSight(s_Sight) && SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f, m_ViewHeight * 0.5f), s_Origin, s_Dir))
        s_Blocks = coop::BlocksSight({ s_Origin.x, s_Origin.y, s_Origin.z }, s_Sight.forward, p_Feet, m_InOurSight);

    // Now and then again while hidden: it may have been handed something meanwhile.
    if (s_Blocks == m_InOurSight && (!s_Blocks || m_Now < m_SightCheckAt))
        return;

    if (s_Blocks != m_InOurSight && m_Trace)
        m_Trace(s_Blocks ? "partner: before our scope, not drawn" : "partner: out of our scope's way, drawn again");

    m_InOurSight = s_Blocks;
    m_SightCheckAt = m_Now + 0.5;
    ShowStandInBody(!s_Blocks);
}

void SdkWorld::ShowStandInBody(bool p_Shown) {
    // (Its skeleton not matched yet: hidden for that, and shown when it is.)
    if (m_Partner && !(p_Shown && m_RigHidden))
        m_Partner.SetProperty("m_bVisible", p_Shown);

    for (StandInSlot* s_Slot : { &m_HandSlot, &m_BackSlot }) {
        if (!s_Slot->item)
            continue;

        auto* s_Item = s_Slot->item.m_entityRef.QueryInterface<ZHM5Item>();

        if (s_Item && s_Item->m_rGeomentity.m_entityRef)
            s_Item->m_rGeomentity.m_entityRef.SetProperty("m_bVisible", p_Shown);

        if (s_Item && s_Item->m_pGeomEntity.m_entityRef)
            s_Item->m_pGeomEntity.m_entityRef.SetProperty("m_bVisible", p_Shown);
    }
}

void SdkWorld::ShowRemoteAvatar(const coop::Transform& p_Sent) {
    if (!m_InScene || !m_PartnerEnabled)
        return;

    const coop::Transform p_Xf = BesideUs(p_Sent);

    // Never an enforcer: in the partner's disguise the stand-in counted as one for that outfit
    // and saw through ours. The game may set these again, so every frame.
    if (m_PartnerActor) {
        m_PartnerActor->m_bIsActiveEnforcer = false;
        m_PartnerActor->m_bIsPotentialEnforcer = false;
        m_PartnerActor->m_bIsDynamicEnforcer = false;
        m_PartnerActor->m_bActiveSentry = false;
        // Close combat (Subdue, Snap Neck, Push) and Drag blocked, the bits the game's own
        // ZActorPickerEffectState sets (m_bBlockCloseCombat, m_bBlockDrag): no prompt on it.
        m_PartnerActor->m_bUnk38 = true;
        m_PartnerActor->m_bUnk39 = true;
        // Its reasoning off once its AI has set itself up as a calm, living NPC (2 s after it shows).
        CrashGuards::SetKnowledge(m_PartnerActor->m_pKnowledge, m_Now - m_PartnerShownTime < 2.0);
    }


    m_PartnerSentXf = p_Sent;
    m_HasPartnerSentXf = true;

    // Horizontal speed, smoothed over a few frames, picks walk / jog / sprint.
    if (m_PartnerWantedTime > 0.0 && m_Now > m_PartnerWantedTime) {
        const float s_Dt = static_cast<float>(m_Now - m_PartnerWantedTime);
        const float s_Dx = p_Xf.pos.x - m_PartnerWanted.x, s_Dy = p_Xf.pos.y - m_PartnerWanted.y;
        const float s_Speed = std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy) / s_Dt;
        const float s_Blend = std::min(1.f, s_Dt / 0.3f);
        m_PartnerSpeed += (std::min(s_Speed, 15.f) - m_PartnerSpeed) * s_Blend;

        if (s_Speed < 15.f) {
            m_PartnerVelocity.x += (s_Dx / s_Dt - m_PartnerVelocity.x) * s_Blend;
            m_PartnerVelocity.y += (s_Dy / s_Dt - m_PartnerVelocity.y) * s_Blend;
        }
    }

    m_PartnerWanted = p_Xf.pos;
    m_PartnerWantedTime = m_Now;

    if (!m_Partner) {
        if (m_PartnerSpawnFailed)
            return;

        const Spawn s_Result = SpawnPartner(p_Xf);

        if (s_Result != Spawn::Done) {
            m_PartnerSpawnFailed = s_Result == Spawn::Failed;
            return;
        }

        m_PartnerShownTime = m_Now;
    }

    if (m_PartnerHidden) {
        // Back from a leave: show the stand-in again, where the partner is now.
        if (auto* s_Spatial = m_Partner.QueryInterface<ZSpatialEntity>())
            s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Xf));

        if (m_Trace)
            m_Trace("partner: showing again");

        m_StandInChangedAt = m_Now;

        m_Partner.SetProperty("m_bVisible", true);
        m_PartnerHidden = false;
        m_RigHidden = false; // hidden again at once if its skeleton isn't matched yet
        m_PartnerShownTime = m_Now;
        m_InOurSight = false;
    }

    KeepOutOfSight(p_Xf.pos);

    // Only when it isn't already there. The stand-in is still an NPC, and its own AI would walk it
    // off (away from a body, say), so this compares with where it actually is.
    auto* s_Spatial = m_Partner.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return;

    const coop::Transform s_Now = ToTransform(s_Spatial->GetObjectToWorldMatrix());

    // With the partner's skeleton pose arriving, the stand-in is placed exactly where the
    // partner is and moves like them; the AI must not walk it anywhere.
    if (PartnerPosed()) {
        if (m_Puppet.Attached())
            m_Puppet.Pause();
    }
    else if (m_PuppetMode && m_Now - m_PartnerShownTime > 1.5) {
        if (!m_Puppet.Attached() && !m_PuppetFailed) {
            if (m_PuppetRequestStart < 0.0)
                m_PuppetRequestStart = m_Now;

            const auto s_Load = m_Puppet.Request(m_Trace);

            if (s_Load == PartnerPuppet::Load::Ready)
                m_PuppetFailed = !m_Puppet.Attach(m_Partner, p_Xf, m_Trace);
            else if (s_Load == PartnerPuppet::Load::Failed || m_Now - m_PuppetRequestStart > 15.0)
                m_PuppetFailed = true;
        }

        if (m_Puppet.Attached()) {
            // Characters face their local -Y; look 10 m ahead at head height.
            const DirectX::XMVECTOR s_Q = DirectX::XMVectorSet(p_Xf.rot.x, p_Xf.rot.y, p_Xf.rot.z, p_Xf.rot.w);
            DirectX::XMFLOAT3 s_Fwd;
            DirectX::XMStoreFloat3(&s_Fwd, DirectX::XMVector3Rotate(DirectX::XMVectorSet(0.f, -1.f, 0.f, 0.f), s_Q));
            const coop::Vec3 s_Look { p_Xf.pos.x + 10.f * s_Fwd.x, p_Xf.pos.y + 10.f * s_Fwd.y, p_Xf.pos.z + 1.6f };
            m_Puppet.Resume();
            const bool s_Promoted = m_Puppet.Steer(p_Xf, m_PartnerVelocity, s_Now.pos, s_Look, m_Now);

            if (m_Now < m_TrackUntil) {
                if (FILE* s_File = std::fopen(m_TrackPath.c_str(), "a")) {
                    const coop::Vec3 s_Goal = m_Puppet.Goal();
                    std::fprintf(s_File, "%.3f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%d\n", m_Now - m_TrackStart, p_Xf.pos.x,
                        p_Xf.pos.y, s_Now.pos.x, s_Now.pos.y, s_Goal.x, s_Goal.y, m_PartnerSpeed, s_Promoted ? 1 : 0, m_Puppet.SpeedLevel());
                    std::fclose(s_File);
                }
            }

            // A big gap (a vault, a ladder, lag) is closed by teleporting, and one it doesn't close by
            // walking: a sniper's nest, a roof or a pipe has no floor the AI knows its way on.
            const float s_Gap = coop::Distance(p_Xf.pos, s_Now.pos);

            if (s_Gap < (m_PartnerSpeed < 0.2f ? 0.4f : 2.f))
                m_SteerFineAt = m_Now;

            const bool s_Late = m_Now - m_SteerFineAt > 1.5;

            // Standing where its AI won't stay (it went off again right after): held there until the
            // partner moves on.
            if (s_Late && m_PartnerSpeed < 0.2f) {
                m_SteerHeld = true;
                m_SteerHeldAt = p_Xf.pos;
            }
            else if (m_SteerHeld && (m_PartnerSpeed > 0.5f || coop::Distance(p_Xf.pos, m_SteerHeldAt) > 0.5f)) {
                m_SteerHeld = false;
            }

            if (s_Gap > 8.f || s_Late || (m_SteerHeld && s_Gap > 0.05f))
                s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Xf));

            return;
        }
    }

    // Test channel: where it was asked to be and where it actually is, every frame.
    if (m_Now < m_TrackUntil) {
        if (FILE* s_File = std::fopen(m_TrackPath.c_str(), "a")) {
            std::fprintf(s_File, "%.4f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d\n", m_Now - m_TrackStart, p_Xf.pos.x, p_Xf.pos.y, p_Xf.pos.z,
                s_Now.pos.x, s_Now.pos.y, s_Now.pos.z, PartnerPosed() ? 1 : 0);
            std::fclose(s_File);
        }
    }

    if (coop::Distance(p_Xf.pos, s_Now.pos) < 0.01f && coop::AngleBetween(p_Xf.rot, s_Now.rot) < 0.005f)
        return;

    s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Xf));
}

void SdkWorld::HideRemoteAvatar() {
    if (!m_Partner || m_PartnerHidden)
        return;

    // Only made invisible, in place. Each of these crashed the game within a second (tested in
    // Paris, 3.280.0): deleting the live actor, teleporting it far outside the map, Deactivate().
    if (m_Trace)
        m_Trace("partner: hiding");

    // Stop posing it first: a restart tears the actor down (m_pAnimatedActor goes null) and the
    // game then crashed reading through it (HITMAN3+0x16acc2 / +0x177ad0, 3.280.0).
    PoseHook::SetTarget(nullptr);
    PoseHook::ClearTargetPose();
    m_PartnerHidden = true;
    m_StandInChangedAt = m_Now;

    if (!m_PartnerActor || !m_PartnerActor->m_pAnimatedActor) {
        if (m_Trace)
            m_Trace("partner: being torn down, left alone");
        return;
    }

    m_Partner.SetProperty("m_bVisible", false);

    if (m_Trace)
        m_Trace("partner: hidden");
}

void SdkWorld::SetRemoteOutfit(const coop::OutfitDesc& p_Outfit) {
    m_PartnerOutfit = p_Outfit;
    m_HasPartnerOutfit = true;

    if (m_PartnerActor)
        ApplyPartnerOutfit();
}

// Mirrors Assets::EquipOutfit from the SDK: temporarily point the kit's "Actor" variations at
// the "HeroA" ones so the stand-in wears the outfit with 47's head, then restore them.
const TEntityRef<ZGlobalOutfitKit>* SdkWorld::FindOutfitKit(const std::string& p_RepositoryId) {
    if (p_RepositoryId.empty())
        return nullptr;

    const auto s_It = Globals::ContentKitManager->m_repositoryGlobalOutfitKits.find(ZRepositoryID(ZString(p_RepositoryId)));
    return s_It == Globals::ContentKitManager->m_repositoryGlobalOutfitKits.end() ? nullptr : &s_It->second;
}

// What the stand-in actually wears. 47's own suits are player outfits: an NPC wearing one crashes
// the game as soon as it reacts to something (it looks for NPC data those suits don't have; seen
// in Paris, 3.280.0, within seconds of a kill near the stand-in). So for those, the stand-in wears
// the mission's most common civilian outfit instead, still with 47's head. Disguises taken from
// NPCs are NPC outfits and are worn as they are.
coop::OutfitDesc SdkWorld::StandInOutfit(const coop::OutfitDesc& p_Wanted) {
    const auto* s_Wanted = FindOutfitKit(p_Wanted.repositoryId);

    if (s_Wanted && s_Wanted->m_pInterfaceRef && (!s_Wanted->m_pInterfaceRef->m_bIsHitmanSuit || m_HeroSuitStandIn))
        return p_Wanted;

    // Looked for at most once a second while there is none: a mission that starts with no NPC in it
    // (Hawke's Bay) searched, and logged, every frame.
    if (!m_HasCivilianOutfit && m_Now - m_CivilianSearchAt >= 1.0) {
        m_CivilianSearchAt = m_Now;
        std::unordered_map<ZGlobalOutfitKit*, std::pair<int, ZActor*>> s_Counts;
        const auto Count = [&](ZActor* s_Actor, bool p_EnabledOnly) {
            ZGlobalOutfitKit* s_Kit = s_Actor ? s_Actor->m_rOutfit.m_pInterfaceRef : nullptr;

            if (!s_Kit || s_Actor == m_PartnerActor || (p_EnabledOnly && !s_Actor->m_bEnabled) || s_Kit->m_bIsHitmanSuit)
                return;

            // Civilian outfits first; any other NPC outfit only if the mission has no civilians,
            // because an NPC in one of 47's suits crashes the game when it sees a kill.
            const bool s_Civilian = s_Kit->m_eActorType == EActorType::eAT_Civilian && !s_Kit->m_bWeaponsAllowed;
            auto& s_Count = s_Counts[s_Kit];
            s_Count.first += s_Civilian ? 1000 : 1;
            s_Count.second = s_Actor;
        };

        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors)
            Count(s_Entry.m_pInterfaceRef, true);

        // None in the mission yet (Hawke's Bay starts empty, 35 waiting to come in): any of the
        // mission's actors, in or not.
        if (s_Counts.empty())
            for (const auto& s_Ref : Globals::ActorManager->m_aActors)
                Count(s_Ref.m_pInterfaceRef, false);

        int s_BestScore = -1;

        for (const auto& [s_Kit, s_Count] : s_Counts) {
            // Prefer outfits 47 can wear: they have the HeroA variations that carry his head.
            const int s_Score = s_Count.first + (s_Kit->m_bHeroDisguiseAvailable ? 100000 : 0);

            if (s_Score > s_BestScore) {
                s_BestScore = s_Score;
                m_CivilianOutfit.repositoryId = OutfitKitToRepositoryId(s_Kit);
                m_CivilianOutfit.charset = s_Count.second->m_nOutfitCharset;
                m_CivilianOutfit.variation = 0; // the first variation is the one with a 47 version
            }
        }

        m_HasCivilianOutfit = s_BestScore >= 0 && !m_CivilianOutfit.repositoryId.empty();

        if (m_Trace && (m_HasCivilianOutfit || !m_CivilianNoneTold)) {
            m_CivilianNoneTold = !m_HasCivilianOutfit;
            m_Trace("partner: stand-in outfit for 47's suits: " + (m_HasCivilianOutfit ? m_CivilianOutfit.repositoryId : "none found (looking again every second)"));
        }
    }

    return m_HasCivilianOutfit ? m_CivilianOutfit : p_Wanted;
}

void SdkWorld::ApplyPartnerOutfit() {
    const coop::OutfitDesc s_Use = StandInOutfit(m_PartnerOutfit);
    const auto* s_KitPtr = FindOutfitKit(s_Use.repositoryId);

    if (!s_KitPtr) {
        Logger::Warn("[HitmanCoop] Partner outfit {} is not known here.", s_Use.repositoryId);
        m_StandInWears += " (partner's " + s_Use.repositoryId + " not known here)";
        return;
    }

    const TEntityRef<ZGlobalOutfitKit>& s_KitRef = *s_KitPtr;
    ZGlobalOutfitKit* s_Kit = s_KitRef.m_pInterfaceRef;

    if (!s_Kit || s_Use.charset < 0 || static_cast<size_t>(s_Use.charset) >= s_Kit->m_aCharSets.size())
        return;

    ZOutfitVariationCollection* s_Collection = s_Kit->m_aCharSets[s_Use.charset].m_pInterfaceRef;

    if (!s_Collection)
        return;

    auto* s_ActorType = &s_Collection->m_aCharacters[static_cast<size_t>(ECharSetCharacterType::ECSCT_Actor)];
    auto* s_HeroType = &s_Collection->m_aCharacters[static_cast<size_t>(ECharSetCharacterType::ECSCT_HeroA)];

    // Only the variations that have a 47 version get his head; NPCs often wear later ones.
    int s_Variation = s_Use.variation;

    if (s_HeroType->m_pInterfaceRef && s_HeroType->m_pInterfaceRef->m_aVariations.size() > 0 &&
        static_cast<size_t>(s_Variation) >= s_HeroType->m_pInterfaceRef->m_aVariations.size())
        s_Variation = 0;

    std::vector<ZRuntimeResourceID> s_Original;

    const bool s_UseHero = s_ActorType->m_pInterfaceRef && s_HeroType->m_pInterfaceRef;

    if (s_UseHero) {
        auto& s_ActorVariations = s_ActorType->m_pInterfaceRef->m_aVariations;
        const auto& s_HeroVariations = s_HeroType->m_pInterfaceRef->m_aVariations;
        const size_t s_Count = std::min(s_ActorVariations.size(), s_HeroVariations.size());

        for (const auto& s_Variation : s_ActorVariations)
            s_Original.push_back(s_Variation.m_pInterfaceRef ? s_Variation.m_pInterfaceRef->m_Outfit : ZRuntimeResourceID {});

        for (size_t i = 0; i < s_Count; ++i) {
            if (s_ActorVariations[i].m_pInterfaceRef && s_HeroVariations[i].m_pInterfaceRef)
                s_ActorVariations[i].m_pInterfaceRef->m_Outfit = s_HeroVariations[i].m_pInterfaceRef->m_Outfit;
        }
    }

    // Never one of 47's suits (see StandInOutfit): keep what it wears.
    if (s_Kit->m_bIsHitmanSuit && !m_HeroSuitStandIn) {
        if (m_Trace)
            m_Trace("partner: no NPC outfit to stand in for 47's suit here, keeping the current one");

        return;
    }

    Functions::ZActor_SetOutfit->Call(m_PartnerActor, s_KitRef, s_Use.charset, s_Variation, false);
    m_StandInWears = s_Use.repositoryId;

    // A player looked for 47 in his suit and took the stand-in for one of the crowd: told once a
    // mission.
    if (m_HasPartnerOutfit && s_Use.repositoryId != m_PartnerOutfit.repositoryId && !m_ToldCivilianStandIn) {
        m_ToldCivilianStandIn = true;
        Notify(m_PartnerName + " is in one of 47's suits: here they show in a local outfit with 47's face. Their purple marker "
            "shows who they are.");
    }

    // Matched again for the new body (see CheckPartnerSkeleton), hidden meanwhile.
    ResetPartnerRig(0.5);
    m_SkeletonRematches = 0;

    if (!s_Original.empty()) {
        auto& s_ActorVariations = s_ActorType->m_pInterfaceRef->m_aVariations;

        for (size_t i = 0; i < std::min(s_ActorVariations.size(), s_Original.size()); ++i) {
            if (s_ActorVariations[i].m_pInterfaceRef)
                s_ActorVariations[i].m_pInterfaceRef->m_Outfit = s_Original[i];
        }
    }
}

void SdkWorld::ResetPartnerRig(double p_CheckIn) {
    // Not even one more frame with the old match on the new body.
    PoseHook::ClearTargetPose();
    m_PartnerRig = 0;
    m_PartnerRigCheckAt = m_Now + p_CheckIn;
    m_RigParents.clear();
    m_BoneMap.clear();
    PoseHook::SetTargetMap({});
    PoseHook::SetTargetMask({});
}

void SdkWorld::CheckPartnerSkeleton() {
    if (!m_PartnerActor || m_PartnerRig != 0 || m_Now < m_PartnerRigCheckAt)
        return;

    // Decided by the two skeletons' layouts (their parent tables), never by comparing poses: those
    // differ whenever the two are doing different things, and 0.5.1 waited for them to match,
    // leaving the stand-in to its own AI meanwhile (it yelled, fled and snapped back).
    const uint32_t s_TargetBones = PoseHook::TargetBoneCount();
    const uint32_t s_SourceBones = PoseHook::SourceBoneCount();
    void* s_Ours = nullptr;

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Ours = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();

    // The partner's own skeleton when they sent it (and their poses are in that layout yet);
    // else ours, as before they could send it.
    const bool s_HaveRemote = !m_RemoteParents.empty();

    if (s_HaveRemote && m_RemoteParents.size() != m_RemoteBones.size() && m_Now - m_PartnerRigCheckAt < 2.0)
        return;

    if (s_TargetBones > 1 && (s_HaveRemote || (s_SourceBones > 1 && s_Ours))) {
        const auto s_Theirs = RigScan::FindParents(AnimatorOf(m_PartnerActor), s_TargetBones);
        std::vector<RigScan::Found> s_Hero;

        if (s_HaveRemote)
            s_Hero.push_back({ "sent by the partner", m_RemoteParents, 2 });
        else
            s_Hero = RigScan::FindParents(s_Ours, s_SourceBones);

        if (!s_Theirs.empty() && !s_Hero.empty()) {
            // NPC skeletons lack one of 47's bones (26), so every later bone was one index off and
            // limbs got their neighbours' poses: matched bone for bone instead.
            m_RigParents = s_Theirs[0].parents;
            m_BoneMap = s_Theirs[0].parents == s_Hero[0].parents ? std::vector<int32_t> {} : MatchBones(s_Hero[0].parents, s_Theirs[0].parents);
            PoseHook::SetTargetMap(m_BoneMap);
            m_PartnerRig = 1;
            m_PartnerRigReadyAt = m_Now;

            if (m_Trace) {
                // How far its own pose is from the partner's, bone for bone as mapped (both
                // standing: a few; a rig whose bones are oriented differently: many).
                std::vector<PoseHook::Bone> s_Native, s_Mapped;
                PoseHook::TargetNativePose(s_Native);

                for (size_t j = 0; j < s_Native.size(); ++j) {
                    const int32_t s_From = m_BoneMap.empty() ? static_cast<int32_t>(j) : m_BoneMap[j];
                    s_Mapped.push_back(s_From >= 0 && static_cast<size_t>(s_From) < m_RemoteBones.size() ? m_RemoteBones[s_From] : s_Native[j]);
                }

                m_Trace(std::string(m_BoneMap.empty() ? "partner: skeleton is the same as 47's" : "partner: skeleton matched to 47's bone for bone") +
                    " (" + std::to_string(s_TargetBones) + " bones, partner's 47 " + std::to_string(s_Hero[0].parents.size()) +
                    (s_HaveRemote ? " as they sent it, " : " taken as ours, ") +
                    std::to_string(CountDisagreeing(s_Native, s_Mapped)) + " apart from its own pose)");
            }

            return;
        }
    }

    // Skeletons not readable yet: try again shortly, and after 5 s pose as it is.
    if (m_Now - m_PartnerRigCheckAt < 5.0)
        return;

    m_PartnerRig = 1;
    m_PartnerRigReadyAt = m_Now;

    if (m_Trace)
        m_Trace("partner: skeletons couldn't be read, posing bone for bone by index");
}

bool SdkWorld::IsPartnerActor(const void* p_Character) const {
    return m_PartnerActor && p_Character && static_cast<const void*>(m_PartnerActor) == p_Character;
}

void SdkWorld::ListNpcs(std::vector<coop::NpcState>& p_Out) const {
    m_NpcsById.clear();

    if (!m_InScene)
        return;

    // Entity ids come from the mission's templates, so the same NPC has the same id on both machines.
    // An id shared by two actors (one template instanced twice) can't be matched up reliably
    // between the machines, so those actors aren't synced at all.
    auto& s_IdCount = m_IdCountScratch;
    s_IdCount.clear();

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        if (s_Entry.m_pInterfaceRef && s_Entry.m_pInterfaceRef != m_PartnerActor && s_Entry.m_entityRef &&
            s_Entry.m_entityRef->GetType())
            ++s_IdCount[s_Entry.m_entityRef->GetType()->m_nEntityID];
    }

    // Disabled actors are pooled NPCs that haven't entered the mission yet (Paris has 30, parked
    // under the map). They aren't dead, so they're left out until the game enables them.

    size_t s_Shared = 0, s_Disabled = 0;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor == m_PartnerActor || !s_Entry.m_entityRef || !s_Entry.m_entityRef->GetType())
            continue;

        if (!s_Actor->m_bEnabled) {
            ++s_Disabled;
            continue;
        }

        const uint64_t s_Id = s_Entry.m_entityRef->GetType()->m_nEntityID;

        if (s_IdCount[s_Id] > 1) {
            ++s_Shared;
            continue;
        }

        const auto* s_Spatial = s_Entry.m_entityRef.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        coop::NpcState s_State;
        s_State.id = s_Id;
        s_State.xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());
        s_State.flags = (Dead(s_Actor) ? 0 : coop::NpcFlag_Alive) | (Pacified(s_Actor) ? coop::NpcFlag_Pacified : 0);
        s_State.tension = static_cast<uint8_t>(std::clamp<int32_t>(CrashGuards::TensionOf(s_Actor->m_pKnowledge), 0, 255));

        // Knocked out on the partner's screen: dead here only for want of a knock-out call.
        if (m_HeldDown.count(s_Id))
            s_State.flags = coop::NpcFlag_Alive | coop::NpcFlag_Pacified;

        m_NpcsById[s_Id] = s_Actor;
        p_Out.push_back(s_State);
    }

    // What can't be shared at all, told when it changes: NPCs left out here are on their own in
    // each game (a mission with many actors sharing an id has that many never in sync).
    if (m_Now >= m_NextListLog && (p_Out.size() != m_ListLogged[0] || s_Shared != m_ListLogged[1] || s_Disabled != m_ListLogged[2]) &&
        CoopLog::On(coop::LogLevel::Info)) {
        m_NextListLog = m_Now + 10.0;
        CoopLog::Fmt(coop::LogLevel::Info, "npcs", "%zu NPCs can be shared; %zu left out (actors sharing an id: they never sync), %zu not in the mission yet",
            p_Out.size(), s_Shared, s_Disabled);
        m_ListLogged[0] = p_Out.size();
        m_ListLogged[1] = s_Shared;
        m_ListLogged[2] = s_Disabled;
    }
}

bool SdkWorld::GetPartnerPosition(coop::Vec3& p_Out) const {
    if (!m_Partner)
        return false;

    const auto* s_Spatial = m_Partner.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return false;

    p_Out = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
    return true;
}

std::string SdkWorld::DescribeNotAliveNpcs() const {
    std::string s_Out;
    int s_Count = 0;

    for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
        ZActor* s_Actor = s_Entry.m_pInterfaceRef;

        if (!s_Actor || s_Actor->IsAlive() || !s_Entry.m_entityRef || !s_Entry.m_entityRef->GetType())
            continue;

        const auto* s_Spatial = s_Entry.m_entityRef.QueryInterface<ZSpatialEntity>();
        const auto s_Pos = s_Spatial ? ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos : coop::Vec3 {};
        char s_Line[256];
        std::snprintf(s_Line, sizeof(s_Line),
            "npc %016llx dead=%d enabled=%d activated=%d hidden=%d startEnabled=%d at (%.1f, %.1f, %.1f)\n",
            static_cast<unsigned long long>(s_Entry.m_entityRef->GetType()->m_nEntityID), s_Actor->IsDead() ? 1 : 0,
            s_Actor->m_bEnabled ? 1 : 0, s_Actor->m_bActorActivated ? 1 : 0, s_Actor->m_bBodyHidden ? 1 : 0,
            s_Actor->m_bStartEnabled ? 1 : 0, s_Pos.x, s_Pos.y, s_Pos.z);
        s_Out += s_Line;
        ++s_Count;
    }

    return std::to_string(s_Count) + " actors not alive\n" + s_Out;
}

void SdkWorld::CollectAlerts(std::vector<coop::NpcAlert>& p_Out) {
    for (const auto& [s_Id, s_Npc] : m_NpcsById) {
        if (!s_Npc || s_Npc == m_PartnerActor || !s_Npc->m_bEnabled || ActorDown(s_Npc) || p_Out.size() >= coop::kMaxAlerts)
            continue;

        const int32_t s_Tension = CrashGuards::TensionOf(s_Npc->m_pKnowledge);

        // Only what our game came to by itself: an NPC we keep alert for the partner is theirs,
        // and so is a puppet's level (its AI runs in the partner's game). A level we raised for
        // them, told back as ours, kept both games' guards up for the rest of the mission.
        if (s_Tension <= static_cast<int32_t>(EGameTension::EGT_Ambient) ||
            s_Tension <= CrashGuards::AlertFloor(s_Npc->m_pKnowledge) || m_SessionPuppets.count(s_Id))
            continue;

        if (const auto s_Raised = m_RaisedForPeer.find(s_Id); s_Raised != m_RaisedForPeer.end() && s_Tension <= s_Raised->second)
            continue;

        p_Out.push_back({ s_Id, static_cast<uint8_t>(std::min<int32_t>(s_Tension, 255)) });
    }
}

void SdkWorld::ApplyPeerAlerts(const std::vector<coop::NpcAlert>& p_Alerts) {
    // At most "alerted": the partner's guards searching or hunting for them make ours alert and
    // searching too, but never hunting or fighting our 47 for what the partner did.
    constexpr int32_t c_Cap = static_cast<int32_t>(EGameTension::EGT_AlertedHigh);
    std::vector<std::pair<const void*, int32_t>> s_Floors;

    for (const auto& s_Alert : p_Alerts) {
        ZActor* s_Npc = FindNpc(s_Alert.id);

        if (!s_Npc || s_Npc == m_PartnerActor || !s_Npc->m_pKnowledge || ActorDown(s_Npc))
            continue;

        const int32_t s_Floor = std::min<int32_t>(s_Alert.tension, c_Cap);
        s_Floors.emplace_back(s_Npc->m_pKnowledge, s_Floor);

        if (CrashGuards::TensionOf(s_Npc->m_pKnowledge) < s_Floor) {
            Hooks::ZKnowledge_SetGameTension->Call(s_Npc->m_pKnowledge, static_cast<EGameTension>(s_Floor));
            m_RaisedForPeer[s_Alert.id] = s_Floor;
        }
        else if (const auto s_It = m_RaisedForPeer.find(s_Alert.id); s_It != m_RaisedForPeer.end())
            s_It->second = std::max(s_It->second, s_Floor);
    }

    // The partner's alert is over for these: let ours down again, unless our own AI has since
    // gone further by itself (a puppet's always: its AI doesn't run here, nothing else would).
    m_PeerAlertsAt = m_Now;

    for (auto s_It = m_RaisedForPeer.begin(); s_It != m_RaisedForPeer.end();) {
        const bool s_Still = std::any_of(p_Alerts.begin(), p_Alerts.end(), [&](const coop::NpcAlert& a) { return a.id == s_It->first; });

        if (s_Still) {
            ++s_It;
            continue;
        }

        if (ZActor* s_Npc = FindNpc(s_It->first); s_Npc && s_Npc->m_pKnowledge && !ActorDown(s_Npc)) {
            const int32_t s_Now = CrashGuards::TensionOf(s_Npc->m_pKnowledge);

            if (m_SessionPuppets.count(s_It->first) || s_Now <= s_It->second)
                Hooks::ZKnowledge_SetGameTension->Call(s_Npc->m_pKnowledge, EGameTension::EGT_Ambient);
        }

        s_It = m_RaisedForPeer.erase(s_It);
    }

    // Held a little longer than the partner sends (every 0.2 s), so a lost packet changes nothing.
    CrashGuards::SetAlertFloors(s_Floors, 1000);

    if (m_Trace && (s_Floors.empty() != (m_PeerAlertCount == 0)))
        m_Trace("alerts: " + std::to_string(s_Floors.size()) + " NPCs kept alert for the partner");

    m_PeerAlertCount = s_Floors.size();
}

ZActor* SdkWorld::FindNpc(uint64_t p_Id) const {
    const auto s_It = m_NpcsById.find(p_Id);
    return s_It == m_NpcsById.end() ? nullptr : s_It->second;
}

void SdkWorld::SetNpcTransform(uint64_t p_Id, const coop::Transform& p_Xf) {
    ZActor* s_Actor = FindNpc(p_Id);

    // The partner's victim is placed by their stream, not the host's snapshot; ours by our 47.
    if (!s_Actor || s_Actor == m_RemoteVictim || s_Actor == m_LocalVictim)
        return;

    ZEntityRef s_Ref;
    s_Actor->GetID(s_Ref);

    // Pinned there too (PoseHook.h): the game's own movement code may turn or shift the body
    // after this, on the NPC's last orders. Not a body: a ragdoll lies as the physics leaves it.
    if (!s_Actor->IsDead() && !Pacified(s_Actor)) {
        NpcPin& s_Pin = m_NpcPins[p_Id];

        if (!s_Pin.animator || m_Now - s_Pin.lookedUpAt > 2.0) {
            s_Pin.animator = AnimatorOf(s_Actor);
            s_Pin.lookedUpAt = m_Now;
        }

        s_Pin.xf = p_Xf;
        s_Pin.at = m_Now;
    }
    else {
        m_NpcPins.erase(p_Id);
    }

    if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>()) {
        // Test (pintest): the body is put down turned, the pin stays true. Drawn right all the same.
        if (m_PinTestYaw != 0.f) {
            coop::Transform s_Turned = p_Xf;
            const float s_Half = m_PinTestYaw * 0.00872665f;
            const coop::Quat s_Yaw { 0.f, 0.f, std::sin(s_Half), std::cos(s_Half) };
            const coop::Quat q = p_Xf.rot;
            s_Turned.rot = coop::Normalize({ s_Yaw.w * q.x + s_Yaw.x * q.w + s_Yaw.y * q.z - s_Yaw.z * q.y,
                s_Yaw.w * q.y - s_Yaw.x * q.z + s_Yaw.y * q.w + s_Yaw.z * q.x,
                s_Yaw.w * q.z + s_Yaw.x * q.y - s_Yaw.y * q.x + s_Yaw.z * q.w,
                s_Yaw.w * q.w - s_Yaw.x * q.x - s_Yaw.y * q.y - s_Yaw.z * q.z });
            s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Turned));
            return;
        }

        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Xf));
    }
}

void SdkWorld::FlushNpcPins() {
    m_PinScratch.clear();

    for (auto s_It = m_NpcPins.begin(); s_It != m_NpcPins.end();) {
        // Not placed for half a second: released, dead, or run by its own AI again.
        if (m_Now - s_It->second.at > 0.5 || !m_InScene) {
            s_It = m_NpcPins.erase(s_It);
            continue;
        }

        if (s_It->second.animator) {
            const coop::Transform& s_Xf = s_It->second.xf;
            m_PinScratch.push_back({ s_It->second.animator, { s_Xf.rot.x, s_Xf.rot.y, s_Xf.rot.z, s_Xf.rot.w }, { s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z } });
        }

        ++s_It;
    }

    PoseHook::SetPins(m_PinScratch);
}

bool SdkWorld::IsLocallyPaused() const {
    return m_InScene && GamePause::MenuOpen();
}

void SdkWorld::SetPartnerPaused(bool p_Paused) {
    m_PartnerWantsPause = p_Paused;
    m_PartnerPauseSince = p_Paused ? m_Now : -1.0;
    m_PauseCapped = false;
    GamePause::SetPartnerPause(WantPartnerHold());

    if (m_Trace)
        m_Trace(std::string("pause: ") + (p_Paused ? "held for the partner" : "released") +
            (GamePause::Available() ? "" : " (pause not found in this game build)"));
}

void SdkWorld::RestartMission() {
    if (!m_InScene)
        return;

    // Not at once: this comes in with the partner's messages, at any moment. Restarting while our
    // own restart or load was under way, or with our pause for the partner still held, crashed the
    // game (players' reports, 0.11.0).
    if (m_RestartAskedAt < 0.0)
        m_RestartAskedAt = m_Now;
}

void SdkWorld::UpdateRestart(bool p_Playing) {
    if (m_RestartAskedAt < 0.0)
        return;

    // Our mission was cleared meanwhile (our own restart, or a load): that one does instead.
    if (!m_InScene) {
        m_RestartAskedAt = -1.0;

        if (m_Trace)
            m_Trace("restart: for the partner, left out (our mission is reloading already)");

        return;
    }

    if (m_Now - m_RestartAskedAt > 60.0) {
        m_RestartAskedAt = -1.0;
        Notify("Your partner restarted the mission: restart yours from the pause menu.");
        return;
    }

    if (!p_Playing || m_Now - m_SceneReadyAt < 2.0)
        return;

    // Not right after the stand-in was hidden, shown or handed something: the game works such a
    // change off over the next frames, and a restart in the middle of it read an actor the
    // restart had already taken out (a guest's game went down 37 ms after the hide, 0.13.95).
    if (m_Now - m_StandInChangedAt < 1.0)
        return;

    // Their pause menu, which they restarted from, held ours: let go first, restart a frame later.
    if (m_PartnerWantsPause || GamePause::Holding()) {
        m_PartnerWantsPause = false;
        GamePause::SetPartnerPause(false);
        return;
    }

    m_RestartAskedAt = -1.0;
    m_RestartForPartner = true;

    if (!GamePause::Restart()) {
        m_RestartForPartner = false;
        Notify("Your partner restarted the mission: restart yours from the pause menu (this game version can't do it by itself).");
    }

    if (m_Trace)
        m_Trace(std::string("restart: for the partner") + (GamePause::CanRestart() ? "" : " (RestartLevel not found)"));
}

void SdkWorld::SetNpcPuppet(uint64_t p_Id, bool p_Puppet) {
    if (m_Now - m_SceneReadyAt < 3.0) {
        m_PendingPuppets[p_Id] = p_Puppet;
        return;
    }

    m_PendingPuppets.erase(p_Id);

    if (p_Puppet)
        m_SessionPuppets.insert(p_Id);
    else
        m_SessionPuppets.erase(p_Id);

    if (ZActor* s_Actor = FindNpc(p_Id))
        CrashGuards::SetPuppet(s_Actor, p_Puppet);
}

void SdkWorld::ApplyPendingPuppets() {
    if (m_PendingPuppets.empty() || m_Now - m_SceneReadyAt < 3.0)
        return;

    for (const auto& [s_Id, s_Puppet] : m_PendingPuppets) {
        if (s_Puppet)
            m_SessionPuppets.insert(s_Id);
        else
            m_SessionPuppets.erase(s_Id);

        if (ZActor* s_Actor = FindNpc(s_Id))
            CrashGuards::SetPuppet(s_Actor, s_Puppet);
    }

    if (m_Trace)
        m_Trace("shared NPCs: " + std::to_string(CrashGuards::PuppetCount()) + " run by the partner's game (puppets here)");

    m_PendingPuppets.clear();
}

void SdkWorld::ShowNpcPose(uint64_t p_Id, const coop::Pose& p_Pose) {
    ZActor* s_Actor = FindNpc(p_Id);

    // Our own takedown victim moves with our 47.
    if (!s_Actor || s_Actor == m_LocalVictim || s_Actor == m_RemoteVictim)
        return;

    if (void* s_Animator = AnimatorOf(s_Actor)) {
        PoseToBones(p_Pose, m_NpcPoseBones);
        PoseHook::SetPoseFor(s_Animator, m_NpcPoseBones);
    }
}

void SdkWorld::ClearNpcPose(uint64_t p_Id) {
    if (ZActor* s_Actor = FindNpc(p_Id); s_Actor && s_Actor != m_RemoteVictim)
        PoseHook::ClearPoseFor(AnimatorOf(s_Actor));
}

void SdkWorld::WatchNpcPoses(const std::vector<uint64_t>& p_Ids) {
    std::vector<void*> s_Animators;

    for (const uint64_t s_Id : p_Ids)
        if (ZActor* s_Actor = FindNpc(s_Id))
            if (void* s_Animator = AnimatorOf(s_Actor))
                s_Animators.push_back(s_Animator);

    PoseHook::SetWatched(s_Animators);
}

bool SdkWorld::GetNpcPose(uint64_t p_Id, coop::Pose& p_Out) {
    ZActor* s_Actor = FindNpc(p_Id);

    if (!s_Actor || !PoseHook::WatchedPose(AnimatorOf(s_Actor), m_NpcPoseBones) || m_NpcPoseBones.size() < 2)
        return false;

    BonesToPose(m_NpcPoseBones, p_Out);
    return true;
}

void SdkWorld::KillNpc(uint64_t p_Id) {
    ZActor* s_Actor = FindNpc(p_Id);

    // Knocked out here and killed in the partner's game: dead here too, by our word (see
    // g_KilledDown). It stayed knocked out, and could be woken up.
    if (s_Actor && !s_Actor->IsAlive() && Pacified(s_Actor)) {
        g_KilledDown.insert(s_Actor);
        CrashGuards::SetPuppet(s_Actor, true);
        m_DownForPartner.insert(p_Id);

        if (m_Trace)
            m_Trace(std::string("kill: ") + s_Actor->m_sActorName.c_str() + " lay knocked out here and was killed in the partner's game: dead here too");

        return;
    }

    if (!s_Actor || !s_Actor->IsAlive())
        return;

    if (m_Trace) {
        char s_Text[96];
        std::snprintf(s_Text, sizeof(s_Text), "kill: actor %p", static_cast<void*>(s_Actor));
        m_Trace(s_Text);
    }

    m_DownForPartner.insert(p_Id);
    KillForPartner(s_Actor, EDamageEvent::eDE_UNDEFINED, EDeathBehavior::eDB_IMPACT_ANIM);
}

void SdkWorld::KillForPartner(ZActor* p_Actor, EDamageEvent p_Event, EDeathBehavior p_Behavior) {
    // Its AI back first: the game's own death handling runs as for any NPC.
    CrashGuards::SetPuppet(p_Actor, false);

    // The partner's game already scored this one; ours drops the Kill event it raises (see
    // IsPartnerKillEvent). Without that a partner's knock-out counted as our non-target kill.
    NotePartnerVictim(p_Actor);

    TEntityRef<IItem> s_Item;
    TEntityRef<ZSetpieceEntity> s_Setpiece;
    Functions::ZActor_KillActor->Call(p_Actor, s_Item, s_Setpiece, p_Event, p_Behavior);
}

bool SdkWorld::IsPartnerKillEvent(const std::string& p_EventJson, bool p_EvenTargets) const {
    // A target's events always count here: the mission's objectives are made of them (the host
    // killing a target kills it here too, and this player has to see it done).
    if (!p_EvenTargets && p_EventJson.find("\"IsTarget\":true") != std::string::npos)
        return false;

    for (const auto& s_Name : m_PartnerKills)
        if (!s_Name.empty() && p_EventJson.find("\"" + s_Name + "\"") != std::string::npos)
            return true;

    // A crowd NPC the partner took down a moment ago: its own event (by its ActorName only).
    if (!m_PendingSharedKills.empty()) {
        std::string s_Name;

        if (coop::GameEvents::String(p_EventJson, "ActorName", s_Name))
            for (const auto& [s_Pending, s_Until] : m_PendingSharedKills)
                if (s_Pending == s_Name && m_Now < s_Until)
                    return true;
    }

    return false;
}

namespace {
// The world inventory's item list. Game 3.290.1 put 0x40 bytes more before it than the SDK's
// ZWorldInventory says (seen in Paris: the list at +0x70, not +0x30; the SDK's 4.2.1 headers still
// say +0x30), and players saw no item reach their partner. So the list is taken where it looks
// like one: a begin, end and capacity in order, a whole number of 16-byte entries.
struct ItemList {
    const TEntityRef<IItemBase>* begin = nullptr;
    const TEntityRef<IItemBase>* end = nullptr;
};

bool LooksLikeList(const uint8_t* p_At, ItemList& p_Out) {
    const auto* s_Words = reinterpret_cast<const uintptr_t*>(p_At);
    const uintptr_t s_Begin = s_Words[0], s_End = s_Words[1], s_Cap = s_Words[2];
    constexpr uintptr_t c_UserTop = 0x00007FFFFFFFFFFFull;

    if (!s_Begin || s_Begin > c_UserTop || s_End > c_UserTop || s_Cap > c_UserTop || s_Begin > s_End || s_End > s_Cap ||
        (s_End - s_Begin) % sizeof(TEntityRef<IItemBase>) != 0 || (s_End - s_Begin) / sizeof(TEntityRef<IItemBase>) > 100000)
        return false;

    p_Out.begin = reinterpret_cast<const TEntityRef<IItemBase>*>(s_Begin);
    p_Out.end = reinterpret_cast<const TEntityRef<IItemBase>*>(s_End);
    return true;
}

ItemList WorldItems(size_t* p_Offset = nullptr) {
    ItemList s_List;

    if (!Globals::WorldInventory)
        return s_List;

    const auto* s_Base = reinterpret_cast<const uint8_t*>(Globals::WorldInventory);
    const size_t s_Sdk = offsetof(ZWorldInventory, m_aItems);

    for (const size_t s_Offset : { s_Sdk, s_Sdk + 0x40 }) {
        if (LooksLikeList(s_Base + s_Offset, s_List)) {
            if (p_Offset)
                *p_Offset = s_Offset;

            return s_List;
        }
    }

    return {};
}

bool ItemUsable(const TEntityRef<IItemBase>& p_Entry) {
    return p_Entry.m_entityRef && p_Entry.m_entityRef.GetEntity() && p_Entry.m_entityRef->GetType();
}

// What an item of our 47's names as its owner: 47 itself, or its character or one of that's
// subcontrollers (players saw nothing they picked up or held reach the partner: on game 3.290.1 an
// item 47 carries didn't name 47 itself).
struct Owner47 {
    std::vector<const void*> refs;

    Owner47() {
        const auto s_Player = SDK()->GetLocalPlayer();

        if (!s_Player || !s_Player.m_pInterfaceRef)
            return;

        refs.push_back(s_Player.m_entityRef.m_pObj);
        const auto& s_Character = s_Player.m_pInterfaceRef->m_pCharacter;

        if (!s_Character.m_entityRef)
            return;

        refs.push_back(s_Character.m_entityRef.m_pObj);

        if (!s_Character.m_pInterfaceRef || !s_Character.m_pInterfaceRef->m_rSubcontrollerContainer.m_pInterfaceRef)
            return;

        const auto& s_Container = s_Character.m_pInterfaceRef->m_rSubcontrollerContainer;
        refs.push_back(s_Container.m_entityRef.m_pObj);

        for (const auto& s_Sub : s_Container.m_pInterfaceRef->m_aReferencedControllers)
            if (s_Sub.m_entityRef)
                refs.push_back(s_Sub.m_entityRef.m_pObj);
    }

    // -1: not ours; else which of ours (0: 47, 1: its character, 2: the container, 3+: a subcontroller).
    int Which(const ZEntityRef& p_Owner) const {
        if (!p_Owner)
            return -1;

        for (size_t i = 0; i < refs.size(); ++i)
            if (refs[i] == p_Owner.m_pObj)
                return static_cast<int>(i);

        return -1;
    }

    bool Has(const ZEntityRef& p_Owner) const { return Which(p_Owner) >= 0; }
};

// Hidden: invisible and can't be picked up. Shown: both back.
void SetItemShown(ZHM5Item* p_Item, ZEntityRef p_Ref, bool p_Shown) {
    if (p_Item->m_rGeomentity.m_entityRef)
        p_Item->m_rGeomentity.m_entityRef.SetProperty("m_bVisible", p_Shown);

    // Some items are drawn through their other geometry reference, or this switch rather than
    // their geometry (players saw the ones on the table at the start of Freeform Training stay
    // after the partner took them).
    if (p_Item->m_pGeomEntity.m_entityRef && p_Item->m_pGeomEntity.m_entityRef != p_Item->m_rGeomentity.m_entityRef)
        p_Item->m_pGeomEntity.m_entityRef.SetProperty("m_bVisible", p_Shown);

    if (p_Item->m_rItemVisible.m_entityRef)
        p_Item->m_rItemVisible.m_entityRef.SetProperty("m_bValue", p_Shown);

    if (p_Item->m_rItemPickupEnabled.m_entityRef)
        p_Item->m_rItemPickupEnabled.m_entityRef.SetProperty("m_bValue", p_Shown);

    // And the item itself, where it has the switch (a no-op where it hasn't).
    if (p_Ref)
        p_Ref.SetProperty("m_bVisible", p_Shown);
}

uint64_t Mix(uint64_t p_A, uint64_t p_B) {
    return (p_A ^ (p_B + 0x9E3779B97F4A7C15ull + (p_A << 6) + (p_A >> 2))) * 0x100000001B3ull;
}
}

// A placed item's key: the place of its spawner in the scene (the same on both machines), with the
// item's own id to tell a spawner's items apart. Else the item's own place, if it is in the scene's
// tree itself. 0: not a placed item (ours, the partner's copies, an NPC's).
uint64_t SdkWorld::ItemKeyOf(const ZEntityRef& p_Ref) const {
    if (const auto s_It = m_ItemKeys.find(p_Ref.m_pObj); s_It != m_ItemKeys.end())
        return s_It->second;

    return 0;
}

// Every item in the world, with the id both games know it by: a placed item's key, the partner's
// id for a copy of their item, else its own entity id when that is unique (our loadout, thrown
// items). p_All: also items whose id says nothing to the partner (for what only we look at).
template <class F>
void SdkWorld::ForEachItem(F&& p_Do, bool p_All) const {
    const ItemList s_Items = WorldItems();

    if (!s_Items.begin)
        return;

    std::unordered_map<uint64_t, int> s_Count;
    // Ids the partner's items' copies go by here: both games make the same entity ids up for a
    // loadout, so our own item and the copy of the partner's of the same kind had one id between
    // them, and each scan saw it taken and put back (thousands of times in a Dubai session). Ours
    // goes by another id while a copy has that one.
    std::unordered_set<uint64_t> s_CopyIds;

    for (const auto& [s_Obj, s_CopyId] : m_CopyByItem)
        s_CopyIds.insert(s_CopyId);

    for (auto* s_Entry = s_Items.begin; s_Entry != s_Items.end; ++s_Entry)
        if (ItemUsable(*s_Entry) && !m_ItemKeys.contains(s_Entry->m_entityRef.m_pObj))
            ++s_Count[s_Entry->m_entityRef->GetType()->m_nEntityID];

    for (auto* s_It = s_Items.begin; s_It != s_Items.end; ++s_It) {
        const auto& s_Entry = *s_It;

        if (!ItemUsable(s_Entry))
            continue;

        uint64_t s_Id = 0;

        if (const auto s_Copy = m_CopyByItem.find(s_Entry.m_entityRef.m_pObj); s_Copy != m_CopyByItem.end())
            s_Id = s_Copy->second;
        else if (const uint64_t s_Key = ItemKeyOf(s_Entry.m_entityRef))
            s_Id = s_Key;
        else {
            s_Id = s_Entry.m_entityRef->GetType()->m_nEntityID;

            if (s_Count[s_Id] != 1 && !p_All)
                continue;

            if (s_CopyIds.contains(s_Id))
                s_Id = Mix(s_Id, 0x0A11) | 1; // never 0
        }

        if (auto* s_Item = s_Entry.m_entityRef.QueryInterface<ZHM5Item>())
            p_Do(s_Id, s_Item, s_Entry.m_entityRef);
    }
}

ZHM5Item* SdkWorld::FindItem(uint64_t p_Id, ZEntityRef& p_Ref) const {
    ZHM5Item* s_Found = nullptr;

    ForEachItem([&](uint64_t p_ItemId, ZHM5Item* p_Item, const ZEntityRef& p_ItemRef) {
        if (!s_Found && p_ItemId == p_Id) {
            s_Found = p_Item;
            p_Ref = p_ItemRef;
        }
    });

    return s_Found;
}

void SdkWorld::CollectItemChanges(std::vector<coop::ItemChange>& p_Out) {
    if (!m_InScene || m_Now < m_NextItemScan)
        return;

    m_NextItemScan = m_Now + 0.1;
    HoldPinnedItems();
    CollectDoorChanges(p_Out);
    CollectBodyChanges(p_Out);
    RetryPeerBodyOutfits();
    UpdateCopies();

    // What our 47 carries on its back, to the partner: on a change, and every 10 s (a partner who
    // joins or loads in later gets it too).
    LocalHeldItem();

    if (m_BackItem != m_BackItemSent || m_Now - m_BackItemSentAt > 10.0) {
        m_BackItemSent = m_BackItem;
        m_BackItemSentAt = m_Now;
        Tell("Coop_BackItem", m_BackItem.empty() ? std::string("-") : m_BackItem);
    }

    // Items wait for their keys (found with the doors, a few seconds in): before that both games
    // would name them differently.
    if (!m_ItemKeysReady)
        return;

    const Owner47 s_Owner;
    coop::Transform s_Local;

    if (s_Owner.refs.empty() || !GetLocalAvatar(s_Local))
        return;

    std::unordered_set<uint64_t> s_Present;
    std::unordered_map<uint64_t, coop::Vec3> s_Near;

    ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        s_Present.insert(p_Id);

        if (m_PeerHeldItems.contains(p_Id))
            return;

        const bool s_Ours = s_Owner.Has(p_Item->m_pOwner);
        auto s_It = m_Items.find(p_Id);

        if (s_Ours && (s_It == m_Items.end() || !s_It->second.ours)) {
            m_Items[p_Id] = { true, 0.0, {} };
            p_Out.push_back({ p_Id, coop::ItemFlag_Taken, {} });

            if (m_Trace && m_SceneItemKeys.contains(p_Id))
                m_Trace("item: " + ItemRepository(p_Item) + " taken by us, told to the partner");

            return;
        }

        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            return;

        const coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());

        // A placed item lying within reach, nobody's: watched, in case it is gone next time.
        // (Placed items name their spawner as their owner.)
        const bool s_Loose = !p_Item->m_pOwner || p_Item->m_pOwner.m_pObj == p_Item->m_rSpawner.m_pObj;

        if (!s_Ours && s_Loose && m_SceneItemKeys.contains(p_Id) && coop::Distance(s_Xf.pos, s_Local.pos) < 2.5f)
            s_Near[p_Id] = s_Xf.pos;

        if (s_Ours || s_It == m_Items.end())
            return;

        auto& s_Tracked = s_It->second;

        // Let go of (dropped, placed, thrown): back in the world, followed while it moves. One the
        // partner's game doesn't have (from our loadout, say) is told with what it is, so a copy
        // of it appears there.
        if (s_Tracked.ours) {
            s_Tracked = { false, m_Now + 4.0, s_Xf };
            s_Tracked.from = s_Tracked.last = s_Xf.pos;

            if (!m_SceneItemKeys.contains(p_Id) && !m_CopyByItem.contains(p_Ref.m_pObj)) {
                if (const std::string s_Repo = ItemRepository(p_Item); !s_Repo.empty()) {
                    char s_Text[256];
                    std::snprintf(s_Text, sizeof(s_Text), "%llu %s %.4f %.4f %.4f %.5f %.5f %.5f %.5f", static_cast<unsigned long long>(p_Id),
                        s_Repo.c_str(), s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z, s_Xf.rot.x, s_Xf.rot.y, s_Xf.rot.z, s_Xf.rot.w);
                    Tell("Coop_ItemSpawn", s_Text);
                    m_DynamicTold[p_Id] = s_Repo;

                    if (m_Trace)
                        m_Trace("item: " + s_Repo + " (ours) let go of, a copy told to the partner");
                }
            }

            p_Out.push_back({ p_Id, 0, s_Xf });
            return;
        }

        // Thrown (some way from where our 47 let go of it): the NPCs it flies past and lands by
        // hear it in our game only. They are ours to run before it lands, so the one who comes
        // to look does so here (run by the partner's game, he stood there with a "?" for good).
        if (!s_Tracked.landed && coop::Distance(s_Xf.pos, s_Tracked.from) > 2.5f) {
            const bool s_Down = coop::Distance(s_Xf.pos, s_Tracked.last) < 0.15f;

            if (m_NoiseSpots.size() < 64)
                m_NoiseSpots.push_back(s_Xf.pos);

            if (s_Down) {
                s_Tracked.landed = true;
                BlackBox::Note("noise", "thrown item %llu landed at %.1f %.1f %.1f, %.1f m from the throw", static_cast<unsigned long long>(p_Id),
                    s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z, coop::Distance(s_Xf.pos, s_Tracked.from));
            }
        }

        s_Tracked.last = s_Xf.pos;

        // Still a while: where it came to rest, told as that, so the partner's copy is held there
        // against their own physics (it fell, rolled or slid its own way there).
        if (m_Now > s_Tracked.followUntil) {
            p_Out.push_back({ p_Id, coop::ItemFlag_Rest, s_Xf });
            m_Items.erase(s_It);
            return;
        }

        if (coop::Distance(s_Xf.pos, s_Tracked.sent.pos) > 0.02f || coop::AngleBetween(s_Xf.rot, s_Tracked.sent.rot) > 0.02f) {
            s_Tracked.sent = s_Xf;
            s_Tracked.followUntil = std::max(s_Tracked.followUntil, m_Now + 1.0);
            p_Out.push_back({ p_Id, 0, s_Xf });
        }
    });

    // Placed items that were within reach and are gone from the world now: our 47 took them in a
    // way that leaves no item (coins into a stack, say), or used them up. Taken for the partner too.
    for (const auto& [s_Id, s_Pos] : m_NearItems) {
        if (s_Present.contains(s_Id) || m_PeerHeldItems.contains(s_Id))
            continue;

        m_Items[s_Id] = { true, 0.0, {} };
        p_Out.push_back({ s_Id, coop::ItemFlag_Taken, {} });

        if (m_Trace)
            m_Trace("item: " + std::to_string(s_Id) + " gone from beside our 47, taken for the partner too");
    }

    m_NearItems = std::move(s_Near);

    // Our items told to the partner as copies, gone from the world since (used up, blown up, or
    // picked up by us again): their copy goes too.
    for (auto s_It = m_DynamicTold.begin(); s_It != m_DynamicTold.end();) {
        if (s_Present.contains(s_It->first) && !(m_Items.contains(s_It->first) && m_Items[s_It->first].ours)) {
            ++s_It;
            continue;
        }

        if (!s_Present.contains(s_It->first))
            p_Out.push_back({ s_It->first, coop::ItemFlag_Taken, {} });

        s_It = m_DynamicTold.erase(s_It);
    }
}

void SdkWorld::ResetItems() {
    if (m_InScene) {
        for (const uint64_t s_Id : m_PeerHeldItems) {
            ZEntityRef s_Ref;

            if (ZHM5Item* s_Item = FindItem(s_Id, s_Ref))
                SetItemShown(s_Item, s_Ref, true);
        }

        // The partner's copies go with the partner.
        std::vector<uint64_t> s_Copies;

        for (const auto& [s_Id, s_Copy] : m_Copies)
            s_Copies.push_back(s_Id);

        for (const uint64_t s_Id : s_Copies)
            RemoveCopy(s_Id);
    }

    m_Copies.clear();
    m_CopyByItem.clear();
    m_DynamicTold.clear();
    m_PeerHeldItems.clear();
    m_Items.clear();
    m_NearItems.clear();
    m_PinnedItems.clear();
}

void SdkWorld::ApplyPeerItem(const coop::ItemChange& p_Change) {
    if (!m_InScene)
        return;

    // Doors and items are named by keys (see BeginFindDoors): until those are known, it waits.
    if (!m_DoorsFound && !(p_Change.flags & coop::ItemFlag_Body)) {
        if (m_DoorsSearchAt == 0.0)
            m_DoorsSearchAt = m_Now + 5.0;

        if (m_EarlyItems.size() < c_MostEarlyItems) {
            m_EarlyItems.push_back(p_Change);
            return;
        }

        FindDoors(); // (applies those that waited, then goes on with this one)
    }

    if (p_Change.flags & coop::ItemFlag_Door) {
        ApplyPeerDoor(p_Change);
        return;
    }

    if (p_Change.flags & coop::ItemFlag_Body) {
        ApplyPeerBody(p_Change);
        return;
    }

    // A copy of the partner's own item that hasn't appeared yet: where it is going to be.
    if (const auto s_Copy = m_Copies.find(p_Change.id); s_Copy != m_Copies.end() && !s_Copy->second.item) {
        if (p_Change.Taken())
            RemoveCopy(p_Change.id);
        else
            s_Copy->second.xf = p_Change.xf;

        return;
    }

    ZEntityRef s_Ref;
    ZHM5Item* s_Item = FindItem(p_Change.id, s_Ref);

    if (!s_Item)
        return;

    // Both took it at once: ours stays ours.
    if (Owner47().Has(s_Item->m_pOwner))
        return;

    if (p_Change.Taken()) {
        // Their item, gone from their world: its copy here goes for good.
        if (m_Copies.contains(p_Change.id)) {
            RemoveCopy(p_Change.id);
            return;
        }

        m_PeerHeldItems.insert(p_Change.id);
        m_NearItems.erase(p_Change.id);
        SetItemShown(s_Item, s_Ref, false);

        if (m_Trace)
            m_Trace("item: " + ItemRepository(s_Item) + " (" + std::to_string(p_Change.id) + ") taken by the partner");

        return;
    }

    if (m_PeerHeldItems.erase(p_Change.id)) {
        SetItemShown(s_Item, s_Ref, true);

        if (m_Trace)
            m_Trace("item: " + std::to_string(p_Change.id) + " put back by the partner");
    }

    if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(p_Change.xf));

    // Held there a moment against our own physics: between the partner's words it fell, rolled or
    // slid its own way here, and players found items lying in different places. At rest there, a
    // couple of seconds more.
    m_PinnedItems[p_Change.id] = { p_Change.xf, m_Now + ((p_Change.flags & coop::ItemFlag_Rest) ? 2.5 : 0.5) };
}

void SdkWorld::HoldPinnedItems() {
    if (m_PinnedItems.empty())
        return;

    const Owner47 s_Owner;

    for (auto s_It = m_PinnedItems.begin(); s_It != m_PinnedItems.end();) {
        ZEntityRef s_Ref;
        ZHM5Item* s_Item = m_Now < s_It->second.until ? FindItem(s_It->first, s_Ref) : nullptr;

        // Done, gone, or in someone's hands (ours, or the partner's again).
        if (!s_Item || s_Owner.Has(s_Item->m_pOwner) || m_PeerHeldItems.contains(s_It->first)) {
            s_It = m_PinnedItems.erase(s_It);
            continue;
        }

        if (auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>()) {
            const coop::Transform s_Is = ToTransform(s_Spatial->GetObjectToWorldMatrix());

            if (coop::Distance(s_Is.pos, s_It->second.xf.pos) > 0.02f || coop::AngleBetween(s_Is.rot, s_It->second.xf.rot) > 0.03f)
                s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_It->second.xf));
        }

        ++s_It;
    }
}

void SdkWorld::ApplyPeerItemSpawn(const std::string& p_Text) {
    if (!m_InScene)
        return;

    std::istringstream s_In(p_Text);
    unsigned long long s_Id = 0;
    std::string s_Repo;
    coop::Transform s_Xf;

    if (!(s_In >> s_Id >> s_Repo >> s_Xf.pos.x >> s_Xf.pos.y >> s_Xf.pos.z >> s_Xf.rot.x >> s_Xf.rot.y >> s_Xf.rot.z >> s_Xf.rot.w))
        return;

    if (!std::isfinite(s_Xf.pos.x) || !std::isfinite(s_Xf.pos.y) || !std::isfinite(s_Xf.pos.z))
        return;

    s_Xf.rot = coop::Normalize(s_Xf.rot);

    // Dropped again where a copy already is: it moves there (shown again, if it was picked up).
    if (const auto s_It = m_Copies.find(s_Id); s_It != m_Copies.end()) {
        auto& s_Copy = s_It->second;
        s_Copy.xf = s_Xf;

        if (s_Copy.item) {
            if (auto* s_Item = s_Copy.item.QueryInterface<ZHM5Item>(); s_Item && !Owner47().Has(s_Item->m_pOwner)) {
                SetItemShown(s_Item, s_Copy.item, true);
                m_PeerHeldItems.erase(s_Id);

                if (auto* s_Spatial = s_Copy.item.QueryInterface<ZSpatialEntity>())
                    s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Xf));
            }
        }

        return;
    }

    // A few dozen at most (a player throwing every coin they have).
    if (m_Copies.size() >= 48)
        return;

    // Made the way the stand-in's own items are (the game's world inventory, for an actor), then
    // let go of where the partner's lies. The item spawner the SDK's Assets mod uses isn't loaded
    // in every mission (Freeform Training), and nothing came of it there.
    ZEntityRef s_ActorRef = m_PartnerActor && m_PartnerActor->m_pInventoryHandler ? m_PartnerActor->m_pInventoryHandler->m_rActor.m_entityRef : ZEntityRef();

    if (!s_ActorRef || !Globals::WorldInventory) {
        if (m_PendingSpawns.size() < 48 &&
            std::none_of(m_PendingSpawns.begin(), m_PendingSpawns.end(), [&](const auto& p_Pending) { return p_Pending.second == p_Text; }))
            m_PendingSpawns.emplace_back(m_Now + 10.0, p_Text);

        return;
    }

    const uint64_t s_NewId = Functions::ZEntityManager_GenerateDynamicObjectID->Call(Globals::EntityManager, s_ActorRef,
        EDynamicEntityType::eDET_CharacterInventoryItem, 0);
    const ZMemberDelegate<SdkWorld, void(uint32_t, TEntityRef<IItemBase>)> s_Delegate(this, &SdkWorld::OnCopyCreated);
    const uint32_t s_Ticket = Functions::ZWorldInventory_RequestNewItem->Call(Globals::WorldInventory, ZRepositoryID(ZString(s_Repo)),
        s_Delegate, s_NewId, false, {}, s_ActorRef);

    if (s_Ticket == *Globals::WorldInventory_InvalidTicket) {
        if (m_Trace)
            m_Trace("item: the partner's " + s_Repo + " can't be made here");

        return;
    }

    auto& s_Copy = m_Copies[s_Id];
    s_Copy.ticket = s_Ticket;
    s_Copy.xf = s_Xf;
    s_Copy.repo = s_Repo;
    s_Copy.askedAt = m_Now;

    if (m_Trace)
        m_Trace("item: the partner let go of their " + s_Repo + ", a copy asked for here");
}

void SdkWorld::OnCopyCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item) {
    auto s_It = std::find_if(m_Copies.begin(), m_Copies.end(), [&](const auto& p_Copy) { return p_Ticket && p_Copy.second.ticket == p_Ticket; });

    if (s_It == m_Copies.end() || !p_Item.m_entityRef) {
        // Given up on meanwhile: not left lying at the world's origin.
        if (p_Item.m_entityRef && Globals::WorldInventory)
            EngineCalls::DestroyItem(p_Item);

        return;
    }

    auto& s_Copy = s_It->second;
    s_Copy.ticket = 0;
    s_Copy.item = p_Item.m_entityRef;
    m_CopyByItem[s_Copy.item.m_pObj] = s_It->first;

    // Into the world (its physics on), where the partner's lies.
    if (m_PartnerActor)
        m_PartnerActor->ReleaseItem(TEntityRef<IItem>(p_Item.m_entityRef), true);

    if (auto* s_Spatial = s_Copy.item.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Copy.xf));

    if (auto* s_Item = s_Copy.item.QueryInterface<ZHM5Item>())
        SetItemShown(s_Item, s_Copy.item, true);

    if (m_Trace)
        m_Trace("item: copy of the partner's " + s_Copy.repo + " in place");
}

// Copies waiting for the stand-in, tried again; copies that never came, given up.
void SdkWorld::UpdateCopies() {
    if (!m_PendingSpawns.empty()) {
        const auto s_Pending = std::exchange(m_PendingSpawns, {});

        for (const auto& [s_Until, s_Text] : s_Pending)
            if (m_Now < s_Until)
                ApplyPeerItemSpawn(s_Text);

        // Put back ones keep their first deadline.
        for (auto& s_Requeued : m_PendingSpawns)
            for (const auto& [s_Until, s_Text] : s_Pending)
                if (s_Text == s_Requeued.second)
                    s_Requeued.first = s_Until;
    }

    for (auto s_It = m_Copies.begin(); s_It != m_Copies.end();) {
        if (!s_It->second.item && m_Now - s_It->second.askedAt > 10.0) {
            if (m_Trace)
                m_Trace("item: the partner's " + s_It->second.repo + " never came here, given up");

            s_It = m_Copies.erase(s_It);
        }
        else
            ++s_It;
    }
}

void SdkWorld::RemoveCopy(uint64_t p_Id) {
    const auto s_It = m_Copies.find(p_Id);

    if (s_It == m_Copies.end())
        return;

    if (s_It->second.item) {
        m_CopyByItem.erase(s_It->second.item.m_pObj);

        // Not if our 47 has it now: then it is ours.
        if (auto* s_Item = s_It->second.item.QueryInterface<ZHM5Item>(); s_Item && !Owner47().Has(s_Item->m_pOwner)) {
            SetItemShown(s_Item, s_It->second.item, false);

            if (Globals::WorldInventory)
                EngineCalls::DestroyItem(TEntityRef<IItemBase>(s_It->second.item));
        }
    }

    m_PeerHeldItems.erase(p_Id);
    m_Copies.erase(s_It);
}

std::string SdkWorld::ItemSyncTest() const {
    size_t s_Keyed = 0, s_Unkeyed = 0;

    ForEachItem([&](uint64_t p_Id, ZHM5Item*, const ZEntityRef&) {
        (m_SceneItemKeys.contains(p_Id) ? s_Keyed : s_Unkeyed)++;
    }, true);

    return "items: keys " + std::string(m_ItemKeysReady ? "ready" : "not yet") + ", " + std::to_string(m_SceneItemKeys.size()) + " placed keyed, " +
        std::to_string(s_Keyed) + " present keyed, " + std::to_string(s_Unkeyed) + " other, " + std::to_string(m_PeerHeldItems.size()) +
        " held by the partner, " + std::to_string(m_Copies.size()) + " copies of theirs, " + std::to_string(m_DynamicTold.size()) +
        " of ours told, " + std::to_string(m_NearItems.size()) + " within reach, back [" + m_BackItem + "]";
}

namespace {
bool ActorTransform(ZActor* p_Actor, coop::Transform& p_Out) {
    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>()) {
        p_Out = SdkWorld::ToTransform(s_Spatial->GetObjectToWorldMatrix());
        return true;
    }

    return false;
}
}

void SdkWorld::AgreeBody(uint64_t p_Id, ZActor* p_Actor) {
    coop::Transform s_Xf;

    if (!p_Actor || !ActorTransform(p_Actor, s_Xf))
        return;

    auto& s_Body = m_Bodies[p_Id];
    s_Body.agreed = s_Body.last = s_Xf.pos;
    s_Body.stillSince = m_Now;
}

// ---- Bodies moved to where the partner has theirs ---------------------------------------------
// A body is a ragdoll, and nothing set on it from outside moves it (its matrix set once or every
// frame, with its ragdoll off or on, revived and placed: tried in game, 3.290.1, 2026-11-03; it
// never left the spot). Pushes on its ragdoll do move it, so it is pulled there physically: each
// frame, a push on its main bones towards where it should be, at walking pace, easing off as it
// arrives (and against the speed it already has, so it doesn't overshoot or fly). Dragged by the
// partner it follows their stand-in limp, as a dragged body is.
//
// That was only ever a stand-in for the real thing: pushed, a body catches on railings, steps and door
// frames, and in players' sessions it stalled metres off, twenty seconds later (2026-11-13, and "bodies
// don't sync, every time" on 0.15.0). RagdollMover moves the ragdoll's rigid bodies themselves, so where
// it is available nothing is in the way; the pushes stay for a game build it doesn't know.

namespace {
constexpr uint32_t c_PullBones = 12;     // the ragdoll's main bones (pelvis, spine, limbs' roots)
constexpr float c_PullGain = 3.f;        // push per bone for each m/s of speed wanted, at 60 fps
}

bool SdkWorld::CanMoveBodies() const {
    return m_BodyMoveMode != 2 && !m_BodiesStuck && Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Exists();
}

float SdkWorld::PullBody(MovedBody& p_Body, float p_Dt) {
    coop::Transform s_Is;

    if (!ActorTransform(p_Body.actor, s_Is))
        return 99.f;

    // Its speed, from where it was last frame, smoothed over ~80 ms whatever the frame rate (a
    // ragdoll's root jitters; a fixed half-and-half blend was jumpy at 144 fps and sluggish at 30).
    if (p_Body.hasPrev && p_Dt > 0.f) {
        const coop::Vec3 s_Inst = (s_Is.pos - p_Body.prev) * (1.f / p_Dt);
        const float s_Blend = 1.f - std::exp(-p_Dt / 0.08f);
        p_Body.vel = p_Body.vel + (s_Inst - p_Body.vel) * s_Blend;
    }

    p_Body.prev = s_Is.pos;
    p_Body.hasPrev = true;

    // Held by the partner: where their body is heading a moment from now (it moves on while ours
    // catches up), but never more than half a metre ahead.
    coop::Vec3 s_Target = p_Body.want.pos;

    if (p_Body.stage == MovedBody::Held && p_Body.wantAt >= 0.0) {
        coop::Vec3 s_Lead = p_Body.wantVel * 0.12f;
        s_Lead.z = 0.f;

        if (const float s_Len = std::sqrt(s_Lead.x * s_Lead.x + s_Lead.y * s_Lead.y); s_Len > 0.5f)
            s_Lead = s_Lead * (0.5f / s_Len);

        s_Target = s_Target + s_Lead;
    }

    const coop::Vec3 s_Err = s_Target - s_Is.pos;
    const float s_Flat = std::sqrt(s_Err.x * s_Err.x + s_Err.y * s_Err.y);
    const float s_Off = coop::Distance(s_Is.pos, p_Body.want.pos);
    ZRagdollHandler* s_Ragdoll = p_Body.actor->m_pRagdollHandler;

    if (!s_Ragdoll || p_Dt <= 0.f || p_Body.stage == MovedBody::Waiting)
        return s_Off;

    // Moved, not pushed: a share of what is left each frame, so a drag trails its stream by some
    // 60 ms and a body let go of ends exactly there. Far off (the drag began before we knew of it, or
    // the body slid somewhere else here) it goes at once.
    if (m_BodyMoveMode != 1 && RagdollMover::Available()) {
        const bool s_Jump = s_Off > 6.f || p_Body.hiddenMove;
        const float s_Share = s_Jump ? 1.f : 1.f - std::exp(-p_Dt / 0.06f);

        // Just moved a long way at once: the engine's own idea of where it is follows a moment later,
        // and correcting from the old one would send it as far again.
        if (m_Now < p_Body.jumpedAt + 0.1)
            return s_Off;

        if (s_Off < 0.01f || RagdollMover::Shift(s_Ragdoll, s_Err * s_Share)) {
            p_Body.placed = true;
            p_Body.vel = {};

            if (s_Jump && s_Off >= 0.01f) {
                p_Body.jumpedAt = m_Now;
                p_Body.hasPrev = false; // (its way there is no speed)
            }

            return s_Off; // as measured: where it was put shows next time
        }
    }

    // The speed wanted: towards the place, at most a brisk drag, nothing once there.
    const float s_Top = p_Body.drag ? 3.5f : 2.5f;
    coop::Vec3 s_Want {};

    if (s_Flat > 0.12f) {
        const float s_Speed = std::min(4.f * s_Flat, s_Top);
        s_Want = { s_Err.x / s_Flat * s_Speed, s_Err.y / s_Flat * s_Speed, 0.f };
    }

    coop::Vec3 s_Change = { s_Want.x - p_Body.vel.x, s_Want.y - p_Body.vel.y, 0.f };
    const float s_ChangeLen = std::sqrt(s_Change.x * s_Change.x + s_Change.y * s_Change.y);

    if (s_ChangeLen > 2.f)
        s_Change = s_Change * (2.f / s_ChangeLen);

    // Up a step or a stair: a little lift while the place is higher (never a throw). Caught on
    // something (a railing, a low wall, a chair) for a while: a short hop at a set rising speed (the
    // controller stops pushing once it rises that fast, so it can't fling the body).
    if (m_Now < p_Body.hopUntil)
        s_Change.z = std::clamp(1.6f - p_Body.vel.z, 0.f, 1.2f);
    else if (s_Err.z > 0.25f && s_Flat < 2.5f)
        s_Change.z = std::clamp(std::min(2.f, s_Err.z * 3.f) - p_Body.vel.z, 0.f, 1.5f);

    const float s_Gain = c_PullGain * std::clamp(p_Dt * 60.f, 0.25f, 3.f);
    // Pushed near its root: pushes far from a bone turn it, and a body pushed 0.3 m up its back
    // tumbled and flailed on the way.
    const float4 s_At(s_Is.pos.x, s_Is.pos.y, s_Is.pos.z + m_PullLever, 1.f);
    const float4 s_Push(s_Change.x * s_Gain, s_Change.y * s_Gain, s_Change.z * s_Gain, 0.f);

    for (uint32_t b = 0; b < std::min<uint32_t>(m_PullBoneCount, c_PullBones); ++b)
        Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Call(s_Ragdoll, s_At, s_Push, b, false);

    return s_Off;
}

void SdkWorld::HoldBody(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf) {
    if (!p_Actor || !m_InScene || !CanMoveBodies())
        return;

    auto& s_Body = m_MovedBodies[p_Id];

    if (s_Body.actor != p_Actor) {
        s_Body = {};
        s_Body.actor = p_Actor;
        s_Body.since = s_Body.progressAt = m_Now;
        coop::Transform s_Was;
        ActorTransform(p_Actor, s_Was);
        s_Body.startOff = coop::Distance(s_Was.pos, p_Xf.pos);
        s_Body.startPos = s_Was.pos;

        if (m_Trace) {
            char s_Text[200];
            std::snprintf(s_Text, sizeof(s_Text), "body: %s in the partner's hands, pulled along with their drag (%.1f m from ours)",
                p_Actor->m_sActorName.c_str(), s_Body.startOff);
            m_Trace(s_Text);
        }
    }

    // Picked up again (by the partner) while it settled.
    if (s_Body.stage != MovedBody::Held) {
        s_Body.stage = MovedBody::Held;
        s_Body.since = s_Body.progressAt = m_Now;
        s_Body.bestOff = 1e9f;
        s_Body.hops = 0;
    }

    // The drag's own speed (smoothed: the stream comes in steps).
    if (s_Body.wantAt >= 0.0 && m_Now - s_Body.wantAt > 0.005) {
        const float s_Dt = static_cast<float>(std::min(m_Now - s_Body.wantAt, 0.25));
        const coop::Vec3 s_Inst = (p_Xf.pos - s_Body.wantPrev) * (1.f / s_Dt);
        s_Body.wantVel = s_Body.wantVel + (s_Inst - s_Body.wantVel) * 0.3f;
    }

    if (s_Body.wantAt < 0.0 || m_Now - s_Body.wantAt > 0.005) {
        s_Body.wantPrev = p_Xf.pos;
        s_Body.wantAt = m_Now;
    }

    // Shown again if it was being moved out of sight: someone is dragging it now.
    if (s_Body.hiddenMove) {
        s_Body.hiddenMove = false;
        ZEntityRef s_Ref;
        p_Actor->GetID(s_Ref);
        s_Ref.SetProperty("m_bVisible", true);
    }

    s_Body.drag = true;
    s_Body.lastHeld = m_Now;
    s_Body.want = p_Xf;
}

void SdkWorld::LetGoBody(uint64_t p_Id) {
    const auto s_It = m_MovedBodies.find(p_Id);

    if (s_It == m_MovedBodies.end() || s_It->second.stage != MovedBody::Held)
        return;

    s_It->second.stage = MovedBody::Settling;
    s_It->second.since = s_It->second.progressAt = m_Now;
    s_It->second.bestOff = 1e9f;
    s_It->second.wantVel = {};

    if (m_Trace)
        m_Trace(std::string("body: ") + s_It->second.actor->m_sActorName.c_str() + " let go of by the partner");
}

bool SdkWorld::SomeoneNear(const coop::Vec3& p_Pos, float p_Range) const {
    coop::Transform s_Local;

    if (GetLocalAvatar(s_Local) && coop::Distance(s_Local.pos, p_Pos) < p_Range)
        return true;

    return m_HasPartnerSentXf && coop::Distance(m_PartnerSentXf.pos, p_Pos) < p_Range;
}

void SdkWorld::MoveBodyTo(uint64_t p_Id, ZActor* p_Actor, const coop::Transform& p_Xf, bool p_Hidden) {
    if (!p_Actor || !m_InScene || !CanMoveBodies())
        return;

    // Being pulled already (the partner's drag): it ends where they say.
    if (const auto s_It = m_MovedBodies.find(p_Id); s_It != m_MovedBodies.end() && s_It->second.actor == p_Actor) {
        s_It->second.want = p_Xf;
        return;
    }

    auto& s_Body = m_MovedBodies[p_Id];
    s_Body = {};
    s_Body.actor = p_Actor;
    s_Body.want = p_Xf;
    s_Body.stage = MovedBody::Settling;
    s_Body.since = s_Body.progressAt = m_Now;
    coop::Transform s_Was;
    ActorTransform(p_Actor, s_Was);
    s_Body.startOff = coop::Distance(s_Was.pos, p_Xf.pos);
    s_Body.startPos = s_Was.pos;

    // Moved out of sight only when nobody is near where it lies or where it goes (a body sliding
    // across the floor by itself is no sight to see). Near a player it moves in plain view: hidden,
    // it was a body that vanished in front of them (and stayed gone when the pull stalled).
    if (p_Hidden && !SomeoneNear(s_Was.pos, 25.f) && !SomeoneNear(p_Xf.pos, 25.f)) {
        s_Body.hiddenMove = true;
        ZEntityRef s_Ref;
        p_Actor->GetID(s_Ref);
        s_Ref.SetProperty("m_bVisible", false);
    }
}

void SdkWorld::ForgetMovedBody(uint64_t p_Id) {
    const auto s_It = m_MovedBodies.find(p_Id);

    if (s_It == m_MovedBodies.end())
        return;

    if (m_InScene && s_It->second.actor && s_It->second.hiddenMove) {
        ZEntityRef s_Ref;
        s_It->second.actor->GetID(s_Ref);
        s_Ref.SetProperty("m_bVisible", true);
    }

    m_MovedBodies.erase(s_It);
}

void SdkWorld::UpdateMovedBodies() {
    const float s_Dt = static_cast<float>(std::clamp(m_Now - m_LastBodyPull, 0.0, 0.1));
    m_LastBodyPull = m_Now;

    if (m_MovedBodies.empty())
        return;

    if (!m_InScene) {
        m_MovedBodies.clear();
        return;
    }

    std::vector<uint64_t> s_Done;
    std::vector<std::pair<uint64_t, ZActor*>> s_Unseen;

    for (auto& [s_Id, s_Body] : m_MovedBodies) {
        ZActor* s_Actor = s_Body.actor;

        // Gone from the scene, or not this actor any more.
        if (!s_Actor || FindNpc(s_Id) != s_Actor) {
            s_Done.push_back(s_Id);
            continue;
        }

        // Our own 47 took it (dragging, dumping): the game's from here.
        if (s_Actor != m_RemoteVictim && (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped)) {
            if (m_Trace)
                m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + " taken by our 47");

            s_Done.push_back(s_Id);
            continue;
        }

        // The partner's stream stopped without a word: let go.
        if (s_Body.stage == MovedBody::Held && m_Now - s_Body.lastHeld > 0.6)
            LetGoBody(s_Id);

        // A retry's wait over: pulled again.
        if (s_Body.stage == MovedBody::Waiting && m_Now >= s_Body.since) {
            s_Body.stage = MovedBody::Settling;
            s_Body.since = s_Body.progressAt = m_Now;
            s_Body.bestOff = 1e9f;
            s_Body.hops = 0;
        }

        const float s_Off = PullBody(s_Body, s_Dt);
        const float s_Speed = std::sqrt(s_Body.vel.x * s_Body.vel.x + s_Body.vel.y * s_Body.vel.y);

        if (s_Body.stage == MovedBody::Waiting)
            continue;

        // Getting nearer, or caught: well off, no nearer for a second and standing still (not just
        // slow to get going: a body at rest takes a moment, and an early hop in game lifted one onto
        // a table), a short hop (up to 2 a try) frees it from a step's edge, a railing, a chair's leg.
        if (s_Off < s_Body.bestOff - 0.1f) {
            s_Body.bestOff = s_Off;
            s_Body.progressAt = m_Now;
        }
        else if (m_Now - s_Body.since > 1.5 && m_Now - s_Body.progressAt > 1.0 && s_Off > 0.8f && s_Speed < 0.15f && s_Body.hops < 2 &&
            m_Now >= s_Body.hopUntil + 1.0) {
            s_Body.hopUntil = m_Now + 0.12;
            s_Body.progressAt = m_Now;
            ++s_Body.hops;
            ++m_BodyHops;

            if (m_Trace) {
                char s_Text[160];
                std::snprintf(s_Text, sizeof(s_Text), "body: %s caught %.1f m off, hop %d", s_Actor->m_sActorName.c_str(), s_Off, s_Body.hops);
                m_Trace(s_Text);
            }
        }

        if (s_Body.stage != MovedBody::Settling)
            continue;

        // Time to get there: longer for a longer way (a long drag let go of far behind the stream).
        const double s_For = m_Now - s_Body.since;
        const double s_Allowed = std::clamp(3.0 + 0.6 * s_Body.startOff, 3.0, 8.0);
        // Placed exactly, it can be asked for exactly; after a moment what the ground here allows will do.
        const bool s_There = s_Off < (s_Body.placed && s_For < 1.2 ? 0.08f : 0.35f) && s_Speed < 0.4f;
        coop::Transform s_Now;
        const bool s_Level = ActorTransform(s_Actor, s_Now) && std::fabs(s_Now.pos.z - s_Body.want.pos.z) < 0.5f;

        // There and still (or near enough, on the right floor, when time is up): done.
        if (s_There || (s_For > s_Allowed && s_Off < 1.25f && s_Level)) {
            ++m_BodyMovesOk;
            AgreeBody(s_Id, s_Actor);

            if (m_Trace) {
                char s_Text[240];
                std::snprintf(s_Text, sizeof(s_Text), "body: %s lies where the partner left it (%.2f m off, pulled %.1f m, moved %.1f m, %d hops, try %d)",
                    s_Actor->m_sActorName.c_str(), s_Off, s_Body.startOff, coop::Distance(s_Now.pos, s_Body.startPos), s_Body.hops, s_Body.tries + 1);
                m_Trace(s_Text);
            }

            s_Done.push_back(s_Id);
            continue;
        }

        if (s_For <= s_Allowed)
            continue;

        // Stalled: tried again a little later (it may have been caught on a door that opens, or
        // under another body), twice. After that it stays where it is, in plain view: a body that
        // vanished was worse than one a few metres off. Our AI doesn't see it then, so it raises no
        // alarm the partner's game wouldn't.
        if (s_Body.tries < 2) {
            ++s_Body.tries;
            ++m_BodyRetries;
            s_Body.stage = MovedBody::Waiting;
            s_Body.since = m_Now + 2.5;

            if (m_Trace) {
                char s_Text[200];
                std::snprintf(s_Text, sizeof(s_Text), "body: %s stalled %.1f m off, trying again in 2.5 s", s_Actor->m_sActorName.c_str(), s_Off);
                m_Trace(s_Text);
            }

            continue;
        }

        ++m_BodyMovesFailed;

        if (m_Trace) {
            char s_Text[220];
            std::snprintf(s_Text, sizeof(s_Text), "body: %s couldn't be pulled there (%.1f m off of %.1f): left in view, unseen to our AI",
                s_Actor->m_sActorName.c_str(), s_Off, s_Body.startOff);
            m_Trace(s_Text);
        }

        AgreeBody(s_Id, s_Actor);
        s_Unseen.emplace_back(s_Id, s_Actor);
        s_Done.push_back(s_Id);
    }

    for (const uint64_t s_Id : s_Done) {
        if (const auto s_It = m_MovedBodies.find(s_Id); s_It != m_MovedBodies.end()) {
            if (FindNpc(s_Id) != s_It->second.actor)
                m_MovedBodies.erase(s_It);
            else
                ForgetMovedBody(s_Id); // shown again if it was moved out of sight
        }
    }

    for (const auto& [s_Id, s_Actor] : s_Unseen)
        MakeBodyUnseen(s_Id, s_Actor);
}

void SdkWorld::MakeBodyUnseen(uint64_t p_Id, ZActor* p_Actor) {
    auto& s_Body = m_Bodies[p_Id];
    const auto s_Scene = Globals::Hitman5Module->m_pEntitySceneContext->m_pScene;

    if (!p_Actor || !p_Actor->m_bEnabled || s_Body.unseen || !s_Scene)
        return;

    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (ZEntityRef s_Unseen = SpawnQn(c_PartnerUnseenJson, "HitmanCoopBodyUnseen", s_Scene.m_entityRef, m_UnseenFactories)) {
        if (s_Unseen.SetProperty("m_rActor", TEntityRef<ZActor>(s_Ref))) {
            s_Unseen.GetEntity()->Activate(0);
            m_BodyUnseen.push_back(s_Unseen);
            s_Body.unseen = true;
        }
    }
}

void SdkWorld::HideBodyForPartner(uint64_t p_Id, ZActor* p_Actor, bool p_PutAway) {
    // Hidden with the game's own flag for a body in a closet or a container, and out of sight.
    // Players saw guards here still find a body hidden like that: so it is also taken out of the
    // mission as the game does with a body put away (disabled: no physics, nothing to find), and,
    // if it stays in, made unseen to the AI (the switch the stand-in has).
    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);
    p_Actor->m_bBodyHidden = true;
    s_Ref.SetProperty("m_bVisible", false);
    s_Ref.SignalInputPin(ZString("Disable"));

    // Not pulled anywhere any more (a pull's end shows it again: a body back out of the bin).
    if (const auto s_It = m_MovedBodies.find(p_Id); s_It != m_MovedBodies.end()) {
        s_It->second.hiddenMove = false;
        m_MovedBodies.erase(s_It);
    }

    AgreeBody(p_Id, p_Actor);
    auto& s_Body = m_Bodies[p_Id];
    s_Body.hidden = true;
    s_Body.peerHidden = true;
    p_Actor->m_bUnk38 = true;
    p_Actor->m_bUnk39 = true;
    p_Actor->m_bHasAIIcon = false;
    p_Actor->m_bBlockDisguisePickup = true;
    MakeBodyUnseen(p_Id, p_Actor);

    if (m_Trace)
        m_Trace(std::string("body: ") + p_Actor->m_sActorName.c_str() + (p_PutAway ? " put away" : " moved") + " by the partner, hidden here" +
            (p_Actor->m_bEnabled ? ", still in the mission" : ", taken out of the mission") + (s_Body.unseen ? ", unseen to the AI" : ""));
}

std::string SdkWorld::DescribeMovedBodies() const {
    static constexpr const char* c_Stages[] = { "held", "settling", "waiting to retry" };
    std::string s_Out = std::to_string(m_MovedBodies.size()) + " being placed, " + std::to_string(m_BodyMovesOk) + " placed, " +
        std::to_string(m_BodyMovesFailed) + " failed, " + std::to_string(m_BodyHops) + " hops, " + std::to_string(m_BodyRetries) + " retries" + (m_BodiesStuck ? " (bodies can't be moved in this game build: hidden instead)" : "") +
        (!Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Exists() ? " (ragdoll push not found)" : "") + ", mode " + std::to_string(m_BodyMoveMode) +
        ", ragdoll mover " + RagdollMover::State();

    for (const auto& [s_Id, s_Body] : m_MovedBodies) {
        coop::Transform s_Is;
        const float s_Off = s_Body.actor && ActorTransform(s_Body.actor, s_Is) ? coop::Distance(s_Is.pos, s_Body.want.pos) : -1.f;
        char s_Text[200];
        std::snprintf(s_Text, sizeof(s_Text), " | %s: %s %.1f s, %.2f m off%s", s_Body.actor ? s_Body.actor->m_sActorName.c_str() : "?",
            c_Stages[s_Body.stage], m_Now - s_Body.since, s_Off, s_Body.hiddenMove ? ", out of sight" : "");
        s_Out += s_Text;
    }

    return s_Out;
}

// Test: "bodymove <x> <y> <z>" puts the nearest body there as the partner's word would (ragdoll
// off, placed, ragdoll on, checked); "bodymove drag" follows our 47 1.2 m ahead for 3 s as a
// partner's drag would (needs a frozen pose: its own); "bodymove mode <n>"; "bodymove" says how
// they are.
std::string SdkWorld::BodyMoveTest(const std::string& p_Arg) {
    if (p_Arg.rfind("mode ", 0) == 0) {
        SetBodyMoveMode(std::atoi(p_Arg.c_str() + 5));
        return "bodymove: mode " + std::to_string(m_BodyMoveMode);
    }

    if (p_Arg.rfind("lever ", 0) == 0) {
        m_PullLever = std::clamp(static_cast<float>(std::atof(p_Arg.c_str() + 6)), -0.5f, 1.f);
        return "bodymove: pushes " + std::to_string(m_PullLever) + " m above the root";
    }

    if (p_Arg.rfind("bones ", 0) == 0) {
        m_PullBoneCount = static_cast<uint32_t>(std::clamp(std::atoi(p_Arg.c_str() + 6), 1, static_cast<int>(c_PullBones)));
        return "bodymove: pushes on " + std::to_string(m_PullBoneCount) + " bones";
    }

    if (p_Arg.empty())
        return "bodymove: " + DescribeMovedBodies();

    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "bodymove: no 47";

    ZActor* s_Best = nullptr;
    uint64_t s_BestId = 0;
    float s_BestD = 30.f;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && ActorDown(s_Actor) && ActorTransform(s_Actor, s_Xf))
            if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_BestD) {
                s_Best = s_Actor;
                s_BestId = s_Id;
                s_BestD = s_D;
            }
    }

    if (!s_Best)
        return "bodymove: no body within 30 m";

    coop::Transform s_Was;
    ActorTransform(s_Best, s_Was);

    if (p_Arg == "drag") {
        m_BodyDragTestId = s_BestId;
        m_BodyDragTestUntil = m_Now + 3.0;
        return std::string("bodymove: dragging ") + s_Best->m_sActorName.c_str() + " for 3 s";
    }

    coop::Transform s_To = s_Was;

    // here: 1.5 m in front of our 47, on its floor (characters face -Y), out of sight as for the
    // partner's word; pull: 3 m in front, in sight.
    const bool s_Pull = p_Arg == "pull";

    if (p_Arg == "here" || s_Pull)
        s_To.pos = s_Local.pos + QRotate(s_Local.rot, { s_Pull ? 0.f : -1.6f, s_Pull ? -3.f : -1.2f, 0.f }); // (here: ahead and to the left)
    else if (coop::Vec3 s_By; std::sscanf(p_Arg.c_str(), "off %f %f %f", &s_By.x, &s_By.y, &s_By.z) == 3)
        s_To.pos = s_To.pos + s_By; // from where it lies, through whatever is in between
    else if (std::sscanf(p_Arg.c_str(), "%f %f %f", &s_To.pos.x, &s_To.pos.y, &s_To.pos.z) != 3)
        return "bodymove: bodymove [x y z | off dx dy dz | here | pull | drag | mode n]";

    MoveBodyTo(s_BestId, s_Best, s_To, !s_Pull);
    char s_Text[260];
    std::snprintf(s_Text, sizeof(s_Text), "bodymove: %s (%d rigid bodies) from (%.2f %.2f %.2f) to (%.2f %.2f %.2f): %s", s_Best->m_sActorName.c_str(),
        RagdollMover::BodyCount(s_Best->m_pRagdollHandler), s_Was.pos.x, s_Was.pos.y, s_Was.pos.z, s_To.pos.x, s_To.pos.y, s_To.pos.z,
        m_MovedBodies.count(s_BestId) ? "moving" : "can't move bodies");
    return s_Text;
}

// Test: "bodyprobe <method> <metres>": tries one way of moving the nearest body that far ahead of
// our 47 and logs where it really is, frame by frame. 0: its matrix set once; 1: ragdoll off, set
// every frame, ragdoll on at frame 90; 2: physics impulses towards the place; 3: revived, placed,
// put down again without a ragdoll, placed; 4: ragdoll off, a few frames' wait, set with the cached
// matrix updated, ragdoll on at frame 90.
std::string SdkWorld::BodyProbeStart(const std::string& p_Arg) {
    int s_Method = 0;
    float s_Metres = 3.f;
    std::sscanf(p_Arg.c_str(), "%d %f", &s_Method, &s_Metres);
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "bodyprobe: no 47";

    ZActor* s_Best = nullptr;
    uint64_t s_BestId = 0;
    float s_BestD = 30.f;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && ActorDown(s_Actor) && ActorTransform(s_Actor, s_Xf))
            if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_BestD) {
                s_Best = s_Actor;
                s_BestId = s_Id;
                s_BestD = s_D;
            }
    }

    if (!s_Best)
        return "bodyprobe: no body within 30 m";

    m_Probe = {};
    m_Probe.id = s_BestId;
    m_Probe.actor = s_Best;
    m_Probe.method = s_Method;
    ActorTransform(s_Best, m_Probe.from);
    m_Probe.to = m_Probe.from;
    m_Probe.to.pos = s_Local.pos + QRotate(s_Local.rot, { 0.f, -s_Metres, 0.f });
    m_Probe.to.pos.z = m_Probe.from.pos.z;
    m_Probe.active = true;

    char s_Text[220];
    std::snprintf(s_Text, sizeof(s_Text), "bodyprobe: method %d on %s from (%.2f %.2f %.2f) to (%.2f %.2f %.2f), %.2f m; ragdoll handler %p",
        s_Method, s_Best->m_sActorName.c_str(), m_Probe.from.pos.x, m_Probe.from.pos.y, m_Probe.from.pos.z, m_Probe.to.pos.x, m_Probe.to.pos.y,
        m_Probe.to.pos.z, coop::Distance(m_Probe.from.pos, m_Probe.to.pos), static_cast<void*>(s_Best->m_pRagdollHandler));
    return s_Text;
}

void SdkWorld::UpdateBodyProbe() {
    if (!m_Probe.active)
        return;

    ZActor* s_Actor = m_Probe.actor;

    if (!m_InScene || FindNpc(m_Probe.id) != s_Actor) {
        m_Probe.active = false;
        return;
    }

    const int f = m_Probe.frame++;
    ZEntityRef s_Ref;
    s_Actor->GetID(s_Ref);
    auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();
    auto* s_Character = static_cast<ZHM5BaseCharacter*>(s_Actor);

    // Where it is now, before this frame's step.
    coop::Transform s_Is;
    ActorTransform(s_Actor, s_Is);

    if (f == 1 || f == 2 || f == 5 || f == 10 || f == 30 || f == 60 || f == 89 || f == 92 || f == 100 || f == 120 || f == 150) {
        char s_Text[240];
        std::snprintf(s_Text, sizeof(s_Text), "bodyprobe: method %d frame %d: at (%.2f %.2f %.2f), %.2f m from where it lay, %.2f m from the target; dead=%d alive=%d",
            m_Probe.method, f, s_Is.pos.x, s_Is.pos.y, s_Is.pos.z, coop::Distance(s_Is.pos, m_Probe.from.pos), coop::Distance(s_Is.pos, m_Probe.to.pos),
            s_Actor->IsDead() ? 1 : 0, s_Actor->IsAlive() ? 1 : 0);

        if (m_Trace)
            m_Trace(s_Text);
    }

    const auto s_Set = [&] {
        if (s_Spatial)
            s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(m_Probe.to));
    };

    switch (m_Probe.method) {
        case 0:
            if (f == 0)
                s_Set();
            break;

        case 1:
            if (f == 0)
                Functions::ZHM5BaseCharacter_DeactivateRagdoll->Call(s_Character);

            if (f < 90)
                s_Set();
            else if (f == 90)
                Functions::ZHM5BaseCharacter_ActivateRagdoll->Call(s_Character, false);

            break;

        case 2:
            // A push towards the place on each of its first bones, every frame for a second.
            if (f < 60 && s_Actor->m_pRagdollHandler && Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Exists()) {
                coop::Vec3 s_Dir = m_Probe.to.pos - s_Is.pos;
                const float s_Len = coop::Distance(m_Probe.to.pos, s_Is.pos);

                if (s_Len > 0.2f) {
                    s_Dir = { s_Dir.x / s_Len * 6.f, s_Dir.y / s_Len * 6.f, 1.5f };

                    for (uint32_t b = 0; b < 12; ++b)
                        Functions::ZRagdollHandler_ApplyImpulseOnRagdoll->Call(s_Actor->m_pRagdollHandler, float4(s_Is.pos.x, s_Is.pos.y, s_Is.pos.z + 0.3f, 1.f),
                            float4(s_Dir.x, s_Dir.y, s_Dir.z, 0.f), b, false);
                }
            }

            break;

        case 3:
            if (f == 0 && Functions::ZActor_ReviveActor->Exists())
                Functions::ZActor_ReviveActor->Call(s_Actor);

            if (f > 0 && f < 90)
                s_Set();

            if (f == 30)
                KillForPartner(s_Actor, EDamageEvent::eDE_UNDEFINED, EDeathBehavior::eDB_NO_RAGDOLL);

            break;

        case 4:
            if (f == 0)
                Functions::ZHM5BaseCharacter_DeactivateRagdoll->Call(s_Character);

            if (f >= 6 && f < 90) {
                s_Set();

                if (s_Spatial)
                    Functions::ZSpatialEntity_UpdateCachedWorldMat->Call(s_Spatial);
            }
            else if (f == 90)
                Functions::ZHM5BaseCharacter_ActivateRagdoll->Call(s_Character, false);

            break;
    }

    if (f >= 150)
        m_Probe.active = false;
}

// The drag test's frame: the body 1.2 m ahead of our 47, as a partner's stream would put it.
void SdkWorld::UpdateBodyDragTest() {
    if (!m_BodyDragTestId)
        return;

    ZActor* s_Actor = FindNpc(m_BodyDragTestId);
    coop::Transform s_Local;

    if (!s_Actor || m_Now > m_BodyDragTestUntil || !GetLocalAvatar(s_Local)) {
        LetGoBody(m_BodyDragTestId);
        m_BodyDragTestId = 0;
        return;
    }

    // Characters face -Y.
    coop::Transform s_Xf = s_Local;
    s_Xf.pos = s_Local.pos + QRotate(s_Local.rot, { 1.5f, -2.5f, 0.f }); // (ahead and to the right: away from where "pull" leaves it)
    HoldBody(m_BodyDragTestId, s_Actor, s_Xf);
}

void SdkWorld::CollectBodyChanges(std::vector<coop::ItemChange>& p_Out) {
    if (m_NpcsById.empty())
        return;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (!s_Actor || !ActorDown(s_Actor) || !ActorTransform(s_Actor, s_Xf))
            continue;

        const auto [s_It, s_New] = m_Bodies.try_emplace(s_Id);
        auto& s_Body = s_It->second;

        if (s_New) {
            s_Body.downAt = m_Now;
            s_Body.hidden = s_Actor->m_bBodyHidden;
        }

        // Put away in the partner's game: nothing to drag here and no knock-out icon over it (players
        // dragged the invisible body, and guards saw it while it was dragged). The game may set
        // these again, so on every scan.
        if (s_Body.peerHidden) {
            s_Actor->m_bUnk38 = true; // close combat blocked
            s_Actor->m_bUnk39 = true; // drag blocked
            s_Actor->m_bHasAIIcon = false;
            // And its clothes can't be taken: players were offered the outfit of a body the partner
            // had put in a container, where it was last seen.
            s_Actor->m_bBlockDisguisePickup = true;
        }

        // Stripped, by whatever the game does to strip it (the outfit itself often stays as it
        // was): told to the partner, unless it is their doing (see ApplyPeerBodyOutfit).
        if (!s_Body.clothKnown) {
            s_Body.clothKnown = true;
            s_Body.cloth = s_Actor->m_bHasClothOutfit;
        }
        else if (s_Body.cloth && !s_Actor->m_bHasClothOutfit) {
            s_Body.cloth = false;

            if (const std::string s_Repo = s_Actor->m_rOutfit.m_pInterfaceRef ? OutfitKitToRepositoryId(s_Actor->m_rOutfit.m_pInterfaceRef) : std::string(); !s_Repo.empty()) {
                Tell("Coop_BodyOutfit", std::to_string(s_Id) + " " + s_Repo + " " + std::to_string(s_Actor->m_nOutfitCharset) + " " +
                    std::to_string(s_Actor->m_nOutfitVariation) + " 1");

                if (m_Trace)
                    m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + " stripped (seen by its clothes), told to the partner");
            }
        }
        else if (!s_Body.cloth && s_Actor->m_bHasClothOutfit)
            s_Body.cloth = true;

        // 47 took its clothes: it wears something else now, told to the partner (also told as the
        // game does it, see OnActorOutfitSet).
        if (!s_Body.outfitKnown)
            RememberBodyOutfit(s_Body, s_Actor);
        else if (s_Actor->m_rOutfit.m_pInterfaceRef != s_Body.kit || s_Actor->m_nOutfitCharset != s_Body.charset ||
            s_Actor->m_nOutfitVariation != s_Body.variation) {
            RememberBodyOutfit(s_Body, s_Actor);
            const std::string s_Repo = s_Actor->m_rOutfit.m_pInterfaceRef ? OutfitKitToRepositoryId(s_Actor->m_rOutfit.m_pInterfaceRef) : std::string();

            if (!s_Repo.empty()) {
                Tell("Coop_BodyOutfit", std::to_string(s_Id) + " " + s_Repo + " " + std::to_string(s_Body.charset) + " " +
                    std::to_string(s_Body.variation) + (s_Actor->m_bHasClothOutfit ? " 0" : " 1"));

                if (m_Trace)
                    m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + " now wears " + s_Repo + ", told to the partner");
            }
        }

        // In our 47's hands (even right after the takedown).
        if (s_Actor != m_RemoteVictim && (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped))
            s_Body.handled = true;

        // Where it fell, in each game its own way (a fall takes a few seconds): nothing to tell. The
        // partner's victim moves with their stream.
        if (m_Now - s_Body.downAt < 4.0 || s_Actor == m_RemoteVictim) {
            s_Body.agreed = s_Body.last = s_Xf.pos;
            s_Body.stillSince = m_Now;
            continue;
        }

        if (coop::Distance(s_Xf.pos, s_Body.last) > 0.05f) {
            s_Body.last = s_Xf.pos;
            s_Body.stillSince = m_Now;
        }

        if (s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped)
            continue;

        // Where it came to lie, once, when it fell in our game (not one we put down for the
        // partner): theirs fell its own way, and may lie somewhere else (down stairs, say).
        if (!s_Body.restTold && !s_Body.handled && !s_Body.hidden && !m_DownForPartner.count(s_Id) && !m_MovedBodies.count(s_Id) &&
            m_Now - s_Body.stillSince > 1.0) {
            s_Body.restTold = true;
            p_Out.push_back({ s_Id, static_cast<uint8_t>(coop::ItemFlag_Body | coop::ItemFlag_Rest), s_Xf });
        }

        const bool s_Hidden = s_Actor->m_bBodyHidden;
        // Dragged or dumped by our 47, more than a nudge, and at rest for a moment. A body sliding
        // or settling by itself (each game's physics its own way) isn't news: told as moved, the
        // partner's game hid it, and players saw bodies vanish that nobody had touched.
        const bool s_Moved = s_Body.handled && coop::Distance(s_Xf.pos, s_Body.agreed) > 1.5f && m_Now - s_Body.stillSince > 0.6;

        // Put away (or out again) only counts when our 47 did it, as for a move.
        if ((s_Hidden == s_Body.hidden || !s_Body.handled) && !s_Moved)
            continue;

        s_Body.hidden = s_Hidden;
        s_Body.agreed = s_Xf.pos;
        s_Body.handled = false;
        p_Out.push_back({ s_Id, static_cast<uint8_t>(coop::ItemFlag_Body | (s_Hidden ? coop::ItemFlag_BodyHidden : 0)), s_Xf });

        if (m_Trace)
            m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + (s_Hidden ? " put away" : " moved") + ", told to the partner");
    }

    // A body the game took out of the mission (disabled) after our 47 put it away somewhere (only
    // then: the game takes bodies out for other reasons too).
    for (auto& [s_Id, s_Body] : m_Bodies) {
        if (s_Body.gone || s_Body.hidden || !s_Body.handled || m_NpcsById.contains(s_Id))
            continue;

        for (const auto& s_Entry : Globals::ActorManager->m_activatedActors) {
            if (s_Entry.m_pInterfaceRef && !s_Entry.m_pInterfaceRef->m_bEnabled && s_Entry.m_entityRef &&
                s_Entry.m_entityRef->GetType() && s_Entry.m_entityRef->GetType()->m_nEntityID == s_Id) {
                s_Body.gone = s_Body.hidden = true;
                coop::Transform s_Where;
                s_Where.pos = s_Body.agreed;
                p_Out.push_back({ s_Id, static_cast<uint8_t>(coop::ItemFlag_Body | coop::ItemFlag_BodyHidden), s_Where });
                break;
            }
        }
    }
}

void SdkWorld::ApplyPeerBody(const coop::ItemChange& p_Change) {
    ZActor* s_Actor = FindNpc(p_Change.id);

    // In our 47's hands right now, or not a body here (yet).
    if (!s_Actor || s_Actor == m_LocalVictim || !ActorDown(s_Actor) || s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped)
        return;

    coop::Transform s_Ours;
    const bool s_HaveOurs = ActorTransform(s_Actor, s_Ours);
    const float s_Off = s_HaveOurs ? coop::Distance(s_Ours.pos, p_Change.xf.pos) : 0.f;

    // Where it came to lie in the game it fell in. Ours is the partner's (put down here for them),
    // and fell its own way (each PC's ragdoll does): far off, it goes where theirs lies.
    if (p_Change.flags & coop::ItemFlag_Rest) {
        auto& s_Body = m_Bodies[p_Change.id];

        if (!m_DownForPartner.count(p_Change.id) || m_MovedBodies.count(p_Change.id) || s_Body.handled || s_Body.hidden || s_Body.peerHidden)
            return;

        const bool s_Move = s_Off > 1.5f && CanMoveBodies();

        if (m_Trace) {
            char s_Text[200];
            std::snprintf(s_Text, sizeof(s_Text), "body: %s lies %.1f m from where it lies for the partner%s", s_Actor->m_sActorName.c_str(), s_Off,
                s_Move ? ", moved there" : "");
            m_Trace(s_Text);
        }

        if (s_Move)
            MoveBodyTo(p_Change.id, s_Actor, p_Change.xf);

        return;
    }

    // At rest there: the partner has let go of it.
    if (s_Actor == m_RemoteVictim)
        ReleaseRemoteVictim();

    const bool s_PutAway = (p_Change.flags & coop::ItemFlag_BodyHidden) != 0;

    // Dragged or dumped somewhere: ours goes there too (followed already if we saw the drag).
    if (!s_PutAway && CanMoveBodies()) {
        if (s_Off > 0.75f || m_MovedBodies.count(p_Change.id))
            MoveBodyTo(p_Change.id, s_Actor, p_Change.xf);

        auto& s_Body = m_Bodies[p_Change.id];
        s_Body.agreed = s_Body.last = p_Change.xf.pos;
        s_Body.stillSince = m_Now;
        s_Body.handled = false;

        if (m_Trace) {
            char s_Text[200];
            std::snprintf(s_Text, sizeof(s_Text), "body: %s moved by the partner, ours put there (%.1f m from where it lay)", s_Actor->m_sActorName.c_str(), s_Off);
            m_Trace(s_Text);
        }

        return;
    }

    HideBodyForPartner(p_Change.id, s_Actor, s_PutAway);
}

// 47 taking a body's clothes leaves its outfit as it was and sets it again "nude": the fields the
// scan compares don't change (players saw stripped bodies keep their clothes on the partner's
// screen), so the game's own call tells.
void SdkWorld::OnActorOutfitSet(ZActor* p_Actor, ZGlobalOutfitKit* p_Kit, int32_t p_Charset, int32_t p_Variation, bool p_Nude) {
    if (m_ApplyingBodyOutfit || !m_InScene || !p_Actor || p_Actor == m_PartnerActor || !p_Kit || !ActorDown(p_Actor))
        return;

    ZEntityRef s_Ref;
    p_Actor->GetID(s_Ref);

    if (!s_Ref || !s_Ref->GetType())
        return;

    const uint64_t s_Id = s_Ref->GetType()->m_nEntityID;

    if (const auto s_It = m_NpcsById.find(s_Id); s_It == m_NpcsById.end() || s_It->second != p_Actor)
        return;

    const std::string s_Repo = OutfitKitToRepositoryId(p_Kit);

    if (s_Repo.empty())
        return;

    Tell("Coop_BodyOutfit", std::to_string(s_Id) + " " + s_Repo + " " + std::to_string(p_Charset) + " " +
        std::to_string(p_Variation) + " " + (p_Nude ? "1" : "0"));

    // The scan takes what it wears from here on, without telling it again.
    auto [s_It, s_New] = m_Bodies.try_emplace(s_Id);
    auto& s_Body = s_It->second;

    if (s_New) {
        s_Body.downAt = m_Now;
        s_Body.hidden = p_Actor->m_bBodyHidden;
    }

    s_Body.outfitKnown = false;
    s_Body.clothKnown = true;
    s_Body.cloth = !p_Nude;

    if (m_Trace)
        m_Trace(std::string("body: ") + p_Actor->m_sActorName.c_str() + (p_Nude ? " stripped" : " dressed") + " in " + s_Repo + ", told to the partner");
}

void SdkWorld::RememberBodyOutfit(Body& p_Body, ZActor* p_Actor) {
    p_Body.outfitKnown = true;
    p_Body.kit = p_Actor->m_rOutfit.m_pInterfaceRef;
    p_Body.charset = p_Actor->m_nOutfitCharset;
    p_Body.variation = p_Actor->m_nOutfitVariation;
}

void SdkWorld::ApplyPeerBodyOutfit(const std::string& p_Text) {
    if (!m_InScene)
        return;

    // Not a body here yet (its knock-out on its way, or the scan hasn't listed it): tried again
    // for a while. Players saw stripped bodies stay dressed for the partner.
    if (!ApplyPeerBodyOutfitNow(p_Text) && m_PendingBodyOutfits.size() < 64)
        m_PendingBodyOutfits.emplace_back(m_Now + 15.0, p_Text);
}

void SdkWorld::RetryPeerBodyOutfits() {
    for (auto s_It = m_PendingBodyOutfits.begin(); s_It != m_PendingBodyOutfits.end();) {
        if (m_Now > s_It->first || ApplyPeerBodyOutfitNow(s_It->second))
            s_It = m_PendingBodyOutfits.erase(s_It);
        else
            ++s_It;
    }
}

bool SdkWorld::ApplyPeerBodyOutfitNow(const std::string& p_Text) {
    std::istringstream s_In(p_Text);
    uint64_t s_Id = 0;
    std::string s_Repo;
    int32_t s_Charset = -1, s_Variation = -1, s_Nude = 0;

    if (!(s_In >> s_Id >> s_Repo >> s_Charset >> s_Variation))
        return true; // nothing to try again

    s_In >> s_Nude; // since 0.13.1: stripped to the underwear

    const auto* s_Kit = FindOutfitKit(s_Repo);

    if (!s_Kit || !s_Kit->m_pInterfaceRef || s_Charset < 0 || static_cast<size_t>(s_Charset) >= s_Kit->m_pInterfaceRef->m_aCharSets.size() ||
        s_Variation < 0)
        return true; // never will be

    ZActor* s_Actor = FindNpc(s_Id);

    if (!s_Actor || !ActorDown(s_Actor))
        return false;

    // In that outfit already, as the partner has it: nothing to do.
    if (s_Actor->m_rOutfit.m_pInterfaceRef == s_Kit->m_pInterfaceRef && s_Actor->m_nOutfitCharset == s_Charset &&
        s_Actor->m_nOutfitVariation == s_Variation && s_Actor->m_bHasClothOutfit == (s_Nude == 0))
        return true;

    m_ApplyingBodyOutfit = true;
    Functions::ZActor_SetOutfit->Call(s_Actor, *s_Kit, s_Charset, s_Variation, s_Nude != 0);
    m_ApplyingBodyOutfit = false;

    // What it wears now is agreed: not told back (neither its outfit nor its clothes).
    auto [s_It, s_New] = m_Bodies.try_emplace(s_Id);
    auto& s_Body = s_It->second;

    if (s_New) {
        s_Body.downAt = m_Now;
        s_Body.hidden = s_Actor->m_bBodyHidden;
    }

    RememberBodyOutfit(s_Body, s_Actor);
    s_Body.clothKnown = true;
    s_Body.cloth = s_Actor->m_bHasClothOutfit;

    // Nothing left to take from it.
    if (s_Nude)
        s_Actor->m_bBlockDisguisePickup = true;

    if (m_Trace)
        m_Trace(std::string("body: ") + s_Actor->m_sActorName.c_str() + (s_Nude ? " stripped" : " now wears " + s_Repo) + ", as on the partner's screen");

    return true;
}

std::string SdkWorld::BodyTest(const std::string& p_Arg) {
    // body | body move | body hide: the nearest body, and the partner's word about it.
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "body: no 47";

    ZActor* s_Best = nullptr;
    uint64_t s_BestId = 0;
    float s_BestD = 30.f;
    coop::Transform s_BestXf;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && ActorDown(s_Actor) && ActorTransform(s_Actor, s_Xf))
            if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_BestD) {
                s_Best = s_Actor;
                s_BestId = s_Id;
                s_BestD = s_D;
                s_BestXf = s_Xf;
            }
    }

    if (!s_Best)
        return "body: none within 30 m";

    char s_Text[256];
    std::snprintf(s_Text, sizeof(s_Text), "%s at (%.2f, %.2f, %.2f), %.1f m: dead=%d dragged=%d dumped=%d hidden=%d", s_Best->m_sActorName.c_str(),
        s_BestXf.pos.x, s_BestXf.pos.y, s_BestXf.pos.z, s_BestD, s_Best->IsDead() ? 1 : 0, s_Best->m_bIsBeingDragged ? 1 : 0,
        s_Best->m_bIsBeingDumped ? 1 : 0, s_Best->m_bBodyHidden ? 1 : 0);

    // As the partner's word: it moved (or was put away) there.
    if (p_Arg == "move" || p_Arg == "hide")
        ApplyPeerBody({ s_BestId, static_cast<uint8_t>(coop::ItemFlag_Body | (p_Arg == "hide" ? coop::ItemFlag_BodyHidden : 0)), s_BestXf });

    // body strip: as 47 taking its clothes does it in our game (the game's call, so the hook tells
    // the partner); body peerstrip: as if the partner had.
    if ((p_Arg == "strip" || p_Arg == "peerstrip") && s_Best->m_rOutfit.m_pInterfaceRef) {
        if (p_Arg == "strip")
            Functions::ZActor_SetOutfit->Call(s_Best, s_Best->m_rOutfit, s_Best->m_nOutfitCharset, s_Best->m_nOutfitVariation, true);
        else
            ApplyPeerBodyOutfit(std::to_string(s_BestId) + " " + OutfitKitToRepositoryId(s_Best->m_rOutfit.m_pInterfaceRef) + " " +
                std::to_string(s_Best->m_nOutfitCharset) + " " + std::to_string(s_Best->m_nOutfitVariation) + " 1");
    }

    ZEntityRef s_Ref;
    s_Best->GetID(s_Ref);

    // body face: our 47 a step from it, facing it (characters face -Y), to take its clothes.
    if (p_Arg == "face") {
        if (auto s_Player = SDK()->GetLocalPlayer()) {
            if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>()) {
                SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();
                float s_Dx = s_BestXf.pos.x - s_Local.pos.x, s_Dy = s_BestXf.pos.y - s_Local.pos.y;
                const float s_Len = std::max(0.01f, std::sqrt(s_Dx * s_Dx + s_Dy * s_Dy));
                s_Dx /= s_Len;
                s_Dy /= s_Len;
                s_M.Trans.x = s_BestXf.pos.x - s_Dx * 0.9f;
                s_M.Trans.y = s_BestXf.pos.y - s_Dy * 0.9f;
                s_M.YAxis.x = -s_Dx; s_M.YAxis.y = -s_Dy; s_M.YAxis.z = 0.f;
                s_M.ZAxis.x = 0.f; s_M.ZAxis.y = 0.f; s_M.ZAxis.z = 1.f;
                s_M.XAxis.x = -s_Dy; s_M.XAxis.y = s_Dx; s_M.XAxis.z = 0.f;
                s_Spatial->SetObjectToWorldMatrixFromEditor(s_M);
            }
        }
    }

    // body deactivate: taken out of the mission the way an entity is (test for a body put away).
    if (p_Arg == "deactivate" && s_Ref.GetEntity())
        s_Ref.GetEntity()->Deactivate(0);

    // body info: what it wears, every way the actor says it, and the words around those fields.
    std::string s_Info;

    if (p_Arg == "info" || p_Arg == "deactivate") {
        char s_Line[400];
        std::snprintf(s_Line, sizeof(s_Line), " | kit %p (%s) repository-id %s charset %d variation %d cloth %d enabled %d activated %d",
            static_cast<void*>(s_Best->m_rOutfit.m_pInterfaceRef),
            s_Best->m_rOutfit.m_pInterfaceRef ? OutfitKitToRepositoryId(s_Best->m_rOutfit.m_pInterfaceRef).c_str() : "-",
            s_Best->m_OutfitRepositoryID.ToString().c_str(), s_Best->m_nOutfitCharset, s_Best->m_nOutfitVariation, s_Best->m_bHasClothOutfit ? 1 : 0,
            s_Best->m_bEnabled ? 1 : 0, s_Best->m_bActorActivated ? 1 : 0);
        s_Info = s_Line;
        s_Info += " | at 0x420" + RigScan::Words(reinterpret_cast<const uint8_t*>(s_Best) + 0x420, 0x30);
        s_Info += " | at 0xFF0" + RigScan::Words(reinterpret_cast<const uint8_t*>(s_Best) + 0xFF0, 0x20);
    }

    return std::string("body: ") + s_Text + s_Info;
}

namespace {
// Drawn: its geometry shown (items in 47's pockets are owned but not drawn). Some items are drawn
// through their other geometry reference.
bool ItemDrawn(const ZHM5Item* p_Item) {
    if (p_Item->m_rGeomentity.m_entityRef)
        return p_Item->m_rGeomentity.m_entityRef.GetProperty<bool>("m_bVisible").Get();

    if (p_Item->m_pGeomEntity.m_entityRef)
        return p_Item->m_pGeomEntity.m_entityRef.GetProperty<bool>("m_bVisible").Get();

    return false;
}

// Where an item is, in our 47's own frame: x to its right, y behind it (characters face -Y), z up.
coop::Vec3 InFrameOf(const coop::Transform& p_Of, const coop::Vec3& p_At) {
    const coop::Quat s_Inv = { -p_Of.rot.x, -p_Of.rot.y, -p_Of.rot.z, p_Of.rot.w };
    return QRotate(s_Inv, p_At - p_Of.pos);
}

// Slung on 47's back (a rifle, a shotgun): behind its spine and above its hips. Held (in a hand,
// raised or lowered), it is at its side or in front. Both are drawn, and the one drawn first was
// taken for the held one: the stand-in held the wrong gun (a Bartoli 12G showed as a Fusil G2).
bool OnBack(const coop::Vec3& p_Local) {
    return p_Local.y > 0.07f && p_Local.z > 0.55f && std::fabs(p_Local.x) < 0.4f;
}
}

std::string SdkWorld::ItemRepository(const ZHM5Item* p_Item) const {
    if (!p_Item || !p_Item->m_pItemConfigDescriptor)
        return {};

    const ZString s_Id = p_Item->m_pItemConfigDescriptor->m_ItemID.ToString();
    std::string s_Text(s_Id.c_str(), s_Id.size());
    return s_Text == "00000000-0000-0000-0000-000000000000" ? std::string() : s_Text;
}

std::string SdkWorld::LocalHeldItem() const {
    // A few times a second: it walks the level's items.
    if (m_Now < m_HeldCheckAt)
        return m_HeldItem;

    m_HeldCheckAt = m_Now + 0.25;
    m_HeldItem.clear();
    m_HeldScoped = false;
    m_BackItem.clear();
    coop::Transform s_Local;

    if (!m_InScene || !GetLocalAvatar(s_Local))
        return m_HeldItem;

    const Owner47 s_Owner;

    if (s_Owner.refs.empty())
        return m_HeldItem;

    // Every drawn item of ours (placed or not, whatever its id): one on the back, one in hand.
    float s_BestHand = 1e9f;

    ForEachItem([&](uint64_t, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        if (!s_Owner.Has(p_Item->m_pOwner) || !p_Item->m_pItemConfigDescriptor || !ItemDrawn(p_Item))
            return;

        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            return;

        const coop::Vec3 s_At = InFrameOf(s_Local, ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos);
        const std::string s_Repo = ItemRepository(p_Item);

        if (s_Repo.empty())
            return;

        if (OnBack(s_At)) {
            if (m_BackItem.empty())
                m_BackItem = s_Repo;

            return;
        }

        // Two in hand (a rare frame mid-swap): the one furthest out in front.
        const float s_Score = s_At.y;

        if (s_Score < s_BestHand) {
            s_BestHand = s_Score;
            m_HeldItem = s_Repo;
            const auto* s_Weapon = p_Ref.QueryInterface<ZHM5ItemWeapon>();
            m_HeldScoped = s_Weapon && s_Weapon->m_bScopedWeapon;
        }
    }, true);

    // Drawn on the back and nothing else: on the back it is.
    return m_HeldItem;
}

std::string SdkWorld::HeldItemsTest() const {
    coop::Transform s_Local;
    const auto s_Player = SDK()->GetLocalPlayer();

    if (!GetLocalAvatar(s_Local) || !s_Player)
        return "held: no 47";

    std::string s_Out;
    int s_Count = 0;
    const Owner47 s_Owner;

    ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        if (!s_Owner.Has(p_Item->m_pOwner))
            return;

        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();
        const coop::Transform s_Xf = s_Spatial ? ToTransform(s_Spatial->GetObjectToWorldMatrix()) : coop::Transform {};
        const coop::Vec3 s_At = InFrameOf(s_Local, s_Xf.pos);
        const bool s_Visible = p_Item->m_rItemVisible.m_entityRef && p_Item->m_rItemVisible.m_entityRef.GetProperty<bool>("m_bValue").Get();
        char s_Line[360];
        std::snprintf(s_Line, sizeof(s_Line), " | %s [%s] drawn=%d visible=%d at x%.2f y%.2f z%.2f%s",
            p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_sTitle.c_str() : "?",
            p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_ItemID.ToString().c_str() : "?", ItemDrawn(p_Item) ? 1 : 0,
            s_Visible ? 1 : 0, s_At.x, s_At.y, s_At.z, OnBack(s_At) ? " (back)" : "");
        s_Out += s_Line;
        ++s_Count;
    }, true);

    m_HeldCheckAt = 0.0;
    const std::string s_Held = LocalHeldItem();
    return "held: " + std::to_string(s_Count) + " owned, in hand [" + s_Held + "], on back [" + m_BackItem + "]" + s_Out;
}

void SdkWorld::SetPartnerHeldItem(const std::string& p_RepositoryId) {
    m_HandSlot.wanted = p_RepositoryId;
}

namespace {
    // Raw memory only, under SEH (no objects, nothing that unwinds): what the game still holds of
    // an item after ReleaseItem. Its attachment table keeps one slot per attach location, each a
    // pointer to the reference of the item attached there, and the handler keeps its weapon and
    // its carried item. Left pointing at an item we then destroy, the next item's attach reads
    // through the freed one: a guest's game went down when the host drew a rifle (0.13.95,
    // HITMAN3+0x174eb05 from ZActorInventoryHandler::FinalizePendingItems).
    // Returns how many references were cleared, or -1 when the memory wasn't as expected.
    int ForgetItemRaw(void* p_AttachmentHandler, void** p_Refs, int p_RefCount, void* p_Item) noexcept {
        int s_Cleared = 0;

        __try {
            for (int i = 0; i < p_RefCount; ++i) {
                if (p_Refs[i * 2] == p_Item) {
                    p_Refs[i * 2] = nullptr;
                    p_Refs[i * 2 + 1] = nullptr;
                    ++s_Cleared;
                }
            }

            if (p_AttachmentHandler) {
                auto* s_Base = static_cast<uint8_t*>(p_AttachmentHandler);

                for (int s_Offset = 0x20; s_Offset <= 0x40; s_Offset += 8) {
                    void** s_Slot = *reinterpret_cast<void***>(s_Base + s_Offset);

                    if (s_Slot && s_Slot[0] == p_Item) {
                        s_Slot[0] = nullptr;
                        s_Slot[1] = nullptr;
                        ++s_Cleared;
                    }
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            s_Cleared = -1;
        }

        return s_Cleared;
    }

    // The game's own attach of what is pending, under SEH: false when it faulted.
    bool FinalizePendingRaw(ZActorInventoryHandler* p_Handler) noexcept {
        __try {
            Functions::ZActorInventoryHandler_FinalizePendingItems->Call(p_Handler);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    void* RawEntity(const ZEntityRef& p_Ref) {
        void* s_Raw = nullptr;
        std::memcpy(&s_Raw, &p_Ref, sizeof(s_Raw));
        return s_Raw;
    }
}

int SdkWorld::ForgetStandInItem(const ZEntityRef& p_Item) {
    if (!m_PartnerActor || !m_PartnerActor->m_pInventoryHandler || !p_Item)
        return 0;

    auto* s_Handler = m_PartnerActor->m_pInventoryHandler;
    const BlackBox::Guarded s_Guard("clearing a taken item from the stand-in");
    // m_rMainWeapon, m_rCarriedItem and the reference after them: three in a row.
    return ForgetItemRaw(s_Handler->m_pAttachmentHandler, reinterpret_cast<void**>(&s_Handler->m_rMainWeapon), 3, RawEntity(p_Item));
}

void SdkWorld::DropStandInItem(StandInSlot& p_Slot) {
    if (p_Slot.item && m_PartnerActor) {
        m_PartnerActor->ReleaseItem(p_Slot.item, false);
        const int s_Forgotten = ForgetStandInItem(p_Slot.item.m_entityRef);
        EngineCalls::DestroyItem(TEntityRef<IItemBase>(p_Slot.item.m_entityRef));
        BlackBox::Note("standin", "item %s taken (%d stale refs cleared%s)", p_Slot.shown.c_str(), s_Forgotten,
            s_Forgotten < 0 ? ": layout not as expected" : "");
        m_StandInChangedAt = m_Now;

        if (m_Trace)
            m_Trace("held item: " + p_Slot.shown + " taken from the stand-in");
    }

    p_Slot.item = {};
    p_Slot.shown.clear();
}

void SdkWorld::UpdateStandInItem() {
    if (!m_InScene || !m_PartnerActor || !m_PartnerActor->m_pInventoryHandler || !Globals::WorldInventory)
        return;

    UpdateStandInSlot(m_HandSlot, "hand");
    UpdateStandInSlot(m_BackSlot, "back");
}

void SdkWorld::UpdateStandInSlot(StandInSlot& p_Slot, const char* p_Where) {
    // Hidden (out of the mission, or far off): nothing to give away. The same item in hand and on
    // the back (a frame mid-draw): only in hand.
    std::string s_Want = m_PartnerHidden ? std::string() : p_Slot.wanted;

    if (&p_Slot == &m_BackSlot && s_Want == m_HandSlot.wanted)
        s_Want.clear();

    // Asked for already: the copy is on its way (a few frames while its resource loads). One that
    // never came in 5 s is let go of (its late answer is ignored, see OnStandInItemCreated).
    if (p_Slot.ticket && m_Now - p_Slot.askedAt < 5.0)
        return;

    p_Slot.ticket = 0;

    if (s_Want == p_Slot.shown && (s_Want.empty() || p_Slot.item))
        return;

    DropStandInItem(p_Slot);

    // An item the game can't make here (not in this mission's resources) is tried again later.
    // After a fault in the game's attach, this stand-in is given nothing more.
    if (s_Want.empty() || m_StandInItemsOff || (s_Want == p_Slot.failedFor && m_Now - p_Slot.failedAt < 10.0))
        return;

    ZEntityRef s_ActorRef = m_PartnerActor->m_pInventoryHandler->m_rActor.m_entityRef;

    if (!s_ActorRef)
        return;

    const uint64_t s_NewId = Functions::ZEntityManager_GenerateDynamicObjectID->Call(Globals::EntityManager, s_ActorRef,
        EDynamicEntityType::eDET_CharacterInventoryItem, 0);
    const ZMemberDelegate<SdkWorld, void(uint32_t, TEntityRef<IItemBase>)> s_Delegate(this, &SdkWorld::OnStandInItemCreated);
    const uint32_t s_Ticket = Functions::ZWorldInventory_RequestNewItem->Call(Globals::WorldInventory, ZRepositoryID(ZString(s_Want)),
        s_Delegate, s_NewId, false, {}, s_ActorRef);

    if (s_Ticket == *Globals::WorldInventory_InvalidTicket) {
        p_Slot.failedAt = m_Now;
        p_Slot.failedFor = s_Want;
        p_Slot.shown.clear();

        if (m_Trace)
            m_Trace("held item: " + s_Want + " can't be made here");

        return;
    }

    // Zeroed first: the game's struct has a flag more than the SDK's (what is carried, at +0x22),
    // and stack garbage in it sent the item down another path every other time.
    ZActorInventoryHandler::SPendingItemInfo s_Pending;
    std::memset(static_cast<void*>(&s_Pending), 0, sizeof(s_Pending));
    s_Pending.m_nTicket = s_Ticket;
    s_Pending.m_eAttachLocation = static_cast<EAttachLocation>(p_Slot.attach);
    s_Pending.m_eMaxTension = EGameTension::EGT_Undefined;
    s_Pending.m_bLeftHand = false;
    s_Pending.m_bWeapon = p_Slot.weapon;
    m_PartnerActor->m_pInventoryHandler->m_aPendingItems.push_back(s_Pending);

    p_Slot.ticket = s_Ticket;
    p_Slot.askedAt = m_Now;
    p_Slot.shown = s_Want;

    if (m_Trace)
        m_Trace(std::string("held item: asked for ") + s_Want + " (" + p_Where + ")");
}

void SdkWorld::OnStandInItemCreated(uint32_t p_Ticket, TEntityRef<IItemBase> p_Item) {
    StandInSlot* s_Slot = p_Ticket == m_HandSlot.ticket ? &m_HandSlot : p_Ticket == m_BackSlot.ticket ? &m_BackSlot : nullptr;

    if (!m_PartnerActor || !m_PartnerActor->m_pInventoryHandler || !p_Ticket || !s_Slot) {
        // Given up on (or the stand-in gone): not left lying at the world's origin.
        if (p_Item.m_entityRef && Globals::WorldInventory)
            EngineCalls::DestroyItem(p_Item);

        return;
    }

    for (auto& s_Pending : m_PartnerActor->m_pInventoryHandler->m_aPendingItems) {
        if (s_Pending.m_nTicket == p_Ticket) {
            s_Pending.m_rItem = TEntityRef<IItem>(p_Item.m_entityRef);
            s_Slot->item = s_Pending.m_rItem;
            break;
        }
    }

    BlackBox::Note("standin", "attaching %s (%s, attach %d, weapon %d)", s_Slot->shown.c_str(),
        s_Slot == &m_BackSlot ? "back" : "hand", s_Slot->attach, s_Slot->weapon ? 1 : 0);
    m_StandInChangedAt = m_Now;

    bool s_Attached = false;
    {
        const BlackBox::Guarded s_Guard("the game attaching an item to the stand-in");
        s_Attached = FinalizePendingRaw(m_PartnerActor->m_pInventoryHandler);
    }

    if (!s_Attached) {
        // The game faulted attaching it. What was pending is dropped (never looked at again) and
        // the stand-in carries nothing for the rest of this mission: better than a crash.
        auto& s_PendingItems = m_PartnerActor->m_pInventoryHandler->m_aPendingItems;
        std::memset(static_cast<void*>(&s_PendingItems), 0, sizeof(s_PendingItems));
        m_StandInItemsOff = true;
        s_Slot->ticket = 0;
        s_Slot->item = {};
        s_Slot->failedAt = m_Now;
        s_Slot->failedFor = s_Slot->shown;
        s_Slot->shown.clear();
        CoopLog::Fmt(coop::LogLevel::Warn, "standin", "the game faulted attaching %s to the stand-in: it carries nothing until the next mission",
            s_Slot->failedFor.c_str());
        return;
    }

    s_Slot->ticket = 0;

    // Never picked up from it, by our 47 or anyone, and never taken for one of the level's items.
    if (auto* s_Item = p_Item.m_entityRef.QueryInterface<ZHM5Item>())
        if (s_Item->m_rItemPickupEnabled.m_entityRef)
            s_Item->m_rItemPickupEnabled.m_entityRef.SetProperty("m_bValue", false);

    if (m_Trace)
        m_Trace("held item: " + s_Slot->shown + (s_Slot == &m_BackSlot ? " on the stand-in's back" : " in the stand-in's hand"));
}

std::string SdkWorld::StandInItemTest(const std::string& p_Arg) {
    // standinitem <attach> <weapon 0/1> <repository id | mine | off>
    std::istringstream s_Args(p_Arg);
    std::string s_What;
    int s_Weapon = 0;
    s_Args >> m_StandInAttach >> s_Weapon >> s_What;
    m_StandInWeapon = s_Weapon != 0;

    if (s_What == "mine") {
        const auto s_Player = SDK()->GetLocalPlayer();
        const Owner47 s_Owner;
        s_What.clear();

        ForEachItem([&](uint64_t, ZHM5Item* p_Item, const ZEntityRef&) {
            if (s_What.empty() && s_Player && s_Owner.Has(p_Item->m_pOwner) && p_Item->m_pItemConfigDescriptor)
                s_What = ItemRepository(p_Item);
        }, true);
    }

    if (s_What == "off")
        s_What.clear();

    // Attach 3 (the back) goes to the back slot, as the partner's back item does.
    StandInSlot& s_Slot = m_StandInAttach == 3 ? m_BackSlot : m_HandSlot;
    DropStandInItem(s_Slot);
    s_Slot.ticket = 0;
    s_Slot.failedAt = -100.0;
    s_Slot.attach = m_StandInAttach;
    s_Slot.weapon = m_StandInWeapon;
    s_Slot.wanted = s_What;
    return "standinitem: attach " + std::to_string(m_StandInAttach) + " weapon " + std::to_string(s_Weapon) + " [" + s_What + "]";
}

void SdkWorld::ForEachSceneEntity(const std::function<void(uint64_t, const ZEntityRef&)>& p_Do) const {
    LevelWalk s_Walk;
    s_Walk.Begin();
    s_Walk.Step(p_Do, [] { return false; });
}

namespace {
// A property's address in an entity, found by name in the running game's reflection data (so it
// holds across game versions). Only for plain fields (no getter).
const uint8_t* PropertyAddress(const ZEntityRef& p_Ref, const char* p_Name) {
    const auto* s_Entity = p_Ref.GetEntity();
    const auto* s_Type = s_Entity ? s_Entity->GetType() : nullptr;

    if (!s_Type || !s_Type->m_pPropertyData)
        return nullptr;

    const uint32_t s_Id = Hash::Crc32(p_Name, std::strlen(p_Name));

    for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i) {
        const SPropertyData& s_Property = (*s_Type->m_pPropertyData)[i];

        if (s_Property.m_nPropertyID != s_Id)
            continue;

        const auto* s_Info = s_Property.GetPropertyInfo();

        if (!s_Info || (s_Info->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER))
            return nullptr;

        return reinterpret_cast<const uint8_t*>(p_Ref.m_pObj) + s_Property.m_nPropertyOffset;
    }

    return nullptr;
}

// A door's m_rDoorOpen (a TEntityRef<ZValueBool>), read through to its m_bValue.
bool ReadDoorOpen(const ZEntityRef& p_Door, bool& p_Open) {
    const auto* s_RefAddress = PropertyAddress(p_Door, "m_rDoorOpen");

    if (!s_RefAddress)
        return false;

    const ZEntityRef& s_Value = *reinterpret_cast<const ZEntityRef*>(s_RefAddress);

    if (!s_Value.GetEntity())
        return false;

    const auto* s_Bool = PropertyAddress(s_Value, "m_bValue");

    if (!s_Bool)
        return false;

    p_Open = *s_Bool != 0;
    return true;
}
}

// All at once (the tests, which can't wait).
void SdkWorld::FindDoors() {
    if (!m_Walks->doors)
        BeginFindDoors();

    if (m_Walks->doors)
        StepFindDoors(0.0);
}

void SdkWorld::BeginFindDoors() {
    const BlackBox::Scope s_Section("listing the level's items and interactions");
    m_Doors.clear();
    m_ItemKeys.clear();
    m_SceneItemKeys.clear();

    if (!*Globals::TypeRegistry) {
        m_DoorsFound = true;
        m_ItemKeysReady = true; // items then go by their own ids
        return;
    }

    LevelWalks::Doors& s_Find = m_Walks->doors.emplace();
    s_Find.single = (*Globals::TypeRegistry)->GetTypeID(ZString("ZHM5SingleDoor2"));
    s_Find.pair = (*Globals::TypeRegistry)->GetTypeID(ZString("ZHM5DoubleDoor2"));

    // The level's items, and the spawners that made them: their places in the scene key the items.
    auto& s_BySpawner = s_Find.bySpawner;
    auto& s_ItemObjects = s_Find.itemObjects;
    const ItemList s_Items = WorldItems();

    for (auto* s_Entry = s_Items.begin; s_Items.begin && s_Entry != s_Items.end; ++s_Entry) {
        if (!ItemUsable(*s_Entry))
            continue;

        s_ItemObjects.insert(s_Entry->m_entityRef.m_pObj);

        if (const auto* s_Item = s_Entry->m_entityRef.QueryInterface<ZHM5Item>(); s_Item && s_Item->m_rSpawner.m_pObj)
            s_BySpawner[s_Item->m_rSpawner.m_pObj].emplace_back(s_Entry->m_entityRef.m_pObj, s_Entry->m_entityRef->GetType()->m_nEntityID);
    }

    // The level's interactions (and their steps), for the script sync (WorldScript.h): keyed by
    // their place in the scene in the same walk. Kinds with a sync of their own aren't shared.
    constexpr int32_t c_OwnSync = static_cast<int32_t>(EActionType::AT_OPENDOOR) | static_cast<int32_t>(EActionType::AT_CLOSEDOOR) |
        static_cast<int32_t>(EActionType::AT_PICKUP) | static_cast<int32_t>(EActionType::AT_OUTFIT) |
        static_cast<int32_t>(EActionType::AT_CLOTHBUNDLE) | static_cast<int32_t>(EActionType::AT_DRAGBODY) |
        static_cast<int32_t>(EActionType::AT_RETRIEVE_ITEM_FROM_CONTAINER) | static_cast<int32_t>(EActionType::AT_HERO_MOVEMENT) |
        static_cast<int32_t>(EActionType::AT_SWAPITEM) | static_cast<int32_t>(EActionType::AT_DUMPBODY) |
        static_cast<int32_t>(EActionType::AT_COUP_DE_GRACE) | static_cast<int32_t>(EActionType::AT_STASHPOINT_PICKUP) |
        static_cast<int32_t>(EActionType::AT_ENTERCLOSET) | static_cast<int32_t>(EActionType::AT_EXITCLOSET) |
        static_cast<int32_t>(EActionType::AT_ENTERSAFEZONE) | static_cast<int32_t>(EActionType::AT_EXITSAFEZONE) |
        static_cast<int32_t>(EActionType::AT_CANCEL) | static_cast<int32_t>(EActionType::AT_CONTAINERFLUSHBODY) |
        static_cast<int32_t>(EActionType::AT_PLACE_ITEM_IN_CONTAINER) | static_cast<int32_t>(EActionType::AT_ITEMCONTAINER);
    auto& s_Actions = s_Find.actions;
    m_ScriptRefs.clear();

    if (Globals::HM5ActionManager) {
        const auto s_Place = [](const ZEntityRef& p_Ref, WorldScript::Watched& p_Out) {
            if (p_Out.hasPos || !p_Ref)
                return;

            if (const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>()) {
                const SMatrix s_World = s_Spatial->GetObjectToWorldMatrix();
                p_Out.pos[0] = s_World.Trans.x;
                p_Out.pos[1] = s_World.Trans.y;
                p_Out.pos[2] = s_World.Trans.z;
                // The world's origin is where things without a place of their own sit.
                p_Out.hasPos = std::fabs(s_World.Trans.x) + std::fabs(s_World.Trans.y) + std::fabs(s_World.Trans.z) > 0.01f;
            }
        };

        for (ZHM5Action* s_Action : Globals::HM5ActionManager->m_Actions) {
            if (!s_Action || s_Actions.size() >= 8192)
                continue;

            ZEntityRef s_Ref;
            s_Action->GetID(s_Ref);

            if (!s_Ref || s_ItemObjects.contains(s_Ref.m_pObj))
                continue;

            WorldScript::Watched s_Watched;
            s_Watched.object = s_Ref.m_pObj;
            s_Watched.type = static_cast<int32_t>(s_Action->m_eActionType);
            s_Watched.shared = (s_Watched.type & c_OwnSync) == 0;
            strncpy_s(s_Watched.name, s_Action->m_sActionName.c_str() ? s_Action->m_sActionName.c_str() : "", _TRUNCATE);
            s_Place(s_Action->m_3dPromptPosition.m_entityRef, s_Watched);
            s_Place(s_Action->m_Object, s_Watched);
            s_Place(s_Ref, s_Watched);
            s_Actions.emplace(s_Ref.m_pObj, s_Watched);

            // Its steps are entities of their own, with their own pins.
            for (const auto& s_Sub : s_Action->m_aSubactions) {
                if (!s_Sub.m_pInterfaceRef || !s_Sub.m_entityRef || s_Actions.contains(s_Sub.m_entityRef.m_pObj))
                    continue;

                WorldScript::Watched s_Step = s_Watched;
                s_Step.object = s_Sub.m_entityRef.m_pObj;
                s_Step.type = static_cast<int32_t>(s_Sub.m_pInterfaceRef->m_eActionType);
                s_Step.shared = s_Watched.shared && (s_Step.type & c_OwnSync) == 0;
                s_Actions.emplace(s_Step.object, s_Step);
            }
        }
    }

    s_Find.walk.Begin();
}

// One step of placing them in the scene; all of it with 0 ms. m_DoorsFound once done.
void SdkWorld::StepFindDoors(double p_Ms) {
    const BlackBox::Scope s_Section("finding the level's doors, items and interactions");
    LevelWalks::Doors& s_Find = *m_Walks->doors;
    const STypeID* s_Single = s_Find.single;
    const STypeID* s_Double = s_Find.pair;
    auto& s_BySpawner = s_Find.bySpawner;
    auto& s_ItemObjects = s_Find.itemObjects;
    auto& s_Actions = s_Find.actions;
    auto& s_Watch = s_Find.watch;
    FrameShare s_Share(p_Ms);
    ++s_Find.frames;

    const bool s_Done = s_Find.walk.Step([&](uint64_t p_Key, const ZEntityRef& p_Ref) {
        if ((s_Single && p_Ref.QueryInterface(s_Single)) || (s_Double && p_Ref.QueryInterface(s_Double)))
            m_Doors[p_Key] = { p_Ref, false, false };

        if (const auto s_It = s_Actions.find(p_Ref.m_pObj); s_It != s_Actions.end() && s_It->second.key == 0) {
            s_It->second.key = Mix(p_Key, 0xAC71) | 1;
            s_Watch.push_back(s_It->second);
            m_ScriptRefs[s_It->second.key] = p_Ref;
        }

        if (const auto s_It = s_BySpawner.find(p_Ref.m_pObj); s_It != s_BySpawner.end()) {
            for (const auto& [s_Object, s_OwnId] : s_It->second) {
                if (!m_ItemKeys.contains(s_Object)) {
                    const uint64_t s_Key = Mix(p_Key, s_OwnId) | 1; // never 0
                    m_ItemKeys[s_Object] = s_Key;
                    m_SceneItemKeys.insert(s_Key);
                }
            }
        }
        else if (s_ItemObjects.contains(p_Ref.m_pObj) && !m_ItemKeys.contains(p_Ref.m_pObj)) {
            const uint64_t s_Key = Mix(p_Key, 0x17E3) | 1;
            m_ItemKeys[p_Ref.m_pObj] = s_Key;
            m_SceneItemKeys.insert(s_Key);
        }
    }, [&] { return s_Share.Used(); });

    if (!s_Done)
        return;

    m_DoorsFound = true;
    m_ItemKeysReady = true;

    for (auto& [s_Key, s_Door] : m_Doors)
        s_Door.known = ReadDoorOpen(s_Door.ref, s_Door.open);

    // A door's own prompts are the door sync's.
    for (auto& s_Watched : s_Watch)
        for (const auto& [s_Key, s_Door] : m_Doors)
            if (s_Door.ref.m_pObj == s_Watched.object)
                s_Watched.shared = false;

    {
        size_t s_Shared = 0;

        for (const auto& s_Watched : s_Watch)
            s_Shared += s_Watched.shared ? 1 : 0;

        if (m_Trace)
            m_Trace("script: " + std::to_string(s_Watch.size()) + " of the level's " + std::to_string(s_Actions.size()) +
                " interactions found in the scene, " + std::to_string(s_Shared) + " of a kind that is shared with the partner");
    }

    WorldScript::SetWatched(std::move(s_Watch));

    if (m_Trace)
        m_Trace("doors: " + std::to_string(m_Doors.size()) + " found, and " + std::to_string(m_ItemKeys.size()) + " of " +
            std::to_string(s_ItemObjects.size()) + " items placed in the scene, over " + std::to_string(s_Find.frames) + " frames");

    m_Walks->doors.reset();

    // What the partner did meanwhile, in the order they did it.
    std::vector<coop::ItemChange> s_Early;
    s_Early.swap(m_EarlyItems);

    for (const auto& s_Change : s_Early)
        ApplyPeerItem(s_Change);
}

// Every frame in a mission, before the session's tick: a few seconds in, the level's doors and items are
// looked for, a little each frame (two million entities to go through in Paris).
void SdkWorld::UpdateLevelWalks() {
    if (!m_InScene || m_DoorsFound)
        return;

    if (m_Walks->doors)
        StepFindDoors(c_WalkMs);
    else if (m_DoorsSearchAt > 0.0 && m_Now >= m_DoorsSearchAt)
        BeginFindDoors();
}

void SdkWorld::CollectDoorChanges(std::vector<coop::ItemChange>& p_Out) {
    // Found once per mission, from a few seconds in (UpdateLevelWalks).
    if (!m_DoorsFound) {
        if (m_DoorsSearchAt == 0.0)
            m_DoorsSearchAt = m_Now + 5.0;

        return;
    }

    coop::Transform s_Local;

    if (m_Doors.empty() || !GetLocalAvatar(s_Local))
        return;

    for (auto& [s_Key, s_Door] : m_Doors) {
        const auto* s_Spatial = s_Door.ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();
        const coop::Vec3 s_Pos { s_M.Trans.x, s_M.Trans.y, s_M.Trans.z };
        const float s_Distance = coop::Distance(s_Pos, s_Local.pos);

        if (s_Distance > 6.f)
            continue;

        bool s_Open = false;

        if (!ReadDoorOpen(s_Door.ref, s_Open))
            continue;

        // Only doors our 47 is right at: the ones it opened or closed. (NPCs open doors in both
        // games on their own.)
        if (s_Door.known && s_Open != s_Door.open && s_Distance < 2.5f) {
            const float s_Side = s_M.YAxis.x * (s_Local.pos.x - s_Pos.x) + s_M.YAxis.y * (s_Local.pos.y - s_Pos.y);
            const uint8_t s_Flags = coop::ItemFlag_Door | (s_Open ? coop::ItemFlag_DoorOpen : 0) |
                (s_Side > 0.f ? coop::ItemFlag_DoorFromFront : 0);
            p_Out.push_back({ s_Key, s_Flags, {} });
        }

        s_Door.open = s_Open;
        s_Door.known = true;
    }
}

void SdkWorld::ApplyPeerDoor(const coop::ItemChange& p_Change) {
    if (!m_DoorsFound)
        FindDoors();

    const auto s_It = m_Doors.find(p_Change.id);

    if (s_It == m_Doors.end())
        return;

    auto& s_Door = s_It->second;
    const bool s_Open = (p_Change.flags & coop::ItemFlag_DoorOpen) != 0;
    bool s_Now = false;

    if (ReadDoorOpen(s_Door.ref, s_Now) && s_Now == s_Open)
        return;

    // Swung away from where the partner stood, as theirs did.
    if (!s_Open)
        s_Door.ref.SignalInputPin(ZString("CloseDoor"));
    else
        s_Door.ref.SignalInputPin(ZString(std::string_view((p_Change.flags & coop::ItemFlag_DoorFromFront) ? "OpenDoorIn" : "OpenDoorOut")));

    // Taken as known, so it isn't sent back.
    s_Door.open = s_Open;
    s_Door.known = true;

    if (m_Trace)
        m_Trace(std::string("door: ") + (s_Open ? "opened" : "closed") + " by the partner");
}

std::string SdkWorld::DoorToggleTest() {
    if (!m_DoorsFound)
        FindDoors();

    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "door: no 47";

    uint64_t s_Best = 0;
    float s_BestDistance = 40.f;

    for (const auto& [s_Key, s_Door] : m_Doors) {
        if (const auto* s_Spatial = s_Door.ref.QueryInterface<ZSpatialEntity>()) {
            const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

            if (const float s_D = coop::Distance({ s_M.Trans.x, s_M.Trans.y, s_M.Trans.z }, s_Local.pos); s_D < s_BestDistance) {
                s_BestDistance = s_D;
                s_Best = s_Key;
            }
        }
    }

    if (!s_Best)
        return "door: none within 40 m of " + std::to_string(m_Doors.size());

    bool s_Open = false;
    const bool s_Read = ReadDoorOpen(m_Doors[s_Best].ref, s_Open);
    ApplyPeerDoor({ s_Best, static_cast<uint8_t>(coop::ItemFlag_Door | (s_Open ? 0 : coop::ItemFlag_DoorOpen)), {} });
    return "door: " + std::to_string(s_BestDistance) + " m away, was " + (s_Read ? (s_Open ? "open" : "closed") : "unreadable") + ", toggled";
}

std::string SdkWorld::GoToDoorTest() {
    if (!m_DoorsFound)
        FindDoors();

    coop::Transform s_Local;
    auto s_Player = SDK()->GetLocalPlayer();

    if (!GetLocalAvatar(s_Local) || !s_Player)
        return "door: no 47";

    float s_Best = 1e9f;
    SMatrix s_Door;

    for (const auto& [s_Key, s_Entry] : m_Doors) {
        if (const auto* s_Spatial = s_Entry.ref.QueryInterface<ZSpatialEntity>()) {
            const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

            if (const float s_D = coop::Distance({ s_M.Trans.x, s_M.Trans.y, s_M.Trans.z }, s_Local.pos); s_D < s_Best) {
                s_Best = s_D;
                s_Door = s_M;
            }
        }
    }

    if (s_Best > 1e8f)
        return "door: none";

    // 1.5 m in front of it, facing it.
    SMatrix s_To = s_Door;
    s_To.Trans.x += s_Door.YAxis.x * 1.5f;
    s_To.Trans.y += s_Door.YAxis.y * 1.5f;

    if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>())
        s_Spatial->SetObjectToWorldMatrixFromEditor(s_To);

    return "door: went to one " + std::to_string(s_Best) + " m away";
}

std::string SdkWorld::DoorState() {
    std::string s_Out = "door states near:";
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return s_Out;

    for (const auto& [s_Key, s_Door] : m_Doors) {
        if (const auto* s_Spatial = s_Door.ref.QueryInterface<ZSpatialEntity>()) {
            const SMatrix s_M = s_Spatial->GetObjectToWorldMatrix();

            if (coop::Distance({ s_M.Trans.x, s_M.Trans.y, s_M.Trans.z }, s_Local.pos) < 40.f) {
                bool s_Open = false;
                s_Out += ReadDoorOpen(s_Door.ref, s_Open) ? (s_Open ? " open" : " closed") : " ?";
            }
        }
    }

    return s_Out;
}

std::string SdkWorld::RigScanTest() {
    std::string s_Out;
    std::vector<int32_t> s_Tables[2];
    void* s_Animators[2] = { nullptr, AnimatorOf(m_PartnerActor) };

    if (auto s_Player = SDK()->GetLocalPlayer())
        s_Animators[0] = s_Player.m_pInterfaceRef->m_pMorphemeEntity.m_entityRef.QueryInterface<IBoneAnimator>();

    for (int a = 0; a < 2; ++a) {
        s_Out += a == 0 ? "rig 47:" : " | rig stand-in:";

        if (!s_Animators[a]) {
            s_Out += " no animator";
            continue;
        }

        const auto s_Found = RigScan::FindParents(s_Animators[a], 231);
        s_Out += " " + std::to_string(s_Found.size()) + " found";

        for (const auto& s_Hit : s_Found) {
            s_Out += " [" + s_Hit.path + " w" + std::to_string(s_Hit.width) + ":";

            for (size_t i = 0; i < s_Hit.parents.size(); ++i)
                s_Out += " " + std::to_string(s_Hit.parents[i]);

            s_Out += "]";
        }

        if (!s_Found.empty())
            s_Tables[a] = s_Found[0].parents;
    }

    if (!s_Tables[0].empty() && !s_Tables[1].empty())
        s_Out += std::string(" | same parents: ") + (s_Tables[0] == s_Tables[1] ? "yes" : "no");

    return s_Out;
}

std::string SdkWorld::DoorTest() {
    const STypeID* s_DoorType = (*Globals::TypeRegistry)->GetTypeID(ZString("IHM5Door"));
    size_t s_Entities = 0, s_Doors = 0;
    std::map<std::string, int> s_Classes;

    ForEachSceneEntity([&](uint64_t, const ZEntityRef& p_Ref) {
        ++s_Entities;

        if (s_DoorType && p_Ref.QueryInterface(s_DoorType)) {
            ++s_Doors;
            const auto* s_Type = p_Ref.GetEntity() ? p_Ref.GetEntity()->GetType() : nullptr;

            if (s_Type && s_Type->m_pInterfaceData && s_Type->m_pInterfaceData->size() > 0) {
                const STypeID* s_First = (*s_Type->m_pInterfaceData)[0].m_Type;
                const IType* s_Info = s_First ? s_First->GetTypeInfo() : nullptr;
                ++s_Classes[s_Info && s_Info->pszTypeName ? s_Info->pszTypeName : "?"];
            }
        }
    });

    std::string s_Out = "doors: " + std::to_string(s_Doors) + " of " + std::to_string(s_Entities) + " entities (IHM5Door " +
        (s_DoorType ? "known" : "unknown") + ")";

    for (const auto& [s_Name, s_N] : s_Classes)
        s_Out += " | " + s_Name + " x" + std::to_string(s_N);

    return s_Out;
}

// Test channel: items that have an owner, and which of our 47's parts it is, if any.
std::string SdkWorld::ItemOwnersTest() const {
    const Owner47 s_Owner;
    std::string s_Out = "items: 47's parts " + std::to_string(s_Owner.refs.size());
    int s_Total = 0, s_Owned = 0, s_Listed = 0;

    ForEachItem([&](uint64_t, ZHM5Item* p_Item, const ZEntityRef&) {
        ++s_Total;

        if (!p_Item->m_pOwner)
            return;

        ++s_Owned;

        if (s_Listed++ >= 14)
            return;

        char s_Line[200];
        std::snprintf(s_Line, sizeof(s_Line), " | %s owner %p (%s)", p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_sTitle.c_str() : "?",
            static_cast<const void*>(p_Item->m_pOwner.m_pObj), s_Owner.Which(p_Item->m_pOwner) < 0 ? "not ours" : ("ours #" + std::to_string(s_Owner.Which(p_Item->m_pOwner))).c_str());
        s_Out += s_Line;
    });

    // Where the scan stops, if it finds nothing: the world inventory, the list in it, usable entries.
    size_t s_Offset = 0, s_Usable = 0, s_Items = 0;
    const ItemList s_List = WorldItems(&s_Offset);

    for (auto* s_Entry = s_List.begin; s_Entry != s_List.end; ++s_Entry) {
        if (s_Entry->m_entityRef && s_Entry->m_entityRef.GetEntity() && s_Entry->m_entityRef->GetType()) {
            ++s_Usable;
            s_Items += s_Entry->m_entityRef.QueryInterface<ZHM5Item>() ? 1 : 0;
        }
    }

    char s_Counts[200];
    std::snprintf(s_Counts, sizeof(s_Counts), " | inventory %p: list at +0x%zx, %zu entries, %zu usable, %zu items", static_cast<void*>(Globals::WorldInventory),
        s_Offset, static_cast<size_t>(s_List.end - s_List.begin), s_Usable, s_Items);
    return s_Out + " | " + std::to_string(s_Owned) + " of " + std::to_string(s_Total) + " items have an owner" + s_Counts + " | words" +
        (Globals::WorldInventory ? RigScan::Words(Globals::WorldInventory, 0x140) : std::string(" -"));
}

std::string SdkWorld::ItemTest(bool p_Take) {
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "item: no 47";

    if (!p_Take) {
        if (!m_ItemTestId)
            return "item: none taken";

        ApplyPeerItem({ m_ItemTestId, 0, m_ItemTestXf });
        return "item: " + std::to_string(m_ItemTestId) + " put back";
    }

    float s_Best = 20.f;
    uint64_t s_BestId = 0;
    std::string s_Name;

    ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial || p_Item->m_pOwner)
            return;

        const coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());

        if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_Best) {
            s_Best = s_D;
            s_BestId = p_Id;
            m_ItemTestXf = s_Xf;
            s_Name = p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_sTitle.c_str() : "?";
        }
    });

    if (!s_BestId)
        return "item: none within 20 m";

    m_ItemTestId = s_BestId;
    ApplyPeerItem({ s_BestId, coop::ItemFlag_Taken, {} });
    return "item: " + s_Name + " (" + std::to_string(s_BestId) + ", " + std::to_string(s_Best) + " m) taken";
}

void SdkWorld::OnPeerMissionEvent(const std::string& p_Name, const std::string& p_Json) {
    // What happens to the partner's 47 in their game, in a few words (see HitmanCoop's AwarenessOf).
    static const std::map<std::string, std::string> c_Aware = {
        { "spotted", " was spotted." }, { "disguise_blown", "'s disguise was blown!" }, { "trespassing", " is trespassing." },
        { "caught_trespassing", " was caught trespassing." }, { "body_found", ": a body was found near them." },
        { "combat", " is in combat!" }, { "hunted", " is being hunted." }, { "arrest", " is being arrested!" },
    };

    if (m_EventHook && m_EventHook(p_Name, p_Json))
        return;

    if (p_Name == "Coop_Aware") {
        if (const auto s_It = c_Aware.find(p_Json); s_It != c_Aware.end() && m_ToastAlerts)
            NotifyAs(p_Json == "spotted" || p_Json == "trespassing" ? ToastKind::Partner : ToastKind::Warning, m_PartnerName + s_It->second);
    }
    else if (p_Name == "Coop_Kill") {
        // The partner's kill feed: who went down, and how.
        if (coop::GameEvents::Takedown s_Down; m_ToastKillFeed && coop::GameEvents::DecodeTakedown(p_Json, s_Down))
            NotifyAs(ToastKind::Partner, coop::GameEvents::DescribeTakedown(m_PartnerName, s_Down));
    }
    else if (p_Name == "Coop_Challenge" && m_ToastChallenges)
        NotifyAs(ToastKind::Partner, m_PartnerName + " completed a challenge: " + coop::GameEvents::PlainText(p_Json, 60) + ".");
    else if (p_Name == "Coop_BodyOutfit")
        ApplyPeerBodyOutfit(p_Json);
    else if (p_Name == "Coop_BackItem")
        SetPartnerBackItem(p_Json == "-" ? std::string() : p_Json.substr(0, 64));
    else if (p_Name == "Coop_ItemSpawn")
        ApplyPeerItemSpawn(p_Json);
    else if (p_Name == "Coop_Pin")
        ApplyPeerScriptPin(p_Json);
    else if (p_Name == "Coop_Ping") {
        Pulse();
        NotifyAs(ToastKind::Partner, m_PartnerName + " is looking for you: follow the arrow.");
    }
    else if (p_Name == "Coop_Regroup")
        NotifyAs(ToastKind::Partner, m_PartnerName + " regrouped with you.");
    else if (p_Name == "ContractEnd")
        NotifyAs(ToastKind::Partner, m_PartnerName + " completed the mission.");
    else if (p_Name == "ContractFailed")
        NotifyAs(ToastKind::Warning, m_PartnerName + "'s mission failed.");
    else
        Logger::Debug("[HitmanCoop] Partner event {}: {}", p_Name, p_Json);
}

void SdkWorld::Tell(const char* p_Name, std::string p_Text) {
    if (m_OutgoingEvents.size() >= 256)
        m_OutgoingEvents.erase(m_OutgoingEvents.begin());

    // The partner's back item is told again every 10 s: only the newest is worth keeping.
    if (std::strcmp(p_Name, "Coop_BackItem") == 0)
        std::erase_if(m_OutgoingEvents, [](const auto& p_Event) { return p_Event.first == "Coop_BackItem"; });

    m_OutgoingEvents.emplace_back(p_Name, std::move(p_Text));
}

void SdkWorld::Notify(const std::string& p_Text) {
    // The session's own words: about the partner unless it's about trouble.
    const bool s_Trouble = p_Text.find("Lost") != std::string::npos || p_Text.find("timed out") != std::string::npos ||
        p_Text.find("lost connection") != std::string::npos || p_Text.find("struggling") != std::string::npos ||
        p_Text.find("refused") != std::string::npos || p_Text.find("Could not") != std::string::npos ||
        p_Text.find("Can't") != std::string::npos || p_Text.find("differ") != std::string::npos;
    NotifyAs(s_Trouble ? ToastKind::Warning : ToastKind::Info, p_Text);
}

void SdkWorld::NotifyAs(ToastKind p_Kind, const std::string& p_Text) {
    Logger::Info("[HitmanCoop] {}", p_Text);

    if (m_Trace)
        m_Trace("notify: " + p_Text);

    // A soft sound for what the partner says or warns about (not for our own doings), at most
    // one every 1.5 s. MessageBeep plays it without waiting.
    static double s_LastSound = -100.0;

    if (m_Sounds && p_Kind != ToastKind::Info && m_Now - s_LastSound > 1.5) {
        s_LastSound = m_Now;
        MessageBeep(p_Kind == ToastKind::Warning ? MB_ICONEXCLAMATION : p_Kind == ToastKind::Chat ? MB_ICONASTERISK : MB_OK);
    }

    std::lock_guard s_Lock(m_ToastMutex);

    if (!m_Toasts.empty() && m_Toasts.back().text == p_Text && m_Now - m_Toasts.back().time < 6.0) {
        m_Toasts.back().time = m_Now;
        ++m_Toasts.back().count;

        if (!m_History.empty())
            m_History.back().count = m_Toasts.back().count;

        return;
    }

    m_Toasts.push_back({ p_Text, m_Now, p_Kind, 1 });
    m_History.push_back(m_Toasts.back());

    while (m_Toasts.size() > c_MaxToasts)
        m_Toasts.pop_front();

    while (m_History.size() > c_MaxHistory)
        m_History.pop_front();
}

std::deque<SdkWorld::Toast> SdkWorld::CopyToasts() const {
    std::lock_guard s_Lock(m_ToastMutex);
    return m_Toasts;
}

std::deque<SdkWorld::Toast> SdkWorld::CopyHistory() const {
    std::lock_guard s_Lock(m_ToastMutex);
    return m_History;
}

void SdkWorld::AddChat(const std::string& p_Text, bool p_Ours, bool p_Quick) {
    {
        std::lock_guard s_Lock(m_ToastMutex);
        m_Chat.push_back({ p_Text, p_Ours, p_Quick, m_Now });
        m_PartnerChatCount += p_Ours ? 0 : 1;

        while (m_Chat.size() > 40)
            m_Chat.pop_front();
    }

    if (!p_Ours && m_ToastChat)
        NotifyAs(ToastKind::Chat, m_PartnerName + ": " + p_Text);
}

void SdkWorld::ClearChat() {
    std::lock_guard s_Lock(m_ToastMutex);
    m_Chat.clear();
}

size_t SdkWorld::PartnerChatCount() const {
    std::lock_guard s_Lock(m_ToastMutex);
    return m_PartnerChatCount;
}

std::deque<SdkWorld::ChatLine> SdkWorld::CopyChat() const {
    std::lock_guard s_Lock(m_ToastMutex);
    return m_Chat;
}

void SdkWorld::OnPeerChat(const std::string& p_Text, bool p_Quick) {
    // Printable text only: it is drawn as is.
    std::string s_Text;

    for (const char c : p_Text)
        if (static_cast<unsigned char>(c) >= 0x20)
            s_Text += c;

    if (!s_Text.empty())
        AddChat(s_Text, false, p_Quick);
}

// Knocked out, and woken up again by the game (a guard found them). The game has a knocked out NPC
// read as dead, and only the mod's own lists call it knocked out; nothing took it off them, so it
// was down for good in the partner's game and couldn't be knocked out a second time.
bool SdkWorld::GotUp(uint64_t p_Id, ZActor* p_Actor) {
    if (!g_Pacified.contains(p_Actor) && !m_HeldDown.count(p_Id)) {
        m_LayDown.erase(p_Id);
        return false;
    }

    // It must have really lain there first (the hit takes a moment), and then be up for a while.
    if (p_Actor->IsDead() || p_Actor->IsPacified()) {
        m_LayDown[p_Id] = m_Now;
        return false;
    }

    const auto s_Lay = m_LayDown.find(p_Id);

    if (s_Lay == m_LayDown.end() || m_Now - s_Lay->second < 1.0)
        return false;

    ForgetDown(p_Id, p_Actor);

    if (m_Trace)
        m_Trace(std::string("wake: ") + p_Actor->m_sActorName.c_str() + " got up again");

    return true;
}

void SdkWorld::FindWhoGotUp() {
    if (!m_InScene || m_Now < m_NextGotUpCheck || (g_Pacified.empty() && m_HeldDown.empty() && m_KillEventsByName.empty()))
        return;

    m_NextGotUpCheck = m_Now + 0.25;

    // Who the game's kill events were about, for good: they are told by name, and only count for a few
    // seconds, but a partner cut off for longer than that still has to hear of the death.
    for (const auto& [s_Id, s_Actor] : m_NpcsById)
        if (s_Actor && !m_KilledHere.count(s_Id) && s_Actor->IsDead())
            if (const auto s_Kill = m_KillEventsByName.find(s_Actor->m_sActorName.c_str());
                s_Kill != m_KillEventsByName.end() && m_Now - s_Kill->second < 8.0)
                m_KilledHere.insert(s_Id);

    for (const auto& [s_Id, s_Actor] : m_NpcsById)
        if (s_Actor && s_Actor != m_LocalVictim && s_Actor != m_RemoteVictim)
            GotUp(s_Id, s_Actor);
}

void SdkWorld::ForgetDown(uint64_t p_Id, ZActor* p_Actor) {
    g_Pacified.erase(p_Actor);
    g_KilledDown.erase(p_Actor);
    m_HeldDown.erase(p_Id);
    m_DownForPartner.erase(p_Id);
    m_LayDown.erase(p_Id);
    m_KilledHere.erase(p_Id);
    ForgetMovedBody(p_Id);
}

void SdkWorld::WakeNpc(uint64_t p_Id) {
    ZActor* s_Actor = FindNpc(p_Id);

    if (!s_Actor || s_Actor == m_LocalVictim || s_Actor == m_RemoteVictim || s_Actor->m_bIsBeingDragged || s_Actor->m_bIsBeingDumped)
        return;

    ForgetDown(p_Id, s_Actor);

    if (s_Actor->IsDead() || s_Actor->IsPacified()) {
        if (!Functions::ZActor_ReviveActor->Exists())
            return;

        Functions::ZActor_ReviveActor->Call(s_Actor);
        CrashGuards::SetPuppet(s_Actor, false);
    }

    if (m_Trace)
        m_Trace(std::string("wake: ") + s_Actor->m_sActorName.c_str() + " is up, as in the partner's game (reads dead " +
            (s_Actor->IsDead() ? "still" : "no more") + ")");
}

// Test: "wake" gets the nearest body up as the partner's word would.
std::string SdkWorld::WakeTest() {
    coop::Transform s_Local, s_Xf;
    uint64_t s_Best = 0;
    float s_BestD = 30.f;

    if (GetLocalAvatar(s_Local))
        for (const auto& [s_Id, s_Actor] : m_NpcsById)
            if (s_Actor && ActorDown(s_Actor) && ActorTransform(s_Actor, s_Xf) && coop::Distance(s_Xf.pos, s_Local.pos) < s_BestD) {
                s_Best = s_Id;
                s_BestD = coop::Distance(s_Xf.pos, s_Local.pos);
            }

    if (!s_Best)
        return "wake: no body within 30 m";

    ZActor* s_Actor = FindNpc(s_Best);
    WakeNpc(s_Best);
    return std::string("wake: ") + s_Actor->m_sActorName.c_str() + " dead=" + std::to_string(s_Actor->IsDead()) + " pacified=" +
        std::to_string(s_Actor->IsPacified()) + " down=" + std::to_string(ActorDown(s_Actor));
}

void SdkWorld::KnockOutNpc(uint64_t p_Id) {
    ZActor* s_Actor = FindNpc(p_Id);

    // Taken down here already (our own victim, or the partner's streamed one).
    if (!s_Actor || ActorDown(s_Actor) || s_Actor == m_LocalVictim)
        return;

    PutDown(s_Actor, p_Id, coop::NpcFlag_Alive);
}

std::string SdkWorld::NpcLabel(const ZActor* p_Actor) {
    if (!p_Actor)
        return "a spot";

    const auto* s_Kit = p_Actor->m_rOutfit.m_pInterfaceRef;
    const char* s_Kind = p_Actor->m_bContractTarget ? "target" : s_Kit && s_Kit->m_eActorType == EActorType::eAT_Guard ? "guard" : "civilian";

    // The overlay's font has plain letters only: accented ones are written without their accents,
    // "Andre Beaule".
    const std::string s_Name = coop::GameEvents::PlainText(std::string(p_Actor->m_sActorName.c_str(), p_Actor->m_sActorName.size()));

    if (s_Name.empty() || s_Name == "John Doe")
        return std::string("a ") + s_Kind;

    return s_Name + " (" + s_Kind + ")";
}

bool SdkWorld::PickAimed(uint64_t& p_Id, coop::Vec3& p_Pos, std::string& p_Label) {
    coop::Transform s_Local;

    if (!m_InScene || m_ViewWidth < 1.f || !GetLocalAvatar(s_Local))
        return false;

    SVector3 s_Origin, s_Dir;

    if (!SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f, m_ViewHeight * 0.5f), s_Origin, s_Dir))
        return false;

    const coop::Vec3 s_From { s_Origin.x - s_Dir.x, s_Origin.y - s_Dir.y, s_Origin.z - s_Dir.z }; // the camera
    const coop::Vec3 s_Ray { s_Dir.x, s_Dir.y, s_Dir.z };

    // The NPC whose chest is nearest the line of sight: within about 2.5 degrees (0.5 m of it up
    // close), and 60 m (past that, what's in line is rarely what the player is looking at).
    float s_Best = 1e9f;
    ZActor* s_Picked = nullptr;
    coop::Vec3 s_PickedAt;

    for (const auto& [s_Id, s_Npc] : m_NpcsById) {
        ZEntityRef s_Ref;

        if (!s_Npc || !s_Npc->m_bEnabled || (s_Npc->GetID(s_Ref), !s_Ref))
            continue;

        const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial)
            continue;

        const coop::Vec3 s_Feet = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
        const coop::Vec3 s_Chest = s_Feet + coop::Vec3 { 0.f, 0.f, 1.3f };
        const coop::Vec3 s_To = s_Chest - s_From;
        const float s_Along = s_To.x * s_Ray.x + s_To.y * s_Ray.y + s_To.z * s_Ray.z;

        if (s_Along < 0.5f || s_Along > 60.f)
            continue;

        const float s_Off = coop::Distance(s_Chest, s_From + s_Ray * s_Along);

        if (s_Off > std::max(0.5f, s_Along * 0.045f))
            continue;

        if (const float s_Score = s_Off / s_Along; s_Score < s_Best) {
            s_Best = s_Score;
            s_Picked = s_Npc;
            p_Id = s_Id;
            s_PickedAt = s_Feet;
        }
    }

    if (s_Picked) {
        p_Pos = s_PickedAt;
        p_Label = NpcLabel(s_Picked);
        return true;
    }

    // No one there: whatever the line of sight hits, by the game's own collision (a wall, a door,
    // a balcony, a car), from just past our 47 (who is in the way of an over-the-shoulder camera).
    if (Globals::CollisionManager && *Globals::CollisionManager) {
        const float s_Skip = std::max(0.8f, coop::Distance(s_From, s_Local.pos + coop::Vec3 { 0.f, 0.f, 1.4f }) + 0.6f);
        const coop::Vec3 s_Start = s_From + s_Ray * s_Skip;
        const coop::Vec3 s_End = s_From + s_Ray * 150.f;
        ZRayQueryInput s_Input {
            .m_vFrom = float4(s_Start.x, s_Start.y, s_Start.z, 1.f),
            .m_vTo = float4(s_End.x, s_End.y, s_End.z, 1.f),
        };
        ZRayQueryOutput s_Output {};

        // (Its answer is whether it hit: m_bHasHit isn't where the SDK has it in 3.300.1, and every mark fell through to the floor.)
        if ((*Globals::CollisionManager)->RayCastClosestHit(s_Input, &s_Output)) {
            const coop::Vec3 s_Hit { s_Output.m_vPosition.x, s_Output.m_vPosition.y, s_Output.m_vPosition.z };

            if (std::isfinite(s_Hit.x) && std::isfinite(s_Hit.y) && std::isfinite(s_Hit.z) && coop::Distance(s_Hit, s_From) < 151.f) {
                p_Id = 0;
                p_Pos = s_Hit;
                p_Label = "a spot";
                return true;
            }
        }
    }

    // Nothing hit (or no collision in this build): the floor at our 47's level, where the line of
    // sight comes down to it.
    const float s_Drop = s_From.z - s_Local.pos.z;

    if (s_Ray.z > -0.02f || s_Drop <= 0.f)
        return false;

    const float s_T = s_Drop / -s_Ray.z;

    if (s_T > 100.f)
        return false;

    p_Id = 0;
    p_Pos = s_From + s_Ray * s_T;
    p_Label = "a spot";
    return true;
}

// A mark on that NPC, or for a place one within a few metres of it.
static bool MarksSame(uint64_t p_Id, const coop::Vec3& p_Pos, uint64_t p_OtherId, const coop::Vec3& p_OtherPos) {
    return p_Id != 0 ? p_Id == p_OtherId : p_OtherId == 0 && coop::Distance(p_Pos, p_OtherPos) < 2.5f;
}

void SdkWorld::AddMark(uint64_t p_Id, const coop::Vec3& p_Pos, bool p_Ours, const std::string& p_Label, bool p_Danger) {
    // A few marks per player (Settings, the partner's up to 3): the same one again replaces it, and
    // past that the oldest goes.
    std::erase_if(m_Marks, [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours && MarksSame(p_Id, p_Pos, p_Mark.id, p_Mark.pos); });
    const size_t s_Max = static_cast<size_t>(p_Ours ? std::clamp(m_MaxMarks, 1, 3) : 3);

    for (size_t s_Count = std::count_if(m_Marks.begin(), m_Marks.end(), [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours; });
         s_Count >= s_Max; --s_Count)
        m_Marks.erase(std::find_if(m_Marks.begin(), m_Marks.end(), [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours; }));

    ZActor* s_Actor = p_Id ? FindNpc(p_Id) : nullptr;
    m_Marks.push_back({ p_Id, p_Pos, m_Now, p_Ours, p_Label, p_Danger, s_Actor && s_Actor->m_bContractTarget, s_Actor && ActorDown(s_Actor) });

    if (m_Trace)
        m_Trace(std::string("mark: ") + (p_Ours ? "ours, " : "the partner's, ") + p_Label + (p_Danger ? " (danger)" : ""));
}

bool SdkWorld::OurMarkOn(uint64_t p_Id, const coop::Vec3& p_Pos, double& p_Age, bool& p_Danger) const {
    for (const auto& s_Mark : m_Marks) {
        if (s_Mark.ours && m_Now - s_Mark.time <= m_MarkSeconds && MarksSame(p_Id, p_Pos, s_Mark.id, s_Mark.pos)) {
            p_Age = m_Now - s_Mark.time;
            p_Danger = s_Mark.danger;
            return true;
        }
    }

    return false;
}

void SdkWorld::RemoveMark(bool p_Ours, uint64_t p_Id, const coop::Vec3& p_Pos) {
    std::erase_if(m_Marks, [&](const MarkState& p_Mark) { return p_Mark.ours == p_Ours && MarksSame(p_Id, p_Pos, p_Mark.id, p_Mark.pos); });
}

void SdkWorld::UpdateMarks() {
    std::erase_if(m_Marks, [&](const MarkState& p_Mark) {
        if (m_Now - p_Mark.time > m_MarkSeconds)
            return true;

        ZActor* s_Actor = p_Mark.id && !p_Mark.down ? FindNpc(p_Mark.id) : nullptr;

        if (!s_Actor || !ActorDown(s_Actor))
            return false;

        NotifyAs(ToastKind::Info, (p_Mark.ours ? "Your mark is down: " : m_PartnerName + "'s mark is down: ") + p_Mark.label + ".");
        return true;
    });
}

void SdkWorld::OnPeerMark(uint64_t p_Id, const coop::Vec3& p_Pos, uint8_t p_Kind) {
    if (p_Kind == coop::MarkKind_Remove) {
        RemoveMark(false, p_Id, p_Pos);

        if (m_Trace)
            m_Trace("mark: the partner took theirs back");

        return;
    }

    ZActor* s_Actor = p_Id ? FindNpc(p_Id) : nullptr;
    const bool s_Danger = p_Kind == coop::MarkKind_Danger;
    const std::string s_Label = s_Actor ? NpcLabel(s_Actor) : s_Danger ? "danger" : "a spot";
    AddMark(s_Actor ? p_Id : 0, p_Pos, false, s_Label, s_Danger);

    coop::Transform s_Local;
    const std::string s_Distance = GetLocalAvatar(s_Local) ? " (" + Distance(coop::Distance(s_Local.pos, p_Pos)) + ")" : std::string();

    if (s_Danger)
        NotifyAs(ToastKind::Warning, m_PartnerName + " warns you: " + (s_Actor ? s_Label : std::string("danger there")) + s_Distance + "!");
    else
        NotifyAs(ToastKind::Partner, m_PartnerName + " marked " + s_Label + s_Distance + ".");
}

// Through a scope (or the camera) far NPCs fill the picture: the partner's game sends them as it does
// near ones. How far in we are is the camera's own field of view.
bool SdkWorld::GetLocalSight(coop::Sight& p_Out) const {
    if (!m_InScene)
        return false;

    const auto s_Camera = Functions::GetCurrentCamera->Call();

    if (!s_Camera)
        return false;

    const float s_Degrees = s_Camera->GetFovYDeg();

    if (!std::isfinite(s_Degrees) || s_Degrees < 0.3f || s_Degrees > 170.f)
        return false;

    constexpr float c_HalfDegree = 3.14159265f / 360.f;
    float s_Zoom = std::tan(40.f * c_HalfDegree) / std::tan(s_Degrees * c_HalfDegree);
    const bool s_Zoomed = s_Zoom > 1.25f;
    // A scope's picture has a camera of its own, far closer than this one (1.3x behind a sniper rifle).
    constexpr float c_ScopeZoom = 6.f;

    if (s_Zoomed && (m_HeldScoped || IsSniperMap()))
        s_Zoom = std::max(s_Zoom, c_ScopeZoom);

    if (static_cast<int>(s_Zoomed) != m_ZoomTold) {
        m_ZoomTold = s_Zoomed;
        char s_Text[140];
        std::snprintf(s_Text, sizeof(s_Text), "sight: %s (field of view %.1f degrees, taken as %.1fx%s)", s_Zoomed ? "zoomed in" : "plain", s_Degrees, s_Zoom,
            m_HeldScoped ? ", the weapon has a scope" : "");
        if (m_Trace)
            m_Trace(s_Text);
    }

    SVector3 s_Origin, s_Dir;

    if (!s_Zoomed || m_ViewWidth < 1.f || !SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f, m_ViewHeight * 0.5f), s_Origin, s_Dir))
        return false;

    const coop::Vec3 s_Forward { s_Dir.x, s_Dir.y, s_Dir.z };
    const float s_Long = coop::Length(s_Forward);

    if (!std::isfinite(s_Long) || s_Long < 0.01f)
        return false;

    p_Out = { s_Forward * (1.f / s_Long), s_Zoom };
    return true;
}

SdkWorld::Overlay SdkWorld::BuildOverlay() const {
    Overlay s_Out;
    coop::Transform s_Local;
    s_Out.inMission = m_InScene && GetLocalAvatar(s_Local);

    if (!s_Out.inMission)
        return s_Out;

    s_Out.local = s_Local.pos;

    if (const auto s_Camera = Functions::GetCurrentCamera->Call()) {
        const SMatrix s_M = s_Camera->GetObjectToWorldMatrix();
        s_Out.camera = { s_M.Trans.x, s_M.Trans.y, s_M.Trans.z };
    }

    // Which way the view looks, and which way is right on screen (for the radar), from the lines
    // of sight through the screen's centre and a point right of it: no guess at the engine's axes.
    if (SVector3 s_Origin, s_Dir, s_RightOrigin, s_RightDir; m_ViewWidth >= 1.f &&
        SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f, m_ViewHeight * 0.5f), s_Origin, s_Dir) &&
        SDK()->ScreenToWorld(SVector2(m_ViewWidth * 0.5f + 100.f, m_ViewHeight * 0.5f), s_RightOrigin, s_RightDir)) {
        s_Out.cameraForward = { s_Dir.x, s_Dir.y, s_Dir.z };
        s_Out.cameraRight = { s_RightDir.x - s_Dir.x, s_RightDir.y - s_Dir.y, s_RightDir.z - s_Dir.z };
    }

    coop::Vec3 s_Partner;

    if (HasPartner() && GetPartnerPosition(s_Partner)) {
        s_Out.partnerShown = true;
        s_Out.partnerFeet = s_Partner;
        s_Out.partnerHead = s_Partner + coop::Vec3 { 0.f, 0.f, 2.05f };
        s_Out.partnerDistance = coop::Distance(s_Local.pos, s_Partner);
        s_Out.partnerHeight = s_Partner.z - s_Local.pos.z;
        s_Out.partnerDisguise = PartnerDisguise();
        s_Out.instinct = InstinctHeld();
        s_Out.gameGlow = PartnerGlow() > 0;
        std::string& s_Why = m_SilhouetteWhy;
        // The stand-in's parent list: the one matched to the partner's skeleton, or found from the
        // stand-in itself (once per stand-in) when the partner hasn't sent theirs.
        if (s_Out.instinct && m_RigParents.empty() && m_PartnerActor && m_SilhouetteParentsOf != m_PartnerActor && PoseHook::TargetBoneCount() > 1) {
            m_SilhouetteParentsOf = m_PartnerActor;
            const auto s_Found = RigScan::FindParents(AnimatorOf(m_PartnerActor), PoseHook::TargetBoneCount());
            m_SilhouetteParents = s_Found.empty() ? std::vector<int32_t> {} : s_Found[0].parents;
        }

        const std::vector<int32_t>& s_Parents = m_RigParents.empty() ? m_SilhouetteParents : m_RigParents;
        s_Why = !s_Out.instinct ? "instinct off" : PartnerGlow() != 0 ? "the game's own Instinct glow" :
            s_Parents.empty() ? "the stand-in's skeleton isn't known yet" : "";

        // Each bone of the stand-in as drawn this frame, in the world (row vectors, as the engine:
        // a bone's model transform is its own times its parent's; the world's comes last).
        if (s_Out.instinct && PartnerGlow() == 0 && !s_Parents.empty()) {
            std::vector<PoseHook::Bone> s_Pose;
            float s_Rows[4][3];

            if (!PoseHook::TargetWorldPose(s_Pose, s_Rows))
                s_Why = "no pose of the stand-in yet";
            else if (s_Pose.size() != s_Parents.size())
                s_Why = "pose has " + std::to_string(s_Pose.size()) + " bones, skeleton " + std::to_string(s_Parents.size());
            else {
                using namespace DirectX;
                const XMMATRIX s_World(s_Rows[0][0], s_Rows[0][1], s_Rows[0][2], 0.f, s_Rows[1][0], s_Rows[1][1], s_Rows[1][2], 0.f,
                    s_Rows[2][0], s_Rows[2][1], s_Rows[2][2], 0.f, s_Rows[3][0], s_Rows[3][1], s_Rows[3][2], 1.f);
                std::vector<XMMATRIX> s_Model(s_Pose.size());
                s_Out.partnerBones.resize(s_Pose.size());
                s_Out.partnerParents.assign(s_Parents.begin(), s_Parents.end());
                bool s_Ok = true;

                for (size_t i = 0; i < s_Pose.size() && s_Ok; ++i) {
                    const auto& b = s_Pose[i];
                    XMMATRIX s_Local = XMMatrixRotationQuaternion(XMQuaternionNormalize(XMVectorSet(b.rot[0], b.rot[1], b.rot[2], b.rot[3])));
                    s_Local.r[3] = XMVectorSet(b.pos[0], b.pos[1], b.pos[2], 1.f);
                    const int32_t s_Parent = s_Parents[i];

                    // Parents come before their children; anything else isn't a skeleton we can read.
                    if (s_Parent >= static_cast<int32_t>(i)) {
                        s_Ok = false;
                        break;
                    }

                    s_Model[i] = s_Parent < 0 ? s_Local : XMMatrixMultiply(s_Local, s_Model[s_Parent]);
                    XMFLOAT3 s_P;
                    XMStoreFloat3(&s_P, XMVector3Transform(XMVectorZero(), XMMatrixMultiply(s_Model[i], s_World)));
                    s_Out.partnerBones[i] = { s_P.x, s_P.y, s_P.z };
                }

                // Sanity: the skeleton must stand where the partner is (else nothing is drawn).
                const float s_Off = s_Ok ? coop::Distance(s_Out.partnerBones[std::min<size_t>(1, s_Out.partnerBones.size() - 1)], s_Out.partnerFeet) : -1.f;

                if (!s_Ok || s_Off > 3.f) {
                    s_Why = !s_Ok ? "a bone's parent comes after it" : "the skeleton stands " + std::to_string(s_Off) + " m from the partner";
                    s_Out.partnerBones.clear();
                    s_Out.partnerParents.clear();
                }
                else
                    s_Why = "drawn (" + std::to_string(s_Out.partnerBones.size()) + " bones)";
            }
        }
    }

    s_Out.pulse = m_Now < m_PulseUntil;

    s_Out.markSeconds = static_cast<float>(m_MarkSeconds);

    if (m_PartnerSignal >= 0 && m_Now - m_PartnerSignalAt < 4.0) {
        s_Out.signal = m_PartnerSignal;
        s_Out.signalAge = static_cast<float>(m_Now - m_PartnerSignalAt);
    }

    // Target assist: the mission's living targets.
    if (m_ListTargets) {
        for (const auto& [s_Id, s_Npc] : m_NpcsById) {
            ZEntityRef s_Ref;

            if (!s_Npc || !s_Npc->m_bContractTarget || !s_Npc->m_bEnabled || ActorDown(s_Npc) || (s_Npc->GetID(s_Ref), !s_Ref))
                continue;

            if (const auto* s_Spatial = s_Ref.QueryInterface<ZSpatialEntity>())
                s_Out.targets.push_back(ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos);
        }
    }

    // The partner's own targets and suspects (Freelancer): whoever of them still stands.
    if (!m_PartnerTargets.empty() || !m_PartnerSuspects.empty()) {
        RefreshNpcRepoIds();

        for (const auto* s_List : { &m_PartnerTargets, &m_PartnerSuspects }) {
            for (const std::string& s_Repo : *s_List) {
                const auto s_Known = m_NpcByRepo.find(s_Repo);
                const auto s_It = s_Known == m_NpcByRepo.end() ? m_NpcsById.end() : m_NpcsById.find(s_Known->second);

                if (s_It == m_NpcsById.end() || !s_It->second || !s_It->second->m_bEnabled || ActorDown(s_It->second))
                    continue;

                ZEntityRef s_Ref;
                s_It->second->GetID(s_Ref);

                if (const auto* s_Spatial = s_Ref ? s_Ref.QueryInterface<ZSpatialEntity>() : nullptr) {
                    Overlay::Person s_Person;
                    s_Person.feet = s_Person.head = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
                    s_Person.head.z += 1.95f;
                    s_Person.distance = coop::Distance(s_Person.feet, s_Out.local);
                    s_Person.suspect = s_List == &m_PartnerSuspects;
                    s_Out.partnerPeople.push_back(s_Person);
                }
            }
        }
    }

    for (const auto& s_Mark : m_Marks) {
        if (m_Now - s_Mark.time > m_MarkSeconds)
            continue;

        Overlay::Marker s_Marker;
        s_Marker.pos = s_Mark.pos;

        // An NPC's mark follows it.
        if (ZActor* s_Actor = s_Mark.id ? FindNpc(s_Mark.id) : nullptr) {
            ZEntityRef s_Ref;
            s_Actor->GetID(s_Ref);

            if (const auto* s_Spatial = s_Ref ? s_Ref.QueryInterface<ZSpatialEntity>() : nullptr)
                s_Marker.pos = ToTransform(s_Spatial->GetObjectToWorldMatrix()).pos;
        }

        s_Marker.distance = coop::Distance(s_Local.pos, s_Marker.pos);
        s_Marker.ground = s_Marker.pos;
        s_Marker.pos = s_Marker.pos + coop::Vec3 { 0.f, 0.f, s_Mark.id ? 2.2f : 0.3f };
        s_Marker.label = s_Mark.label;
        s_Marker.ours = s_Mark.ours;
        s_Marker.danger = s_Mark.danger;
        s_Marker.target = s_Mark.target;
        s_Marker.age = static_cast<float>(m_Now - s_Mark.time);
        s_Out.marks.push_back(std::move(s_Marker));
    }

    return s_Out;
}

bool SdkWorld::RegroupToPartner(std::string& p_Why) {
    auto s_Player = SDK()->GetLocalPlayer();
    const auto* s_Stand = m_Partner && HasPartner() ? m_Partner.QueryInterface<ZSpatialEntity>() : nullptr;

    if (!m_InScene || !s_Player || !s_Stand) {
        p_Why = "your partner isn't in the mission with you";
        return false;
    }

    auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial) {
        p_Why = "your 47 isn't there";
        return false;
    }

    // A step behind them (characters face -Y in their own frame), where they just came from.
    SMatrix s_Matrix = s_Stand->GetObjectToWorldMatrix();
    s_Matrix.Trans.x += s_Matrix.YAxis.x * 1.2f;
    s_Matrix.Trans.y += s_Matrix.YAxis.y * 1.2f;
    s_Spatial->SetObjectToWorldMatrixFromEditor(s_Matrix);

    if (m_Trace)
        m_Trace("regroup: our 47 moved behind the stand-in");

    return true;
}

void SdkWorld::SetPauseTogether(bool p_On) {
    if (p_On == m_PauseTogether)
        return;

    m_PauseTogether = p_On;
    GamePause::SetPartnerPause(WantPartnerHold());
}

void SdkWorld::UpdatePauseCap() {
    // A partner who walked away with their pause menu open: after a while our game goes on.
    if (m_PartnerWantsPause && !m_PauseCapped && m_PartnerPauseSince >= 0.0 && m_Now - m_PartnerPauseSince >= c_PauseHoldMax) {
        m_PauseCapped = true;
        NotifyAs(ToastKind::Warning, m_PartnerName + " has been paused for 2 minutes: your game goes on. It pauses with theirs again next time.");
    }

    // Every frame: their menu (only their map, say) can change while they stay paused.
    if (m_InScene)
        GamePause::SetPartnerPause(WantPartnerHold());
}

std::string SdkWorld::Distance(float p_Metres) const {
    char s_Text[24];
    std::snprintf(s_Text, sizeof(s_Text), m_Feet ? "%.0f ft" : "%.0f m", m_Feet ? p_Metres * 3.28084f : p_Metres);
    return s_Text;
}

std::string SdkWorld::PartnerDisguise() const {
    if (!m_HasPartnerOutfit)
        return {};

    const auto* s_Kit = FindOutfitKit(m_PartnerOutfit.repositoryId);

    if (!s_Kit || !s_Kit->m_pInterfaceRef)
        return {};

    if (s_Kit->m_pInterfaceRef->m_bIsHitmanSuit)
        return "their suit";

    const ZString& s_Name = s_Kit->m_pInterfaceRef->m_sCommonName;
    return coop::GameEvents::PlainText(std::string(s_Name.c_str(), s_Name.size()), 40);
}

namespace {
// A 16 byte property (a ZGuid) straight from the entity, without the SDK's allocating getter.
bool GuidProperty(const ZEntityRef& p_Ref, const char* p_Name, ZGuid& p_Out) {
    const auto s_Entity = p_Ref.GetEntity();

    if (!s_Entity)
        return false;

    const auto s_Type = s_Entity->GetType();

    if (!s_Type || !s_Type->m_pPropertyData)
        return false;

    const uint32_t s_Id = Hash::Crc32(p_Name, std::strlen(p_Name));

    for (uint32_t i = 0; i < s_Type->m_pPropertyData->size(); ++i) {
        const SPropertyData* s_Property = &(*s_Type->m_pPropertyData)[i];

        if (s_Property->m_nPropertyID != s_Id)
            continue;

        const auto* s_Info = s_Property->GetPropertyInfo();

        if (!s_Info || !s_Info->m_propertyInfo.m_Type || !s_Info->m_propertyInfo.m_Type->GetTypeInfo() ||
            s_Info->m_propertyInfo.m_Type->GetTypeInfo()->m_nTypeSize != sizeof(ZGuid))
            return false;

        const auto s_Address = reinterpret_cast<uintptr_t>(p_Ref.m_pObj) + s_Property->m_nPropertyOffset;

        if (s_Info->m_propertyInfo.m_Flags & EPropertyInfoFlags::E_HAS_GETTER_SETTER)
            s_Info->m_propertyInfo.m_PropertyGetter(reinterpret_cast<void*>(s_Address), &p_Out, s_Info->m_propertyInfo.m_nExtraData);
        else
            std::memcpy(static_cast<void*>(&p_Out), reinterpret_cast<const void*>(s_Address), sizeof(ZGuid));

        return true;
    }

    return false;
}

std::string LowerGuid(const ZGuid& p_Guid) {
    const ZString s_Str = p_Guid.ToString();
    std::string s_Text(s_Str.c_str(), s_Str.size());

    for (char& c : s_Text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    return s_Text == "00000000-0000-0000-0000-000000000000" ? std::string() : s_Text;
}
}

void SdkWorld::SetPartnerPeople(const coop::FreelancerPlan& p_Plan) {
    if (m_PartnerPeopleFixed)
        return;

    m_PartnerTargets = p_Plan.targets;
    m_PartnerSuspects = p_Plan.suspects;
}

std::string SdkWorld::TestPartnerPeople(size_t p_Count) {
    m_PartnerTargets.clear();
    m_PartnerSuspects.clear();
    m_PartnerPeopleFixed = p_Count > 0;
    RefreshNpcRepoIds();

    for (const auto& [s_Repo, s_Id] : m_NpcByRepo) {
        const auto s_It = m_NpcsById.find(s_Id);

        if (m_PartnerTargets.size() + m_PartnerSuspects.size() >= p_Count)
            break;

        if (s_It != m_NpcsById.end() && s_It->second && s_It->second->m_bEnabled && !ActorDown(s_It->second))
            (m_PartnerTargets.size() > m_PartnerSuspects.size() ? m_PartnerSuspects : m_PartnerTargets).push_back(s_Repo);
    }

    return std::to_string(m_PartnerTargets.size()) + " targets, " + std::to_string(m_PartnerSuspects.size()) + " suspects, " +
        std::to_string(BuildOverlay().partnerPeople.size()) + " found in the level";
}

void SdkWorld::RefreshNpcRepoIds() const {
    // Now and then, and when NPCs came or went.
    if (m_Now - m_NpcByRepoAt < 5.0 && m_NpcByRepoFor == m_NpcsById.size())
        return;

    const BlackBox::Scope s_Section("knowing the level's people by their id");
    m_NpcByRepoAt = m_Now;
    m_NpcByRepoFor = m_NpcsById.size();
    m_NpcByRepo.clear();
    std::unordered_set<std::string> s_Shared;
    // The property's name isn't in the SDK: the first of these that an actor has is it.
    static constexpr const char* c_Names[] = { "RepositoryId", "m_RepositoryId", "m_sRepositoryId", "m_CharacterRepositoryId", "CharacterId" };

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        if (!s_Actor)
            continue;

        ZEntityRef s_Ref;
        s_Actor->GetID(s_Ref);
        ZGuid s_Guid;
        bool s_Have = false;

        if (m_RepoProperty) {
            s_Have = GuidProperty(s_Ref, m_RepoProperty, s_Guid);
        }
        else {
            for (const char* s_Name : c_Names) {
                if (GuidProperty(s_Ref, s_Name, s_Guid)) {
                    m_RepoProperty = s_Name;
                    s_Have = true;
                    break;
                }
            }
        }

        const std::string s_Text = s_Have ? LowerGuid(s_Guid) : std::string();

        if (s_Text.empty() || s_Shared.contains(s_Text))
            continue;

        // An id two NPCs share (the crowd's) names neither.
        if (!m_NpcByRepo.emplace(s_Text, s_Id).second) {
            m_NpcByRepo.erase(s_Text);
            s_Shared.insert(s_Text);
        }
    }

    BlackBox::Note("npcs", "%zu of %zu NPCs known by repository id (property %s)", m_NpcByRepo.size(), m_NpcsById.size(),
        m_RepoProperty ? m_RepoProperty : "not found");
}

std::string SdkWorld::DescribeNpcIds() const {
    RefreshNpcRepoIds();
    return std::to_string(m_NpcByRepo.size()) + " of " + std::to_string(m_NpcsById.size()) + " NPCs known by repository id" +
        (m_RepoProperty ? "" : " (property not found)");
}

std::vector<uint64_t> SdkWorld::NpcsNamedIn(const std::string& p_EventJson, size_t p_Max) const {
    std::vector<uint64_t> s_Out;

    if (!m_InScene || m_NpcsById.empty())
        return s_Out;

    RefreshNpcRepoIds();

    if (m_NpcByRepo.empty())
        return s_Out;

    // Every "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" in the event.
    const auto s_Hex = [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; };

    for (size_t i = 0; i + 36 <= p_EventJson.size() && s_Out.size() < p_Max; ++i) {
        if (p_EventJson[i] != '"' || i + 37 >= p_EventJson.size() || p_EventJson[i + 37] != '"')
            continue;

        bool s_Guid = true;

        for (size_t k = 0; k < 36 && s_Guid; ++k) {
            const char c = p_EventJson[i + 1 + k];
            s_Guid = (k == 8 || k == 13 || k == 18 || k == 23) ? c == '-' : s_Hex(c);
        }

        if (!s_Guid)
            continue;

        std::string s_Key = p_EventJson.substr(i + 1, 36);

        for (char& c : s_Key)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        i += 37;
        const auto s_It = m_NpcByRepo.find(s_Key);

        if (s_It == m_NpcByRepo.end())
            continue;

        ZActor* s_Actor = FindNpc(s_It->second);

        if (s_Actor && s_Actor != m_PartnerActor && !ActorDown(s_Actor) && std::find(s_Out.begin(), s_Out.end(), s_It->second) == s_Out.end())
            s_Out.push_back(s_It->second);
    }

    return s_Out;
}

void SdkWorld::OnOwnShot() {
    coop::Transform s_Local;

    if (!m_InScene || !GetLocalAvatar(s_Local) || m_NoiseSpots.size() >= 62)
        return;

    // Where our 47 stands, and what the shot hits (the line of sight: the crosshair is where the
    // bullet goes, as in the game). An NPC hit is taken by the hit itself.
    m_NoiseSpots.push_back(s_Local.pos);
    uint64_t s_Id = 0;
    coop::Vec3 s_At;
    std::string s_Label;

    if (PickAimed(s_Id, s_At, s_Label) && s_Id == 0)
        m_NoiseSpots.push_back(s_At);

    BlackBox::Note("noise", "our 47 fired%s", s_Id == 0 && !s_Label.empty() ? ", the bullet lands by a spot" : "");
}

std::vector<uint64_t> SdkWorld::TakeNoiseClaims() {
    std::vector<uint64_t> s_Out;

    if (m_NoiseSpots.empty())
        return s_Out;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        // Calm ones only: one searching or fighting stays with the game it does that in.
        if (!s_Actor || s_Actor == m_PartnerActor || ActorDown(s_Actor) || !s_Actor->m_bEnabled ||
            CrashGuards::TensionOf(s_Actor->m_pKnowledge) >= static_cast<int32_t>(EGameTension::EGT_Agitated) || !ActorTransform(s_Actor, s_Xf))
            continue;

        for (const coop::Vec3& s_Spot : m_NoiseSpots) {
            if (coop::Distance(s_Xf.pos, s_Spot) < 9.f) {
                s_Out.push_back(s_Id);
                break;
            }
        }
    }

    m_NoiseSpots.clear();
    return s_Out;
}

// What our 47 set off in the level's script since the last call, told to the partner; and where
// our 47 stands, for telling its doing from the script's own.
void SdkWorld::UpdateScriptSync() {
    coop::Transform s_Local;
    const bool s_Have = m_InScene && GetLocalAvatar(s_Local);
    WorldScript::SetHero(s_Local.pos.x, s_Local.pos.y, s_Local.pos.z, s_Have);

    m_ScriptFired.clear();

    if (!WorldScript::Take(m_ScriptFired))
        return;

    for (const auto& s_Fired : m_ScriptFired) {
        char s_Text[140];
        std::snprintf(s_Text, sizeof(s_Text), "%llu %u %d %u", static_cast<unsigned long long>(s_Fired.key), s_Fired.pin, s_Fired.kind, s_Fired.bits);
        Tell("Coop_Pin", s_Text);

        if (m_Trace)
            m_Trace("script: our 47 set off " + WorldScript::PinName(s_Fired.pin) + " of an interaction, told to the partner");
    }
}

// An interaction's "it was used" pin, with the record the engine sends along: the kind of action, who
// did it and to what. Without it everything a level hangs on Activated never happened for the partner
// (only ActivatedVoid, which carries nothing, was told). Whoever did it is this game's 47, as it always
// is in the level's own script, and the object is this game's own.
bool SdkWorld::SignalAction(ZEntityRef p_Action, uint32_t p_Pin, int32_t p_Type) {
    const char* s_Why = nullptr;
    auto s_Player = SDK()->GetLocalPlayer();
    ReflectedValue s_Info("SActionInfo");

    if (!s_Info.Valid() || !s_Player)
        s_Why = "no such record, or no 47";
    else {
        // The operator is a reference to an entity and the interface of it that the field asks for.
        struct { ZEntityRef entity; void* face; } s_Operator { s_Player.m_entityRef, nullptr };
        const std::string s_Wanted = s_Info.FieldType("m_pOperator");

        if (s_Wanted.rfind("TEntityRef<", 0) == 0 && s_Wanted.back() == '>') {
            const std::string s_Face = s_Wanted.substr(11, s_Wanted.size() - 12);

            if (STypeID* s_Id = (*Globals::TypeRegistry)->GetTypeID(ZString(std::string_view(s_Face))))
                s_Operator.face = s_Player.m_entityRef.QueryInterface(s_Id);
        }

        ZEntityRef s_Object;

        if (const SPropertyData* s_Prop = FindPropertyData(p_Action, "m_Object"))
            CopyGuarded(reinterpret_cast<const uint8_t*>(p_Action.m_pObj) + s_Prop->m_nPropertyOffset, &s_Object, sizeof(s_Object));

        if (!s_Operator.face)
            s_Why = "47 isn't what the record asks for";
        else if (!s_Info.Set("m_eActionType", p_Type) || !s_Info.Set("m_pOperator", s_Operator) || !s_Info.Set("m_Object", s_Object))
            s_Why = "the record has changed in this version of the game";
    }

    if (s_Why) {
        if (!m_ActionInfoTold && m_Trace)
            m_Trace(std::string("script: an interaction's record can't be built (") + s_Why + "): its Activated pin is left out");

        m_ActionInfoTold = true;
        return false;
    }

    ZObjectRef s_Data;
    s_Data.Assign(s_Info.TypeId(), s_Info.Data());
    p_Action.SignalOutputPin(p_Pin, s_Data);
    return true;
}

void SdkWorld::ApplyPeerScriptPin(const std::string& p_Text) {
    unsigned long long s_Key = 0;
    unsigned s_Pin = 0, s_Bits = 0;
    int s_Kind = 0;

    if (std::sscanf(p_Text.c_str(), "%llu %u %d %u", &s_Key, &s_Pin, &s_Kind, &s_Bits) < 2 || !m_InScene || !WorldScript::Shared() ||
        coop::PinJudge::OnlyThePrompt(s_Pin))
        return;

    const auto s_Ref = m_ScriptRefs.find(s_Key);
    std::string s_Name;

    if (s_Ref == m_ScriptRefs.end() || !WorldScript::BeginReplay(s_Key, s_Pin, s_Name)) {
        // Not in this game (the interactions weren't found yet, or the two games differ there).
        m_PendingPins.push_back({ s_Key, s_Pin, m_Now, s_Kind, s_Bits });
        BlackBox::Note("script", "the partner's %s of %016llx isn't in this game yet: kept for 10 s", WorldScript::PinName(s_Pin).c_str(), s_Key);
        return;
    }

    {
        const BlackBox::Scope s_Section("signalling an interaction the partner did");
        float s_Float = 0.f;
        std::memcpy(&s_Float, &s_Bits, sizeof(s_Float));

        switch (s_Kind) {
            case WorldScript::Value_Int32: s_Ref->second.SignalOutputPin(s_Pin, ZVariant<int32>(static_cast<int32>(s_Bits))); break;
            case WorldScript::Value_Bool: s_Ref->second.SignalOutputPin(s_Pin, ZVariant<bool>(s_Bits != 0)); break;
            case WorldScript::Value_Float: s_Ref->second.SignalOutputPin(s_Pin, ZVariant<float32>(s_Float)); break;
            case WorldScript::Value_UInt32: s_Ref->second.SignalOutputPin(s_Pin, ZVariant<uint32>(s_Bits)); break;
            case WorldScript::Value_Action: SignalAction(s_Ref->second, s_Pin, static_cast<int32_t>(s_Bits)); break;
            default: s_Ref->second.SignalOutputPin(s_Pin); break;
        }
    }

    WorldScript::EndReplay();

    if (m_Trace)
        m_Trace("script: the partner set off " + WorldScript::PinName(s_Pin) + " of '" + s_Name + "': done here too");
}

// The partner's interactions that came before ours were found (a few seconds into a mission).
void SdkWorld::RetryPeerScriptPins() {
    if (m_PendingPins.empty() || m_ScriptRefs.empty())
        return;

    auto s_Pending = std::move(m_PendingPins);
    m_PendingPins.clear();

    for (const auto& s_Pin : s_Pending) {
        if (m_Now - s_Pin.at > 10.0)
            continue;

        if (m_ScriptRefs.contains(s_Pin.key)) {
            char s_Text[140];
            std::snprintf(s_Text, sizeof(s_Text), "%llu %u %d %u", static_cast<unsigned long long>(s_Pin.key), s_Pin.pin, s_Pin.kind, s_Pin.bits);
            ApplyPeerScriptPin(s_Text);
        }
        else {
            m_PendingPins.push_back(s_Pin);
        }
    }
}

// Test channel. script list [n] | goto <key> | fire <key> <pin> | stats | share 0/1
std::string SdkWorld::ScriptTest(const std::string& p_Arg) {
    std::istringstream s_Args(p_Arg);
    std::string s_What;
    s_Args >> s_What;

    if (!m_DoorsFound && m_InScene)
        FindDoors();

    coop::Transform s_Local;
    const bool s_Have = GetLocalAvatar(s_Local);

    if (s_What == "list") {
        size_t s_Max = 12;
        s_Args >> s_Max;
        auto s_List = WorldScript::List();
        const auto s_Dist = [&](const WorldScript::Watched& w) {
            return w.hasPos && s_Have ? coop::Distance({ w.pos[0], w.pos[1], w.pos[2] }, s_Local.pos) : 1e6f;
        };
        std::sort(s_List.begin(), s_List.end(), [&](const auto& a, const auto& b) { return s_Dist(a) < s_Dist(b); });
        std::string s_Out = "script: " + WorldScript::Describe();

        for (size_t i = 0; i < s_List.size() && i < s_Max; ++i) {
            char s_Text[200];
            std::snprintf(s_Text, sizeof(s_Text), "\nscript: #%zu key %llu type %x %s '%s' %.1f m", i, static_cast<unsigned long long>(s_List[i].key),
                s_List[i].type, s_List[i].shared ? "shared" : "own-sync", s_List[i].name, s_Dist(s_List[i]));
            s_Out += s_Text;
        }

        return s_Out;
    }

    if (s_What == "goto") {
        unsigned long long s_Key = 0;
        int s_Side = 0; // which side of it 47 stands on, facing it
        s_Args >> s_Key >> s_Side;
        auto s_Player = SDK()->GetLocalPlayer();

        for (const auto& s_Watched : WorldScript::List()) {
            if (s_Watched.key != s_Key || !s_Watched.hasPos || !s_Player)
                continue;

            if (auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>()) {
                constexpr float c_X[4] = { 1.f, 0.f, -1.f, 0.f }, c_Y[4] = { 0.f, 1.f, 0.f, -1.f };
                const int s_At = ((s_Side % 4) + 4) % 4;
                // Turned about the vertical so that his forward (-Y at no turn) looks at it.
                const float s_Turn = std::atan2(c_X[s_At], -c_Y[s_At]) + 3.14159265f;
                coop::Transform s_New;
                s_New.pos = { s_Watched.pos[0] + 0.75f * c_X[s_At], s_Watched.pos[1] + 0.75f * c_Y[s_At], s_Watched.pos[2] };
                s_New.rot = { 0.f, 0.f, std::sin(s_Turn * 0.5f), std::cos(s_Turn * 0.5f) };
                const SMatrix s_To = ToMatrix(s_New);
                s_Spatial->SetObjectToWorldMatrixFromEditor(s_To);
                return "script: went to '" + std::string(s_Watched.name) + "'";
            }
        }

        return "script: no such interaction with a place";
    }

    if (s_What == "fire") {
        std::string s_Rest;
        std::getline(s_Args, s_Rest);
        const auto s_Before = WorldScript::Stats();
        ApplyPeerScriptPin(s_Rest);
        const auto s_After = WorldScript::Stats();
        return std::string("script: fired as the partner's: ") + (s_After.applied > s_Before.applied ? "applied" : "not applied");
    }

    // As the engine signals an interaction 47 used (both its pins, in its order). Not a real press.
    if (s_What == "use") {
        unsigned long long s_Key = 0;
        s_Args >> s_Key;
        const auto s_Ref = m_ScriptRefs.find(s_Key);

        if (s_Ref == m_ScriptRefs.end())
            return "script: no such interaction";

        ZEntityRef s_Action = s_Ref->second;
        const bool s_Whole = SignalAction(s_Action, Hash::Crc32("Activated", 9), 0);
        s_Action.SignalOutputPin(Hash::Crc32("ActivatedVoid", 13));
        return std::string("script: used, ") + (s_Whole ? "with its record" : "without its record");
    }

    if (s_What == "share") {
        int s_On = 1;
        s_Args >> s_On;
        WorldScript::SetShared(s_On != 0);
    }

    return "script: " + WorldScript::Describe();
}

// Test channel. pins yaw <degrees> | on | off | (nothing: where things stand)
std::string SdkWorld::PinTest(const std::string& p_Arg) {
    std::istringstream s_Args(p_Arg);
    std::string s_What;
    s_Args >> s_What;

    if (s_What == "yaw")
        s_Args >> m_PinTestYaw;
    else if (s_What == "on" || s_What == "off")
        PoseHook::SetPinsOn(s_What == "on");

    char s_Text[200];
    std::snprintf(s_Text, sizeof(s_Text), "pins: %s, %zu NPCs placed, bodies put down turned by %.0f deg; %s", PoseHook::PinsOn() ? "on" : "off",
        m_NpcPins.size(), m_PinTestYaw, DescribeNpcIds().c_str());
    return s_Text;
}

// Every 20 s, into the flight recorder: the NPCs nearest our 47, each with who runs it, how alert
// it is and where it stands. With both players' recorders side by side, an NPC that stood wrong
// or did nothing can be followed back to the moment it changed hands.
void SdkWorld::NoteNpcTable() {
    if (!m_InScene || m_Now < m_NextNpcTable)
        return;

    m_NextNpcTable = m_Now + 20.0;
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local) || m_NpcsById.empty())
        return;

    struct Row {
        float distance;
        uint64_t id;
        ZActor* actor;
        coop::Transform xf;
    };
    std::vector<Row> s_Rows;

    for (const auto& [s_Id, s_Actor] : m_NpcsById) {
        coop::Transform s_Xf;

        if (s_Actor && s_Actor != m_PartnerActor && ActorTransform(s_Actor, s_Xf))
            s_Rows.push_back({ coop::Distance(s_Xf.pos, s_Local.pos), s_Id, s_Actor, s_Xf });
    }

    std::sort(s_Rows.begin(), s_Rows.end(), [](const Row& a, const Row& b) { return a.distance < b.distance; });
    BlackBox::Note("npctable", "%zu NPCs, %zu puppets, %zu pinned; our 47 at %.1f %.1f %.1f; the nearest:", s_Rows.size(), CrashGuards::PuppetCount(),
        m_NpcPins.size(), s_Local.pos.x, s_Local.pos.y, s_Local.pos.z);

    for (size_t i = 0; i < s_Rows.size() && i < 24; ++i) {
        const Row& r = s_Rows[i];
        BlackBox::Note("npctable", "%016llx %-22.22s %s%s alert %d, %.1f m off at %.1f %.1f %.1f", static_cast<unsigned long long>(r.id),
            r.actor->m_sActorName.c_str() ? r.actor->m_sActorName.c_str() : "", CrashGuards::IsPuppet(r.actor) ? "puppet" : "ours  ",
            r.actor->IsDead() ? (Pacified(r.actor) ? " (out)" : " (dead)") : "", CrashGuards::TensionOf(r.actor->m_pKnowledge), r.distance, r.xf.pos.x,
            r.xf.pos.y, r.xf.pos.z);
    }
}

// Test channel. goto <x> <y> <z> [face x y]: our 47 there (facing that point).
// Test: a real pickup by our 47. "find": the nearest loose item on 47's floor (its id and place, and
// a spot 0.7 m from it to stand at); "check <id>": whether 47 holds it now.
std::string SdkWorld::PickupTest(const std::string& p_Arg) {
    coop::Transform s_Local;

    if (!GetLocalAvatar(s_Local))
        return "pickup: no 47";

    const auto s_Player = SDK()->GetLocalPlayer();
    uint64_t s_Want = 0;
    const bool s_Check = std::sscanf(p_Arg.c_str(), "check %llu", reinterpret_cast<unsigned long long*>(&s_Want)) == 1;
    const bool s_Bring = p_Arg == "bring";
    float s_Best = 40.f;
    uint64_t s_BestId = 0;
    coop::Vec3 s_At {};
    std::string s_Name, s_Result = "pickup: " + std::to_string(s_Want) + " not found";

    ForEachItem([&](uint64_t p_Id, ZHM5Item* p_Item, const ZEntityRef& p_Ref) {
        const std::string s_Title = p_Item->m_pItemConfigDescriptor ? p_Item->m_pItemConfigDescriptor->m_sTitle.c_str() : "?";

        if (s_Check) {
            if (p_Id == s_Want)
                s_Result = "pickup: " + s_Title + (s_Player && p_Item->m_pOwner == s_Player.m_entityRef ? " held by 47" : p_Item->m_pOwner ? " held by someone else" : " not held");
            return;
        }

        const auto* s_Spatial = p_Ref.QueryInterface<ZSpatialEntity>();

        if (!s_Spatial || p_Item->m_pOwner)
            return;

        const coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());

        if (!s_Bring && std::fabs(s_Xf.pos.z - s_Local.pos.z) > 1.2f)
            return;

        if (const float s_D = coop::Distance(s_Xf.pos, s_Local.pos); s_D < s_Best) {
            s_Best = s_D;
            s_BestId = p_Id;
            s_At = s_Xf.pos;
            s_Name = s_Title;
        }
    });

    if (s_Check)
        return s_Result;

    if (!s_BestId)
        return "pickup: no loose item on this floor within 40 m";

    // "bring": the item laid on the floor 0.6 m in front of 47 (47's forward is -Y in his own
    // space), dropped from a little above so it settles.
    if (s_Bring) {
        ZEntityRef s_Found;

        ForEachItem([&](uint64_t p_Id, ZHM5Item*, const ZEntityRef& p_Ref) {
            if (p_Id == s_BestId)
                s_Found = p_Ref;
        });

        auto* s_Spatial = s_Found ? s_Found.QueryInterface<ZSpatialEntity>() : nullptr;

        if (!s_Spatial)
            return "pickup: the item went away";

        const coop::Quat q = s_Local.rot;
        const coop::Vec3 v { 0.f, -1.f, 0.f };
        const coop::Vec3 u { q.x, q.y, q.z };
        const coop::Vec3 t { 2.f * (u.y * v.z - u.z * v.y), 2.f * (u.z * v.x - u.x * v.z), 2.f * (u.x * v.y - u.y * v.x) };
        const coop::Vec3 s_Fwd { v.x + q.w * t.x + (u.y * t.z - u.z * t.y), v.y + q.w * t.y + (u.z * t.x - u.x * t.z), 0.f };
        coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());
        s_Xf.pos = { s_Local.pos.x + s_Fwd.x * 0.6f, s_Local.pos.y + s_Fwd.y * 0.6f, s_Local.pos.z + 0.25f };
        s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Xf));
        char s_Text[200];
        std::snprintf(s_Text, sizeof(s_Text), "pickup: %llu %s brought to %.2f %.2f %.2f", static_cast<unsigned long long>(s_BestId), s_Name.c_str(),
            s_Xf.pos.x, s_Xf.pos.y, s_Xf.pos.z);
        return s_Text;
    }

    // Stand 0.7 m from it on the side 47 comes from, at 47's floor height.
    coop::Vec3 s_Dir = s_Local.pos - s_At;
    s_Dir.z = 0.f;
    const float s_Len = std::sqrt(s_Dir.x * s_Dir.x + s_Dir.y * s_Dir.y);
    s_Dir = s_Len > 0.01f ? s_Dir * (0.7f / s_Len) : coop::Vec3 { 0.7f, 0.f, 0.f };
    char s_Text[256];
    std::snprintf(s_Text, sizeof(s_Text), "pickup: %llu %s at %.2f %.2f %.2f stand %.2f %.2f %.2f", static_cast<unsigned long long>(s_BestId), s_Name.c_str(),
        s_At.x, s_At.y, s_At.z, s_At.x + s_Dir.x, s_At.y + s_Dir.y, s_Local.pos.z);
    return s_Text;
}

std::string SdkWorld::GotoTest(const std::string& p_Arg) {
    float x = 0.f, y = 0.f, z = 0.f, fx = 0.f, fy = 0.f;
    const int s_Read = std::sscanf(p_Arg.c_str(), "%f %f %f %f %f", &x, &y, &z, &fx, &fy);
    auto s_Player = SDK()->GetLocalPlayer();

    if (s_Read < 3 || !s_Player)
        return "goto: give x y z";

    auto* s_Spatial = s_Player.m_entityRef.QueryInterface<ZSpatialEntity>();

    if (!s_Spatial)
        return "goto: no 47";

    coop::Transform s_Xf = ToTransform(s_Spatial->GetObjectToWorldMatrix());
    s_Xf.pos = { x, y, z };

    if (s_Read >= 5) {
        // 47's forward is -Y in his own space (see the stand-in's facing).
        const float s_Yaw = std::atan2(-(fx - x), fy - y) + 3.14159265f;
        s_Xf.rot = { 0.f, 0.f, std::sin(s_Yaw * 0.5f), std::cos(s_Yaw * 0.5f) };
    }

    s_Spatial->SetObjectToWorldMatrixFromEditor(ToMatrix(s_Xf));
    return "goto: at " + std::to_string(x) + " " + std::to_string(y) + " " + std::to_string(z);
}
