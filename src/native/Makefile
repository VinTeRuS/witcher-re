# Native host (no Wine): the recompiled engine plus the Win32 emulation layer.
#   make                         Linux x86-64 executable (build/native/witcher-native)
#   make PLATFORM=android [ABI=arm64-v8a|x86_64]
#                                libmain.so for the APK (android/build-apk.sh), against the libraries from
#                                android/build-deps.sh
PLATFORM ?= linux
# Generated at the exe's own base: third_party/recompkit/recomp/recomp.py --functions all --split 400 --out build/recomp/all
RECOMP_DIR ?= ../../build/recomp/all
RUNTIME := ../../third_party/recompkit/runtime
DXVK ?= $(HOME)/witcher-re-data/deps/dxvk
# Guest memory: a 4 GiB window at 64 GiB (guest.h kGuestBase), clear of the low 4 GiB that Android's Java heap and
# Qualcomm's GPU driver use.
NANTRIP ?= 0
COMMON_FLAGS := $(if $(filter 1,$(NANTRIP)),-DRECOMP_NAN_TRIP) -DRECOMP_FLAT_MEMORY -DRECOMP_GUEST_BASE=0x1000000000ull -fsigned-char -I$(RUNTIME)
# Generated code: flat memory turns G() into plain pointers. -O1 on the desktop keeps rebuilds quick; Android gets
# -O2 (clang: barely slower to build).
RECOMP_OPT ?= -O1
RECOMP_CFLAGS = -std=c11 $(RECOMP_OPT) $(RECOMP_EXTRA) -g0 -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks -w $(COMMON_FLAGS) \
                $(TARGET_FLAGS)
CXXFLAGS = -std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter $(COMMON_FLAGS) $(TARGET_FLAGS) \
           -I$(DXVK)/include/native/directx -I$(DXVK)/include/native/windows -I$(DXVK)/include/native/wsi \
           $(DEP_INCLUDES)

ifeq ($(PLATFORM),android)
ABI ?= arm64-v8a
NDK ?= $(HOME)/Android/Sdk/ndk/28.2.13676358
DEPS ?= $(HOME)/witcher-re-data/android-deps/$(ABI)
TRIPLE := $(if $(filter x86_64,$(ABI)),x86_64,aarch64)-linux-android26
TOOLCHAIN := $(NDK)/toolchains/llvm/prebuilt/linux-x86_64/bin
CXX := $(TOOLCHAIN)/$(TRIPLE)-clang++
CC := $(TOOLCHAIN)/$(TRIPLE)-clang
OUT ?= ../../build/android/$(ABI)
# arm64: ARMv8.2 + RCpc (Cortex-A55/A76/X1 and newer, i.e. phones from 2019 on): LDAPR for the TSO acquire loads,
# inline LSE atomics. ARM_ARCH=armv8-a builds for older cores (Cortex-A53/A73), with outline atomics.
ARM_ARCH ?= armv8.2-a+rcpc
# Real ELF TLS (the NDK's default below API 29 is a __emutls_get_address call per access); the app needs API 29
# anyway. Not initial-exec: System.loadLibrary has no static TLS for it.
TARGET_FLAGS := -fPIC -fno-emulated-tls $(if $(filter arm64-v8a,$(ABI)),-march=$(ARM_ARCH) -mtune=cortex-a76 \
                $(if $(filter armv8-a,$(ARM_ARCH)),-moutline-atomics))
