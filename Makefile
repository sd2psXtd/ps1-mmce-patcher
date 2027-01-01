# MMCE Game Patcher: the patcher, the game menu (MMCE Launcher) and the companion app.
#   make            everything          make test     tests on this computer
#   make dist       the release files   make check    looks at the PS1 programs
# Beside this folder: ps1-mmce and ps1-exe-loader; a built ps1-mmce-boot for the app's boot cards; pcsx-redux
# for the emulator tests.
# ./build.sh does the same in a container, without a toolchain here.
SDK_ROOT ?= ../ps1-mmce
LOADER_ROOT ?= ../ps1-exe-loader
BOOT_CARDS ?= ../ps1-mmce-boot/build/images
BUILD ?= build
PYTHON ?= python3
VERSION := $(shell cat VERSION)
CMAKE_ROOTS = -DSDK_ROOT=$(abspath $(SDK_ROOT)) -DLOADER_ROOT=$(abspath $(LOADER_ROOT))
# A build folder that ./build.sh made does not work outside its container, nor the other way round.
other_place = grep -qs 'HOME_DIRECTORY:INTERNAL=$(abspath menu)$$' $(1)/CMakeCache.txt || cmake -E remove_directory $(1)
.PHONY: all patcher menu app standalone desktop test test-patcher test-menu test-app test-desktop check dist font clean

all: patcher menu app

# launcher/build/loader.bin and PV2PAYLD.BIN: what starts a game. Needs LLVM with the MIPS target.
patcher:
	$(PYTHON) launcher/build.py

# build/menu/mmce-launcher.exe, with the patcher inside. Needs mipsel-linux-gnu-gcc and CMake.
menu: patcher
	$(call other_place,$(BUILD)/menu)
	cmake -S menu -B $(BUILD)/menu -DCMAKE_TOOLCHAIN_FILE=$(abspath $(LOADER_ROOT))/cmake/ps1-toolchain.cmake $(CMAKE_ROOTS)
	cmake --build $(BUILD)/menu -j4

# build/mmce-companion.pyz: one file for Python 3.9 or newer, with the launcher and the image tool inside.
app: menu
	$(PYTHON) tools/mkapp.py $(BUILD)/mmce-companion.pyz --sdk $(SDK_ROOT) --boot-cards $(BOOT_CARDS) --launcher $(BUILD)/menu/mmce-launcher.exe

# build/standalone/mmce-companion: needs no Python, for the system this runs on. Needs PyInstaller, and
# build/menu/mmce-launcher.exe from 'make menu' or ./build.sh.
standalone:
	$(PYTHON) tools/mkapp.py $(BUILD)/standalone --standalone --sdk $(SDK_ROOT) --boot-cards $(BOOT_CARDS) --launcher $(BUILD)/menu/mmce-launcher.exe

# Build the native companion for this host after generating the PlayStation assets.
desktop:
	cd app/desktop && CI=true MMCE_LAUNCHER="$(abspath $(BUILD)/menu/mmce-launcher.exe)" MMCE_BOOT_CARDS="$(abspath $(BOOT_CARDS))/sd2psx-sd/MemoryCards/PS1/BOOT" npm exec --yes --package=@tauri-apps/cli@2.13.1 -- tauri build --ci -- --locked

test-desktop:
	cargo test --locked --no-default-features --manifest-path app/desktop/Cargo.toml
	cargo build --locked --no-default-features --manifest-path app/desktop/Cargo.toml
	$(PYTHON) app/tests/desktop_test.py app/desktop/target/debug/mmce-companion$(if $(filter Windows_NT,$(OS)),.exe)

test: test-patcher test-menu test-app
test-patcher:
	sh test.sh
test-menu:
	$(call other_place,$(BUILD)/host)
	cmake -S menu -B $(BUILD)/host $(CMAKE_ROOTS)
	cmake --build $(BUILD)/host -j4
	ctest --test-dir $(BUILD)/host --output-on-failure
test-app:
	$(PYTHON) app/tests/app_test.py $(wildcard $(BUILD)/mmce-companion.pyz)

check:
	$(PYTHON) menu/tools/check_artifacts.py $(BUILD)/menu

# build/dist: what a release has (docs/RELEASING.md)
dist: all check
	$(PYTHON) tools/mkdist.py $(BUILD)

# menu/src/font_data.inc from the fonts in menu/assets
font:
	$(PYTHON) menu/tools/mkfont.py menu/assets > menu/src/font_data.inc

clean:
	cmake -E remove_directory $(BUILD)
	cmake -E remove_directory launcher/build
	cmake -E remove_directory payload/build
