# Builds the relift C runtime per layer and links the layers: core (no guest
# OS, no guest CPU), cpus/arm64 (the ARM64 lifted-code ABI), cpus/sm83 (the
# SM83 lifted-code ABI), cpus/z80 (the Z80 lifted-code ABI), cpus/m68k (the 68000 lifted-code ABI), cpus/mos6502 (the 6502 family lifted-code ABI), cpus/x86 (the IA-32 lifted-code ABI), cpus/x64 (the x86-64 lifted-code ABI), cpus/arm32 (the ARMv4T lifted-code ABI), cpus/mips (the VR4300 lifted-code ABI), cpus/rsp (the RSP lifted-code ABI and its run), guests/switch (Horizon), guests/gb (the Game Boy
# memory map, over the core only), guests/gba (the Game Boy Advance machine and BIOS, over the core only) and
# guests/gba/run (the GBA program: the machine under the ARMv4T layer), guests/n64 (the Nintendo 64 machine, over the core
# only), guests/n64/run (the N64 program: the machine under the VR4300 and RSP layers), guests/gc (the GameCube machine, over the core only), guests/gc/run (the GameCube program: the machine under the PowerPC layer), guests/nds (the Nintendo DS
# machine, over the core and the ARM32 layer) and guests/nds/run (the NDS program: both CPUs on the machine). Each layer
# compiles with only its own include paths and those of
# the layers below it, so core cannot include a CPU or guest header. relift
# drives real builds later; this is for development and CI.
#
#   make                       clang, host target, into build/host
#   make test                  build and run every layer's tests
#   make charter               check that core names no guest and no CPU
#   make AUDIO=real BUILD=build/audio   also build runtime/host (SDL3 output and libopus decoding;
#                              needs pkg-config packages sdl3 and opus). The default is the null
#                              output and the stub decoder, with no extra dependency.
#   make VIDEO=sdl3 BUILD=build/video   also build the SDL3 window backend (runtime/host/window_sdl3.c;
#                              needs pkg-config package sdl3). The default has no window backend:
#                              runs are headless and Vulkan presents to headless surfaces.
#   make vk-present            run the synthetic Vulkan program (a window with VIDEO=sdl3 and a display)
#   make gdb-test              check the gdb frame filter and the GDB server (skip without gdb)
#   make host-check            compile every desktop host/*.c with its SDL3 and opus flags (as VIDEO=sdl3
#                              AUDIO=real build them), so a break in a backend shows without a game build
#   make sched-bench           run the device scheduler microbenchmark
#   make libs                  only the libraries (static, shared and per layer), no tests: the
#                              build for TARGET=x86_64-windows-gnu or aarch64-windows-gnu, whose
#                              tests are POSIX programs
#   make portable              only crash_test, fiber_tests and sched_bench: they link just the
#                              host-portable part of the core, so they also build for Windows
#                              (TARGET=x86_64-windows-gnu or aarch64-windows-gnu)
#   make CC="zig cc" AR="zig ar" TARGET=aarch64-macos BUILD=build/mac
#
# Apple targets link MoltenVK directly (no Vulkan loader, so nothing is
# loaded at run time and iOS stays possible): MOLTENVK_DIR is a directory
# with lib/libMoltenVK.dylib, by default Homebrew's molten-vk. Without one
# the runtime looks for a loader at run time, as on other hosts.
#
# TARGET is passed as -target; leave it empty for the compiler's default.

ifeq ($(origin CC),default)
CC := clang
endif
AR ?= ar
PYTHON ?= python3
BUILD ?= build/host
TARGET ?=
OPT ?= -O2
AUDIO ?= null
VIDEO ?= none
SPIRV_TOOLS ?= 0
ifeq ($(SPIRV_TOOLS),1)
ifeq ($(shell pkg-config --exists SPIRV-Tools-shared && printf yes),)
$(error SPIRV_TOOLS=1 requires SPIRV-Tools-shared)
endif
TEST_SPIRV_CFLAGS := -DRL_TEST_SPIRV_TOOLS $(shell pkg-config --cflags SPIRV-Tools-shared)
TEST_SPIRV_LIBS := $(shell pkg-config --libs SPIRV-Tools-shared)
endif

TARGET_FLAGS := $(if $(TARGET),-target $(TARGET),)
MACHINE := $(if $(TARGET),$(TARGET),$(shell $(CC) -dumpmachine))
ifneq ($(filter x86_64%,$(MACHINE)),)
CPU_FLAGS ?= $(if $(findstring zig,$(CC)),-mcpu=x86_64,-march=x86-64)
else ifneq ($(filter aarch64% arm64%,$(MACHINE)),)
CPU_FLAGS ?= -mcpu=generic
endif

ifneq ($(findstring x86_64,$(MACHINE)),)
ARCH_FLAGS := -mcx16
endif
ifneq ($(findstring windows,$(MACHINE))$(findstring mingw,$(MACHINE)),)
WINDOWS := 1
EXE := .exe
endif
ifneq ($(findstring android,$(MACHINE)),)
ANDROID := 1
endif
ifneq ($(or $(findstring macos,$(MACHINE)),$(findstring darwin,$(MACHINE)),$(findstring apple,$(MACHINE))),)
APPLE := 1
SHLIB_EXT := dylib
SHLIB_LDFLAGS := -dynamiclib -Wl,-install_name,@rpath/librelift_rt.dylib
else
SHLIB_EXT := so
SHLIB_LDFLAGS := -shared -Wl,--no-undefined -Wl,-soname,librelift_rt.so
endif
ifneq ($(findstring zig,$(CC)),)
ARCH_FLAGS += -fno-sanitize=undefined
endif

WARN := -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes -Wmissing-prototypes
CFLAGS_BASE := -std=c11 $(OPT) -g $(WARN) $(TARGET_FLAGS) $(CPU_FLAGS) $(ARCH_FLAGS) $(if $(WINDOWS),-DRL_STATIC_RUNTIME,-fPIC) \
	-fvisibility=hidden -fno-omit-frame-pointer -D_GNU_SOURCE -D_DARWIN_C_SOURCE -DRL_BUILDING_RUNTIME -DRL_CHECKS \
	-MMD -MP
