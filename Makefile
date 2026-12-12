# InGameTranslator
#
#   make            everything: Linux x64 + Windows x86/x64 clients, Linux + Windows x64 servers
#   make linux      Linux client (Vulkan layer) + server
#   make windows    Windows clients (x86, x64) + server, built on the VM (scripts/winvm.sh)
#   make dist       release folders + archives in dist/
#   make test       unit tests, Vulkan e2e (Xvfb), Direct3D matrix native + DXVK (VM)
#   make clean      remove build/ and dist/ (downloaded models stay)
#
# Windows builds run on a VM over SSH that sees this repository as Z:\ (settings in .env).

SHELL   := bash
WINVM   := scripts/winvm.sh
DEPS    := build/deps
CARGO   := cargo build --release --locked --manifest-path src/server/Cargo.toml
VERSION := $(shell sed -n 's/^version = "\(.*\)"/\1/p' src/server/Cargo.toml)
DXVK    := 3.2.1
LLAMA   := b13171
CUDA    := cuda-12.4
GITHUB  := https://github.com

.PHONY: all linux windows client-linux client-win-x86 client-win-x64 server-linux server-win models dist test clean

all: linux windows
linux: client-linux server-linux
windows: client-win-x86 client-win-x64 server-win

# ------------------------------------------------------------------------------------ clients
client-linux:
	cmake -S . -B build/linux -G Ninja -DCMAKE_BUILD_TYPE=Release
	cmake --build build/linux

client-win-x86 client-win-x64: client-win-%:
	$(WINVM) client $*

