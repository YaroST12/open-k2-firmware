# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
CC      = arm-none-eabi-gcc
CXX     = arm-none-eabi-g++
OBJCOPY = arm-none-eabi-objcopy
OBJDUMP = arm-none-eabi-objdump
SIZE    = arm-none-eabi-size
NM      = arm-none-eabi-nm
PYTHON  = python3

TARGET  = open_k2
BUILD_DIR = build
SRC_DIR = src
INC_DIR = include

# Gitignored private keys/vectors (priv/): local checkout first, otherwise the main repo's priv/ when in a git worktree.
ifneq ($(wildcard $(CURDIR)/priv/xiaomi_keys_priv.h),)
PRIV_DIR := $(CURDIR)/priv
else
GIT_COMMON_DIR := $(shell git rev-parse --git-common-dir 2>/dev/null)
ifneq ($(GIT_COMMON_DIR),)
PRIV_DIR := $(wildcard $(abspath $(GIT_COMMON_DIR)/..)/priv)
endif
endif

# One firmware image serves every USB link mode (off, HID, WebUSB, HID+WebUSB); the mode is the stored USB link
# setting, chosen at boot (see docs/architecture/REMOTE.md).
#
# K2_NET=1 adds the network function (HID+Net: lwIP, TinyUSB's CDC-NCM class, the DHCP and HTTP servers and the web
# dashboard of tools/web). It is OFF by default: its RAM overlay (link.ld .mode_net) is the largest member of the
# USB-mode overlay and costs ~8 KB of RAM in every build, whether or not the mode is used. `make K2_NET=1` (or
# `make docker-build K2_NET=1`) builds it back; `make K2_NET=1 gate` adds a gate step that checks it in build-net/.
# Its host tests (test_net_dhcp, test_usb_desc_net) always run. See include/k2/core/build_config.h.
K2_NET ?= 0
# K2_WEBUSB=1 adds the WebUSB transport: a vendor-class interface with the remote protocol, the BOS/WebUSB and Microsoft OS 2.0
# descriptors, and the "WebUSB" row of Settings > USB Link (include/k2/core/build_config.h). On by default since
# 2026-11-19; the host tests always build it.
K2_WEBUSB ?= 1
# K2_PDSTRESS=1 builds Tools > PD Stress back in (its page, session, journal and store, the remote command 0x55 and the
# `pdstress` shell commands). Off by default since 2026-11-12: it found no charger fault. The host tests always build it
# (HOST_CXXFLAGS) so its logic keeps compiling. See include/k2/core/build_config.h.
K2_PDSTRESS ?= 0
# K2_PDLIMIT=1 builds Tools > PD Limit back in (the inline PD limiter: src/pd/pd_limiter.cpp, its page and rows, the Hard Reset
# comeback record, the FUSB302 hooks, Home's and Link's LIM pill, the remote command 0x4E). Off by default since 2026-12-13 (user
# decision: gated out while its open bugs stand); the remote then answers UnknownCmd. The host tests always build it (HOST_CXXFLAGS).
K2_PDLIMIT ?= 0
# K2_PDSPEC=1 builds the no-load PD spec check in (the charger test's Deep PD spec section, the remote command 0x5A
# and the [6, off] read of the section; docs/features/PD_SPEC_CHECK.md). No Tools page since 2026-11-16. On by default since
# 2026-11-19 (20.4 KB); the host tests always build it (HOST_CXXFLAGS).
K2_PDSPEC ?= 1
# K2_LOOPPROBE=1 builds Tools > Loop probe in (the HID-cable loop probe: its page, session, stored result and the remote command
# 0x57; docs/features/LOOP_PROBE.md). Off by default since 2026-11-16 (flash); the host tests always build it (HOST_CXXFLAGS).
K2_LOOPPROBE ?= 0
# K2_TWIN_IMPORT=1 builds Cmd::Twin IMPORT in (`k2_remote.py twin import`: a made-up twin from tools/twin_make.py into the library, for the
# two-K2 lab rig). Off by default (about 570 B of flash); needs K2_TWIN=1. The gate builds the variant (hard-gate, or K2_TWIN_IMPORT=1).
K2_TWIN_IMPORT ?= 0
# K2_TWIN=1 builds Device twins (TwinPage, twin_hw, /twin library, remote Cmd::Twin, shell `twin`). Default 1
# (fits since the app region grew to 750 KB, now 798 KB); K2_TWIN=0 drops it. A K2_SELFTEST=1 image leaves them out (38 KB) to fit
# beside the selftest; the selftest measures none of it and the stored twins stay as they are (docs/dev/MATH_SELFTEST.md).
ifeq ($(K2_SELFTEST),1)
ifeq ($(K2_TWIN),1)
$(error K2_SELFTEST=1 builds without Device twins (the image would not fit): drop K2_TWIN=1)
endif
K2_TWIN ?= 0
endif
K2_TWIN ?= 1
# K2_OPPO_PROBE=1 builds the OPPO charger-protocol lab probe in: the probe sequencer (src/pd/oppo_probe.cpp), the shell commands
# `pd oppo-probe` / `pd oppo-power`, the remote command 0x4D, the [OPPO] logs, the sink-initiated DR_Swap and the FUSB302
# data-role plumbing. Off by default (a lab tool: flash); the image without it is the one without the branch. The host tests of
# it run only with `make test K2_OPPO_PROBE=1` (their own object directory: the flag changes the Sink layout).
K2_OPPO_PROBE ?= 0
# K2_EEPROM_READ=1 (the default: about 620 B) builds the read-only 24Cxx EEPROM lab dump in (src/drivers/eeprom.cpp, the remote
# command 0x2B, `k2_remote debug eeprom probe|dump`; there is no write path). 0 = the remote answers UnknownCmd and the image is
# the one without it. The host tests always build the command (HOST_CXXFLAGS). The settings store in the same file is always built.
K2_EEPROM_READ ?= 1
# K2_DIAG_CMDS=1 builds the two bench experiments into the image: `k2_remote debug cc-probe` (a raw FUSB302 switch value on a
# waiting charger) and `k2_remote debug flash` (flash stats reset, the interrupts-during-wait switch, the flash bench). Off by
# default (1.6 KB of flash): the remote then answers UnknownCmd. The host tests always build them (HOST_CXXFLAGS).
K2_DIAG_CMDS ?= 0
# K2_EEPROM_WRITE=1 (the default) adds the backup restore's page write: remote command 0x2B op 3, a compare-and-swap of one aligned
# 16-byte page of the 24C16 on the INA bus (`k2_remote debug eeprom restore --in FILE --yes`). 0 = op 3 answers BadArg.
K2_EEPROM_WRITE ?= 1
# K2_EEPROM_CAL_CLEAR=1 adds the ONE EEPROM write, for repairing one unit's corrupt calibration trims: the remote command 0x2B op 2
# (`k2_remote debug eeprom cal-clear --expect HEX --yes`) zeroes bytes 0x04..0x0F of the 24C16 on the INA bus, only when they read
# back equal to HEX (compare-and-swap; address, length and value are constants in include/k2/drivers/eeprom_calc.hpp). Off by
# default: the shipping image has no EEPROM write. The host tests always build it (HOST_CXXFLAGS).
K2_EEPROM_CAL_CLEAR ?= 0
# K2_SPECROWS=1 adds the per-transition list to the PD spec section (needs K2_PDSPEC=1): the engine's row projection, the row
# texts, the list on a check's detail page, the journal's /jr/spt.rec and the remote read 0x0B [8, off16]. Off by default: the
# shipping K2_WEBUSB=1 K2_PDSPEC=1 K2_PDSTRESS=1 image does not have the flash for it (a check's detail then shows its summary
# table). The host tests build both ways: the default pass has it off, the gcc sanitizer pass of make hard-gate has it on
# (test-specrows runs that pass alone, without the sanitizers, in host-build-rows). See include/k2/core/build_config.h.
K2_SPECROWS ?= 0
# K2_SCREENSHOT=1 builds the RLE565/strip screenshot capture path and Settings > Screenshot row back in
# (include/k2/core/build_config.h). On by default since 2026-11-19 (2.1 KB); host tests enable it via HOST_CXXFLAGS.
K2_SCREENSHOT ?= 1
# K2_STACKPROBE=1 builds the PSP probe in (include/k2/core/stack_probe.hpp): SysTick samples the thread stack pointer and the
# interrupted PC / LR at each new low, the main loop logs "[STK] low=<free> pc=0x.. lr=0x..". Off by default (diagnosis builds
# only; give one its own BUILD_DIR).
K2_STACKPROBE ?= 0
# K2_PCPROF=1 builds the PC sampler in (include/k2/core/pc_prof.hpp): SysTick samples the interrupted PC during store saves and
# charger-journal pumps, the main loop logs "[PROF] ..." lines, tools/pcprof.py turns them into a profile. Off by default (512 B
# of .bss come out of the stack; give the build its own BUILD_DIR).
K2_PCPROF ?= 0
# K2_SELFTEST=1 builds the perf gate's image (docs/dev/MATH_SELFTEST.md): the on-device math selftest (src/core/math_selftest.cpp,
# the CDC word `selftest`, the link.ld placement canaries). Off by default (about 16 KB flash). The image measures the shipping
# placement: tools/zw_place.py --match copies the zero-wait fill of the shipping image built from the same tree (K2_ZW_REF,
# default build/: run make docker-build first; K2_ZW_REF= turns it off for study builds), and its BUILD_DIR defaults to
# build-selftest. To fit it leaves out Device twins (K2_TWIN above) and every CDC shell word but `selftest` (K2_LAB=1 keeps the
# shell). The gate builds and checks it on every run; the host tests always compile it.
K2_SELFTEST ?= 0
ifeq ($(K2_SELFTEST),1)
ifneq ($(origin BUILD_DIR),command line)
BUILD_DIR = build-selftest
endif
ifneq ($(K2_HOT_BLOCK),0)
K2_ZW_REF ?= build
endif
endif
K2_ZW_REF ?=
# K2_HOST_REPORT=1 builds the loop probe's Host report prototype (the PD interrogation of a USB-C host port through the HID
# loop, docs/features/LOOP_PROBE.md): its K2 binding, the FUSB302 loop-host line, the USB enumeration tap and the Loop probe page's
# Host view. Off by default (flash). Its pure logic is host-tested either way (TEST_CXX_LIB).
K2_HOST_REPORT ?= 0
# K2_LAB=1 builds the CDC command shell back in: its parser, its backend and the lab families (accp, qc2, cc open, pd silent,
# dp/dm, sniff, ...; docs/dev/PROTOCOL_LAB.md, tools/proto_lab.py). Off by default since 2026-12-04 (about 21 KB): the CDC port
# carries the log and the debug stream, tools/k2sh.py runs the shell words over HID. A K2_SELFTEST=1 image answers the one
# word `selftest` on the CDC port, without the parser. The host tests always build it (HOST_CXXFLAGS).
K2_LAB ?= 0

# K2_HOT_BLOCK=0 builds without the zero-wait flash placement (include/k2/core/hot.h): K2_HOT_DATA expands to nothing and
# the linker script loses the hot block and its name pins (link.ld between K2_HOT_BLOCK_BEGIN and _END; the Makefile
# links a filtered copy, $(BUILD_DIR)/link_nohot.ld). Meant for A/B performance comparison (docs/dev/MATH_SELFTEST.md); the
# gate's "hot block" step is skipped for it. Default 1. Give such a build its own BUILD_DIR and K2_FW_VERSION suffix.
K2_HOT_BLOCK ?= 1
export K2_HOT_BLOCK
ifeq ($(K2_HOT_BLOCK),0)
LINK_LD = $(BUILD_DIR)/link_nohot.ld
else
LINK_LD = link.ld
endif
# K2_LINK_LD=<path> links another script (study builds only, e.g. tools/zw_plan.py ld output); empty = the above.
K2_LINK_LD ?=
ifneq ($(K2_LINK_LD),)
LINK_LD = $(K2_LINK_LD)
endif

# K2_WERROR=1 (set by `make gate`): our own sources build with -Werror; third_party never does.
K2_WERROR ?= 0
ifeq ($(K2_WERROR),1)
OWN_WERROR = -Werror
endif

# Parallel builds by default for every entry point (make, docker-build, gate, static_check.sh): the job
# count lives here, not at each call site. 4 by default so one build never takes the whole machine
# (several worktrees build at once); `make K2_J=$(nproc)` for a lone build. A command-line -j still wins.
K2_J ?= 4
export K2_J
MAKEFLAGS += -j$(K2_J)

# Build identification shown by the remote PING command. Computed on the host and passed into
# the Docker build (the container has no git view of the worktree); only version.o depends on it.
# K2_FW_VERSION is ONE string, `<major>.<minor>.<patch>-<iteration>-<hash>[-dirty]` (tools/fw_version.py: the newest
# v* tag, the commit count since it, the short hash); K2_GIT stays the raw `git describe` for traceability.
K2_FW_VERSION ?= $(shell $(PYTHON) tools/fw_version.py)
K2_GIT ?= $(shell git describe --always --dirty 2>/dev/null || echo unknown)
GIT_STAMP = $(BUILD_DIR)/.git-$(K2_GIT)-$(K2_FW_VERSION)
# A missing identity stamp must rebuild version.o, even when .SECONDARY keeps host objects.
.NOTINTERMEDIATE: $(GIT_STAMP)

