// The states shown, by name (see UiPreview.cpp).
s_Scenes.push_back({ "play", [&] {} });
s_Scenes.push_back({ "play-nosteam", [&] { g_Steam = false; } });
s_Scenes.push_back({ "failed", [&] { m->m_Status.state = coop::SessionState::Failed; m->m_Status.message = "The connection to Diana was lost (nothing heard for 15 seconds)."; m->m_OverlayCanReconnect = true; } });
s_Scenes.push_back({ "hosting", [&] { m->m_Status.role = coop::SessionRole::Host; m->m_Status.state = coop::SessionState::Listening; m->m_RelayStatus = coop::RelayState { coop::RelayState::Phase::Ready, "K7P2QX", "", 20.0 }; } });
s_Scenes.push_back({ "connecting", [&] { m->m_Status.role = coop::SessionRole::Client; m->m_Status.state = coop::SessionState::Connecting; } });
s_Scenes.push_back({ "lobby", [&] { U::Connected(*m, false, coop::SessionRole::Client); m->m_Status.hostScene.scene = "assembly:/_pro/scenes/missions/paris/_scene_paris.entity"; } });
s_Scenes.push_back({ "together", [&] { U::Connected(*m, true); U::Tell(*m); } });
s_Scenes.push_back({ "chat", [&] { U::Connected(*m, true); m->m_Page = 1; U::Talk(*m); } });
s_Scenes.push_back({ "mission", [&] { U::Connected(*m, true); m->m_Page = 2; U::Tell(*m); } });
s_Scenes.push_back({ "settings", [&] { m->m_Page = 3; } });
s_Scenes.push_back({ "controls", [&] { m->m_Page = 4; } });
s_Scenes.push_back({ "about", [&] { m->m_Page = 5; } });
s_Scenes.push_back({ "hud", [&] { U::InGame(*m); U::Tell(*m); } });
s_Scenes.push_back({ "summary", [&] { U::InGame(*m); m->m_Summary.at = HitmanCoop::Now(); m->m_Summary.seconds = 1263; m->m_Summary.ours = m->m_OverlayOurs; m->m_Summary.theirs = m->m_Status.peerState; m->m_Summary.theirsKnown = true; m->m_Summary.partner = "Diana"; } });
s_Scenes.push_back({ "pause", [&] { U::InGame(*m); m->m_PausePreviewUntil = HitmanCoop::Now() + 60.0; } });
s_Scenes.push_back({ "whatsnew", [&] { m->m_ShowWindow = false; m->m_WhatsNew = "- Switches, machines and other things your partner uses now do everything in your game that they do in theirs.\n- The game no longer freezes for a second or two when your partner appears."; } });
s_Scenes.push_back({ "freelancer", [&] {
    U::Connected(*m, false);
    m->m_OverlayPlan = { coop::FreelancerSite::Safehouse, "Big Pharma", "Paris", "", {}, {} };
    m->m_OverlayTheirPlan = { coop::FreelancerSite::Safehouse, "Psy-Ops", "Marrakesh", "", {}, {} };
} });
s_Scenes.push_back({ "freelancer-mission", [&] {
    U::InGame(*m);
    m->m_OverlayTheirPlan = { coop::FreelancerSite::Mission, "Big Pharma", "Paris", "", { "a", "b" }, {} };
    m->m_Overlay.partnerPeople = { { { 0.5f, 14.f, 1.9f }, { 0.5f, 14.f, 0.f }, 14.f, false }, { { -3.f, 12.f, 1.9f }, { -3.f, 12.f, 0.f }, 12.f, true } };
} });
