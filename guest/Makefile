# Guest Module Builder
# SPDX-License-Identifier: Zlib

HERE := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
ROOT := $(abspath $(HERE)/..)

VER     ?= $(VERSION)
SIMD    ?= 0
THREADS ?= 0
AOT     ?= 0

WASI_SDK ?=
CLANG    ?= $(WASI_SDK)/bin/clang
CLANGXX  ?= $(WASI_SDK)/bin/clang++
ifeq ($(origin NM),environment)
ifneq ($(strip $(WASI_SDK)),)
NM       := $(WASI_SDK)/bin/llvm-nm
endif
endif
NM       ?= $(WASI_SDK)/bin/llvm-nm
SYSROOT  ?= $(WASI_SDK)/share/wasi-sysroot
WAMRC    ?=

AOT_TARGET ?= aarch64
AOT_CPU    ?= cortex-a57
MAX_MEMORY ?= 134217728

ifneq ($(MAKECMDGOALS),clean)

ifeq ($(wildcard $(SDK_ARCHIVE)),)
$(error SDK_ARCHIVE missing or not found: pass SDK_ARCHIVE=/path/to/fmodstudioapi*html5.zip)
endif

ifeq ($(strip $(VER)),)
ifneq ($(findstring 204,$(notdir $(SDK_ARCHIVE))),)
VER := 204
else ifneq ($(findstring 203,$(notdir $(SDK_ARCHIVE))),)
VER := 203
else ifneq ($(findstring 202,$(notdir $(SDK_ARCHIVE))),)
VER := 202
else ifneq ($(findstring 110,$(notdir $(SDK_ARCHIVE))),)
VER := 110
else
$(error Cannot infer VER from '$(notdir $(SDK_ARCHIVE))'; set VER=110|202|203|204)
endif
endif

ifeq ($(filter 110 202 203 204,$(VER)),)
$(error Invalid VER='$(VER)' (expected 110, 202, 203, or 204))
endif
ifeq ($(THREADS),1)
ifeq ($(filter 203 204,$(VER)),)
$(error THREADS=1 is only supported for VER=203 or 204)
endif
endif

ifeq ($(wildcard $(CLANG)),)
$(error CLANG not found at '$(CLANG)'; pass WASI_SDK=/path/to/wasi-sdk)
endif
ifeq ($(wildcard $(NM)),)
$(error NM not found at '$(NM)'; pass WASI_SDK=/path/to/wasi-sdk)
endif
ifeq ($(wildcard $(SYSROOT)),)
$(error SYSROOT not found at '$(SYSROOT)'; pass WASI_SDK=/path/to/wasi-sdk)
endif
ifeq ($(AOT),1)
ifeq ($(wildcard $(WAMRC)),)
$(error WAMRC not found at '$(WAMRC)'; pass WAMRC=/path/to/wamrc)
endif
endif

endif # !clean

SUFFIX := $(if $(filter 1,$(SIMD)),s)$(if $(filter 1,$(THREADS)),t)
FLAVOR ?= $(VER)$(SUFFIX)
MODULE ?= fmod$(FLAVOR)
OUT    ?= $(HERE)/build
OBJDIR ?= $(OUT)/$(FLAVOR)
SDKDIR := $(OBJDIR)/sdk-root

ifeq ($(THREADS),1)
TARGET       ?= wasm32-wasip1-threads
THREAD_FLAGS := -pthread -DFAUXMOD_GUEST_THREADS=1
THREAD_LD    := -pthread -Wl,--shared-memory -Wl,--export=wasi_thread_start
else
TARGET       ?= wasm32-wasip1
THREAD_FLAGS :=
THREAD_LD    :=
endif

ifeq ($(SIMD),1)
OPT        ?= -O3
SIMD_FLAGS := -msimd128
else
OPT        ?= -O2
SIMD_FLAGS :=
endif

COMMON_FLAGS := --target=$(TARGET) --sysroot=$(SYSROOT) $(OPT) $(SIMD_FLAGS) \
                -ffunction-sections -fdata-sections -fno-strict-aliasing $(THREAD_FLAGS)
