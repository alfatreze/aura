#include <nds.h>
static volatile bool startLoader = false;

static void vblankHandler(void)
{
    inputGetAndSend();
}

static void loaderFifoHandler(u32 value32, void* userdata)
{
    (void)userdata;
    if (value32 == 1) startLoader = true;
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

    fifoSetValue32Handler(FIFO_USER_01, loaderFifoHandler, NULL);

    while (!startLoader)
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

    // ARM9 copied the build-verified stage into bank C before issuing the FIFO
    // message. The first word is the ARM7 entrypoint in mapped VRAM.
    const u32 entry = *(volatile const u32*)0x06000000;
    if (entry == 0x06000414) ((void (*)(void))entry)();
    return 0;
}
