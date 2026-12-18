# SPDX-License-Identifier: Apache-2.0

export DEVKITPRO	?= /opt/devkitpro
export DEVKITARM	?= $(DEVKITPRO)/devkitARM

PORTLIBS	:= $(DEVKITPRO)/portlibs/3ds
CTRULIB		:= $(DEVKITPRO)/libctru
TOOLS_BIN	:= $(DEVKITPRO)/tools/bin
ARM_BIN		:= $(DEVKITARM)/bin
ECO_TOOLS	?= ../.toolchain
AURA_CORE_DIR ?= ../aura-core

CC			:= $(ARM_BIN)/arm-none-eabi-gcc
CXX			:= $(ARM_BIN)/arm-none-eabi-g++
SMDHTOOL	:= $(TOOLS_BIN)/smdhtool
_3DSXTOOL	:= $(TOOLS_BIN)/3dsxtool
MKROMFS		:= $(TOOLS_BIN)/mkromfs3ds
BANNERTOOL	:= $(ECO_TOOLS)/bannertool
MAKEROM		:= $(ECO_TOOLS)/makerom

TARGET			:= Aura
BUILD			:= build
ROMFS_BIN		:= $(BUILD)/romfs.bin
ROMFS_FILES		:= romfs/AuraUpdate.3dsx romfs/cacert.pem $(wildcard romfs/effects/*/effect.json)
APP_TITLE		:= Aura
# Keep preview versions separate from the monotonically increasing CIA title build.
AURA_VERSION    := 0.4.0-dev.5
AURA_TITLE_BUILD := 5
APP_DESCRIPTION := Aura $(AURA_VERSION) | 3DS and DS launcher
APP_AUTHOR		:= Abel Santos
ICON			:= assets/icon.png
BANNER_PNG		:= assets/banner.png
BANNER_WAV		:= assets/banner.wav
RSF				:= aura.rsf

ARCH		:= -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
INCLUDES	:= -Iinclude -I"$(AURA_CORE_DIR)/include" -I$(BUILD) -Ithird_party/quirc -I$(PORTLIBS)/include -I$(CTRULIB)/include
CFLAGS		:= -g -Wall -O2 -mword-relocations -ffunction-sections $(ARCH) $(INCLUDES) -D__3DS__
CXXFLAGS	:= $(CFLAGS) -Wextra -Werror -fno-rtti -fno-exceptions -std=gnu++20
LDFLAGS		:= -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections -L$(PORTLIBS)/lib -L$(CTRULIB)/lib
LIBS		:= -lcitro2d -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lpng -lctru -lm

CXX_SRCS	:= $(wildcard source/*.cpp)
QUIRC_SRCS	:= $(wildcard third_party/quirc/*.c)
OBJS		:= $(patsubst source/%.cpp,$(BUILD)/%.o,$(CXX_SRCS)) \
			   $(patsubst third_party/quirc/%.c,$(BUILD)/quirc_%.o,$(QUIRC_SRCS))
DEPS		:= $(OBJS:.o=.d)

.PHONY: all cia all-packages clean version-check

all: $(TARGET).3dsx

cia: $(TARGET).cia

all-packages: $(TARGET).3dsx $(TARGET).cia

$(BUILD):
	@mkdir -p $(BUILD)

# Refresh only when the source revision or dirty state changes.
$(BUILD)/version.hpp: version-check | $(BUILD)
	@rev=$$(git rev-parse --short=12 HEAD 2>/dev/null || echo unknown); \
	if ! git diff --quiet HEAD -- source include Makefile updater romfs twl-bridge/arm7 twl-bridge/arm9; then rev="$$rev-dirty"; fi; \
	printf '#define AURA_BUILD_REVISION "%s"\n' "$$rev" > "$@.tmp"; \
	printf '#define AURA_TITLE_BUILD %s\n' "$(AURA_TITLE_BUILD)" >> "$@.tmp"; \
	printf '#define AURA_RELEASE_VERSION "%s"\n' "$(AURA_VERSION)" >> "$@.tmp"; \
	if cmp -s "$@.tmp" "$@"; then rm -f "$@.tmp"; else mv -f "$@.tmp" "$@"; fi

$(BUILD)/main.o $(BUILD)/renderer.o: $(BUILD)/version.hpp

$(BUILD)/%.o: source/%.cpp | $(BUILD)
	@echo "  CXX.3DS $<"
	@$(CXX) -MMD -MP -MF $(BUILD)/$*.d $(CXXFLAGS) -c $< -o $@

$(BUILD)/quirc_%.o: third_party/quirc/%.c | $(BUILD)
	@echo "  CC.3DS  $<"
	@$(CC) -MMD -MP -MF $(BUILD)/quirc_$*.d $(CFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	@echo "  LD.3DS  $@"
	@$(CXX) $(LDFLAGS) $(OBJS) $(LIBS) -o $@

$(TARGET).smdh: $(ICON) Makefile
	@echo "  SMDH    $@"
	@$(SMDHTOOL) --create "$(APP_TITLE)" "$(APP_DESCRIPTION)" "$(APP_AUTHOR)" $(ICON) $@

$(TARGET).3dsx: $(TARGET).elf $(TARGET).smdh $(ROMFS_BIN)
	@echo "  3DSX    $@"
	@$(_3DSXTOOL) $(TARGET).elf $@ --smdh=$(TARGET).smdh --romfs=$(ROMFS_BIN)

$(ROMFS_BIN): $(ROMFS_FILES) | $(BUILD)
	@echo "  ROMFS   $@"
	@$(MKROMFS) romfs $@

$(BUILD)/banner.bin: $(BANNER_PNG) $(BANNER_WAV) | $(BUILD)
	@echo "  BANNER  $@"
	@$(BANNERTOOL) makebanner -i $(BANNER_PNG) -a $(BANNER_WAV) -o $@

$(TARGET).cia: $(TARGET).elf $(TARGET).smdh $(BUILD)/banner.bin $(ROMFS_FILES) $(RSF)
	@echo "  CIA     $@"
	@$(MAKEROM) -f cia -micro $(AURA_TITLE_BUILD) -o $@ -elf $(TARGET).elf -rsf $(RSF) -icon $(TARGET).smdh -banner $(BUILD)/banner.bin
	@python3 tests/check_title_build.py "$@" $(AURA_TITLE_BUILD)

clean:
	@rm -rf $(BUILD) romfs/AuraUpdate.3dsx Aura.aup $(TARGET).elf $(TARGET).smdh $(TARGET).3dsx $(TARGET).cia

-include $(DEPS)

$(BUILD)/devkey.hpp: updater/dev-public.pem updater/package.py | $(BUILD)
	@python3 updater/package.py --header $@

$(BUILD)/update.o: $(BUILD)/devkey.hpp

$(BUILD)/helper.o: updater/main.cpp | $(BUILD)
	@$(CXX) -MMD -MP -MF $(BUILD)/helper.d $(CXXFLAGS) -c $< -o $@

-include $(BUILD)/helper.d

romfs/AuraUpdate.3dsx: $(addprefix $(BUILD)/,helper.o update.o cia_installer.o title_scanner.o logger.o profile_store.o)
	@$(CXX) $(LDFLAGS) $^ $(LIBS) -o $(BUILD)/helper.elf
	@$(_3DSXTOOL) $(BUILD)/helper.elf $@

.PHONY: dev-update
dev-update: all-packages
	@test -n "$(AURA_DEV_KEY)" || { echo "Set AURA_DEV_KEY to the DEV signing key."; exit 1; }
	@python3 updater/package.py --version $(AURA_VERSION) --build $(AURA_TITLE_BUILD) --key "$(AURA_DEV_KEY)"
