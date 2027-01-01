# =============================================================================
# GOOB Chess Engine – Multi-ISA Makefile
# =============================================================================
# Produces one binary per x86-64 ISA tier, named:
#
#   Linux  : bin/linux/GOOB-4-BETA-universal     (Autodetects AVX-512/AVX2/BMI2)
#            bin/linux/GOOB-4-BETA-x86-64
#            bin/linux/GOOB-4-BETA-x86-64-v2
#            bin/linux/GOOB-4-BETA-x86-64-v3     (BMI2/PEXT)
#            bin/linux/GOOB-4-BETA-x86-64-v4     (AVX-512)
#            bin/linux/GOOB-4-BETA-native         (host-tuned, local dev)
#
#   Windows: bin/windows/GOOB-4-BETA-universal.exe
#            bin/windows/GOOB-4-BETA-x86-64.exe
#            bin/windows/GOOB-4-BETA-x86-64-v2.exe
#            bin/windows/GOOB-4-BETA-x86-64-v3.exe
#            bin/windows/GOOB-4-BETA-x86-64-v4.exe
#            bin/windows/GOOB-4-BETA-native.exe
#
#   macOS  : bin/mac/GOOB-4-BETA-apple-silicon   (Apple Silicon arm64, M1-M5+)
#            bin/mac/GOOB-4-BETA-native          (host-tuned, e.g. M5)
#
# ISA tier summary
# -----------------------------------------------------------------------------
#  universal    : Single binary containing AVX-512, AVX2, BMI2, SSE4.2, and
#                 baseline code paths; autodetects host CPU hardware at runtime
#                 (Stockfish style).
#  x86-64       : baseline SSE2 – widest compatibility, magic slider fallback.
#  x86-64-v2    : + SSE4.2 / POPCNT.
#  x86-64-v3    : + AVX2 / BMI2.  attacks.c switches to PEXT.
#  x86-64-v4    : + AVX-512 (BW, F, VL, DQ).
#  apple-silicon: Apple Silicon arm64 (-arch arm64 -mcpu=apple-m1), runs on all
#                 M-series Macs (M1-M5+) with hardware popcount & auto-vectorized NEON.
#  native       : tuned to the host CPU (-mcpu=native on Apple Silicon,
#                 -march=native on x86-64); for local benchmarking.
#  tune         : native build with the search constants of tune.h exposed as UCI
#                 options, for SPSA tuning (bin/<os>/GOOB-4-BETA-native-tune).
#
# Key design decisions
# -----------------------------------------------------------------------------
#  * Each OS + tier gets its own obj subdirectory (obj/<target>/<arch>/) so
#    parallel and multi-OS builds never clobber each other (obj/linux/x86-64,
#    obj/windows/x86-64, obj/mac/apple-silicon, …).
#  * USE_PEXT is passed for x86 tiers only (not apple-silicon, not native on an
#    ARM64 host).  attacks.c gates actual PEXT use on __BMI2__ which is only
#    set when -march implies BMI2 (v3 / native); x86-64 / v2 and ARM64 use
#    classic magics.
#  * macOS: Apple Silicon hosts get apple-silicon + native; Intel Macs get the
#    full x86 tier list (default: universal) plus an apple-silicon cross-build.
#    `-arch arm64` is only passed when $(CC) is clang (GCC rejects it).
#  * On Linux/macOS we link with -pthread (tinycthread wraps pthreads).
#    On Windows we link without -pthread (tinycthread uses Win32 API directly),
#    with -static (no missing DLL dependencies), and with a 16MB stack.
#  * tbprobe.c detects _WIN32 at compile time for its own platform paths.
# =============================================================================

# ---------------------------------------------------------------------------
# Target platform detection
# ---------------------------------------------------------------------------
UNAME_S := $(shell uname -s 2>/dev/null)
UNAME_M := $(shell uname -m 2>/dev/null)

