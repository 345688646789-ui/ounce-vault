#---------------------------------------------------------------------------------
# OunceVault v2.0.0-b1 (Stage 2B)
# USB OpenMTP (>4 GB BigFile) + NAND .nup -> HOME (System Memory) + NAND .nro + Forwarders + Files
# Includes SeedSwap v1.13.0 engine (GPL-2.0-only, see seedswap_engine/LICENSE-SeedSwap-GPLv2)
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
export DEVKITPRO := /opt/devkitpro
endif

PREFIX := $(DEVKITPRO)/devkitA64/bin/aarch64-none-elf-
include $(DEVKITPRO)/libounce/switch2_cpu.mk

TARGET      := OunceVault_v2b
BUILD       := build
DEPS_DIR    := /workspace/ounce-vault/reference/build-audit/deps

APP_TITLE   := OunceVault
APP_AUTHOR  := Port made by CATLANTERN with Grok Bot
APP_VERSION := 2.0.0-b4

ARCH        := $(SWITCH2_CPU) -mtp=soft -fPIE
COMMON_INC  := -Iinclude -Ivendor -Iseedswap_engine/source -Iseedswap_engine/source/compat \
               -Ithird_party/libhaze/include -I$(DEPS_DIR)/include \
               -I$(DEVKITPRO)/portlibs/switch2/include -I$(DEVKITPRO)/libounce/include \
               -I$(DEVKITPRO)/portlibs/switch/include

DEFINES     := -D__SWITCH__ -D__SWITCH2__ -DADD_TO_HOME=1 -DEDITION_HOSTS=0 -DSEEDSWAP_VERSION=\"1.13.0\"

CFLAGS      := -g -Wall -Wextra -Wno-format-truncation -Wno-unused-parameter -O2 -std=gnu11 \
               -ffunction-sections -fdata-sections $(ARCH) $(DEFINES) $(COMMON_INC)
CXXFLAGS    := -g -Wall -Wextra -Wno-format-truncation -Wno-unused-parameter -O2 -std=gnu++20 \
               -fno-rtti -fno-exceptions -ffunction-sections -fdata-sections $(ARCH) $(DEFINES) $(COMMON_INC)
ASFLAGS     := -g $(ARCH) -Iseedswap_engine
LDFLAGS     := -specs=$(DEVKITPRO)/libounce/switch.specs -g $(ARCH) -Wl,--gc-sections -Wl,-Map,$(BUILD)/$(TARGET).map
LIBS        := -Lthird_party/libhaze/build_sw2 -L$(DEPS_DIR)/lib \
               -L$(DEVKITPRO)/portlibs/switch2/lib -L$(DEVKITPRO)/libounce/lib -L$(DEVKITPRO)/portlibs/switch/lib \
               -lhaze -lzstd -lz -ljson-c -lounce -lm

OV_CFILES      := $(wildcard source/*.c)
OV_CPPFILES    := $(wildcard source/*.cpp)
VENDOR_CFILES  := $(wildcard vendor/*.c)
SS_CFILES      := $(filter-out seedswap_engine/source/zbic.c,$(wildcard seedswap_engine/source/*.c))
SS_COMPAT      := $(filter-out seedswap_engine/source/compat/compat_tool.c,$(wildcard seedswap_engine/source/compat/*.c))

OBJS := $(patsubst source/%.c,$(BUILD)/ov_%.o,$(OV_CFILES)) \
        $(patsubst source/%.cpp,$(BUILD)/ov_%.o,$(OV_CPPFILES)) \
        $(patsubst vendor/%.c,$(BUILD)/vnd_%.o,$(VENDOR_CFILES)) \
        $(patsubst seedswap_engine/source/%.c,$(BUILD)/ss_%.o,$(SS_CFILES)) \
        $(patsubst seedswap_engine/source/compat/%.c,$(BUILD)/ssc_%.o,$(SS_COMPAT)) \
        $(BUILD)/ss_zbic.o $(BUILD)/ss_sigplugin.o $(BUILD)/ss_standinmod.o

.PHONY: all clean

all: $(TARGET).nro

$(BUILD):
	@mkdir -p $(BUILD)

$(BUILD)/ov_%.o: source/%.c | $(BUILD)
	$(PREFIX)gcc $(CFLAGS) -c $< -o $@

$(BUILD)/ov_%.o: source/%.cpp | $(BUILD)
	$(PREFIX)g++ $(CXXFLAGS) -c $< -o $@

$(BUILD)/vnd_%.o: vendor/%.c | $(BUILD)
	$(PREFIX)gcc $(CFLAGS) -w -c $< -o $@

$(BUILD)/ss_%.o: seedswap_engine/source/%.c | $(BUILD)
	$(PREFIX)gcc $(CFLAGS) -c $< -o $@

$(BUILD)/ssc_%.o: seedswap_engine/source/compat/%.c | $(BUILD)
	$(PREFIX)gcc $(CFLAGS) -O3 -c $< -o $@

$(BUILD)/ss_zbic.o: seedswap_engine/source/zbic.c seedswap_engine/source/vendor/zstd-zbic/zstd.inc | $(BUILD)
	$(PREFIX)gcc $(CFLAGS) -w -c $< -o $@.full
	$(PREFIX)objcopy --keep-global-symbol=zbic_decompress $@.full $@

$(BUILD)/ss_sigplugin.o: seedswap_engine/source/sigplugin.S seedswap_engine/plugin/seedswap-sig.nso | $(BUILD)
	$(PREFIX)gcc $(ASFLAGS) -c $< -o $@

$(BUILD)/ss_standinmod.o: seedswap_engine/source/standinmod.S seedswap_engine/standin/standin.nso | $(BUILD)
	$(PREFIX)gcc $(ASFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	$(PREFIX)g++ $(LDFLAGS) $^ $(LIBS) -o $@

$(TARGET).nacp: | $(BUILD)
	$(DEVKITPRO)/tools/bin/nacptool --create "$(APP_TITLE)" "$(APP_AUTHOR)" "$(APP_VERSION)" $@

$(TARGET).nro: $(TARGET).elf $(TARGET).nacp icon.jpg
	$(DEVKITPRO)/tools/bin/elf2nro $< $@ --nacp=$(TARGET).nacp --icon=icon.jpg

clean:
	@rm -rf $(BUILD) $(TARGET).elf $(TARGET).nro $(TARGET).nacp