RECOMP_OPT := -O2
# arm64 is weakly ordered: guest memory accesses get x86-like ordering (runtime.h RECOMP_TSO); tso=0 to measure.
TSO ?= 1
RECOMP_EXTRA := $(if $(filter 1,$(TSO)),-DRECOMP_TSO)
# The exe's code does not test the alignment of its accesses: main.cpp emulates the unaligned ones (SIGBUS), functions
# where they are common are listed in tools/recomp/game.py. The DLLs (codecs, packed data) keep the test.
TSO_FAULT ?= 1
DEP_INCLUDES := -I$(DEPS)/include
LDFLAGS := -shared -fno-emulated-tls -Wl,-Bsymbolic -static-libstdc++ -Wl,--no-undefined -L$(DEPS)/lib -ldxvk_d3d9 -lSDL2 -llog -landroid
# Adreno: Turnip and libadrenotools from android/build-turnip.sh (arm64 only; built without them otherwise).
TURNIP ?= $(HOME)/witcher-re-data/android-turnip
ifneq ($(and $(filter arm64-v8a,$(ABI)),$(wildcard $(TURNIP)/lib/libadrenotools.a)),)
DEP_INCLUDES += -I$(TURNIP)/include -DWITCHERRE_ADRENOTOOLS
LDFLAGS += -L$(TURNIP)/lib -ladrenotools -llinkernsbypass -ldl \
           -Wl,--defsym=android_get_device_api_level=witcherre_device_api_level
# The driver probe program (turnip_probe.cpp): API 29 like libadrenotools, plain ARMv8.0 so one build runs on all.
EXTRA = $(OUT)/libturnipprobe.so  # = : PGO= changes OUT below
endif
BINARY := libmain.so
else
CXX ?= g++
CC ?= gcc
OUT ?= ../../build/native
# DXVK native (D3D9 on Vulkan) for the desktop build.
DXVK_LIB ?= $(DXVK)/build-native/src/d3d9
TARGET_FLAGS :=
DEP_INCLUDES :=
LDFLAGS := -pthread -rdynamic -L$(DXVK_LIB) -Wl,-rpath,$(DXVK_LIB) -ldxvk_d3d9 -lSDL2
BINARY := witcher-native
endif

# d3dx_queue.inc's wrappers around ID3DXEffect (generated list).
LDFLAGS += $(shell cat d3dx_queue.wraps)

# Profile-guided optimisation (clang front-end counters; training run: tools/pgo_train.sh): PGO=gen builds an instrumented libmain that writes files/witcher.profraw every
# 60 s while playing (d3d9.cpp); merge with llvm-profdata into PGO_DATA and build again with PGO=use.
PGO ?=
PGO_DATA ?= ../../build/pgo/witcher.profdata
ifeq ($(PGO),gen)
RECOMP_EXTRA += -fprofile-instr-generate
CXXFLAGS += -fprofile-instr-generate -DWITCHERRE_PGO_GEN
LDFLAGS += -fprofile-instr-generate
OUT := $(OUT)-pgogen
endif
ifeq ($(PGO),use)
# One section per function: lld then orders them by the call graph profile that clang records from PGO_DATA.
RECOMP_EXTRA += -ffunction-sections
CXXFLAGS += -ffunction-sections
# Code the training never ran (fights, other levels) is not made smaller at the cost of its speed.
PGO_KEEP_SPEED := $(if $(filter android,$(PLATFORM)),-mllvm -pgso=false)
RECOMP_EXTRA += -fprofile-instr-use=$(abspath $(PGO_DATA)) -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date $(PGO_KEEP_SPEED)
CXXFLAGS += -fprofile-instr-use=$(abspath $(PGO_DATA)) -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date $(PGO_KEEP_SPEED)
# Cold blocks of a function go to .text.split.*: 30-45 % less code in the hot part of the big recompiled functions.
ifneq ($(filter arm64-v8a,$(ABI)),)
RECOMP_EXTRA += -fsplit-machine-functions
CXXFLAGS += -fsplit-machine-functions
endif
# The code a gameplay frame runs, laid out together: tools/symbol_order.py. Outside the repository like PGO_DATA.
ORDER ?= $(HOME)/witcher-re-data/android.order
ifneq ($(and $(filter android,$(PLATFORM)),$(wildcard $(ORDER))),)
LDFLAGS += -Wl,--symbol-ordering-file=$(ORDER) -Wl,--no-warn-symbol-ordering
endif
OUT := $(OUT)-pgo
endif

