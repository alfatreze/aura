#pragma once

#include "aura/profiles.hpp"
#include "aura3ds/types.hpp"

#include <string>

namespace aura3ds {

/// @brief Probes Luma3DS Rosalina `hb:ldr` service availability for direct .3dsx launching.
bool DetectLumaHbldr();

/// @brief Prepares aptSetChainloader / hb:ldr / isolated /_aura/nds-bootstrap.ini launch.
/// @return true if the OS launch transition was armed and the main loop should exit cleanly.
bool PrepareLaunchTitle(const TitleEntry& entry, const aura::UserProfile& activeProfile, std::string& outError);

inline bool PrepareLaunchTitle(const TitleEntry& entry, std::string& outError) {
    return PrepareLaunchTitle(entry, aura::DefaultOwnerProfile(), outError);
}

/// @brief Executes final APT chainloader jump if an NTR/3DS launch is queued (call after gfxExit).
bool ExecuteArmedLaunch();

}  // namespace aura3ds
