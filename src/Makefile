UNAME_S := $(shell uname -s)
ifneq ($(UNAME_S),Linux)
$(error Builds are only supported on Linux (cross-compiling Windows via mingw-w64); detected $(UNAME_S))
endif

.PHONY: all build client client-linux client-windows clientdx11 clientdx12 clientdx10 clientdx9 clientdx-msvc server install uninstall test test-server test-unit test-e2e test-minigame lint format clean

all: build

client-linux:
	$(MAKE) -C clientvk linux

client-windows:
	$(MAKE) -C clientvk windows

client: client-linux client-windows

clientdx11:
	$(MAKE) -C clientdx11 windows

clientdx12:
	$(MAKE) -C clientdx12 windows

clientdx10:
	$(MAKE) -C clientdx10 windows

clientdx9:
	$(MAKE) -C clientdx9 windows

clientdx-msvc:
	../scripts/build_dx_msvc.sh

server:
	$(MAKE) -C server build

build: client server

install: client-linux
	$(MAKE) -C clientvk install

uninstall:
	$(MAKE) -C clientvk uninstall

test-server:
	$(MAKE) -C server test

test-unit:
	$(MAKE) -C clientvk test-unit

test-e2e:
	$(MAKE) -C clientvk test-e2e

test-minigame:
	$(MAKE) -C clientvk test-minigame

test: test-server test-unit test-e2e test-minigame

lint:
	$(MAKE) -C server lint

format:
	$(MAKE) -C server format

clean:
	$(MAKE) -C clientvk clean
	$(MAKE) -C clientdx11 clean
	$(MAKE) -C clientdx12 clean
	$(MAKE) -C clientdx10 clean
	$(MAKE) -C clientdx9 clean
	$(MAKE) -C server clean