# After the PGO block: a target-specific variable takes OUT as it is here, and PGO=use renames it.
ifeq ($(PLATFORM),android)
$(OUT)/gen/%.o: RECOMP_EXTRA += $(if $(filter 1,$(TSO_FAULT)),-DRECOMP_TSO_FAULT)
endif

SRCS := main.cpp memory.cpp loader.cpp imports.cpp runtime.cpp thread.cpp kernel32.cpp msvcrt.cpp user32.cpp \
        advapi32.cpp misc.cpp d3d9.cpp input.cpp dinput.cpp gamepad.cpp config.cpp watchdog.cpp vulkan_driver.cpp \
        perf_hint.cpp eh.cpp stubs.cpp dsound.cpp profiler.cpp winext.cpp witcher_imports.cpp crt80.cpp win32_extra.cpp debug.cpp scene.cpp anim.cpp strcmp.cpp scene_gate.cpp guinav.cpp
EXTRA_IMAGES := d3dx9_35 msvcp80 commonlibs mss32 binkw32 mssmp3 mssogg mssdsp
GEN := $(wildcard $(RECOMP_DIR)/*.c)
GENX := $(foreach i,$(EXTRA_IMAGES),$(wildcard ../../build/recomp/$(i)/*.c))
OBJS = $(SRCS:%.cpp=$(OUT)/%.o) $(GEN:$(RECOMP_DIR)/%.c=$(OUT)/gen/%.o) $(patsubst ../../build/recomp/%.c,$(OUT)/genx/%.o,$(GENX))

all: $(OUT)/$(BINARY) $(EXTRA)

$(OUT)/libturnipprobe.so: turnip_probe.cpp turnip_load.h
	@mkdir -p $(dir $@)
	$(TOOLCHAIN)/aarch64-linux-android29-clang++ -std=c++17 -O2 -fPIE -pie -march=armv8-a -moutline-atomics -static-libstdc++ \
		-I$(TURNIP)/include -o $@ $< -L$(TURNIP)/lib -ladrenotools -llinkernsbypass -ldl -llog

# --wrap: scene.cpp, anim.cpp, input.cpp and user32.cpp replace these guest functions.
$(OUT)/$(BINARY): $(OBJS)
	$(CXX) -o $@ $^ $(LDFLAGS) -Wl,--wrap=f_0070e730,--wrap=f_00a8b1e0,--wrap=f_101f1875,--wrap=f_007f1f20,--wrap=f_004484f0,--wrap=f_0041f120,--wrap=f_0044e0d0,--wrap=f_0054d8d0

$(OUT)/%.o: %.cpp guest.h cores.h dxt.h dxt_astc.h dxt_mips.h parallel.h win.h crt.h crt80_pure.h crt_text.h turnip_load.h $(RUNTIME)/runtime.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(OUT)/main.o: ui_fonts.h
$(OUT)/kernel32.o: ui_hud.h

$(OUT)/d3d9.o: d3d9_gen.inc d3d9_queue.inc d3dx_queue.inc d3dx_queue_wraps.inc

$(OUT)/gen/%.o: $(RECOMP_DIR)/%.c $(RUNTIME)/runtime.h $(RUNTIME)/runtime_fp.h $(RUNTIME)/runtime_simd.h
	@mkdir -p $(dir $@)
	$(CC) $(RECOMP_CFLAGS) -c -o $@ $<

$(OUT)/genx/%.o: ../../build/recomp/%.c $(RUNTIME)/runtime.h $(RUNTIME)/runtime_fp.h $(RUNTIME)/runtime_simd.h
	@mkdir -p $(dir $@)
	$(CC) $(RECOMP_CFLAGS) -c -o $@ $<

clean:
	rm -rf $(OUT)

.PHONY: all clean
