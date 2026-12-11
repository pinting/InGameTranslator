UNAME_S := $(shell uname -s)
ifneq ($(UNAME_S),Linux)
$(error server builds are only supported on Linux; detected $(UNAME_S))
endif

ROOT_DIR := ../..
MODELS_DIR ?= $(ROOT_DIR)/models
UV ?= uv

.PHONY: all build sync prefetch run test lint format clean

all: build

sync:
	cd $(ROOT_DIR) && $(UV) sync --dev

prefetch: sync
	cd $(ROOT_DIR) && $(UV) run igt-prefetch --models-dir $(MODELS_DIR)

build: sync prefetch

run: build
	cd $(ROOT_DIR) && $(UV) run igt-server --models-dir $(MODELS_DIR)

test:
	cd $(ROOT_DIR) && $(UV) run pytest -v

lint:
	cd $(ROOT_DIR) && $(UV) run ruff check && $(UV) run ruff format --check

format:
	cd $(ROOT_DIR) && $(UV) run ruff check --fix && $(UV) run ruff format

clean:
	rm -rf __pycache__ .pytest_cache
