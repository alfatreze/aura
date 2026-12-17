# SPDX-License-Identifier: Apache-2.0

ifneq ($(wildcard /opt/wonderful/thirdparty/blocksds/core),)
    export BLOCKSDS		?= /opt/wonderful/thirdparty/blocksds/core
    export BLOCKSDSEXT	?= /opt/wonderful/thirdparty/blocksds/external
else
    export BLOCKSDS		?= /opt/blocksds/core
    export BLOCKSDSEXT	?= /opt/blocksds/external
endif

export WONDERFUL_TOOLCHAIN	?= /opt/wonderful

NAME		:= AURA_TWL_BRIDGE
GAME_TITLE	:= Aura TWL Bridge
GAME_SUBTITLE	:= Headless nds-bootstrap Starter
GAME_AUTHOR	:= Abel Santos
GAME_ICON	:= $(BLOCKSDS)/sys/icon.gif

MAKE		:= make
RM		:= rm -rf
V		:= @
ROM		:= $(NAME).nds

.PHONY: all clean arm9 arm7

all: $(ROM)

clean:
	@echo "  CLEAN"
	$(V)$(MAKE) -f Makefile.arm9 clean --no-print-directory
	$(V)$(MAKE) -f Makefile.arm7 clean --no-print-directory
	$(V)$(RM) $(ROM) build

arm9:
	$(V)cd chainloader && shasum -a 256 -c SHA256SUMS
	$(V)+$(MAKE) -f Makefile.arm9 --no-print-directory

arm7:
	$(V)+$(MAKE) -f Makefile.arm7 --no-print-directory

$(ROM): arm9 arm7
	@echo "  NDSTOOL $@"
	$(V)$(BLOCKSDS)/tools/ndstool/ndstool -c $@ \
		-7 build/arm7.elf -9 build/arm9.elf -g HAUL 01 AURADS -uc 3 -u 00030004 \
		-b $(GAME_ICON) "$(GAME_TITLE);$(GAME_SUBTITLE);$(GAME_AUTHOR)"
	$(V)python3 chainloader/verify.py "$@"