CFLAGS       := $(COMMON_FLAGS) -std=c23
CXXFLAGS     := $(COMMON_FLAGS) -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics
LDFLAGS  := -mexec-model=reactor -Wl,--gc-sections \
            -Wl,--initial-memory=$(MAX_MEMORY) -Wl,--max-memory=$(MAX_MEMORY) $(THREAD_LD)
LDLIBS   ?= -lc++abi -lc++ -lc

WAMRC_OPT_FLAGS ?= --enable-pow2-bounds-mask \
                   --mllvm=-vectorize-scev-check-threshold=128 \
                   --mllvm=-runtime-memory-check-threshold=64
WAMRC_FLAGS := --target=$(AOT_TARGET) --cpu=$(AOT_CPU) --size-level=0 \
               --bounds-checks=1 --stack-bounds-checks=1 \
               $(WAMRC_OPT_FLAGS) \
               $(if $(filter-out 1,$(SIMD)),--disable-simd) \
               $(if $(filter 1,$(THREADS)),--enable-multi-thread)

SDK_STAMP := $(SDKDIR)/.extracted
SDK_DEF   := -DFAUXMOD_GUEST_SDK$(VER)=1

ifeq ($(VER),110)
SDK_INC    := -I$(SDKDIR)/api/lowlevel/inc -I$(SDKDIR)/api/studio/inc
VENDOR_BC  := $(SDKDIR)/api/studio/lib/bitcode/fmodstudio.bc
else ifeq ($(VER),202)
SDK_INC    := -I$(SDKDIR)/api/core/inc -I$(SDKDIR)/api/studio/inc
VENDOR_BC  := $(SDKDIR)/api/studio/lib/fastcomp/bitcode/fmodstudio.bc
else ifeq ($(VER),203)
SDK_INC    := -I$(SDKDIR)/api/core/inc -I$(SDKDIR)/api/studio/inc
P          := $(if $(filter 1,$(THREADS)),P)
VENDOR_LIB := $(SDKDIR)/api/core/lib/w32/fmod$(P)_wasm.a \
              $(SDKDIR)/api/studio/lib/w32/fmodstudio$(P)_wasm.a
else ifeq ($(VER),204)
SDK_INC    := -I$(SDKDIR)/api/core/inc -I$(SDKDIR)/api/studio/inc
SUB        := $(if $(filter 1,$(THREADS)),pthreads/c_cpp/fmodNP,single_threaded/c_cpp/fmodN)
SUB_S      := $(if $(filter 1,$(THREADS)),pthreads/c_cpp/fmodstudioNP,single_threaded/c_cpp/fmodstudioN)
VENDOR_LIB := $(SDKDIR)/api/core/lib/node/$(SUB).a \
              $(SDKDIR)/api/studio/lib/node/$(SUB_S).a
endif

VENDOR_IN := $(if $(VENDOR_BC),$(OBJDIR)/fmodstudio.o,$(VENDOR_LIB))
SHIM_OBJS := $(OBJDIR)/fauxmod_guest_shim.o \
             $(OBJDIR)/fauxmod_guest_driver.o \
             $(OBJDIR)/fauxmod_guest_wire.o

OVERRIDE_OBJS :=
ifeq ($(SIMD),1)
ifneq ($(filter 203 204,$(VER)),)
OVERRIDE_OBJS += $(OBJDIR)/override_vorbis_mdct.o
endif
endif
ifneq ($(strip $(OVERRIDE_OBJS)),)
OVERRIDE_LD := -Wl,--allow-multiple-definition
else
OVERRIDE_LD :=
endif
OVERRIDE_STAMP := $(OBJDIR)/.overrides

EXPORTS  := $(OUT)/$(MODULE).faux.exports
WASM_OUT := $(OUT)/$(MODULE).faux.wasm
AOT_OUT  := $(OUT)/$(MODULE).faux.aot

.PHONY: all wasm aot shims clean FORCE

all: $(WASM_OUT) $(if $(filter 1,$(AOT)),$(AOT_OUT))
wasm: $(WASM_OUT)
aot: $(WASM_OUT) $(AOT_OUT)
shims: $(SHIM_OBJS) $(OVERRIDE_OBJS)