TARGET ?=
ifeq ($(TARGET),)
    ifneq ($(findstring mingw,$(CC)),)
        TARGET := windows
    else ifeq ($(OS),Windows_NT)
        TARGET := windows
    else ifeq ($(UNAME_S),Darwin)
        TARGET := mac
    else
        TARGET := linux
    endif
else ifeq ($(TARGET),macos)
    TARGET := mac
else ifeq ($(TARGET),darwin)
    TARGET := mac
endif

# ---------------------------------------------------------------------------
# Host shell detection (Windows cmd.exe vs POSIX shell: Linux, MSYS2, Git-Bash)
# ---------------------------------------------------------------------------
IS_CMD := 0
ifeq ($(OS),Windows_NT)
    ifeq ($(findstring sh,$(SHELL)),)
        IS_CMD := 1
    endif
endif

ifeq ($(IS_CMD),1)
    MKDIR_CMD = if not exist $(subst /,\,$(1)) mkdir $(subst /,\,$(1))
    RMDIR_CMD = if exist $(subst /,\,$(1)) rmdir /s /q $(subst /,\,$(1))
    RM_CMD    = if exist $(subst /,\,$(1)) del /q /f $(subst /,\,$(1))
else
    MKDIR_CMD = mkdir -p $(1)
    RMDIR_CMD = rm -rf $(1)
    RM_CMD    = rm -f $(1)
endif

# ---------------------------------------------------------------------------
# Platform-specific toolchain and flags
# ---------------------------------------------------------------------------
ifeq ($(TARGET),windows)
    ifeq ($(origin CC),default)
        ifeq ($(OS),Windows_NT)
            CC := gcc
        else
            CC := x86_64-w64-mingw32-gcc
        endif
    endif
    EXE            := .exe
    THREAD_FLAGS   :=
    PLATFORM_FLAGS := -DPLATFORM_WINDOWS
    OUTDIR         := bin/windows
    LTO_FLAG       := -flto=auto
    LDFLAGS        := -lm $(LTO_FLAG) -static -Wl,--stack,16777216
else ifeq ($(TARGET),mac)
    ifeq ($(origin CC),default)
        CC := cc
    endif
    EXE            :=
    THREAD_FLAGS   := -pthread
    PLATFORM_FLAGS := -DPLATFORM_MAC
    OUTDIR         := bin/mac
    LTO_FLAG       := -flto
    LDFLAGS        := -lm $(LTO_FLAG)
else
    ifeq ($(origin CC),default)
        CC := cc
    endif
    EXE            :=
    THREAD_FLAGS   := -pthread
    PLATFORM_FLAGS := -DPLATFORM_LINUX
    OUTDIR         := bin/linux
    LTO_FLAG       := -flto=auto
    STATIC         ?= 0
    ifeq ($(STATIC),1)
        LDFLAGS    := -lm $(LTO_FLAG) -static
    else
        LDFLAGS    := -lm $(LTO_FLAG)
    endif
endif

# ARM64 host (Apple Silicon, aarch64 Linux): no x86 tiers on macOS and no
# -DUSE_PEXT for the native tier.
ifneq ($(filter arm64 aarch64,$(UNAME_M)),)
    HOST_ARM64 := 1
else
    HOST_ARM64 := 0
endif

# Apple's -arch flag is only understood by clang (Apple clang reports itself as
# "Apple clang", including when invoked as cc or gcc).
CC_IS_CLANG := $(if $(findstring clang,$(shell $(CC) --version 2>/dev/null)),1,0)

# ---------------------------------------------------------------------------
# Source / name settings
# ---------------------------------------------------------------------------
NAME        := GOOB-4-BETA
SRCS        := $(wildcard *.c)
EVALFILE          ?= weights/quantised.bin
NNUE_MIRROR       ?= 1
NNUE_KING_BUCKETS ?= 4
NNUE_HIDDEN_SIZE  ?= 1024
NNUE_PAIRWISE     ?= 0
# Threat inputs (board.h): off, as in the production net. Threat nets need
# NNUE_THREATS=7: stronger on an Apple M5, weaker on an x86 laptop (2027-01-01).
NNUE_THREATS      ?= 0
NNUE_THR_WIDTH    ?= 512

