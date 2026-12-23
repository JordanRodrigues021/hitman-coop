// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "RagdollMover.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include <Functions.h>
#include <Glacier/ZMath.h>
#include <Glacier/ZPhysics.h>

namespace {
// From ApplyImpulseOnRagdoll in 3.300.0 (HITMAN3.exe+0xE29CC0):
//   holder  = *(handler + 0xA8)            null: no ragdoll
//   on      = *(uint8*)(holder + 0x30)     0: not simulated
//   ragdoll = *(holder + 0x68)
//   bodies  = TArray<IPhysicsObject*> at ragdoll + 8
//   body->vtable[80](position, impulse)
constexpr size_t c_Holder = 0xA8;
constexpr size_t c_On = 0x30;
constexpr size_t c_Ragdoll = 0x68;
constexpr size_t c_Bodies = 0x08;
constexpr int c_MaxBodies = 64;

// The SDK keeps a function's address to itself; a class derived from its wrapper may read it.
template <class T>
struct AddressOf : T {
    static const void* Get(const T& p_Function) { return p_Function.*(&AddressOf::m_Address); }
};

struct CodeMark {
    const char* what;
    uint8_t bytes[7];
    size_t size;
};

constexpr CodeMark c_Marks[] = {
    { "the ragdoll holder", { 0x49, 0x8B, 0x82, 0xA8, 0x00, 0x00, 0x00 }, 7 }, // mov rax, [r10+0A8h]
    { "the simulated flag", { 0x80, 0x78, 0x30, 0x00 }, 4 },                   // cmp byte ptr [rax+30h], 0
    { "the ragdoll", { 0x48, 0x8B, 0x58, 0x68 }, 4 },                          // mov rbx, [rax+68h]
    { "the body list", { 0x48, 0x8D, 0x4B, 0x08 }, 4 },                        // lea rcx, [rbx+8]
    { "the body list's size", { 0x48, 0x8B, 0x53, 0x18 }, 4 },                 // mov rdx, [rbx+18h]
    { "the push itself", { 0xFF, 0x90, 0x80, 0x02, 0x00, 0x00 }, 6 },          // call [rax+280h]
};

bool g_On = false;
bool g_VtableChecked = false;
bool g_VtableGood = false;
std::string g_State = "not checked yet";

bool Contains(const uint8_t* p_Code, size_t p_Size, const uint8_t* p_Bytes, size_t p_Count) {
    for (size_t i = 0; i + p_Count <= p_Size; ++i)
        if (std::memcmp(p_Code + i, p_Bytes, p_Count) == 0)
            return true;

    return false;
}

// Reads that may touch memory the engine has let go of: a bad pointer gives nothing, not a crash.
int FindMark(const uint8_t* p_Code, size_t p_Size, const CodeMark& p_Mark) {
    __try {
        return Contains(p_Code, p_Size, p_Mark.bytes, p_Mark.size) ? 1 : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

int ReadBodies(ZRagdollHandler* p_Handler, IPhysicsObject** p_Out) {
    __try {
        const auto* s_Holder = *reinterpret_cast<const uint8_t* const*>(reinterpret_cast<const uint8_t*>(p_Handler) + c_Holder);

        if (!s_Holder || !s_Holder[c_On])
            return 0;

        const auto* s_Ragdoll = *reinterpret_cast<const uint8_t* const*>(s_Holder + c_Ragdoll);

        if (!s_Ragdoll)
            return 0;

        // The engine's TArray: begin, end, capacity; or, with bit 62 of the capacity set, the
        // elements in place of begin and end and their number in the capacity's low byte.
        const auto* s_Array = reinterpret_cast<const uint64_t*>(s_Ragdoll + c_Bodies);
        const bool s_Inline = (s_Array[2] >> 62) & 1;
        const auto* s_Items = s_Inline ? s_Array : reinterpret_cast<const uint64_t*>(s_Array[0]);
        const int64_t s_Count = s_Inline ? static_cast<int64_t>(s_Array[2] & 0xFF)
                                         : (static_cast<int64_t>(s_Array[1]) - static_cast<int64_t>(s_Array[0])) / 8;

        if (!s_Items || s_Count <= 0 || s_Count > c_MaxBodies || (s_Inline && s_Count > 2))
            return 0;

        int s_Found = 0;

        for (int64_t i = 0; i < s_Count; ++i)
            if (auto* s_Body = reinterpret_cast<IPhysicsObject*>(s_Items[i]))
                p_Out[s_Found++] = s_Body;

        return s_Found;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// SetTransform (slot 7) ends in slot 8, which must be the one that calls PhysX's setGlobalPose
// (PxRigidActor's slot 21, +0A8h) between a lock and an unlock of the physics scene.
bool VtableLooksRight(IPhysicsObject* p_Body) {
    __try {
        const auto* const* s_Table = *reinterpret_cast<const uint8_t* const* const*>(p_Body);
        static constexpr uint8_t c_CallSlot8[] = { 0xFF, 0x50, 0x40 };
        static constexpr uint8_t c_SetGlobalPose[] = { 0xFF, 0x90, 0xA8, 0x00, 0x00, 0x00 };
        static constexpr uint8_t c_Lock[] = { 0xFF, 0x90, 0x30, 0x03, 0x00, 0x00 };
        return Contains(s_Table[7], 0x170, c_CallSlot8, sizeof(c_CallSlot8)) &&
            Contains(s_Table[8], 0xD0, c_SetGlobalPose, sizeof(c_SetGlobalPose)) &&
            Contains(s_Table[8], 0xD0, c_Lock, sizeof(c_Lock));
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ShiftBodies(IPhysicsObject* const* p_Bodies, int p_Count, float p_X, float p_Y, float p_Z) {
    __try {
        for (int i = 0; i < p_Count; ++i) {
            SMatrix s_Matrix = p_Bodies[i]->GetTransform();
            s_Matrix.Trans.x += p_X;
            s_Matrix.Trans.y += p_Y;
            s_Matrix.Trans.z += p_Z;

            if (!std::isfinite(s_Matrix.Trans.x) || !std::isfinite(s_Matrix.Trans.y) || !std::isfinite(s_Matrix.Trans.z))
                return false;

            p_Bodies[i]->SetTransform(s_Matrix);
        }

        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
}

void RagdollMover::Install() {
    g_On = false;
    g_VtableChecked = false;

    auto* s_Function = Functions::ZRagdollHandler_ApplyImpulseOnRagdoll;

    if (!s_Function || !s_Function->Exists()) {
        g_State = "off: the game's ragdoll push wasn't found";
        return;
    }

    const auto* s_Code = static_cast<const uint8_t*>(AddressOf<std::remove_pointer_t<decltype(s_Function)>>::Get(*s_Function));

    for (const auto& s_Mark : c_Marks) {
        if (FindMark(s_Code, 0x140, s_Mark) != 1) {
            g_State = std::string("off: this game build keeps ") + s_Mark.what + " somewhere else";
            return;
        }
    }

    g_On = true;
    g_State = "on";
}

bool RagdollMover::Available() {
    return g_On;
}

const std::string& RagdollMover::State() {
    return g_State;
}

int RagdollMover::BodyCount(ZRagdollHandler* p_Ragdoll) {
    IPhysicsObject* s_Bodies[c_MaxBodies];
    return g_On && p_Ragdoll ? std::max(0, ReadBodies(p_Ragdoll, s_Bodies)) : 0;
}

bool RagdollMover::Shift(ZRagdollHandler* p_Ragdoll, const coop::Vec3& p_Delta) {
    if (!g_On || !p_Ragdoll)
        return false;

    IPhysicsObject* s_Bodies[c_MaxBodies];
    const int s_Count = ReadBodies(p_Ragdoll, s_Bodies);

    if (s_Count <= 0)
        return false;

    if (!g_VtableChecked) {
        g_VtableChecked = true;
        g_VtableGood = VtableLooksRight(s_Bodies[0]);

        if (!g_VtableGood) {
            g_On = false;
            g_State = "off: the game's physics object isn't laid out as expected";
            return false;
        }
    }

    return ShiftBodies(s_Bodies, s_Count, p_Delta.x, p_Delta.y, p_Delta.z);
}
