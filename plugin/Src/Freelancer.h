// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <array>
#include <cstdint>
#include <string>

#include <Hooks.h>

#include "coop/Freelancer.h"

// Freelancer ("Evergreen" in the engine). A campaign is made by ZEvergreenCampaignManager from a random
// seed and a handful of other numbers: the player's Freelancer rank, how far the mode's story is, how
// many safes, stashes and suppliers a territory may have, and the maps the player owns. The same seed
// alone therefore doesn't make the same campaign for two players. Here those numbers are read, and for
// a guest who asked for it the host's stand in for theirs while the campaign is made. The player's own
// rank, gear and Merces are not touched; the campaign made this way is the one they then play.
namespace Freelancer {
    // Where the numbers are, by the game's own type tables. False (and State() says why): left alone.
    bool Ready();
    const std::string& State();

    bool Read(ZEvergreenCampaignManager* p_Manager, coop::FreelancerInputs& p_Out);

    // While it lives, the manager reads p_Inputs.
    class Borrowed {
    public:
        Borrowed(ZEvergreenCampaignManager* p_Manager, const coop::FreelancerInputs& p_Inputs);
        ~Borrowed();
        Borrowed(const Borrowed&) = delete;
        Borrowed& operator=(const Borrowed&) = delete;

    private:
        // What the engine calls through its IValueIntGet pointer: any slot answers with the value.
        struct Number {
            const void* const* vtable;
            int32_t value;
        };

        uint8_t* m_Base = nullptr;
        std::array<Number, coop::kFreelancerInputs> m_Numbers {};
        std::array<void*, coop::kFreelancerInputs> m_Own {};
    };

    // For the test channel: what was made, raw.
    std::string Dump(ZEvergreenCampaignManager* p_Manager);
}
