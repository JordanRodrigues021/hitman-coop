// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "Freelancer.h"

#include <cstdio>
#include <cstring>
#include <utility>

#include <Globals.h>
#include <Glacier/Reflection.h>
#include <Glacier/ZEvergreenCampaignManager.h>
#include <Glacier/ZTypeRegistry.h>

namespace {
constexpr const char* c_Names[coop::kFreelancerInputs] = {
    "m_rSeed", "m_rPlayerRank", "m_rGameFlowIndex", "m_rMinSafes", "m_rMaxSafes", "m_rMinStashes", "m_rMaxStashes", "m_rMinSuppliers", "m_rMaxSuppliers"
};

// Each is a TEntityRef<IValueIntGet>: the entity, then the pointer to its interface.
constexpr size_t c_Interface = 8;
constexpr size_t c_GetValue = 5; // the slot the generator itself calls

std::array<uint32_t, coop::kFreelancerInputs> g_At {};
std::string g_State = "not needed yet";
bool g_Looked = false;
bool g_Ready = false;

int32_t Answer(const void* p_Number) {
    int32_t s_Value;
    std::memcpy(&s_Value, static_cast<const uint8_t*>(p_Number) + sizeof(void*), sizeof(s_Value));
    return s_Value;
}

constexpr size_t c_Slots = 16;
const void* const* AnswerTable() {
    static const std::array<const void*, c_Slots> s_Table = [] {
        std::array<const void*, c_Slots> s_All {};
        s_All.fill(reinterpret_cast<const void*>(&Answer));
        return s_All;
    }();
    return s_Table.data();
}

void*& InterfaceAt(uint8_t* p_Base, size_t p_Input) {
    return *reinterpret_cast<void**>(p_Base + g_At[p_Input] + c_Interface);
}
}

bool Freelancer::Ready() {
    if (g_Looked)
        return g_Ready;

    if (!Globals::TypeRegistry || !*Globals::TypeRegistry)
        return false;

    g_Looked = true;
    const auto s_Found = (*Globals::TypeRegistry)->m_types.find("ZEvergreenCampaignManager");
    const IType* s_Type = s_Found != (*Globals::TypeRegistry)->m_types.end() && s_Found->second ? s_Found->second->GetTypeInfo() : nullptr;

    if (!s_Type || !s_Type->IsClass()) {
        g_State = "off: this game has no ZEvergreenCampaignManager type";
        return false;
    }

    const auto* s_Class = reinterpret_cast<const IClassType*>(s_Type);

    for (size_t i = 0; i < coop::kFreelancerInputs; ++i) {
        for (uint16_t p = 0; p < s_Class->m_nProperties; ++p) {
            const auto& s_Property = s_Class->m_pProperties[p];

            if (s_Property.m_pszPropertyName && std::strcmp(s_Property.m_pszPropertyName, c_Names[i]) == 0)
                g_At[i] = static_cast<uint32_t>(s_Property.m_propertyInfo.m_nExtraData);
        }

        if (g_At[i] < sizeof(void*) || g_At[i] + 16u > s_Type->m_nTypeSize || g_At[i] % sizeof(void*) != 0) {
            g_State = std::string("off: no ") + c_Names[i] + " where a number would be";
            return false;
        }
    }

    g_State = "on";
    return g_Ready = true;
}

const std::string& Freelancer::State() {
    return g_State;
}

bool Freelancer::Read(ZEvergreenCampaignManager* p_Manager, coop::FreelancerInputs& p_Out) {
    if (!p_Manager || !Ready())
        return false;

    auto* s_Base = reinterpret_cast<uint8_t*>(p_Manager);

    for (size_t i = 0; i < coop::kFreelancerInputs; ++i) {
        void* s_Number = InterfaceAt(s_Base, i);

        if (!s_Number)
            return false;

        const auto* s_Table = *static_cast<void***>(s_Number);
        p_Out.value[i] = reinterpret_cast<int32_t (*)(void*)>(s_Table[c_GetValue])(s_Number);
    }

    return true;
}

Freelancer::Borrowed::Borrowed(ZEvergreenCampaignManager* p_Manager, const coop::FreelancerInputs& p_Inputs) {
    if (!p_Manager || !Ready())
        return;

    m_Base = reinterpret_cast<uint8_t*>(p_Manager);

    for (size_t i = 0; i < coop::kFreelancerInputs; ++i) {
        m_Numbers[i] = { AnswerTable(), p_Inputs.value[i] };
        m_Own[i] = std::exchange(InterfaceAt(m_Base, i), &m_Numbers[i]);
    }
}

Freelancer::Borrowed::~Borrowed() {
    if (m_Base)
        for (size_t i = 0; i < coop::kFreelancerInputs; ++i)
            InterfaceAt(m_Base, i) = m_Own[i];
}

std::string Freelancer::Dump(ZEvergreenCampaignManager* p_Manager) {
    // The campaigns made: a TArray of 0x48 bytes each right after the last field (see OnGenerate).
    constexpr size_t c_Made = 0x1D8, c_Each = 0x48;
    const auto* s_Array = reinterpret_cast<const uint8_t*>(p_Manager) + c_Made;
    const uint8_t *s_Begin, *s_End;
    uint64_t s_Cap;
    std::memcpy(&s_Begin, s_Array, 8);
    std::memcpy(&s_End, s_Array + 8, 8);
    std::memcpy(&s_Cap, s_Array + 16, 8);
    std::string s_Out;
    char s_Text[64];

    if ((s_Cap >> 62) & 1) {
        s_Begin = s_Array;
        s_End = s_Array + (s_Cap & 0xFF) * c_Each;
    }

    for (const uint8_t* s_At = s_Begin; s_At && s_At + c_Each <= s_End && s_Out.size() < 6000; s_At += c_Each) {
        s_Out += "\n   campaign";

        for (size_t i = 0; i < c_Each; i += 4) {
            uint32_t s_Word;
            std::memcpy(&s_Word, s_At + i, 4);
            std::snprintf(s_Text, sizeof(s_Text), " %x", s_Word);
            s_Out += s_Text;
        }
    }

    return s_Out;
}
