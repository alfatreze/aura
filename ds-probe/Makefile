ifneq ($(wildcard /opt/wonderful/thirdparty/blocksds/core),)
    export BLOCKSDS ?= /opt/wonderful/thirdparty/blocksds/core
else
    export BLOCKSDS ?= /opt/blocksds/core
endif
AURA_CORE_DIR ?= ../../aura-core
INCLUDEDIRS := $(AURA_CORE_DIR)/include
NAME := AuraProbe
GAME_TITLE := Aura storage test
GAME_SUBTITLE := Read-only DS and DSi check
GAME_AUTHOR := Aura
ARM7ELF := $(BLOCKSDS)/sys/arm7/main_core/arm7_minimal.elf
include $(BLOCKSDS)/sys/default_makefiles/rom_arm9/Makefile
