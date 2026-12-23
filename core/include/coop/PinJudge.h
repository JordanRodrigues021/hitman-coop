// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <cstdint>
#include <unordered_map>

namespace coop {

// Which signals of a level's interactions are a player's doing (see plugin/Src/WorldScript.h). The
// script signals the same pins by itself, some every frame. Times in milliseconds.
class PinJudge {
public:
    enum class Verdict {
        Tell,    // a player's, as far as one can tell: held for c_Hold, told if it hasn't turned into a repeat
        Echo,    // the same press again
        Repeats, // the script's own state: what is held of it is to be dropped too
        Quiet,   // what the partner's press, just done here, set off by itself
    };

    static constexpr uint64_t c_Hold = 800;

    // PromptPositionIndex: which of an interaction's spots its on-screen prompt is drawn at. It
    // changes as 47 walks up to it, and was told to the partner as 47 using it.
    static constexpr bool OnlyThePrompt(uint32_t p_Pin) { return p_Pin == 0x8B08B746u; }

    // p_AtIt: our 47 stands right at it.
    Verdict Fired(uint64_t p_Key, uint64_t p_Now, bool p_AtIt) {
        Seen& s_Seen = m_Seen[p_Key];
        const uint64_t s_Gap = p_Now - s_Seen.last;
        const bool s_First = s_Seen.run == 0;

        // A switch flipped on and off isn't a repeat, and nothing stays one: it was marked for the
        // whole mission after two presses within 1.5 s, and never synced again.
        if (s_First || s_Gap > 1500) {
            if (s_Gap > 10000)
                s_Seen.repeats = false;

            s_Seen.run = 0;
            s_Seen.since = p_Now;
        }

        ++s_Seen.run;
        s_Seen.last = p_Now;
        const uint64_t s_Took = p_Now - s_Seen.since;

        // Faster than anyone can use something again and again.
        if ((s_Seen.run >= 3 && s_Took < (s_Seen.run - 1) * 400ull) || (s_Seen.run >= 5 && s_Took < (s_Seen.run - 1) * 700ull))
            s_Seen.repeats = true;

        if (s_Seen.repeats)
            return Verdict::Repeats;

        if (!s_First && s_Gap < 150)
            return Verdict::Echo;

        // The partner's press may fire it again in our script for a while; standing at it, it is
        // soon our own hand.
        if (p_Now < s_Seen.replayed + (p_AtIt ? 600 : 3000) && s_Seen.replayed != 0)
            return Verdict::Quiet;

        return Verdict::Tell;
    }

    void Replayed(uint64_t p_Key, uint64_t p_Now) { m_Seen[p_Key].replayed = p_Now; }

    // The engine sends a record along only when 47 himself uses an interaction: his doing however far
    // off it is (a remote, a camera, a phone). The pins without a record that come right after it are
    // of the same use. Anything else counts as his only when he stands at it.
    void UsedByHand(uint64_t p_Interaction, uint64_t p_Now) { m_Hand[p_Interaction] = p_Now; }

    bool ByHand(uint64_t p_Interaction, uint64_t p_Now) const {
        const auto s_It = m_Hand.find(p_Interaction);
        return s_It != m_Hand.end() && p_Now - s_It->second <= 100;
    }

    void Clear() {
        m_Seen.clear();
        m_Hand.clear();
    }

    uint32_t Run(uint64_t p_Key) const {
        const auto s_It = m_Seen.find(p_Key);
        return s_It == m_Seen.end() ? 0 : s_It->second.run;
    }

private:
    struct Seen {
        uint64_t last = 0;
        uint64_t since = 0;
        uint64_t replayed = 0;
        uint32_t run = 0;
        bool repeats = false;
    };
    std::unordered_map<uint64_t, Seen> m_Seen;
    std::unordered_map<uint64_t, uint64_t> m_Hand;
};

} // namespace coop
