# SPDX-License-Identifier: Apache-2.0

export DEVKITPRO	?= /opt/devkitpro
export DEVKITARM	?= $(DEVKITPRO)/devkitARM

PORTLIBS	:= $(DEVKITPRO)/portlibs/3ds
CTRULIB		:= $(DEVKITPRO)/libctru
TOOLS_BIN	:= $(DEVKITPRO)/tools/bin
ARM_BIN		:= $(DEVKITARM)/bin

CXX			:= $(ARM_BIN)/arm-none-eabi-g++
SMDHTOOL	:= $(TOOLS_BIN)/smdhtool
_3DSXTOOL	:= $(TOOLS_BIN)/3dsxtool

TARGET			:= Aura
BUILD			:= build
APP_TITLE		:= Aura
APP_DESCRIPTION	:= Unified 3DS & DS Aura Launcher + CIA Installer
APP_AUTHOR		:= Abel Santos
ICON			:= assets/icon.png

ARCH		:= -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
INCLUDES	:= -Iinclude -I../aura-core/include -I$(PORTLIBS)/include -I$(CTRULIB)/include
CXXFLAGS	:= -g -Wall -Wextra -Werror -O2 -mword-relocations -ffunction-sections $(ARCH) $(INCLUDES) -D__3DS__ -fno-rtti -fno-exceptions -std=gnu++20
LDFLAGS		:= -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections -L$(PORTLIBS)/lib -L$(CTRULIB)/lib
LIBS		:= -lcitro2d -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lpng -lctru -lm

SRCS		:= $(wildcard source/*.cpp)
OBJS		:= $(patsubst source/%.cpp,$(BUILD)/%.o,$(SRCS))
DEPS		:= $(OBJS:.o=.d)

.PHONY: all clean

all: $(TARGET).3dsx

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/%.o: source/%.cpp | $(BUILD)
	@echo "  CXX.3DS $<"
	@$(CXX) -MMD -MP -MF $(BUILD)/$*.d $(CXXFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	@echo "  LD.3DS  $@"
	@$(CXX) $(LDFLAGS) $(OBJS) $(LIBS) -o $@

$(TARGET).smdh: $(ICON) Makefile
	@echo "  SMDH    $@"
	@$(SMDHTOOL) --create "$(APP_TITLE)" "$(APP_DESCRIPTION)" "$(APP_AUTHOR)" $(ICON) $@

$(TARGET).3dsx: $(TARGET).elf $(TARGET).smdh
	@echo "  3DSX    $@"
	@$(_3DSXTOOL) $(TARGET).elf $@ --smdh=$(TARGET).smdh

clean:
	@rm -rf $(BUILD) $(TARGET).elf $(TARGET).smdh $(TARGET).3dsx

-include $(DEPS)
