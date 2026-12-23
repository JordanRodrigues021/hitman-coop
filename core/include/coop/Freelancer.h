// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace coop {

// The numbers a Freelancer campaign is made from, in this order.
enum class FreelancerInput : size_t { Seed, PlayerRank, GameFlow, MinSafes, MaxSafes, MinStashes, MaxStashes, MinSuppliers, MaxSuppliers, Count };
inline constexpr size_t kFreelancerInputs = static_cast<size_t>(FreelancerInput::Count);

struct FreelancerInputs {
    std::array<int32_t, kFreelancerInputs> value {};

    int32_t Seed() const { return value[0]; }
    bool operator==(const FreelancerInputs& p_Other) const { return value == p_Other.value; }

    // The game draws a number between each smallest and largest: a range the wrong way round would
    // have it divide by zero. Nothing outside this is sent, and nothing outside it is believed.
    bool Valid() const;
};

// What a scene is to Freelancer. Every place has two scenes of its own for it, "mild" for the usual
// missions and "hot" for the showdowns ("scene_peacock_hot_craps.entity"): two players at the same place
// can be in different ones.
enum class FreelancerSite : uint8_t { None, Safehouse, Mission, Showdown, Count };
FreelancerSite FreelancerSiteOf(const std::string& p_Scene);
inline bool IsFreelancer(FreelancerSite p_Site) { return p_Site != FreelancerSite::None; }

// Where a player stands in their own Freelancer campaign, as their game tells it: for the partner to
// see where they are headed, and whom they are after. Nothing here changes anybody's campaign.
struct FreelancerPlan {
    static constexpr size_t kMaxPeople = 24, kMaxText = 64;

    FreelancerSite site = FreelancerSite::None;
    std::string campaign;               // the syndicate, in the player's language
    std::string destination;            // where they are about to travel, in the player's language
    std::string leader;                 // the showdown's leader, once named
    std::vector<std::string> targets;   // still alive, by repository id (small letters)
    std::vector<std::string> suspects;

    bool operator==(const FreelancerPlan& p_Other) const = default;
    bool Valid() const;
};

// Keeps the plan from the game's own events.
class FreelancerBook {
public:
    // The game loads this scene.
    void Enter(const std::string& p_Scene);
    // True if the event changed the plan.
    bool Add(const std::string& p_Name, const std::string& p_Json);
    const FreelancerPlan& Plan() const { return m_Plan; }

private:
    FreelancerPlan m_Plan;
    // The showdown's leader: the game doesn't show who it is until they are found, and neither do we.
    std::string m_Hidden;
};

// "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx".
bool IsRepositoryId(const std::string& p_Text);

} // namespace coop
