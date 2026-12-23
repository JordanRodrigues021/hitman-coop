// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "coop/Freelancer.h"
#include "coop/GameEvents.h"

#include <algorithm>
#include <cctype>

namespace coop {
namespace {
    std::string Lower(std::string p_Text) {
        for (char& c : p_Text)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

        return p_Text;
    }

    // Text for the partner to read. A key the game would look up in its own tables says nothing.
    std::string Readable(const std::string& p_Json, const char* p_Key) {
        std::string s_Text;

        if (!GameEvents::String(p_Json, p_Key, s_Text) || s_Text.rfind("$loc", 0) == 0 || s_Text.rfind("UI_", 0) == 0)
            return {};

        return GameEvents::PlainText(s_Text, FreelancerPlan::kMaxText);
    }

    std::string Person(const std::string& p_Json, const char* p_Key) {
        std::string s_Id;
        return GameEvents::String(p_Json, p_Key, s_Id) && IsRepositoryId(s_Id) ? Lower(s_Id) : std::string();
    }

    void Put(std::vector<std::string>& p_List, const std::string& p_Id) {
        if (!p_Id.empty() && p_List.size() < FreelancerPlan::kMaxPeople && std::find(p_List.begin(), p_List.end(), p_Id) == p_List.end())
            p_List.push_back(p_Id);
    }

    bool PeopleValid(const std::vector<std::string>& p_List) {
        return p_List.size() <= FreelancerPlan::kMaxPeople && std::all_of(p_List.begin(), p_List.end(), IsRepositoryId);
    }
}

bool IsRepositoryId(const std::string& p_Text) {
    if (p_Text.size() != 36)
        return false;

    for (size_t i = 0; i < p_Text.size(); ++i) {
        const bool s_Dash = i == 8 || i == 13 || i == 18 || i == 23;

        if (s_Dash ? p_Text[i] != '-' : !std::isxdigit(static_cast<unsigned char>(p_Text[i])))
            return false;
    }

    return true;
}

FreelancerSite FreelancerSiteOf(const std::string& p_Scene) {
    const std::string s_Scene = Lower(p_Scene);

    if (s_Scene.find("/scenes/missions/") == std::string::npos)
        return FreelancerSite::None;

    if (s_Scene.find("/missions/snug/") != std::string::npos)
        return FreelancerSite::Safehouse;

    const std::string s_File = s_Scene.substr(s_Scene.find_last_of('/') + 1);
    return s_File.find("_hot_") != std::string::npos ? FreelancerSite::Showdown : s_File.find("_mild_") != std::string::npos ? FreelancerSite::Mission :
        FreelancerSite::None;
}

bool FreelancerPlan::Valid() const {
    return static_cast<uint8_t>(site) < static_cast<uint8_t>(FreelancerSite::Count) && campaign.size() <= kMaxText && destination.size() <= kMaxText &&
        leader.size() <= kMaxText && PeopleValid(targets) && PeopleValid(suspects);
}

void FreelancerBook::Enter(const std::string& p_Scene) {
    m_Plan.site = FreelancerSiteOf(p_Scene);
    m_Plan.targets.clear();
    m_Plan.suspects.clear();
    m_Plan.leader.clear();
    m_Hidden.clear();

    // The safehouse says all of it again; another mission has nothing to do with it. On the way through
    // the menu it is kept.
    if (m_Plan.site == FreelancerSite::Safehouse || (m_Plan.site == FreelancerSite::None && Lower(p_Scene).find("/scenes/missions/") != std::string::npos))
        m_Plan.campaign.clear(), m_Plan.destination.clear();
}

bool FreelancerBook::Add(const std::string& p_Name, const std::string& p_Json) {
    if (!IsFreelancer(m_Plan.site))
        return false;

    const FreelancerPlan s_Before = m_Plan;

    if (p_Name == "CampaignName")
        m_Plan.campaign = Readable(p_Json, "Event_metricvalue");
    else if (p_Name == "TravelDestination")
        m_Plan.destination = Readable(p_Json, "Event_metricvalue");
    else if (p_Name == "NoCampaignActive")
        m_Plan.campaign.clear(), m_Plan.destination.clear();
    else if (p_Name == "AddSyndicateTarget")
        Put(m_Plan.targets, Person(p_Json, "repoID"));
    else if (p_Name == "SetupTarget")
        m_Hidden = Person(p_Json, "name_metricvalue");
    else if (p_Name == "SetTrialTargetGlow")
        Put(m_Plan.targets, m_Hidden);
    else if (p_Name == "Setup_TargetName")
        m_Plan.leader = Readable(p_Json, "Event_targetname");
    else if (p_Name == "AddSuspectGlow")
        Put(m_Plan.suspects, Person(p_Json, "Event_ContactID"));
    else if (p_Name == "RemoveSuspectGlow")
        std::erase(m_Plan.suspects, Person(p_Json, "Event_ContactID"));
    else if (p_Name == "Kill") {
        const std::string s_Dead = Person(p_Json, "RepositoryId");
        std::erase(m_Plan.targets, s_Dead);
        std::erase(m_Plan.suspects, s_Dead);
    }
    else
        return false;

    return !(m_Plan == s_Before);
}

} // namespace coop
