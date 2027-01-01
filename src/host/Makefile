# Host for the recompiled/interpreted Unity player. macOS for bring-up: make -C src/host -j8
# PLATFORM=ios | iossim: the iPhone app's program (tools/ios-app.sh makes the app), always with graphics.
PLATFORM ?= macos
comma := ,
OUT ?= ../../build/$(PLATFORM)
ifeq ($(PLATFORM),macos)
BASE := -DRECOMP_GUEST_BASE=0x8000000000ull
else
# iOS lays out its address space itself: the guest window goes wherever the kernel has room.
BASE := -DRECOMP_GUEST_BASE_DYNAMIC
SDK := $(if $(filter ios,$(PLATFORM)),iphoneos,iphonesimulator)
TARGET := -arch arm64 -isysroot $(shell xcrun --sdk $(SDK) --show-sdk-path) $(if $(filter ios,$(PLATFORM)),-miphoneos-version-min=17.0,-mios-simulator-version-min=17.0)
GRAPHICS := 1
DEPS := $(HOME)/mafia2-re-data/$(PLATFORM)
MVK := $(HOME)/mafia2-re-data/src/MoltenVK/MoltenVK/static/MoltenVK.xcframework/$(if $(filter ios,$(PLATFORM)),ios-arm64,ios-arm64_x86_64-simulator)/libMoltenVK.a
endif
.DEFAULT_GOAL := $(OUT)/forest-host
RT := ../../third_party/x86recomp/runtime
FLAGS := -I. -std=c++20 -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-gnu-case-range -Wno-deprecated-volatile \
         -fno-strict-aliasing -fwrapv -ffp-contract=off -fsigned-char -DRECOMP_FLAT_MEMORY $(BASE) $(TARGET) \
         -I$(RT) -include darwin_compat.h -mcpu=apple-m1
# GRAPHICS=1: Direct3D 9 through DXVK and MoltenVK, with the libraries of mafia2-ios (apple/build-deps.sh). Needs its own OUT.
GRAPHICS ?= 0
SRC := $(wildcard *.cpp) ../interp/interp.cpp
ifeq ($(GRAPHICS),1)
DEPS ?= $(HOME)/mafia2-re-data/macos
DXVK ?= $(HOME)/TheForest-data/dxvk
FLAGS += -DFOREST_GRAPHICS -I$(DEPS)/include $(addprefix -I$(DXVK)/include/native/,directx windows wsi)
B := $(DXVK)/build-$(if $(PLATFORM),$(PLATFORM),macos)
LIBS := $(B)/src/d3d9/libdxvk_d3d9_static.a $(B)/src/dxso/libdxso.a $(B)/src/dxvk/libdxvk.a $(B)/src/spirv/libspirv.a \
        $(B)/src/vulkan/libvkcommon.a $(B)/src/wsi/libwsi.a $(B)/src/util/libutil.a $(B)/subprojects/libdisplay-info/libdisplay-info.a \
        $(DEPS)/lib/libSDL2.a $(MVK) $(addprefix -framework ,Foundation Metal QuartzCore IOSurface CoreAudio AudioToolbox AVFoundation \
        GameController CoreHaptics $(if $(filter iossim,$(PLATFORM)),,MetalFX) CoreFoundation CoreGraphics CoreText CoreMotion $(if $(MVK),UIKit CoreBluetooth OpenGLES,IOKit Cocoa Carbon ForceFeedback)) -liconv
else
SRC := $(filter-out d3d9.cpp graphics.cpp ui.cpp upscale.cpp meshes.cpp,$(SRC))
endif
OBJ := $(patsubst %.cpp,$(OUT)/%.o,$(notdir $(SRC))) $(if $(filter 1,$(GRAPHICS)),$(OUT)/metalfx.o $(OUT)/metalwatch.o) $(if $(MVK),$(addprefix $(OUT)/,ios_app.o ForestTouch.o ForestContext.o controls.o))
vpath %.cpp . ../interp ../../ios/controls
# Touch controls (ios/controls), in Swift.
CONTROLS := $(addprefix ../../ios/controls/,Layout.swift Icons.swift TouchControls.swift Settings.swift)
$(OUT)/controls.o: $(CONTROLS) ../../ios/controls/ForestTouch.h
	@mkdir -p $(OUT)
	xcrun -sdk $(SDK) swiftc -O -wmo -parse-as-library -swift-version 5 -target arm64-apple-ios17.0$(if $(filter iossim,$(PLATFORM)),-simulator) \
	  -import-objc-header ../../ios/controls/ForestTouch.h -module-name ForestControls -emit-object -o $@ $(CONTROLS)
