# CalcFront - TI-84 Plus CE build (needs the CE C toolchain, https://ce-programming.github.io/toolchain/)
# Profiling build (benchmark, timings shown in game): make CFLAGS="-Wall -Wextra -Oz -fno-inline-functions -fno-jump-tables -DCF_PERF"
NAME = CALCFRNT
DESCRIPTION = "CalcFront"
ICON = gfx/icon.png
COMPRESSED = YES
COMPRESSED_MODE = zx0
ARCHIVED = YES
HAS_PRINTF = NO

# No automatic inlining: inlining big functions into their callers makes the
# eZ80 code larger and spills more registers. Hot little helpers are marked
# always_inline (FORCE_INLINE) in the source instead.
# version shown on the title screen: the tag (v1.0.0) or the short commit hash
CF_VERSION ?= $(shell git describe --tags --match "v*" --exact-match 2>/dev/null || git rev-parse --short HEAD 2>/dev/null || echo dev)
CFLAGS = -Wall -Wextra -Oz -fno-inline-functions -fno-jump-tables -DCF_VERSION=\"$(CF_VERSION)\"
CXXFLAGS = -Wall -Wextra -Oz -fno-inline-functions -fno-jump-tables
LTOFLAGS = $(CFLAGS)

include $(shell cedev-config --makefile)

# make CFLAGS="... -DCF_NOASM": the game on the C version of every hand-written
# routine (src/asm/ is left out), to compare speed or to debug the assembly
ifneq (,$(findstring CF_NOASM,$(CFLAGS)))
ASMSOURCES :=
endif
