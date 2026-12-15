#include "aura3ds/swkbd_helper.hpp"

#include <algorithm>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {

bool PromptNativeKeyboard(
    const char* hint,
    const char* initialText,
    size_t maxLen,
    std::string& outText) {

    outText.clear();
#ifdef __3DS__
    size_t capped = std::clamp<size_t>(maxLen, 1, 64);
    SwkbdState swkbd{};
    swkbdInit(&swkbd, SWKBD_TYPE_NORMAL, 2, static_cast<int>(capped));
    swkbdSetValidation(&swkbd, SWKBD_ANYTHING, 0, 0);
    if (hint) swkbdSetHintText(&swkbd, hint);
    if (initialText && initialText[0] != '\0') swkbdSetInitialText(&swkbd, initialText);

    std::vector<char> buf(capped * 4 + 4, '\0');
    SwkbdButton btn = swkbdInputText(&swkbd, buf.data(), buf.size());
    if (btn != SWKBD_BUTTON_RIGHT) {
        return false;
    }
    outText = buf.data();
    return true;
#else
    (void)hint;
    (void)initialText;
    (void)maxLen;
    return false;
#endif
}

}  // namespace aura3ds
