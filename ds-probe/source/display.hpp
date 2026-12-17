// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nds.h>
#include <nds/arm9/dldi.h>
#include "probe.hpp"

inline int ShowStorageTest(bool bridge) {
    using namespace probe;
    consoleDemoInit();
    std::printf("Aura - Read-only storage test\n\n");
    std::printf("Start: %s\n",bridge?"Console bridge":"Standalone .nds");
    const bool twl=isDSiMode();
    unsigned base=(bridge?1u:0u)|(twl?2u:0u);
    if (io_dldi_data && (io_dldi_data->ioInterface.features & FEATURE_SLOT_NDS) &&
        (io_dldi_data->ioInterface.features & FEATURE_MEDIUM_CANREAD)) {
        base |= SlotDriver;
        if (!std::memcmp(&io_dldi_data->ioInterface.ioType,"PICO",4)) base |= Pico;
    }
    std::printf("Mode: %s\n",twl?"DSi / TWL":"DS / NTR");
    std::printf("Slot-1 driver: %s\n",base & Pico?"DSpico":base & SlotDriver?"Other":"Missing");
    std::printf("\nChecking boot files twice...\n");
    const auto first=sample(twl);
    for (int i=0;i<20;++i) swiWaitForVBlank();
    const unsigned f=evaluate(base,first,sample(twl));
    std::printf("Console SD: %s\n",f&SdFirmware?"FIRM read":f&SdRoot?"Root only":"Unavailable");
    std::printf("Flashcart: %s\n",f&CartFile?"Loader read":f&FatRoot?"Root only":"Unavailable");
    std::printf("Dual read: %s\n\n",f&Distinct?"Verified":"Unconfirmed");
    std::printf("Lens test code\n\n  D1-%03X-%02X\n\n",f, unsigned(checksum(f)));
    std::printf("No files written.\nSTART to exit.");
    for (;;) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown()&KEY_START) return 0;
    }
}
