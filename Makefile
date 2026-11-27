# Builds SumoModLoader.dll (32-bit) with MinGW-w64.
#   Linux/MSYS2:  make            (needs i686-w64-mingw32-gcc / windres)
# `make install` refreshes the fallback copy embedded in Rutai Mod Manager (a sibling checkout;
# override with MANAGER_RES=...). Users get updates from this repo's GitHub releases.

CROSS   ?= i686-w64-mingw32-
CC      := $(CROSS)gcc
WINDRES := $(CROSS)windres

CFLAGS  := -O2 -Wall -Wextra -Wno-unused-parameter -DUNICODE -D_UNICODE -std=gnu11
LDFLAGS := -shared -static-libgcc -Wl,--enable-stdcall-fixup -Wl,--dynamicbase -Wl,--nxcompat
LIBS    := -lkernel32

SRC := src/main.c src/hooks.c src/redirect.c src/ini.c src/vfs.c src/gamefs.c
OBJ := $(patsubst src/%.c,build/%.o,$(SRC)) build/version.o

MANAGER_RES ?= ../RutaiModManager/RutaiModManager/Resources/ModLoader

all: build/SumoModLoader.dll

build:
	mkdir -p build

build/%.o: src/%.c src/loader.h | build
	$(CC) $(CFLAGS) -c $< -o $@

build/version.o: src/version.rc | build
	$(WINDRES) -F pe-i386 $< -o $@

build/SumoModLoader.dll: $(OBJ) src/exports.def
	$(CC) $(LDFLAGS) -o $@ $(OBJ) src/exports.def $(LIBS)
	$(CROSS)strip --strip-unneeded $@

# Refresh the fallback copy embedded in Rutai Mod Manager.
install: build/SumoModLoader.dll
	cd build && rm -f EmbeddedLoaders.zip && zip -X -9 EmbeddedLoaders.zip SumoModLoader.dll
	cp build/EmbeddedLoaders.zip $(MANAGER_RES)/EmbeddedLoaders.zip

clean:
	rm -rf build

.PHONY: all install clean
