# =============================================================================
# Kovalen-apps - apps for Kovalen, each in its own folder, each going out
# as one .kapp that the owner installs with `install FILE.kapp` (or Files
# -> Install). A change to an app alone needs no new Kovalen image.
#
#   make video            build/video.kapp (and build/video/, its folder)
#   make test-video       the player's kernel test in QEMU on Kovalen,
#                         with build/video.kapp installed the owner's way
#   make snake            build/snake.kapp; make test-snake tests it the same way
#   make glowmoth         build/glowmoth.kapp, a Rust game; make wordcraft:
#                         build/wordcraft.kapp, WordCraft's command line
#                         (both need Rust: Kovalen's docs/RUST.md section 10)
#   make all              every app's .kapp
#   make clean            build/
#
# KOVALEN is the Kovalen checkout the apps are built against: the
# submodule `kovalen` by default (git submodule update --init), or any
# other checkout, e.g. `make video KOVALEN=../kovalen`. Its `make app-sdk`
# (docs/APPS-SDK.md there) builds musl, the bridge and FFmpeg and writes
# build/app-sdk.mk, which is included here: every path in it is absolute.
# Its limine/, shim/ and external/ are what that checkout's own README
# asks for; the SDK fetches what it needs into external/ with checksums.
#
# An app is FOLDER/ with FOLDER.mk (its rules, included below), app.conf
# (with `requires` and `selftest`) and src/. Adding an app: a new folder
# and its line in APPS.
# =============================================================================
KOVALEN ?= kovalen
KOVALEN := $(abspath $(KOVALEN))
APPS    := video tcc glowmoth wordcraft snake invaders tetris breakout kovi chomp lightsout g2048 tankfort rally chess kovalenchess
BUILD   := build
HERE    := $(abspath .)

.PHONY: all clean sdk $(APPS) $(addprefix test-,$(APPS))
all: $(APPS)

# Kovalen's SDK: made (or brought up to date) before anything else, then
# read. `make` restarts itself once the file has been made.
SDK_MK := $(KOVALEN)/build/app-sdk.mk
sdk:
	@test -f $(KOVALEN)/GNUmakefile || { echo "No Kovalen checkout at $(KOVALEN): git submodule update --init, or KOVALEN=PATH"; exit 1; }
	@$(MAKE) --no-print-directory -C $(KOVALEN) app-sdk
ifeq ($(filter clean,$(MAKECMDGOALS)),)
$(SDK_MK): sdk
	@:
include $(SDK_MK)
endif

# Test one app on Kovalen in QEMU: Kovalen's app test runner installs its
# .kapp (put on the test disk: TEST_KAPPS), runs app.conf's selftest line
# on the desktop, answers its screen probes and uninstalls it (Kovalen's
# docs/APPS-SDK.md section 3). No code of the app's goes into Kovalen.
# test-run,APP
define test-run
	$(MAKE) --no-print-directory -C $(KOVALEN) test-one KTEST=app_packages \
	    TEST_KAPPS="$(HERE)/$(BUILD)/$(1).kapp"
endef

include $(foreach a,$(APPS),$(a)/$(a).mk)

clean:
	find $(BUILD) -delete 2>/dev/null || true