LDLIBS := $(if $(or $(WINDOWS),$(ANDROID)),,-lpthread) $(if $(WINDOWS),,-lm) $(if $(WINDOWS),-lws2_32)
HOST_SRCS := host/fault_access.c
ifeq ($(ATRAC9),1)
HOST_SRCS += host/atrac9_lib.c $(wildcard third_party/libatrac9/src/*.c)
CFLAGS_BASE += -DRL_HOST_ATRAC9
endif
ifeq ($(AUDIO),real)
HOST_SRCS += host/audio_sdl3.c host/opus_libopus.c
CFLAGS_BASE += -DRL_HOST_AUDIO -DRL_HOST_OPUS $(shell pkg-config --cflags opus sdl3)
LDLIBS += $(shell pkg-config --libs opus sdl3)
endif
ifeq ($(VIDEO),sdl3)
HOST_SRCS += host/window_sdl3.c $(if $(ANDROID),host/android_sdl3.c host/android_display.c)
CFLAGS_BASE += -DRL_HOST_VIDEO $(shell pkg-config --cflags sdl3)
LDLIBS += $(shell pkg-config --libs sdl3) $(if $(ANDROID),-llog)
else ifneq ($(VIDEO),none)
$(error VIDEO must be none or sdl3)
endif
ifeq ($(ANDROID),1)
LDLIBS += @tools/cross/android.rsp
endif
# Android: ADRENOTOOLS_DIR=<cache>/sdk/adrenotools/aarch64-android (tools/cross/android_deps.py)
# lets video.gpu_driver load a custom Vulkan driver package.
ADRENOTOOLS_DIR ?=
ifneq ($(and $(ANDROID),$(ADRENOTOOLS_DIR)),)
CFLAGS_BASE += -DRL_ADRENOTOOLS -I$(ADRENOTOOLS_DIR)/include
LDLIBS += -L$(ADRENOTOOLS_DIR)/lib -ladrenotools
endif
ifneq ($(APPLE),)
MOLTENVK_DIR ?= $(firstword $(patsubst %/lib/libMoltenVK.dylib,%,$(wildcard /opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib /usr/local/opt/molten-vk/lib/libMoltenVK.dylib)))
ifneq ($(MOLTENVK_DIR),)
CFLAGS_BASE += -DRL_VULKAN_LINKED -DRL_HAS_METALFX
METALFX_OBJ := $(BUILD)/obj/host/metalfx.o
LDLIBS += -L$(MOLTENVK_DIR)/lib -Wl,-rpath,$(MOLTENVK_DIR)/lib -lMoltenVK \
          -framework Foundation -framework Metal -weak_framework MetalFX
endif
endif
# The NVIDIA program translator (gpus/xlate) the NVN2 layer makes its shader
# tables with on the device (nvn_xlate.c): XLATE_LIB=<path to
# librelift_gpu_xlate.a> links it, and its Zstandard replaces the vendored
# decoder. Without it the runtime reads only the tables the build made.
XLATE_LIB ?=
ifneq ($(XLATE_LIB),)
CFLAGS_BASE += -DRL_NVN_XLATE -I../gpus/xlate/include
LDLIBS += $(XLATE_LIB) $(if $(WINDOWS),-lunwind -lws2_32 -lntdll -luserenv -lbcrypt,-ldl)
endif

# The R700 shader translator (gpus/r700c) the Wii U GX2 layer translates the
# programs a title draws with: R700_LIB=<path to librelift_gpu_r700c.a> links
# it. Without it a GX2 draw stops the program with that reason.
R700_LIB ?=
ifneq ($(R700_LIB),)
LDLIBS += $(R700_LIB) $(if $(WINDOWS),-lunwind -lws2_32 -lntdll -luserenv -lbcrypt,-ldl)
endif

NV40_LIB ?=
ifneq ($(NV40_LIB),)
LDLIBS += $(NV40_LIB) $(if $(WINDOWS),-lunwind -lws2_32 -lntdll -luserenv -lbcrypt,-ldl)
endif

# The GameCube GPU front end (gpus/flipperc): FLIPPERC_LIB=<path to librelift_gpu_flipperc.a> links it into
# gc_run_tests. Without it gcmain.c's weak references stay NULL, which ELF and PE linkers allow and Apple's does not.
FLIPPERC_LIB ?=

# Include paths per layer: a layer sees itself and the layers below it.
CORE_INC := -Icore/include -Icore
ARM64_INC := $(CORE_INC) -Icpus/arm64/include -Icpus/arm64
SWITCH_INC := $(ARM64_INC) -Iguests/switch -Igpuapi/vk
GB_INC := $(CORE_INC) -Iguests/gb
GBA_INC := $(CORE_INC) -Iguests/gba
SMS_INC := $(CORE_INC) -Iguests/sms -Ithird_party/emu2149
NEOGEO_INC := $(CORE_INC) -Iguests/neogeo
NGP_INC := $(CORE_INC) -Iguests/ngp
NGPR_INC := $(CORE_INC) -Icpus/tlcs900h/include -Icpus/tlcs900h -Iguests/ngp -Iguests/ngp/run
GC_INC := $(CORE_INC) -Iguests/gc -I../gpus/flipperc/include
GCR_INC = $(PPC_INC) -Iguests/gc -I../gpus/flipperc/include -Iguests/gc/run -Iguests/gc/run/include
LINUX_INC := $(ARM64_INC) -Iguests/linux
N64_INC := $(CORE_INC) -Iguests/n64
PS1_INC := $(CORE_INC) -Iguests/ps1
PS1R_INC = $(R3000A_INC) -Iguests/ps1 -Iguests/ps1/run -Iguests/ps1/run/include
SM83_INC := $(CORE_INC) -Icpus/sm83/include -Icpus/sm83
Z80_INC := $(CORE_INC) -Icpus/z80/include -Icpus/z80
TLCS900H_INC := $(CORE_INC) -Icpus/tlcs900h/include -Icpus/tlcs900h
M68K_INC := $(CORE_INC) -Icpus/m68k/include -Icpus/m68k
JOBJ_INC := $(CORE_INC) -Icpus/jobj/include -Icpus/jobj
JVM_INC := $(JOBJ_INC) -Icpus/jvm/include -Icpus/jvm
MCS48_INC := $(CORE_INC) -Icpus/mcs48/include -Icpus/mcs48
F8_INC := $(CORE_INC) -Icpus/f8/include -Icpus/f8
M6809_INC := $(CORE_INC) -Icpus/m6809/include -Icpus/m6809
W65C816_INC := $(CORE_INC) -Icpus/w65c816/include -Icpus/w65c816
SPC700_INC := $(CORE_INC) -Icpus/spc700/include -Icpus/spc700
CP1610_INC := $(CORE_INC) -Icpus/cp1610/include -Icpus/cp1610
V810_INC := $(CORE_INC) -Icpus/v810/include -Icpus/v810
VB_INC := $(V810_INC) -Iguests/vb -Iguests/vb/include
S1C88_INC := $(CORE_INC) -Icpus/s1c88/include -Icpus/s1c88
SH_INC := $(CORE_INC) -Icpus/sh/include -Icpus/sh
SATURN_INC := $(SH_INC) -Iguests/saturn
MOS6502_INC := $(CORE_INC) -Icpus/mos6502/include -Icpus/mos6502
GENESIS_INC := $(M68K_INC) -Icpus/z80/include -Icpus/z80 -Iguests/genesis -Iguests/sms
DC_INC := $(CORE_INC) -Iguests/dreamcast
A2600_INC := $(CORE_INC) -Iguests/a2600
NES_INC := $(CORE_INC) -Iguests/nes
NES_INC += $(filter-out $(CORE_INC),$(MOS6502_INC))
PCE_INC := $(MOS6502_INC) -Iguests/pce
ODYSSEY2_INC := $(MCS48_INC) -Iguests/odyssey2
INTV_INC := $(CP1610_INC) -Iguests/intv -Ichips/ay8910 -Ithird_party/emu2149
TICALC_INC := $(CORE_INC) -Iguests/ticalc
TRS80_INC := $(CORE_INC) -Iguests/trs80 -Ichips/floppy -Ichips/wd
SAMCOUPE_INC := $(CORE_INC) -Iguests/samcoupe -Ichips/saa1099 -Ichips/floppy -Ichips/wd
ENTERPRISE_INC := $(CORE_INC) -Iguests/enterprise -Ichips/floppy -Ichips/wd
CHANNELF_INC := $(F8_INC) -Iguests/channelf
POKEMINI_INC := $(S1C88_INC) -Iguests/pokemini
V30MZ_INC := $(CORE_INC) -Icpus/v30mz/include -Icpus/v30mz
WS_INC := $(V30MZ_INC) -Iguests/ws -Iguests/ws/run -Iguests/ws/run/include
VECTREX_INC := $(CORE_INC) -Iguests/vectrex -Ichips/via6522 -Ithird_party/emu2149
VECTREXR_INC := $(M6809_INC) $(VECTREX_INC) -Iguests/vectrex/run
ATARI_CHIPS_INC := $(CORE_INC) -Ichips/atari
A8_INC := $(CORE_INC) -Iguests/a8 -Ichips/atari -Icpus/mos6502/include -Icpus/mos6502
SV_INC := $(CORE_INC) -Iguests/supervision -Icpus/mos6502/include -Icpus/mos6502
APPLE2_INC := $(CORE_INC) -Iguests/apple2 -Icpus/mos6502/include -Icpus/mos6502
PC98_INC := $(CORE_INC) -Iguests/pc98 -Ichips/i8259 -Ichips/i8253 -Ichips/i8237 -Ichips/i8255
INTEL_CHIPS_INC := $(CORE_INC) -Ichips/i8259 -Ichips/i8253 -Ichips/i8237 -Ichips/i8255
C64_INC := $(CORE_INC) -Iguests/c64 -Ichips/cia -Ichips/vic2 -Ichips/sid -Icpus/mos6502/include -Icpus/mos6502
FLOPPY_CHIPS_INC := $(CORE_INC) -Ichips/floppy -Ichips/wd -Ichips/upd765
ACIA_CHIPS_INC := $(CORE_INC) -Ichips/acia6850
CIA_CHIPS_INC := $(CORE_INC) -Ichips/cia
AY_CHIPS_INC := $(CORE_INC) -Ichips/ay8910 -Ithird_party/emu2149
GCR1541_CHIPS_INC := $(CORE_INC) -Ichips/floppy -Ichips/gcr1541
SID_CHIPS_INC := $(CORE_INC) -Ichips/sid
VIA_CHIPS_INC := $(CORE_INC) -Ichips/via6522
MC6845_CHIPS_INC := $(CORE_INC) -Ichips/mc6845
BBC_INC := $(CORE_INC) -Iguests/bbc -Ichips/via6522 -Ichips/mc6845 -Iguests/sms -Icpus/mos6502/include -Ichips/floppy -Ichips/wd -Icpus/mos6502
VIC2_CHIPS_INC := $(CORE_INC) -Ichips/vic2
MFP_CHIPS_INC := $(CORE_INC) -Ichips/mfp68901
ATARIST_INC := $(CORE_INC) -Iguests/atarist -Ichips/mfp68901 -Ichips/acia6850 -Ichips/floppy -Ichips/wd -Ichips/ay8910 -Ithird_party/emu2149
SEGACD_INC := $(CORE_INC) -Iguests/segacd -Iguests/genesis -Iguests/sms -Icpus/m68k/include -Icpus/m68k
X86_INC := $(CORE_INC) -Icpus/x86/include -Icpus/x86
X64_INC := $(CORE_INC) -Icpus/x64/include -Icpus/x64
ORBIS_INC := $(X64_INC) -Iguests/orbis -Igpuapi/vk/gen
ARM32_INC := $(CORE_INC) -Icpus/arm32/include -Icpus/arm32
MIPS_INC := $(CORE_INC) -Icpus/mips/include -Icpus/mips
R3000A_INC := $(CORE_INC) -Icpus/r3000a/include -Icpus/r3000a
PPC_INC := $(CORE_INC) -Icpus/ppc/include -Icpus/ppc
SPU_INC := $(CORE_INC) -Icpus/spu/include -Icpus/spu
WIIU_INC := $(PPC_INC) -Iguests/wiiu -Igpuapi/vk/gen $(if $(R700_LIB),-DRL_WIIU_R700 -I../gpus/r700c/include)
R5900_INC := $(CORE_INC) -Icpus/r5900/include -Icpus/r5900
PS2_INC = $(R5900_INC) -Iguests/ps2 -Iguests/ps2/include
ALLEGREX_INC := $(CORE_INC) -Icpus/allegrex/include -Icpus/allegrex
PSP_INC = $(ALLEGREX_INC) -Iguests/psp -Iguests/psp/include
XBOX_MBEDTLS_INC := -Iguests/xbox/mbedtls_cfg -Ithird_party/mbedtls/include
XBOX_INC = $(X86_INC) -Iguests/xbox $(XBOX_MBEDTLS_INC)
PS3_INC := $(PPC_INC) -Iguests/ps3 -Igpuapi/vk/gen $(if $(NV40_LIB),-DRL_PS3_NV40 -I../gpus/nv40c/include)
PS3_SPU_INC := $(SPU_INC) -Iguests/ps3
XBOX360_INC := $(PPC_INC) -Iguests/xbox360
RSP_INC := $(CORE_INC) -Icpus/rsp/include -Icpus/rsp
TEAK_INC := -Icpus/teak/include
NDS_INC := $(ARM32_INC) $(TEAK_INC) -Iguests/nds -Iguests/nds/mbedtls_cfg -Ithird_party/mbedtls/include
CTR_INC := $(ARM32_INC) $(TEAK_INC) -Iguests/3ds -Iguests/3ds/include -I../gpus/picac/include
VITA_INC := $(ARM32_INC) -Iguests/vita -Iguests/vita/include
ZSTD_DEFS := -DZSTDLIB_VISIBLE= -DZSTDLIB_HIDDEN=
VK_INC := $(SWITCH_INC) -Iguests/switch/vk -Igpuapi/vk -Igpuapi/vk/gen -Iguests/switch/nvn -Ithird_party/zstd $(ZSTD_DEFS)
RUNNER_INC := -Icore/tests

CORE_SRCS := $(wildcard core/*.c) $(HOST_SRCS)
CORE_ASM := $(wildcard core/*.S)
CORE_HDRS := $(wildcard core/include/relift/*.h core/*.h host/code_*.h)
ARM64_SRCS := $(wildcard cpus/arm64/*.c)
ARM64_ASM := $(wildcard cpus/arm64/*.S)
ARM64_HDRS := $(CORE_HDRS) $(wildcard cpus/arm64/include/relift/arm64/*.h cpus/arm64/*.h)
SM83_SRCS := $(wildcard cpus/sm83/*.c)
Z80_SRCS := $(wildcard cpus/z80/*.c)
TLCS900H_SRCS := $(wildcard cpus/tlcs900h/*.c)
M68K_SRCS := $(wildcard cpus/m68k/*.c)
JOBJ_SRCS := $(wildcard cpus/jobj/*.c)
JVM_SRCS := $(wildcard cpus/jvm/*.c)
MCS48_SRCS := $(wildcard cpus/mcs48/*.c)
F8_SRCS := $(wildcard cpus/f8/*.c)
M6809_SRCS := $(wildcard cpus/m6809/*.c)
W65C816_SRCS := $(wildcard cpus/w65c816/*.c)
SPC700_SRCS := $(wildcard cpus/spc700/*.c)
CP1610_SRCS := $(wildcard cpus/cp1610/*.c)
V810_SRCS := $(wildcard cpus/v810/*.c)
VB_SRCS := $(wildcard guests/vb/*.c)
S1C88_SRCS := $(wildcard cpus/s1c88/*.c)
SH_SRCS := $(wildcard cpus/sh/*.c cpus/sh/sh7604/*.c)
SATURN_SRCS := $(wildcard guests/saturn/*.c)
MOS6502_SRCS := $(wildcard cpus/mos6502/*.c)
GENESIS_SRCS := $(wildcard guests/genesis/*.c)
DC_SRCS := $(wildcard guests/dreamcast/*.c)
A2600_SRCS := $(wildcard guests/a2600/*.c)
NES_SRCS := $(wildcard guests/nes/*.c)
PCE_SRCS := $(wildcard guests/pce/*.c)
ODYSSEY2_SRCS := $(wildcard guests/odyssey2/*.c)
INTV_SRCS := $(wildcard guests/intv/*.c)
TICALC_SRCS := $(wildcard guests/ticalc/*.c)
TRS80_SRCS := $(wildcard guests/trs80/*.c)
SAMCOUPE_SRCS := $(wildcard guests/samcoupe/*.c chips/saa1099/*.c)
ENTERPRISE_SRCS := $(wildcard guests/enterprise/*.c)
CHANNELF_SRCS := $(wildcard guests/channelf/*.c)
POKEMINI_SRCS := $(wildcard guests/pokemini/*.c)
V30MZ_SRCS := $(wildcard cpus/v30mz/*.c)
WS_SRCS := $(wildcard guests/ws/*.c guests/ws/run/*.c)
VECTREX_SRCS := $(wildcard guests/vectrex/*.c) third_party/emu2149/emu2149.c
VECTREXR_SRCS := $(wildcard guests/vectrex/run/*.c)
ATARI_CHIPS_SRCS := $(wildcard chips/atari/*.c)
A8_SRCS := $(wildcard guests/a8/*.c)
SV_SRCS := $(wildcard guests/supervision/*.c)
APPLE2_SRCS := $(wildcard guests/apple2/*.c)
C64_SRCS := $(wildcard guests/c64/*.c)
PC98_SRCS := $(wildcard guests/pc98/*.c)
INTEL_CHIPS_SRCS := $(wildcard chips/i8259/*.c chips/i8253/*.c chips/i8237/*.c chips/i8255/*.c)
FLOPPY_CHIPS_SRCS := $(wildcard chips/floppy/*.c chips/wd/*.c chips/upd765/*.c)
ACIA_CHIPS_SRCS := $(wildcard chips/acia6850/*.c)
CIA_CHIPS_SRCS := $(wildcard chips/cia/*.c)
AY_CHIPS_SRCS := $(wildcard chips/ay8910/*.c) third_party/emu2149/emu2149.c
GCR1541_CHIPS_SRCS := $(wildcard chips/gcr1541/*.c)
SID_CHIPS_SRCS := $(wildcard chips/sid/*.c)
VIA_CHIPS_SRCS := $(wildcard chips/via6522/*.c)
MC6845_CHIPS_SRCS := $(wildcard chips/mc6845/*.c)
BBC_SRCS := $(wildcard guests/bbc/*.c)
VIC2_CHIPS_SRCS := $(wildcard chips/vic2/*.c)
MFP_CHIPS_SRCS := $(wildcard chips/mfp68901/*.c)
ATARIST_SRCS := $(wildcard guests/atarist/*.c)
SEGACD_SRCS := $(wildcard guests/segacd/*.c)
X86_SRCS := $(wildcard cpus/x86/*.c)
X64_SRCS := $(wildcard cpus/x64/*.c)
SM83_HDRS := $(CORE_HDRS) $(wildcard cpus/sm83/include/relift/sm83/*.h cpus/sm83/*.h)
Z80_HDRS := $(CORE_HDRS) $(wildcard cpus/z80/include/relift/z80/*.h cpus/z80/*.h)
TLCS900H_HDRS := $(CORE_HDRS) $(wildcard cpus/tlcs900h/include/relift/tlcs900h/*.h cpus/tlcs900h/*.h)
M68K_HDRS := $(CORE_HDRS) $(wildcard cpus/m68k/include/relift/m68k/*.h cpus/m68k/*.h)
JOBJ_HDRS := $(CORE_HDRS) $(wildcard cpus/jobj/include/relift/*.h cpus/jobj/*.h)
JVM_HDRS := $(JOBJ_HDRS) $(wildcard cpus/jvm/include/relift/jvm/*.h cpus/jvm/*.h)
MCS48_HDRS := $(CORE_HDRS) $(wildcard cpus/mcs48/include/relift/mcs48/*.h cpus/mcs48/*.h)
F8_HDRS := $(CORE_HDRS) $(wildcard cpus/f8/include/relift/f8/*.h cpus/f8/*.h)
M6809_HDRS := $(CORE_HDRS) $(wildcard cpus/m6809/include/relift/m6809/*.h cpus/m6809/*.h)
W65C816_HDRS := $(CORE_HDRS) $(wildcard cpus/w65c816/include/relift/w65c816/*.h cpus/w65c816/*.h)
SPC700_HDRS := $(CORE_HDRS) $(wildcard cpus/spc700/include/relift/spc700/*.h cpus/spc700/*.h)
CP1610_HDRS := $(CORE_HDRS) $(wildcard cpus/cp1610/include/relift/cp1610/*.h cpus/cp1610/*.h)
V810_HDRS := $(CORE_HDRS) $(wildcard cpus/v810/include/relift/v810/*.h cpus/v810/*.h)
VB_HDRS := $(V810_HDRS) $(wildcard guests/vb/*.h guests/vb/include/relift/vb/*.h)
S1C88_HDRS := $(CORE_HDRS) $(wildcard cpus/s1c88/include/relift/s1c88/*.h cpus/s1c88/*.h)
SH_HDRS := $(CORE_HDRS) $(wildcard cpus/sh/include/relift/sh/*.h cpus/sh/*.h cpus/sh/sh7604/*.h)
SATURN_HDRS := $(SH_HDRS) $(wildcard guests/saturn/*.h guests/saturn/tests/*.h)
MOS6502_HDRS := $(CORE_HDRS) $(wildcard cpus/mos6502/include/relift/mos6502/*.h cpus/mos6502/*.h)
GENESIS_HDRS := $(CORE_HDRS) $(wildcard guests/genesis/*.h) guests/sms/psg.h guests/sms/vdp.h
DC_HDRS := $(CORE_HDRS) $(wildcard guests/dreamcast/*.h)
A2600_HDRS := $(CORE_HDRS) $(wildcard guests/a2600/*.h)
NES_HDRS := $(CORE_HDRS) $(wildcard guests/nes/*.h)
NES_HDRS += $(MOS6502_HDRS)
PCE_HDRS := $(MOS6502_HDRS) $(wildcard guests/pce/*.h)
ODYSSEY2_HDRS := $(MCS48_HDRS) $(wildcard guests/odyssey2/*.h)
INTV_HDRS := $(CP1610_HDRS) $(wildcard guests/intv/*.h chips/ay8910/*.h third_party/emu2149/*.h)
TICALC_HDRS := $(CORE_HDRS) $(wildcard guests/ticalc/*.h)
TRS80_HDRS := $(CORE_HDRS) $(wildcard guests/trs80/*.h) $(wildcard chips/floppy/*.h chips/wd/*.h)
SAMCOUPE_HDRS := $(CORE_HDRS) $(wildcard guests/samcoupe/*.h chips/saa1099/*.h) $(wildcard chips/floppy/*.h chips/wd/*.h)
ENTERPRISE_HDRS := $(CORE_HDRS) $(wildcard guests/enterprise/*.h) $(wildcard chips/floppy/*.h chips/wd/*.h)
CHANNELF_HDRS := $(F8_HDRS) $(wildcard guests/channelf/*.h)
POKEMINI_HDRS := $(S1C88_HDRS) $(wildcard guests/pokemini/*.h)
V30MZ_HDRS := $(CORE_HDRS) $(wildcard cpus/v30mz/include/relift/v30mz/*.h cpus/v30mz/*.h)
WS_HDRS := $(V30MZ_HDRS) $(wildcard guests/ws/*.h guests/ws/run/*.h guests/ws/run/include/relift/ws/*.h)
VECTREX_HDRS := $(CORE_HDRS) $(wildcard guests/vectrex/*.h chips/via6522/*.h third_party/emu2149/*.h)
VECTREXR_HDRS := $(M6809_HDRS) $(VECTREX_HDRS) $(wildcard guests/vectrex/run/*.h)
ATARI_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/atari/*.h)
A8_HDRS := $(CORE_HDRS) $(wildcard guests/a8/*.h) $(wildcard chips/atari/*.h) $(MOS6502_HDRS)
SV_HDRS := $(CORE_HDRS) $(wildcard guests/supervision/*.h) $(MOS6502_HDRS)
APPLE2_HDRS := $(CORE_HDRS) $(wildcard guests/apple2/*.h) $(MOS6502_HDRS)
PC98_HDRS := $(CORE_HDRS) $(wildcard guests/pc98/*.h) $(wildcard chips/i8259/*.h chips/i8253/*.h chips/i8237/*.h chips/i8255/*.h)
INTEL_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/i8259/*.h chips/i8253/*.h chips/i8237/*.h chips/i8255/*.h)
C64_HDRS := $(CORE_HDRS) $(wildcard guests/c64/*.h) $(wildcard chips/cia/*.h) $(wildcard chips/vic2/*.h) $(wildcard chips/sid/*.h) $(MOS6502_HDRS)
FLOPPY_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/floppy/*.h chips/wd/*.h chips/upd765/*.h)
ACIA_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/acia6850/*.h)
CIA_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/cia/*.h)
AY_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/ay8910/*.h third_party/emu2149/*.h)
GCR1541_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/floppy/*.h chips/gcr1541/*.h)
SID_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/sid/*.h)
VIA_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/via6522/*.h)
MC6845_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/mc6845/*.h)
BBC_HDRS := $(CORE_HDRS) $(wildcard guests/bbc/*.h) chips/via6522/via6522.h chips/mc6845/mc6845.h guests/sms/psg.h $(wildcard chips/floppy/*.h chips/wd/*.h) $(MOS6502_HDRS)
VIC2_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/vic2/*.h)
MFP_CHIPS_HDRS := $(CORE_HDRS) $(wildcard chips/mfp68901/*.h)
ATARIST_HDRS := $(CORE_HDRS) $(wildcard guests/atarist/*.h chips/mfp68901/*.h chips/acia6850/*.h chips/floppy/*.h chips/wd/*.h chips/ay8910/*.h third_party/emu2149/*.h)
SEGACD_HDRS := $(CORE_HDRS) $(wildcard guests/segacd/*.h) guests/genesis/bus.h $(M68K_HDRS)
X86_HDRS := $(CORE_HDRS) $(wildcard cpus/x86/include/relift/x86/*.h cpus/x86/*.h)
X64_HDRS := $(CORE_HDRS) $(wildcard cpus/x64/include/relift/x64/*.h cpus/x64/*.h) cpus/x86/zen2_approx_table.h
ORBIS_SRCS := $(wildcard guests/orbis/*.c)
ORBIS_HDRS := $(X64_HDRS) $(wildcard guests/orbis/*.h) gpuapi/vk/gen/vkg_types.h
ORBIS_TEST_SRCS := $(wildcard guests/orbis/tests/*.c)
ARM32_SRCS := $(wildcard cpus/arm32/*.c)
ARM32_HDRS := $(CORE_HDRS) $(wildcard cpus/arm32/include/relift/arm32/*.h cpus/arm32/*.h)
MIPS_SRCS := $(wildcard cpus/mips/*.c)
MIPS_HDRS := $(CORE_HDRS) $(wildcard cpus/mips/include/relift/mips/*.h cpus/mips/*.h)
PPC_SRCS := $(wildcard cpus/ppc/*.c)
PPC_HDRS := $(CORE_HDRS) $(wildcard cpus/ppc/include/relift/ppc/*.h cpus/ppc/*.h)
SPU_SRCS := $(wildcard cpus/spu/*.c)
SPU_HDRS := $(CORE_HDRS) $(wildcard cpus/spu/include/relift/spu/*.h cpus/spu/*.h)
RSP_SRCS := $(wildcard cpus/rsp/*.c)
RSP_HDRS := $(CORE_HDRS) $(wildcard cpus/rsp/include/relift/rsp/*.h cpus/rsp/*.h)
SWITCH_SRCS := $(wildcard guests/switch/*.c)
SWITCH_HDRS := $(ARM64_HDRS) $(wildcard guests/switch/*.h) gpuapi/vk/vk.h
GB_SRCS := $(addprefix guests/gb/,gameid.c ports_gen.c touchpad.c)
GB_HDRS := $(CORE_HDRS) $(wildcard guests/gb/*.h)
GBA_SRCS := $(wildcard guests/gba/*.c guests/gba/bios/*.c guests/gba/ppu/*.c)
GBA_HDRS := $(CORE_HDRS) $(wildcard guests/gba/*.h guests/gba/bios/*.h guests/gba/ppu/*.h)
NDS_MBEDTLS := sha1 bignum bignum_core constant_time platform platform_util
NDS_SRCS := $(wildcard guests/nds/*.c) $(addprefix third_party/mbedtls/library/,$(addsuffix .c,$(NDS_MBEDTLS)))
CTR_SRCS := $(wildcard guests/3ds/*.c)
VITA_SRCS := $(wildcard guests/vita/*.c)
CTR_HDRS := $(ARM32_HDRS) $(wildcard cpus/teak/include/relift/teak/*.h guests/3ds/*.h guests/3ds/include/relift/3ds/*.h ../gpus/picac/include/*.h)
VITA_HDRS := $(ARM32_HDRS) $(wildcard guests/vita/*.h guests/vita/include/relift/vita/*.h)
NDS_HDRS := $(ARM32_HDRS) $(wildcard cpus/teak/include/relift/teak/*.h guests/nds/*.h)
GBX_INC := $(SM83_INC) -Iguests/gb -Iguests/gb/exact -Iguests/gb/exact/include
GBX_SRCS := $(wildcard guests/gb/exact/*.c)
GBX_HDRS := $(SM83_HDRS) $(wildcard guests/gb/*.h guests/gb/exact/*.h guests/gb/exact/include/relift/gb/*.h)
GBAR_INC := $(ARM32_INC) -Iguests/gba -Iguests/gba/run -Iguests/gba/run/include
GBAR_SRCS := $(wildcard guests/gba/run/*.c)
GBAR_HDRS := $(ARM32_HDRS) $(GBA_HDRS) $(wildcard guests/gba/run/*.h guests/gba/run/include/relift/gba/*.h)
LINUX_COMMON_SRCS := $(filter-out guests/linux/arch_arm64.c guests/linux/arch_i386.c guests/linux/vdso_i386.c guests/linux/arch_x64.c guests/linux/vdso_x64.c guests/linux/arch_ppc.c guests/linux/arch_arm.c,$(wildcard guests/linux/*.c))
LINUX_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_arm64.c
LINUX_HDRS := $(ARM64_HDRS) $(wildcard guests/linux/*.h)
LINUX_I386_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_i386.c guests/linux/vdso_i386.c $(X86_SRCS)
LINUX_I386_INC := $(X86_INC) -Iguests/linux
X64_INC := $(CORE_INC) -Icpus/x64/include -Icpus/x64
X64_SRCS := $(wildcard cpus/x64/*.c)
X64_HDRS := $(CORE_HDRS) $(wildcard cpus/x64/include/relift/x64/*.h cpus/x64/*.h) cpus/x86/zen2_approx_table.h
LINUX_X64_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_x64.c guests/linux/vdso_x64.c $(X64_SRCS)
LINUX_X64_INC := $(X64_INC) -Iguests/linux
LINUX_X64_TEST_SRCS := $(wildcard guests/linux/tests/x64/*.c) guests/linux/tests/test_mq_wake.c
LINUX_PPC_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_ppc.c $(PPC_SRCS)
LINUX_PPC_INC := $(PPC_INC) -Iguests/linux
LINUX_PPC_TEST_SRCS := $(wildcard guests/linux/tests/ppc/*.c) guests/linux/tests/test_mq_wake.c
LINUX_ARM_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_arm.c $(ARM32_SRCS)
LINUX_ARM_INC := $(ARM32_INC) -Iguests/linux
LINUX_ARM_TEST_SRCS := $(wildcard guests/linux/tests/arm/*.c) guests/linux/tests/test_mq_wake.c
LINUX_I386_TEST_SRCS := $(wildcard guests/linux/tests/i386/*.c) guests/linux/thunks/tg.c guests/linux/thunks/gen/z/tg_z.c guests/linux/tests/test_mq_wake.c
SMS_SRCS := $(wildcard guests/sms/*.c) third_party/emu2149/emu2149.c
NEOGEO_SRCS := $(wildcard guests/neogeo/*.c)
NEOGEO_HDRS := $(CORE_HDRS) $(wildcard guests/neogeo/*.h)
NGP_SRCS := $(wildcard guests/ngp/*.c)
NGP_HDRS := $(CORE_HDRS) $(wildcard guests/ngp/*.h)
NGPR_SRCS := $(wildcard guests/ngp/run/*.c)
NGPR_HDRS := $(TLCS900H_HDRS) $(NGP_HDRS) $(wildcard guests/ngp/run/*.h)
GC_SRCS := $(wildcard guests/gc/*.c)
GC_HDRS := $(CORE_HDRS) $(wildcard guests/gc/*.h ../gpus/flipperc/include/*.h)
GCR_SRCS := $(wildcard guests/gc/run/*.c)
GCR_HDRS = $(PPC_HDRS) $(GC_HDRS) $(wildcard guests/gc/run/*.h guests/gc/run/include/relift/gc/*.h)
SMS_HDRS := $(CORE_HDRS) $(wildcard guests/sms/*.h) guests/genesis/mdpad.h guests/genesis/mdpins.h
SMSR_INC := $(Z80_INC) -Iguests/sms -Ithird_party/emu2149 -Iguests/sms/run -Iguests/sms/run/include
SMSR_SRCS := $(wildcard guests/sms/run/*.c)
SMSR_HDRS := $(Z80_HDRS) $(SMS_HDRS) $(wildcard guests/sms/run/*.h guests/sms/run/include/relift/sms/*.h)
N64_SRCS := $(wildcard guests/n64/*.c)
N64_HDRS := $(CORE_HDRS) $(wildcard guests/n64/*.h)
WIIU_SRCS := $(wildcard guests/wiiu/*.c)
WIIU_HDRS := $(PPC_HDRS) $(wildcard guests/wiiu/*.h)
PS1_SRCS := $(wildcard guests/ps1/*.c)
PS1_HDRS := $(CORE_HDRS) $(wildcard guests/ps1/*.h)
R3000A_SRCS := $(wildcard cpus/r3000a/*.c)
R3000A_HDRS := $(CORE_HDRS) $(wildcard cpus/r3000a/include/relift/r3000a/*.h cpus/r3000a/*.h)
R5900_SRCS := $(wildcard cpus/r5900/*.c)
R5900_HDRS := $(CORE_HDRS) $(wildcard cpus/r5900/include/relift/r5900/*.h cpus/r5900/*.h)
PS2_SRCS := $(wildcard guests/ps2/*.c)
PS3_SRCS := $(wildcard guests/ps3/*.c)
PS3_HDRS := $(PPC_HDRS) $(SPU_HDRS) $(wildcard guests/ps3/*.h)
PS3_TEST_SRCS := $(wildcard guests/ps3/tests/*.c)
XBOX360_SRCS := $(wildcard guests/xbox360/*.c)
XBOX360_HDRS := $(PPC_HDRS) $(wildcard guests/xbox360/*.h)
XBOX360_TEST_SRCS := $(wildcard guests/xbox360/tests/*.c)
PS2_HDRS := $(R5900_HDRS) $(wildcard guests/ps2/*.h guests/ps2/include/relift/ps2/*.h)
ALLEGREX_SRCS := $(wildcard cpus/allegrex/*.c)
ALLEGREX_HDRS := $(CORE_HDRS) $(wildcard cpus/allegrex/include/relift/allegrex/*.h cpus/allegrex/*.h)
PSP_SRCS := $(wildcard guests/psp/*.c)
PSP_HDRS := $(ALLEGREX_HDRS) $(wildcard guests/psp/*.h guests/psp/include/relift/psp/*.h)
XBOX_SRCS := $(wildcard guests/xbox/*.c)
XBOX_HDRS := $(X86_HDRS) $(wildcard guests/xbox/*.h)
XBOX_TEST_SRCS := $(wildcard guests/xbox/tests/*.c)
PS1R_SRCS := $(wildcard guests/ps1/run/*.c)
PS1R_HDRS := $(R3000A_HDRS) $(PS1_HDRS) $(wildcard guests/ps1/run/*.h guests/ps1/run/include/relift/ps1/*.h)
N64R_INC := $(MIPS_INC) -Icpus/rsp -Icpus/rsp/include -Iguests/n64 -Iguests/n64/run -Iguests/n64/run/include
N64R_SRCS := $(wildcard guests/n64/run/*.c)
N64R_HDRS := $(MIPS_HDRS) $(RSP_HDRS) $(N64_HDRS) $(wildcard guests/n64/run/*.h guests/n64/run/include/relift/n64/*.h)
NDSR_INC := $(NDS_INC) -Iguests/nds/run -Iguests/nds/run/include
NDSR_SRCS := $(wildcard guests/nds/run/*.c)
NDSR_HDRS := $(NDS_HDRS) $(wildcard guests/nds/run/*.h guests/nds/run/include/relift/nds/*.h)
VK_SRCS := $(wildcard gpuapi/vk/*.c gpuapi/vk/gen/*.c guests/switch/vk/*.c guests/switch/nvn/*.c)
VK_HDRS := $(SWITCH_HDRS) $(wildcard gpuapi/vk/*.h gpuapi/vk/gen/*.h guests/switch/vk/*.h guests/switch/nvn/*.h)

FIBER_SRCS := core/fiber.c
FIBER_ASM := $(CORE_ASM)
SCHED_SRCS := core/sched.c core/finish.c

RUNNER_SRCS := core/tests/runner.c
RUNNER_HDRS := core/tests/runner.h
CORE_TEST_SRCS := $(filter-out $(RUNNER_SRCS) core/tests/trace_finish.c,$(wildcard core/tests/*.c))
ifeq ($(VIDEO),sdl3)
CORE_TEST_SRCS += host/tests/test_window_sdl3.c
endif
ARM64_TEST_SRCS := $(wildcard cpus/arm64/tests/*.c)
SM83_TEST_SRCS := $(wildcard cpus/sm83/tests/*.c)
Z80_TEST_SRCS := $(wildcard cpus/z80/tests/*.c)
TLCS900H_TEST_SRCS := $(wildcard cpus/tlcs900h/tests/*.c)
M68K_TEST_SRCS := $(wildcard cpus/m68k/tests/*.c)
JOBJ_TEST_SRCS := $(wildcard cpus/jobj/tests/*.c)
MCS48_TEST_SRCS := $(wildcard cpus/mcs48/tests/*.c)
F8_TEST_SRCS := $(wildcard cpus/f8/tests/*.c)
M6809_TEST_SRCS := $(wildcard cpus/m6809/tests/*.c)
W65C816_TEST_SRCS := $(wildcard cpus/w65c816/tests/*.c)
SPC700_TEST_SRCS := $(wildcard cpus/spc700/tests/*.c)
CP1610_TEST_SRCS := $(wildcard cpus/cp1610/tests/*.c)
V810_TEST_SRCS := $(wildcard cpus/v810/tests/*.c)
VB_TEST_SRCS := $(wildcard guests/vb/tests/*.c)
S1C88_TEST_SRCS := $(wildcard cpus/s1c88/tests/*.c)
SH_TEST_SRCS := $(wildcard cpus/sh/tests/*.c)
SATURN_TEST_SRCS := $(wildcard guests/saturn/tests/*.c)
MOS6502_TEST_SRCS := $(wildcard cpus/mos6502/tests/*.c)
GENESIS_TEST_SRCS := $(wildcard guests/genesis/tests/*.c) guests/genesis/run/console.c
GENESIS_TOOL_SRCS := $(wildcard guests/genesis/tests/tool/*.c)
DC_TEST_SRCS := $(wildcard guests/dreamcast/tests/*.c)
A2600_TEST_SRCS := $(wildcard guests/a2600/tests/*.c)
NES_TEST_SRCS := $(wildcard guests/nes/tests/*.c)
NES_TOOL_SRCS := $(wildcard guests/nes/tests/tool/*.c)
PCE_TEST_SRCS := $(wildcard guests/pce/tests/*.c)
ODYSSEY2_TEST_SRCS := $(wildcard guests/odyssey2/tests/*.c)
INTV_TEST_SRCS := $(wildcard guests/intv/tests/*.c)
TICALC_TEST_SRCS := $(wildcard guests/ticalc/tests/*.c)
TRS80_TEST_SRCS := $(wildcard guests/trs80/tests/*.c)
SAMCOUPE_TEST_SRCS := $(wildcard guests/samcoupe/tests/*.c)
ENTERPRISE_TEST_SRCS := $(wildcard guests/enterprise/tests/*.c)
CHANNELF_TEST_SRCS := $(wildcard guests/channelf/tests/*.c)
POKEMINI_TEST_SRCS := $(wildcard guests/pokemini/tests/*.c)
V30MZ_TEST_SRCS := $(wildcard cpus/v30mz/tests/*.c)
WS_TEST_SRCS := $(wildcard guests/ws/tests/*.c)
VECTREX_TEST_SRCS := $(wildcard guests/vectrex/tests/*.c guests/vectrex/run/tests/*.c)
ATARI_CHIPS_TEST_SRCS := $(wildcard chips/atari/tests/*.c)
A8_TEST_SRCS := $(wildcard guests/a8/tests/*.c)
SV_TEST_SRCS := $(wildcard guests/supervision/tests/*.c)
APPLE2_TEST_SRCS := $(wildcard guests/apple2/tests/*.c)
C64_TEST_SRCS := $(wildcard guests/c64/tests/*.c)
PC98_TEST_SRCS := $(wildcard guests/pc98/tests/*.c)
INTEL_CHIPS_TEST_SRCS := $(wildcard chips/i8259/tests/*.c chips/i8253/tests/*.c chips/i8237/tests/*.c chips/i8255/tests/*.c)
FLOPPY_CHIPS_TEST_SRCS := $(wildcard chips/floppy/tests/*.c chips/wd/tests/*.c chips/upd765/tests/*.c)
ACIA_CHIPS_TEST_SRCS := $(wildcard chips/acia6850/tests/*.c)
CIA_CHIPS_TEST_SRCS := $(wildcard chips/cia/tests/*.c)
AY_CHIPS_TEST_SRCS := $(wildcard chips/ay8910/tests/*.c)
GCR1541_CHIPS_TEST_SRCS := $(wildcard chips/gcr1541/tests/*.c)
SID_CHIPS_TEST_SRCS := $(wildcard chips/sid/tests/*.c)
VIA_CHIPS_TEST_SRCS := $(wildcard chips/via6522/tests/*.c)
MC6845_CHIPS_TEST_SRCS := $(wildcard chips/mc6845/tests/*.c)
BBC_TEST_SRCS := $(wildcard guests/bbc/tests/*.c)
VIC2_CHIPS_TEST_SRCS := $(wildcard chips/vic2/tests/*.c)
MFP_CHIPS_TEST_SRCS := $(wildcard chips/mfp68901/tests/*.c)
ATARIST_TEST_SRCS := $(wildcard guests/atarist/tests/*.c)
SEGACD_TEST_SRCS := $(wildcard guests/segacd/tests/*.c)
X86_TEST_SRCS := $(wildcard cpus/x86/tests/*.c)
X64_TEST_SRCS := $(filter-out cpus/x64/tests/native/test_closed_windows.c,$(wildcard cpus/x64/tests/*.c cpus/x64/tests/native/*.c))
ARM32_TEST_SRCS := $(wildcard cpus/arm32/tests/*.c)
MIPS_TEST_SRCS := $(wildcard cpus/mips/tests/*.c)
PPC_TEST_SRCS := $(wildcard cpus/ppc/tests/*.c)
SPU_TEST_SRCS := $(wildcard cpus/spu/tests/*.c)
MIPS_TOOL_SRCS := cpus/mips/tools/fpu_cases.c
RSP_TEST_SRCS := $(wildcard cpus/rsp/tests/*.c)
SWITCH_TEST_SRCS := $(wildcard guests/switch/tests/*.c)
SWITCH_TEST_HDRS := $(wildcard guests/switch/tests/*.h)
GB_TEST_SRCS := $(wildcard guests/gb/tests/*.c)
GB_TEST_HDRS := $(wildcard guests/gb/tests/*.h)
GBA_TEST_SRCS := $(wildcard guests/gba/tests/*.c)
GBA_TEST_HDRS := $(wildcard guests/gba/tests/*.h)
GBAR_TEST_SRCS := $(wildcard guests/gba/run/tests/*.c)
LINUX_TEST_SRCS := $(wildcard guests/linux/tests/*.c)
MACOS_SRCS := $(wildcard guests/macos/*.c)
MACOS_HDRS := $(ARM64_HDRS) $(wildcard guests/macos/*.h)
MACOS_INC := $(ARM64_INC) -Iguests/macos
MACOS_TEST_SRCS := $(wildcard guests/macos/tests/*.c)
# The x86_64 Mac guest: the same layer built for the x64 CPU behind the address table and code windows.
MACOS_X64_SRCS := $(MACOS_SRCS) $(wildcard cpus/x64/*.c)
MACOS_X64_INC := $(CORE_INC) -Icpus/x64/include -Icpus/x64 -Iguests/macos
MACOS_X64_DEFS := -DRL_MAC_X64 -DRL_ADDR_TABLE -DRL_CODE_WINDOWS
MACOS_X64_TEST_SRCS := $(wildcard guests/macos/tests/x64/*.c)
SMS_TEST_SRCS := $(wildcard guests/sms/tests/*.c)
NEOGEO_TEST_SRCS := $(wildcard guests/neogeo/tests/*.c)
NEOGEO_TOOL_SRCS := $(wildcard guests/neogeo/tests/tool/*.c)
NGP_TEST_SRCS := $(wildcard guests/ngp/tests/*.c)
NGP_TOOL_SRCS := $(wildcard guests/ngp/tests/tool/*.c)
NGPR_TEST_SRCS := $(wildcard guests/ngp/run/tests/*.c)
# The token harness includes gxvk.c, supplies its own main and stubs, and links FlipperC separately.
GC_TEST_SRCS := $(filter-out guests/gc/tests/test_gxvk_token.c,$(wildcard guests/gc/tests/*.c))
GCR_TEST_SRCS := $(wildcard guests/gc/run/tests/*.c)
SMS_TOOL_SRCS := $(wildcard guests/sms/tests/tool/*.c)
N64_TEST_SRCS := $(wildcard guests/n64/tests/*.c)
WIIU_TEST_SRCS := $(wildcard guests/wiiu/tests/*.c)
PS1_TEST_SRCS := $(wildcard guests/ps1/tests/*.c)
R3000A_TEST_SRCS := $(wildcard cpus/r3000a/tests/*.c)
N64R_TEST_SRCS := $(wildcard guests/n64/run/tests/*.c)
NDSR_TEST_SRCS := $(wildcard guests/nds/run/tests/*.c)
NDS_TEST_SRCS := $(wildcard guests/nds/tests/*.c)
CTR_TEST_SRCS := $(wildcard guests/3ds/tests/*.c)
VITA_TEST_SRCS := $(wildcard guests/vita/tests/*.c)
NDS_TEST_HDRS := $(wildcard guests/nds/tests/*.h)
VK_TEST_SRCS := $(wildcard guests/switch/vk/tests/*.c guests/switch/nvn/tests/*.c)
VK_DEMO_SRCS := guests/switch/vk/demo/vk_present.c
VK_CHECK_SRCS := guests/switch/nvn/tools/compile_check.c

obj = $(patsubst %.S,$(BUILD)/obj/%.o,$(patsubst %.c,$(BUILD)/obj/%.o,$(1)))
CORE_ASM_OBJS := $(call obj,$(CORE_ASM))
CORE_OBJS := $(call obj,$(CORE_SRCS)) $(CORE_ASM_OBJS) $(METALFX_OBJ)
FIBER_OBJS := $(call obj,$(FIBER_SRCS) $(FIBER_ASM))
SCHED_OBJS := $(call obj,$(SCHED_SRCS)) $(FIBER_OBJS)
ARM64_ASM_OBJS := $(call obj,$(ARM64_ASM))
ARM64_OBJS := $(call obj,$(ARM64_SRCS)) $(ARM64_ASM_OBJS)
SM83_OBJS := $(call obj,$(SM83_SRCS))
Z80_OBJS := $(call obj,$(Z80_SRCS))
TLCS900H_OBJS := $(call obj,$(TLCS900H_SRCS))
M68K_OBJS := $(call obj,$(M68K_SRCS))
JOBJ_OBJS := $(call obj,$(JOBJ_SRCS))
JVM_OBJS := $(call obj,$(JVM_SRCS))
MCS48_OBJS := $(call obj,$(MCS48_SRCS))
F8_OBJS := $(call obj,$(F8_SRCS))
M6809_OBJS := $(call obj,$(M6809_SRCS))
W65C816_OBJS := $(call obj,$(W65C816_SRCS))
SPC700_OBJS := $(call obj,$(SPC700_SRCS))
CP1610_OBJS := $(call obj,$(CP1610_SRCS))
V810_OBJS := $(call obj,$(V810_SRCS))
VB_OBJS := $(call obj,$(VB_SRCS))
S1C88_OBJS := $(call obj,$(S1C88_SRCS))
SH_OBJS := $(call obj,$(SH_SRCS))
SATURN_OBJS := $(call obj,$(SATURN_SRCS))
MOS6502_OBJS := $(call obj,$(MOS6502_SRCS))
GENESIS_OBJS := $(call obj,$(GENESIS_SRCS))
DC_OBJS := $(call obj,$(DC_SRCS))
A2600_OBJS := $(call obj,$(A2600_SRCS))
NES_OBJS := $(call obj,$(NES_SRCS))
PCE_OBJS := $(call obj,$(PCE_SRCS))
ORBIS_OBJS := $(call obj,$(ORBIS_SRCS))
ODYSSEY2_OBJS := $(call obj,$(ODYSSEY2_SRCS))
INTV_OBJS := $(call obj,$(INTV_SRCS))
TICALC_OBJS := $(call obj,$(TICALC_SRCS))
TRS80_OBJS := $(call obj,$(TRS80_SRCS))
SAMCOUPE_OBJS := $(call obj,$(SAMCOUPE_SRCS))
ENTERPRISE_OBJS := $(call obj,$(ENTERPRISE_SRCS))
CHANNELF_OBJS := $(call obj,$(CHANNELF_SRCS))
POKEMINI_OBJS := $(call obj,$(POKEMINI_SRCS))
V30MZ_OBJS := $(call obj,$(V30MZ_SRCS))
WS_OBJS := $(call obj,$(WS_SRCS))
VECTREX_OBJS := $(call obj,$(VECTREX_SRCS))
VECTREXR_OBJS := $(call obj,$(VECTREXR_SRCS))
ATARI_CHIPS_OBJS := $(call obj,$(ATARI_CHIPS_SRCS))
A8_OBJS := $(call obj,$(A8_SRCS))
SV_OBJS := $(call obj,$(SV_SRCS))
APPLE2_OBJS := $(call obj,$(APPLE2_SRCS))
C64_OBJS := $(call obj,$(C64_SRCS))
PC98_OBJS := $(call obj,$(PC98_SRCS))
INTEL_CHIPS_OBJS := $(call obj,$(INTEL_CHIPS_SRCS))
FLOPPY_CHIPS_OBJS := $(call obj,$(FLOPPY_CHIPS_SRCS))
ACIA_CHIPS_OBJS := $(call obj,$(ACIA_CHIPS_SRCS))
CIA_CHIPS_OBJS := $(call obj,$(CIA_CHIPS_SRCS))
AY_CHIPS_OBJS := $(call obj,$(AY_CHIPS_SRCS))
GCR1541_CHIPS_OBJS := $(call obj,$(GCR1541_CHIPS_SRCS))
SID_CHIPS_OBJS := $(call obj,$(SID_CHIPS_SRCS))
VIA_CHIPS_OBJS := $(call obj,$(VIA_CHIPS_SRCS))
MC6845_CHIPS_OBJS := $(call obj,$(MC6845_CHIPS_SRCS))
BBC_OBJS := $(call obj,$(BBC_SRCS))
VIC2_CHIPS_OBJS := $(call obj,$(VIC2_CHIPS_SRCS))
MFP_CHIPS_OBJS := $(call obj,$(MFP_CHIPS_SRCS))
ATARIST_OBJS := $(call obj,$(ATARIST_SRCS))
SEGACD_OBJS := $(call obj,$(SEGACD_SRCS))
X86_OBJS := $(call obj,$(X86_SRCS))
X64_OBJS := $(call obj,$(X64_SRCS))
ARM32_OBJS := $(call obj,$(ARM32_SRCS))
MIPS_OBJS := $(call obj,$(MIPS_SRCS))
PPC_OBJS := $(call obj,$(PPC_SRCS))
SPU_OBJS := $(call obj,$(SPU_SRCS))
RSP_OBJS := $(call obj,$(RSP_SRCS))
SWITCH_OBJS := $(call obj,$(SWITCH_SRCS))
VK_OBJS := $(call obj,$(VK_SRCS)) $(if $(XLATE_LIB),,$(BUILD)/obj/third_party/zstd/zstddeclib.o)
GB_OBJS := $(call obj,$(GB_SRCS))
GBX_OBJS := $(call obj,$(GBX_SRCS))
GB_TEST_OBJS := $(call obj,$(GB_TEST_SRCS))
GBA_OBJS := $(call obj,$(GBA_SRCS))
GBA_TEST_OBJS := $(call obj,$(GBA_TEST_SRCS))
GBAR_OBJS := $(call obj,$(GBAR_SRCS))
GBAR_TEST_OBJS := $(call obj,$(GBAR_TEST_SRCS))
LINUX_OBJS := $(call obj,$(LINUX_SRCS))
LINUX_TEST_OBJS := $(call obj,$(LINUX_TEST_SRCS))
MACOS_OBJS := $(call obj,$(MACOS_SRCS))
MACOS_TEST_OBJS := $(call obj,$(MACOS_TEST_SRCS))
i386obj = $(patsubst %.c,$(BUILD)/obj-i386/%.o,$(1))
x64obj = $(patsubst %.c,$(BUILD)/obj-x64/%.o,$(1))
LINUX_I386_OBJS := $(call i386obj,$(LINUX_I386_SRCS))
LINUX_I386_TEST_OBJS := $(call i386obj,$(LINUX_I386_TEST_SRCS))
LINUX_X64_OBJS := $(call x64obj,$(LINUX_X64_SRCS))
LINUX_X64_TEST_OBJS := $(call x64obj,$(LINUX_X64_TEST_SRCS))
ppcobj = $(patsubst %.c,$(BUILD)/obj-ppc/%.o,$(1))
LINUX_PPC_OBJS := $(call ppcobj,$(LINUX_PPC_SRCS))
LINUX_PPC_TEST_OBJS := $(call ppcobj,$(LINUX_PPC_TEST_SRCS))
armlxobj = $(patsubst %.c,$(BUILD)/obj-armlx/%.o,$(1))
LINUX_ARM_OBJS := $(call armlxobj,$(LINUX_ARM_SRCS))
LINUX_ARM_TEST_OBJS := $(call armlxobj,$(LINUX_ARM_TEST_SRCS))
macx64obj = $(patsubst %.c,$(BUILD)/obj-macx64/%.o,$(1))
MACOS_X64_OBJS := $(call macx64obj,$(MACOS_X64_SRCS))
MACOS_X64_TEST_OBJS := $(call macx64obj,$(MACOS_X64_TEST_SRCS))
SMS_OBJS := $(call obj,$(SMS_SRCS))
NEOGEO_OBJS := $(call obj,$(NEOGEO_SRCS))
NEOGEO_TEST_OBJS := $(call obj,$(NEOGEO_TEST_SRCS))
NEOGEO_TOOL_OBJS := $(call obj,$(NEOGEO_TOOL_SRCS))
NGP_OBJS := $(call obj,$(NGP_SRCS))
NGP_TEST_OBJS := $(call obj,$(NGP_TEST_SRCS))
NGP_TOOL_OBJS := $(call obj,$(NGP_TOOL_SRCS))
NGPR_OBJS := $(call obj,$(NGPR_SRCS))
NGPR_TEST_OBJS := $(call obj,$(NGPR_TEST_SRCS))
GC_OBJS := $(call obj,$(GC_SRCS))
GC_TEST_OBJS := $(call obj,$(GC_TEST_SRCS))
GCR_OBJS := $(call obj,$(GCR_SRCS))
GCR_TEST_OBJS := $(call obj,$(GCR_TEST_SRCS))
SMS_TEST_OBJS := $(call obj,$(SMS_TEST_SRCS))
SMS_TOOL_OBJS := $(call obj,$(SMS_TOOL_SRCS))
SMSR_OBJS := $(call obj,$(SMSR_SRCS) guests/genesis/run/ports_gen.c)
N64_OBJS := $(call obj,$(N64_SRCS))
N64_TEST_OBJS := $(call obj,$(N64_TEST_SRCS))
WIIU_OBJS := $(call obj,$(WIIU_SRCS))
WIIU_TEST_OBJS := $(call obj,$(WIIU_TEST_SRCS))
PS1_OBJS := $(call obj,$(PS1_SRCS))
PS1_TEST_OBJS := $(call obj,$(PS1_TEST_SRCS))
R3000A_OBJS := $(call obj,$(R3000A_SRCS))
R5900_OBJS := $(call obj,$(R5900_SRCS))
PS2_OBJS := $(call obj,$(PS2_SRCS))
ALLEGREX_OBJS := $(call obj,$(ALLEGREX_SRCS))
PSP_OBJS := $(call obj,$(PSP_SRCS))
XBOX_OBJS := $(call obj,$(XBOX_SRCS))
XBOX_MBEDTLS_OBJS := $(addprefix $(BUILD)/obj/xbox-mbedtls/,sha1.o platform_util.o)
XBOX_TEST_OBJS := $(call obj,$(XBOX_TEST_SRCS))
PS3_OBJS := $(call obj,$(PS3_SRCS))
PS3_SPU_OBJS := $(call obj,guests/ps3/spu_thread.c)
PS3_PPU_OBJS := $(filter-out $(PS3_SPU_OBJS),$(PS3_OBJS))
PS3_TEST_OBJS := $(call obj,$(PS3_TEST_SRCS))
PS3_SPU_TEST_OBJS := $(call obj,guests/ps3/tests/test_spu_thread.c)
PS3_PPU_TEST_OBJS := $(filter-out $(PS3_SPU_TEST_OBJS),$(PS3_TEST_OBJS))
XBOX360_OBJS := $(call obj,$(XBOX360_SRCS))
XBOX360_TEST_OBJS := $(call obj,$(XBOX360_TEST_SRCS))
R3000A_TEST_OBJS := $(call obj,$(R3000A_TEST_SRCS))
PS1R_OBJS := $(call obj,$(PS1R_SRCS))
N64R_OBJS := $(call obj,$(N64R_SRCS))
N64R_TEST_OBJS := $(call obj,$(N64R_TEST_SRCS))
NDSR_OBJS := $(call obj,$(NDSR_SRCS))
NDSR_TEST_OBJS := $(call obj,$(NDSR_TEST_SRCS))
NDS_OBJS := $(call obj,$(NDS_SRCS))
NDS_TEST_OBJS := $(call obj,$(NDS_TEST_SRCS))
CTR_OBJS := $(call obj,$(CTR_SRCS))
VITA_OBJS := $(call obj,$(VITA_SRCS))
CTR_TEST_OBJS := $(call obj,$(CTR_TEST_SRCS))
VITA_TEST_OBJS := $(call obj,$(VITA_TEST_SRCS))
RUNNER_OBJS := $(call obj,$(RUNNER_SRCS))
CORE_TEST_OBJS := $(call obj,$(CORE_TEST_SRCS))
ARM64_TEST_OBJS := $(call obj,$(ARM64_TEST_SRCS))
SM83_TEST_OBJS := $(call obj,$(SM83_TEST_SRCS))
Z80_TEST_OBJS := $(call obj,$(Z80_TEST_SRCS))
TLCS900H_TEST_OBJS := $(call obj,$(TLCS900H_TEST_SRCS))
M68K_TEST_OBJS := $(call obj,$(M68K_TEST_SRCS))
JOBJ_TEST_OBJS := $(call obj,$(JOBJ_TEST_SRCS))
MCS48_TEST_OBJS := $(call obj,$(MCS48_TEST_SRCS))
F8_TEST_OBJS := $(call obj,$(F8_TEST_SRCS))
M6809_TEST_OBJS := $(call obj,$(M6809_TEST_SRCS))
W65C816_TEST_OBJS := $(call obj,$(W65C816_TEST_SRCS))
SPC700_TEST_OBJS := $(call obj,$(SPC700_TEST_SRCS))
CP1610_TEST_OBJS := $(call obj,$(CP1610_TEST_SRCS))
V810_TEST_OBJS := $(call obj,$(V810_TEST_SRCS))
VB_TEST_OBJS := $(call obj,$(VB_TEST_SRCS))
S1C88_TEST_OBJS := $(call obj,$(S1C88_TEST_SRCS))
SH_TEST_OBJS := $(call obj,$(SH_TEST_SRCS))
SATURN_TEST_OBJS := $(call obj,$(SATURN_TEST_SRCS))
MOS6502_TEST_OBJS := $(call obj,$(MOS6502_TEST_SRCS))
GENESIS_TEST_OBJS := $(call obj,$(GENESIS_TEST_SRCS))
GENESIS_TOOL_OBJS := $(call obj,$(GENESIS_TOOL_SRCS))
DC_TEST_OBJS := $(call obj,$(DC_TEST_SRCS))
A2600_TEST_OBJS := $(call obj,$(A2600_TEST_SRCS))
NES_TEST_OBJS := $(call obj,$(NES_TEST_SRCS))
NES_TOOL_OBJS := $(call obj,$(NES_TOOL_SRCS))
PCE_TEST_OBJS := $(call obj,$(PCE_TEST_SRCS))
ORBIS_TEST_OBJS := $(call obj,$(ORBIS_TEST_SRCS))
ODYSSEY2_TEST_OBJS := $(call obj,$(ODYSSEY2_TEST_SRCS))
INTV_TEST_OBJS := $(call obj,$(INTV_TEST_SRCS))
TICALC_TEST_OBJS := $(call obj,$(TICALC_TEST_SRCS))
TRS80_TEST_OBJS := $(call obj,$(TRS80_TEST_SRCS))
SAMCOUPE_TEST_OBJS := $(call obj,$(SAMCOUPE_TEST_SRCS))
ENTERPRISE_TEST_OBJS := $(call obj,$(ENTERPRISE_TEST_SRCS))
CHANNELF_TEST_OBJS := $(call obj,$(CHANNELF_TEST_SRCS))
POKEMINI_TEST_OBJS := $(call obj,$(POKEMINI_TEST_SRCS))
V30MZ_TEST_OBJS := $(call obj,$(V30MZ_TEST_SRCS))
WS_TEST_OBJS := $(call obj,$(WS_TEST_SRCS))
VECTREX_TEST_OBJS := $(call obj,$(VECTREX_TEST_SRCS))
ATARI_CHIPS_TEST_OBJS := $(call obj,$(ATARI_CHIPS_TEST_SRCS))
A8_TEST_OBJS := $(call obj,$(A8_TEST_SRCS))
SV_TEST_OBJS := $(call obj,$(SV_TEST_SRCS))
APPLE2_TEST_OBJS := $(call obj,$(APPLE2_TEST_SRCS))
C64_TEST_OBJS := $(call obj,$(C64_TEST_SRCS))
PC98_TEST_OBJS := $(call obj,$(PC98_TEST_SRCS))
INTEL_CHIPS_TEST_OBJS := $(call obj,$(INTEL_CHIPS_TEST_SRCS))
FLOPPY_CHIPS_TEST_OBJS := $(call obj,$(FLOPPY_CHIPS_TEST_SRCS))
ACIA_CHIPS_TEST_OBJS := $(call obj,$(ACIA_CHIPS_TEST_SRCS))
CIA_CHIPS_TEST_OBJS := $(call obj,$(CIA_CHIPS_TEST_SRCS))
AY_CHIPS_TEST_OBJS := $(call obj,$(AY_CHIPS_TEST_SRCS))
GCR1541_CHIPS_TEST_OBJS := $(call obj,$(GCR1541_CHIPS_TEST_SRCS))
SID_CHIPS_TEST_OBJS := $(call obj,$(SID_CHIPS_TEST_SRCS))
VIA_CHIPS_TEST_OBJS := $(call obj,$(VIA_CHIPS_TEST_SRCS))
MC6845_CHIPS_TEST_OBJS := $(call obj,$(MC6845_CHIPS_TEST_SRCS))
BBC_TEST_OBJS := $(call obj,$(BBC_TEST_SRCS))
VIC2_CHIPS_TEST_OBJS := $(call obj,$(VIC2_CHIPS_TEST_SRCS))
MFP_CHIPS_TEST_OBJS := $(call obj,$(MFP_CHIPS_TEST_SRCS))
ATARIST_TEST_OBJS := $(call obj,$(ATARIST_TEST_SRCS))
SEGACD_TEST_OBJS := $(call obj,$(SEGACD_TEST_SRCS))
X86_TEST_OBJS := $(call obj,$(X86_TEST_SRCS))
X64_TEST_OBJS := $(call obj,$(X64_TEST_SRCS))
ARM32_TEST_OBJS := $(call obj,$(ARM32_TEST_SRCS))
MIPS_TEST_OBJS := $(call obj,$(MIPS_TEST_SRCS))
PPC_TEST_OBJS := $(call obj,$(PPC_TEST_SRCS))
SPU_TEST_OBJS := $(call obj,$(SPU_TEST_SRCS))
MIPS_TOOL_OBJS := $(call obj,$(MIPS_TOOL_SRCS))
RSP_TEST_OBJS := $(call obj,$(RSP_TEST_SRCS))
SWITCH_TEST_OBJS := $(call obj,$(SWITCH_TEST_SRCS))
VK_TEST_OBJS := $(call obj,$(VK_TEST_SRCS))
VK_DEMO_OBJS := $(call obj,$(VK_DEMO_SRCS))
VK_CHECK_OBJS := $(call obj,$(VK_CHECK_SRCS))
TC_OBJS := $(call obj,guests/switch/tests/tc.c)
RT_OBJS := $(CORE_OBJS) $(ARM64_OBJS) $(SWITCH_OBJS) $(VK_OBJS)

CORE_LIB := $(BUILD)/librelift_core.a
ARM64_LIB := $(BUILD)/librelift_arm64.a
SM83_LIB := $(BUILD)/librelift_sm83.a
Z80_LIB := $(BUILD)/librelift_z80.a
TLCS900H_LIB := $(BUILD)/librelift_tlcs900h.a
M68K_LIB := $(BUILD)/librelift_m68k.a
JOBJ_LIB := $(BUILD)/librelift_jobj.a
JVM_LIB := $(BUILD)/librelift_jvm.a
MCS48_LIB := $(BUILD)/librelift_mcs48.a
F8_LIB := $(BUILD)/librelift_f8.a
M6809_LIB := $(BUILD)/librelift_m6809.a
W65C816_LIB := $(BUILD)/librelift_w65c816.a
SPC700_LIB := $(BUILD)/librelift_spc700.a
CP1610_LIB := $(BUILD)/librelift_cp1610.a
V810_LIB := $(BUILD)/librelift_v810.a
VB_LIB := $(BUILD)/librelift_vb.a
S1C88_LIB := $(BUILD)/librelift_s1c88.a
SH_LIB := $(BUILD)/librelift_sh.a
SATURN_LIB := $(BUILD)/librelift_saturn.a
MOS6502_LIB := $(BUILD)/librelift_mos6502.a
GENESIS_LIB := $(BUILD)/librelift_genesis.a
DC_LIB := $(BUILD)/librelift_dreamcast.a
A2600_LIB := $(BUILD)/librelift_a2600.a
NES_LIB := $(BUILD)/librelift_nes.a
PCE_LIB := $(BUILD)/librelift_pce.a
ORBIS_LIB := $(BUILD)/librelift_orbis.a
ODYSSEY2_LIB := $(BUILD)/librelift_odyssey2.a
INTV_LIB := $(BUILD)/librelift_intv.a
TICALC_LIB := $(BUILD)/librelift_ticalc.a
TRS80_LIB := $(BUILD)/librelift_trs80.a
SAMCOUPE_LIB := $(BUILD)/librelift_samcoupe.a
ENTERPRISE_LIB := $(BUILD)/librelift_enterprise.a
CHANNELF_LIB := $(BUILD)/librelift_channelf.a
POKEMINI_LIB := $(BUILD)/librelift_pokemini.a
V30MZ_LIB := $(BUILD)/librelift_v30mz.a
WS_LIB := $(BUILD)/librelift_ws.a
VECTREX_LIB := $(BUILD)/librelift_vectrex.a
VECTREXR_LIB := $(BUILD)/librelift_vectrex_run.a
ATARI_CHIPS_LIB := $(BUILD)/librelift_chips_atari.a
A8_LIB := $(BUILD)/librelift_a8.a
SV_LIB := $(BUILD)/librelift_supervision.a
APPLE2_LIB := $(BUILD)/librelift_apple2.a
C64_LIB := $(BUILD)/librelift_c64.a
PC98_LIB := $(BUILD)/librelift_pc98.a
INTEL_CHIPS_LIB := $(BUILD)/librelift_chips_intel.a
FLOPPY_CHIPS_LIB := $(BUILD)/librelift_chips_floppy.a
ACIA_CHIPS_LIB := $(BUILD)/librelift_chips_acia6850.a
CIA_CHIPS_LIB := $(BUILD)/librelift_chips_cia.a
AY_CHIPS_LIB := $(BUILD)/librelift_chips_ay8910.a
GCR1541_CHIPS_LIB := $(BUILD)/librelift_chips_gcr1541.a
SID_CHIPS_LIB := $(BUILD)/librelift_chips_sid.a
VIA_CHIPS_LIB := $(BUILD)/librelift_chips_via6522.a
MC6845_CHIPS_LIB := $(BUILD)/librelift_chips_mc6845.a
BBC_LIB := $(BUILD)/librelift_bbc.a
VIC2_CHIPS_LIB := $(BUILD)/librelift_chips_vic2.a
MFP_CHIPS_LIB := $(BUILD)/librelift_chips_mfp68901.a
ATARIST_LIB := $(BUILD)/librelift_atarist.a
SEGACD_LIB := $(BUILD)/librelift_segacd.a
X86_LIB := $(BUILD)/librelift_x86.a
X64_LIB := $(BUILD)/librelift_x64.a
ARM32_LIB := $(BUILD)/librelift_arm32.a
MIPS_LIB := $(BUILD)/librelift_mips.a
PPC_LIB := $(BUILD)/librelift_ppc.a
SPU_LIB := $(BUILD)/librelift_spu.a
RSP_LIB := $(BUILD)/librelift_rsp.a
SWITCH_LIB := $(BUILD)/librelift_switch.a
VK_LIB := $(BUILD)/librelift_switch_vk.a
GBA_LIB := $(BUILD)/librelift_gba.a
GBX_LIB := $(BUILD)/librelift_gb_exact.a
GBAR_LIB := $(BUILD)/librelift_gba_run.a
LINUX_LIB := $(BUILD)/librelift_linux.a
SMS_LIB := $(BUILD)/librelift_sms.a
GC_LIB := $(BUILD)/librelift_gc.a
GCR_LIB := $(BUILD)/librelift_gc_run.a
SMSR_LIB := $(BUILD)/librelift_sms_run.a
N64_LIB := $(BUILD)/librelift_n64.a
WIIU_LIB := $(BUILD)/librelift_wiiu.a
PS1_LIB := $(BUILD)/librelift_ps1.a
R3000A_LIB := $(BUILD)/librelift_r3000a.a
R5900_LIB := $(BUILD)/librelift_r5900.a
PS2_LIB := $(BUILD)/librelift_ps2.a
ALLEGREX_LIB := $(BUILD)/librelift_allegrex.a
PSP_LIB := $(BUILD)/librelift_psp.a
XBOX_LIB := $(BUILD)/librelift_xbox.a
PS3_LIB := $(BUILD)/librelift_ps3.a
XBOX360_LIB := $(BUILD)/librelift_xbox360.a
PS1R_LIB := $(BUILD)/librelift_ps1_run.a
N64R_LIB := $(BUILD)/librelift_n64_run.a
NDSR_LIB := $(BUILD)/librelift_nds_run.a
NDS_LIB := $(BUILD)/librelift_nds.a
CTR_LIB := $(BUILD)/librelift_3ds.a
VITA_LIB := $(BUILD)/librelift_vita.a
STATIC := $(BUILD)/librelift_rt.a
SHARED := $(BUILD)/librelift_rt.$(SHLIB_EXT)
CORE_TESTS := $(BUILD)/core_tests
ARM64_TESTS := $(BUILD)/arm64_tests
SM83_TESTS := $(BUILD)/sm83_tests
Z80_TESTS := $(BUILD)/z80_tests
TLCS900H_TESTS := $(BUILD)/tlcs900h_tests
M68K_TESTS := $(BUILD)/m68k_tests
JOBJ_TESTS := $(BUILD)/jobj_tests
MCS48_TESTS := $(BUILD)/mcs48_tests
F8_TESTS := $(BUILD)/f8_tests
M6809_TESTS := $(BUILD)/m6809_tests
W65C816_TESTS := $(BUILD)/w65c816_tests
SPC700_TESTS := $(BUILD)/spc700_tests
CP1610_TESTS := $(BUILD)/cp1610_tests
V810_TESTS := $(BUILD)/v810_tests
VB_TESTS := $(BUILD)/vb_tests
S1C88_TESTS := $(BUILD)/s1c88_tests
SH_TESTS := $(BUILD)/sh_tests
SATURN_TESTS := $(BUILD)/saturn_tests
MOS6502_TESTS := $(BUILD)/mos6502_tests
GENESIS_TESTS := $(BUILD)/genesis_tests
DC_TESTS := $(BUILD)/dreamcast_tests
GENESIS_VDP_REPLAY := $(BUILD)/genesis_vdp_replay
GENESIS_YM2612_SCRIPT := $(BUILD)/genesis_ym2612_script
A2600_TESTS := $(BUILD)/a2600_tests
NES_TESTS := $(BUILD)/nes_tests
NES_APU_SCRIPT := $(BUILD)/nes_apu_script
NES_PPU_SCRIPT := $(BUILD)/nes_ppu_script
NES_DMA_SCRIPT := $(BUILD)/nes_dma_script
NES_MAPPER_SCRIPT := $(BUILD)/nes_mapper_script
PCE_TESTS := $(BUILD)/pce_tests
ORBIS_TESTS := $(BUILD)/orbis_tests
ODYSSEY2_TESTS := $(BUILD)/odyssey2_tests
INTV_TESTS := $(BUILD)/intv_tests
TICALC_TESTS := $(BUILD)/ticalc_tests
TRS80_TESTS := $(BUILD)/trs80_tests
SAMCOUPE_TESTS := $(BUILD)/samcoupe_tests
ENTERPRISE_TESTS := $(BUILD)/enterprise_tests
CHANNELF_TESTS := $(BUILD)/channelf_tests
POKEMINI_TESTS := $(BUILD)/pokemini_tests
V30MZ_TESTS := $(BUILD)/v30mz_tests
WS_TESTS := $(BUILD)/ws_tests
WS_SYNTH_DIR := $(BUILD)/ws-synth-c
WS_SYNTH := $(BUILD)/ws_synth
VECTREX_TESTS := $(BUILD)/vectrex_tests
ATARI_CHIPS_TESTS := $(BUILD)/atari_chips_tests
A8_TESTS := $(BUILD)/a8_tests
SV_TESTS := $(BUILD)/supervision_tests
APPLE2_TESTS := $(BUILD)/apple2_tests
C64_TESTS := $(BUILD)/c64_tests
PC98_TESTS := $(BUILD)/pc98_tests
INTEL_CHIPS_TESTS := $(BUILD)/intel_chips_tests
FLOPPY_CHIPS_TESTS := $(BUILD)/floppy_chips_tests
ACIA_CHIPS_TESTS := $(BUILD)/acia6850_tests
CIA_CHIPS_TESTS := $(BUILD)/cia_chips_tests
AY_CHIPS_TESTS := $(BUILD)/ay8910_chips_tests
GCR1541_CHIPS_TESTS := $(BUILD)/gcr1541_chips_tests
SID_CHIPS_TESTS := $(BUILD)/sid_chips_tests
VIA_CHIPS_TESTS := $(BUILD)/via6522_tests
MC6845_CHIPS_TESTS := $(BUILD)/mc6845_tests
BBC_TESTS := $(BUILD)/bbc_tests
VIC2_CHIPS_TESTS := $(BUILD)/vic2_chips_tests
MFP_CHIPS_TESTS := $(BUILD)/mfp68901_chips_tests
ATARIST_TESTS := $(BUILD)/atarist_tests
SEGACD_TESTS := $(BUILD)/segacd_tests
X86_TESTS := $(BUILD)/x86_tests
X64_TESTS := $(BUILD)/x64_tests
ARM32_TESTS := $(BUILD)/arm32_tests
MIPS_TESTS := $(BUILD)/mips_tests
PPC_TESTS := $(BUILD)/ppc_tests
SPU_TESTS := $(BUILD)/spu_tests
MIPS_FPU_CASES := $(BUILD)/mips_fpu_cases
RSP_TESTS := $(BUILD)/rsp_tests
SWITCH_TESTS := $(BUILD)/switch_tests
VK_TESTS := $(BUILD)/switch_vk_tests
GB_TESTS := $(BUILD)/gb_tests
GBA_TESTS := $(BUILD)/gba_tests
GBAR_TESTS := $(BUILD)/gba_run_tests
LINUX_TESTS := $(BUILD)/linux_tests
MACOS_TESTS := $(BUILD)/macos_tests
# The i386 layer's tests wrap glibc host libraries (tg.c uses dladdr1 and fopencookie): glibc Linux hosts only.
LINUX_I386_TESTS := $(if $(and $(findstring linux,$(MACHINE)),$(if $(ANDROID),,1)),$(BUILD)/linux_i386_tests)
LINUX_X64_TESTS := $(BUILD)/linux_x64_tests
LINUX_PPC_TESTS := $(BUILD)/linux_ppc_tests
LINUX_ARM_TESTS := $(BUILD)/linux_arm_tests
LINUX_MIPS_TESTS := $(BUILD)/linux_mips_tests $(BUILD)/linux_mipsel_tests
MACOS_X64_TESTS := $(BUILD)/macos_x64_tests
SMS_TESTS := $(BUILD)/sms_tests
GC_TESTS := $(BUILD)/gc_tests
GCR_TESTS := $(BUILD)/gc_run_tests
SMS_PSG_SCRIPT := $(BUILD)/sms_psg_script
SMS_YM2413_SCRIPT := $(BUILD)/sms_ym2413_script
NEOGEO_TESTS := $(BUILD)/neogeo_tests
NEOGEO_YM2610_SCRIPT := $(BUILD)/neogeo_ym2610_script
NGP_TESTS := $(BUILD)/ngp_tests
NGP_T6W28_SCRIPT := $(BUILD)/ngp_t6w28_script
NGP_KGE_SCRIPT := $(BUILD)/ngp_kge_script
NGPR_TESTS := $(BUILD)/ngp_run_tests
SMS_AY_SCRIPT := $(BUILD)/sms_ay_script
N64_TESTS := $(BUILD)/n64_tests
WIIU_TESTS := $(BUILD)/wiiu_tests
PS3_TESTS := $(BUILD)/ps3_tests
XBOX360_TESTS := $(BUILD)/xbox360_tests
PS1_TESTS := $(BUILD)/ps1_tests
XBOX_TESTS := $(BUILD)/xbox_tests
R3000A_TESTS := $(BUILD)/r3000a_tests
N64R_TESTS := $(BUILD)/n64_run_tests
NDSR_TESTS := $(BUILD)/nds_run_tests
NDS_TESTS := $(BUILD)/nds_tests
CTR_TESTS := $(BUILD)/3ds_tests
VITA_TESTS := $(BUILD)/vita_tests
VK_PRESENT := $(BUILD)/vk_present
VK_CHECK := $(BUILD)/relift_compile_check
TESTS := $(CORE_TESTS) $(ARM64_TESTS) $(SM83_TESTS) $(Z80_TESTS) $(X86_TESTS) $(X64_TESTS) $(ARM32_TESTS) $(MIPS_TESTS) $(PPC_TESTS) $(SPU_TESTS) $(RSP_TESTS) $(SWITCH_TESTS) $(BUILD)/warm_tests $(LINUX_TESTS) $(LINUX_I386_TESTS) $(LINUX_X64_TESTS) $(LINUX_PPC_TESTS) $(LINUX_ARM_TESTS) $(LINUX_MIPS_TESTS) $(MACOS_TESTS) $(MACOS_X64_TESTS) $(VK_TESTS) $(GB_TESTS) $(GBA_TESTS) $(GBAR_TESTS) $(SMS_TESTS) $(N64_TESTS) $(N64R_TESTS) $(WIIU_TESTS) $(PS3_TESTS) $(XBOX360_TESTS) $(PS1_TESTS) $(R3000A_TESTS) $(GC_TESTS) $(GCR_TESTS) $(SMS_PSG_SCRIPT) $(SMS_YM2413_SCRIPT) $(SMS_AY_SCRIPT) $(NEOGEO_TESTS) $(NEOGEO_YM2610_SCRIPT) $(NGP_TESTS) $(NGP_T6W28_SCRIPT) $(NGP_KGE_SCRIPT) $(NDS_TESTS) $(NDSR_TESTS) $(CTR_TESTS) $(VK_PRESENT)
TESTS += $(TLCS900H_TESTS)
TESTS += $(XBOX_TESTS)
TESTS += $(NGPR_TESTS)
TESTS += $(M68K_TESTS)
TESTS += $(JOBJ_TESTS)
TESTS += $(MCS48_TESTS)
TESTS += $(F8_TESTS)
TESTS += $(M6809_TESTS)
TESTS += $(W65C816_TESTS)
TESTS += $(SPC700_TESTS)
TESTS += $(CP1610_TESTS)
TESTS += $(V810_TESTS) $(VB_TESTS)
TESTS += $(S1C88_TESTS)
TESTS += $(SH_TESTS)
TESTS += $(SATURN_TESTS)
TESTS += $(MOS6502_TESTS)
TESTS += $(GENESIS_TESTS) $(GENESIS_VDP_REPLAY) $(GENESIS_YM2612_SCRIPT)
TESTS += $(DC_TESTS)
TESTS += $(A2600_TESTS)
TESTS += $(NES_TESTS) $(NES_APU_SCRIPT)
TESTS += $(NES_PPU_SCRIPT)
TESTS += $(NES_DMA_SCRIPT)
TESTS += $(NES_MAPPER_SCRIPT)
TESTS += $(PCE_TESTS)
TESTS += $(ORBIS_TESTS)
TESTS += $(ODYSSEY2_TESTS)
TESTS += $(INTV_TESTS)
TESTS += $(TICALC_TESTS)
TESTS += $(TRS80_TESTS)
TESTS += $(SAMCOUPE_TESTS)
TESTS += $(ENTERPRISE_TESTS)
TESTS += $(CHANNELF_TESTS)
TESTS += $(POKEMINI_TESTS)
TESTS += $(V30MZ_TESTS)
TESTS += $(WS_TESTS)
TESTS += $(VECTREX_TESTS)
TESTS += $(VITA_TESTS)
TESTS += $(ATARI_CHIPS_TESTS)
TESTS += $(A8_TESTS)
TESTS += $(SV_TESTS)
TESTS += $(APPLE2_TESTS)
TESTS += $(C64_TESTS)
TESTS += $(PC98_TESTS)
TESTS += $(INTEL_CHIPS_TESTS)
TESTS += $(FLOPPY_CHIPS_TESTS)
TESTS += $(ACIA_CHIPS_TESTS)
TESTS += $(CIA_CHIPS_TESTS)
TESTS += $(AY_CHIPS_TESTS)
TESTS += $(GCR1541_CHIPS_TESTS)
TESTS += $(SID_CHIPS_TESTS)
TESTS += $(VIA_CHIPS_TESTS)
TESTS += $(MC6845_CHIPS_TESTS)
TESTS += $(BBC_TESTS)
TESTS += $(VIC2_CHIPS_TESTS)
TESTS += $(MFP_CHIPS_TESTS)
TESTS += $(ATARIST_TESTS)
TESTS += $(SEGACD_TESTS)
CRASH_OBJS := $(call obj,core/crash.c core/crash_posix.c core/crash_win.c) $(FIBER_OBJS)
CRASH_TEST_OBJS := $(call obj,core/tests/crash/crash_test.c)
CRASH_TEST := $(BUILD)/crash_test$(EXE)
FIBER_TEST_OBJS := $(call obj,core/tests/fiber/fiber_tests.c)
FIBER_TESTS := $(BUILD)/fiber_tests$(EXE)
SCHED_BENCH_OBJS := $(call obj,core/tests/bench/sched_bench.c)
SCHED_BENCH := $(BUILD)/sched_bench$(EXE)
PORTABLE := $(CRASH_TEST) $(FIBER_TESTS) $(SCHED_BENCH)

GBDEV_LIB ?=

# The device comparison against the rustyboi oracle (check/oracle/rustyboi):
#   check/oracle/rustyboi/build.sh
#   make GBORACLE_LIB=~/.cache/relift/gb-oracle/lib/librelift_gb_oracle.a gb-devcmp GBCMP_ROMS="a.gb b.gbc"
GBORACLE_LIB ?=
GBCMP_ROMS ?=
GBCMP_FRAMES ?= 60
GBCMP_MODEL ?= cgb
GBCMP_SRCS := guests/gb/devtests/devcmp.c guests/gb/devtests/sm83.c
GBCMP_OBJS := $(call obj,$(GBCMP_SRCS))
GBCMP := $(BUILD)/gb_devcmp$(EXE)

.PHONY: host-check
.PHONY: compile-check compile-check-test all libs test portable gb-devcmp test-portable charter print-ldlibs gdb-test sched-bench vk-present clean
all: $(MIPS_FPU_CASES) $(CORE_LIB) $(ARM64_LIB) $(SM83_LIB) $(Z80_LIB) $(X86_LIB) $(X64_LIB) $(ARM32_LIB) $(MIPS_LIB) $(PPC_LIB) $(SPU_LIB) $(WIIU_LIB) $(RSP_LIB) $(SWITCH_LIB) $(LINUX_LIB) $(VK_LIB) $(GBA_LIB) $(GBX_LIB) $(GBAR_LIB) $(SMS_LIB) $(SMSR_LIB) $(N64_LIB) $(N64R_LIB) $(PS1_LIB) $(R3000A_LIB) $(PS1R_LIB) $(R5900_LIB) $(PS2_LIB) $(PS3_LIB) $(XBOX360_LIB) $(ALLEGREX_LIB) $(PSP_LIB) $(XBOX_LIB) $(NDS_LIB) $(NDSR_LIB) $(CTR_LIB) $(STATIC) $(SHARED) $(TESTS) $(PORTABLE) $(GC_LIB) $(GCR_LIB)
all: $(TLCS900H_LIB)
all: $(M68K_LIB)
all: $(JOBJ_LIB)
all: $(JVM_LIB)
all: $(MCS48_LIB)
all: $(F8_LIB)
all: $(M6809_LIB)
all: $(W65C816_LIB)
all: $(SPC700_LIB)
all: $(CP1610_LIB)
all: $(V810_LIB) $(VB_LIB)
all: $(S1C88_LIB)
all: $(SH_LIB)
all: $(SATURN_LIB)
all: $(MOS6502_LIB)
all: $(GENESIS_LIB)
all: $(DC_LIB)
all: $(A2600_LIB)
all: $(NES_LIB)
all: $(PCE_LIB)
all: $(ORBIS_LIB)
all: $(ODYSSEY2_LIB)
all: $(INTV_LIB)
all: $(TICALC_LIB)
all: $(TRS80_LIB)
all: $(SAMCOUPE_LIB)
all: $(ENTERPRISE_LIB)
all: $(CHANNELF_LIB)
all: $(POKEMINI_LIB)
all: $(V30MZ_LIB)
all: $(WS_LIB)
all: $(VECTREX_LIB) $(VECTREXR_LIB)
all: $(VITA_LIB)
all: $(ATARI_CHIPS_LIB)
all: $(A8_LIB)
all: $(SV_LIB)
all: $(APPLE2_LIB)
all: $(C64_LIB)
all: $(PC98_LIB)
all: $(INTEL_CHIPS_LIB)
all: $(FLOPPY_CHIPS_LIB)
all: $(ACIA_CHIPS_LIB)
all: $(CIA_CHIPS_LIB)
all: $(AY_CHIPS_LIB)
all: $(GCR1541_CHIPS_LIB)
all: $(SID_CHIPS_LIB)
all: $(VIA_CHIPS_LIB)
all: $(MC6845_CHIPS_LIB)
all: $(BBC_LIB)
all: $(VIC2_CHIPS_LIB)
all: $(MFP_CHIPS_LIB)
all: $(ATARIST_LIB)
all: $(SEGACD_LIB)
libs: $(CORE_LIB) $(ARM64_LIB) $(SM83_LIB) $(Z80_LIB) $(X86_LIB) $(X64_LIB) $(ARM32_LIB) $(MIPS_LIB) $(PPC_LIB) $(SPU_LIB) $(WIIU_LIB) $(RSP_LIB) $(SWITCH_LIB) $(LINUX_LIB) $(VK_LIB) $(GBA_LIB) $(GBX_LIB) $(GBAR_LIB) $(SMS_LIB) $(SMSR_LIB) $(N64_LIB) $(N64R_LIB) $(PS1_LIB) $(R3000A_LIB) $(PS1R_LIB) $(R5900_LIB) $(PS2_LIB) $(PS3_LIB) $(XBOX360_LIB) $(ALLEGREX_LIB) $(PSP_LIB) $(NDS_LIB) $(NDSR_LIB) $(CTR_LIB) $(STATIC) $(SHARED) $(GC_LIB) $(GCR_LIB)
libs: $(TLCS900H_LIB)
libs: $(M68K_LIB)
libs: $(JOBJ_LIB)
libs: $(JVM_LIB)
libs: $(MCS48_LIB)
libs: $(F8_LIB)
libs: $(M6809_LIB)
libs: $(W65C816_LIB)
libs: $(SPC700_LIB)
libs: $(CP1610_LIB)
libs: $(V810_LIB) $(VB_LIB)
libs: $(S1C88_LIB)
libs: $(SH_LIB)
libs: $(SATURN_LIB)
libs: $(MOS6502_LIB)
libs: $(GENESIS_LIB)
libs: $(DC_LIB)
libs: $(A2600_LIB)
libs: $(NES_LIB)
libs: $(PCE_LIB)
libs: $(ORBIS_LIB)
libs: $(ODYSSEY2_LIB)
libs: $(INTV_LIB)
libs: $(TICALC_LIB)
libs: $(TRS80_LIB)
libs: $(SAMCOUPE_LIB)
libs: $(ENTERPRISE_LIB)
libs: $(CHANNELF_LIB)
libs: $(POKEMINI_LIB)
libs: $(V30MZ_LIB)
libs: $(WS_LIB)
libs: $(VECTREX_LIB) $(VECTREXR_LIB)
libs: $(VITA_LIB)
libs: $(ATARI_CHIPS_LIB)
libs: $(A8_LIB)
libs: $(SV_LIB)
libs: $(APPLE2_LIB)
libs: $(C64_LIB)
libs: $(PC98_LIB)
libs: $(INTEL_CHIPS_LIB)
libs: $(FLOPPY_CHIPS_LIB)
libs: $(ACIA_CHIPS_LIB)
libs: $(CIA_CHIPS_LIB)
libs: $(AY_CHIPS_LIB)
libs: $(GCR1541_CHIPS_LIB)
libs: $(SID_CHIPS_LIB)
libs: $(VIA_CHIPS_LIB)
libs: $(MC6845_CHIPS_LIB)
libs: $(BBC_LIB)
libs: $(VIC2_CHIPS_LIB)
libs: $(MFP_CHIPS_LIB)
libs: $(ATARIST_LIB)
libs: $(SEGACD_LIB)
libs: $(XBOX_LIB)
portable: $(PORTABLE)

.PHONY: jobj_tests
jobj_tests: $(JOBJ_TESTS)

.PHONY: cross-gb cross-gba cross-sms cross-n64 cross-nds cross-3ds cross-vita cross-tests-gb cross-tests-gba cross-tests-sms cross-tests-n64 cross-tests-nds cross-tests-3ds cross-tests-vita
cross-gb: $(CORE_LIB) $(SM83_LIB) $(GBX_LIB)
cross-gba: $(CORE_LIB) $(ARM32_LIB) $(GBA_LIB) $(GBAR_LIB)
cross-sms: $(CORE_LIB) $(Z80_LIB) $(SMS_LIB) $(SMSR_LIB)
cross-n64: $(CORE_LIB) $(MIPS_LIB) $(RSP_LIB) $(N64_LIB) $(N64R_LIB)
cross-nds: $(CORE_LIB) $(ARM32_LIB) $(NDS_LIB) $(NDSR_LIB)
cross-3ds: $(CORE_LIB) $(ARM32_LIB) $(CTR_LIB)
cross-vita: $(CORE_LIB) $(ARM32_LIB) $(VITA_LIB)
cross-tests-gb: $(SM83_TESTS) $(GB_TESTS)
cross-tests-gba: $(ARM32_TESTS) $(GBA_TESTS) $(GBAR_TESTS)
cross-tests-sms: $(Z80_TESTS) $(SMS_TESTS)
cross-tests-n64: $(MIPS_TESTS) $(RSP_TESTS) $(N64_TESTS) $(N64R_TESTS)
cross-tests-nds: $(ARM32_TESTS) $(NDS_TESTS) $(NDSR_TESTS)
cross-tests-3ds: $(ARM32_TESTS) $(CTR_TESTS)
cross-tests-vita: $(ARM32_TESTS) $(VITA_TESTS)

$(BUILD)/obj/host/metalfx.o: host/metalfx.m $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) -c $< -o $@

$(filter-out $(CORE_ASM_OBJS) $(METALFX_OBJ),$(CORE_OBJS)): $(BUILD)/obj/%.o: %.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) -c $< -o $@

$(CORE_ASM_OBJS): $(BUILD)/obj/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) -g -c $< -o $@

$(ARM64_ASM_OBJS): $(BUILD)/obj/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) -g -c $< -o $@

$(filter-out $(ARM64_ASM_OBJS),$(ARM64_OBJS)): $(BUILD)/obj/%.o: %.c $(ARM64_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ARM64_INC) $(CFLAGS) -c $< -o $@

$(SM83_OBJS): $(BUILD)/obj/%.o: %.c $(SM83_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SM83_INC) $(CFLAGS) -c $< -o $@
$(Z80_OBJS): $(BUILD)/obj/%.o: %.c $(Z80_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(Z80_INC) $(CFLAGS) -c $< -o $@
$(TLCS900H_OBJS): $(BUILD)/obj/%.o: %.c $(TLCS900H_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(TLCS900H_INC) $(CFLAGS) -c $< -o $@
$(M68K_OBJS): $(BUILD)/obj/%.o: %.c $(M68K_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(M68K_INC) $(CFLAGS) -c $< -o $@
$(JOBJ_OBJS): $(BUILD)/obj/%.o: %.c $(JOBJ_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(JOBJ_INC) $(CFLAGS) -c $< -o $@

$(JVM_OBJS): $(BUILD)/obj/%.o: %.c $(JVM_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(JVM_INC) $(CFLAGS) -c $< -o $@
$(MCS48_OBJS): $(BUILD)/obj/%.o: %.c $(MCS48_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MCS48_INC) $(CFLAGS) -c $< -o $@
$(F8_OBJS): $(BUILD)/obj/%.o: %.c $(F8_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(F8_INC) $(CFLAGS) -c $< -o $@

$(M6809_OBJS): $(BUILD)/obj/%.o: %.c $(M6809_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(M6809_INC) $(CFLAGS) -c $< -o $@
$(W65C816_OBJS): $(BUILD)/obj/%.o: %.c $(W65C816_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(W65C816_INC) $(CFLAGS) -c $< -o $@
$(SPC700_OBJS): $(BUILD)/obj/%.o: %.c $(SPC700_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SPC700_INC) $(CFLAGS) -c $< -o $@
$(CP1610_OBJS): $(BUILD)/obj/%.o: %.c $(CP1610_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CP1610_INC) $(CFLAGS) -c $< -o $@
$(V810_OBJS): $(BUILD)/obj/%.o: %.c $(V810_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(V810_INC) $(CFLAGS) -c $< -o $@
$(VB_OBJS): $(BUILD)/obj/%.o: %.c $(VB_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VB_INC) $(CFLAGS) -c $< -o $@
$(S1C88_OBJS): $(BUILD)/obj/%.o: %.c $(S1C88_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(S1C88_INC) $(CFLAGS) -c $< -o $@
$(SH_OBJS): $(BUILD)/obj/%.o: %.c $(SH_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SH_INC) $(CFLAGS) -c $< -o $@
$(SATURN_OBJS): $(BUILD)/obj/%.o: %.c $(SATURN_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SATURN_INC) $(CFLAGS) -c $< -o $@
$(MOS6502_OBJS): $(BUILD)/obj/%.o: %.c $(MOS6502_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MOS6502_INC) $(CFLAGS) -c $< -o $@
$(GENESIS_OBJS) $(GENESIS_TOOL_OBJS): $(BUILD)/obj/%.o: %.c $(GENESIS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GENESIS_INC) $(CFLAGS) -c $< -o $@
$(DC_OBJS): $(BUILD)/obj/%.o: %.c $(DC_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(DC_INC) $(CFLAGS) -c $< -o $@
$(A2600_OBJS): $(BUILD)/obj/%.o: %.c $(A2600_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(A2600_INC) $(CFLAGS) -c $< -o $@
$(NES_OBJS): $(BUILD)/obj/%.o: %.c $(NES_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NES_INC) $(CFLAGS) -c $< -o $@
$(PCE_OBJS): $(BUILD)/obj/%.o: %.c $(PCE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PCE_INC) $(CFLAGS) -c $< -o $@

$(ORBIS_OBJS): $(BUILD)/obj/%.o: %.c $(ORBIS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ORBIS_INC) $(CFLAGS) -c $< -o $@
$(BUILD)/obj/guests/orbis/draw.o: guests/orbis/logexp_table.inc guests/orbis/rsq_table.inc
$(ODYSSEY2_OBJS): $(BUILD)/obj/%.o: %.c $(ODYSSEY2_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ODYSSEY2_INC) $(CFLAGS) -c $< -o $@
$(INTV_OBJS): $(BUILD)/obj/%.o: %.c $(INTV_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(INTV_INC) $(CFLAGS) -c $< -o $@
$(TICALC_OBJS): $(BUILD)/obj/%.o: %.c $(TICALC_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(TICALC_INC) $(CFLAGS) -c $< -o $@
$(TRS80_OBJS): $(BUILD)/obj/%.o: %.c $(TRS80_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(TRS80_INC) $(CFLAGS) -c $< -o $@
$(SAMCOUPE_OBJS): $(BUILD)/obj/%.o: %.c $(SAMCOUPE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SAMCOUPE_INC) $(CFLAGS) -c $< -o $@
$(ENTERPRISE_OBJS): $(BUILD)/obj/%.o: %.c $(ENTERPRISE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ENTERPRISE_INC) $(CFLAGS) -c $< -o $@
$(CHANNELF_OBJS): $(BUILD)/obj/%.o: %.c $(CHANNELF_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CHANNELF_INC) $(CFLAGS) -c $< -o $@
$(POKEMINI_OBJS): $(BUILD)/obj/%.o: %.c $(POKEMINI_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(POKEMINI_INC) $(CFLAGS) -c $< -o $@
$(V30MZ_OBJS): $(BUILD)/obj/%.o: %.c $(V30MZ_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(V30MZ_INC) $(CFLAGS) -c $< -o $@
$(WS_OBJS): $(BUILD)/obj/%.o: %.c $(WS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(WS_INC) $(CFLAGS) -c $< -o $@
$(filter-out $(BUILD)/obj/third_party/%,$(VECTREX_OBJS)): $(BUILD)/obj/%.o: %.c $(VECTREX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VECTREX_INC) $(CFLAGS) -c $< -o $@
$(VECTREXR_OBJS): $(BUILD)/obj/%.o: %.c $(VECTREXR_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VECTREXR_INC) $(CFLAGS) -c $< -o $@
$(FLOPPY_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(FLOPPY_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(FLOPPY_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(ACIA_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(ACIA_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ACIA_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(CIA_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(CIA_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CIA_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(filter-out $(BUILD)/obj/third_party/%,$(AY_CHIPS_OBJS)): $(BUILD)/obj/%.o: %.c $(AY_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(AY_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(GCR1541_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(GCR1541_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GCR1541_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(SID_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(SID_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SID_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(VIA_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(VIA_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VIA_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(MC6845_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(MC6845_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MC6845_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(BBC_OBJS): $(BUILD)/obj/%.o: %.c $(BBC_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(BBC_INC) $(CFLAGS) -c $< -o $@
$(VIC2_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(VIC2_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VIC2_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(MFP_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(MFP_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MFP_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(ATARIST_OBJS): $(BUILD)/obj/%.o: %.c $(ATARIST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ATARIST_INC) $(CFLAGS) -c $< -o $@
$(ATARI_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(ATARI_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ATARI_CHIPS_INC) $(CFLAGS) -c $< -o $@
$(A8_OBJS): $(BUILD)/obj/%.o: %.c $(A8_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(A8_INC) $(CFLAGS) -c $< -o $@
$(SV_OBJS): $(BUILD)/obj/%.o: %.c $(SV_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SV_INC) $(CFLAGS) -c $< -o $@
$(APPLE2_OBJS): $(BUILD)/obj/%.o: %.c $(APPLE2_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(APPLE2_INC) $(CFLAGS) -c $< -o $@
$(C64_OBJS): $(BUILD)/obj/%.o: %.c $(C64_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(C64_INC) $(CFLAGS) -c $< -o $@
$(PC98_OBJS): $(BUILD)/obj/%.o: %.c $(PC98_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PC98_INC) $(CFLAGS) -c $< -o $@
$(INTEL_CHIPS_OBJS): $(BUILD)/obj/%.o: %.c $(INTEL_CHIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(INTEL_CHIPS_INC) $(CFLAGS) -c $< -o $@

$(SM83_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SM83_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SM83_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(Z80_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(Z80_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(Z80_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(TLCS900H_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(TLCS900H_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(TLCS900H_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(M68K_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(M68K_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(M68K_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(JOBJ_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(JOBJ_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(JOBJ_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(MCS48_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(MCS48_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MCS48_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(F8_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(F8_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(F8_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(M6809_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(M6809_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(M6809_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(W65C816_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(W65C816_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(W65C816_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(SPC700_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SPC700_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SPC700_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(CP1610_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CP1610_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CP1610_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(V810_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(V810_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(V810_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(VB_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(VB_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VB_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(S1C88_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(S1C88_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(S1C88_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(SH_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SH_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SH_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(SATURN_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SATURN_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SATURN_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(MOS6502_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(MOS6502_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MOS6502_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(GENESIS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(GENESIS_HDRS) $(RUNNER_HDRS) guests/genesis/run/genesismain.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GENESIS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(DC_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(DC_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(DC_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(A2600_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(A2600_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(A2600_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(NES_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(NES_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NES_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(NES_TOOL_OBJS): $(BUILD)/obj/%.o: %.c $(NES_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NES_INC) $(CFLAGS) -c $< -o $@
$(PCE_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(PCE_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PCE_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(ORBIS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ORBIS_HDRS) $(RUNNER_HDRS) $(wildcard guests/orbis/tests/compute*_spv.inc)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ORBIS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(ODYSSEY2_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ODYSSEY2_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ODYSSEY2_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(INTV_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(INTV_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(INTV_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(TICALC_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(TICALC_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(TICALC_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(TRS80_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(TRS80_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(TRS80_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(SAMCOUPE_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SAMCOUPE_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SAMCOUPE_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(ENTERPRISE_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ENTERPRISE_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ENTERPRISE_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(CHANNELF_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CHANNELF_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CHANNELF_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(POKEMINI_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(POKEMINI_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(POKEMINI_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(V30MZ_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(V30MZ_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(V30MZ_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(WS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(WS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(WS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(VECTREX_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(VECTREXR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VECTREXR_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(FLOPPY_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(FLOPPY_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(FLOPPY_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(ACIA_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ACIA_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ACIA_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(CIA_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CIA_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CIA_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(AY_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(AY_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(AY_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(GCR1541_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(GCR1541_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GCR1541_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(SID_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SID_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SID_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(VIA_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(VIA_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VIA_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(MC6845_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(MC6845_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MC6845_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(BBC_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(BBC_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(BBC_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(VIC2_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(VIC2_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VIC2_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(MFP_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(MFP_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MFP_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(ATARIST_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ATARIST_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ATARIST_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(ATARI_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ATARI_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ATARI_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(A8_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(A8_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(A8_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(SV_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SV_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SV_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(APPLE2_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(APPLE2_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(APPLE2_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(C64_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(C64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(C64_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(PC98_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(PC98_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PC98_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(INTEL_CHIPS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(INTEL_CHIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(INTEL_CHIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(SEGACD_OBJS): $(BUILD)/obj/%.o: %.c $(SEGACD_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SEGACD_INC) $(CFLAGS) -c $< -o $@
$(SEGACD_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SEGACD_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SEGACD_INC) -Iguests $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(call obj,guests/segacd/run/segacdmain.c): $(BUILD)/obj/%.o: %.c $(SEGACD_HDRS) guests/segacd/run/segacdmain.h guests/genesis/run/genesismain.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GENESIS_INC) -Iguests -Iguests/genesis/run $(CFLAGS) -c $< -o $@

$(X86_OBJS): $(BUILD)/obj/%.o: %.c $(X86_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(X86_INC) $(CFLAGS) -c $< -o $@

$(X86_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(X86_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(X86_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(X64_OBJS): $(BUILD)/obj/%.o: %.c $(X64_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(X64_INC) $(CFLAGS) -c $< -o $@

$(X64_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(X64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(X64_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(ARM32_OBJS): $(BUILD)/obj/%.o: %.c $(ARM32_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ARM32_INC) $(CFLAGS) -c $< -o $@

$(ARM32_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ARM32_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ARM32_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(MIPS_OBJS): $(BUILD)/obj/%.o: %.c $(MIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MIPS_INC) $(CFLAGS) -c $< -o $@

$(PPC_OBJS): $(BUILD)/obj/%.o: %.c $(PPC_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PPC_INC) $(CFLAGS) -c $< -o $@

$(PPC_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(PPC_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PPC_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(SPU_OBJS): $(BUILD)/obj/%.o: %.c $(SPU_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SPU_INC) $(CFLAGS) -c $< -o $@

$(SPU_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SPU_HDRS) $(RUNNER_HDRS) $(wildcard cpus/spu/tests/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SPU_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(MIPS_TEST_OBJS) $(MIPS_TOOL_OBJS): $(BUILD)/obj/%.o: %.c $(MIPS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MIPS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(RSP_OBJS): $(BUILD)/obj/%.o: %.c $(RSP_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(RSP_INC) $(CFLAGS) -c $< -o $@

$(RSP_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(RSP_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(RSP_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(SWITCH_OBJS): $(BUILD)/obj/%.o: %.c $(SWITCH_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SWITCH_INC) $(CFLAGS) -c $< -o $@

# Vendored third-party code is built as its authors ship it, without the
# runtime's warning set (third_party/zstd/NOTICE).
$(BUILD)/obj/third_party/zstd/zstddeclib.o: third_party/zstd/zstddeclib.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out $(WARN),$(CFLAGS_BASE)) $(ZSTD_DEFS) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/third_party/emu2149/emu2149.o: third_party/emu2149/emu2149.c third_party/emu2149/emu2149.h
	@mkdir -p $(dir $@)
	$(CC) $(filter-out $(WARN),$(CFLAGS_BASE)) $(CFLAGS) -c $< -o $@

$(filter-out $(BUILD)/obj/third_party/%,$(VK_OBJS)): $(BUILD)/obj/%.o: %.c $(VK_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -c $< -o $@

$(GB_OBJS): $(BUILD)/obj/%.o: %.c $(GB_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GB_INC) $(CFLAGS) -c $< -o $@

$(GB_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(GB_HDRS) $(RUNNER_HDRS) $(GB_TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GB_INC) $(RUNNER_INC) $(CFLAGS) -Iguests/gb/tests -c $< -o $@

$(GBA_OBJS): $(BUILD)/obj/%.o: %.c $(GBA_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GBA_INC) $(CFLAGS) -c $< -o $@

$(GBA_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(GBA_HDRS) $(RUNNER_HDRS) $(GBA_TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GBA_INC) $(RUNNER_INC) $(CFLAGS) -Iguests/gba/tests -c $< -o $@

$(LINUX_OBJS): $(BUILD)/obj/%.o: %.c $(LINUX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(LINUX_INC) $(CFLAGS) -c $< -o $@

$(LINUX_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(LINUX_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(LINUX_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(MACOS_OBJS): $(BUILD)/obj/%.o: %.c $(MACOS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MACOS_INC) $(CFLAGS) -c $< -o $@

$(MACOS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(MACOS_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MACOS_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(LINUX_I386_OBJS) $(LINUX_I386_TEST_OBJS): $(BUILD)/obj-i386/%.o: %.c $(wildcard guests/linux/*.h) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(LINUX_I386_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(LINUX_PPC_OBJS) $(LINUX_PPC_TEST_OBJS): $(BUILD)/obj-ppc/%.o: %.c $(wildcard guests/linux/*.h) $(PPC_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(LINUX_PPC_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(LINUX_ARM_OBJS) $(LINUX_ARM_TEST_OBJS): $(BUILD)/obj-armlx/%.o: %.c $(wildcard guests/linux/*.h) $(ARM32_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(LINUX_ARM_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(LINUX_X64_OBJS) $(LINUX_X64_TEST_OBJS): $(BUILD)/obj-x64/%.o: %.c $(wildcard guests/linux/*.h) $(X64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(LINUX_X64_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(MACOS_X64_OBJS) $(MACOS_X64_TEST_OBJS): $(BUILD)/obj-macx64/%.o: %.c $(wildcard guests/macos/*.h) $(X64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MACOS_X64_INC) $(RUNNER_INC) $(MACOS_X64_DEFS) $(CFLAGS) -c $< -o $@

$(filter-out $(BUILD)/obj/third_party/%,$(SMS_OBJS)): $(BUILD)/obj/%.o: %.c $(SMS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SMS_INC) $(CFLAGS) -c $< -o $@

$(NEOGEO_OBJS) $(NEOGEO_TOOL_OBJS): $(BUILD)/obj/%.o: %.c $(NEOGEO_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NEOGEO_INC) $(CFLAGS) -c $< -o $@

$(NEOGEO_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(NEOGEO_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NEOGEO_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(NGP_OBJS) $(NGP_TOOL_OBJS): $(BUILD)/obj/%.o: %.c $(NGP_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NGP_INC) $(CFLAGS) -c $< -o $@

$(NGP_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(NGP_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NGP_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(NGPR_OBJS): $(BUILD)/obj/%.o: %.c $(NGPR_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NGPR_INC) $(CFLAGS) -c $< -o $@
$(NGPR_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(NGPR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NGPR_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(SMS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SMSR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SMSR_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(call obj,$(SMSR_SRCS)): $(BUILD)/obj/%.o: %.c $(SMSR_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SMSR_INC) $(CFLAGS) -c $< -o $@

$(SMS_TOOL_OBJS): $(BUILD)/obj/%.o: %.c $(SMS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SMS_INC) $(CFLAGS) -c $< -o $@

$(GBAR_OBJS): $(BUILD)/obj/%.o: %.c $(GBAR_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GBAR_INC) $(CFLAGS) -c $< -o $@

$(GBAR_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(GBAR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GBAR_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(GC_OBJS): $(BUILD)/obj/%.o: %.c $(GC_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GC_INC) $(CFLAGS) -c $< -o $@

$(GC_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(GC_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GC_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(GCR_OBJS): $(BUILD)/obj/%.o: %.c $(GCR_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GCR_INC) $(CFLAGS) -c $< -o $@

$(GCR_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(GCR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GCR_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(N64_OBJS): $(BUILD)/obj/%.o: %.c $(N64_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(N64_INC) $(CFLAGS) -c $< -o $@

$(N64_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(N64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(N64_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(WIIU_OBJS): $(BUILD)/obj/%.o: %.c $(WIIU_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(WIIU_INC) $(CFLAGS) -c $< -o $@

$(WIIU_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(WIIU_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(WIIU_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(PS1_OBJS): $(BUILD)/obj/%.o: %.c $(PS1_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS1_INC) $(CFLAGS) -c $< -o $@

$(PS1_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(PS1R_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS1R_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(R3000A_OBJS): $(BUILD)/obj/%.o: %.c $(R3000A_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(R3000A_INC) $(CFLAGS) -c $< -o $@
$(R5900_OBJS): $(BUILD)/obj/%.o: %.c $(R5900_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(R5900_INC) $(CFLAGS) -c $< -o $@
$(PS3_PPU_OBJS): $(BUILD)/obj/%.o: %.c $(PS3_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS3_INC) $(CFLAGS) -c $< -o $@

$(PS3_SPU_OBJS): $(BUILD)/obj/%.o: %.c $(PS3_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS3_SPU_INC) $(CFLAGS) -c $< -o $@

$(PS3_PPU_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(PS3_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS3_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(XBOX360_OBJS): $(BUILD)/obj/%.o: %.c $(XBOX360_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(XBOX360_INC) $(CFLAGS) -c $< -o $@

$(XBOX360_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(XBOX360_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(XBOX360_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(PS3_SPU_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(PS3_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS3_SPU_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(PS2_OBJS): $(BUILD)/obj/%.o: %.c $(PS2_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS2_INC) $(CFLAGS) -c $< -o $@
$(ALLEGREX_OBJS): $(BUILD)/obj/%.o: %.c $(ALLEGREX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ALLEGREX_INC) $(CFLAGS) -c $< -o $@
$(XBOX_OBJS): $(BUILD)/obj/%.o: %.c $(XBOX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(XBOX_INC) $(CFLAGS) -c $< -o $@

$(XBOX_MBEDTLS_OBJS): $(BUILD)/obj/xbox-mbedtls/%.o: third_party/mbedtls/library/%.c guests/xbox/mbedtls_cfg/mbedtls/mbedtls_config.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(XBOX_MBEDTLS_INC) $(CFLAGS) -c $< -o $@

$(XBOX_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(XBOX_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(XBOX_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(PSP_OBJS): $(BUILD)/obj/%.o: %.c $(PSP_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PSP_INC) $(CFLAGS) -c $< -o $@

$(R3000A_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(R3000A_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(R3000A_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(PS1R_OBJS): $(BUILD)/obj/%.o: %.c $(PS1R_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS1R_INC) $(CFLAGS) -c $< -o $@

$(N64R_OBJS): $(BUILD)/obj/%.o: %.c $(N64R_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(N64R_INC) $(CFLAGS) -c $< -o $@

$(N64R_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(N64R_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(N64R_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(NDSR_OBJS): $(BUILD)/obj/%.o: %.c $(NDSR_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NDSR_INC) $(CFLAGS) -c $< -o $@

$(NDSR_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(NDSR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NDSR_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(CTR_OBJS): $(BUILD)/obj/%.o: %.c $(CTR_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CTR_INC) $(CFLAGS) -c $< -o $@

$(CTR_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CTR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CTR_INC) $(RUNNER_INC) $(CFLAGS) -Iguests/3ds/tests -c $< -o $@

$(VITA_OBJS): $(BUILD)/obj/%.o: %.c $(VITA_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VITA_INC) $(CFLAGS) -c $< -o $@

$(VITA_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(VITA_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VITA_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(filter-out $(BUILD)/obj/third_party/%,$(NDS_OBJS)): $(BUILD)/obj/%.o: %.c $(NDS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NDS_INC) $(CFLAGS) -c $< -o $@

$(filter $(BUILD)/obj/third_party/%,$(NDS_OBJS)): $(BUILD)/obj/%.o: %.c guests/nds/mbedtls_cfg/mbedtls/mbedtls_config.h
	@mkdir -p $(dir $@)
	$(CC) $(filter-out $(WARN),$(CFLAGS_BASE)) $(NDS_INC) $(CFLAGS) -c $< -o $@

$(NDS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(NDS_HDRS) $(RUNNER_HDRS) $(NDS_TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NDS_INC) $(RUNNER_INC) $(CFLAGS) -Iguests/nds/tests -c $< -o $@

$(GBCMP_OBJS): $(BUILD)/obj/%.o: %.c guests/gb/devtests/sm83.h ../check/oracle/rustyboi/rbo.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -Iguests/gb/devtests -I../check/oracle/rustyboi $(CFLAGS) -c $< -o $@

$(GBX_OBJS): $(BUILD)/obj/%.o: %.c $(GBX_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GBX_INC) $(CFLAGS) -c $< -o $@

# The alpha-to-coverage test reads measured tables from the source tree, wherever the tests run from. These
# defines go in CFLAGS_BASE: a CFLAGS on the make command line (the runtime tests' RL_NO_DEBUG_STUB build) replaces
# target-specific CFLAGS additions.
$(call obj,guests/switch/vk/tests/test_nvn_a2c.c): CFLAGS_BASE += -DA2C_TABLE_DIR='"$(CURDIR)/tools/a2c_gl"'
# The recorder test reads the layer's sources for command pointers made outside the recorder.
$(call obj,guests/switch/nvn/tests/test_nvn_rec.c): CFLAGS_BASE += -DNVN_SRC_DIR='"$(CURDIR)/guests/switch/nvn"'
$(call obj,guests/atarist/tests/replay_test.c): CFLAGS_BASE += -DATARIST_DATA_DIR='"$(CURDIR)/guests/atarist/tests/data"'
$(VK_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(VK_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(VK_CHECK_OBJS): $(BUILD)/obj/%.o: %.c $(VK_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -c $< -o $@

$(VK_DEMO_OBJS): $(BUILD)/obj/%.o: %.c $(VK_HDRS) $(RUNNER_HDRS) $(SWITCH_TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(RUNNER_INC) -Iguests/switch/tests $(CFLAGS) -c $< -o $@

# These tests locate checked-in reference images next to their source. Give
# them an absolute __FILE__ so launching the test binary needs no specific cwd.
CORE_FIXTURE_OBJS := $(call obj,core/tests/test_post.c core/tests/test_svgr.c core/tests/test_upscale_images.c)
$(CORE_FIXTURE_OBJS): Makefile
$(RUNNER_OBJS) $(CORE_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CORE_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(RUNNER_INC) $(CFLAGS) $(TEST_SPIRV_CFLAGS) -c $(if $(filter $@,$(CORE_FIXTURE_OBJS)),"$(abspath $<)",$<) -o $@

$(ARM64_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(ARM64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ARM64_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(SWITCH_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SWITCH_HDRS) $(RUNNER_HDRS) $(SWITCH_TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SWITCH_INC) -Iguests/switch/vk -Igpuapi/vk -Igpuapi/vk/gen $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(CORE_LIB): $(CORE_OBJS)
$(ARM64_LIB): $(ARM64_OBJS)
$(SM83_LIB): $(SM83_OBJS)
$(Z80_LIB): $(Z80_OBJS)
$(TLCS900H_LIB): $(TLCS900H_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(M68K_LIB): $(M68K_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(JOBJ_LIB): $(JOBJ_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^

$(JVM_LIB): $(JVM_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(MCS48_LIB): $(MCS48_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(F8_LIB): $(F8_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(M6809_LIB): $(M6809_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(W65C816_LIB): $(W65C816_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(SPC700_LIB): $(SPC700_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(CP1610_LIB): $(CP1610_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(V810_LIB): $(V810_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(VB_LIB): $(VB_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(S1C88_LIB): $(S1C88_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(SH_LIB): $(SH_OBJS)
$(MOS6502_LIB): $(MOS6502_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(SATURN_LIB): $(SATURN_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(GENESIS_LIB): $(GENESIS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(DC_LIB): $(DC_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(A2600_LIB): $(A2600_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(NES_LIB): $(NES_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(PCE_LIB): $(PCE_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(ORBIS_LIB): $(ORBIS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(ODYSSEY2_LIB): $(ODYSSEY2_OBJS)
$(INTV_LIB): $(INTV_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(TICALC_LIB): $(TICALC_OBJS)
$(SAMCOUPE_LIB): $(SAMCOUPE_OBJS)
$(ENTERPRISE_LIB): $(ENTERPRISE_OBJS)
$(TRS80_LIB): $(TRS80_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(VECTREX_LIB): $(VECTREX_OBJS) $(VIA_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(VECTREXR_LIB): $(VECTREXR_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(VITA_LIB): $(VITA_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(CHANNELF_LIB): $(CHANNELF_OBJS)
$(POKEMINI_LIB): $(POKEMINI_OBJS)
$(FLOPPY_CHIPS_LIB): $(FLOPPY_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(V30MZ_LIB): $(V30MZ_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(WS_LIB): $(WS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(ACIA_CHIPS_LIB): $(ACIA_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(CIA_CHIPS_LIB): $(CIA_CHIPS_OBJS)
$(AY_CHIPS_LIB): $(AY_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(GCR1541_CHIPS_LIB): $(GCR1541_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(SID_CHIPS_LIB): $(SID_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(VIA_CHIPS_LIB): $(VIA_CHIPS_OBJS)
$(MC6845_CHIPS_LIB): $(MC6845_CHIPS_OBJS)
$(BBC_LIB): $(BBC_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(MFP_CHIPS_LIB): $(MFP_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(ATARIST_LIB): $(ATARIST_OBJS) $(MFP_CHIPS_OBJS) $(ACIA_CHIPS_OBJS) $(FLOPPY_CHIPS_OBJS) $(AY_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(VIC2_CHIPS_LIB): $(VIC2_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(ATARI_CHIPS_LIB): $(ATARI_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(A8_LIB): $(A8_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(SV_LIB): $(SV_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(APPLE2_LIB): $(APPLE2_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(C64_LIB): $(C64_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(PC98_LIB): $(PC98_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(INTEL_CHIPS_LIB): $(INTEL_CHIPS_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(SEGACD_LIB): $(SEGACD_OBJS)
	@rm -f $@
	$(AR) rcs $@ $^
$(X86_LIB): $(X86_OBJS)
$(X64_LIB): $(X64_OBJS)
$(ARM32_LIB): $(ARM32_OBJS)
$(MIPS_LIB): $(MIPS_OBJS)
$(PPC_LIB): $(PPC_OBJS)
$(SPU_LIB): $(SPU_OBJS)
$(RSP_LIB): $(RSP_OBJS)
$(SWITCH_LIB): $(SWITCH_OBJS)
$(VK_LIB): $(VK_OBJS)
$(GBA_LIB): $(GBA_OBJS)
$(GBX_LIB): $(GBX_OBJS) $(GB_OBJS)
$(GBAR_LIB): $(GBAR_OBJS)
$(SMSR_LIB): $(SMSR_OBJS)
$(LINUX_LIB): $(LINUX_OBJS)
$(SMS_LIB): $(SMS_OBJS)
$(N64_LIB): $(N64_OBJS)
$(WIIU_LIB): $(WIIU_OBJS)
$(PS1_LIB): $(PS1_OBJS)
$(R3000A_LIB): $(R3000A_OBJS)
$(R5900_LIB): $(R5900_OBJS)
$(PS2_LIB): $(PS2_OBJS)
$(ALLEGREX_LIB): $(ALLEGREX_OBJS)
$(PSP_LIB): $(PSP_OBJS)
$(XBOX_LIB): $(XBOX_OBJS) $(XBOX_MBEDTLS_OBJS)
$(PS3_LIB): $(PS3_OBJS)
$(XBOX360_LIB): $(XBOX360_OBJS)
$(PS1R_LIB): $(PS1R_OBJS)
$(GC_LIB): $(GC_OBJS)
$(GCR_LIB): $(GCR_OBJS)
$(N64R_LIB): $(N64R_OBJS)
$(NDS_LIB): $(NDS_OBJS)
$(CTR_LIB): $(CTR_OBJS)
$(NDSR_LIB): $(NDSR_OBJS)
$(STATIC): $(RT_OBJS)
$(CORE_LIB) $(ARM64_LIB) $(SM83_LIB) $(Z80_LIB) $(X86_LIB) $(X64_LIB) $(ARM32_LIB) $(MIPS_LIB) $(PPC_LIB) $(SPU_LIB) $(WIIU_LIB) $(RSP_LIB) $(SWITCH_LIB) $(LINUX_LIB) $(VK_LIB) $(GBA_LIB) $(GBX_LIB) $(GBAR_LIB) $(SMS_LIB) $(SMSR_LIB) $(N64_LIB) $(N64R_LIB) $(PS1_LIB) $(R3000A_LIB) $(PS1R_LIB) $(R5900_LIB) $(PS2_LIB) $(PS3_LIB) $(XBOX360_LIB) $(ALLEGREX_LIB) $(PSP_LIB) $(XBOX_LIB) $(NDS_LIB) $(NDSR_LIB) $(CTR_LIB) $(GC_LIB) $(GCR_LIB) $(STATIC):
	@rm -f $@
	$(AR) rcs $@ $^

$(SHARED): $(RT_OBJS)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(SHLIB_LDFLAGS) $^ -o $@ $(LDLIBS)

# Test a lifted entry in the executable with either a runtime DSO or a monolithic link.
ifeq ($(and $(findstring linux,$(MACHINE)),$(if $(ANDROID),,1)),1)
.PHONY: switch-prefetch-test
$(BUILD)/switch_prefetch_split: guests/switch/tests/prefetch/smoke.c $(SHARED) $(SWITCH_HDRS)
	$(CC) $(CFLAGS_BASE) $(SWITCH_INC) $(CFLAGS) $< -L$(BUILD) -Wl,-rpath,'$$ORIGIN' -lrelift_rt -o $@ $(LDLIBS) -ldl

$(BUILD)/switch_prefetch_monolithic: guests/switch/tests/prefetch/smoke.c $(STATIC) $(SWITCH_HDRS)
	$(CC) $(CFLAGS_BASE) $(SWITCH_INC) $(CFLAGS) -DRL_PREFETCH_MONOLITHIC_TEST $< -Wl,--whole-archive $(STATIC) -Wl,--no-whole-archive -o $@ $(LDLIBS) -ldl

switch-prefetch-test: $(BUILD)/switch_prefetch_split $(BUILD)/switch_prefetch_monolithic
	$(BUILD)/switch_prefetch_split
	$(BUILD)/switch_prefetch_split cgroup
	$(BUILD)/switch_prefetch_split hidden-cgroup
	$(BUILD)/switch_prefetch_split unreadable-max
	$(BUILD)/switch_prefetch_split cancel
	$(BUILD)/switch_prefetch_monolithic

$(BUILD)/switch_nvn_warm_memory: guests/switch/tests/warmup/memory.c guests/switch/nvn/nvn_warm.c core/prefetch.c $(SWITCH_HDRS) $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -ffunction-sections -fdata-sections $< core/prefetch.c -Wl,--gc-sections,--wrap=fopen -o $@ $(LDLIBS)

.PHONY: switch-nvn-warm-memory-test
switch-nvn-warm-memory-test: $(BUILD)/switch_nvn_warm_memory
	$(BUILD)/switch_nvn_warm_memory

test: switch-prefetch-test switch-nvn-warm-memory-test
endif

# Each layer's tests link that layer and the ones below it, nothing above.
# Keep the injectable clock out of runtime objects used by non-test binaries.
$(call obj,core/tests/test_vkacct.c): CFLAGS_BASE += -DRL_VKACCT_TESTING
$(BUILD)/obj/core/vkacct_test.o: core/vkacct.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) -DRL_VKACCT_TESTING -c $< -o $@
$(CORE_TESTS): $(CORE_TEST_OBJS) $(RUNNER_OBJS) $(filter-out $(call obj,core/vkacct.c),$(CORE_OBJS)) $(BUILD)/obj/core/vkacct_test.o
ifneq ($(findstring linux,$(MACHINE)),)
$(CORE_TESTS): TEST_LDFLAGS += -Wl,--build-id=0x0123456789abcdef1029384756abcdefabcdef01
endif
$(ARM64_TESTS): $(ARM64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM64_OBJS)
$(SM83_TESTS): $(SM83_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SM83_OBJS)
$(Z80_TESTS): $(Z80_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(Z80_OBJS)
$(TLCS900H_TESTS): $(TLCS900H_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(TLCS900H_OBJS)
$(M68K_TESTS): $(M68K_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(M68K_OBJS)
$(JOBJ_TESTS): $(JOBJ_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(JOBJ_OBJS)
$(MCS48_TESTS): $(MCS48_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MCS48_OBJS)
$(F8_TESTS): $(F8_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(F8_OBJS)
$(M6809_TESTS): $(M6809_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(M6809_OBJS)
$(W65C816_TESTS): $(W65C816_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(W65C816_OBJS)
$(SPC700_TESTS): $(SPC700_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SPC700_OBJS)
$(CP1610_TESTS): $(CP1610_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(CP1610_OBJS)
$(V810_TESTS): $(V810_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(V810_OBJS)
$(VB_TESTS): $(VB_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(V810_OBJS) $(VB_OBJS)
$(S1C88_TESTS): $(S1C88_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(S1C88_OBJS)
$(SH_TESTS): $(SH_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SH_OBJS)
$(SATURN_TESTS): $(SATURN_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SH_OBJS) $(SATURN_OBJS)
$(MOS6502_TESTS): $(MOS6502_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MOS6502_OBJS)
$(GENESIS_TESTS): $(GENESIS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GENESIS_OBJS) $(M68K_OBJS) $(Z80_OBJS) $(call obj,guests/sms/psg.c)
$(DC_TESTS): $(DC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(DC_OBJS)
$(GENESIS_VDP_REPLAY): $(BUILD)/obj/guests/genesis/tests/tool/vdp_replay.o $(call obj,guests/genesis/vdp.c core/crc32.c)
$(GENESIS_TESTS) $(GENESIS_VDP_REPLAY): $(call obj,guests/sms/vdp.c)
$(GENESIS_TESTS): $(call obj,guests/genesis/run/ports.c guests/genesis/run/ports_gen.c)
$(call obj,guests/genesis/run/ports.c guests/genesis/run/ports_gen.c guests/genesis/run/genesismain.c): $(BUILD)/obj/%.o: %.c $(GENESIS_HDRS) guests/genesis/run/genesismain.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS_BASE) $(GENESIS_INC) $(CFLAGS) -c $< -o $@
$(GENESIS_YM2612_SCRIPT): $(BUILD)/obj/guests/genesis/tests/tool/ym2612_script.o $(call obj,guests/genesis/ym2612.c)
$(A2600_TESTS): $(A2600_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(A2600_OBJS)
$(NES_TESTS): $(NES_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(NES_OBJS)
$(NES_APU_SCRIPT): $(BUILD)/obj/guests/nes/tests/tool/apu_script.o $(NES_OBJS)
$(NES_PPU_SCRIPT): $(BUILD)/obj/guests/nes/tests/tool/ppu_script.o $(NES_OBJS)
$(NES_DMA_SCRIPT): $(BUILD)/obj/guests/nes/tests/tool/dma_script.o $(NES_OBJS) $(CORE_OBJS)
$(NES_TESTS) $(NES_APU_SCRIPT) $(NES_PPU_SCRIPT): $(MOS6502_OBJS)
$(NES_DMA_SCRIPT): $(MOS6502_OBJS)
$(NES_APU_SCRIPT) $(NES_PPU_SCRIPT): $(CORE_OBJS)
$(PCE_TESTS): $(PCE_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PCE_OBJS) $(MOS6502_OBJS)
$(NES_MAPPER_SCRIPT): $(BUILD)/obj/guests/nes/tests/tool/mapper_script.o $(NES_OBJS)
$(NES_MAPPER_SCRIPT): $(MOS6502_OBJS) $(CORE_OBJS)
ifneq ($(findstring linux,$(MACHINE)),)
TEST_WRAP_LDLIBS_$(ORBIS_TESTS) := -Wl,--wrap=pthread_mutex_lock,--wrap=rl_orbis_gnm_submit,--wrap=rl_orbis_wave_end \
    -Wl,--wrap=openat,--wrap=pread,--wrap=mmap,--wrap=munmap,--wrap=rl_shm_sparse_discard,--wrap=rl_vkdev_buf_make,--wrap=rl_vm_query,--wrap=rl_vm_set \
    -Wl,--wrap=rl_orbis_compute_view_read_locked,--wrap=pthread_cond_wait,--wrap=rl_vkdev,--wrap=rl_orbis_unchanged \
    -Wl,--wrap=rl_orbis_startup_services_reset,--wrap=rl_orbis_draw_submit \
    -Wl,--wrap=pthread_mutex_unlock,--wrap=pthread_join,--wrap=rl_orbis_queue_label,--wrap=rl_orbis_agc_write,--wrap=rl_orbis_videoout_reset \
    -Wl,--wrap=fsync,--wrap=write,--wrap=fwrite,--wrap=fputc,--wrap=fclose,--wrap=mkdirat,--wrap=renameat,--wrap=unlinkat
endif
$(BUILD)/obj/guests/orbis/tests/test_pm4.o: ../guests/orbis/stage/data/cos-table.zst ../guests/orbis/stage/data/sin-table.zst
$(BUILD)/obj/guests/orbis/tests/test_compute.o: ../guests/orbis/stage/data/cos-table.zst
$(ORBIS_TESTS): $(ORBIS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(X64_OBJS) $(ORBIS_OBJS) $(BUILD)/obj/third_party/zstd/zstddeclib.o
$(ODYSSEY2_TESTS): $(ODYSSEY2_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MCS48_OBJS) $(ODYSSEY2_OBJS)
$(INTV_TESTS): $(INTV_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(CP1610_OBJS) $(AY_CHIPS_OBJS) $(INTV_OBJS)
$(TICALC_TESTS): $(TICALC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(TICALC_OBJS)
$(TRS80_TESTS): $(TRS80_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(TRS80_OBJS) $(FLOPPY_CHIPS_OBJS)
$(SAMCOUPE_TESTS): $(SAMCOUPE_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SAMCOUPE_OBJS) $(FLOPPY_CHIPS_OBJS)
$(ENTERPRISE_TESTS): $(ENTERPRISE_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ENTERPRISE_OBJS) $(FLOPPY_CHIPS_OBJS)
$(CHANNELF_TESTS): $(CHANNELF_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(F8_OBJS) $(CHANNELF_OBJS)
$(POKEMINI_TESTS): $(POKEMINI_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(S1C88_OBJS) $(POKEMINI_OBJS)
$(V30MZ_TESTS): $(V30MZ_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(V30MZ_OBJS)
$(WS_TESTS): $(WS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(V30MZ_OBJS) $(WS_OBJS)
$(VECTREX_TESTS): $(VECTREX_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(M6809_OBJS) $(VECTREXR_OBJS) $(VECTREX_OBJS) $(VIA_CHIPS_OBJS)
$(FLOPPY_CHIPS_TESTS): $(FLOPPY_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(FLOPPY_CHIPS_OBJS)
$(ACIA_CHIPS_TESTS): $(ACIA_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ACIA_CHIPS_OBJS)
$(CIA_CHIPS_TESTS): $(CIA_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(CIA_CHIPS_OBJS)
$(AY_CHIPS_TESTS): $(AY_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(AY_CHIPS_OBJS)
$(GCR1541_CHIPS_TESTS): $(GCR1541_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GCR1541_CHIPS_OBJS) $(FLOPPY_CHIPS_OBJS)
$(SID_CHIPS_TESTS): $(SID_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SID_CHIPS_OBJS)
$(VIA_CHIPS_TESTS): $(VIA_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(VIA_CHIPS_OBJS)
$(MC6845_CHIPS_TESTS): $(MC6845_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MC6845_CHIPS_OBJS)
$(BBC_TESTS): $(BBC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(BBC_OBJS) $(FLOPPY_CHIPS_OBJS) $(MOS6502_OBJS) $(call obj,chips/via6522/via6522.c chips/mc6845/mc6845.c guests/sms/psg.c)
$(VIC2_CHIPS_TESTS): $(VIC2_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(VIC2_CHIPS_OBJS)
$(MFP_CHIPS_TESTS): $(MFP_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MFP_CHIPS_OBJS)
$(ATARIST_TESTS): $(ATARIST_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ATARIST_OBJS) $(MFP_CHIPS_OBJS) $(ACIA_CHIPS_OBJS) $(FLOPPY_CHIPS_OBJS) $(AY_CHIPS_OBJS)
$(ATARI_CHIPS_TESTS): $(ATARI_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ATARI_CHIPS_OBJS)
$(A8_TESTS): $(A8_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(A8_OBJS) $(ATARI_CHIPS_OBJS) $(MOS6502_OBJS)
$(SV_TESTS): $(SV_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SV_OBJS) $(MOS6502_OBJS)
$(APPLE2_TESTS): $(APPLE2_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(APPLE2_OBJS) $(MOS6502_OBJS)
$(PC98_TESTS): $(PC98_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PC98_OBJS) $(INTEL_CHIPS_OBJS)
$(INTEL_CHIPS_TESTS): $(INTEL_CHIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(INTEL_CHIPS_OBJS)
$(C64_TESTS): $(C64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(C64_OBJS) $(CIA_CHIPS_OBJS) $(VIC2_CHIPS_OBJS) $(SID_CHIPS_OBJS) $(MOS6502_OBJS)
$(SEGACD_TESTS): $(SEGACD_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SEGACD_OBJS) $(M68K_OBJS) $(GENESIS_OBJS) $(Z80_OBJS) $(call obj,guests/sms/psg.c guests/sms/vdp.c)
$(SEGACD_TESTS): $(call obj,guests/segacd/run/segacdmain.c guests/genesis/run/genesismain.c guests/genesis/run/console.c guests/genesis/run/ports.c guests/genesis/run/ports_gen.c)
$(X86_TESTS): $(X86_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(X86_OBJS)
$(X64_TESTS): $(X64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(X64_OBJS)
$(ARM32_TESTS): $(ARM32_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS)
$(MIPS_TESTS): $(MIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MIPS_OBJS)
$(PPC_TESTS): $(PPC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PPC_OBJS)
$(SPU_TESTS): $(SPU_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SPU_OBJS)
ifneq ($(findstring linux,$(MACHINE)),)
$(BUILD)/obj/guests/macos/tests/test_macos.o: override CFLAGS += -DRL_MAC_TEST_WRAP_PROTECT
ifneq ($(findstring linux,$(MACHINE)),)
ifneq ($(findstring android,$(MACHINE)),android)
TEST_WRAP_LDLIBS_$(CTR_TESTS) := -Wl,--wrap=rl_shm_create,--wrap=rl_vm_kernel_read_checked,--wrap=rl_vm_map_shm,--wrap=rl_vm_set,--wrap=rl_vm_kernel_write_checked
endif
endif
MQ_TEST_WRAP := -Wl,--wrap=ns_unlock
TEST_WRAP_LDLIBS_$(LINUX_TESTS) := -Wl,--wrap=calloc $(MQ_TEST_WRAP)
TEST_WRAP_LDLIBS_$(LINUX_ARM_TESTS) := $(MQ_TEST_WRAP)
TEST_WRAP_LDLIBS_$(LINUX_I386_TESTS) := $(MQ_TEST_WRAP)
TEST_WRAP_LDLIBS_$(LINUX_X64_TESTS) := $(MQ_TEST_WRAP)
$(call ppcobj,guests/linux/tests/test_mq_wake.c): override CFLAGS += -DRL_MQ_PPC
TEST_WRAP_LDLIBS_$(LINUX_PPC_TESTS) := $(MQ_TEST_WRAP) -Wl,--wrap=lx_arch_call_guest
TEST_WRAP_LDLIBS_$(BUILD)/linux_mips_tests := $(MQ_TEST_WRAP) -Wl,--wrap=lx_arch_call_guest
TEST_WRAP_LDLIBS_$(BUILD)/linux_mipsel_tests := $(MQ_TEST_WRAP) -Wl,--wrap=lx_arch_call_guest
TEST_WRAP_LDLIBS_$(MACOS_TESTS) := -Wl,--wrap=calloc -Wl,--wrap=mprotect
TEST_WRAP_LDLIBS_$(WIIU_TESTS) := -Wl,--wrap=rl_wiiu_threads_init
TEST_WRAP_LDLIBS_$(NDSR_TESTS) := -Wl,--wrap=rl_sched_spawn,--wrap=rl_arm32_set_fetch_hook
TEST_WRAP_LDLIBS_$(PS1_TESTS) := -Wl,--wrap=rl_sched_attach
PS2_START_TEST := $(call obj,guests/ps2/tests/test_startup.c)
$(PS2_START_TEST): $(BUILD)/obj/%.o: %.c $(PS2_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS2_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(BUILD)/ps2_start_tests: $(PS2_START_TEST) $(RUNNER_OBJS) $(CORE_OBJS) $(R5900_OBJS) $(PS2_OBJS)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(LDLIBS) $(TEST_SPIRV_LIBS) -Wl,--wrap=rl_thread_alloc
TEST_WRAP_LDLIBS_$(N64R_TESTS) := -Wl,--wrap=rl_window_main,--wrap=rl_rsp_images_ok
TEST_WRAP_LDLIBS_$(GBAR_TESTS) := -Wl,--wrap=rl_window_main
TEST_WRAP_LDLIBS_$(SMS_TESTS) := -Wl,--wrap=rl_thread_alloc
TEST_WRAP_LDLIBS_$(GCR_TESTS) := -Wl,--wrap=rl_wii_ios_init
endif
$(RSP_TESTS): $(RSP_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(RSP_OBJS)
# Inject thread creation failures only in the Switch tests' copy of VI.
# Overriding pthread_create in the executable bypasses ASan's interceptor.
VI_TEST_OBJ := $(BUILD)/obj/guests/switch/tests/srv_vi.o
$(VI_TEST_OBJ): guests/switch/srv_vi.c $(SWITCH_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SWITCH_INC) $(CFLAGS) -Dpthread_create=vi_test_thread_create -c $< -o $@

# Exercise the restart loops at UINT32_MAX and inspect the actual rewrite destination only in switch_tests.
INDEX_TEST_OBJS := $(BUILD)/obj/guests/switch/tests/nvn_prim.o $(BUILD)/obj/guests/switch/tests/nvn_draw.o
$(INDEX_TEST_OBJS): $(BUILD)/obj/guests/switch/tests/%.o: guests/switch/nvn/%.c $(VK_HDRS) guests/switch/tests/nvn_index_test.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -DNVN_INDEX_TEST -include guests/switch/tests/nvn_index_test.h -c $< -o $@

NVN_SCHED_TEST_OBJ := $(BUILD)/obj/guests/switch/tests/nvn_sched_alloc.o
$(NVN_SCHED_TEST_OBJ): guests/switch/nvn/nvn_sched.c $(VK_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -Drealloc=nvn_sched_test_realloc -c $< -o $@

SWITCH_TEST_REPLACED := $(call obj,guests/switch/srv_vi.c guests/switch/nvn/nvn_prim.c guests/switch/nvn/nvn_draw.c guests/switch/nvn/nvn_sched.c)
$(SWITCH_TESTS): $(SWITCH_TEST_OBJS) $(RUNNER_OBJS) $(filter-out $(SWITCH_TEST_REPLACED),$(RT_OBJS)) $(VI_TEST_OBJ) $(INDEX_TEST_OBJS) $(NVN_SCHED_TEST_OBJ) | check-hid-snapshot
$(BUILD)/warm_tests: $(BUILD)/obj/warm_tests.o $(RUNNER_OBJS) $(filter-out %/nvn_warm.o,$(RT_OBJS))
$(BUILD)/obj/warm_tests.o: guests/switch/tests/warmup/worker.c guests/switch/nvn/nvn_warm.c $(VK_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
# Only switch_vk_tests links the object table built with the lookup hook.
NVN_OBJ_SRC := guests/switch/nvn/nvn_obj.c
NVN_OBJ_HOOK_OBJS := $(BUILD)/obj/guests/switch/nvn/nvn_obj_test_hook.o
$(NVN_OBJ_HOOK_OBJS): $(NVN_OBJ_SRC) guests/switch/nvn/nvn_obj_test_hook.h $(VK_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -DRL_NVN_OBJ_TEST_HOOK -c $< -o $@
NVN_BEGIN_SRCS := $(addprefix guests/switch/nvn/,nvn_astc_bc.c nvn_draw.c nvn_diff.c nvn_flash.c nvn_msaa.c nvn_trace.c nvn_untile.c nvn_vk.c)
NVN_BEGIN_OBJS := $(patsubst %.o,%_begin_test.o,$(call obj,$(NVN_BEGIN_SRCS)))
$(call obj,guests/switch/nvn/tests/test_nvn_begin.c): CFLAGS_BASE += -DRL_NVN_BEGIN_TEST
$(NVN_BEGIN_OBJS): $(BUILD)/obj/%_begin_test.o: %.c $(VK_HDRS) guests/switch/nvn/nvn_begin_check.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -DRL_NVN_BEGIN_TEST -c $< -o $@
VK_TEST_REPLACED := $(call obj,$(NVN_OBJ_SRC) $(NVN_BEGIN_SRCS))
$(VK_TESTS): $(VK_TEST_OBJS) $(call obj,guests/switch/tests/nvn_scratch.c guests/switch/tests/helpers.c) $(TC_OBJS) $(RUNNER_OBJS) $(filter-out $(VK_TEST_REPLACED),$(RT_OBJS)) $(NVN_OBJ_HOOK_OBJS) $(NVN_BEGIN_OBJS)
$(GB_TESTS): $(GB_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GB_OBJS)
$(GBA_TESTS): $(GBA_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GBA_OBJS)
$(LINUX_TESTS): $(LINUX_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM64_OBJS) $(LINUX_OBJS)
$(MACOS_TESTS): $(MACOS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM64_OBJS) $(MACOS_OBJS)
$(LINUX_I386_TESTS): $(LINUX_I386_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_I386_OBJS)
I386_GPU_PROBE_SRCS := guests/linux/tests/gpu/i386.c guests/linux/thunks.c \
	gpuapi/i386/tg.c gpuapi/i386/egl_hand.c gpuapi/i386/gl_hand.c gpuapi/i386/glx_hand.c gpuapi/i386/vulkan_hand.c \
	gpuapi/egl/gen/i386/egl.c gpuapi/gl/gen/i386/gl.c gpuapi/vk/gen/i386/vki.c
$(BUILD)/linux_i386_gpu_tests: $(I386_GPU_PROBE_SRCS) $(CORE_OBJS) $(filter-out $(call i386obj,guests/linux/thunks.c),$(LINUX_I386_OBJS))
	$(CC) $(filter-out -MMD -MP -Wmissing-prototypes,$(CFLAGS_BASE)) -Wno-unused-function $(LINUX_I386_INC) $(CFLAGS) -DRL_LINUX_I386_GPU_THUNKS $^ -o $@ $(LDLIBS) -ldl

.PHONY: test-linux-i386-gpu
test-linux-i386-gpu: $(BUILD)/linux_i386_gpu_tests
	RELIFT_VIDEO=headless $<

$(LINUX_X64_TESTS): $(LINUX_X64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_X64_OBJS)
$(LINUX_PPC_TESTS): $(LINUX_PPC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_PPC_OBJS)
LINUX_MIPS_COMMON_OBJS := $(call obj,$(LINUX_COMMON_SRCS))
LINUX_MIPS_HDRS := $(CORE_HDRS) $(wildcard guests/linux/*.h guests/linux/mips/*.h) $(RUNNER_HDRS)
LINUX_MIPS_ARCH_SRCS := guests/linux/mips/arch_mips.c guests/linux/tests/mips/test_o32.c guests/linux/tests/test_mq_wake.c
$(BUILD)/obj-lxmips/guests/linux/tests/test_mq_wake.o $(BUILD)/obj-lxmipsel/guests/linux/tests/test_mq_wake.o: override CFLAGS += -DRL_MQ_O32
LINUX_MIPS_BE_OBJS := $(patsubst %.c,$(BUILD)/obj-lxmips/%.o,$(LINUX_MIPS_ARCH_SRCS))
LINUX_MIPS_LE_OBJS := $(patsubst %.c,$(BUILD)/obj-lxmipsel/%.o,$(LINUX_MIPS_ARCH_SRCS))
$(LINUX_MIPS_BE_OBJS): $(BUILD)/obj-lxmips/%.o: %.c $(LINUX_MIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) -Iguests/linux -Iguests/linux/mips $(RUNNER_INC) $(CFLAGS) -DRL_LINUX_MIPS_BIG=1 -c $< -o $@
$(LINUX_MIPS_LE_OBJS): $(BUILD)/obj-lxmipsel/%.o: %.c $(LINUX_MIPS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) -Iguests/linux -Iguests/linux/mips $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(BUILD)/linux_mips_tests: $(LINUX_MIPS_BE_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_MIPS_COMMON_OBJS)
$(BUILD)/linux_mipsel_tests: $(LINUX_MIPS_LE_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_MIPS_COMMON_OBJS)

ifneq ($(findstring linux,$(MACHINE)),)
MQ_EXTRA_TESTS := $(addprefix $(BUILD)/linux_mq_,riscv32 riscv64 mipsn32 mipsn32el mips64 mips64el)
$(BUILD)/linux_mq_riscv32 $(BUILD)/linux_mq_riscv64: guests/linux/riscv/arch_riscv.c
$(filter $(BUILD)/linux_mq_mips%,$(MQ_EXTRA_TESTS)): guests/linux/mips64/arch_mips64.c
$(MQ_EXTRA_TESTS): guests/linux/tests/test_mq_wake.c $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_MIPS_COMMON_OBJS)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS_BASE)) $(CORE_INC) -Iguests/linux $(RUNNER_INC) $(CFLAGS) \
		$(if $(findstring riscv,$(@F)),-DRL_MQ_RISCV,-DRL_MQ_MIPS64) -Wl,--wrap=lx_arch_call_guest \
		$(if $(findstring riscv32,$(@F)),-DRL_LINUX_RV32) $(if $(findstring n32,$(@F)),-DRL_LINUX_MIPS_N32=1) \
		$(if $(filter %mipsn32 %mips64,$(@F)),-DRL_LINUX_MIPS_BIG=1) $^ -o $@ $(TEST_LDFLAGS) $(LDLIBS) $(MQ_TEST_WRAP) $(TEST_SPIRV_LIBS)
.PHONY: test-linux-mq-wake
test-linux-mq-wake: $(MQ_EXTRA_TESTS) $(LINUX_MIPS_TESTS) $(LINUX_PPC_TESTS) $(LINUX_TESTS) $(LINUX_ARM_TESTS) $(LINUX_I386_TESTS) $(LINUX_X64_TESTS)
	@set -e; for t in $^; do echo "$$t"; RELIFT_VIDEO=headless "$$t" mq_wake; done
endif

.PHONY: test-linux-mips
test-linux-mips: $(LINUX_MIPS_TESTS)
	RELIFT_VIDEO=headless sh core/tests/read-only-cwd.sh $(abspath $(BUILD)/linux_mips_tests)
	RELIFT_VIDEO=headless sh core/tests/read-only-cwd.sh $(abspath $(BUILD)/linux_mipsel_tests)

$(LINUX_ARM_TESTS): $(LINUX_ARM_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_ARM_OBJS)
$(MACOS_X64_TESTS): $(MACOS_X64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MACOS_X64_OBJS)
$(SMS_TESTS): $(SMS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(Z80_OBJS) $(SMS_OBJS) $(SMSR_OBJS)
$(SMS_PSG_SCRIPT): $(BUILD)/obj/guests/sms/tests/tool/psg_script.o $(SMS_OBJS)
$(SMS_YM2413_SCRIPT): $(BUILD)/obj/guests/sms/tests/tool/ym2413_script.o $(SMS_OBJS)
$(NEOGEO_TESTS): $(NEOGEO_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(NEOGEO_OBJS)
$(NEOGEO_YM2610_SCRIPT): $(BUILD)/obj/guests/neogeo/tests/tool/ym2610_script.o $(NEOGEO_OBJS)
$(NGP_TESTS): $(NGP_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(NGP_OBJS)
$(NGP_T6W28_SCRIPT): $(BUILD)/obj/guests/ngp/tests/tool/t6w28_script.o $(NGP_OBJS)
$(NGP_KGE_SCRIPT): $(BUILD)/obj/guests/ngp/tests/tool/kge_script.o $(NGP_OBJS)
$(NGPR_TESTS): $(NGPR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(TLCS900H_OBJS) $(NGP_OBJS) $(NGPR_OBJS)
$(SMS_AY_SCRIPT): $(BUILD)/obj/guests/sms/tests/tool/ay_script.o $(SMS_OBJS)
$(GBAR_TESTS): $(GBAR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(GBA_OBJS) $(GBAR_OBJS)
ifneq ($(strip $(N64_CART_LIB)),)
$(call obj,guests/n64/pak.c guests/n64/tests/test_si.c): override CFLAGS += -DRL_N64_GB_CART
endif
$(N64_TESTS): $(N64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(N64_OBJS) $(N64_CART_LIB)
$(WIIU_TESTS): $(WIIU_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PPC_OBJS) $(WIIU_OBJS)
$(PS3_TESTS): $(PS3_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PPC_OBJS) $(SPU_OBJS) $(PS3_OBJS)
$(XBOX360_TESTS): $(XBOX360_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PPC_OBJS) $(XBOX360_OBJS)
# GNU-compatible linker fault injection, only in the PS1 test binary.
ifneq ($(findstring linux,$(MACHINE)),)
$(BUILD)/obj/guests/ps1/tests/test_main.o: override CFLAGS += -DRL_PS1_TEST_WRAP_SAVE -DRL_PS1_TEST_WRAP_CLOCK
TEST_WRAP_LDLIBS_$(PS1_TESTS) += -Wl,--wrap=rl_file_save_end_checked,--wrap=rl_clock_ns,--wrap=rl_sleep_ns,--wrap=rl_audio_count_drop
endif
$(PS1_TESTS): $(PS1_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PS1_OBJS) $(PS1R_OBJS) $(R3000A_OBJS)
$(R3000A_TESTS): $(R3000A_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(R3000A_OBJS)
$(GC_TESTS): $(GC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GC_OBJS)
$(GCR_TESTS): $(GCR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PPC_OBJS) $(GC_OBJS) $(GCR_OBJS) $(FLIPPERC_LIB)
$(N64R_TESTS): $(N64R_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MIPS_OBJS) $(RSP_OBJS) $(N64_OBJS) $(N64R_OBJS) $(N64_CART_LIB)
$(NDS_TESTS): $(NDS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(NDS_OBJS)
$(NDSR_TESTS): $(NDSR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(NDS_OBJS) $(NDSR_OBJS)
$(XBOX_TESTS): $(XBOX_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(X86_OBJS) $(XBOX_OBJS) $(XBOX_MBEDTLS_OBJS)
$(CTR_TESTS): $(CTR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(CTR_OBJS)
$(VITA_TESTS): $(VITA_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(VITA_OBJS)
$(GBCMP): $(GBCMP_OBJS)
	$(if $(GBORACLE_LIB),,$(error set GBORACLE_LIB to librelift_gb_oracle.a))
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ $(GBORACLE_LIB) -o $@ $(LDLIBS) -lm -ldl

gb-devcmp: $(GBCMP)
	$(GBCMP) --model $(GBCMP_MODEL) --frames $(GBCMP_FRAMES) $(GBCMP_ROMS)

$(VK_PRESENT): $(VK_DEMO_OBJS) $(TC_OBJS) $(RT_OBJS)

# The shader table compile check (relift shaders --check-compile): not part of `all`, built on request.
$(VK_CHECK): $(VK_CHECK_OBJS) $(RT_OBJS)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(LDLIBS)

compile-check: $(VK_CHECK)

# The desktop host backends, compiled (no link) with the flags VIDEO=sdl3 and AUDIO=real give them. The Android,
# iOS, libvpx, dav1d and RmlUi glue need their platform or vendored builds and are checked where those build.
# HOST_CHECK_HEADERS: a directory with SDL3/ and opus/ headers (scripts/ci/host-headers.sh) in place of
# the pkg-config packages.
HOST_CHECK_HEADERS ?=
HOST_CHECK_SRCS := host/window_sdl3.c host/audio_sdl3.c host/data_sdl3.c host/opus_libopus.c
host-check:
	@if [ -n "$(HOST_CHECK_HEADERS)" ]; then flags="-I$(HOST_CHECK_HEADERS)"; \
	elif pkg-config --exists sdl3 opus; then flags="$$(pkg-config --cflags sdl3 opus)"; \
	else \
		if [ -n "$${CI:-}" ]; then echo "error: host-check needs pkg-config packages sdl3 and opus, or HOST_CHECK_HEADERS" >&2; exit 1; fi; \
		echo "skipped: host-check, no pkg-config sdl3 and opus"; exit 0; \
	fi; \
	for f in $(HOST_CHECK_SRCS); do \
		$(CC) $(filter-out -MMD -MP,$(CFLAGS_BASE)) $(CORE_INC) -DRL_HOST_VIDEO -DRL_HOST_AUDIO -DRL_HOST_OPUS \
			$$flags -fsyntax-only $$f || exit 1; \
	done; echo "host-check: $(words $(HOST_CHECK_SRCS)) files compile"

# The check tool's self-test (exit 77: no host Vulkan, skipped).
compile-check-test: $(VK_CHECK)
	@mkdir -p $(BUILD)/compile-check-work
	$(abspath $(VK_CHECK)) --self-test --work $(abspath $(BUILD))/compile-check-work; rc=$$?; \
		if [ $$rc -eq 77 ]; then echo "compile-check self-test skipped: no host Vulkan"; exit 0; fi; \
		if [ $$rc -ne 0 ]; then exit $$rc; fi; \
		cmp "$(BUILD)/compile-check-work/shaders/device.json" "$(BUILD)/compile-check-work/selftest-table/table.device"

# The FPU slow path as a filter for relift-check's differential run against ares
# (relift-check --oracle ares lift --fp-corpus --c-slow-path FILE).
$(MIPS_FPU_CASES): $(MIPS_TOOL_OBJS) $(MIPS_OBJS) $(CORE_OBJS)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(LDLIBS)

ifneq ($(origin LDLIBS),command line)
test_wrap_ldlibs = $(TEST_WRAP_LDLIBS_$@)
endif
$(TESTS):
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(TEST_LDFLAGS) $(LDLIBS) $(test_wrap_ldlibs) $(if $(filter $(RUNNER_OBJS),$^),$(TEST_SPIRV_LIBS))

# The crash test links only the crash handler and the fibers, the fiber
# tests the fibers and the scheduler, so both also build on Windows; so does
# the scheduler microbenchmark, which links the whole core elsewhere.
$(CRASH_TEST_OBJS) $(FIBER_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CORE_HDRS) core/tests/child.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -mno-omit-leaf-frame-pointer $(CORE_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(CRASH_TEST): $(CRASH_TEST_OBJS) $(CRASH_OBJS)
$(FIBER_TESTS): $(FIBER_TEST_OBJS) $(SCHED_OBJS) $(CRASH_OBJS) $(if $(APPLE),$(CORE_OBJS))
$(CRASH_TEST) $(FIBER_TESTS):
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(sort $^) -o $@ $(LDLIBS) $(if $(WINDOWS),,-lm)

$(SCHED_BENCH_OBJS): $(BUILD)/obj/%.o: %.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) -c $< -o $@

$(SCHED_BENCH): $(SCHED_BENCH_OBJS) $(if $(WINDOWS),$(SCHED_OBJS),$(CORE_OBJS))
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(LDLIBS)

sched-bench: $(SCHED_BENCH)
	$(abspath $(SCHED_BENCH))

test-portable: $(PORTABLE)
	$(abspath $(CRASH_TEST))
	$(abspath $(FIBER_TESTS))

MEDIA_GUESTS := gb gba n64 nds sms
MEDIA_STRIP := --gc-sections
ifneq ($(findstring darwin,$(MACHINE)),)
MEDIA_STRIP := -dead_strip
endif
MEDIA_INC_gb := $(GBX_INC)
MEDIA_INC_gba := $(GBAR_INC)
MEDIA_INC_n64 := $(N64R_INC)
MEDIA_INC_nds := $(NDSR_INC)
MEDIA_INC_sms := $(SMSR_INC)
MEDIA_HDRS_gb := $(GBX_HDRS)
MEDIA_HDRS_gba := $(GBAR_HDRS)
MEDIA_HDRS_n64 := $(N64R_HDRS)
MEDIA_HDRS_nds := $(NDSR_HDRS)
MEDIA_HDRS_sms := $(SMSR_HDRS)
MEDIA_CONVERT_gba := guests/gba/ppu/ppu_present.c
MEDIA_CONVERT_nds := guests/nds/disp.c
MEDIA_SRC_gb := guests/gb/exact/gbmain.c
MEDIA_SRC_gba := guests/gba/run/gbamain.c
MEDIA_SRC_n64 := guests/n64/run/n64main.c
MEDIA_SRC_nds := guests/nds/run/ndsmain.c
MEDIA_SRC_sms := guests/sms/run/smsmain.c

define media_capture
$(BUILD)/media_$(1): tests/media_capture.c $(CORE_LIB) $(MEDIA_SRC_$(1)) $(MEDIA_CONVERT_$(1)) $(MEDIA_HDRS_$(1))
	@mkdir -p $$(dir $$@)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS_BASE)) $(MEDIA_INC_$(1)) $(CFLAGS) -ffunction-sections -fdata-sections \
		-D CAPTURE_$(shell printf '%s' $(1) | tr '[:lower:]' '[:upper:]') $$< $(MEDIA_CONVERT_$(1)) $(CORE_LIB) \
		-Wl,$(MEDIA_STRIP) -o $$@ $(LDLIBS)
endef
$(foreach guest,$(MEDIA_GUESTS),$(eval $(call media_capture,$(guest))))

.PHONY: test-media
test-media: $(addprefix $(BUILD)/media_,$(MEDIA_GUESTS))
	$(PYTHON) tests/media_capture.py $(BUILD) $(BUILD)/media-captures

ifeq ($(and $(findstring linux,$(MACHINE)),$(if $(ANDROID),,1)),1)
test: test-media
endif

TEST_RUN := $(CRASH_TEST) $(FIBER_TESTS) $(CORE_TESTS) $(ARM64_TESTS) $(SM83_TESTS) $(Z80_TESTS) $(X86_TESTS) $(X64_TESTS) $(ARM32_TESTS) $(MIPS_TESTS) $(PPC_TESTS) $(SPU_TESTS) $(RSP_TESTS) $(SWITCH_TESTS) $(BUILD)/warm_tests $(LINUX_TESTS) $(LINUX_I386_TESTS) $(LINUX_X64_TESTS) $(LINUX_PPC_TESTS) $(LINUX_ARM_TESTS) $(LINUX_MIPS_TESTS) $(MACOS_TESTS) $(MACOS_X64_TESTS) $(GB_TESTS) $(GBA_TESTS) $(GBAR_TESTS) $(SMS_TESTS) $(NEOGEO_TESTS) $(NGP_TESTS) $(N64_TESTS) $(N64R_TESTS) $(WIIU_TESTS) $(PS1_TESTS) $(R3000A_TESTS) $(NDS_TESTS) $(NDSR_TESTS) $(CTR_TESTS) $(GC_TESTS) $(GCR_TESTS)
TEST_RUN := $(CRASH_TEST) $(FIBER_TESTS) $(CORE_TESTS) $(ARM64_TESTS) $(SM83_TESTS) $(Z80_TESTS) $(X86_TESTS) $(X64_TESTS) $(ARM32_TESTS) $(MIPS_TESTS) $(PPC_TESTS) $(SPU_TESTS) $(RSP_TESTS) $(SWITCH_TESTS) $(BUILD)/warm_tests $(LINUX_TESTS) $(LINUX_I386_TESTS) $(LINUX_X64_TESTS) $(LINUX_PPC_TESTS) $(LINUX_ARM_TESTS) $(LINUX_MIPS_TESTS) $(MACOS_TESTS) $(MACOS_X64_TESTS) $(GB_TESTS) $(GBA_TESTS) $(GBAR_TESTS) $(SMS_TESTS) $(N64_TESTS) $(N64R_TESTS) $(WIIU_TESTS) $(PS3_TESTS) $(XBOX360_TESTS) $(PS1_TESTS) $(R3000A_TESTS) $(NDS_TESTS) $(NDSR_TESTS) $(CTR_TESTS) $(GC_TESTS) $(GCR_TESTS)
TEST_RUN += $(TLCS900H_TESTS)
TEST_RUN += $(XBOX_TESTS)
TEST_RUN += $(NGPR_TESTS)
TEST_RUN += $(M68K_TESTS)
TEST_RUN += $(JOBJ_TESTS)
TEST_RUN += $(MCS48_TESTS)
TEST_RUN += $(F8_TESTS)
TEST_RUN += $(M6809_TESTS)
TEST_RUN += $(W65C816_TESTS)
TEST_RUN += $(SPC700_TESTS)
TEST_RUN += $(CP1610_TESTS)
TEST_RUN += $(V810_TESTS) $(VB_TESTS)
TEST_RUN += $(S1C88_TESTS)
TEST_RUN += $(SH_TESTS)
TEST_RUN += $(SATURN_TESTS)
TEST_RUN += $(MOS6502_TESTS)
TEST_RUN += $(GENESIS_TESTS)
TEST_RUN += $(DC_TESTS)
TEST_RUN += $(A2600_TESTS)
TEST_RUN += $(NES_TESTS)
TEST_RUN += $(PCE_TESTS)
TEST_RUN += $(ORBIS_TESTS)
TEST_RUN += $(ODYSSEY2_TESTS)
TEST_RUN += $(INTV_TESTS)
TEST_RUN += $(TICALC_TESTS)
TEST_RUN += $(TRS80_TESTS)
TEST_RUN += $(SAMCOUPE_TESTS)
TEST_RUN += $(ENTERPRISE_TESTS)
TEST_RUN += $(CHANNELF_TESTS)
TEST_RUN += $(POKEMINI_TESTS)
TEST_RUN += $(V30MZ_TESTS)
TEST_RUN += $(WS_TESTS)
TEST_RUN += $(VECTREX_TESTS)
TEST_RUN += $(VITA_TESTS)
TEST_RUN += $(ATARI_CHIPS_TESTS)
TEST_RUN += $(A8_TESTS)
TEST_RUN += $(SV_TESTS)
TEST_RUN += $(APPLE2_TESTS)
TEST_RUN += $(C64_TESTS)
TEST_RUN += $(PC98_TESTS)
TEST_RUN += $(INTEL_CHIPS_TESTS)
TEST_RUN += $(FLOPPY_CHIPS_TESTS)
TEST_RUN += $(ACIA_CHIPS_TESTS)
TEST_RUN += $(CIA_CHIPS_TESTS)
TEST_RUN += $(AY_CHIPS_TESTS)
TEST_RUN += $(GCR1541_CHIPS_TESTS)
TEST_RUN += $(SID_CHIPS_TESTS)
TEST_RUN += $(VIA_CHIPS_TESTS)
TEST_RUN += $(MC6845_CHIPS_TESTS)
TEST_RUN += $(BBC_TESTS)
TEST_RUN += $(VIC2_CHIPS_TESTS)
TEST_RUN += $(MFP_CHIPS_TESTS)
TEST_RUN += $(ATARIST_TESTS)
TEST_RUN += $(SEGACD_TESTS)

TEST_READ_ONLY_CWD := sh core/tests/read-only-cwd.sh

.PHONY: test-gc
test-gc: export RELIFT_VIDEO := headless
test-gc: $(GC_TESTS) $(GCR_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(GC_TESTS))"
	$(TEST_READ_ONLY_CWD) "$(abspath $(GCR_TESTS))"

.PHONY: test-xbox
test-xbox: $(XBOX_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(XBOX_TESTS))"

.PHONY: test-3ds
test-3ds: $(CTR_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(CTR_TESTS))"

.PHONY: test-vita
test-vita: $(VITA_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(VITA_TESTS))"

.PHONY: test-genesis
test-genesis: $(GENESIS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(GENESIS_TESTS))"

.PHONY: test-dreamcast
test-dreamcast: $(DC_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(DC_TESTS))"

.PHONY: test-m6809
test-m6809: $(M6809_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(M6809_TESTS))"

.PHONY: test-w65c816
test-w65c816: $(W65C816_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(W65C816_TESTS))"

.PHONY: test-spc700
test-spc700: $(SPC700_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(SPC700_TESTS))"

.PHONY: test-a2600
test-a2600: $(A2600_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(A2600_TESTS))"

.PHONY: test-nes
test-nes: $(NES_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(NES_TESTS))"

.PHONY: test-pce
test-pce: $(PCE_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(PCE_TESTS))"

.PHONY: test-orbis orbis-nids-check
orbis-nids-check:
	python3 guests/orbis/gen/nids.py --check
	python3 -B guests/orbis/gen/test_nids.py

test-orbis: orbis-nids-check $(ORBIS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(ORBIS_TESTS))"
.PHONY: test-odyssey2
test-odyssey2: $(ODYSSEY2_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(ODYSSEY2_TESTS))"
.PHONY: test-intv
test-intv: $(INTV_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(INTV_TESTS))"
.PHONY: test-ticalc
test-ticalc: $(TICALC_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(TICALC_TESTS))"
.PHONY: test-trs80
test-trs80: $(TRS80_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(TRS80_TESTS))"
.PHONY: test-samcoupe
test-samcoupe: $(SAMCOUPE_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(SAMCOUPE_TESTS))"
.PHONY: test-enterprise
test-enterprise: $(ENTERPRISE_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(ENTERPRISE_TESTS))"
.PHONY: test-channelf
test-channelf: $(CHANNELF_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(CHANNELF_TESTS))"
.PHONY: test-pokemini
test-pokemini: $(POKEMINI_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(POKEMINI_TESTS))"

.PHONY: ws-synth-c
ws-synth-c:
	cd .. && cargo run -q --locked -p relift-ws --example synth_c -- "$(abspath $(WS_SYNTH_DIR))"

$(WS_SYNTH): ws-synth-c guests/ws/run/tests/e2e/synth_main.c $(CORE_OBJS) $(V30MZ_OBJS) $(WS_OBJS) $(WS_HDRS)
	@rm -f $(WS_SYNTH_DIR)/*.o $(WS_SYNTH_DIR)/*/*.o
	for f in $(WS_SYNTH_DIR)/*.c $(WS_SYNTH_DIR)/*/*.c; do \
		$(CC) -std=gnu11 $(OPT) -g $(TARGET_FLAGS) $(CPU_FLAGS) $(ARCH_FLAGS) -fPIC -D_GNU_SOURCE $(WS_INC) -c "$$f" -o "$$f.o" || exit 1; \
	done
	$(CC) $(CFLAGS_BASE) $(WS_INC) $(CFLAGS) -c guests/ws/run/tests/e2e/synth_main.c -o $(WS_SYNTH_DIR)/synth_main.o
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(WS_SYNTH_DIR)/*.o $(WS_SYNTH_DIR)/*/*.o $(CORE_OBJS) $(V30MZ_OBJS) $(WS_OBJS) -o $@ $(TEST_LDFLAGS) $(LDLIBS)

.PHONY: test-ws
test-ws: $(V30MZ_TESTS) $(WS_TESTS) $(WS_SYNTH)
	$(TEST_READ_ONLY_CWD) "$(abspath $(V30MZ_TESTS))"
	$(TEST_READ_ONLY_CWD) "$(abspath $(WS_TESTS))"
	"$(abspath $(WS_SYNTH))"
	@rc=0; RELIFT_REPORT_DIR="$(abspath $(WS_SYNTH_DIR))" "$(abspath $(WS_SYNTH))" --mismatch >"$(WS_SYNTH_DIR)/miss.log" 2>&1 || rc=$$?; \
		test "$$rc" = 70 && grep -F 'no lifted code at 0000:2000 (linear 0x02000, internal RAM, bytes that no lifted group holds)' "$(WS_SYNTH_DIR)/miss.log"

.PHONY: test-vectrex
test-vectrex: $(VECTREX_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(VECTREX_TESTS))"
.PHONY: test-floppy-chips
test-floppy-chips: $(FLOPPY_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(FLOPPY_CHIPS_TESTS))"
.PHONY: test-acia6850
test-acia6850: $(ACIA_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(ACIA_CHIPS_TESTS))"
.PHONY: test-cia
test-cia: $(CIA_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(CIA_CHIPS_TESTS))"
.PHONY: test-ay8910
test-ay8910: $(AY_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(AY_CHIPS_TESTS))"
.PHONY: test-gcr1541
test-gcr1541: $(GCR1541_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(GCR1541_CHIPS_TESTS))"
.PHONY: test-sid
test-sid: $(SID_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(SID_CHIPS_TESTS))"
.PHONY: test-via6522
test-via6522: $(VIA_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(VIA_CHIPS_TESTS))"
.PHONY: test-mc6845
test-mc6845: $(MC6845_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(MC6845_CHIPS_TESTS))"
.PHONY: test-bbc
test-bbc: $(BBC_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(BBC_TESTS))"
.PHONY: test-vic2
test-vic2: $(VIC2_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(VIC2_CHIPS_TESTS))"
.PHONY: test-mfp68901
test-mfp68901: $(MFP_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(MFP_CHIPS_TESTS))"
.PHONY: test-atarist
test-atarist: $(ATARIST_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(ATARIST_TESTS))"
.PHONY: test-atari-chips
test-atari-chips: $(ATARI_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(ATARI_CHIPS_TESTS))"
.PHONY: test-saturn
.PHONY: test-a8
test-a8: $(A8_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(A8_TESTS))"
.PHONY: test-supervision
test-supervision: $(SV_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(SV_TESTS))"
.PHONY: test-apple2
test-apple2: $(APPLE2_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(APPLE2_TESTS))"
.PHONY: test-c64
test-c64: $(C64_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(C64_TESTS))"
.PHONY: test-pc98
test-pc98: $(PC98_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(PC98_TESTS))"
.PHONY: test-intel-chips
test-intel-chips: $(INTEL_CHIPS_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(INTEL_CHIPS_TESTS))"
test-saturn: $(SATURN_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(SATURN_TESTS))"

.PHONY: test-segacd
test-segacd: $(SEGACD_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(SEGACD_TESTS))"

.PHONY: test-win32-embed-files
test-win32-embed-files:
	@set -eu; work=$$(mktemp -d); trap 'rm -rf -- "$$work"' EXIT; \
	$(CC) -std=c11 -D_POSIX_C_SOURCE=200809L $(WARN) $(TARGET_FLAGS) \
		-I. -Icore/include -Icpus/x64/include -Icpus/x86/include \
		guests/windows/tests/embed_files.c -lm -o "$$work/embed-files"; \
	"$$work/embed-files" "$$work"

.PHONY: test-core-runner-results
test-core-runner-results: $(CORE_TESTS)
	sh core/tests/runner-results.sh $(abspath $(CORE_TESTS))

.PHONY: test-notice-parser
test-notice-parser:
	$(PYTHON) -I host/wasm/build-notice-parser.py --check

test: test-core-runner-results test-notice-parser

ifeq ($(and $(findstring linux,$(MACHINE)),$(if $(ANDROID),,1)),1)
.PHONY: test-console-close

test: test-console-close test-wasm-measure test-win32-embed-files

.PHONY: test-wasm-measure
test-wasm-measure: $(CORE_LIB)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS_BASE)) $(CORE_INC) -Ihost/wasm $(CFLAGS) host/wasm/tests/test_menu_measure.c host/wasm/channel.c $(CORE_LIB) -o $(BUILD)/wasm_measure $(LDLIBS) -ldl
	@dir=$$(mktemp -d "$(abspath $(BUILD))/measure.XXXXXXXX") || exit 1; \
	trap 'rm -rf "$$dir"' EXIT; XDG_DATA_HOME="$$dir" $(BUILD)/wasm_measure > /dev/null

