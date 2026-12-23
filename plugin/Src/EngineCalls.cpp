// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "EngineCalls.h"

#include <Functions.h>
#include <Globals.h>

#include "CrashGuards.h"

namespace {
// ZWorldInventory::DestroyItem as compiled in 3.300.1 (HITMAN3.exe+0xDEFA60). The same function with
// other registers saved first: the SDK 4.2.1 pattern (3.300.0, +0xDEF440) no longer finds it, and
// every item the partner took stayed lying in this game.
constexpr const char* c_DestroyItem = "48 8B C4 41 54 48 83 EC ?? 48 89 58 18 4C 8B E2 4C 89 68 ?? 4C 8B E9 48 8B 4A 08";

using DestroyItemFn = void (*)(ZWorldInventory* p_Inventory, TEntityRef<IItemBase> p_Item);
DestroyItemFn g_DestroyItem = nullptr;
std::string g_State = "not checked yet";
}

void EngineCalls::Install() {
    int s_Total = 0;
    std::string s_Missing, s_Own;
    const auto s_Check = [&](const char* p_Name, bool p_Found) {
        ++s_Total;

        if (!p_Found)
            s_Missing += (s_Missing.empty() ? "" : ", ") + std::string(p_Name);
    };

#define COOP_CHECK(p_Name) s_Check(#p_Name, Functions::p_Name && Functions::p_Name->Exists())
    COOP_CHECK(ZRagdollHandler_ApplyImpulseOnRagdoll);
    COOP_CHECK(ZEntityManager_NewEntity);
    COOP_CHECK(ZEntityManager_DeleteEntity);
    COOP_CHECK(ZEntityManager_GenerateDynamicObjectID);
    COOP_CHECK(ZActor_SetOutfit);
    COOP_CHECK(ZActor_ReviveActor);
    COOP_CHECK(ZActor_KillActor);
    COOP_CHECK(ZInputAction_Digital);
    COOP_CHECK(ZWorldInventory_RequestNewItem);
    COOP_CHECK(ZHM5BaseCharacter_ActivateRagdoll);
    COOP_CHECK(ZHM5BaseCharacter_DeactivateRagdoll);
    COOP_CHECK(ZDynamicObject_ToString);
    COOP_CHECK(GetCurrentCamera);
    COOP_CHECK(ZSpatialEntity_UpdateCachedWorldMat);
    COOP_CHECK(ZActorInventoryHandler_FinalizePendingItems);
#undef COOP_CHECK

    if (!Functions::ZWorldInventory_DestroyItem->Exists()) {
        const auto s_Found = CrashGuards::FindAll(c_DestroyItem);

        if (s_Found.size() == 1) {
            g_DestroyItem = reinterpret_cast<DestroyItemFn>(s_Found[0]);
            s_Own = "ZWorldInventory_DestroyItem";
        }
    }

    s_Check("ZWorldInventory_DestroyItem", g_DestroyItem || Functions::ZWorldInventory_DestroyItem->Exists());
    g_State = s_Missing.empty() ? "all " + std::to_string(s_Total) + " found" : "MISSING: " + s_Missing;

    if (!s_Own.empty())
        g_State += " (by the mod itself: " + s_Own + ")";
}

const std::string& EngineCalls::State() {
    return g_State;
}

bool EngineCalls::DestroyItem(const TEntityRef<IItemBase>& p_Item) {
    if (!Globals::WorldInventory)
        return false;

    if (Functions::ZWorldInventory_DestroyItem->Exists())
        Functions::ZWorldInventory_DestroyItem->Call(Globals::WorldInventory, p_Item);
    else if (g_DestroyItem)
        g_DestroyItem(Globals::WorldInventory, p_Item);
    else
        return false;

    return true;
}
