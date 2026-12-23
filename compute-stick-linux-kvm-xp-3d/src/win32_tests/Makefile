# Cross-compilation Makefile for XpLinux-3D Win32 diagnostic test binaries
# Target: Windows XP SP3 32-bit via Alpine mingw-w64-gcc (i686-w64-mingw32-gcc)

ifeq ($(origin CC),default)
CC := i686-w64-mingw32-gcc
endif
CC ?= i686-w64-mingw32-gcc

# Prefer msvcrt-os (or msvcrt) over UCRT so binaries run on stock Windows XP SP3
MSVCRT_OS_LIB := $(shell $(CC) -print-file-name=libmsvcrt-os.a 2>/dev/null)
ifneq ($(and $(MSVCRT_OS_LIB),$(filter-out libmsvcrt-os.a,$(MSVCRT_OS_LIB))),)
CRTDLL_FLAG := $(shell $(CC) -mcrtdll=msvcrt-os -E -x c /dev/null -o /dev/null >/dev/null 2>&1 && printf '%s' '-mcrtdll=msvcrt-os')
else
CRTDLL_FLAG := $(shell $(CC) -mcrtdll=msvcrt -E -x c /dev/null -o /dev/null >/dev/null 2>&1 && printf '%s' '-mcrtdll=msvcrt')
endif

CFLAGS ?= -O2 -Wall -Wextra -march=pentium4 -msse2 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501
LDFLAGS ?= -mwindows -static-libgcc -s -Wl,--major-subsystem-version,5,--minor-subsystem-version,1,--major-os-version,5,--minor-os-version,1

TARGETS := wgl_window_test.exe d3d9_window_test.exe d3d7_window_test.exe xp3d_unfreeze.exe

.PHONY: all clean

all: $(TARGETS)

wgl_window_test.exe: wgl_window_test.c
	$(CC) $(CRTDLL_FLAG) $(CFLAGS) $< -o $@ $(CRTDLL_FLAG) $(LDFLAGS) -lopengl32 -lgdi32 -luser32 -lkernel32 -lm

d3d9_window_test.exe: d3d9_window_test.c
	$(CC) $(CRTDLL_FLAG) $(CFLAGS) $< -o $@ $(CRTDLL_FLAG) $(LDFLAGS) -lgdi32 -luser32 -lkernel32 -lm

d3d7_window_test.exe: d3d7_window_test.c
	$(CC) $(CRTDLL_FLAG) $(CFLAGS) $< -o $@ $(CRTDLL_FLAG) $(LDFLAGS) -lole32 -lgdi32 -luser32 -lkernel32 -lm

xp3d_unfreeze.exe: xp3d_unfreeze.c
	$(CC) $(CRTDLL_FLAG) $(CFLAGS) $< -o $@ $(CRTDLL_FLAG) $(LDFLAGS) -lgdi32 -luser32 -lkernel32

clean:
	rm -f $(TARGETS) *.o *.log
