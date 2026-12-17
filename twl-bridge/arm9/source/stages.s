// SPDX-License-Identifier: Apache-2.0
// Unmodified bytes of the Aura console-only variant. See chainloader/NOTICES.txt.
.section .rodata.aura_stages, "a", %progbits
.balign 32
.global aura_sd7, aura_sd7_end, aura_sd9, aura_sd9_end
aura_sd7:
.incbin "chainloader/images/aura_sd7.bin"
aura_sd7_end:
.balign 32
aura_sd9:
.incbin "chainloader/images/aura_sd9.bin"
aura_sd9_end:
.balign 32
