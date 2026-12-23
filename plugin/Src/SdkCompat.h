// HITMAN Co-op by Jordan Rodrigues. Official: https://github.com/JordanRodrigues021/hitman-coop
// Copyright (C) 2026 Jordan Rodrigues. GPL-3.0 with additional terms, see LICENSE: keep this notice and
// the author credit, and don't publish a changed copy as your own work or under the HITMAN Co-op name.

#pragma once

// The few names that differ between the SDK the mod is built against normally (ZHMModSDK 4.2.1,
// game 3.290.1) and the one the separate legacy build uses (4.0.0-rc.1, game 3.240.x), so the
// code using them reads the same in both builds.

#include <Glacier/ZScene.h>
#include <Glacier/ZLevelManager.h>

using CoopGameState = ZLevelManager::EGameState;
using CoopSceneParams = SSceneInitParameters;
inline const ZString& SceneResourceOf(const CoopSceneParams& p) { return p.m_SceneResource; }
inline const ZString& SceneCodeNameOf(const CoopSceneParams& p) { return p.m_CodeNameHint; }
inline const TArray<ZString>& SceneBricksOf(const CoopSceneParams& p) { return p.m_aAdditionalBrickResources; }
