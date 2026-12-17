# Builds the relift C runtime per layer and links the layers: core (no guest
# OS, no guest CPU), cpus/arm64 (the ARM64 lifted-code ABI), cpus/sm83 (the
# SM83 lifted-code ABI), cpus/z80 (the Z80 lifted-code ABI), cpus/x86 (the IA-32 lifted-code ABI), cpus/x64 (the x86-64 lifted-code ABI), cpus/arm32 (the ARMv4T lifted-code ABI), cpus/mips (the VR4300 lifted-code ABI), cpus/rsp (the RSP lifted-code ABI and its run), guests/switch (Horizon), guests/gb (the Game Boy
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

TARGET_FLAGS := $(if $(TARGET),-target $(TARGET),)
MACHINE := $(if $(TARGET),$(TARGET),$(shell $(CC) -dumpmachine))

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
CFLAGS_BASE := -std=c11 $(OPT) -g $(WARN) $(TARGET_FLAGS) $(ARCH_FLAGS) $(if $(WINDOWS),-DRL_STATIC_RUNTIME,-fPIC) \
	-fvisibility=hidden -fno-omit-frame-pointer -D_GNU_SOURCE -D_DARWIN_C_SOURCE -DRL_BUILDING_RUNTIME -DRL_CHECKS \
	-MMD -MP
LDLIBS := $(if $(or $(WINDOWS),$(ANDROID)),,-lpthread) $(if $(WINDOWS),,-lm) $(if $(WINDOWS),-lws2_32)
HOST_SRCS :=
ifeq ($(AUDIO),real)
HOST_SRCS += host/audio_sdl3.c host/opus_libopus.c
CFLAGS_BASE += -DRL_HOST_AUDIO -DRL_HOST_OPUS $(shell pkg-config --cflags opus sdl3)
LDLIBS += $(shell pkg-config --libs opus sdl3)
endif
ifeq ($(VIDEO),sdl3)
HOST_SRCS += host/window_sdl3.c $(if $(ANDROID),host/android_sdl3.c host/android_display.c)
CFLAGS_BASE += -DRL_HOST_VIDEO $(shell pkg-config --cflags sdl3)
LDLIBS += $(shell pkg-config --libs sdl3) $(if $(ANDROID),-llog -landroid)
else ifneq ($(VIDEO),none)
$(error VIDEO must be none or sdl3)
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
CFLAGS_BASE += -DRL_VULKAN_LINKED
LDLIBS += -L$(MOLTENVK_DIR)/lib -Wl,-rpath,$(MOLTENVK_DIR)/lib -lMoltenVK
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

# The GameCube GPU front end (gpus/flipperc): FLIPPERC_LIB=<path to librelift_gpu_flipperc.a> links it into
# gc_run_tests. Without it gcmain.c's weak references stay NULL, which ELF and PE linkers allow and Apple's does not.
FLIPPERC_LIB ?=

# Include paths per layer: a layer sees itself and the layers below it.
CORE_INC := -Icore/include -Icore
ARM64_INC := $(CORE_INC) -Icpus/arm64/include -Icpus/arm64
SWITCH_INC := $(ARM64_INC) -Iguests/switch -Igpuapi/vk
GB_INC := $(CORE_INC) -Iguests/gb
GBA_INC := $(CORE_INC) -Iguests/gba
SMS_INC := $(CORE_INC) -Iguests/sms
GC_INC := $(CORE_INC) -Iguests/gc -I../gpus/flipperc/include
GCR_INC = $(PPC_INC) -Iguests/gc -I../gpus/flipperc/include -Iguests/gc/run -Iguests/gc/run/include
LINUX_INC := $(ARM64_INC) -Iguests/linux
N64_INC := $(CORE_INC) -Iguests/n64
PS1_INC := $(CORE_INC) -Iguests/ps1
PS1R_INC = $(R3000A_INC) -Iguests/ps1 -Iguests/ps1/run -Iguests/ps1/run/include
SM83_INC := $(CORE_INC) -Icpus/sm83/include -Icpus/sm83
Z80_INC := $(CORE_INC) -Icpus/z80/include -Icpus/z80
X86_INC := $(CORE_INC) -Icpus/x86/include -Icpus/x86
X64_INC := $(CORE_INC) -Icpus/x64/include -Icpus/x64
ARM32_INC := $(CORE_INC) -Icpus/arm32/include -Icpus/arm32
MIPS_INC := $(CORE_INC) -Icpus/mips/include -Icpus/mips
R3000A_INC := $(CORE_INC) -Icpus/r3000a/include -Icpus/r3000a
PPC_INC := $(CORE_INC) -Icpus/ppc/include -Icpus/ppc
WIIU_INC := $(PPC_INC) -Iguests/wiiu -Igpuapi/vk/gen $(if $(R700_LIB),-DRL_WIIU_R700 -I../gpus/r700c/include)
R5900_INC := $(CORE_INC) -Icpus/r5900/include -Icpus/r5900
PS2_INC = $(R5900_INC) -Iguests/ps2 -Iguests/ps2/include
RSP_INC := $(CORE_INC) -Icpus/rsp/include -Icpus/rsp
NDS_INC := $(ARM32_INC) -Iguests/nds
ZSTD_DEFS := -DZSTDLIB_VISIBLE= -DZSTDLIB_HIDDEN=
VK_INC := $(SWITCH_INC) -Iguests/switch/vk -Igpuapi/vk -Igpuapi/vk/gen -Iguests/switch/nvn -Ithird_party/zstd $(ZSTD_DEFS)
RUNNER_INC := -Icore/tests