# ---------------------------------------------------------------------------
# Common compiler flags (ISA-neutral)
# ---------------------------------------------------------------------------
BASE_CFLAGS := -O3 $(LTO_FLAG) $(THREAD_FLAGS) -MMD -MP $(PLATFORM_FLAGS) -DEVALFILE=\"$(EVALFILE)\" -DNNUE_MIRROR=$(NNUE_MIRROR) -DNNUE_KING_BUCKETS=$(NNUE_KING_BUCKETS) -DNNUE_HIDDEN_SIZE=$(NNUE_HIDDEN_SIZE) -DNNUE_PAIRWISE=$(NNUE_PAIRWISE) -DNNUE_THREATS=$(NNUE_THREATS) -DNNUE_THR_WIDTH=$(NNUE_THR_WIDTH)

# Trace search heuristic tracking
TRACE ?= 0
ifeq ($(TRACE),1)
    BASE_CFLAGS += -DTRACE
    OBJ_SUFFIX := -trace
    BIN_SUFFIX := -trace
else
    OBJ_SUFFIX :=
    BIN_SUFFIX :=
endif

# Tunable search parameters exposed as UCI options (tune.h, tools/spsa)
TUNE ?= 0
ifeq ($(TUNE),1)
    BASE_CFLAGS += -DTUNE
    OBJ_SUFFIX := $(OBJ_SUFFIX)-tune
    BIN_SUFFIX := $(BIN_SUFFIX)-tune
endif

# ---------------------------------------------------------------------------
# Per-ISA march / mcpu flags
# ---------------------------------------------------------------------------
# -DUSE_PEXT  – x86 tiers only.  Tells attacks.c to include <immintrin.h> and
#               define the PEXT path; the inner #ifdef __BMI2__ guard makes it
#               a no-op on x86 CPUs without BMI2 (x86-64 / v2).
PEXT_FLAG := -DUSE_PEXT

MARCH_universal     := -march=x86-64 -DUNIVERSAL_BUILD $(PEXT_FLAG)
MARCH_x86-64        := -march=x86-64 $(PEXT_FLAG)
MARCH_x86-64-v2     := -march=x86-64-v2 $(PEXT_FLAG)
MARCH_x86-64-v3     := -march=x86-64-v3 $(PEXT_FLAG)
MARCH_x86-64-v4     := -march=x86-64-v4 $(PEXT_FLAG)
ifeq ($(CC_IS_CLANG),1)
    MARCH_apple-silicon := -arch arm64 -mcpu=apple-m1
else
    MARCH_apple-silicon := -mcpu=apple-m1
endif
ifeq ($(HOST_ARM64),1)
    ifeq ($(TARGET),mac)
        MARCH_native := -mcpu=native
    else
        MARCH_native := -march=native
    endif
else
    MARCH_native := -march=native $(PEXT_FLAG)
endif

# ---------------------------------------------------------------------------
# Build rule generator macro
# ---------------------------------------------------------------------------
# For each ISA tier we synthesise:
#   * A dedicated obj directory   obj/<target>/<arch>/ (or ...-trace/)
#   * A pattern rule              obj/<target>/<arch>/%.o : %.c
#   * A link rule                 $(OUTDIR)/NAME-<arch>[.exe]
#   * A phony shorthand           make universal  make x86-64-v3  (etc.)
#
# Invoked as: $(call ISA_RULES,<arch>)
# ---------------------------------------------------------------------------
OBJDIR := obj/$(TARGET)