# ------------------------------------------------------------------------------------ servers
server-linux: $(DEPS)/onnxruntime-linux/.ok
	$(CARGO) --target-dir build/server-linux
	cp $(DEPS)/onnxruntime-linux/*.so src/server/igt-server.ini build/server-linux/release/

server-win: $(DEPS)/onnxruntime-windows/.ok $(DEPS)/vendor/.ok $(DEPS)/rust-windows-x64.msi
	$(WINVM) setup
	$(WINVM) server
	cp $(DEPS)/onnxruntime-windows/*.dll src/server/igt-server.ini build/server-win-x64/release/

models:
	scripts/fetch_models.sh --llama

# Bundled with the Windows release: DXVK (Direct3D 8-11 on Vulkan, so the Vulkan layer serves
# those games too) and llama.cpp's server for the optional LLM translator.
$(DEPS)/dxvk/.ok:
	mkdir -p $(@D) && curl -fsSL $(GITHUB)/doitsujin/dxvk/releases/download/v$(DXVK)/dxvk-$(DXVK).tar.gz \
	  | tar -xz -C $(@D) --strip-components=1
	curl -fsSL -o $(@D)/LICENSE https://raw.githubusercontent.com/doitsujin/dxvk/v$(DXVK)/LICENSE && touch $@

$(DEPS)/llama-cuda/.ok:
	mkdir -p $(@D) && cd $(@D) && for z in llama-$(LLAMA)-bin-win-$(CUDA)-x64.zip cudart-llama-bin-win-$(CUDA)-x64.zip; do \
	  curl -fsSL -o llama.zip $(GITHUB)/ggml-org/llama.cpp/releases/download/$(LLAMA)/$$z && \
	  python3 -I -m zipfile -e llama.zip . && rm llama.zip || exit 1; done
	curl -fsSL -o $(@D)/LICENSE https://raw.githubusercontent.com/ggml-org/llama.cpp/$(LLAMA)/LICENSE && touch $@

$(DEPS)/onnxruntime-%/.ok:
	scripts/fetch_onnxruntime.sh $* $(@D) && touch $@

# The VM is offline: it gets the Rust toolchain and every crate from here.
$(DEPS)/vendor/.ok: src/server/Cargo.lock
	cd src/server && cargo vendor --locked --versioned-dirs ../../$(DEPS)/vendor >/dev/null && touch ../../$@

$(DEPS)/rust-windows-x64.msi:
	curl -fsSL -o $@ https://static.rust-lang.org/dist/rust-$(shell rustc --version | cut -d' ' -f2)-x86_64-pc-windows-msvc.msi

# ------------------------------------------------------------------------------------ release
# dist/InGameTranslator-<version>-<platform>/      README.txt, LICENSE and:
#   directx/   d3d9/d3d10/d3d11/d3d12.dll   copy the one the game uses next to its .exe
#   vulkan/    vulkan-1.dll + igt_layer.*   copy all three next to a Vulkan game's .exe
#   dxvk/      DXVK + the vulkan/ files     copy all next to a Direct3D 8-11 game's .exe
#   server/    igt-server + igt-server.ini + ONNX Runtime + models/ (OCR mobile + server, es<->en)
#              (Windows also: llama/ llama-server + models/gguf for the LLM translator)
dist: all models $(DEPS)/dxvk/.ok $(DEPS)/llama-cuda/.ok
	rm -rf dist && mkdir -p dist
	set -e; for arch in x64 x86; do \
	  b=build/win-$$arch/src/client; d=dist/InGameTranslator-$(VERSION)-windows/client-$$arch; \
	  mkdir -p $$d/directx $$d/vulkan $$d/dxvk; \
	  cp $$b/d3d*.dll src/client/igt_overlay.ini $$d/directx/; \
	  cp $$b/{vulkan-1.dll,igt_layer.dll,igt_layer.json} src/client/scripts/install_layer_win.ps1 src/client/igt_overlay.ini $$d/vulkan/; \
	  cp $$b/{vulkan-1.dll,igt_layer.dll,igt_layer.json} $(DEPS)/dxvk/$${arch/x86/x32}/*.dll src/client/igt_overlay.ini $$d/dxvk/; \
	  cp $(DEPS)/dxvk/LICENSE $$d/dxvk/LICENSE.dxvk; \
	done
	$(call package_server,windows,build/server-win-x64/release,igt-server.exe *.dll igt-server.ini)
	d=dist/InGameTranslator-$(VERSION)-windows/server; mkdir -p $$d/llama && \
	  (cd $(DEPS)/llama-cuda && cp llama-server.exe llama-server-impl.dll llama.dll llama-common.dll \
	    mtmd.dll ggml*.dll libomp*.dll cu*.dll LICENSE* $(CURDIR)/$$d/llama/) && cp -r models/gguf $$d/models/
	d=dist/InGameTranslator-$(VERSION)-linux/client; mkdir -p $$d && \
	  cp build/linux/src/client/libigt_layer.so src/client/scripts/*.sh src/client/igt_overlay.ini $$d/ && \
	  sed 's|"library_path": "[^"]*"|"library_path": "./libigt_layer.so"|' \
	    build/linux/src/client/igt_layer.json > $$d/igt_layer.json
	$(call package_server,linux,build/server-linux/release,igt-server *.so igt-server.ini)
	for p in linux windows; do cp LICENSE scripts/release-readme.txt dist/InGameTranslator-$(VERSION)-$$p/ && \
	  mv dist/InGameTranslator-$(VERSION)-$$p/release-readme.txt dist/InGameTranslator-$(VERSION)-$$p/README.txt; done
	cd dist && tar -czf InGameTranslator-$(VERSION)-linux.tar.gz InGameTranslator-$(VERSION)-linux && \
	  python3 -I -m zipfile -c InGameTranslator-$(VERSION)-windows.zip InGameTranslator-$(VERSION)-windows

# $(call package_server,<platform>,<build dir>,<files>)
define package_server
	d=dist/InGameTranslator-$(VERSION)-$(1)/server; mkdir -p $$d/models && \
	  (cd $(2) && cp $(3) $(CURDIR)/$$d/) && cp -r models/ocr models/opus-mt $$d/models/
endef

# ------------------------------------------------------------------------------------ tests
test: linux client-win-x86 client-win-x64
	build/linux/src/core/test_core
	cd src/server && cargo test --release --locked --target-dir ../../build/server-linux
	python3 src/client/tests/run_e2e_test.py
	python3 src/client/tests/run_dx_test.py x64 x86
	python3 src/client/tests/run_dx_test.py x64 x86 --dxvk

clean:
	rm -rf build/linux build/win-* build/server-* build/dxtest dist