# Generated from the game by tools/recomp (never published); absent: the interpreter runs everything.
RECOMP := $(wildcard ../../build/recomp/*/*.c)
ROBJ = $(patsubst ../../build/recomp/%.c,$(RDIR)/%.o,$(RECOMP))
# TSO=1: guest loads and stores keep the x86 order on arm64. Without it Unity's render thread fails in some runs
# ("Gfx command not handled"). 0 has its own recompiled objects; give it its own OUT too.
TSO ?= 1
RDIR := ../../build/$(PLATFORM)/recomp$(if $(filter 1,$(TSO)),-tso)
FLAGS += $(if $(filter 1,$(TSO)),-DRECOMP_TSO)
RFLAGS := $(if $(filter 1,$(TSO)),-DRECOMP_TSO) -O2 -w -fexceptions -fno-strict-aliasing -fwrapv -ffp-contract=off -fsigned-char -DRECOMP_FLAT_MEMORY \
          $(BASE) $(TARGET) -DRECOMP_THREAD_POLL -I$(RT) -mcpu=apple-m1
# Which code runs, measured (forest.profdata, made from a run of a PGO=gen build with `profile` in input_now): the compiler
# keeps the busy paths together and small. The profile comes from the generated code and is as private as it.
PGO ?= $(wildcard ../../build/forest.profdata)
PGOFLAGS := $(if $(filter gen,$(PGO)),-DFOREST_PROFILE -fprofile-generate,$(if $(PGO),-fprofile-use=$(PGO) -Wno-profile-instr-unprofiled -Wno-profile-instr-out-of-date -Wno-backend-plugin))
RFLAGS += $(PGOFLAGS)
FLAGS += $(PGOFLAGS)
# Where each function lies, by the same profile (tools/order.py).
ORDER ?= $(if $(filter gen,$(PGO)),,$(wildcard ../../build/forest.order))
# The game's methods are scalar code, and that pass takes a quarter of an hour over the largest of them.
$(RDIR)/jit/%.o: RFLAGS += -fno-slp-vectorize
$(RDIR)/%.o: ../../build/recomp/%.c $(wildcard $(RT)/*.h) $(if $(filter gen,$(PGO)),,$(PGO))
	@mkdir -p $(dir $@)
	clang $(RFLAGS) -c -o $@ $<
$(OUT)/forest-host: $(OBJ) $(ROBJ) $(filter %.a,$(LIBS))
	clang++ $(TARGET) $(if $(filter gen,$(PGO)),-fprofile-generate) $(addprefix -Wl$(comma)-order_file$(comma),$(ORDER)) -o $@ $(filter-out %.a,$^) $(LIBS) $(addprefix -Wl$(comma)-U$(comma)_g_jit_,parts counts part_count) $(if $(MVK),-L$(shell xcrun --sdk $(SDK) --show-sdk-path)/usr/lib/swift -L$(shell dirname $$(xcrun -f swiftc))/../lib/swift/$(SDK) -Wl$(comma)-export_dynamic -Wl$(comma)-stack_size$(comma)0x2000000,$(foreach n,mono player,-Wl,-U,_g_recomp_table_$(n) -Wl,-U,_g_recomp_count_$(n)))
# What the launcher's app links to have the port inside (tools/launcher-app.sh).
$(OUT)/forest.rsp: $(OBJ) $(ROBJ)
	@{ for f in $^ $(filter %.a,$(LIBS)); do echo "\"$$(cd "$$(dirname $$f)" && pwd)/$$(basename $$f)\""; done; echo $(filter-out %.a,$(LIBS)) -lc++; } > $@
$(OUT)/upscale.o $(OUT)/meshes.o: FLAGS += -I$(DXVK)/include -I$(DXVK)/include/vulkan/include -I$(DXVK)/include/spirv/include -I$(DXVK)/src/d3d9 -Wno-unused-variable
$(OUT)/%.o: %.mm $(wildcard *.h)
	@mkdir -p $(OUT)
	clang++ $(FLAGS) -fobjc-arc -c -o $@ $<
$(OUT)/%.o: %.cpp $(wildcard *.h) $(wildcard *.inc) ../interp/interp.h
	@mkdir -p $(OUT)
	clang++ $(FLAGS) -c -o $@ $<
