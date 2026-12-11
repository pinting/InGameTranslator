UNAME_S := $(shell uname -s)
ifneq ($(UNAME_S),Linux)
$(error client can only be built on Linux (cross-compiling Windows via mingw-w64); detected $(UNAME_S))
endif

BUILD_LINUX := build
BUILD_WIN := build-win
BUILD_TYPE ?= Release
UV ?= uv

.PHONY: all build linux windows install uninstall test test-unit test-e2e test-minigame clean

all: linux windows

build: all

linux:
	cmake -B $(BUILD_LINUX) -G Ninja -DCMAKE_BUILD_TYPE=$(BUILD_TYPE)
	cmake --build $(BUILD_LINUX)

windows:
	cmake -B $(BUILD_WIN) -G Ninja \
		-DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake \
		-DCMAKE_BUILD_TYPE=$(BUILD_TYPE) \
		-DIGT_BUILD_TESTS=OFF
	cmake --build $(BUILD_WIN)

install: linux
	./scripts/install_layer.sh $(BUILD_LINUX)

uninstall:
	./scripts/uninstall_layer.sh

test-unit: linux
	ctest --test-dir $(BUILD_LINUX) --output-on-failure

test-e2e: linux
	$(UV) run python tests/run_e2e_test.py

test-minigame: linux
	$(UV) run python tests/run_minigame_integration_test.py

test: test-unit test-e2e test-minigame

clean:
	rm -rf $(BUILD_LINUX) $(BUILD_WIN)