test-console-close: $(BUILD)/console_close_test
	$(abspath $<)
	$(abspath $<) overlap

$(BUILD)/console_close_test: core/tests/console/close.c core/tests/console/direct.h core/tests/console/windows.h core/window.c core/finish.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS_BASE)) -D_WIN32 -DRL_STATIC_RUNTIME -Icore/tests/console -Icore/include \
		-ffunction-sections -Wl,--gc-sections -pthread $< core/finish.c -o $@

.PHONY: test-host-wasi test-wasi-sockets

test-wasi-sockets:
	@mkdir -p $(BUILD)/wasi-output
	$(CC) $(filter-out $(WARN) -MMD -MP,$(CFLAGS_BASE)) -Dpoll=wasi_socket_test_poll \
		-Ithird_party/uvwasi/include -Ithird_party/uvwasi/src \
		cpus/wasm/tests/wasi_sockets.c third_party/uvwasi/src/*.c $$(pkg-config --cflags --libs libuv) \
		-o $(BUILD)/wasi-output/wasi-sockets
	@ulimit -c 0; rc=0; for case in scatter peek eof flags send shutdown accept \
		unrelated-progress same-fd-progress concurrent-shutdown concurrent-close concurrent-renumber; do \
		echo "WASI sockets: $$case"; $(BUILD)/wasi-output/wasi-sockets $$case || rc=1; \
	done; exit $$rc

test-host-wasi: test-wasi-sockets
	@mkdir -p $(BUILD)/wasi-output
	sh cpus/wasm/tests/wasi-iovs.sh $(abspath $(BUILD))/wasi-output
	$(CC) $(filter-out $(WARN) -MMD -MP,$(CFLAGS_BASE)) $(CORE_INC) -Icpus/wasm -Icpus/wasm/include \
		-Ithird_party/uvwasi/include -Ithird_party/uvwasi/src -ffunction-sections -fdata-sections \
		-Wl,--gc-sections cpus/wasm/tests/wasi_outputs.c cpus/wasm/wasi.c \
		third_party/uvwasi/src/*.c $$(pkg-config --cflags --libs libuv) -o $(BUILD)/wasi-output/wasi-outputs
	cd $(BUILD)/wasi-output && printf x | ./wasi-outputs
	$(CC) $(filter-out $(WARN) -MMD -MP,$(CFLAGS_BASE)) $(CORE_INC) -Icpus/wasm -Icpus/wasm/include \
		-Ithird_party/uvwasi/include -Ithird_party/uvwasi/src -ffunction-sections -fdata-sections \
		-Wl,--gc-sections cpus/wasm/tests/wasi_readdir.c cpus/wasm/wasi.c \
		third_party/uvwasi/src/*.c $$(pkg-config --cflags --libs libuv) -o $(BUILD)/wasi-output/wasi-readdir
	@dir=$$(mktemp -d "$(abspath $(BUILD))/wasi-output/readdir.XXXXXXXX") || exit 1; \
	trap 'rm -rf "$$dir"' EXIT; \
	touch "$$dir/alpha" "$$dir/bravo" && $(BUILD)/wasi-output/wasi-readdir "$$dir"
endif

test: export RELIFT_VIDEO := headless
test: $(TESTS) $(CRASH_TEST) $(FIBER_TESTS)
	@for t in $(abspath $(TEST_RUN)); do \
		echo "$$t"; $(TEST_READ_ONLY_CWD) "$$t" || { rc=$$?; echo "test binary failed: $$t (exit $$rc)"; exit $$rc; }; \
	done
	$(MAKE) --no-print-directory test-core-fixtures test-core-driver-cache vk-tests vk-present vk-present-offscreen compile-check-test

.PHONY: test-core-driver-cache
test-core-driver-cache: $(CORE_TESTS)
	sh core/tests/driver-cache-isolation.sh $(abspath $(CORE_TESTS))

.PHONY: test-core-fixtures
# Run the fixture consumers outside the source tree so relative paths cannot accidentally work.
test-core-fixtures: $(CORE_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(CORE_TESTS))" \
		post_cmaa2_matches_intels_shader_on_three_pictures svgr_draws_every_controller_picture_like_rsvg_convert upscale_asr_matches_arm_balanced_after_sixteen_frames

# These fault probes exercise the real writer on Linux, using GNU linker wrapping and a test-only Win32 shim.
ifneq ($(findstring linux,$(MACHINE)),)
ifeq ($(TARGET),)
.PHONY: test-nds-wasm-flush
test-nds-wasm-flush:
	CC="$(CC)" sh host/wasm/tests/nds-save-flush.sh

test: test-nds-wasm-flush

.PHONY: test-mod-file
test-mod-file:
	CC="$(CC)" sh tests/mod-file.sh

test: test-mod-file

.PHONY: test-nds-rtc
test-nds-rtc:
	$(PYTHON) guests/nds/run/tests/test_rtc_time.py

test: test-nds-rtc

.PHONY: test-frame-options
test-frame-options:
	python3 guests/gb/tests/test_frame_options.py
	python3 guests/gc/tests/test_frame_options.py

ifeq ($(and $(findstring linux,$(MACHINE)),$(if $(or $(ANDROID),$(TARGET)),,1)),1)
.PHONY: test-stop-reports
test-stop-reports: $(CORE_LIB)
	CC="$(CC)" $(PYTHON) guests/gb/tests/test_stop_report.py "$(abspath $(CORE_LIB))"
	CC="$(CC)" sh guests/wasm/tests/stop.sh

test: test-stop-reports
endif

test: test-frame-options

NUMBER_PERF_FLAGS := -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -ffunction-sections -fdata-sections $(CORE_INC)
NUMBER_PERF_TESTS := $(addprefix $(BUILD)/test_number_,perf vkacct ws_floor ffx)
$(BUILD)/test_number_perf: core/perf.c core/tests/number_perf/test_number_perf.c core/include/number.h
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(NUMBER_PERF_FLAGS) $(filter %.c,$^) -pthread -Wl,--gc-sections -o $@
$(BUILD)/test_number_vkacct: core/vkacct.c core/tests/number_perf/test_number_vkacct.c core/include/number.h
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(NUMBER_PERF_FLAGS) $(filter %.c,$^) -pthread -ldl -Wl,--gc-sections -o $@
$(BUILD)/test_number_ws_floor: core/ws_floor.c core/tests/number_perf/test_number_ws_floor.c core/include/number.h
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(NUMBER_PERF_FLAGS) $(filter %.c,$^) -pthread -Wl,--gc-sections -o $@
$(BUILD)/test_number_ffx: core/ffx.c core/finish.c core/tests/number_perf/test_number_ffx.c core/include/number.h
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(NUMBER_PERF_FLAGS) $(filter %.c,$^) -Wl,--gc-sections,--wrap=calloc,--wrap=malloc -lm -o $@
.PHONY: number-perf-test
number-perf-test: $(NUMBER_PERF_TESTS)
	@set -eu; for t in $(abspath $(NUMBER_PERF_TESTS)); do "$$t"; done

test: number-perf-test

.PHONY: number-present-capture-test
number-present-capture-test:
	$(PYTHON) core/tests/number_present_capture/run.py
	$(PYTHON) core/tests/trace_finish.py

test: number-present-capture-test

.PHONY: filesave-fault-test
FILESAVE_SHIM := tests/filesave/win32-shim
FILESAVE_PROBE_FLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -ffunction-sections -fdata-sections -Wl,--gc-sections
$(BUILD)/filesave-fault-posix: tests/filesave/posix.c core/filesave.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) \
		$(addprefix -Xlinker --wrap=,fopen fwrite fflush fclose malloc open fsync close rename syscall link unlink) $(filter %.c,$^) -o $@
$(BUILD)/filesave-fault-win32: tests/filesave/win32.c core/filesave.c $(CORE_HDRS) $(wildcard $(FILESAVE_SHIM)/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) -D_WIN32 -DRL_STATIC_RUNTIME -I$(FILESAVE_SHIM) \
		-Wl,--wrap=malloc,--wrap=fdopen,--wrap=fwrite,--wrap=fflush,--wrap=fclose $(filter %.c,$^) -o $@
FILESAVE_EINTR_WRAP := mkdir stat fopen fwrite fflush fread fclose open fsync close rename link unlink
$(BUILD)/filesave-eintr-linux: tests/filesave/eintr.c core/filesave.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) \
		$(addprefix -Xlinker --wrap=,$(FILESAVE_EINTR_WRAP) syscall) $(filter %.c,$^) -o $@
$(BUILD)/filesave-eintr-darwin: tests/filesave/eintr.c tests/filesave/darwin.c core/filesave.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) -DFILESAVE_DARWIN_SHIM \
		$(addprefix -Xlinker --wrap=,$(FILESAVE_EINTR_WRAP) fcntl) $(filter-out core/filesave.c,$(filter %.c,$^)) -o $@
filesave-fault-test: $(BUILD)/filesave-fault-posix $(BUILD)/filesave-fault-win32 $(BUILD)/filesave-eintr-linux $(BUILD)/filesave-eintr-darwin
	@set -eu; work=$$(mktemp -d "$(abspath $(BUILD))/filesave-fault.XXXXXX"); \
		trap 'rmdir "$$work"' EXIT; cd "$$work"; \
		for t in $(abspath $^); do echo "$$t"; "$$t"; done
test: filesave-fault-test

.PHONY: wav-tap-test
$(BUILD)/wav_tap_test: tests/wav_tap.c $(CORE_LIB) $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS_BASE)) $(CORE_INC) $(CFLAGS) $< $(CORE_LIB) \
		-Wl,--wrap=fwrite,--wrap=fclose,--wrap=rl_wav_max_frames,--wrap=rl_wav_write_pcm,--wrap=rl_log,--wrap=rename,--wrap=sem_wait,--wrap=fsync -o $@ $(LDLIBS)
$(BUILD)/wav_clone_test: core/tests/wav/clone.c $(CORE_LIB) $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS_BASE)) $(CORE_INC) $(CFLAGS) $< $(CORE_LIB) -Wl,--wrap=ioctl -o $@ $(LDLIBS)
wav-tap-test: $(BUILD)/wav_tap_test $(BUILD)/wav_clone_test
	@set -eu; ulimit -c 0; work=$$(mktemp -d "$(abspath $(BUILD))/wav-tap.XXXXXX"); \
		trap 'rm -rf -- "$$work"' EXIT; cd "$$work"; \
		"$(abspath $(BUILD))/wav_clone_test"; \
		for t in header_failure short_45 short_47 short_48 short_51 short_63 sigxfsz riff_limit playback_limit \
			checkpoint_crash checkpoint_cost checkpoint_recovery warning_io slow_recorder one_shot_crash \
			one_shot_before_replace one_shot_after_replace replaced_recording worker_44100 worker_48000 \
			worker_recovery_budget worker_checkpoint_failure worker_first_checkpoint_failure publication_sync_failure; do \
			mkdir "$$t"; (cd "$$t"; "$(abspath $<)" "$$t"); \
		done
test: wav-tap-test
endif
endif

.PHONY: test-no-host-tmp
test-no-host-tmp: export RELIFT_AUDIO := null
test-no-host-tmp: export RELIFT_VIDEO := headless
test-no-host-tmp: export RELIFT_REPORT_DIR := $(abspath $(BUILD))/reports
test-no-host-tmp: $(CORE_TESTS) $(SWITCH_TESTS)
	sh core/tests/no-host-tmp.sh $(abspath $(CORE_TESTS))
	sh core/tests/no-host-tmp.sh $(abspath $(SWITCH_TESTS))

.PHONY: switch-scratch-test
switch-scratch-test: $(SWITCH_TESTS)
	sh guests/switch/tests/scratch-isolation.sh $(abspath $(SWITCH_TESTS))

test: switch-scratch-test

.PHONY: test-keep-awake
test-keep-awake:
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(CFLAGS) host/tests/test_keep_awake.c -o $(BUILD)/keep_awake_tests
	$(abspath $(BUILD))/keep_awake_tests

.PHONY: test-menu-sdl3
# Headless SDL input tests use a virtual controller and do not need a GPU or a desktop session.
test-menu-sdl3: test-keep-awake $(CORE_LIB)
ifeq ($(shell uname -s),Linux)
	CC="$(CC)" $(PYTHON) host/tests/test_stop.py "$(abspath $(CORE_LIB))"
endif
	CC="$(CC)" $(PYTHON) host/tests/test_menu_notices.py
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) $$(pkg-config --cflags sdl3) host/tests/test_menu_sdl3.c $(CORE_LIB) -o $(BUILD)/menu_sdl3_tests $(LDLIBS) -ldl $$(pkg-config --libs sdl3)
	DBUS_SESSION_BUS_ADDRESS=unix:path=/dev/null DBUS_SYSTEM_BUS_ADDRESS=unix:path=/dev/null $(abspath $(BUILD))/menu_sdl3_tests

$(BUILD)/switch_wait_win.exe: guests/switch/tests/win/wait.c guests/switch/kobj.c core/timed_wake.c $(SWITCH_HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS_BASE) $(SWITCH_INC) $(CFLAGS) -static -pthread $< core/timed_wake.c -o $@

.PHONY: vk-regression-tests vk-forward-fixtures vk-device-isolation
VK_FORWARD_TESTS := $(addprefix $(BUILD)/vk_forward_,$(addsuffix $(EXE),multiple_queues capture_setup overlay_resize))
VK_FORWARD_FIXTURES := $(addprefix $(BUILD)/vk_forward_,$(addsuffix $(EXE),callback_ownership shared_lease split_attachments \
    host_images window_lifetime cache_import image_readback))
$(BUILD)/vk_forward_host_images$(EXE): gpuapi/vk/vk_swap.c
$(BUILD)/vk_forward_window_lifetime$(EXE): guests/switch/vk/vk_window.c guests/switch/vk/vk_wsi.c guests/switch/srv_vi.c gpuapi/vk/tests/call_fixture.h
$(BUILD)/vk_forward_cache_import$(EXE): gpuapi/vk/vk_mem.c gpuapi/vk/tests/call_fixture.h
$(BUILD)/vk_forward_image_readback$(EXE): gpuapi/vk/vk_image.c gpuapi/vk/vk_format.c gpuapi/vk/vk_props.c gpuapi/vk/tests/call_fixture.h
$(BUILD)/vk_forward_callback_ownership$(EXE): gpuapi/vk/vk_cb.c
$(BUILD)/vk_forward_shared_lease$(EXE): gpuapi/vk/vk_share.c
$(BUILD)/vk_forward_split_attachments$(EXE): gpuapi/vk/vk_pass.c gpuapi/vk/vk_split.c
vk-forward-fixtures: $(VK_FORWARD_FIXTURES)
	@set -e; for test in $(abspath $(VK_FORWARD_FIXTURES)); do "$$test"; done

ifeq ($(shell uname -s),Linux)
vk-regression-tests: $(CORE_LIB)
endif
vk-regression-tests: vk-forward-fixtures $(VK_FORWARD_TESTS)
ifeq ($(shell uname -s),Linux)
	CC="$(CC)" $(PYTHON) gpuapi/vk/tests/test_stop.py "$(abspath $(CORE_LIB))"
endif
	@set -e; for test in $(abspath $(VK_FORWARD_TESTS)); do "$$test"; done
	@set -e; for mode in create marker reset; do "$(abspath $(BUILD))/vk_forward_multiple_queues$(EXE)" "$$mode"; done
	CC="$(CC)" $(PYTHON) core/tests/test_vk_capture_faults.py

VK_FORWARD_COMMA := ,
VK_FORWARD_STRIP := $(if $(APPLE),-Wl$(VK_FORWARD_COMMA)-dead_strip,-Wl$(VK_FORWARD_COMMA)--gc-sections)
$(BUILD)/vk_forward_multiple_queues$(EXE): gpuapi/vk/vk_submit.c
$(BUILD)/vk_forward_capture_setup$(EXE): gpuapi/vk/vk_swap.c
$(BUILD)/vk_forward_overlay_resize$(EXE): gpuapi/vk/vk_overlay.c gpuapi/vk/vk_overlay.h
$(BUILD)/vk_forward_%$(EXE): gpuapi/vk/tests/%.c gpuapi/vk/vkf.h core/finish.c
	@mkdir -p $(BUILD)
	$(CC) -std=c11 -D_GNU_SOURCE $(TARGET_FLAGS) $(CPU_FLAGS) $(ARCH_FLAGS) $(WARN) $(VK_INC) \
		-ffunction-sections -fdata-sections $< core/finish.c -o $@ $(LDFLAGS) $(VK_FORWARD_STRIP) $(LDLIBS)

# Explicit Linux integration test; requires Vulkan headers, loader and an ICD.
vk-device-isolation:
	@mkdir -p $(BUILD)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) -std=gnu11 $(CORE_INC) -ffunction-sections -fdata-sections \
		-Wl,--gc-sections core/tests/vulkan/test_vk_devices.c -lvulkan -lpthread -o $(BUILD)/vk_device_isolation
	timeout 30 $(abspath $(BUILD))/vk_device_isolation

.PHONY: nvn-cuda-abi-test
nvn-cuda-abi-test: $(SWITCH_TESTS)
	bash guests/switch/tests/cuda-abi.sh "$(abspath $(SWITCH_TESTS))"

.PHONY: nvn-guards check-vk-outcomes
check-vk-outcomes:
	PYTHONDONTWRITEBYTECODE=1 $(PYTHON) guests/switch/tests/test_audit_vk_skips.py
	PYTHONDONTWRITEBYTECODE=1 $(PYTHON) guests/switch/tests/audit_vk_skips.py

nvn-guards: check-vk-outcomes
	CC="$(CC)" python3 guests/switch/tests/check_nvn_memory.py
	python3 guests/switch/tests/audit_nvn_commands.py
	python3 guests/switch/tests/test_nvn_commands.py

ifeq ($(and $(findstring linux,$(MACHINE)),$(if $(or $(ANDROID),$(TARGET)),,1)),1)
GXVK_TOKEN_TEST := $(BUILD)/gc_gxvk_token
GXVK_TOKEN_OBJS := $(call obj,guests/gc/tests/test_gxvk_token.c)
GXVK_FLIPPERC := $(or $(FLIPPERC_LIB),$(BUILD)/gxvk-flipperc/release/librelift_gpu_flipperc.a)
GXVK_WRAP := rl_fault_installed rl_fault_add_hook rl_vm_host_access rl_vm_host_watch
GXVK_RUN = $(PYTHON) guests/gc/tests/run_gxvk_token.py "$(abspath $(GXVK_TOKEN_TEST))" \
	"$(abspath ../gpus/flipper/src/testdata/lesson08-frame1.fifo)"

ifeq ($(FLIPPERC_LIB),)
.PHONY: gxvk-flipperc-refresh
gxvk-flipperc-refresh:
$(GXVK_FLIPPERC): gxvk-flipperc-refresh
	cd .. && cargo build --locked --release --manifest-path gpus/flipperc/Cargo.toml \
		--target-dir "$(abspath $(BUILD)/gxvk-flipperc)"
endif

$(GXVK_TOKEN_OBJS): $(BUILD)/obj/%.o: %.c $(GC_HDRS) Makefile
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GC_INC) $(CFLAGS) -c $< -o $@

$(GXVK_TOKEN_TEST): $(GXVK_TOKEN_OBJS) $(CORE_OBJS) $(filter-out $(call obj,guests/gc/gxvk.c),$(GC_OBJS)) $(GXVK_FLIPPERC)
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(LDFLAGS) $(LDLIBS) $(addprefix -Wl$(VK_FORWARD_COMMA)--wrap=,$(GXVK_WRAP))
endif

# The forwarding layer tests on each host Vulkan device (RELIFT_VK_DEVICE set: that one only).
vk-tests: $(VK_TESTS) $(SWITCH_TESTS) $(GXVK_TOKEN_TEST) vk-regression-tests nvn-guards
	sh guests/switch/tests/nvn-path-isolation.sh "$(abspath $(SWITCH_TESTS))"
	sh guests/switch/tests/nvn-path-isolation.sh "$(abspath $(VK_TESTS))"
	@if [ -n "$$RELIFT_VK_REQUIRE" ]; then sh core/tests/vk-choice.sh $(abspath $(SWITCH_TESTS)) $(abspath $(VK_TESTS)); fi
	@if [ "$$(uname -s)" = Linux ] && [ -n "$$RELIFT_VK_REQUIRE" ]; then sh core/tests/vk-no-icd.sh $(abspath $(VK_TESTS)); fi
	@run_device() { \
		echo "$(VK_TESTS) on $$RELIFT_VK_DEVICE"; \
		$(TEST_READ_ONLY_CWD) "$(abspath $(VK_TESTS))" $(if $(GXVK_TOKEN_TEST),&& $(GXVK_RUN)); \
	}; \
	if [ -n "$$RELIFT_VK_DEVICE" ]; then run_device; \
	else devs=$$(RELIFT_VK_LIST_DEVICES=1 $(abspath $(VK_TESTS)) 2>/dev/null) || exit $$?; \
		if [ -z "$$devs" ]; then $(TEST_READ_ONLY_CWD) "$(abspath $(VK_TESTS))"; \
		else printf '%s\n' "$$devs" | sort -u | while IFS= read -r d; do \
			RELIFT_VK_DEVICE="$$d" run_device || exit $$?; done; fi; fi

# The synthetic Vulkan program: a window with VIDEO=sdl3 and a display,
# headless surfaces otherwise (make test always runs headless, RELIFT_VIDEO=headless).
# Exit 77 means no host Vulkan (skipped).
vk-present vk-present-offscreen: $(VK_PRESENT)
	@mkdir -p $(BUILD)/$@-sdmc
	RELIFT_SDMC=$(abspath $(BUILD))/$@-sdmc $(abspath $(VK_PRESENT)); rc=$$?; \
		if [ $$rc -eq 77 ]; then echo "$@ skipped: no host Vulkan"; else exit $$rc; fi

.PHONY: vk-present-offscreen
vk-present-offscreen: export RELIFT_VIDEO := offscreen
vk-present-offscreen: export RELIFT_DEMO_FRAMES := 12

# Each object also depends on every header its compile read (the -MMD lists
# next to it), so a header outside a rule's *_HDRS still rebuilds it.
include tests/multicpu/rules.mk

-include $(sort $(patsubst %.o,%.d,$(foreach v,$(filter %_OBJS,$(.VARIABLES)),$(filter %.o,$($(v))))))

.PHONY: check-hid-snapshot
check-hid-snapshot:
	$(PYTHON) guests/switch/tests/check_hid_snapshot.py
	$(PYTHON) guests/switch/tests/test_check_hid_snapshot.py

charter:
	$(PYTHON) charter/check.py

.PHONY: charter-teak-include
charter-teak-include:
	@printf '%s\n' '$(TEAK_INC)'

WASI_ZIG ?= zig
WASI_LINUX_BUILD := $(BUILD)/wasi-linux
WASI_LINUX_SRCS := $(wildcard guests/linux/*.c)
WASI_LINUX_OBJS := $(patsubst %.c,$(WASI_LINUX_BUILD)/%.o,$(WASI_LINUX_SRCS))
WASI_LINUX_FLAGS := -target wasm32-wasi -mcpu=generic -mtail-call -std=c11 -O2 $(WARN) \
	-D_GNU_SOURCE -D_WASI_EMULATED_MMAN -D_WASI_EMULATED_SIGNAL -D_WASI_EMULATED_GETPID -D_WASI_EMULATED_PROCESS_CLOCKS \
	-Icore/include -Icore -Icpus/arm64/include -Icpus/arm64 -Icpus/x64/include -Icpus/x64 -Icpus/x86/include -Icpus/x86 \
	-Icpus/ppc/include -Icpus/ppc -Icpus/arm32/include -Icpus/arm32 -Iguests/linux

$(WASI_LINUX_OBJS): $(WASI_LINUX_BUILD)/%.o: %.c $(wildcard guests/linux/*.h)
	@mkdir -p $(dir $@)
	$(WASI_ZIG) cc $(WASI_LINUX_FLAGS) -c $< -o $@

.PHONY: wasi-linux
wasi-linux: $(WASI_LINUX_OBJS)

# The host libraries a program linking the runtime's archives needs (SDL3,
# MoltenVK on macOS, ...), one line, for test harnesses built outside make.
print-ldlibs:
	@echo $(LDLIBS)

GBX_TESTS := $(BUILD)/gb_exact_tests
GBX_TEST_OBJ := $(call obj,guests/gb/exact/tests/test_register.c)
$(GBX_TEST_OBJ): $(BUILD)/obj/%.o: %.c guests/gb/exact/exact.c $(GBX_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GBX_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

ifneq ($(findstring linux,$(MACHINE)),)
TEST_WRAP_LDLIBS_$(GBX_TESTS) := -Wl,--wrap=rl_thread_alloc,--wrap=rl_gbx_run
endif
$(GBX_TESTS): $(GBX_TEST_OBJ) $(RUNNER_OBJS) $(CORE_OBJS) $(SM83_OBJS) $(GB_OBJS) $(filter-out $(call obj,guests/gb/exact/exact.c),$(GBX_OBJS)) $(GBDEV_LIB)
	$(if $(GBDEV_LIB),,$(error set GBDEV_LIB to librelift_gb_devices.a with interpreter support))
	$(CC) $(TARGET_FLAGS) $(CPU_FLAGS) $^ -o $@ $(LDLIBS) $(test_wrap_ldlibs) $(TEST_SPIRV_LIBS)

gdb-test: $(SWITCH_TESTS) $(GBAR_TESTS) $(N64R_TESTS)
	CC="$(CC)" sh tools/gdb/test.sh $(BUILD)
	sh tools/gdb/stub-test.sh $(BUILD)

clean:
	rm -rf $(BUILD)
