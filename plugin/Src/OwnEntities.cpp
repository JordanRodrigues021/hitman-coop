// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "OwnEntities.h"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include <Functions.h>
#include <Globals.h>
#include <Glacier/SExternalReferences.h>
#include <Glacier/ZEntityManager.h>

#include "BlackBox.h"
#include "CrashGuards.h"

namespace {
struct Own {
    ZEntityRef entity;
    uintptr_t type = 0; // what it was made as: anything else at its place, and it is gone
};

std::vector<Own> g_Ours; // game thread only, as all of this
std::string g_Report;
bool g_Leave = false;

// ClearScene, where it calls the function that destroys the scene's entities (+0xB2051 in 3.300.1):
//   movzx edx, sil / mov rcx, rbx / call DestroyEntities / test sil, sil / jne / lea rcx, [rbx+0A8h]
constexpr const char* c_Pattern = "40 0F B6 D6 48 8B CB E8 ?? ?? ?? ?? 40 84 F6 0F 85 ?? ?? ?? ?? 48 8D 8B A8 00 00 00";
constexpr size_t c_CallAt = 7;

using DestroyFn = void (*)(void* p_Context, bool p_Fully);
DestroyFn g_Destroy = nullptr;
uintptr_t g_Call = 0;
int32_t g_Original = 0;

uintptr_t TypeAt(const void* p_Object) {
    __try {
        return *static_cast<const uintptr_t*>(p_Object);
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void DeleteAll() {
    const size_t s_Left = g_Ours.size();
    size_t s_Deleted = 0;

    // The last made first: what points at the stand-in before the stand-in.
    while (!g_Ours.empty()) {
        Own s_Own = g_Ours.back();
        g_Ours.pop_back();

        if (!s_Own.type || TypeAt(s_Own.entity.m_pObj) != s_Own.type)
            continue;

        OwnEntities::Delete(s_Own.entity);
        ++s_Deleted;
    }

    g_Report = std::to_string(s_Deleted) + " of the mod's " + std::to_string(s_Left) + " entities deleted with the mission's";
}

void OnDestroy(void* p_Context, bool p_Fully) {
    if (!g_Leave) {
        const BlackBox::Scope s_Section("deleting the mod's own entities");
        DeleteAll();
    }

    g_Destroy(p_Context, p_Fully);
}

bool WriteCall(int32_t p_Target) {
    DWORD s_Old = 0;
    void* s_At = reinterpret_cast<void*>(g_Call + 1);

    if (!VirtualProtect(s_At, 4, PAGE_EXECUTE_READWRITE, &s_Old))
        return false;

    std::memcpy(s_At, &p_Target, 4);
    VirtualProtect(s_At, 4, s_Old, &s_Old);
    FlushInstructionCache(GetCurrentProcess(), s_At, 4);
    return true;
}

// Memory a 32-bit call reaches from p_Near.
uint8_t* AllocateNear(uintptr_t p_Near) {
    SYSTEM_INFO s_Info;
    GetSystemInfo(&s_Info);
    const uintptr_t s_Step = s_Info.dwAllocationGranularity;

    for (uintptr_t s_Far = s_Step; s_Far < 0x70000000; s_Far += s_Step) {
        for (const uintptr_t s_At : { p_Near + s_Far, p_Near - s_Far }) {
            if (void* s_Memory = VirtualAlloc(reinterpret_cast<void*>(s_At / s_Step * s_Step), 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE))
                return static_cast<uint8_t*>(s_Memory);
        }
    }

    return nullptr;
}
} // namespace

bool OwnEntities::Install() {
    if (g_Call)
        return true;

    const auto s_Found = CrashGuards::FindAll(c_Pattern);

    if (s_Found.size() != 1)
        return false;

    const uintptr_t s_Call = s_Found[0] + c_CallAt;
    std::memcpy(&g_Original, reinterpret_cast<const void*>(s_Call + 1), 4);
    g_Destroy = reinterpret_cast<DestroyFn>(s_Call + 5 + g_Original);
    uint8_t* s_Stub = AllocateNear(s_Call);

    if (!s_Stub)
        return false;

    // jmp qword ptr [rip+0], and where to.
    const uint8_t s_Jump[6] = { 0xFF, 0x25, 0, 0, 0, 0 };
    const auto s_Target = reinterpret_cast<uint64_t>(&OnDestroy);
    std::memcpy(s_Stub, s_Jump, 6);
    std::memcpy(s_Stub + 6, &s_Target, 8);
    g_Call = s_Call;

    if (!WriteCall(static_cast<int32_t>(reinterpret_cast<uintptr_t>(s_Stub) - (s_Call + 5))))
        g_Call = 0;

    return g_Call != 0;
}

void OwnEntities::Uninstall() {
    if (g_Call && WriteCall(g_Original))
        g_Call = 0;
}

bool OwnEntities::Installed() {
    return g_Call != 0 && !g_Leave;
}

void OwnEntities::LeaveBehind(bool p_Leave) {
    g_Leave = p_Leave;
}

void OwnEntities::Add(const ZEntityRef& p_Entity) {
    if (p_Entity)
        g_Ours.push_back({ p_Entity, TypeAt(p_Entity.m_pObj) });
}

void OwnEntities::Delete(ZEntityRef& p_Entity) {
    if (p_Entity) {
        std::erase_if(g_Ours, [&](const Own& p_Own) { return p_Own.entity.m_pObj == p_Entity.m_pObj; });
        Functions::ZEntityManager_DeleteEntity->Call(Globals::EntityManager, p_Entity, {});
    }

    p_Entity = {};
}

std::string OwnEntities::TakeReport() {
    std::string s_Report;
    s_Report.swap(g_Report);
    return s_Report;
}