SRCS    = $(wildcard $(SRC_DIR)/*.c)
# Firmware code is C++23: every src/<group>/*.cpp (groups: drivers pd fastcharge chargertest ui core net, generated
# fonts in src/ui/fonts/); only third-party code is C. Objects mirror the tree under $(BUILD_DIR).
# The link order is the alphabetical order of the file names, the generated fonts last (the order the flat src/ had), so
# moving a file between groups does not reshuffle the image.
ALL_CXX_SRCS = $(shell find $(SRC_DIR) -name '*.cpp')
FONT_SRCS = $(sort $(filter $(SRC_DIR)/ui/fonts/%,$(ALL_CXX_SRCS)))
CODE_SRCS = $(filter-out $(FONT_SRCS),$(ALL_CXX_SRCS))
CXX_SRCS = $(foreach f,$(sort $(notdir $(CODE_SRCS))),$(filter %/$(f),$(CODE_SRCS))) $(FONT_SRCS)
NET_CXX_SRCS = $(SRC_DIR)/net/net.cpp $(SRC_DIR)/net/http_server.cpp   # the network function (K2_NET=1 only)
ifneq ($(K2_NET),1)
CXX_SRCS := $(filter-out $(NET_CXX_SRCS),$(CXX_SRCS))
endif
PDSTRESS_CXX_SRCS = $(wildcard $(SRC_DIR)/pdstress/*.cpp) $(SRC_DIR)/ui/ui_pdstress.cpp $(SRC_DIR)/ui/ui_pdstress_page.cpp   # K2_PDSTRESS=1 only
ifneq ($(K2_PDSTRESS),1)
CXX_SRCS := $(filter-out $(PDSTRESS_CXX_SRCS),$(CXX_SRCS))
endif
PDLIMIT_CXX_SRCS = $(SRC_DIR)/pd/pd_limiter.cpp $(SRC_DIR)/ui/ui_limit.cpp $(SRC_DIR)/ui/limit_rows.cpp $(SRC_DIR)/core/lim_comeback.cpp   # K2_PDLIMIT=1 only
ifneq ($(K2_PDLIMIT),1)
CXX_SRCS := $(filter-out $(PDLIMIT_CXX_SRCS),$(CXX_SRCS))
endif
PDSPEC_CXX_SRCS = $(wildcard $(SRC_DIR)/pdspec/*.cpp) $(SRC_DIR)/ui/ui_pdspec.cpp $(SRC_DIR)/ui/ui_pdspec_page.cpp   # K2_PDSPEC=1 only
ifneq ($(K2_PDSPEC),1)
CXX_SRCS := $(filter-out $(PDSPEC_CXX_SRCS),$(CXX_SRCS))
endif
LOOPPROBE_CXX_SRCS = $(wildcard $(SRC_DIR)/loopprobe/*.cpp) $(SRC_DIR)/ui/ui_loop_probe.cpp   # K2_LOOPPROBE=1 only (K2_HOST_REPORT=1 needs it)
ifneq ($(K2_LOOPPROBE),1)
CXX_SRCS := $(filter-out $(LOOPPROBE_CXX_SRCS),$(CXX_SRCS))
endif
TWIN_CXX_SRCS = $(wildcard $(SRC_DIR)/twin/*.cpp) $(SRC_DIR)/ui/ui_twin.cpp $(SRC_DIR)/ui/twin_rows.cpp $(SRC_DIR)/ui/ui_compat.cpp   # K2_TWIN=1 only
ifneq ($(K2_TWIN),1)
CXX_SRCS := $(filter-out $(TWIN_CXX_SRCS),$(CXX_SRCS))
endif
OPPO_PROBE_CXX_SRCS = $(SRC_DIR)/pd/oppo_probe.cpp   # K2_OPPO_PROBE=1 only
ifneq ($(K2_OPPO_PROBE),1)
CXX_SRCS := $(filter-out $(OPPO_PROBE_CXX_SRCS),$(CXX_SRCS))
endif
SCREENSHOT_CXX_SRCS = $(SRC_DIR)/ui/capture.cpp $(SRC_DIR)/ui/rle565.cpp   # K2_SCREENSHOT=1 only
ifneq ($(K2_SCREENSHOT),1)
CXX_SRCS := $(filter-out $(SCREENSHOT_CXX_SRCS),$(CXX_SRCS))
endif
HOST_REPORT_CXX_SRCS = $(SRC_DIR)/loopprobe/host_report.cpp $(SRC_DIR)/loopprobe/usb_fp.cpp $(SRC_DIR)/loopprobe/host_report_hw.cpp   # K2_HOST_REPORT=1 only
ifneq ($(K2_HOST_REPORT),1)
CXX_SRCS := $(filter-out $(HOST_REPORT_CXX_SRCS),$(CXX_SRCS))
endif
SELFTEST_CXX_SRCS = $(SRC_DIR)/core/math_selftest.cpp   # K2_SELFTEST=1 only
ifneq ($(K2_SELFTEST),1)
CXX_SRCS := $(filter-out $(SELFTEST_CXX_SRCS),$(CXX_SRCS))
endif
OBJS    = $(patsubst $(SRC_DIR)/%.c, $(BUILD_DIR)/%.o, $(SRCS)) \
          $(patsubst $(SRC_DIR)/%.cpp, $(BUILD_DIR)/%.o, $(CXX_SRCS))
ifeq ($(K2_NET),1)
OBJS   += $(BUILD_DIR)/web_asset.o
endif


# --- TinyUSB (git submodule, pinned to a release tag) ---
TUSB_DIR = third_party/tinyusb/src
TUSB_SRCS = \
	$(TUSB_DIR)/tusb.c \
	$(TUSB_DIR)/common/tusb_fifo.c \
	$(TUSB_DIR)/device/usbd.c \
	$(TUSB_DIR)/class/cdc/cdc_device.c \
	$(TUSB_DIR)/class/hid/hid_device.c \
	$(TUSB_DIR)/portable/st/stm32_fsdev/dcd_stm32_fsdev.c \
	$(TUSB_DIR)/portable/st/stm32_fsdev/fsdev_common.c
# TinyUSB networking helpers: DHCP server and RNDIS reports (they sit outside src/)
TUSB_NET_DIR = third_party/tinyusb/lib/networking
TUSB_NET_SRCS = $(TUSB_NET_DIR)/dhserver.c
TUSB_NCM_SRCS = $(TUSB_DIR)/class/net/ncm_device.c
TUSB_VENDOR_SRCS = $(TUSB_DIR)/class/vendor/vendor_device.c
# The sets above stay defined in every build (the host DHCP test compiles them); only K2_NET=1 links them.
ifeq ($(K2_NET),1)
TUSB_SRCS += $(TUSB_NCM_SRCS)
endif
ifeq ($(K2_WEBUSB),1)
TUSB_SRCS += $(TUSB_VENDOR_SRCS)
endif
TUSB_OBJS = $(patsubst $(TUSB_DIR)/%.c, $(BUILD_DIR)/tusb/%.o, $(TUSB_SRCS))
ifeq ($(K2_NET),1)
TUSB_OBJS += $(patsubst $(TUSB_NET_DIR)/%.c, $(BUILD_DIR)/tusb/net/%.o, $(TUSB_NET_SRCS))
endif
OBJS += $(TUSB_OBJS)

# --- lwIP (git submodule, pinned to a release tag); NO_SYS, options in include/lwipopts.h ---
LWIP_DIR = third_party/lwip/src
LWIP_SRCS = $(addprefix $(LWIP_DIR)/core/, init.c def.c inet_chksum.c ip.c mem.c memp.c netif.c \
              pbuf.c stats.c timeouts.c udp.c tcp.c tcp_in.c tcp_out.c) \
            $(addprefix $(LWIP_DIR)/core/ipv4/, etharp.c icmp.c ip4.c ip4_addr.c ip4_frag.c) \
            $(LWIP_DIR)/netif/ethernet.c
LWIP_OBJS = $(patsubst $(LWIP_DIR)/%.c, $(BUILD_DIR)/lwip/%.o, $(LWIP_SRCS))
ifeq ($(K2_NET),1)
OBJS += $(LWIP_OBJS)
endif

# --- littlefs (vendored, pinned release, see third_party/littlefs/PINNED.txt); options in include/k2/core/lfs_cfg.h ---
LFS_DIR = third_party/littlefs
LFS_SRCS = $(LFS_DIR)/lfs.c $(LFS_DIR)/lfs_util.c
LFS_OBJS = $(patsubst $(LFS_DIR)/%.c, $(BUILD_DIR)/littlefs/%.o, $(LFS_SRCS))
OBJS += $(LFS_OBJS)

# --- QR code generator (vendored, MIT, capped at version 10, see third_party/qrcodegen/PINNED.txt) ---
QR_DIR = third_party/qrcodegen
QR_SRCS = $(QR_DIR)/qrcodegen.c
QR_OBJS = $(patsubst $(QR_DIR)/%.c, $(BUILD_DIR)/qrcodegen/%.o, $(QR_SRCS))
OBJS += $(QR_OBJS)

NAV_DIR = .cache/arm-none-eabi
ARCH_FLAGS = -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16
CFLAGS  =$(ARCH_FLAGS)
CFLAGS += -Os -g3 -Wall -Wextra -Wdouble-promotion -Wundef -Wformat=2 -ffunction-sections -fdata-sections -fno-math-errno
# Identical constant objects share one copy. Not ISO-conforming (two const objects may get one
# address); nothing here compares the addresses of two const tables.
# Measured -800 B text under LTO.
CFLAGS += -fmerge-all-constants
CFLAGS += -I$(INC_DIR)
CFLAGS += -DK2_NET=$(K2_NET) -DK2_WEBUSB=$(K2_WEBUSB) -DK2_PDSTRESS=$(K2_PDSTRESS) -DK2_PDLIMIT=$(K2_PDLIMIT) -DK2_PDSPEC=$(K2_PDSPEC) -DK2_LOOPPROBE=$(K2_LOOPPROBE) -DK2_TWIN=$(K2_TWIN) -DK2_TWIN_IMPORT=$(K2_TWIN_IMPORT) -DK2_OPPO_PROBE=$(K2_OPPO_PROBE) -DK2_EEPROM_READ=$(K2_EEPROM_READ) -DK2_EEPROM_CAL_CLEAR=$(K2_EEPROM_CAL_CLEAR) -DK2_EEPROM_WRITE=$(K2_EEPROM_WRITE) -DK2_DIAG_CMDS=$(K2_DIAG_CMDS) -DK2_SPECROWS=$(K2_SPECROWS) -DK2_SCREENSHOT=$(K2_SCREENSHOT) -DK2_STACKPROBE=$(K2_STACKPROBE) -DK2_PCPROF=$(K2_PCPROF) -DK2_SELFTEST=$(K2_SELFTEST) -DK2_LAB=$(K2_LAB)
CFLAGS += -DK2_HOST_REPORT=$(K2_HOST_REPORT)
CFLAGS += -DK2_HOT_BLOCK=$(K2_HOT_BLOCK)
CFLAGS += -MMD -MP

# TinyUSB: include path + MCU selection; third-party code is built without -Wextra noise.
TUSB_CFLAGS = -isystem $(TUSB_DIR) -DCFG_TUSB_MCU=OPT_MCU_AT32F403A_407
CFLAGS += $(TUSB_CFLAGS)
CFLAGS += -I$(LWIP_DIR)/include -I$(TUSB_NET_DIR) -I$(LFS_DIR) -I$(QR_DIR)

# Bare-metal C++: no exceptions, RTTI, thread-safe statics or atexit registration; no heap.
CXXFLAGS  = $(CFLAGS) -std=c++23 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit
CXXFLAGS += -Wno-volatile
ifneq ($(PRIV_DIR),)
CXXFLAGS += -I$(PRIV_DIR)
endif

LDFLAGS = $(ARCH_FLAGS)
ifeq ($(K2_NET),1)
LDFLAGS += -Wl,--wrap=udp_sendto
endif
LDFLAGS += -T$(LINK_LD) -Wl,--gc-sections -nostartfiles
LDFLAGS += -Wl,--wrap=sqrtf -Wl,--wrap=__aeabi_ldivmod -Wl,--wrap=__aeabi_uldivmod
LDFLAGS += -Wl,-Map=$(BUILD_DIR)/$(TARGET).map
# Zero-wait placement: link.ld INCLUDEs $(BUILD_DIR)/zw_pins.ld and zw_fill.ld (tools/zw_place.py).
LDFLAGS += -L$(BUILD_DIR)

# Link-time optimisation. The USB Net overlay (link.ld .mode_net) selects its .bss by object
# file name, which LTO's ltrans partitions would not keep, so the Net-only objects stay non-LTO.
# They exist in a K2_NET=1 build only.
LTO = -flto
NOLTO_OBJS =
ifeq ($(K2_NET),1)
NOLTO_OBJS = $(LWIP_OBJS) $(BUILD_DIR)/net/net.o $(BUILD_DIR)/net/http_server.o \
             $(BUILD_DIR)/tusb/class/net/ncm_device.o $(BUILD_DIR)/tusb/net/dhserver.o
$(NOLTO_OBJS): LTO =
endif
LDFLAGS += -flto=auto -Os -ffunction-sections -fdata-sections -fmerge-all-constants -fno-math-errno

# Extra flags for flag experiments and the stack report; empty in normal builds. Build such
# variants in their own BUILD_DIR (link.ld matches the Net objects by name under any directory).
CFLAGS += $(EXTRA_CFLAGS)
LDFLAGS += $(EXTRA_LDFLAGS)

# Call graph and per-function frame sizes for tools/stack_depth.py (the stack-depth gate step). Every build
# writes them: the LTO ltrans partitions into $(CG_DIR), the non-LTO objects (lwIP, Net) next to their .o.
# It only adds side files; the image is byte-identical.
CG_DIR = $(BUILD_DIR)/cg
CFLAGS += -fcallgraph-info=su,da
LDFLAGS += -fcallgraph-info=su,da -dumpdir $(CG_DIR)/

# Stack budget (docs/architecture/ARCHITECTURE.md "Stack"). Frames are sized when the LTO ltrans partitions are compiled, so
# the warnings belong on the link line (the per-file compile of an LTO object has no frame yet). A frame over
# FRAME_MAX trips -Wframe-larger-than / -Wstack-usage; under K2_WERROR=1 (the gate) it is an error. No third_party
# function is anywhere near the limit (largest 300 B), so the link-wide flag only ever names our own code.
# TODO: ratchet FRAME_MAX to 512 once the remaining big page and shell frames are split (tools/stack_depth.py
# lists the largest frames).
FRAME_MAX = 1024
LDFLAGS += -Wframe-larger-than=$(FRAME_MAX) -Wstack-usage=$(FRAME_MAX)
ifeq ($(K2_WERROR),1)
LDFLAGS += -Werror=frame-larger-than=$(FRAME_MAX) -Werror=stack-usage=$(FRAME_MAX)
endif
# Inlining is what makes a page's update() a 2 KB frame: -Os merges every one-call-site helper into it and the
# callee's locals all stay allocated. Cap the growth of an inlined caller's frame (measured: -500 B worst-case
# depth for +780 B text, better than -fconserve-stack's -220 B for +2.2 KB).
STACK_PARAMS = --param=large-stack-frame=256 --param=large-stack-frame-growth=100
CFLAGS += $(STACK_PARAMS)
LDFLAGS += $(STACK_PARAMS)

# Size flags, measured one by one and combined on the integration tip (text 564392 B, `make gate` stack
# numbers unchanged within 72 B; tools/size_report.py gives the per-function view):
#   -flto-partition=one       -3180 B  ltrans in one partition: cross-partition duplicates merge, one LTO
#                                      link process instead of parallel ones (the link is single-threaded)
#   -fno-schedule-insns2      -1432 B  the post-RA scheduler lengthens live ranges and costs spills; on the
#                                      in-order M4 pipeline it buys next to nothing
#   -fno-partial-inlining      -804 B  no hot/cold function splitting (.part.N clones that -Os rarely pays back)
# Together -5440 B (-1.0 %) with main-loop depth 4872 -> 4816. Tried and rejected: every global inline limit
# (max-inline-insns-single/auto, inline-unit-growth, -finline-limit) and -fno-inline-small-functions grow the
# text; -fno-inline-functions-called-once is +1.3 KB but cuts the main-loop worst case by 340 B and the fault
# path by 150 B (the option to take if the stack budget gets tight).
SIZE_FLAGS = -fno-schedule-insns2 -fno-partial-inlining -fipa-pta -fno-tree-tail-merge
CFLAGS += $(SIZE_FLAGS)
# StackArena::push (include/k2/ui/page_arena.hpp) zeroes a page's slot before constructing it. That memset
# is dead to GCC unless the lifetime DSE is limited to 1: dropping this flag silently leaves garbage in
# page members on ARM, with host tests green.
CFLAGS += -flifetime-dse=1
LDFLAGS += -flifetime-dse=1
# --sort-section=alignment compacts cold text/.bss; safe because hot-path callees (lz, ctsweep, fmt/StrBufBase, fonts, live UI)
# are explicitly pinned inside the zero-wait hot block in link.ld.
LDFLAGS += $(SIZE_FLAGS) -flto-partition=one -Wl,--sort-section=alignment
# The link assembles through tools/ltoas/as (tools/link_as.py): `movs r1, #0; bl memset` becomes `bl k2_memzero`
# (tools/asm_memzero.py), then repeated sequences of cold code move into shared pieces (tools/asm_outline.py). Each pass fails
# the link when it matches too little, and tools/outline_check.py proves the linked image against the compiler's own assembly.
# K2_OUTLINE=0 leaves the pieces and the check out, for a bisect (give it its own BUILD_DIR).
LDFLAGS += -B$(CURDIR)/tools/ltoas/
K2_OUTLINE ?= 1
OUTLINE_DIR = $(BUILD_DIR)/outline
LINK_AS_DEPS = $(addprefix tools/,ltoas/as link_as.py asm_memzero.py asm_outline.py outline_keep.txt outline_check.py)
LINK_ENV = $(if $(filter 1,$(K2_OUTLINE)),K2_OUTLINE_DIR=$(OUTLINE_DIR))

# Hot acquisition / DSP / power-conversion objects compile at speed levels while UI pages stay at -Os
# to preserve Flash budget: battery/dpsniff stay at -O2 (-O3 bloats dpsniff +9 KB), small integer hot
# paths take -O3 (+748 B total). power_monitor.o gets no speed flag: the One Euro filter it was meant to speed up is an
# inline function of ui/smoothing.hpp that is emitted once, at -Os, and is not inlined across objects built with different
# flags, so -Ofast there changed nothing measurable (see the commit that removed it).
HOT_MATH_O2_OBJS = $(BUILD_DIR)/battery/battery.o $(BUILD_DIR)/fastcharge/dpsniff.o
HOT_MATH_O3_OBJS = $(BUILD_DIR)/drivers/adc_calc.o $(BUILD_DIR)/drivers/power_calc.o \
                   $(BUILD_DIR)/fastcharge/fastcharge_classify.o
$(HOT_MATH_O2_OBJS): CFLAGS += -O2
$(HOT_MATH_O3_OBJS): CFLAGS += -O3

# Cold objects: every firmware C++ file that is not listed in tools/speed_files.txt and is not one of the speed objects above. These flags trade a little speed for size; cold UI, test-flow
# and protocol code never feels it, and no hot path is compiled with them. Measured on the shipping build
# (K2_WEBUSB=1 K2_PDSPEC=1, text 715200 B before): -fno-reorder-blocks -1252 B, then the four after it -3096 B,
# then the last three -2360 B (-6708 B together). Stack worst case unchanged (PSP free 2360 -> 2368 B). Rejected
# on the same build (they grow it, or change under 100 B): -fno-tree-ccp, -fno-tree-pta, -fno-ipa-pure-const,
# -fno-tree-vrp, -fno-gcse, -fno-tree-pre, -fno-ssa-phiopt, -fno-peephole2, -fno-tree-dse, -fno-crossjumping,
# -fno-inline-small-functions (+392 B), -fno-ipa-cp-clone (0 B), -fno-ipa-cp (+>3 KB), -fno-ipa-sra (+680 B),
# -fno-tree-ch (+996 B), -fno-ivopts (+2.9 KB), -fno-tree-loop-ivcanon (+272 B), -fno-tree-slsr (+248 B),
# -fno-jump-tables (+2.1 KB), -fno-tree-sra (overflow), -fno-inline-functions-called-once (+2.3 KB),
# --param=min-crossjump-insns=1 (0 B), -fno-gcse-lm (+40 B), -fno-rerun-cse-after-loop (+2.1 KB),
# -fno-tree-ter (+1.1 KB), -fno-split-wide-types (+624 B), -fbranch-target-load-optimize (0 B), -fweb (-16 B), -fno-tree-copy-prop (+16 B).
# -foptimize-strlen (off at -Os/-Oz) folds strlen of known strings: -124 B.
# -Oz on cold objects stops GCC LTO from inlining cold callees into -Os hot callers (-124 B .text, -14.8 KB hot block, -56 B stack).
# The two --param, on an image of 787728 B: aggregates up to 64 bytes are split into their fields (-800 B) and a
# function's own overhead counts as nothing, so fewer bodies are inlined (-240 B more at 1, -352 B again at 0). Rejected there, under 100 B alone:
# --param=max-jump-thread-duplication-stmts=5, --param=max-grow-copy-bb-insns=1, -fno-schedule-insns (no effect at -Oz),
# --param=early-inlining-insns=0 and -fira-region=one (0 B), -fno-shrink-wrap (-16 B); all these grow it: -fno-tree-sink,
# -fno-tree-forwprop, -fno-tree-fre, -fno-tree-switch-conversion, -fno-store-merging, -fno-tree-coalesce-vars,
# -fno-code-hoisting, -fira-algorithm=priority, -fno-cse-follow-jumps, -fno-if-conversion2, -fno-expensive-optimizations,
# -fno-tree-bit-ccp, -fno-ipa-icf-functions, -fno-ipa-bit-cp, -flive-range-shrinkage.
# On 785212 B: -fno-lra-remat -104 B, not taken. 0 to -8 B: -mtune=cortex-m7, -fno-tree-scev-cprop, -fno-ree, -fno-compare-elim,
# --param=max-combine-insns=4, ira-loop-reserved-regs=0, logical-op-non-short-circuit=0, ipa-sra-ptr-growth-factor=1. Bigger:
# -fno-tree-reassoc, -fno-ipa-modref, -fno-ipa-vrp, -fno-cprop-registers, -fno-forward-propagate, -fno-early-inlining, -fno-dse,
# -frename-registers, --param=gcse-unrestricted-cost=0, jump-table-max-growth-ratio-for-size=400, a 128-byte split of aggregates.
COLD_SIZE_FLAGS = -Oz -fno-reorder-blocks -fno-caller-saves -fno-if-conversion -fno-tree-dominator-opts -fno-tree-loop-im \
                  -fno-move-loop-invariants -fno-optimize-sibling-calls -fno-inline-functions -foptimize-strlen \
                  --param=sra-max-scalarization-size-Osize=64 --param=uninlined-function-insns=0
HOT_SRC_FILES = $(shell sed -e 's/\#.*//' -e '/^[[:space:]]*$$/d' tools/speed_files.txt)
COLD_CXX_SRCS = $(filter-out $(HOT_SRC_FILES) $(FONT_SRCS) $(SRC_DIR)/battery/battery.cpp $(SRC_DIR)/fastcharge/dpsniff.cpp \
                $(SRC_DIR)/drivers/adc_calc.cpp $(SRC_DIR)/drivers/power_calc.cpp $(SRC_DIR)/fastcharge/fastcharge_classify.cpp,$(CXX_SRCS))
COLD_OBJS = $(patsubst $(SRC_DIR)/%.cpp,$(BUILD_DIR)/%.o,$(COLD_CXX_SRCS))
$(COLD_OBJS): CFLAGS += $(COLD_SIZE_FLAGS)
# The bundled filesystem and QR encoder are cold too (-224 B); the USB stack is left alone (-16 B more is not worth it).
$(LFS_OBJS) $(QR_OBJS): CFLAGS += $(COLD_SIZE_FLAGS)

DOCKER_IMG = open-k2-builder:latest

.PHONY: all boot-emu clean flash probe reboot nav-headers docker-build docker-flash test web web-sync webhid gate gate-quick hard-gate smoke stack-report docker-test-xiaomi

all: $(BUILD_DIR)/$(TARGET).k2
	@$(COMPDB)

# compile_commands.json at the repo root, merged from the <object>.cmd fragments of build/ (firmware) and host-build/
# (tests) by tools/compdb.py (its header describes the usage). Only the default build directory owns the
# file: build-net/ and experiment directories (BUILD_DIR=...) leave it alone. K2_HOST_ROOT is the repo's host path
# (docker-build passes it; the container sees the repo as /workspace); it becomes `directory` in every entry.
K2_HOST_ROOT ?= $(CURDIR)
ifeq ($(BUILD_DIR),build)
COMPDB = K2_HOST_ROOT=$(K2_HOST_ROOT) $(PYTHON) tools/compdb.py
else
COMPDB = :
endif
.PHONY: compdb
compdb:
	@$(COMPDB)

# K2LOG format table (include/k2/core/log.hpp): tools/logdb.py scans the sources, extends the
# append-only tools/logdb.json and rewrites the header only when it changes.
LOGDB_HDR = $(BUILD_DIR)/gen/k2_logdb.hpp
CFLAGS += -I$(BUILD_DIR)/gen
$(LOGDB_HDR): $(CXX_SRCS) $(wildcard $(INC_DIR)/*.hpp $(INC_DIR)/k2/*.hpp $(INC_DIR)/k2/*/*.hpp) tools/logdb.py | $(BUILD_DIR)
	@$(PYTHON) tools/logdb.py gen $@

# Objects are not tracked against flags, so the stamp file is named after a hash of every compiler
# and linker setting (tools, CFLAGS, CXXFLAGS, LDFLAGS, -Werror, LTO); any flag edit or K2_WERROR /
# EXTRA_*FLAGS change gives a new stamp, which deletes the old one and rebuilds and relinks everything.
# Defined after the last global flag edit above; target-specific flags (version.o) are not part of it.
CFG_FLAGS := $(CC) | $(CXX) | $(CFLAGS) | $(CXXFLAGS) | $(LDFLAGS) | $(OWN_WERROR) | $(LTO) | $(NOLTO_OBJS) | $(HOT_MATH_O2_OBJS) | $(HOT_MATH_O3_OBJS) | $(COLD_SIZE_FLAGS) | $(COLD_OBJS) | $(LFS_OBJS) | $(QR_OBJS) | $(K2_OUTLINE)
CFG_STAMP := $(BUILD_DIR)/.cfg-$(word 1,$(shell printf '%s' '$(subst ','"'"',$(CFG_FLAGS))' | md5sum))
# A missing stamp must rebuild (.SECONDARY would otherwise treat it as an intermediate and skip it).
.NOTINTERMEDIATE: $(CFG_STAMP)

# Compile database (compile_commands.json for clangd, tools/compdb.py): every compile recipe is `$(call RUN,<var>)`
# where <var> names the variable holding the full command. RUN writes that command to <object>.cmd (make's $(file),
# no extra process; the directory is created first) and expands to the very same text for the shell to run, so the
# recorded command and the executed one cannot drift. The variables are recursive: $< $@ and the target-specific
# flags (version.o, -DK2_HOST_PINS, ...) resolve per target when the recipe runs.
RUN = $(shell mkdir -p $(dir $@))$(file >$@.cmd,$($(1)))$($(1))

FW_CC_CMD    = $(CC) $(CFLAGS) $(LTO) $(OWN_WERROR) -c $< -o $@
FW_CXX_CMD   = $(CXX) $(CXXFLAGS) $(LTO) $(OWN_WERROR) -c $< -o $@
TP_CC_CMD    = $(CC) $(CFLAGS) $(LTO) -Wno-unused-parameter -c $< -o $@
LFS_CC_CMD   = $(CC) $(CFLAGS) $(LTO) -Wno-unused-parameter -Wno-cast-function-type -include k2/core/lfs_cfg.h -c $< -o $@
QR_CC_CMD    = $(CC) $(CFLAGS) $(LTO) -DNDEBUG -DK2_QR_SLIM -Wno-unused-parameter -c $< -o $@

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c $(CFG_STAMP) | $(BUILD_DIR) $(LOGDB_HDR)
	@echo "  CC    $<"
	@$(call RUN,FW_CC_CMD)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.cpp $(CFG_STAMP) | $(BUILD_DIR) $(LOGDB_HDR)
	@echo "  CXX   $<"
	@$(call RUN,FW_CXX_CMD)

# The dashboard served over USB networking: tools/web/k2.html, gzip-compressed into flash.
$(BUILD_DIR)/web_asset.cpp: tools/web/k2.html tools/embed_web.py | $(BUILD_DIR)
	@echo "  EMBED $<"
	@$(PYTHON) tools/embed_web.py $< $@

$(BUILD_DIR)/web_asset.o: $(BUILD_DIR)/web_asset.cpp $(CFG_STAMP)
	@echo "  CXX   $<"
	@$(call RUN,FW_CXX_CMD)

$(BUILD_DIR)/core/version.o: CXXFLAGS += -DK2_FW_VERSION='"$(K2_FW_VERSION)"' -DK2_GIT_HASH='"$(K2_GIT)"'
$(BUILD_DIR)/core/version.o: $(GIT_STAMP)

$(GIT_STAMP): | $(BUILD_DIR)
	@rm -f $(BUILD_DIR)/.git-*
	@touch $@

$(TUSB_OBJS): $(INC_DIR)/tusb_config.h   # -MMD leaves it out: TinyUSB's headers are -isystem, and they include it
$(BUILD_DIR)/tusb/%.o: $(TUSB_DIR)/%.c $(CFG_STAMP) | $(BUILD_DIR)
	@echo "  CC    $<"
	@$(call RUN,TP_CC_CMD)

$(BUILD_DIR)/tusb/net/%.o: $(TUSB_NET_DIR)/%.c $(CFG_STAMP) | $(BUILD_DIR)
	@echo "  CC    $<"
	@$(call RUN,TP_CC_CMD)

$(BUILD_DIR)/littlefs/%.o: $(LFS_DIR)/%.c $(CFG_STAMP) include/k2/core/lfs_cfg.h | $(BUILD_DIR)
	@echo "  CC    $<"
	@$(call RUN,LFS_CC_CMD)

# NDEBUG: the library's argument asserts are programmer checks; none can fire for the fixed, bounded call in src/ui/qr.cpp.
$(BUILD_DIR)/qrcodegen/%.o: $(QR_DIR)/%.c $(CFG_STAMP) | $(BUILD_DIR)
	@echo "  CC    $<"
	@$(call RUN,QR_CC_CMD)

$(BUILD_DIR)/lwip/%.o: $(LWIP_DIR)/%.c $(CFG_STAMP) | $(BUILD_DIR)
	@echo "  CC    $<"
	@$(call RUN,TP_CC_CMD)

-include $(OBJS:.o=.d)

$(BUILD_DIR)/link_nohot.ld: link.ld | $(BUILD_DIR)
	@sed -e '/K2_HOT_BLOCK_BEGIN/,/K2_HOT_BLOCK_END/d' -e '/K2_HOT_FILL_BEGIN/,/K2_HOT_FILL_END/d' $< > $@

# Zero-wait placement: tools/zw_place.py resolves the tracked hot list (tools/zw_hot.txt, from a K2_PCPROF=2 profile)
# against this link into $(ZW_PINS_LD) (the hot block's pins, asserted inside the window) and $(ZW_FILL_LD) (the
# sampled code, hottest first; what does not fit runs on past the window). The output depends on the code only, not
# on placement, so the link is repeated only when it changed (a clean tree links twice). K2_HOT_BLOCK=0 has neither.
ZW_PINS_LD = $(BUILD_DIR)/zw_pins.ld
ZW_FILL_LD = $(BUILD_DIR)/zw_fill.ld
ZW_PLACE = $(K2_HOT_BLOCK)
# K2_SELFTEST=1: the shipping image whose window fill this one copies (zw_place.py --match), checked to carry this version.
ZW_REF_ELF = $(if $(K2_ZW_REF),$(K2_ZW_REF)/$(TARGET).elf)

$(BUILD_DIR)/$(TARGET).elf: $(OBJS) $(LINK_LD) link.ld $(LINK_AS_DEPS) tools/zw_place.py tools/zw_link.py tools/zw_hot.txt $(CFG_STAMP) $(wildcard $(ZW_REF_ELF)) $(if $(K2_ZW_REF),tools/perf_baseline.json)
	$(if $(wildcard $(PRIV_DIR)/xiaomi_keys_priv.h),,$(warning xiaomi_keys_priv.h not found$(if $(PRIV_DIR), in $(PRIV_DIR), (no priv/ directory)); building firmware with zero-stub Xiaomi auth keys))
	$(if $(wildcard $(PRIV_DIR)/moto_keys_priv.h),,$(warning moto_keys_priv.h not found$(if $(PRIV_DIR), in $(PRIV_DIR), (no priv/ directory)); building firmware with zero-stub Motorola auth keys))
	@echo "  LD    $@"
	@mkdir -p $(CG_DIR) && rm -f $(CG_DIR)/*.ci
	@touch $(ZW_PINS_LD) $(ZW_FILL_LD)
ifeq ($(ZW_PLACE),1)
ifneq ($(K2_ZW_REF),)
	@test "$(abspath $(K2_ZW_REF))" != "$(abspath $(BUILD_DIR))" || { echo "K2_ZW_REF: the shipping image's build dir, not this one"; exit 1; }
	@test -f $(ZW_REF_ELF) && grep -qaF -- '$(K2_FW_VERSION)' $(K2_ZW_REF)/$(TARGET).bin \
	  || { echo "K2_ZW_REF: no shipping image of $(K2_FW_VERSION) in $(K2_ZW_REF)/ (make docker-build first, same tree)"; exit 1; }
	@$(NM) -S -n $(ZW_REF_ELF) > $(BUILD_DIR)/zw_ref.nm
endif
	@# Link, place, relink until the placement is stable; a placement that no longer links (stale in an incremental dir,
	@# or read from a link that had one) is dropped and the loop starts again from a link without it (tools/zw_link.py).
	@$(PYTHON) tools/zw_link.py --target $@ --pins $(ZW_PINS_LD) --fill $(ZW_FILL_LD) \
	  --link 'rm -f $(CG_DIR)/*.ci && $(LINK_ENV) $(CXX) $(OBJS) $(LDFLAGS) -o $@.tmp' \
	  --place '$(NM) -S -n $@.tmp > $(BUILD_DIR)/zw_place.nm && $(if $(K2_ZW_REF),$(OBJDUMP) -d $@.tmp > $(BUILD_DIR)/zw_place.dis &&) \
	    $(PYTHON) tools/zw_place.py --list tools/zw_hot.txt \
	    --map $(BUILD_DIR)/$(TARGET).map --nm $(BUILD_DIR)/zw_place.nm --cg $(CG_DIR) --pins $(ZW_PINS_LD).new \
	    --fill $(ZW_FILL_LD).new $(if $(K2_ZW_REF),--match $(BUILD_DIR)/zw_ref.nm --dis $(BUILD_DIR)/zw_place.dis \
	    --classes tools/perf_baseline.json)'
else
	@$(LINK_ENV) $(CXX) $(OBJS) $(LDFLAGS) -o $@.tmp
endif
ifeq ($(K2_OUTLINE),1)
	@$(PYTHON) tools/outline_check.py --input $(OUTLINE_DIR)/input.s --elf $@.tmp --map $(BUILD_DIR)/$(TARGET).map \
	  --as-flags '$(ARCH_FLAGS)' --report $(OUTLINE_DIR)/report.json
endif
	@mv $@.tmp $@
	@$(SIZE) $@

$(BUILD_DIR)/$(TARGET).bin: $(BUILD_DIR)/$(TARGET).elf
	@echo "  BIN   $@"
	@$(OBJCOPY) -O binary $< $@

$(BUILD_DIR)/$(TARGET).k2: $(BUILD_DIR)/$(TARGET).bin
	@echo "  PACK  $@"
	@$(PYTHON) tools/k2_flasher.py pack $< $@ --version $(K2_FW_VERSION)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(CFG_STAMP): | $(BUILD_DIR)
	@rm -f $(BUILD_DIR)/.cfg-*
	@touch $@

clean:
	@rm -rf $(HOST_DIR)
	@rm -rf $(BUILD_DIR) build-net build-webusb build-nowebusb build-specrows build-twinimport
	@echo "Cleaned build artifacts."

# Host unit tests (pure logic only): each tests/test_*.c is one program, built with the host
# compiler and linked against TEST_LIB_SRCS. A new test file just appends the sources it needs.
HOST_DIR      = host-build$(if $(filter 1,$(HOST_K2_OPPO_PROBE)),-oppo)
HOST_CC       ?= gcc
HOST_CFLAGS   = -std=c11 -Wall -Wextra -O0 -g -I$(INC_DIR) -Itests
TEST_LIB_SRCS =
TEST_SRCS     = $(wildcard tests/test_*.c)
TEST_BINS     = $(patsubst tests/%.c, $(HOST_DIR)/%, $(TEST_SRCS))

HOST_TESTC_CMD = $(HOST_CC) $(HOST_CFLAGS) $< $(TEST_LIB_SRCS) -o $@
# test_lfs_map compiles lfs.c in (white-box tests of the K2 littlefs patch)
$(HOST_DIR)/test_lfs_map: $(LFS_DIR)/lfs.c $(LFS_DIR)/lfs.h $(LFS_DIR)/lfs_util.h $(INC_DIR)/k2/core/lfs_cfg.h
$(HOST_DIR)/%: tests/%.c $(TEST_LIB_SRCS) $(wildcard tests/*.h) $(wildcard $(INC_DIR)/*.h)
	@$(call RUN,HOST_TESTC_CMD)

HOST_CXX       ?= g++
# The host tests build with the network function in (K2_NET=1) because they cover its pure logic and
# the K2_NET=1 descriptors; test_usb_desc_nonet below is the one object built with K2_NET=0.
HOST_K2_NET    = 1
# The host tests build the WebUSB transport in (K2_WEBUSB=1) too; test_usb_desc_nowebusb is the one object built without it.
HOST_K2_WEBUSB = 1
# Screenshot capture is built in for the host tests (K2_SCREENSHOT=1); test_settings_rows0 is the one object built with
# the firmware default, K2_SCREENSHOT=0.
HOST_K2_SCREENSHOT = 1
# The per-transition list of the PD spec section (K2_SPECROWS) is off in the default host pass, as in the shipping image: the flag
# changes struct layouts, so it is a whole-tree choice (a second pass with its own HOST_DIR, test-specrows), never a per-object one.
HOST_K2_SPECROWS ?= 0
# The OPPO lab probe follows the firmware flag (K2_OPPO_PROBE, off by default): the probe's own tests always run
# (OPPO_TESTS below), its FUSB302 data-role bit and command 0x4D in the clang sanitizer pass or with `make test K2_OPPO_PROBE=1`. The
# flag changes the Sink layout, so for the rest it is a whole-tree choice with its own object directory (host-build-oppo).
HOST_K2_OPPO_PROBE ?= $(K2_OPPO_PROBE)
HOST_CXXFLAGS  = -std=c++23 -Wall -Wextra -O0 -g -I$(INC_DIR) -Itests -I$(LFS_DIR) -I$(QR_DIR) -DK2_NET=$(HOST_K2_NET) -DK2_WEBUSB=$(HOST_K2_WEBUSB) -DK2_PDSTRESS=1 -DK2_PDLIMIT=1 -DK2_PDSPEC=1 -DK2_LOOPPROBE=1 -DK2_TWIN=1 -DK2_TWIN_IMPORT=1 -DK2_OPPO_PROBE=$(HOST_K2_OPPO_PROBE) -DK2_EEPROM_READ=1 -DK2_EEPROM_CAL_CLEAR=1 -DK2_EEPROM_WRITE=1 -DK2_DIAG_CMDS=1 -DK2_SPECROWS=$(HOST_K2_SPECROWS) -DK2_SCREENSHOT=$(HOST_K2_SCREENSHOT) -DK2_SELFTEST=1 -DK2_TRUNC_LOG=1 -DK2_LAB=1
ifneq ($(PRIV_DIR),)
HOST_CXXFLAGS += -I$(PRIV_DIR)
endif
TEST_CXX_LIB   = $(SRC_DIR)/ui/ui.cpp $(SRC_DIR)/ui/ui_hot.cpp $(SRC_DIR)/ui/ui_pages.cpp $(SRC_DIR)/ui/ui_detail.cpp $(SRC_DIR)/ui/capture.cpp tests/ui_stubs.cpp $(SRC_DIR)/ui/gfx.cpp $(SRC_DIR)/ui/rle565.cpp tests/fake_lcd.cpp $(SRC_DIR)/core/remote_proto.cpp $(SRC_DIR)/core/fmt.cpp $(SRC_DIR)/pd/pd.cpp $(SRC_DIR)/pd/pd_engine.cpp $(SRC_DIR)/pd/pd_ext.cpp $(SRC_DIR)/pd/pd_vdm.cpp $(SRC_DIR)/pd/usb_link.cpp $(SRC_DIR)/pd/pd_link.cpp $(SRC_DIR)/drivers/power_calc.cpp $(SRC_DIR)/drivers/adc_calc.cpp $(SRC_DIR)/fastcharge/fastcharge_classify.cpp $(SRC_DIR)/ui/ui_calc.cpp $(SRC_DIR)/drivers/buttons.cpp $(SRC_DIR)/ui/ui_layout.cpp $(SRC_DIR)/ui/ui_labels.cpp $(SRC_DIR)/ui/list_view.cpp $(SRC_DIR)/pd/pd_source.cpp $(SRC_DIR)/pd/pd_sink.cpp $(SRC_DIR)/pd/xiaomi_auth.cpp $(SRC_DIR)/pd/moto_auth.cpp $(SRC_DIR)/pd/vendor_auth.cpp $(SRC_DIR)/pd/pd_identify.cpp $(SRC_DIR)/pd/pd_probe.cpp $(SRC_DIR)/ui/ui_pdtrig.cpp $(SRC_DIR)/ui/ui_wizard.cpp $(SRC_DIR)/fastcharge/fc_engine.cpp $(SRC_DIR)/fastcharge/fc_scan.cpp $(SRC_DIR)/fastcharge/qc35.cpp $(SRC_DIR)/ui/text.cpp $(SRC_DIR)/pd/emrec.cpp $(SRC_DIR)/pd/emk_quirk.cpp $(SRC_DIR)/pd/emk_respond.cpp $(SRC_DIR)/pd/emk_learn.cpp $(SRC_DIR)/pd/cable_full.cpp $(SRC_DIR)/pd/emk_full.cpp $(SRC_DIR)/pd/emname.cpp $(SRC_DIR)/pd/emjson.cpp $(SRC_DIR)/ui/ui_widgets.cpp $(SRC_DIR)/ui/ui_widgets_cold.cpp $(SRC_DIR)/ui/ui_icons.cpp $(SRC_DIR)/ui/ui_match.cpp $(SRC_DIR)/ui/ui_lines.cpp $(SRC_DIR)/ui/ui_tools.cpp $(SRC_DIR)/ui/ui_emarker.cpp $(SRC_DIR)/ui/ui_connection_page.cpp $(SRC_DIR)/ui/ui_spoof.cpp $(SRC_DIR)/ui/ui_cards.cpp $(SRC_DIR)/pd/pdtrace.cpp $(SRC_DIR)/pd/pdtrace_link.cpp $(wildcard $(SRC_DIR)/ui/fonts/*.cpp)
TEST_CXX_SRCS  = $(wildcard tests/test_*.cpp)
ifneq ($(HOST_K2_SPECROWS),1)
TEST_CXX_SRCS := $(filter-out tests/test_spec_rows.cpp, $(TEST_CXX_SRCS))   # the per-transition rows' own tests: only the K2_SPECROWS=1 pass
endif
TEST_CXX_LIB  += tests/trunc_log.cpp tests/overlap_log.cpp $(SRC_DIR)/ui/orientation.cpp $(SRC_DIR)/core/shell.cpp $(SRC_DIR)/core/lab.cpp
TEST_CXX_LIB  += $(SRC_DIR)/pd/pd_reread.cpp $(SRC_DIR)/pd/power_cut.cpp $(SRC_DIR)/pd/pd_survey.cpp $(SRC_DIR)/core/held.cpp $(SRC_DIR)/pd/apple_readout.cpp
TEST_CXX_LIB  += $(SRC_DIR)/core/idle.cpp $(SRC_DIR)/core/strpack.cpp
ifeq ($(HOST_K2_OPPO_PROBE),1)
TEST_CXX_LIB  += $(SRC_DIR)/pd/oppo_probe.cpp
endif
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_viewport.cpp $(SRC_DIR)/core/logfmt.cpp $(SRC_DIR)/core/scratch.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/kit.cpp $(SRC_DIR)/ui/result_grid_row.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/run_view.cpp $(SRC_DIR)/ui/run_body.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/home_model.cpp $(SRC_DIR)/ui/home_cell.cpp $(SRC_DIR)/ui/home_proto.cpp $(SRC_DIR)/ui/home_cards.cpp $(SRC_DIR)/ui/ui_home.cpp
TEST_CXX_LIB  += $(SRC_DIR)/chargertest/report_card.cpp $(SRC_DIR)/chargertest/list_tag.cpp $(SRC_DIR)/chargertest/report_card_store.cpp $(SRC_DIR)/chargertest/charger_journal_core.cpp $(SRC_DIR)/chargertest/journal_stage.cpp $(SRC_DIR)/chargertest/spec_record.cpp
TEST_CXX_LIB  += $(SRC_DIR)/chargertest/provenance.cpp $(SRC_DIR)/chargertest/provenance_hw.cpp
TEST_CXX_LIB  += $(SRC_DIR)/chargertest/report_card_json.cpp $(SRC_DIR)/chargertest/result_layout.cpp $(SRC_DIR)/chargertest/step_label.cpp $(SRC_DIR)/core/fs.cpp
TEST_CXX_LIB  += $(SRC_DIR)/chargertest/sweep.cpp $(SRC_DIR)/chargertest/report_card_deep.cpp $(SRC_DIR)/chargertest/report_card_steps.cpp $(SRC_DIR)/core/ringlog.cpp
TEST_CXX_LIB  += $(SRC_DIR)/chargertest/charger_test.cpp $(SRC_DIR)/ui/ui_charger_test.cpp $(SRC_DIR)/ui/ui_cable_list.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/qr.cpp $(SRC_DIR)/ui/qrview.cpp $(SRC_DIR)/core/bootinfo.cpp $(SRC_DIR)/ui/bootscreen.cpp $(SRC_DIR)/ui/qrshare.cpp $(SRC_DIR)/ui/qrshare_records.cpp $(SRC_DIR)/ui/qrshare_link.cpp $(SRC_DIR)/ui/ui_share.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_twin.cpp $(SRC_DIR)/ui/ui_places.cpp $(SRC_DIR)/ui/ui_compat.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_pdstress.cpp
TEST_CXX_LIB  += $(SRC_DIR)/loopprobe/loop_probe.cpp
TEST_CXX_LIB  += $(SRC_DIR)/loopprobe/host_report.cpp $(SRC_DIR)/loopprobe/usb_fp.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_loop_probe.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_pdstress_page.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_pdspec.cpp $(SRC_DIR)/ui/ui_pdspec_page.cpp
TEST_CXX_LIB  += $(SRC_DIR)/pd/diag.cpp $(SRC_DIR)/pd/diag_screen.cpp $(SRC_DIR)/ui/ui_diagnosis.cpp
TEST_CXX_LIB  += $(SRC_DIR)/battery/battery.cpp $(SRC_DIR)/battery/battery_store.cpp $(SRC_DIR)/battery/battery_wire.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/battery_view.cpp $(SRC_DIR)/ui/ui_battery.cpp $(SRC_DIR)/ui/ui_guard.cpp
TEST_CXX_LIB  += $(SRC_DIR)/core/math_selftest.cpp $(SRC_DIR)/core/memstat.cpp
TEST_CXX_LIB  += $(SRC_DIR)/pd/pd_interrogate.cpp $(SRC_DIR)/pd/pd_ccmode.cpp
TEST_CXX_LIB  += $(SRC_DIR)/pd/pd_limiter.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/limit_rows.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_limit.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_trigger_page.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/ui_ct_settings.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/graphs_model.cpp $(SRC_DIR)/ui/ui_graphs.cpp
TEST_CXX_LIB  += $(SRC_DIR)/core/ripple.cpp $(SRC_DIR)/ui/ui_ripple.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/kit_hot.cpp $(SRC_DIR)/ui/ui_graphs_hot.cpp
TEST_CXX_LIB  += $(SRC_DIR)/pdspec/engine.cpp $(SRC_DIR)/pdstress/engine.cpp
TEST_CXX_LIB  += $(SRC_DIR)/pdspec/caps_rules.cpp
TEST_CXX_LIB  += $(SRC_DIR)/chargertest/oem_watts.cpp
TEST_CXX_LIB  += $(SRC_DIR)/chargertest/mi_unlock.cpp
TEST_CXX_LIB  += $(SRC_DIR)/core/packstore.cpp
TEST_CXX_LIB  += $(SRC_DIR)/core/mcu_heat.cpp $(SRC_DIR)/core/current_warn.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/twin_rows.cpp
TEST_CXX_LIB  += $(SRC_DIR)/ui/settings_set.cpp
TEST_CXX_LIB  += $(SRC_DIR)/core/change_events.cpp
TEST_CXX_LIB  += $(SRC_DIR)/core/device_serial.cpp
TEST_CXX_LIB  += $(SRC_DIR)/guard/guard.cpp $(SRC_DIR)/guard/supply.cpp $(SRC_DIR)/guard/guard_wire.cpp
# Test suites: most host tests are built as members of one binary per area (tools/test_suites.py). Parsing the shared headers is
# most of what a small test costs, so a suite parses and links them once; each member still runs in a process of its own (a fork)
# from fresh state. A new test_*.cpp needs no entry (it is then a binary of its own); add it here when it only needs the
# library. `make host-build/test_x && ./host-build/test_x` still builds any one alone, `./host-build/suite_pd test_pd_crc`
# runs some members. Not in a suite: tests with flags, sources or a link line of their own.
SUITES = core pd app spec ct remote ui_tools ui_pages ui_paint
SUITE_core = test_home_cell test_accp test_adc_calc test_afc test_ai_recog test_bootmode test_boottrace test_cc_probe test_current_warn test_device_serial \
    test_dpdm test_edge_guard test_eekeep test_eeprom_calc test_factory_wipe test_fastcharge_classify test_fault \
    test_fc_pd_exit test_fc_release test_fc_scan test_flash test_flash_map test_gap_meter test_hclk_div \
    test_hw_revision test_i2c_retry test_i2c_timing test_idle test_idle_cfg test_lab test_linefallback \
    test_load_guard test_logfmt test_loop_stats test_math_opt test_math_selftest test_mcu_heat test_memstat \
    test_mode_ram test_mpu_calc test_net_frame test_pc_link test_pc_prof test_power_calc test_qc test_qc35 \
    test_ra_probe test_rtdc_auth test_scan_pace test_shell test_stack_probe test_stop test_svooc_ceiling \
    test_svooc_run test_svooc_script test_svooc_wire test_systick test_tx_queue test_ufcs test_ufcs_diag \
    test_ufcs_frame test_ufcs_hs test_ufcs_probe test_ufcs_tune test_vbus_pulse test_vivo_frame test_vooc \
    test_vooc_decode test_wire_queue
SUITE_pd = test_apple_readout test_attach_pick test_attach_wait test_binlog test_boot_ra test_cable_fact test_cable_full test_cable_kelvin \
    test_cable_presence test_caps_ask test_caps_log_gate test_caps_sane test_cc_crossed test_ct_cable \
    test_dbg_stream test_emk_attached test_emk_full test_emk_learn test_emk_quirk test_emk_ra test_emk_retry test_emk_scan \
    test_emk_variant test_fusb_err test_handback test_link_guard test_loop_guard test_moto_auth test_pd \
    test_pd_ccmode test_pd_ccscan test_pd_contract test_pd_crc test_pd_diag test_pd_emarker_plan test_pd_engine \
    test_pd_ext test_pd_held test_pd_identify test_pd_interrogate test_pd_limiter test_pd_link test_pd_listen \
    test_pd_passive test_pd_phy test_pd_probe test_pd_reread test_pd_rescan test_pd_rxstamp test_pd_sink \
    test_pd_sink_getcap test_pd_sink_replies test_pd_sink_vendor test_pd_sink_xiaomi test_pd_survey test_pd_tabs \
    test_pd_trigger_prep test_pd_txok test_pd_vconn test_pd_vdm test_pd_verdict test_pd_version test_pdtrace \
    test_pdtrace_capread test_pdtrace_refusal test_pdtrace_retain test_power_cut test_power_source test_present_read test_ra_class \
    test_ra_guard test_rd_intent test_rdseek test_rescan_bridge test_trace_hid test_trace_stream test_vendor_auth \
    test_wait_plus test_xiaomi_auth
SUITE_app = test_battery test_battery_synth test_black_map test_blend test_bootinfo test_buttons test_cablepref test_capture \
    test_card_lock test_compat test_emjson test_emlib test_emrec test_flow_anim test_fmt test_font_decode test_fs \
    test_fs_maint test_fs_put test_graphs_model test_guard test_guard_supply test_home_cards \
    test_home_model test_home_proto test_host_report test_journal_stage test_kit test_lcd_timing test_lease \
    test_limit_rows test_list_view test_logring test_loop_probe test_lz test_offer_rows test_orientation \
    test_packstore test_page_arena test_paint_budget test_paint_meter test_pixel_sink test_qr test_qrshare \
    test_readout_fmt test_resume_text test_ringlog test_round test_scratch test_sniff_store test_store test_strpack \
    test_text test_trend test_twin_lib test_twin_predict test_twin_rows test_twin_usbdata test_ui_calc \
    test_ui_connection test_ui_emarker test_ui_emmenu test_ui_events test_ui_labels test_ui_layout test_ui_lines \
    test_ui_match test_ui_pdtrig test_ui_ring test_ui_row_fuzz test_ui_tools test_ui_trigger test_ui_wants \
    test_ui_widgets test_uiprefs test_usb_fp test_usb_link test_usb_webusb test_usbcfg test_value_edit test_vendors \
    test_virtual_button
SUITE_spec = test_edges test_pdspec_analyze test_pdspec_engine test_pdspec_judge test_pdspec_list_epoch test_pdspec_plan \
    test_pdspec_result test_pdspec_shape test_pdspec_toggle test_pdstress_digest test_pdstress_dist \
    test_pdstress_engine test_pdstress_journal test_pdstress_plan test_pdstress_result test_pdstress_score \
    test_pdstress_store test_prog_check test_prog_track test_smoothing test_spec_apdo test_spec_text test_spec_tool \
    test_stage_meter test_sweep test_transcap test_transcap_store
SUITE_ct = test_card_steps test_card_tone test_change_events test_charger_journal test_charger_test test_ct_band \
    test_fc_engine test_fc_ufcs test_fc_vivo test_frame_rx test_http_api test_list_tag test_mi_unlock test_oem_watts \
    test_overlap_guard test_pd_source test_pdtrace_link test_pdtrace_stamp test_provenance test_qrshare_link \
    test_qrshare_records test_qrview test_report_card test_report_card_deep test_report_card_delta \
    test_report_card_json test_report_card_remote test_report_card_store test_result_layout test_run_view \
    test_run_writes test_shell_toast test_shell_words test_spec_record test_step_label test_twin_live \
    test_twin_present test_twin_wire test_ui_cable_list test_ui_elem test_volume_budget test_web_card_golden
SUITE_remote = test_bootscreen test_bss_obj_zero test_capture_lock test_remote_proto test_remote_replies test_settings_set \
    test_theme test_ui_arena test_ui_battery test_ui_capture test_ui_compat test_ui_diagnosis test_ui_guard \
    test_ui_twin
SUITE_ui_tools = test_card_steps_render test_ui_cards test_ui_charger_test test_ui_ct_list_frame test_ui_loop_probe \
    test_ui_pdspec_session test_ui_pdspec_tool test_ui_pdstress test_ui_pdstress_page test_ui_qrtest test_ui_share \
    test_ui_wizard
SUITE_ui_pages = test_ripple test_ripple_lab test_ui_busy_reason test_ui_conn_flicker test_ui_connection_page test_ui_display \
    test_ui_flow_trend test_ui_graphs test_ui_heat test_ui_home test_ui_home_landscape test_ui_memory test_ui_pages \
    test_ui_readout_filter test_ui_session
SUITE_ui_paint = test_paint_more test_paint_survey test_ui_extremes test_ui_glyph_rotation test_ui_mockup test_ui_no_dashes \
    test_ui_no_truncation test_ui_overdraw test_ui_paint_census test_ui_paint_gate test_ui_perf \
    test_ui_prog_unify_mockups test_ui_redraw test_ui_rotation test_ui_toast_erase test_ui_update_budget
SUITE_MEMBERS  = $(foreach s,$(SUITES),$(SUITE_$(s)))
TEST_CXX_BINS  = $(patsubst tests/%.cpp, $(HOST_DIR)/%, $(filter-out $(SUITE_MEMBERS:%=tests/%.cpp), $(TEST_CXX_SRCS))) $(SUITES:%=$(HOST_DIR)/suite_%)

# Every library source is compiled once into $(HOST_DIR)/obj/<set>/<path>.o (with -MMD -MP
# dependency files) and each test only compiles its own .cpp and links the library. The library is a static
# archive of those objects (LIB_A): a test links only the members it references, so a link takes ~80 ms
# instead of ~300 ms and a binary 3-4 MB instead of 13 MB (289 binaries per object directory, three directories).
# Three objects stay plain on every link line: tests/ui_stubs.cpp (driver stand-ins with static constructors; the world
# tests link their own build of it instead), tests/trunc_log.cpp (defines k2_trunc_failures, which test_util.h only
# references weakly, and a weak reference never pulls an archive member) and tests/fake_lcd.cpp (the LCD seam of the UI
# tests). No archive member has a static constructor or overrides a weak symbol today; one that does must join them.
# Object sets stay separate where the flags differ: lib (default), scan (-DK2_HOST_PINS).
OBJ_DIR        = $(HOST_DIR)/obj
# The plain host pass checks for undefined behaviour (the flags are below, UBSAN_FLAGS); HOST_UBSAN=0 builds without.
HOST_UBSAN     ?= 1
# make does not see a change of flags. Every host object depends on a stamp named after the compilers, the flags and the Makefile
# lines that set host flags, so a new flag, a K2_ switch or a HOST_UBSAN flip rebuilds an existing directory. The other stamps go
# when one is made: flipping back rebuilds as well.
HOST_CFG      := $(HOST_CC) | $(HOST_CXX) | $(HOST_CFLAGS) | $(HOST_CXXFLAGS) | $(HOST_UBSAN)
HOST_STAMP    := $(HOST_DIR)/.cfg-$(word 1,$(shell { printf '%s\n' '$(subst ','"'"',$(HOST_CFG))'; grep -E '^[^#]*(HOST_[A-Z0-9_]+|UBSAN_[A-Z]+|NET_FLAGS) *[+:?]?=' Makefile; } | md5sum))
.NOTINTERMEDIATE: $(HOST_STAMP)
$(HOST_STAMP):
	@mkdir -p $(HOST_DIR) && rm -f $(HOST_DIR)/.cfg-* && touch $@
LIB_OBJS       = $(patsubst %.cpp, $(OBJ_DIR)/lib/%.o, $(TEST_CXX_LIB)) $(patsubst %.c, $(OBJ_DIR)/ext/%.o, $(LFS_SRCS)) $(patsubst %.c, $(OBJ_DIR)/ext/%.o, $(QR_SRCS))
# The QR generator is C as well, built the same way (its asserts off, as on the device).
HOST_QR_CMD    = $(HOST_CC) -c -O0 -g -w -DNDEBUG -DK2_QR_SLIM -MMD -MP -I$(QR_DIR) $< -o $@
# littlefs is third-party and the tests' slowest code (test_emlib lists and reads whole directories at capacity): -O2 there
# (49 s instead of 90 s for test_fill_to_capacity before its churn cut); the firmware's own code stays -O0 for the sanitizers and debuggers.
HOST_LFS_CMD   = $(HOST_CC) -c -O2 -g -w -MMD -MP -I$(INC_DIR) -I$(LFS_DIR) -include k2/core/lfs_cfg.h $< -o $@
$(OBJ_DIR)/ext/$(QR_DIR)/%.o: $(QR_DIR)/%.c $(HOST_STAMP)
	@$(call RUN,HOST_QR_CMD)
# littlefs is C: compiled with the host cc and linked into every test (a few unused functions are dropped).
$(OBJ_DIR)/ext/%.o: %.c include/k2/core/lfs_cfg.h $(HOST_STAMP)
	@$(call RUN,HOST_LFS_CMD)
SCAN_TEST_LIB  = $(SRC_DIR)/drivers/fusb302.cpp $(SRC_DIR)/drivers/fusb302_cold.cpp $(SRC_DIR)/pd/pdtrace.cpp $(SRC_DIR)/pd/pdtrace_link.cpp $(SRC_DIR)/pd/pd.cpp $(SRC_DIR)/pd/pd_engine.cpp $(SRC_DIR)/pd/pd_ext.cpp $(SRC_DIR)/pd/pd_vdm.cpp $(SRC_DIR)/pd/usb_link.cpp $(SRC_DIR)/pd/pd_sink.cpp $(SRC_DIR)/pd/xiaomi_auth.cpp $(SRC_DIR)/pd/moto_auth.cpp $(SRC_DIR)/pd/vendor_auth.cpp $(SRC_DIR)/pd/pd_identify.cpp $(SRC_DIR)/pd/pd_probe.cpp $(SRC_DIR)/pd/pd_source.cpp $(SRC_DIR)/pd/apple_readout.cpp
SCAN_TEST_LIB += $(SRC_DIR)/pd/pd_reread.cpp $(SRC_DIR)/pd/diag.cpp $(SRC_DIR)/core/strpack.cpp
SCAN_TEST_LIB += $(SRC_DIR)/core/survey.cpp $(SRC_DIR)/pd/pd_survey.cpp
SCAN_TEST_LIB += $(SRC_DIR)/core/port_cable.cpp $(SRC_DIR)/pd/emk_spoof.cpp $(SRC_DIR)/pd/emk_respond.cpp $(SRC_DIR)/pd/emk_quirk.cpp
SCAN_TEST_LIB += $(SRC_DIR)/pd/pd_interrogate.cpp
SCAN_TEST_LIB += $(SRC_DIR)/pd/pd_limiter.cpp
SCAN_TEST_LIB += $(SRC_DIR)/pd/cable_full.cpp $(SRC_DIR)/pd/emk_learn.cpp $(SRC_DIR)/pd/emrec.cpp $(SRC_DIR)/core/fmt.cpp
ifeq ($(HOST_K2_OPPO_PROBE),1)
SCAN_TEST_LIB += $(SRC_DIR)/pd/oppo_probe.cpp
endif
# Only the driver reaches a pin accessor: it is built with -DK2_HOST_PINS, the rest comes from the lib set.
SCAN_PINNED    = $(SRC_DIR)/drivers/fusb302.cpp $(SRC_DIR)/drivers/fusb302_cold.cpp
SCAN_OBJS      = $(SCAN_PINNED:%.cpp=$(OBJ_DIR)/scan/%.o) $(patsubst %.cpp, $(OBJ_DIR)/lib/%.o, $(filter-out $(SCAN_PINNED), $(SCAN_TEST_LIB)))

HOST_CXX_CMD   = $(HOST_CXX) $(HOST_CXXFLAGS) -MMD -MP -c $< -o $@
HOST_SCAN_CMD  = $(HOST_CXX) $(HOST_CXXFLAGS) -DK2_HOST_PINS -MMD -MP -c $< -o $@
$(OBJ_DIR)/lib/%.o: %.cpp $(HOST_STAMP)
	@$(call RUN,HOST_CXX_CMD)
$(OBJ_DIR)/scan/%.o: %.cpp $(HOST_STAMP)
	@$(call RUN,HOST_SCAN_CMD)
$(OBJ_DIR)/tests/%.o: tests/%.cpp $(HOST_STAMP)
	@$(call RUN,HOST_CXX_CMD)
# The suite source: written when a member, the generator or the member list (this Makefile) changed.
$(foreach s,$(SUITES),$(eval $(HOST_DIR)/gen/suite_$(s).cpp: $(SUITE_$(s):%=tests/%.cpp)))
$(HOST_DIR)/gen/suite_%.cpp: tools/test_suites.py Makefile
	@$(PYTHON) tools/test_suites.py $@ $(SUITE_$*)
$(OBJ_DIR)/tests/suite_%.o: $(HOST_DIR)/gen/suite_%.cpp $(HOST_STAMP)
	@$(call RUN,HOST_CXX_CMD)

# The plain host pass checks for undefined behaviour in the logic sources and the suites that test them, and for out-of-range indexing
# of std::array, std::span and std::string_view everywhere (_GLIBCXX_ASSERTIONS): a violation aborts the test. src/ui is most of the
# compile work and little arithmetic, so it stays plain here; make gate's sanitizer pass instruments the whole tree with its own flags
# (tools/static_check.sh, HOST_UBSAN=0).
ifeq ($(HOST_UBSAN),1)
HOST_CXXFLAGS += -D_GLIBCXX_ASSERTIONS -Wl,--no-as-needed -lubsan
UBSAN_FLAGS    = -fsanitize=undefined,float-divide-by-zero,float-cast-overflow -fno-sanitize=vptr -fno-sanitize-recover=all
UBSAN_OBJS     = $(filter-out $(OBJ_DIR)/lib/tests/% $(OBJ_DIR)/lib/$(SRC_DIR)/ui/%, $(patsubst %.cpp, $(OBJ_DIR)/lib/%.o, $(TEST_CXX_LIB)))
UBSAN_OBJS    += $(patsubst %, $(OBJ_DIR)/tests/suite_%.o, core pd spec ct) $(SCAN_OBJS)
$(UBSAN_OBJS): HOST_CXXFLAGS += $(UBSAN_FLAGS)
endif

# The fake panel and the text checkers see every pixel of every render test: -O2 there, as for littlefs. Test code only: the
# firmware's own sources stay -O0.
HARNESS_OBJS   = $(patsubst %, $(OBJ_DIR)/lib/tests/%.o, fake_lcd overlap_log trunc_log ui_stubs)
$(HARNESS_OBJS): HOST_CXXFLAGS += -O2

# The descriptor tests include src/drivers/usb_descriptors.cpp, which needs TinyUSB's headers.
USB_DESC_TESTS = test_usb_desc_hidonly test_usb_desc_net test_usb_desc_nonet test_usb_desc_shell test_usb_desc_webusb test_usb_desc_nowebusb test_usb_pma
$(patsubst %, $(OBJ_DIR)/tests/%.o, $(USB_DESC_TESTS)): HOST_CXXFLAGS += -isystem $(TUSB_DIR) -DCFG_TUSB_MCU=OPT_MCU_AT32F403A_407
$(OBJ_DIR)/tests/test_usb_desc_nonet.o: HOST_K2_NET = 0
$(OBJ_DIR)/tests/test_usb_desc_nowebusb.o: HOST_K2_WEBUSB = 0
$(OBJ_DIR)/tests/test_settings_rows0.o: HOST_K2_SCREENSHOT = 0

# The archive is rebuilt from scratch (ar rcs would keep a member whose source left TEST_CXX_LIB).
HOST_AR        ?= ar
LIB_PLAIN_OBJS = $(OBJ_DIR)/lib/tests/ui_stubs.o $(OBJ_DIR)/lib/tests/trunc_log.o $(OBJ_DIR)/lib/tests/fake_lcd.o
LIB_A          = $(OBJ_DIR)/libk2host.a
# The guard fails the build when a member gains a static constructor: nothing references such a member, so the linker would drop it.
# It looks for the _GLOBAL__sub_I_ initialiser, not .init_array: the sanitizers add their own module constructor to every object.
$(LIB_A): $(filter-out $(LIB_PLAIN_OBJS), $(LIB_OBJS))
	@for o in $^; do if nm $$o | grep -q _GLOBAL__sub_I_; then echo "$$o has a static constructor: add it to LIB_PLAIN_OBJS"; exit 1; fi; done
	@rm -f $@ && $(HOST_AR) rcs $@ $^
$(HOST_DIR)/%: $(OBJ_DIR)/tests/%.o $(LIB_PLAIN_OBJS) $(LIB_A)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@
$(HOST_DIR)/suite_%: $(OBJ_DIR)/tests/suite_%.o $(OBJ_DIR)/tests/suite_main.o $(LIB_PLAIN_OBJS) $(LIB_A)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The e-marker scan test runs the real src/drivers/fusb302.cpp against a fake chip, so it cannot share
# TEST_CXX_LIB (tests/ui_stubs.cpp stubs the fusb302 API); pins are logged via the K2_HOST_PINS seam.
$(OBJ_DIR)/tests/test_fusb302_scan.o: HOST_CXXFLAGS += -DK2_HOST_PINS
$(HOST_DIR)/test_fusb302_scan: $(OBJ_DIR)/tests/test_fusb302_scan.o $(SCAN_OBJS)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The power-monitor test runs the real src/drivers/power_monitor.cpp against a fake INA226 (tests/ui_stubs.cpp stubs power::).
$(HOST_DIR)/test_power_monitor: $(OBJ_DIR)/tests/test_power_monitor.o $(OBJ_DIR)/lib/$(SRC_DIR)/drivers/power_monitor.o $(OBJ_DIR)/lib/$(SRC_DIR)/drivers/power_calc.o
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The sniffer test includes the real src/fastcharge/dpsniff.cpp and src/drivers/mode_ram.cpp over its own register, line and clock fakes.
$(OBJ_DIR)/tests/test_dpsniff.o: HOST_CXXFLAGS += -DK2_HOST_PINS
$(HOST_DIR)/test_dpsniff: $(OBJ_DIR)/tests/test_dpsniff.o
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The PD world replay (tests/test_world_replay.cpp, docs/dev/TESTING.md "World replay") runs the real main loop, FUSB302 and
# power-monitor drivers and the whole UI against tests/world_sim.cpp. Its objects come FIRST on the link line: they are built
# with -DK2_HOST_PINS, so their copies of the inline pin accessors win over the lib set's. ui_stubs.cpp is rebuilt with
# -DK2_WORLD_STUBS (no clock, FUSB302, power, ADC or Rd-comeback stand-ins). The reboot world boots each life through the real
# PD half of boot() (src/core/boot_pd.cpp) and the real self-powered comeback (src/core/rd_comeback.cpp); the main loop runs the
# real HID-cable loop guard (src/core/loop_guard.cpp) on the world's aux rail and VBUS.
WORLD_CORE     = main_loop main_loop_cold boot_pd lim_comeback rd_comeback loop_guard survey
WORLD_COMMON   = $(WORLD_CORE:%=$(OBJ_DIR)/world/$(SRC_DIR)/core/%.o) $(SCAN_PINNED:%.cpp=$(OBJ_DIR)/scan/%.o)
WORLD_COMMON  += $(patsubst %, $(OBJ_DIR)/lib/$(SRC_DIR)/drivers/%.o, power_monitor accelerometer)
WORLD_OBJS     = $(patsubst %, $(OBJ_DIR)/world/tests/%.o, test_world_replay world_sim ui_stubs) $(WORLD_COMMON)
HOST_WORLD_CMD = $(HOST_CXX) $(HOST_CXXFLAGS) -DK2_HOST_PINS -DK2_WORLD_STUBS -MMD -MP -c $< -o $@
$(OBJ_DIR)/world/%.o: %.cpp $(HOST_STAMP)
	@$(call RUN,HOST_WORLD_CMD)
$(HOST_DIR)/test_world_replay: $(WORLD_OBJS) $(filter-out $(OBJ_DIR)/lib/tests/ui_stubs.o, $(LIB_PLAIN_OBJS)) $(LIB_A)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The SuperVOOC world (tests/test_world_svooc.cpp): the same world plus the real trigger glue (src/fastcharge/svooc_trig.cpp)
# against the adapter, line and interrupt model in tests/world_svooc.cpp. Built with -DK2_WORLD_SVOOC, which drops the world's
# and ui_stubs' stand-ins for the trigger hooks (fctrig, shell_hw, link) that tests/world_svooc.cpp provides instead.
WSVOOC_OBJS    = $(patsubst %, $(OBJ_DIR)/wsvooc/%.o, tests/test_world_svooc tests/world_svooc tests/world_sim tests/ui_stubs $(SRC_DIR)/fastcharge/svooc_trig) $(WORLD_COMMON)
HOST_WSVOOC_CMD = $(HOST_CXX) $(HOST_CXXFLAGS) -DK2_HOST_PINS -DK2_WORLD_STUBS -DK2_WORLD_SVOOC -MMD -MP -c $< -o $@
$(OBJ_DIR)/wsvooc/%.o: %.cpp $(HOST_STAMP)
	@$(call RUN,HOST_WSVOOC_CMD)
$(HOST_DIR)/test_world_svooc: $(WSVOOC_OBJS) $(filter-out $(OBJ_DIR)/lib/tests/ui_stubs.o, $(LIB_PLAIN_OBJS)) $(LIB_A)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The OPPO lab probe's own tests (K2_OPPO_PROBE=1, off by default): the flag changes the Sink layout, so the
# sources it reaches are an object set of their own, first on the link line. The flag's two tests in test_remote_proto and test_fusb302_scan run in the sanitizer pass of
# make gate, whose whole tree is built with it (tools/static_check.sh).
OPPO_TESTS     = test_oppo_probe test_pd_sink_oppo
OPPO_OBJS      = $(patsubst %.cpp, $(OBJ_DIR)/oppo/%.o, $(SRC_DIR)/pd/oppo_probe.cpp $(SRC_DIR)/pd/pd_sink.cpp)
$(OBJ_DIR)/oppo/%.o: HOST_K2_OPPO_PROBE = 1
$(OBJ_DIR)/oppo/%.o: %.cpp $(HOST_STAMP)
	@$(call RUN,HOST_CXX_CMD)
$(OPPO_TESTS:%=$(HOST_DIR)/%): $(HOST_DIR)/%: $(OBJ_DIR)/oppo/tests/%.o $(OPPO_OBJS) $(LIB_PLAIN_OBJS) $(LIB_A)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The spoof state test uses its fake receive/transmit hook, not the UI driver's stand-ins.
$(HOST_DIR)/test_emk_spoof: $(OBJ_DIR)/tests/test_emk_spoof.o $(patsubst %.cpp, $(OBJ_DIR)/lib/%.o, src/pd/emk_spoof.cpp src/pd/emk_quirk.cpp src/pd/emk_full.cpp src/pd/emk_respond.cpp src/pd/emrec.cpp src/pd/xiaomi_auth.cpp src/core/fmt.cpp src/core/strpack.cpp)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The real accelerometer driver runs against this test's fake INA-bus transport.
$(HOST_DIR)/test_accelerometer: $(OBJ_DIR)/tests/test_accelerometer.o $(OBJ_DIR)/lib/src/drivers/accelerometer.o $(OBJ_DIR)/lib/src/ui/orientation.o
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@

# The DHCP/ARP test runs the real src/net/net.cpp, lwIP and TinyUSB dhserver on the host with a fake USB
# side. lwIP is C, so each source is compiled with the host cc first and linked into the C++ test.
NETTEST_C      = $(LWIP_SRCS) $(TUSB_NET_SRCS)
NETTEST_OBJS   = $(patsubst %.c, $(HOST_DIR)/nettest/%.o, $(NETTEST_C))
NET_FLAGS      = -I$(LWIP_DIR)/include -I$(TUSB_NET_DIR) -isystem $(TUSB_DIR) -DCFG_TUSB_MCU=OPT_MCU_AT32F403A_407
HOST_NETC_CMD  = $(HOST_CC) -c -O0 -g -w -MMD -MP -I$(INC_DIR) -I$(LWIP_DIR)/include -I$(TUSB_NET_DIR) $< -o $@
$(HOST_DIR)/nettest/%.o: %.c include/lwipopts.h $(HOST_STAMP)
	@$(call RUN,HOST_NETC_CMD)
$(OBJ_DIR)/tests/test_net_dhcp.o $(OBJ_DIR)/net/net.o: HOST_CXXFLAGS += $(NET_FLAGS)
$(OBJ_DIR)/net/net.o: $(SRC_DIR)/net/net.cpp $(HOST_STAMP)
	@$(call RUN,HOST_CXX_CMD)
$(OBJ_DIR)/net/mode_ram.o: $(SRC_DIR)/drivers/mode_ram.cpp $(HOST_STAMP)
	@$(call RUN,HOST_CXX_CMD)
$(HOST_DIR)/test_net_dhcp: $(OBJ_DIR)/tests/test_net_dhcp.o $(OBJ_DIR)/net/net.o $(OBJ_DIR)/net/mode_ram.o $(NETTEST_OBJS)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -Wl,--wrap=udp_sendto -o $@

# The Black Box diagnosis as a host tool (tools/pd_trace.py diagnose runs it): the device's own analyser
# (src/pd/diag.cpp) fed from a saved capture, so there is no second analyser in Python.
BBDIAG_OBJS    = $(patsubst %.cpp, $(OBJ_DIR)/lib/%.o, $(SRC_DIR)/pd/diag.cpp $(SRC_DIR)/pd/pdtrace_link.cpp $(SRC_DIR)/pd/pd.cpp $(SRC_DIR)/core/strpack.cpp)
$(OBJ_DIR)/tools/%.o: tools/%.cpp $(HOST_STAMP)
	@$(call RUN,HOST_CXX_CMD)
$(HOST_DIR)/bbdiag: $(OBJ_DIR)/tools/bbdiag.o $(BBDIAG_OBJS)
	@$(HOST_CXX) $(HOST_CXXFLAGS) $^ -o $@
.PHONY: bbdiag
bbdiag: $(HOST_DIR)/bbdiag
# An old backup's littlefs volume, listed and extracted read-only (tools/charger_import.py --journal reads its /jr files).
$(HOST_DIR)/lfs_extract: tools/lfs_extract.c $(LFS_SRCS)
	@mkdir -p $(HOST_DIR)
	@$(HOST_CC) -std=c11 -Wall -Wextra -Wno-unused-parameter -O1 -I$(LFS_DIR) -DLFS_NO_DEBUG -DLFS_NO_WARN -DLFS_NO_ERROR $^ -o $@

-include $(shell find $(HOST_DIR)/obj $(HOST_DIR)/nettest -name '*.d' 2>/dev/null)

# Test run step: one stamp per binary, so tests run in parallel under `make -jN test` and an
# unchanged test is not re-run. Output is grouped per test (-Otarget) and a failure stops make.
# C++ tests share no state except K2_DUMP files, which only the Python suites read afterwards.
.SECONDARY:
.PHONY: test-run test-py
TEST_ALL_BINS  = $(TEST_BINS) $(TEST_CXX_BINS)
# Hang guard per test binary: a test that runs longer is killed and named (exit 124). The slowest one, test_emlib under the
# sanitizers with three gates sharing the CPU, took about 6 min on 2026-11-18.
K2_TEST_TIMEOUT ?= 1200
# K2_TEST_QUICK=1 (only make gate-quick sets it) narrows the wide sweeps and render matrices (tests/tier.hpp), with stamps of its own.
RUN_DIR        = $(HOST_DIR)/run$(if $(K2_TEST_QUICK),-quick)
TEST_STAMPS    = $(patsubst $(HOST_DIR)/%, $(RUN_DIR)/%.ok, $(TEST_ALL_BINS))
$(RUN_DIR)/%.ok: $(HOST_DIR)/%
	@mkdir -p $(dir $@)
	@K2_DUMP=$(HOST_DIR) timeout -k 10 $(K2_TEST_TIMEOUT) $< && touch $@ || { rc=$$?; [ $$rc -eq 124 ] && echo "*** $< hung: killed after $(K2_TEST_TIMEOUT) s (K2_TEST_TIMEOUT)"; exit $$rc; }
# The littlefs suites run again on an unmapped RAM disk (K2_LFS_UNMAPPED=1): the read-callback path of the K2 littlefs patch
# (third_party/littlefs/K2_PATCHES.md); the plain run is the mapped path, as on the K2.
LFS_UNMAPPED_TESTS = test_fs test_fs_put test_fs_maint test_packstore test_charger_journal test_run_writes test_volume_budget test_report_card_store
LFS_UNMAPPED_LOST = $(filter-out $(SUITE_MEMBERS),$(LFS_UNMAPPED_TESTS))
ifneq ($(strip $(LFS_UNMAPPED_LOST)),)
$(error LFS_UNMAPPED_TESTS: $(strip $(LFS_UNMAPPED_LOST)) in no SUITE_ list, so its unmapped run would be lost)
endif
LFS_UNMAPPED_SUITES = $(foreach s,$(SUITES),$(if $(filter $(LFS_UNMAPPED_TESTS),$(SUITE_$(s))),suite_$(s)))
TEST_STAMPS   += $(patsubst %, $(RUN_DIR)/%.unmapped.ok, $(LFS_UNMAPPED_SUITES))
$(RUN_DIR)/%.unmapped.ok: $(HOST_DIR)/%
	@mkdir -p $(dir $@)
	@K2_LFS_UNMAPPED=1 K2_DUMP=$(HOST_DIR) timeout -k 10 $(K2_TEST_TIMEOUT) $< $(filter $(LFS_UNMAPPED_TESTS),$(SUITE_$(*:suite_%=%))) && touch $@ || { rc=$$?; [ $$rc -eq 124 ] && echo "*** $< (unmapped) hung: killed after $(K2_TEST_TIMEOUT) s (K2_TEST_TIMEOUT)"; exit $$rc; }
test-run: $(TEST_STAMPS)
	@$(COMPDB)
# The node web tests. The browser ones drive a headless Chrome whose waits can time out on a loaded CI runner: on CI (CI set)
# they get up to 3 tries; locally one. They share one process and one Chrome (tests/support/chrome.mjs): starting Chrome costs
# more work than most of them do with it. tests/support/one_process.mjs keeps one file from ending that process with success.
NODE_TESTS = tests/test_k2guard.mjs tests/test_k2proto.mjs tests/test_cable_kelvin.mjs tests/test_charger_answers.mjs tests/test_webbusy.mjs tests/test_k2boot.mjs tests/test_flasher_page.mjs tests/test_cardpage.mjs tests/test_recordspage.mjs tests/test_dataframes.mjs tests/test_ctgrid.mjs tests/test_k2kit.mjs tests/test_k2tools.mjs tests/test_k2term.mjs tests/test_report.mjs tests/test_cardsteps.mjs tests/test_transcap_js.mjs tests/test_webcard.mjs tests/test_chargerfile.mjs tests/test_charger_submission.mjs tests/test_rig_web.mjs tests/test_rig_sim.mjs tests/test_k2multi.mjs tests/test_k2split.mjs tests/test_k2scope.mjs tests/test_one_process.mjs
NODE_BROWSER_TESTS = tests/test_ctpage.mjs tests/test_answerspage.mjs tests/test_webbusy_page.mjs tests/test_mempage.mjs tests/test_k2pages.mjs tests/test_termpage.mjs tests/test_weblayout.mjs tests/test_reportpage.mjs tests/test_dashreport.mjs tests/test_webparity.mjs tests/test_chargerspage.mjs tests/test_publishpage.mjs tests/test_ctlayout.mjs tests/test_librarypage.mjs tests/test_webrelay.mjs tests/test_webdisconnect.mjs tests/test_linkparts.mjs tests/test_k2multi_page.mjs tests/test_k2split_page.mjs tests/test_rig_page.mjs tests/test_k2guardpage.mjs
# The modules whose tests are top-level functions: tools/py_tests.py (unittest) sees none of them, pytest runs them.
PYTEST_TESTS = tests/test_charger_summary.py tests/test_pd_version.py tests/test_proto_lab.py tests/test_report_card_py.py tests/test_sniff_stream.py
# The Python modules and the web tests run beside each other under -j (make test always has it, K2_J). The web tests need
# nothing from the host build, so they start at once; the Python modules read the K2_DUMP files of the C++ tests. The gate
# runs test-host beside its other steps and node-tests alone: the web tests have wall-clock waits that a full machine misses.
# tests/test_gate_runs_tests.py fails when a test is in none of these lists.
.PHONY: py-unit py-pytest node-tests test-host
test-host: py-unit py-pytest
test-py: test-host node-tests
py-unit py-pytest: test-run $(HOST_DIR)/bbdiag
py-unit:
	@K2_DEVICE=any $(PYTHON) tools/py_tests.py -s tests -j $(K2_J)
py-pytest:
	@K2_DEVICE=any python3 -m pytest -q $(PYTEST_TESTS)
node-tests:
	# --test-timeout is only a hang guard: the functional node rigs disable their own wall-clock watchdogs
	# (count work, not time), so a rig that stops replying would otherwise hang `make gate` forever. 10 min is
	# far beyond any load-induced slowness of these tests, so the guard itself cannot flake.
	@if command -v node >/dev/null 2>&1; then \
	  node --test --test-timeout=600000 $(NODE_TESTS) || exit 1; \
	  tries=1; [ -n "$$CI" ] && tries=3; n=1; \
	  until node --import ./tests/support/one_process.mjs --test --test-isolation=none --test-timeout=600000 $(NODE_BROWSER_TESTS); do \
	    [ $$n -ge $$tries ] && exit 1; n=$$((n + 1)); echo "browser tests failed: try $$n of $$tries (CI)"; \
	  done; \
	else echo "node not found: skipping node tests"; fi
test: test-py

# The second host pass: the whole tree with the per-transition list of the PD spec section built in (K2_SPECROWS=1), in its own
# object directory (a flag that changes struct layouts cannot share objects with the default pass). C++ tests only: the Python
# suites run once, in test-py, and compile what they need themselves.
.PHONY: test-specrows
test-specrows:
	@$(MAKE) test-run HOST_K2_SPECROWS=1 HOST_DIR=host-build-rows$(if $(filter 1,$(HOST_K2_OPPO_PROBE)),-oppo)

# WebHID dashboard (tools/web/k2.html): WebHID needs a secure context, and http://localhost counts as one.
WEB_PORT ?= 8765
web:
	@echo "Open http://localhost:$(WEB_PORT)/k2.html in Chrome or Edge (Ctrl-C stops the server)"
	@(sleep 1; xdg-open http://localhost:$(WEB_PORT)/k2.html >/dev/null 2>&1 || true) &
	@python3 -m http.server --bind 127.0.0.1 -d tools/web $(WEB_PORT)

# k2.html and k2multi.html embed tools/web/k2proto.js and more; run this after editing one of those sources.
web-sync:
	@python3 tools/web/sync_proto.py

# WebHID firmware flasher (webhid-flasher/index.html): staged with tools/web/k2proto.js and the K2Kit style
# tools/web/k2kit.css next to it, the layout .github/workflows/pages.yml publishes; nothing is tracked twice.
webhid:
	@mkdir -p $(BUILD_DIR)/webhid
	@cp webhid-flasher/index.html webhid-flasher/k2boot.js tools/web/k2proto.js tools/web/k2kit.css tools/web/k2.html tools/web/k2multi.html $(BUILD_DIR)/webhid/
	@echo "Open http://localhost:$(WEB_PORT)/ in Chrome or Edge (Ctrl-C stops the server)"
	@(sleep 1; xdg-open http://localhost:$(WEB_PORT)/ >/dev/null 2>&1 || true) &
	@python3 -m http.server --bind 127.0.0.1 -d $(BUILD_DIR)/webhid $(WEB_PORT)

# The whole GitHub Pages site: .github/workflows/pages.yml builds the firmware, then runs this very target with
# SITE_DIR=_site, so the workflow and a local run cannot drift. Layout: the flasher at the root, the dashboard
# (tools/web/k2.html, the WebUSB landing page the K2 announces) as k2.html beside it with k2multi.html, docs/site/ copied over it
# (the results viewer at /r/, the chargers page at /chargers/ with the $(CHARGER_DATA) files), and, when $(BUILD_DIR)/open_k2.k2 exists, fw/open_k2.k2 + fw/latest.json (tools/stage_fw.py;
# the flasher's "Latest build" row reads them). Without a build the site is staged without fw/ and the row stays hidden.
# Open http://localhost:$(WEB_PORT)/r/#<link> to try a K2 results link.
SITE_DIR ?= $(BUILD_DIR)/site
# /chargers/: one charger per <slug>/charger.json (tools/web/chargerfile.js); tools/charger_index.py stages them with the slug list.
CHARGER_DATA ?= docs/charger-tests
.PHONY: site
site:
	@rm -rf $(SITE_DIR)
	@mkdir -p $(SITE_DIR)
	@cp webhid-flasher/index.html webhid-flasher/k2boot.js tools/web/k2proto.js $(SITE_DIR)/
	@cp tools/web/k2kit.js tools/web/k2kit.css tools/web/k2report.js tools/web/k2report.css tools/web/k2history.js tools/web/ctgrid.js tools/web/cardsteps.js $(SITE_DIR)/
	@cp tools/web/k2.html tools/web/k2multi.html $(SITE_DIR)/
	@cp -r docs/site/. $(SITE_DIR)/
	@$(PYTHON) tools/charger_index.py --data $(CHARGER_DATA) --out $(SITE_DIR)/chargers
	@$(PYTHON) tools/stage_fw.py --build $(BUILD_DIR) --out $(SITE_DIR) --optional
	@echo "Staged in $(SITE_DIR) (serve it: python3 -m http.server -d $(SITE_DIR) $(WEB_PORT))"

# Host Flashing Targets (Requires physical tester in DFU mode)
probe:
	@$(PYTHON) tools/k2_flasher.py probe

flash: $(BUILD_DIR)/$(TARGET).k2
	@$(PYTHON) tools/k2_flasher.py flash $< --auto-dfu $(FLASH_ARGS)

reboot:
	@$(PYTHON) tools/k2_flasher.py reboot

# Docker Targets
docker-image:
	docker build -t $(DOCKER_IMG) .

# Runs as the host uid so build/ stays owned by the caller (a root-owned build/ breaks later host runs).
# --init: tini is PID 1 and forwards SIGTERM/SIGINT, so stopping the host side stops the container. Without it make runs as
# PID 1, which ignores SIGTERM, and a cancelled build or gate kept running in the background until it finished on its own.
DOCKER_PRIV_MOUNT :=
ifeq ($(wildcard $(CURDIR)/priv/xiaomi_keys_priv.h),)
ifneq ($(PRIV_DIR),)
DOCKER_PRIV_MOUNT := -v $(PRIV_DIR):/workspace/priv:ro
endif
endif
DOCKER_RUN = docker run --rm --init --cpus=$(K2_J) --user $(shell id -u):$(shell id -g) -v $(CURDIR):/workspace $(DOCKER_PRIV_MOUNT) -w /workspace

# Code navigation: the ARM compiler's system include directories, copied out of the build image into
# $(NAV_DIR)/root (dirs.txt lists them, as paths inside the image) so clangd on the host finds <cstdint> and the
# rest of newlib / libstdc++ (tools/compdb.py adds them to the firmware entries). Done once, by the first docker-build
# (a failure only costs the std headers); `make nav-headers` redoes it after a toolchain image change.
$(NAV_DIR)/dirs.txt:
	-@rm -rf $(NAV_DIR) && mkdir -p $(NAV_DIR)/root \
	  && $(DOCKER_RUN) $(DOCKER_IMG) sh -c 'arm-none-eabi-g++ $(ARCH_FLAGS) -std=c++23 -x c++ -E -v /dev/null 2>&1 | sed -n "/^#include <...>/,/^End of search/p" | grep "^ /" | while read p; do realpath "$$p"; done' > $(NAV_DIR)/dirs.tmp \
	  && $(DOCKER_RUN) $(DOCKER_IMG) sh -c 'cd / && tar -cf - $$(sed "s|^/||" /workspace/$(NAV_DIR)/dirs.tmp)' | tar -C $(NAV_DIR)/root -xf - \
	  && mv $(NAV_DIR)/dirs.tmp $@ && echo "  NAV   $(NAV_DIR) (ARM system headers for clangd)"

nav-headers:
	@rm -rf $(NAV_DIR)
	@$(MAKE) --no-print-directory $(NAV_DIR)/dirs.txt
	@$(COMPDB)

docker-build: | $(NAV_DIR)/dirs.txt
	$(DOCKER_RUN) $(DOCKER_IMG) make K2_GIT=$(K2_GIT) K2_FW_VERSION=$(K2_FW_VERSION) K2_WERROR=$(K2_WERROR) K2_NET=$(K2_NET) K2_WEBUSB=$(K2_WEBUSB) K2_PDSTRESS=$(K2_PDSTRESS) K2_PDLIMIT=$(K2_PDLIMIT) K2_PDSPEC=$(K2_PDSPEC) K2_LOOPPROBE=$(K2_LOOPPROBE) K2_TWIN=$(K2_TWIN) K2_TWIN_IMPORT=$(K2_TWIN_IMPORT) K2_OPPO_PROBE=$(K2_OPPO_PROBE) K2_EEPROM_READ=$(K2_EEPROM_READ) K2_EEPROM_CAL_CLEAR=$(K2_EEPROM_CAL_CLEAR) K2_EEPROM_WRITE=$(K2_EEPROM_WRITE) K2_DIAG_CMDS=$(K2_DIAG_CMDS) K2_SPECROWS=$(K2_SPECROWS) K2_SCREENSHOT=$(K2_SCREENSHOT) K2_HOST_REPORT=$(K2_HOST_REPORT) K2_HOT_BLOCK=$(K2_HOT_BLOCK) K2_OUTLINE=$(K2_OUTLINE) K2_STACKPROBE=$(K2_STACKPROBE) K2_PCPROF=$(K2_PCPROF) K2_SELFTEST=$(K2_SELFTEST) K2_ZW_REF=$(K2_ZW_REF) K2_LAB=$(K2_LAB) K2_LINK_LD=$(K2_LINK_LD) BUILD_DIR=$(BUILD_DIR) K2_HOST_ROOT=$(CURDIR) $(foreach v,EXTRA_CFLAGS EXTRA_LDFLAGS,$(if $(filter command line,$(origin $(v))),$(v)='$($(v))'))

# The Xiaomi auth host test in the builder image (its g++ 14), in its own host-build dir: release.yml runs it to prove the
# key table in priv/ arrived intact (with priv/xiaomi_vectors_priv.h the digests must match) without a host compiler.
# -B: a swapped or removed priv/ header did not always rebuild the incremental test object, so it always rebuilds.
docker-test-xiaomi:
	$(DOCKER_RUN) $(DOCKER_IMG) sh -c 'make -B HOST_DIR=host-build-docker host-build-docker/test_xiaomi_auth && ./host-build-docker/test_xiaomi_auth'

docker-test-moto:
	$(DOCKER_RUN) $(DOCKER_IMG) sh -c 'make -B HOST_DIR=host-build-docker host-build-docker/test_moto_auth && ./host-build-docker/test_moto_auth'

docker-flash:
	docker run --rm --init --privileged -v $(CURDIR):/workspace -v /dev:/dev $(DOCKER_IMG) make flash

# The full gate, about once per version bump: gate-quick's steps with the wide test sweeps, the clang sanitizers, the
# K2_SELFTEST=1 and K2_WEBUSB=0 images (tools/gate.py FULL_ONLY).
gate:
	@$(PYTHON) tools/gate.py

# Pre-release full gate: gcc+clang sanitizers, specrows, variant builds, static analysers, perf.
hard-gate:
	@$(PYTHON) tools/gate.py --hard

# The gate of a batch of branches, before main, a flash or a push: -Werror build, bootloader invariants, stack, map, hot
# block, boot emulator, command ids, strings, doc links, quirk guards, C++, Python and web tests, size report.
gate-quick:
	@$(PYTHON) tools/gate.py --quick

# Pre-release flow: make gate (it builds build-selftest/ too) -> flash build-selftest/open_k2.k2 -> make perf-check -> flash
# build/open_k2.k2 back. The selftest is not in the shipping image, so on it the perf step reports SKIPPED. The perf step only
# looks at the build that is on the K2 already (its fw= must equal build/'s version, which the selftest image shares), so after
# a flash this runs just that step (on-device selftest vs tools/perf_baseline.json, 3 runs). perf-baseline re-takes the
# baseline (5 runs, minimum) from a K2 that runs the selftest image of this tree. Both take the device lock.
.PHONY: perf-check perf-baseline
# Boots build/open_k2.elf in the CPU emulator of the builder image (gate step "boot"); make docker-build first.
boot-emu:
	docker run --rm --init -v $(CURDIR):/workspace:ro -w /workspace $(DOCKER_IMG) python3 tools/boot_emu.py $(BUILD_DIR)/open_k2.elf $(BOOT_ARGS)

perf-check:
	@$(PYTHON) tools/gate.py --perf-only

perf-baseline:
	@$(PYTHON) tools/gate.py --perf-baseline $(if $(CHECKS),--checks=$(CHECKS))

# Gate, then flash and exercise the device (hands-free, read-only plus page navigation).
smoke: gate
	@$(PYTHON) tools/hw_smoke.py

# Worst-case stack per entry point from the call graph every build writes (build/cg + the non-LTO .ci files):
# the main-loop chain with every frame (page virtuals and list rows followed), each ISR, the largest frames.
# Run `make docker-build` first. Extra options: make stack-report STACK_ARGS="--root k2_fault_main --top 20".
# A charger-test run (its page only, no presses): STACK_ARGS="--scenario charger-test"; the deepest chain through a
# function: STACK_ARGS="--scenario charger-test --via ChargerTestSession::phase".
stack-report:
	@$(PYTHON) tools/stack_depth.py --build $(BUILD_DIR) $(STACK_ARGS)

# Image size tracking (tools/size_track.py): snapshot the build, explain the size change against HEAD's snapshot
# (functions, inlining, clones, files, objects). size-hook installs the post-commit hook (shared by all worktrees).
.PHONY: size-track size-hook commit-msg-hook
size-track:
	@$(PYTHON) tools/size_track.py diff --build $(BUILD_DIR)
size-hook:
	@hook=$$(git rev-parse --git-common-dir)/hooks/post-commit; \
	if [ -e "$$hook" ] && ! cmp -s "$$hook" tools/hooks/post-commit; then echo "$$hook exists and differs: not replaced"; exit 1; fi; \
	cp tools/hooks/post-commit "$$hook" && chmod +x "$$hook" && echo "installed $$hook"
commit-msg-hook:
	@hook=$$(git rev-parse --git-common-dir)/hooks/commit-msg; \
	if [ -e "$$hook" ] && ! cmp -s "$$hook" tools/hooks/commit-msg; then echo "$$hook exists and differs: not replaced"; exit 1; fi; \
	cp tools/hooks/commit-msg "$$hook" && chmod +x "$$hook" && echo "installed $$hook"
