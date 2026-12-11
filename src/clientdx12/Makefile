UNAME_S := $(shell uname -s)
ifneq ($(UNAME_S),Linux)
$(error clientdx12 can only be built on Linux (cross-compiling Windows via mingw-w64); detected $(UNAME_S))
endif

BUILD_WIN := build-win
BUILD_TYPE ?= Release
TOOLCHAIN := ../client/cmake/mingw-w64-x86_64.cmake

.PHONY: all build windows clean

all: windows

build: windows

windows:
	cmake -B $(BUILD_WIN) -G Ninja \
		-DCMAKE_TOOLCHAIN_FILE=$(TOOLCHAIN) \
		-DCMAKE_BUILD_TYPE=$(BUILD_TYPE)
	cmake --build $(BUILD_WIN)

clean:
	rm -rf $(BUILD_WIN)