CORE_SRCS := $(wildcard core/*.c) $(HOST_SRCS)
CORE_ASM := $(wildcard core/*.S)
CORE_HDRS := $(wildcard core/include/relift/*.h core/*.h)
ARM64_SRCS := $(wildcard cpus/arm64/*.c)
ARM64_ASM := $(wildcard cpus/arm64/*.S)
ARM64_HDRS := $(CORE_HDRS) $(wildcard cpus/arm64/include/relift/arm64/*.h cpus/arm64/*.h)
SM83_SRCS := $(wildcard cpus/sm83/*.c)
Z80_SRCS := $(wildcard cpus/z80/*.c)
X86_SRCS := $(wildcard cpus/x86/*.c)
X64_SRCS := $(wildcard cpus/x64/*.c)
SM83_HDRS := $(CORE_HDRS) $(wildcard cpus/sm83/include/relift/sm83/*.h cpus/sm83/*.h)
Z80_HDRS := $(CORE_HDRS) $(wildcard cpus/z80/include/relift/z80/*.h cpus/z80/*.h)
X86_HDRS := $(CORE_HDRS) $(wildcard cpus/x86/include/relift/x86/*.h cpus/x86/*.h)
X64_HDRS := $(CORE_HDRS) $(wildcard cpus/x64/include/relift/x64/*.h cpus/x64/*.h)
ARM32_SRCS := $(wildcard cpus/arm32/*.c)
ARM32_HDRS := $(CORE_HDRS) $(wildcard cpus/arm32/include/relift/arm32/*.h cpus/arm32/*.h)
MIPS_SRCS := $(wildcard cpus/mips/*.c)
MIPS_HDRS := $(CORE_HDRS) $(wildcard cpus/mips/include/relift/mips/*.h cpus/mips/*.h)
PPC_SRCS := $(wildcard cpus/ppc/*.c)
PPC_HDRS := $(CORE_HDRS) $(wildcard cpus/ppc/include/relift/ppc/*.h cpus/ppc/*.h)
RSP_SRCS := $(wildcard cpus/rsp/*.c)
RSP_HDRS := $(CORE_HDRS) $(wildcard cpus/rsp/include/relift/rsp/*.h cpus/rsp/*.h)
SWITCH_SRCS := $(wildcard guests/switch/*.c)
SWITCH_HDRS := $(ARM64_HDRS) $(wildcard guests/switch/*.h) gpuapi/vk/vk.h
GB_SRCS := $(filter-out guests/gb/gbdev.c,$(wildcard guests/gb/*.c))
GB_HDRS := $(CORE_HDRS) $(wildcard guests/gb/*.h)
GBDEV_SRCS := guests/gb/gbdev.c guests/gb/devtests/lockstep.c
GBA_SRCS := $(wildcard guests/gba/*.c guests/gba/bios/*.c guests/gba/ppu/*.c)
GBA_HDRS := $(CORE_HDRS) $(wildcard guests/gba/*.h guests/gba/bios/*.h guests/gba/ppu/*.h)
NDS_SRCS := $(wildcard guests/nds/*.c)
NDS_HDRS := $(ARM32_HDRS) $(wildcard guests/nds/*.h)
GBX_INC := $(SM83_INC) -Iguests/gb -Iguests/gb/exact -Iguests/gb/exact/include
GBX_SRCS := $(wildcard guests/gb/exact/*.c)
GBX_HDRS := $(SM83_HDRS) $(wildcard guests/gb/*.h guests/gb/exact/*.h guests/gb/exact/include/relift/gb/*.h)
GBAR_INC := $(ARM32_INC) -Iguests/gba -Iguests/gba/run -Iguests/gba/run/include
GBAR_SRCS := $(wildcard guests/gba/run/*.c)
GBAR_HDRS := $(ARM32_HDRS) $(GBA_HDRS) $(wildcard guests/gba/run/*.h guests/gba/run/include/relift/gba/*.h)
LINUX_COMMON_SRCS := $(filter-out guests/linux/arch_arm64.c guests/linux/arch_i386.c guests/linux/vdso_i386.c guests/linux/arch_x64.c guests/linux/vdso_x64.c guests/linux/arch_ppc.c,$(wildcard guests/linux/*.c))
LINUX_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_arm64.c
LINUX_HDRS := $(ARM64_HDRS) $(wildcard guests/linux/*.h)
LINUX_I386_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_i386.c guests/linux/vdso_i386.c $(X86_SRCS)
LINUX_I386_INC := $(X86_INC) -Iguests/linux
X64_INC := $(CORE_INC) -Icpus/x64/include -Icpus/x64
X64_SRCS := $(wildcard cpus/x64/*.c)
X64_HDRS := $(CORE_HDRS) $(wildcard cpus/x64/include/relift/x64/*.h cpus/x64/*.h)
LINUX_X64_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_x64.c guests/linux/vdso_x64.c $(X64_SRCS)
LINUX_X64_INC := $(X64_INC) -Iguests/linux
LINUX_X64_TEST_SRCS := $(wildcard guests/linux/tests/x64/*.c)
LINUX_PPC_SRCS := $(LINUX_COMMON_SRCS) guests/linux/arch_ppc.c $(PPC_SRCS)
LINUX_PPC_INC := $(PPC_INC) -Iguests/linux
LINUX_PPC_TEST_SRCS := $(wildcard guests/linux/tests/ppc/*.c)
LINUX_I386_TEST_SRCS := $(wildcard guests/linux/tests/i386/*.c) guests/linux/thunks/tg.c guests/linux/thunks/gen/z/tg_z.c
SMS_SRCS := $(wildcard guests/sms/*.c)
GC_SRCS := $(wildcard guests/gc/*.c)
GC_HDRS := $(CORE_HDRS) $(wildcard guests/gc/*.h ../gpus/flipperc/include/*.h)
GCR_SRCS := $(wildcard guests/gc/run/*.c)
GCR_HDRS = $(PPC_HDRS) $(GC_HDRS) $(wildcard guests/gc/run/*.h guests/gc/run/include/relift/gc/*.h)
SMS_HDRS := $(CORE_HDRS) $(wildcard guests/sms/*.h)
SMSR_INC := $(Z80_INC) -Iguests/sms -Iguests/sms/run -Iguests/sms/run/include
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
PS2_HDRS := $(R5900_HDRS) $(wildcard guests/ps2/*.h guests/ps2/include/relift/ps2/*.h)
PS1R_SRCS := $(wildcard guests/ps1/run/*.c)
PS1R_HDRS := $(R3000A_HDRS) $(PS1_HDRS) $(wildcard guests/ps1/run/*.h guests/ps1/run/include/relift/ps1/*.h)
N64R_INC := $(MIPS_INC) -Icpus/rsp -Iguests/n64 -Iguests/n64/run -Iguests/n64/run/include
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
CORE_TEST_SRCS := $(filter-out $(RUNNER_SRCS),$(wildcard core/tests/*.c))
ARM64_TEST_SRCS := $(wildcard cpus/arm64/tests/*.c)
SM83_TEST_SRCS := $(wildcard cpus/sm83/tests/*.c)
Z80_TEST_SRCS := $(wildcard cpus/z80/tests/*.c)
X86_TEST_SRCS := $(wildcard cpus/x86/tests/*.c)
X64_TEST_SRCS := $(wildcard cpus/x64/tests/*.c)
ARM32_TEST_SRCS := $(wildcard cpus/arm32/tests/*.c)
MIPS_TEST_SRCS := $(wildcard cpus/mips/tests/*.c)
PPC_TEST_SRCS := $(wildcard cpus/ppc/tests/*.c)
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
NDS_TEST_HDRS := $(wildcard guests/nds/tests/*.h)
VK_TEST_SRCS := $(wildcard guests/switch/vk/tests/*.c guests/switch/nvn/tests/*.c)
VK_DEMO_SRCS := guests/switch/vk/demo/vk_present.c
VK_CHECK_SRCS := guests/switch/nvn/tools/compile_check.c

obj = $(patsubst %.S,$(BUILD)/obj/%.o,$(patsubst %.c,$(BUILD)/obj/%.o,$(1)))
CORE_ASM_OBJS := $(call obj,$(CORE_ASM))
CORE_OBJS := $(call obj,$(CORE_SRCS)) $(CORE_ASM_OBJS)
FIBER_OBJS := $(call obj,$(FIBER_SRCS) $(FIBER_ASM))
SCHED_OBJS := $(call obj,$(SCHED_SRCS)) $(FIBER_OBJS)
ARM64_ASM_OBJS := $(call obj,$(ARM64_ASM))
ARM64_OBJS := $(call obj,$(ARM64_SRCS)) $(ARM64_ASM_OBJS)
SM83_OBJS := $(call obj,$(SM83_SRCS))
Z80_OBJS := $(call obj,$(Z80_SRCS))
X86_OBJS := $(call obj,$(X86_SRCS))
X64_OBJS := $(call obj,$(X64_SRCS))
ARM32_OBJS := $(call obj,$(ARM32_SRCS))
MIPS_OBJS := $(call obj,$(MIPS_SRCS))
PPC_OBJS := $(call obj,$(PPC_SRCS))
RSP_OBJS := $(call obj,$(RSP_SRCS))
SWITCH_OBJS := $(call obj,$(SWITCH_SRCS))
VK_OBJS := $(call obj,$(VK_SRCS)) $(if $(XLATE_LIB),,$(BUILD)/obj/third_party/zstd/zstddeclib.o)
GB_OBJS := $(call obj,$(GB_SRCS))
GBDEV_OBJS := $(call obj,$(GBDEV_SRCS))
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
macx64obj = $(patsubst %.c,$(BUILD)/obj-macx64/%.o,$(1))
MACOS_X64_OBJS := $(call macx64obj,$(MACOS_X64_SRCS))
MACOS_X64_TEST_OBJS := $(call macx64obj,$(MACOS_X64_TEST_SRCS))
SMS_OBJS := $(call obj,$(SMS_SRCS))
GC_OBJS := $(call obj,$(GC_SRCS))
GC_TEST_OBJS := $(call obj,$(GC_TEST_SRCS))
GCR_OBJS := $(call obj,$(GCR_SRCS))
GCR_TEST_OBJS := $(call obj,$(GCR_TEST_SRCS))
SMS_TEST_OBJS := $(call obj,$(SMS_TEST_SRCS))
SMS_TOOL_OBJS := $(call obj,$(SMS_TOOL_SRCS))
SMSR_OBJS := $(call obj,$(SMSR_SRCS))
N64_OBJS := $(call obj,$(N64_SRCS))
N64_TEST_OBJS := $(call obj,$(N64_TEST_SRCS))
WIIU_OBJS := $(call obj,$(WIIU_SRCS))
WIIU_TEST_OBJS := $(call obj,$(WIIU_TEST_SRCS))
PS1_OBJS := $(call obj,$(PS1_SRCS))
PS1_TEST_OBJS := $(call obj,$(PS1_TEST_SRCS))
R3000A_OBJS := $(call obj,$(R3000A_SRCS))
R5900_OBJS := $(call obj,$(R5900_SRCS))
PS2_OBJS := $(call obj,$(PS2_SRCS))
R3000A_TEST_OBJS := $(call obj,$(R3000A_TEST_SRCS))
PS1R_OBJS := $(call obj,$(PS1R_SRCS))
N64R_OBJS := $(call obj,$(N64R_SRCS))
N64R_TEST_OBJS := $(call obj,$(N64R_TEST_SRCS))
NDSR_OBJS := $(call obj,$(NDSR_SRCS))
NDSR_TEST_OBJS := $(call obj,$(NDSR_TEST_SRCS))
NDS_OBJS := $(call obj,$(NDS_SRCS))
NDS_TEST_OBJS := $(call obj,$(NDS_TEST_SRCS))
RUNNER_OBJS := $(call obj,$(RUNNER_SRCS))
CORE_TEST_OBJS := $(call obj,$(CORE_TEST_SRCS))
ARM64_TEST_OBJS := $(call obj,$(ARM64_TEST_SRCS))
SM83_TEST_OBJS := $(call obj,$(SM83_TEST_SRCS))
Z80_TEST_OBJS := $(call obj,$(Z80_TEST_SRCS))
X86_TEST_OBJS := $(call obj,$(X86_TEST_SRCS))
X64_TEST_OBJS := $(call obj,$(X64_TEST_SRCS))
ARM32_TEST_OBJS := $(call obj,$(ARM32_TEST_SRCS))
MIPS_TEST_OBJS := $(call obj,$(MIPS_TEST_SRCS))
PPC_TEST_OBJS := $(call obj,$(PPC_TEST_SRCS))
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
X86_LIB := $(BUILD)/librelift_x86.a
X64_LIB := $(BUILD)/librelift_x64.a
ARM32_LIB := $(BUILD)/librelift_arm32.a
MIPS_LIB := $(BUILD)/librelift_mips.a
PPC_LIB := $(BUILD)/librelift_ppc.a
RSP_LIB := $(BUILD)/librelift_rsp.a
SWITCH_LIB := $(BUILD)/librelift_switch.a
VK_LIB := $(BUILD)/librelift_switch_vk.a
GB_LIB := $(BUILD)/librelift_gb.a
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
PS1R_LIB := $(BUILD)/librelift_ps1_run.a
N64R_LIB := $(BUILD)/librelift_n64_run.a
NDSR_LIB := $(BUILD)/librelift_nds_run.a
NDS_LIB := $(BUILD)/librelift_nds.a
STATIC := $(BUILD)/librelift_rt.a
SHARED := $(BUILD)/librelift_rt.$(SHLIB_EXT)
CORE_TESTS := $(BUILD)/core_tests
ARM64_TESTS := $(BUILD)/arm64_tests
SM83_TESTS := $(BUILD)/sm83_tests
Z80_TESTS := $(BUILD)/z80_tests
X86_TESTS := $(BUILD)/x86_tests
X64_TESTS := $(BUILD)/x64_tests
ARM32_TESTS := $(BUILD)/arm32_tests
MIPS_TESTS := $(BUILD)/mips_tests
PPC_TESTS := $(BUILD)/ppc_tests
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
MACOS_X64_TESTS := $(BUILD)/macos_x64_tests
SMS_TESTS := $(BUILD)/sms_tests
GC_TESTS := $(BUILD)/gc_tests
GCR_TESTS := $(BUILD)/gc_run_tests
SMS_PSG_SCRIPT := $(BUILD)/sms_psg_script
SMS_YM2413_SCRIPT := $(BUILD)/sms_ym2413_script
N64_TESTS := $(BUILD)/n64_tests
WIIU_TESTS := $(BUILD)/wiiu_tests
PS1_TESTS := $(BUILD)/ps1_tests
R3000A_TESTS := $(BUILD)/r3000a_tests
N64R_TESTS := $(BUILD)/n64_run_tests
NDSR_TESTS := $(BUILD)/nds_run_tests
NDS_TESTS := $(BUILD)/nds_tests
VK_PRESENT := $(BUILD)/vk_present
VK_CHECK := $(BUILD)/relift_compile_check
TESTS := $(CORE_TESTS) $(ARM64_TESTS) $(SM83_TESTS) $(Z80_TESTS) $(X86_TESTS) $(X64_TESTS) $(ARM32_TESTS) $(MIPS_TESTS) $(PPC_TESTS) $(RSP_TESTS) $(SWITCH_TESTS) $(LINUX_TESTS) $(LINUX_I386_TESTS) $(LINUX_X64_TESTS) $(LINUX_PPC_TESTS) $(MACOS_TESTS) $(MACOS_X64_TESTS) $(VK_TESTS) $(GB_TESTS) $(GBA_TESTS) $(GBAR_TESTS) $(SMS_TESTS) $(N64_TESTS) $(N64R_TESTS) $(WIIU_TESTS) $(PS1_TESTS) $(R3000A_TESTS) $(GC_TESTS) $(GCR_TESTS) $(SMS_PSG_SCRIPT) $(SMS_YM2413_SCRIPT) $(NDS_TESTS) $(NDSR_TESTS) $(VK_PRESENT)
CRASH_OBJS := $(call obj,core/crash.c core/crash_posix.c core/crash_win.c) $(FIBER_OBJS)
CRASH_TEST_OBJS := $(call obj,core/tests/crash/crash_test.c)
CRASH_TEST := $(BUILD)/crash_test$(EXE)
FIBER_TEST_OBJS := $(call obj,core/tests/fiber/fiber_tests.c)
FIBER_TESTS := $(BUILD)/fiber_tests$(EXE)
SCHED_BENCH_OBJS := $(call obj,core/tests/bench/sched_bench.c)
SCHED_BENCH := $(BUILD)/sched_bench$(EXE)
PORTABLE := $(CRASH_TEST) $(FIBER_TESTS) $(SCHED_BENCH)

# The Game Boy devices come from a Rust static library (guests/gb/devices):
#   cargo build --release --manifest-path guests/gb/devices/Cargo.toml
#   make GBDEV_LIB=<target dir>/release/librelift_gb_devices.a gbdev-lockstep GBDEV_ROMS="a.gb b.gbc"
GBDEV_LIB ?=
GBDEV_ROMS ?=
GBDEV_FRAMES ?= 60
GBDEV_LOCKSTEP := $(BUILD)/gb_lockstep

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
.PHONY: compile-check compile-check-test all libs test portable gbdev-lockstep gb-devcmp test-portable charter print-ldlibs gdb-test sched-bench vk-present clean
all: $(MIPS_FPU_CASES) $(CORE_LIB) $(ARM64_LIB) $(SM83_LIB) $(Z80_LIB) $(X86_LIB) $(X64_LIB) $(ARM32_LIB) $(MIPS_LIB) $(PPC_LIB) $(WIIU_LIB) $(RSP_LIB) $(SWITCH_LIB) $(LINUX_LIB) $(VK_LIB) $(GB_LIB) $(GBA_LIB) $(GBX_LIB) $(GBAR_LIB) $(SMS_LIB) $(SMSR_LIB) $(N64_LIB) $(N64R_LIB) $(PS1_LIB) $(R3000A_LIB) $(PS1R_LIB) $(R5900_LIB) $(PS2_LIB) $(NDS_LIB) $(NDSR_LIB) $(STATIC) $(SHARED) $(TESTS) $(PORTABLE) $(GC_LIB) $(GCR_LIB)
libs: $(CORE_LIB) $(ARM64_LIB) $(SM83_LIB) $(Z80_LIB) $(X86_LIB) $(X64_LIB) $(ARM32_LIB) $(MIPS_LIB) $(PPC_LIB) $(WIIU_LIB) $(RSP_LIB) $(SWITCH_LIB) $(LINUX_LIB) $(VK_LIB) $(GB_LIB) $(GBA_LIB) $(GBX_LIB) $(GBAR_LIB) $(SMS_LIB) $(SMSR_LIB) $(N64_LIB) $(N64R_LIB) $(PS1_LIB) $(R3000A_LIB) $(PS1R_LIB) $(R5900_LIB) $(PS2_LIB) $(NDS_LIB) $(NDSR_LIB) $(STATIC) $(SHARED) $(GC_LIB) $(GCR_LIB)
portable: $(PORTABLE)

$(filter-out $(CORE_ASM_OBJS),$(CORE_OBJS)): $(BUILD)/obj/%.o: %.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) -c $< -o $@

$(CORE_ASM_OBJS): $(BUILD)/obj/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) -g -c $< -o $@

$(ARM64_ASM_OBJS): $(BUILD)/obj/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(TARGET_FLAGS) -g -c $< -o $@

$(filter-out $(ARM64_ASM_OBJS),$(ARM64_OBJS)): $(BUILD)/obj/%.o: %.c $(ARM64_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(ARM64_INC) $(CFLAGS) -c $< -o $@

$(SM83_OBJS): $(BUILD)/obj/%.o: %.c $(SM83_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SM83_INC) $(CFLAGS) -c $< -o $@
$(Z80_OBJS): $(BUILD)/obj/%.o: %.c $(Z80_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(Z80_INC) $(CFLAGS) -c $< -o $@

$(SM83_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SM83_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SM83_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@
$(Z80_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(Z80_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(Z80_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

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

$(LINUX_X64_OBJS) $(LINUX_X64_TEST_OBJS): $(BUILD)/obj-x64/%.o: %.c $(wildcard guests/linux/*.h) $(X64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(LINUX_X64_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(MACOS_X64_OBJS) $(MACOS_X64_TEST_OBJS): $(BUILD)/obj-macx64/%.o: %.c $(wildcard guests/macos/*.h) $(X64_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(MACOS_X64_INC) $(RUNNER_INC) $(MACOS_X64_DEFS) $(CFLAGS) -c $< -o $@

$(SMS_OBJS): $(BUILD)/obj/%.o: %.c $(SMS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SMS_INC) $(CFLAGS) -c $< -o $@

$(SMS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(SMSR_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(SMSR_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(SMSR_OBJS): $(BUILD)/obj/%.o: %.c $(SMSR_HDRS)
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
$(PS2_OBJS): $(BUILD)/obj/%.o: %.c $(PS2_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(PS2_INC) $(CFLAGS) -c $< -o $@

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

$(NDS_OBJS): $(BUILD)/obj/%.o: %.c $(NDS_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NDS_INC) $(CFLAGS) -c $< -o $@

$(NDS_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(NDS_HDRS) $(RUNNER_HDRS) $(NDS_TEST_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(NDS_INC) $(RUNNER_INC) $(CFLAGS) -Iguests/nds/tests -c $< -o $@

$(GBDEV_OBJS): $(BUILD)/obj/%.o: %.c $(GB_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(GB_INC) $(CFLAGS) -c $< -o $@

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
CORE_FIXTURE_OBJS := $(call obj,core/tests/test_post.c core/tests/test_svgr.c)
$(CORE_FIXTURE_OBJS): Makefile
$(RUNNER_OBJS) $(CORE_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CORE_HDRS) $(RUNNER_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(RUNNER_INC) $(CFLAGS) -c $(if $(filter $@,$(CORE_FIXTURE_OBJS)),"$(abspath $<)",$<) -o $@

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
$(X86_LIB): $(X86_OBJS)
$(X64_LIB): $(X64_OBJS)
$(ARM32_LIB): $(ARM32_OBJS)
$(MIPS_LIB): $(MIPS_OBJS)
$(PPC_LIB): $(PPC_OBJS)
$(RSP_LIB): $(RSP_OBJS)
$(SWITCH_LIB): $(SWITCH_OBJS)
$(VK_LIB): $(VK_OBJS)
$(GB_LIB): $(GB_OBJS)
$(GBA_LIB): $(GBA_OBJS)
$(GBX_LIB): $(GBX_OBJS)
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
$(PS1R_LIB): $(PS1R_OBJS)
$(GC_LIB): $(GC_OBJS)
$(GCR_LIB): $(GCR_OBJS)
$(N64R_LIB): $(N64R_OBJS)
$(NDS_LIB): $(NDS_OBJS)
$(NDSR_LIB): $(NDSR_OBJS)
$(STATIC): $(RT_OBJS)
$(CORE_LIB) $(ARM64_LIB) $(SM83_LIB) $(Z80_LIB) $(X86_LIB) $(X64_LIB) $(ARM32_LIB) $(MIPS_LIB) $(PPC_LIB) $(WIIU_LIB) $(RSP_LIB) $(SWITCH_LIB) $(LINUX_LIB) $(VK_LIB) $(GB_LIB) $(GBA_LIB) $(GBX_LIB) $(GBAR_LIB) $(SMS_LIB) $(SMSR_LIB) $(N64_LIB) $(N64R_LIB) $(PS1_LIB) $(R3000A_LIB) $(PS1R_LIB) $(R5900_LIB) $(PS2_LIB) $(NDS_LIB) $(NDSR_LIB) $(GC_LIB) $(GCR_LIB) $(STATIC):
	@rm -f $@
	$(AR) rcs $@ $^

$(SHARED): $(RT_OBJS)
	$(CC) $(TARGET_FLAGS) $(SHLIB_LDFLAGS) $^ -o $@ $(LDLIBS)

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

test: switch-prefetch-test
endif

# Each layer's tests link that layer and the ones below it, nothing above.
# Keep the injectable clock out of runtime objects used by non-test binaries.
$(call obj,core/tests/test_vkacct.c): CFLAGS_BASE += -DRL_VKACCT_TESTING
$(BUILD)/obj/core/vkacct_test.o: core/vkacct.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) -DRL_VKACCT_TESTING -c $< -o $@
$(CORE_TESTS): $(CORE_TEST_OBJS) $(RUNNER_OBJS) $(filter-out $(call obj,core/vkacct.c),$(CORE_OBJS)) $(BUILD)/obj/core/vkacct_test.o
$(ARM64_TESTS): $(ARM64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM64_OBJS)
$(SM83_TESTS): $(SM83_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(SM83_OBJS)
$(Z80_TESTS): $(Z80_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(Z80_OBJS)
$(X86_TESTS): $(X86_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(X86_OBJS)
$(X64_TESTS): $(X64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(X64_OBJS)
$(ARM32_TESTS): $(ARM32_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS)
$(MIPS_TESTS): $(MIPS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MIPS_OBJS)
$(PPC_TESTS): $(PPC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PPC_OBJS)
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

SWITCH_TEST_REPLACED := $(call obj,guests/switch/srv_vi.c guests/switch/nvn/nvn_prim.c guests/switch/nvn/nvn_draw.c)
$(SWITCH_TESTS): $(SWITCH_TEST_OBJS) $(RUNNER_OBJS) $(filter-out $(SWITCH_TEST_REPLACED),$(RT_OBJS)) $(VI_TEST_OBJ) $(INDEX_TEST_OBJS) | check-hid-snapshot
# Only switch_vk_tests links the object table built with the lookup hook.
NVN_OBJ_SRC := guests/switch/nvn/nvn_obj.c
NVN_OBJ_HOOK_OBJS := $(BUILD)/obj/guests/switch/nvn/nvn_obj_test_hook.o
$(NVN_OBJ_HOOK_OBJS): $(NVN_OBJ_SRC) guests/switch/nvn/tests/nvn_obj_test_hook.h $(VK_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(VK_INC) $(CFLAGS) -DRL_NVN_OBJ_TEST_HOOK -c $< -o $@
$(VK_TESTS): $(VK_TEST_OBJS) $(call obj,guests/switch/tests/nvn_scratch.c) $(RUNNER_OBJS) $(filter-out $(call obj,$(NVN_OBJ_SRC)),$(RT_OBJS)) $(NVN_OBJ_HOOK_OBJS)
$(GB_TESTS): $(GB_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GB_OBJS)
$(GBA_TESTS): $(GBA_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GBA_OBJS)
$(LINUX_TESTS): $(LINUX_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM64_OBJS) $(LINUX_OBJS)
$(MACOS_TESTS): $(MACOS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM64_OBJS) $(MACOS_OBJS)
$(LINUX_I386_TESTS): $(LINUX_I386_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_I386_OBJS)
$(LINUX_X64_TESTS): $(LINUX_X64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_X64_OBJS)
$(LINUX_PPC_TESTS): $(LINUX_PPC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(LINUX_PPC_OBJS)
$(MACOS_X64_TESTS): $(MACOS_X64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MACOS_X64_OBJS)
$(SMS_TESTS): $(SMS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(Z80_OBJS) $(SMS_OBJS) $(SMSR_OBJS)
$(SMS_PSG_SCRIPT): $(BUILD)/obj/guests/sms/tests/tool/psg_script.o $(SMS_OBJS)
$(SMS_YM2413_SCRIPT): $(BUILD)/obj/guests/sms/tests/tool/ym2413_script.o $(SMS_OBJS)
$(GBAR_TESTS): $(GBAR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(GBA_OBJS) $(GBAR_OBJS)
$(N64_TESTS): $(N64_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(N64_OBJS)
$(WIIU_TESTS): $(WIIU_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS)
# GNU-compatible linker fault injection, only in the PS1 test binary.
ifneq ($(findstring linux,$(MACHINE)),)
$(BUILD)/obj/guests/ps1/tests/test_main.o: override CFLAGS += -DRL_PS1_TEST_WRAP_SAVE -DRL_PS1_TEST_WRAP_CLOCK
$(PS1_TESTS): LDLIBS += -Wl,--wrap=rl_file_save_end,--wrap=rl_clock_ns,--wrap=rl_sleep_ns,--wrap=rl_audio_count_drop
endif
$(PS1_TESTS): $(PS1_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PS1_OBJS) $(PS1R_OBJS) $(R3000A_OBJS)
$(R3000A_TESTS): $(R3000A_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(R3000A_OBJS)
$(GC_TESTS): $(GC_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(GC_OBJS)
$(GCR_TESTS): $(GCR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(PPC_OBJS) $(GC_OBJS) $(GCR_OBJS) $(FLIPPERC_LIB)
$(N64R_TESTS): $(N64R_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(MIPS_OBJS) $(RSP_OBJS) $(N64_OBJS) $(N64R_OBJS)
$(NDS_TESTS): $(NDS_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(NDS_OBJS)
$(NDSR_TESTS): $(NDSR_TEST_OBJS) $(RUNNER_OBJS) $(CORE_OBJS) $(ARM32_OBJS) $(NDS_OBJS) $(NDSR_OBJS)
$(GBDEV_LOCKSTEP): $(GBDEV_OBJS) $(CORE_OBJS) $(GB_OBJS)
	$(if $(GBDEV_LIB),,$(error set GBDEV_LIB to librelift_gb_devices.a))
	$(CC) $(TARGET_FLAGS) $^ $(GBDEV_LIB) -o $@ $(LDLIBS) -lm -ldl

gbdev-lockstep: $(GBDEV_LOCKSTEP)
	$(GBDEV_LOCKSTEP) --frames $(GBDEV_FRAMES) $(GBDEV_ROMS)

$(GBCMP): $(GBCMP_OBJS)
	$(if $(GBORACLE_LIB),,$(error set GBORACLE_LIB to librelift_gb_oracle.a))
	$(CC) $(TARGET_FLAGS) $^ $(GBORACLE_LIB) -o $@ $(LDLIBS) -lm -ldl

gb-devcmp: $(GBCMP)
	$(GBCMP) --model $(GBCMP_MODEL) --frames $(GBCMP_FRAMES) $(GBCMP_ROMS)

$(VK_PRESENT): $(VK_DEMO_OBJS) $(TC_OBJS) $(RT_OBJS)

# The shader table compile check (relift shaders --check-compile): not part of `all`, built on request.
$(VK_CHECK): $(VK_CHECK_OBJS) $(RT_OBJS)
	$(CC) $(TARGET_FLAGS) $^ -o $@ $(LDLIBS)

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
		if [ $$rc -eq 77 ]; then echo "compile-check self-test skipped: no host Vulkan"; else exit $$rc; fi

# The FPU slow path as a filter for relift-check's differential run against ares
# (relift-check --oracle ares lift --fp-corpus --c-slow-path FILE).
$(MIPS_FPU_CASES): $(MIPS_TOOL_OBJS) $(MIPS_OBJS) $(CORE_OBJS)
	$(CC) $(TARGET_FLAGS) $^ -o $@ $(LDLIBS)

$(TESTS):
	$(CC) $(TARGET_FLAGS) $^ -o $@ $(LDLIBS)

# The crash test links only the crash handler and the fibers, the fiber
# tests the fibers and the scheduler, so both also build on Windows; so does
# the scheduler microbenchmark, which links the whole core elsewhere.
$(CRASH_TEST_OBJS) $(FIBER_TEST_OBJS): $(BUILD)/obj/%.o: %.c $(CORE_HDRS) core/tests/child.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) -mno-omit-leaf-frame-pointer $(CORE_INC) $(RUNNER_INC) $(CFLAGS) -c $< -o $@

$(CRASH_TEST): $(CRASH_TEST_OBJS) $(CRASH_OBJS)
$(FIBER_TESTS): $(FIBER_TEST_OBJS) $(SCHED_OBJS) $(CRASH_OBJS)
$(CRASH_TEST) $(FIBER_TESTS):
	$(CC) $(TARGET_FLAGS) $(sort $^) -o $@ $(LDLIBS) $(if $(WINDOWS),,-lm)

$(SCHED_BENCH_OBJS): $(BUILD)/obj/%.o: %.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_BASE) $(CORE_INC) $(CFLAGS) -c $< -o $@

$(SCHED_BENCH): $(SCHED_BENCH_OBJS) $(if $(WINDOWS),$(SCHED_OBJS),$(CORE_OBJS))
	$(CC) $(TARGET_FLAGS) $^ -o $@ $(LDLIBS)

sched-bench: $(SCHED_BENCH)
	$(abspath $(SCHED_BENCH))

test-portable: $(PORTABLE)
	$(abspath $(CRASH_TEST))
	$(abspath $(FIBER_TESTS))

TEST_RUN := $(CRASH_TEST) $(FIBER_TESTS) $(CORE_TESTS) $(ARM64_TESTS) $(SM83_TESTS) $(Z80_TESTS) $(X86_TESTS) $(X64_TESTS) $(ARM32_TESTS) $(MIPS_TESTS) $(PPC_TESTS) $(RSP_TESTS) $(SWITCH_TESTS) $(LINUX_TESTS) $(LINUX_I386_TESTS) $(LINUX_X64_TESTS) $(LINUX_PPC_TESTS) $(MACOS_TESTS) $(MACOS_X64_TESTS) $(GB_TESTS) $(GBA_TESTS) $(GBAR_TESTS) $(SMS_TESTS) $(N64_TESTS) $(N64R_TESTS) $(WIIU_TESTS) $(PS1_TESTS) $(R3000A_TESTS) $(NDS_TESTS) $(NDSR_TESTS) $(GC_TESTS) $(GCR_TESTS)

TEST_READ_ONLY_CWD := sh core/tests/read-only-cwd.sh

test: export RELIFT_VIDEO := headless
test: $(TESTS) $(CRASH_TEST) $(FIBER_TESTS)
	@for t in $(abspath $(TEST_RUN)); do \
		echo "$$t"; $(TEST_READ_ONLY_CWD) "$$t" || { rc=$$?; echo "test binary failed: $$t (exit $$rc)"; exit $$rc; }; \
	done
	$(MAKE) --no-print-directory test-core-fixtures test-core-driver-cache vk-tests vk-present compile-check-test

.PHONY: test-core-driver-cache
test-core-driver-cache: $(CORE_TESTS)
	sh core/tests/driver-cache-isolation.sh $(abspath $(CORE_TESTS))

.PHONY: test-core-fixtures
# Run the fixture consumers outside the source tree so relative paths cannot accidentally work.
test-core-fixtures: $(CORE_TESTS)
	$(TEST_READ_ONLY_CWD) "$(abspath $(CORE_TESTS))" \
		post_cmaa2_matches_intels_shader_on_three_pictures svgr_draws_every_controller_picture_like_rsvg_convert

# These fault probes exercise the real writer on Linux, using GNU linker wrapping and a test-only Win32 shim.
ifneq ($(findstring linux,$(MACHINE)),)
ifeq ($(TARGET),)
.PHONY: filesave-fault-test
FILESAVE_SHIM := tests/filesave/win32-shim
FILESAVE_PROBE_FLAGS := -std=c11 -D_POSIX_C_SOURCE=200809L -ffunction-sections -fdata-sections -Wl,--gc-sections
$(BUILD)/filesave-fault-posix: tests/filesave/posix.c core/filesave.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) \
		$(addprefix -Xlinker --wrap=,fopen fwrite fflush fclose malloc open fsync close rename syscall link unlink) $(filter %.c,$^) -o $@
$(BUILD)/filesave-fault-win32: tests/filesave/win32.c core/filesave.c $(CORE_HDRS) $(wildcard $(FILESAVE_SHIM)/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) -D_WIN32 -DRL_STATIC_RUNTIME -I$(FILESAVE_SHIM) \
		-Wl,--wrap=malloc,--wrap=fdopen,--wrap=fwrite,--wrap=fflush,--wrap=fclose $(filter %.c,$^) -o $@
FILESAVE_EINTR_WRAP := mkdir stat fopen fwrite fflush fread fclose open fsync close rename link unlink
$(BUILD)/filesave-eintr-linux: tests/filesave/eintr.c core/filesave.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) \
		$(addprefix -Xlinker --wrap=,$(FILESAVE_EINTR_WRAP) syscall) $(filter %.c,$^) -o $@
$(BUILD)/filesave-eintr-darwin: tests/filesave/eintr.c tests/filesave/darwin.c core/filesave.c $(CORE_HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(FILESAVE_PROBE_FLAGS) $(CORE_INC) $(CFLAGS) -DFILESAVE_DARWIN_SHIM \
		$(addprefix -Xlinker --wrap=,$(FILESAVE_EINTR_WRAP) fcntl) $(filter-out core/filesave.c,$(filter %.c,$^)) -o $@
filesave-fault-test: $(BUILD)/filesave-fault-posix $(BUILD)/filesave-fault-win32 $(BUILD)/filesave-eintr-linux $(BUILD)/filesave-eintr-darwin
	@set -eu; work=$$(mktemp -d "$(abspath $(BUILD))/filesave-fault.XXXXXX"); \
		trap 'rmdir "$$work"' EXIT; cd "$$work"; \
		for t in $(abspath $^); do echo "$$t"; "$$t"; done
test: filesave-fault-test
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

.PHONY: vk-regression-tests vk-device-isolation
vk-regression-tests:
	CC="$(CC)" $(PYTHON) core/tests/test_vk_capture_faults.py

# Explicit Linux integration test; requires Vulkan headers, loader and an ICD.
vk-device-isolation:
	@mkdir -p $(BUILD)
	$(CC) -std=gnu11 $(CORE_INC) -ffunction-sections -fdata-sections \
		-Wl,--gc-sections core/tests/vulkan/test_vk_devices.c -lvulkan -lpthread -o $(BUILD)/vk_device_isolation
	timeout 30 $(abspath $(BUILD))/vk_device_isolation

.PHONY: nvn-guards
nvn-guards:
	CC="$(CC)" python3 guests/switch/tests/check_nvn_memory.py
	python3 guests/switch/tests/audit_nvn_commands.py
	python3 guests/switch/tests/test_nvn_commands.py

# The forwarding layer tests on each host Vulkan device (RELIFT_VK_DEVICE set: that one only).
vk-tests: $(VK_TESTS) $(SWITCH_TESTS) vk-regression-tests nvn-guards
	sh guests/switch/tests/nvn-path-isolation.sh "$(abspath $(SWITCH_TESTS))"
	sh guests/switch/tests/nvn-path-isolation.sh "$(abspath $(VK_TESTS))"
	@if [ -n "$$RELIFT_VK_REQUIRE" ]; then sh core/tests/vk-choice.sh $(abspath $(SWITCH_TESTS)) $(abspath $(VK_TESTS)); fi
	@if [ -n "$$RELIFT_VK_DEVICE" ]; then echo "$(VK_TESTS) on $$RELIFT_VK_DEVICE"; $(TEST_READ_ONLY_CWD) "$(abspath $(VK_TESTS))"; \
	else devs=$$(RELIFT_VK_LIST_DEVICES=1 $(abspath $(VK_TESTS)) 2>/dev/null); \
		if [ -z "$$devs" ]; then $(TEST_READ_ONLY_CWD) "$(abspath $(VK_TESTS))"; \
		else printf '%s\n' "$$devs" | sort -u | while IFS= read -r d; do \
			echo "$(VK_TESTS) on $$d"; RELIFT_VK_DEVICE="$$d" $(TEST_READ_ONLY_CWD) "$(abspath $(VK_TESTS))" || exit $$?; done; fi; fi

# The synthetic Vulkan program: a window with VIDEO=sdl3 and a display,
# headless surfaces otherwise (make test always runs headless, RELIFT_VIDEO=headless).
# Exit 77 means no host Vulkan (skipped).
vk-present: $(VK_PRESENT)
	@mkdir -p $(BUILD)/vk_present-sdmc
	RELIFT_SDMC=$(abspath $(BUILD))/vk_present-sdmc $(abspath $(VK_PRESENT)); rc=$$?; \
		if [ $$rc -eq 77 ]; then echo "vk_present skipped: no host Vulkan"; else exit $$rc; fi

# Each object also depends on every header its compile read (the -MMD lists
# next to it), so a header outside a rule's *_HDRS still rebuilds it.
-include $(sort $(patsubst %.o,%.d,$(foreach v,$(filter %_OBJS,$(.VARIABLES)),$(filter %.o,$($(v))))))

.PHONY: check-hid-snapshot
check-hid-snapshot:
	$(PYTHON) guests/switch/tests/check_hid_snapshot.py
	$(PYTHON) guests/switch/tests/test_check_hid_snapshot.py

charter:
	$(PYTHON) charter/check.py

# The host libraries a program linking the runtime's archives needs (SDL3,
# MoltenVK on macOS, ...), one line, for test harnesses built outside make.
print-ldlibs:
	@echo $(LDLIBS)

gdb-test: $(SWITCH_TESTS) $(GBAR_TESTS) $(N64R_TESTS)
	CC="$(CC)" sh tools/gdb/test.sh $(BUILD)
	sh tools/gdb/stub-test.sh $(BUILD)

clean:
	rm -rf $(BUILD)