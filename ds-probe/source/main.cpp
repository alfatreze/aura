// SPDX-License-Identifier: Apache-2.0
#include <fat.h>
#include "display.hpp"
int main() {
    // DSi SD and the DLDI volume can fail independently. Test both explicitly.
    const bool initialized = fatInitDefault();
    (void)initialized;
    return ShowStorageTest(false);
}