define ISA_RULES
OBJS_$(1)   := $$(patsubst %.c, $(OBJDIR)/$(1)$(OBJ_SUFFIX)/%.o, $(SRCS))
BIN_$(1)    := $(OUTDIR)/$(NAME)-$(1)$(BIN_SUFFIX)$(EXE)
CFLAGS_$(1) := $(BASE_CFLAGS) $$(MARCH_$(1))

ALL_BINS += $$(BIN_$(1))

$$(BIN_$(1)): $$(OBJS_$(1)) | $(OUTDIR)
	$(CC) $$(CFLAGS_$(1)) $$(OBJS_$(1)) -o $$@ $(LDFLAGS)
	@echo "  LD  $$@"
ifeq ($(TRACE),1)
	@cp -f $$@ $(OUTDIR)/$(NAME)-$(1)$(EXE) 2>/dev/null || true
endif

$(OBJDIR)/$(1)$(OBJ_SUFFIX)/%.o: %.c | $(OBJDIR)/$(1)$(OBJ_SUFFIX)
	$(CC) $$(CFLAGS_$(1)) -c $$< -o $$@

$(OBJDIR)/$(1)$(OBJ_SUFFIX):
	@$$(call MKDIR_CMD,$(OBJDIR)/$(1)$(OBJ_SUFFIX))

.PHONY: $(1)
$(1): $$(BIN_$(1))

endef

# Expand rules for every architecture tier
X86_ARCHS := universal x86-64 x86-64-v2 x86-64-v3 x86-64-v4 native
ifeq ($(TARGET),mac)
    ifeq ($(HOST_ARM64),1)
        ARCHS       := apple-silicon native
        MAC_DEFAULT := apple-silicon
    else
        # Intel Mac: full x86 tier list, plus an arm64 cross-build (clang only)
        ARCHS       := $(X86_ARCHS) apple-silicon
        MAC_DEFAULT := universal
    endif
else
    ARCHS := $(X86_ARCHS)
endif
$(foreach arch,$(ARCHS),$(eval $(call ISA_RULES,$(arch))))

.PHONY: trace
trace:
	$(MAKE) TRACE=1 native

.PHONY: tune
tune:
	$(MAKE) TUNE=1 native

.PHONY: datagen
datagen: native
	$(CC) $(CFLAGS_native) -I. ../tools/datagen.c $(filter-out $(OBJDIR)/native/main.o, $(OBJS_native)) -o ../tools/datagen $(LDFLAGS)
	@echo "  LD  ../tools/datagen"

# ---------------------------------------------------------------------------
# Default target – build universal (x86-64) or apple-silicon (macOS)
# ---------------------------------------------------------------------------
.PHONY: all universal-default
ifeq ($(TARGET),mac)
    .DEFAULT_GOAL := $(MAC_DEFAULT)
else
    .DEFAULT_GOAL := universal
endif
all: $(ALL_BINS)

# ---------------------------------------------------------------------------
# OS explicit targets
# ---------------------------------------------------------------------------
.PHONY: windows win linux mac macos
windows win:
	$(MAKE) TARGET=windows universal

linux:
	$(MAKE) TARGET=linux universal

mac macos:
	$(MAKE) TARGET=mac

ifneq ($(TARGET),mac)
.PHONY: apple-silicon
apple-silicon:
	$(MAKE) TARGET=mac apple-silicon
endif

# ---------------------------------------------------------------------------
# Output directory
# ---------------------------------------------------------------------------
$(OUTDIR):
	@$(call MKDIR_CMD,$(OUTDIR))

# ---------------------------------------------------------------------------
# Clean
# ---------------------------------------------------------------------------
.PHONY: clean
clean:
	@$(call RMDIR_CMD,obj)
	@$(call RMDIR_CMD,bin/windows)
	@$(call RMDIR_CMD,bin/linux)
	@$(call RMDIR_CMD,bin/mac)
	@$(call RM_CMD,.depend)

