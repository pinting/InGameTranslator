UNAME_S := $(shell uname -s)
ifneq ($(UNAME_S),Linux)
$(error Builds are only supported on Linux (cross-compiling Windows via mingw-w64); detected $(UNAME_S))
endif

.PHONY: all build client client-linux client-windows clientdx server install uninstall test test-server test-unit test-e2e test-minigame lint format clean

all: build

client-linux:
	$(MAKE) -C client linux

client-windows:
	$(MAKE) -C client windows

client: client-linux client-windows

clientdx:
	$(MAKE) -C clientdx windows

server:
	$(MAKE) -C server build

build: client server

install: client-linux
	$(MAKE) -C client install

uninstall:
	$(MAKE) -C client uninstall

test-server:
	$(MAKE) -C server test

test-unit:
	$(MAKE) -C client test-unit

test-e2e:
	$(MAKE) -C client test-e2e

test-minigame:
	$(MAKE) -C client test-minigame

test: test-server test-unit test-e2e test-minigame

lint:
	$(MAKE) -C server lint

format:
	$(MAKE) -C server format

clean:
	$(MAKE) -C client clean
	$(MAKE) -C clientdx clean
	$(MAKE) -C server clean
