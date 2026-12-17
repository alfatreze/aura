// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <nds.h>
#include <nds/arm9/dldi.h>
#include "inventory.hpp"

inline bool StopComparison(){
    scanKeys();
    return (keysHeld()&(KEY_B|KEY_START))!=0;
}

inline void ShowComparison(unsigned flags,const probe::Sample& first){
    consoleClear();
    std::printf("Comparing both cards\n\n");
    std::printf("Read only. Keep both inserted.\n");
    std::printf("B to cancel\n");
    auto r=probe::inventory::compare(flags,first,StopComparison);
    consoleClear();
    std::printf("Aura - Compare cards\n\n");
    if(r.changed)std::printf("Cannot confirm both cards.\nRun the test again.\n");
    else if(r.cancelled)std::printf("Comparison cancelled.\n");
    else if(r.noMemory)std::printf("Insufficient memory.\n");
    else {
        std::printf("/roms/nds + /nds, top level\n");
        std::printf("Pairs need identical DS headers\n");
        std::printf("SD %u    DSpico %u\n",r.sd,r.cart);
        if(r.limited) {
            std::printf("\nPartial scan. Read error or\n");
            std::printf("256 games / 2048 entries hit.\n");
            std::printf("No save comparison.\n");
        } else {
            std::printf("Unique pairs     %u\n",r.matches);
            std::printf("\nAdjacent main .sav files only\n");
            std::printf("Same bytes       %u\n",r.same);
            std::printf("Different        %u\n",r.different);
            std::printf("SD only          %u\n",r.sdOnly);
            std::printf("DSpico only      %u\n",r.cartOnly);
            std::printf("Neither          %u\n",r.neither);
            if(r.partial()){
                std::printf("\nPartial results - skipped\n");
                std::printf("Duplicates %u  Invalid %u\n",r.duplicates,r.skipped);
                std::printf("Unclear %u  Read errors %u\n",r.legacy,r.unreadable);
                std::printf("Over byte limit  %u\n",r.overBudget);
            }
            std::printf("\nGuest and extra slots excluded.\n");
        }
    }
    std::printf("No files written.\nSTART to exit.\n");
}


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
    if(canCompare(f))std::printf("A to compare games and saves\n");
    else std::printf("Compare needs TWL and DSpico.\n");
    std::printf("No files written.\nSTART to exit.");
    bool compared=false;
    for (;;) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown()&KEY_START) return 0;
        if(!compared && (keysDown()&KEY_A) && canCompare(f)){
            compared=true;
            ShowComparison(f,first);
        }
    }
}
