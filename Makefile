# =============================================================================
# Makefile — ZCP Zero-Copy File Server
# =============================================================================
#
# Targets:
#   make          — optimised release build  → ./zcp
#   make debug    — debug build with ASan + UBSan  → ./zcp_debug
#   make clean    — remove all build artefacts
#   make help     — print this summary
#
# Requirements:
#   - GCC ≥ 7 or Clang ≥ 6 with C++17 support
#   - Linux kernel ≥ 2.6 (sendfile, O_NOATIME, posix_fadvise)
#
# =============================================================================

# ── Compiler & language standard ─────────────────────────────────────────────
CXX      := g++
STD      := -std=c++17

# ── Directories ───────────────────────────────────────────────────────────────
SRC_DIR  := src
BLD_DIR  := build

# ── Source files ──────────────────────────────────────────────────────────────
SRCS     := $(SRC_DIR)/main.cpp       \
             $(SRC_DIR)/connection.cpp \
             $(SRC_DIR)/server.cpp

# ── Output binaries ───────────────────────────────────────────────────────────
BIN      := zcp
DBG_BIN  := zcp_debug

# ── Warning flags ─────────────────────────────────────────────────────────────
# -Wall -Wextra -pedantic catch almost every common mistake.
# -Wshadow      flags variables that shadow an outer-scope declaration.
# -Wconversion  flags implicit narrowing conversions.
WARNINGS := -Wall -Wextra -pedantic -Wshadow -Wconversion

# ── Release flags ─────────────────────────────────────────────────────────────
# -O2        : aggressive optimisation without unstable transforms.
# -DNDEBUG   : disables assert() in the standard library.
# -march=native: emit AVX/SSE instructions tuned to this exact CPU; the
#               binary won't be portable but squeezes the last few % of perf.
REL_FLAGS := -O2 -DNDEBUG -march=native $(WARNINGS) $(STD)

# ── Debug flags ───────────────────────────────────────────────────────────────
# -fsanitize=address    : AddressSanitizer — detects buffer overflows, UAF.
# -fsanitize=undefined  : UBSanitizer — detects signed overflow, misaligned access.
# -fno-omit-frame-pointer: keeps the stack frame for readable backtraces.
DBG_FLAGS := -g -O0 $(WARNINGS) $(STD) \
             -fsanitize=address,undefined \
             -fno-omit-frame-pointer

# ── Default target: release build ─────────────────────────────────────────────
.PHONY: all
all: $(BIN)

$(BIN): $(SRCS) $(SRC_DIR)/connection.hpp $(SRC_DIR)/server.hpp \
        $(SRC_DIR)/file_info.hpp $(SRC_DIR)/utils.hpp
	@echo "[REL] Compiling → $(BIN)"
	$(CXX) $(REL_FLAGS) -o $@ $(SRCS)
	@echo "[OK ] Built: $(BIN)  ($(shell du -sh $(BIN) | cut -f1) on disk)"

# ── Debug target ──────────────────────────────────────────────────────────────
.PHONY: debug
debug: $(DBG_BIN)

$(DBG_BIN): $(SRCS) $(SRC_DIR)/connection.hpp $(SRC_DIR)/server.hpp \
            $(SRC_DIR)/file_info.hpp $(SRC_DIR)/utils.hpp
	@echo "[DBG] Compiling → $(DBG_BIN)"
	$(CXX) $(DBG_FLAGS) -o $@ $(SRCS)
	@echo "[OK ] Built: $(DBG_BIN)"

# ── Clean ─────────────────────────────────────────────────────────────────────
.PHONY: clean
clean:
	@echo "[CLN] Removing build artefacts"
	rm -f $(BIN) $(DBG_BIN)
	@echo "[OK ] Clean complete"

# ── Help ──────────────────────────────────────────────────────────────────────
.PHONY: help
help:
	@echo ""
	@echo "  ZCP — Zero-Copy File Server"
	@echo ""
	@echo "  Targets:"
	@echo "    make         — Release build   (-O2 -march=native) → ./zcp"
	@echo "    make debug   — Debug build     (ASan + UBSan)      → ./zcp_debug"
	@echo "    make clean   — Remove binaries"
	@echo "    make help    — This message"
	@echo ""