$(OUT) $(OBJDIR):
	@mkdir -p $@

$(SDK_STAMP): $(SDK_ARCHIVE) | $(OBJDIR)
	@rm -rf $(OBJDIR)/sdk-tmp $(SDKDIR) && mkdir -p $(OBJDIR)/sdk-tmp
	@cmake -E chdir $(OBJDIR)/sdk-tmp cmake -E tar xzf $(abspath $(SDK_ARCHIVE)) -- \
		"*/api/*/inc/*" "*/api/*/lib/*" "api/*/inc/*" "api/*/lib/*" 2>/dev/null || true
	@sub=$$(find $(OBJDIR)/sdk-tmp -mindepth 1 -maxdepth 2 -type d -name api -printf '%h\n' | head -n 1); \
	test -n "$$sub" || { echo "error: no api/ directory in $(SDK_ARCHIVE)" >&2; exit 1; }; \
	mv "$$sub" $(SDKDIR) && rm -rf $(OBJDIR)/sdk-tmp && touch $@

ifneq ($(VENDOR_BC),)
$(OBJDIR)/fmodstudio.o: $(SDK_STAMP) | $(OBJDIR)
	$(CLANG) $(COMMON_FLAGS) -c $(VENDOR_BC) -o $@
else
$(VENDOR_LIB): $(SDK_STAMP)
endif

$(OBJDIR)/fauxmod_guest_shim.o: $(HERE)/fauxmod_guest_shim.c $(ROOT)/include/fauxmod_wire.h | $(OBJDIR)
	$(CLANG) $(CFLAGS) $(SDK_DEF) -c $< -o $@

$(OBJDIR)/fauxmod_guest_driver.o: $(HERE)/fauxmod_guest_driver.cpp $(ROOT)/include/fauxmod_wire.h $(SDK_STAMP) | $(OBJDIR)
	$(CLANGXX) $(CXXFLAGS) $(SDK_INC) $(SDK_DEF) -c $< -o $@

$(OBJDIR)/fauxmod_guest_wire.o: $(HERE)/fauxmod_guest_wire.cpp $(ROOT)/include/fauxmod_wire.h $(ROOT)/include/fauxmod_wire_sig.hpp $(ROOT)/include/fauxmod_wire_ops.def $(SDK_STAMP) | $(OBJDIR)
	$(CLANGXX) $(CXXFLAGS) $(SDK_INC) $(SDK_DEF) -c $< -o $@

$(OBJDIR)/override_%.o: $(HERE)/override/%.c | $(OBJDIR)
	$(CLANG) $(CFLAGS) $(SDK_DEF) -c $< -o $@

$(OBJDIR)/override_%.o: $(HERE)/override/%.cpp | $(OBJDIR)
	$(CLANGXX) $(CXXFLAGS) $(SDK_DEF) -c $< -o $@

$(OVERRIDE_STAMP): FORCE | $(OBJDIR)
	@printf '%s\n' '$(OVERRIDE_OBJS)' > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@rm -f $@.tmp

$(EXPORTS): $(OBJDIR)/fauxmod_guest_wire.o | $(OUT)
	@{ $(NM) -g --defined-only $< | awk '$$NF ~ /^faux_wire_/ { print $$NF }'; \
	   printf 'malloc\nfree\n'; } | sort -u > $@

$(WASM_OUT): $(OVERRIDE_OBJS) $(OVERRIDE_STAMP) $(VENDOR_IN) $(SHIM_OBJS) $(EXPORTS) | $(OUT)
	$(CLANG) $(COMMON_FLAGS) $(LDFLAGS) $(OVERRIDE_LD) \
		$$(awk '{ printf "-Wl,--export=%s ", $$1 }' $(EXPORTS)) \
		$(OVERRIDE_OBJS) $(VENDOR_IN) $(SHIM_OBJS) $(LDLIBS) -o $@

$(AOT_OUT): $(WASM_OUT)
	$(WAMRC) $(WAMRC_FLAGS) -o $@ $<

clean:
	rm -rf $(OUT)
