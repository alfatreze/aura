#include <nds.h>
#include <string.h>
#include "picoLoader7.h"

static volatile bool sPloadStart = false;
static const void* volatile sDldiBuf = NULL;

static void vblankHandler(void)
{
    inputGetAndSend();
}

static void ploadFifoHandler(u32 value32, void* userdata)
{
    (void)userdata;
    sDldiBuf = (const void*)(uintptr_t)value32;
    sPloadStart = true;
}

int main(void)
{
    readUserSettings();
    ledBlink(0);

    irqInit();
    fifoInit();

    touchInit();

    SetYtrigger(80);
    installSystemFIFO();

    irqSet(IRQ_VBLANK, vblankHandler);
    irqEnable(IRQ_VBLANK | IRQ_NETWORK);

    fifoSetValue32Handler(FIFO_CHANNEL_PLOAD, ploadFifoHandler, NULL);

    while (!sPloadStart)
    {
        swiWaitForVBlank();
    }

    REG_SOUNDCNT = 0;
    REG_IME = 0;
    irqDisable(0xFFFFFFFF);
    DMA0_CR = 0;
    DMA1_CR = 0;
    DMA2_CR = 0;
    DMA3_CR = 0;

    pload_header7_t* header7 = (pload_header7_t*)0x06000000;
    if (sDldiBuf != NULL)
    {
        // [A3]/[N2] Use declared DLDI size (1 << driverSize, clamped <= 32 KB).
        // With dldi_ds_arm7.specs, 0x037F8000..0x037FBFFF (16 KB) is reserved above ARM7 code.
        u8 sizeShift = ((const u8*)sDldiBuf)[0x0D];
        u32 dldiBytes = (sizeShift <= 15) ? (1u << sizeShift) : (32u * 1024u);
        if (dldiBytes < 1024u) dldiBytes = 1024u;
        if (dldiBytes <= 16u * 1024u)
        {
            memcpy((void*)0x037F8000, sDldiBuf, dldiBytes);
            header7->dldiDriver = (void*)0x037F8000;
        }
        else
        {
            header7->dldiDriver = (void*)sDldiBuf;
        }
    }
    else
    {
        header7->dldiDriver = NULL;
    }

    ((void (*)(void))header7->entryPoint)();
    return 0;
}
