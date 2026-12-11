UNAME_S := $(shell uname -s)
ifneq ($(UNAME_S),Linux)
$(error Builds are only supported on Linux (cross-compiling Windows via mingw-w64); detected $(UNAME_S))
endif

UV ?= uv
MODELS_DIR ?= models
DIST_TARGETS ?= linux,windows

.PHONY: all build client client-linux client-windows server dist install uninstall test test-server test-unit test-e2e test-minigame lint format clean distclean

all: build

client-linux:
	$(MAKE) -C src client-linux

client-windows:
	$(MAKE) -C src client-windows

client:
	$(MAKE) -C src client

server:
	$(MAKE) -C src server

dist: client server
	$(UV) run python scripts/build.py --targets $(DIST_TARGETS) --models-dir $(MODELS_DIR)

build: dist

install:
	$(MAKE) -C src install

uninstall:
	$(MAKE) -C src uninstall

test-server:
	$(MAKE) -C src test-server

test-unit:
	$(MAKE) -C src test-unit

test-e2e:
	$(MAKE) -C src test-e2e

test-minigame:
	$(MAKE) -C src test-minigame

test:
	$(MAKE) -C src test

lint:
	$(MAKE) -C src lint

format:
	$(MAKE) -C src format

clean:
	$(MAKE) -C src clean
	rm -rf dist/ingame-translator-*

distclean: clean
	rm -rf dist
