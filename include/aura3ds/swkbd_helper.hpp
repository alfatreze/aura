#pragma once

#include <cstddef>
#include <string>

namespace aura3ds {

/// @brief Opens native 3DS software keyboard (Unicode/Japanese/symbols out of the box).
bool PromptNativeKeyboard(
    const char* hint,
    const char* initialText,
    size_t maxLen,
    std::string& outText);

}  // namespace aura3ds