# ---------------------------------------------------------------------------
# Rebuild
# ---------------------------------------------------------------------------
.PHONY: rebuild
rebuild: clean all

# ---------------------------------------------------------------------------
# Profile-Guided Optimization (PGO) — native tier only
# Three-phase build: instrument → profile → optimise.  Yields ~5-10% NPS.
# Note: GCC mangles the .o path into each .gcda filename, so Phase 1 and
# Phase 3 MUST compile into the same object directory (obj/<target>/pgo/).
# ---------------------------------------------------------------------------
PGO_DIR         := $(OBJDIR)/pgo
PGO_OBJS        := $(patsubst %.c, $(PGO_DIR)/%.o, $(SRCS))
PGO_BIN_GEN     := $(OUTDIR)/$(NAME)-pgo-gen$(EXE)
PGO_BIN         := $(OUTDIR)/$(NAME)-native$(EXE)

ifeq ($(TARGET),mac)
    PGO_PROFRAW     := $(PGO_DIR)/default.profraw
    PGO_PROFDATA    := $(PGO_DIR)/default.profdata
    PGO_CFLAGS_GEN  := $(BASE_CFLAGS) $(MARCH_native) -fprofile-instr-generate
    PGO_CFLAGS_USE  := $(BASE_CFLAGS) $(MARCH_native) -fprofile-instr-use=$(PGO_PROFDATA)
else
    PGO_CFLAGS_GEN  := $(BASE_CFLAGS) $(MARCH_native) -fprofile-generate=$(PGO_DIR)
    PGO_CFLAGS_USE  := $(BASE_CFLAGS) $(MARCH_native) -fprofile-use=$(PGO_DIR) -fno-peel-loops -fno-tracer
endif

.PHONY: pgo
pgo:
	@echo "=== PGO Phase 1: instrumented build ==="
	@$(call RMDIR_CMD,$(PGO_DIR))
	@$(call MKDIR_CMD,$(PGO_DIR))
	@$(call MKDIR_CMD,$(OUTDIR))
	$(foreach src,$(SRCS),$(CC) $(PGO_CFLAGS_GEN) -c $(src) -o $(PGO_DIR)/$(basename $(src)).o;)
	$(CC) $(PGO_CFLAGS_GEN) $(PGO_OBJS) -o $(PGO_BIN_GEN) $(LDFLAGS)
	@echo "=== PGO Phase 2: collecting profile (bench 12) ==="
ifeq ($(TARGET),mac)
	LLVM_PROFILE_FILE=$(PGO_PROFRAW) $(PGO_BIN_GEN) bench 12 || true
	xcrun llvm-profdata merge -output=$(PGO_PROFDATA) $(PGO_PROFRAW)
else
	$(PGO_BIN_GEN) bench 12 || true
endif
	@echo "=== PGO Phase 3: optimised build ==="
	$(foreach src,$(SRCS),$(CC) $(PGO_CFLAGS_USE) -c $(src) -o $(PGO_DIR)/$(basename $(src)).o;)
	$(CC) $(PGO_CFLAGS_USE) $(PGO_OBJS) -o $(PGO_BIN) $(LDFLAGS)
	@echo "  LD  $(PGO_BIN) (PGO)"

# ---------------------------------------------------------------------------
# Auto-generated header dependency includes (-MMD -MP)
# Rebuilds dependents whenever a header changes.
# ---------------------------------------------------------------------------
-include $(wildcard obj/*/*/*.d)

# Rebuild nnue_loader.o whenever the embedded network binary changes
obj/%/nnue_loader.o: $(EVALFILE)

# ---------------------------------------------------------------------------
# Legacy 'depend' target (kept for compatibility)
# ---------------------------------------------------------------------------
.PHONY: depend
depend: $(SRCS)
	$(CC) -MM $(SRCS) | sed 's|^\(.*\)\.o:|$(OBJDIR)/x86-64/\1.o:|' > .depend
-include .depend
