// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#include "TestFramework.h"
#include "coop/Freelancer.h"
#include "coop/GameEvents.h"

using namespace coop;
using namespace coop::GameEvents;

// Shapes as the game sends them (3.280.0 traces), cut down to the fields read.
static const std::string c_Trespass = R"({"Timestamp":60.98,"Name":"Trespassing","Value":{"IsTrespassing":true,"RoomId":81}})";
static const std::string c_Arrest = R"({"Name":"AmbientChanged","Value":{"PreviousAmbientValue":5,"AmbientValue":7,"PreviousAmbient":"AlertedHigh","Ambient":"Arrest"}})";
static const std::string c_Challenge = R"({"Name":"ChallengeCompleted","_DONTSEND":true,"Value":{"ChallengeId":"3fb1","ChallengeName":"UI_CHALLENGES_GLOBAL_FRESH_DISGUISE_NAME"}})";

TEST(GameEvents_ReadFields) {
    std::string s;
    bool b = false;
    CHECK(Bool(c_Trespass, "IsTrespassing", b) && b);
    CHECK(String(c_Arrest, "Ambient", s) && s == "Arrest");
    CHECK(String(c_Arrest, "PreviousAmbient", s) && s == "AlertedHigh");
    CHECK(!String(c_Arrest, "AmbientValue", s)); // a number, not a string
    CHECK(!Bool(c_Arrest, "Missing", b));
    const std::string s_Escaped = "{\"A\":\"say \\\"hi\\\"\"}";
    CHECK(String(s_Escaped, "A", s) && s == "say \"hi\"");
    CHECK(!String(R"({"A":"never closed)", "A", s));
    const std::string s_Unicode = "{\"ActorName\":\"Andr\\u00e9 Beaul\\u00e9\"}";
    CHECK(String(s_Unicode, "ActorName", s) && PlainText(s) == "Andre Beaule");
    CHECK(PlainText("Andr\xC3\xA9 Beaul\xC3\xA9\x01!") == "Andre Beaule!");
    // Beyond U+07FF: three UTF-8 bytes (were dropped), and a lone surrogate half as U+FFFD.
    // (Backslashes escaped: MSVC turns \u in a raw string into the character itself.)
    CHECK(String("{\"A\":\"O\\u2019Brien\"}", "A", s) && s == "O\xE2\x80\x99" "Brien");
    CHECK(String("{\"A\":\"\\u7530\\u4E2D\"}", "A", s) && s == "\xE7\x94\xB0\xE4\xB8\xAD");
    CHECK(String("{\"A\":\"x\\ud83dy\"}", "A", s) && s == "x\xEF\xBF\xBD" "y");
}

TEST(GameEvents_AwarenessAndThreat) {
    CHECK(Awareness("Trespassing", c_Trespass) == "trespassing");
    CHECK(Awareness("Trespassing", R"({"Value":{"IsTrespassing":false}})").empty());
    CHECK(Awareness("AmbientChanged", c_Arrest) == "arrest");
    CHECK(ThreatOf("AmbientChanged", c_Arrest) == Threat_Arrest);
    CHECK(ThreatOf("AmbientChanged", R"({"Value":{"Ambient":"Ambient"}})") == Threat_Calm);
    CHECK(ThreatOf("AmbientChanged", R"({"Value":{"Ambient":"Weird"}})") == -1);
    CHECK(ThreatOf("Spotted", c_Arrest) == -1);
    CHECK(Awareness("Spotted", "{}") == "spotted");
    CHECK(Awareness("Kill", "{}").empty());
}

TEST(GameEvents_ChallengeTitles) {
    CHECK(ChallengeTitle("UI_CHALLENGES_GLOBAL_FRESH_DISGUISE_NAME") == "Fresh Disguise");
    CHECK(ChallengeTitle("UI_CHALLENGES_GLOBAL_NON_TARGET_KILL_NAME") == "Non Target Kill");
    CHECK(ChallengeTitle("UI_CHALLENGES_PARIS_SA_NAME") == "Paris SA");
    CHECK(ChallengeTitle("UI_CHALLENGES_GLOBAL_ON_THE_ROCKS_NAME") == "On The Rocks");
    CHECK(ChallengeTitle("") == "a challenge");
    CHECK(ChallengeTitle("___") == "a challenge");
}

TEST(GameEvents_TakedownsRoundTrip) {
    Takedown t;
    REQUIRE(ReadTakedown("Kill", R"({"Value":{"ActorName":"Viktor Novikov","IsTarget":true,"Accident":false,"IsHeadshot":true}})", t));
    CHECK(t.target && t.headshot && !t.accident && !t.knockout && t.name == "Viktor Novikov");
    CHECK(DescribeTakedown("Jordan", t) == "Jordan eliminated Viktor Novikov (target) with a headshot.");

    Takedown o;
    REQUIRE(DecodeTakedown(EncodeTakedown(t), o));
    CHECK(o.target && o.headshot && o.name == t.name);

    REQUIRE(ReadTakedown("Pacify", R"({"Value":{"ActorName":"John Doe","IsTarget":false}})", t));
    CHECK(DescribeTakedown("Sam", t) == "Sam knocked out someone.");
    REQUIRE(ReadTakedown("Kill", R"({"Value":{"IsTarget":true,"Accident":true}})", t));
    CHECK(DescribeTakedown("Sam", t) == "Sam eliminated a target, an accident.");

    CHECK(!ReadTakedown("Spotted", "{}", t));
    CHECK(!DecodeTakedown("no bar", o));
    CHECK(!DecodeTakedown("TQ|x", o));
    const std::string s_Noisy = std::string("|\x01\x02") + "Bob";
    CHECK(DecodeTakedown(s_Noisy, o) && o.name == "Bob" && !o.target);
}

TEST(GameEvents_TallyAndSilentAssassin) {
    Tally a, b;
    CHECK(SilentAssassinBroken(a.State(), b.State()).empty());

    CHECK(a.Add("Kill", R"({"Value":{"IsTarget":true}})"));
    CHECK(a.Add("Trespassing", c_Trespass));
    CHECK(!a.Add("Trespassing", c_Trespass)); // no change
    CHECK(a.Add("AmbientChanged", c_Arrest));
    CHECK(a.Add("ChallengeCompleted", c_Challenge));
    CHECK(a.State().stats.kills == 1 && a.State().stats.targets == 1 && a.State().stats.nonTargetKills == 0);
    CHECK((a.State().flags & PlayerFlag_Trespassing) && a.State().threat == Threat_Arrest && a.State().stats.challenges == 1);
    CHECK(SilentAssassinBroken(a.State(), b.State()).empty()); // a target kill keeps it

    // The same body found by three NPCs is one body.
    const std::string s_Found = R"({"Name":"BodyFound","Value":{"DeadBody":{"RepositoryId":"f750"}}})";
    CHECK(b.Add("BodyFound", s_Found));
    CHECK(!b.Add("BodyFound", s_Found));
    CHECK(b.State().stats.bodiesFound == 1);
    CHECK(SilentAssassinBroken(a.State(), b.State()) == "a body was found");

    // Caught on camera, then the footage erased.
    Tally c;
    c.Add("SecuritySystemRecorder", R"({"Value":{"event":"spotted"}})");
    CHECK(SilentAssassinBroken(c.State(), a.State()).find("camera") != std::string::npos);
    c.Add("SecuritySystemRecorder", R"({"Value":{"event":"erased"}})");
    CHECK(SilentAssassinBroken(c.State(), a.State()).empty());

    c.Add("Kill", R"({"Value":{"IsTarget":false}})");
    CHECK(SilentAssassinBroken(a.State(), c.State()) == "a non-target was killed");
    c.Reset();
    CHECK(c.State() == MsgPlayerState {});
}

// ---- Freelancer -----------------------------------------------------------------------------------

// The scenes as the game's own contracts name them.
TEST(Freelancer_EachSceneIsWhatItIs) {
    CHECK(FreelancerSiteOf("assembly:/_pro/scenes/missions/snug/scene_vanilla.entity") == FreelancerSite::Safehouse);
    CHECK(FreelancerSiteOf("assembly:/_pro/scenes/missions/paris/scene_peacock_hot_craps.entity") == FreelancerSite::Showdown);
    CHECK(FreelancerSiteOf("assembly:/_PRO/Scenes/Missions/CoastalTown/scene_costaltown_mild_bingo.entity") == FreelancerSite::Mission);
    CHECK(FreelancerSiteOf("assembly:/_pro/scenes/missions/greedy/mission_raccoon/scene_raccoon_mild_blackjack.entity") == FreelancerSite::Mission);
    CHECK(FreelancerSiteOf("assembly:/_pro/scenes/missions/paris/_scene_paris.entity") == FreelancerSite::None);
    CHECK(FreelancerSiteOf("assembly:/_pro/scenes/missions/caged/mission_falcon/scene_falcon_sniper.entity") == FreelancerSite::None);
    CHECK(FreelancerSiteOf("assembly:/_PRO/Scenes/Frontend/MainMenu.entity") == FreelancerSite::None);
    CHECK(FreelancerSiteOf("") == FreelancerSite::None);
}

namespace {
    const std::string c_Safehouse = "assembly:/_pro/scenes/missions/snug/scene_vanilla.entity";
    const std::string c_Mild = "assembly:/_pro/scenes/missions/paris/scene_peacock_mild_craps.entity";
    const std::string c_Hot = "assembly:/_pro/scenes/missions/paris/scene_peacock_hot_craps.entity";
    const std::string c_IdA = "0A1B2C3D-0000-4000-8000-0123456789AB", c_IdALow = "0a1b2c3d-0000-4000-8000-0123456789ab";
    const std::string c_IdB = "ffffffff-0000-4000-8000-0123456789ab";

    std::string Event(const std::string& p_Name, const std::string& p_Key, const std::string& p_Value) {
        return "{\"Name\":\"" + p_Name + "\",\"Value\":{\"" + p_Key + "\":\"" + p_Value + "\"}}";
    }

    bool Add(FreelancerBook& p_Book, const std::string& p_Name, const std::string& p_Key, const std::string& p_Value) {
        return p_Book.Add(p_Name, Event(p_Name, p_Key, p_Value));
    }
}

TEST(Freelancer_ThePlanFollowsTheGamesEvents) {
    FreelancerBook b;
    CHECK(!Add(b, "CampaignName", "Event_metricvalue", "Big Pharma")); // not in Freelancer at all
    b.Enter(c_Safehouse);
    CHECK(Add(b, "CampaignName", "Event_metricvalue", "Big Pharma"));
    CHECK(!Add(b, "CampaignName", "Event_metricvalue", "Big Pharma")); // nothing new
    CHECK(Add(b, "TravelDestination", "Event_metricvalue", "Paris"));
    CHECK(b.Plan().campaign == "Big Pharma" && b.Plan().destination == "Paris");

    // Through the menu and into the mission: still the same campaign.
    b.Enter("assembly:/_PRO/Scenes/Frontend/MainMenu.entity");
    b.Enter(c_Mild);
    CHECK(b.Plan().campaign == "Big Pharma" && b.Plan().site == FreelancerSite::Mission);
    CHECK(Add(b, "AddSyndicateTarget", "repoID", c_IdA));
    CHECK(Add(b, "AddSyndicateTarget", "repoID", c_IdB));
    CHECK(!Add(b, "AddSyndicateTarget", "repoID", c_IdA));
    CHECK(!Add(b, "AddSyndicateTarget", "repoID", "not an id"));
    REQUIRE(b.Plan().targets.size() == 2);
    CHECK(Add(b, "Kill", "RepositoryId", c_IdA));
    REQUIRE(b.Plan().targets.size() == 1);
    CHECK(b.Plan().targets[0] == c_IdB);

    // A story mission has nothing to do with it.
    b.Enter("assembly:/_pro/scenes/missions/paris/_scene_paris.entity");
    CHECK(b.Plan() == FreelancerPlan {});
}

// The partner mustn't be told who the leader is before the game itself says so.
TEST(Freelancer_AShowdownsLeaderStaysHiddenUntilFound) {
    FreelancerBook b;
    b.Enter(c_Hot);
    CHECK(!Add(b, "SetupTarget", "name_metricvalue", c_IdA));
    CHECK(b.Plan().targets.empty());
    CHECK(Add(b, "Setup_TargetName", "Event_targetname", "The Leader"));
    CHECK(Add(b, "AddSuspectGlow", "Event_ContactID", c_IdA));
    CHECK(Add(b, "AddSuspectGlow", "Event_ContactID", c_IdB));
    CHECK(Add(b, "RemoveSuspectGlow", "Event_ContactID", c_IdB));
    REQUIRE(b.Plan().suspects.size() == 1);
    CHECK(b.Add("SetTrialTargetGlow", "{\"Name\":\"SetTrialTargetGlow\"}"));
    REQUIRE(b.Plan().targets.size() == 1);
    CHECK(b.Plan().targets[0] == c_IdALow);
}

// A key for the game's own text tables, or more people than there can be.
TEST(Freelancer_ThePlanStaysReadableAndSmall) {
    FreelancerBook b;
    b.Enter(c_Safehouse);
    CHECK(!Add(b, "CampaignName", "Event_metricvalue", "$loc UI_EVERGREEN_SYNDICATE"));
    CHECK(!Add(b, "TravelDestination", "Event_metricvalue", "UI_SOMETHING"));
    b.Enter(c_Mild);

    for (int i = 0; i < 100; ++i) {
        char s_Id[40];
        std::snprintf(s_Id, sizeof(s_Id), "%08x-0000-4000-8000-0123456789ab", i);
        Add(b, "AddSyndicateTarget", "repoID", s_Id);
    }

    CHECK(b.Plan().targets.size() == FreelancerPlan::kMaxPeople);
    CHECK(b.Plan().Valid());
}
