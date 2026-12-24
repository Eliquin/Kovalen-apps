# =============================================================================
# glowmoth.mk - Glowmoth, a small original game in Rust in a window
# (glowmoth/src/main.rs; Kovalen's docs/RUST.md sections 8 and 10).
# Included by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make glowmoth        build/glowmoth.kapp, from the folder build/glowmoth/
#   make test-glowmoth   on Kovalen in QEMU, with build/glowmoth.kapp on the
#                        test disk: the app runner (install, `glowmoth
#                        --selftest --unattended`, uninstall), then Kovalen's
#                        KTEST rust_window_game_plays_resizes_and_closes
#                        (src/proc/rust_window_test.c), which installs the
#                        package and plays it the way a person would.
#                        REPEAT=N and TEST_SMP=N go through to Kovalen.
#
# An ordinary winit + softbuffer program, built with Kovalen's
# kovalen-cargo (KOVALEN_CARGO), where winit, softbuffer and
# raw-window-handle carry Kovalen's back ends. Those three are crates.io
# crates patched by Kovalen (`make rust-sdk` there unpacks and patches
# them into KOVALEN_RUST_CRATES) and use Kovalen's kovalen-window crate
# (KOVALEN_RUST_WINDOW_CRATE), which links the C window library from the
# musl bridge (KOVALEN_MUSL_BRIDGE). They name each other by their places
# in the Kovalen checkout, so the app reaches them through one link to
# it, build/kovalen-sdk (glowmoth/Cargo.toml says why). The other
# dependencies are plain crates.io crates pinned by SHA-256 in
# glowmoth/Cargo.lock: `cargo fetch --locked` gets them (nothing when
# cargo's cache has them), the build itself is --offline.
#
# After the link: Kovalen's check (KOVALEN_RUST_CHECK: its mark, static,
# W^X, no raw system call outside musl and the bridge) and the licence
# check of every linked crate (KOVALEN_RUST_LICENCES), whose notices go
# into the package with Rust's, libunwind's and musl's.
#
# The app's folder: glowmoth (strip --strip-debug, as Kovalen ships every
# program), app.conf, icon.bmp, licenses/ (crates.txt, crates-list.txt,
# rust-std.txt, libunwind.txt, musl.txt, and kovalen-window.txt: Kovalen's
# MIT licence, for the kovalen-window crate and Kovalen's back ends in the
# three patched crates, whose source holds no licence file of its own).
# =============================================================================
GLOWMOTH_WORK    := $(BUILD)/glowmoth-work
GLOWMOTH_PROGRAM := $(GLOWMOTH_WORK)/bin/glowmoth
GLOWMOTH_DIR     := $(BUILD)/glowmoth
GLOWMOTH_SOURCES := $(sort $(wildcard glowmoth/src/*.rs)) glowmoth/Cargo.toml glowmoth/Cargo.lock
# The link to the Kovalen checkout the crates are reached through.
KOVALEN_SDK_LINK := $(BUILD)/kovalen-sdk

# Kovalen's patched crates and the bridge, then the link. The SDK names
# both places; they must be the checkout's own, where the crates' paths
# to each other lead.
.PHONY: rust-sdk
rust-sdk: sdk
	@test -n "$(KOVALEN_RUST_CRATES)" && test -n "$(KOVALEN_RUST_WINDOW_CRATE)" || \
	    { echo "glowmoth.mk: this Kovalen's SDK has no Rust crates (KOVALEN_RUST_CRATES): update the kovalen checkout"; exit 1; }
	@test "$(KOVALEN_RUST_CRATES)" = "$(KOVALEN_ROOT)/build/rust/crates" && \
	 test "$(KOVALEN_RUST_WINDOW_CRATE)" = "$(KOVALEN_ROOT)/user/rust/lib/kovalen-window" || \
	    { echo "glowmoth.mk: the SDK's Rust crates are not where glowmoth/Cargo.toml expects them"; exit 1; }
	@$(MAKE) --no-print-directory -C $(KOVALEN_ROOT) rust-sdk
	@mkdir -p $(BUILD)
	@ln -sfn $(KOVALEN_ROOT) $(KOVALEN_SDK_LINK)

$(GLOWMOTH_PROGRAM): $(GLOWMOTH_SOURCES) glowmoth/glowmoth.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS) | rust-sdk
	@echo "  CARGO  $@"
	@mkdir -p $(dir $@)
	+@$(KOVALEN_CARGO) fetch --quiet --locked --manifest-path glowmoth/Cargo.toml
	+@KOVALEN_MUSL_BRIDGE=$(KOVALEN_MUSL_BRIDGE) $(KOVALEN_CARGO) build --quiet --release --locked \
	    --offline --manifest-path glowmoth/Cargo.toml --target-dir $(HERE)/$(GLOWMOTH_WORK)/target
	@cp $(GLOWMOTH_WORK)/target/x86_64-unknown-linux-musl/release/glowmoth $@.new
	@$(KOVALEN_RUST_CHECK) $@.new $(KOVALEN_MUSL_LIBC) $(KOVALEN_MUSL_BRIDGE_LIB)
	@mv -f $@.new $@

# Every crate it links, its licence checked (nothing to accept: all are
# MIT, Apache-2.0 or Zlib choices), and their notices.
$(GLOWMOTH_WORK)/licences.txt: $(GLOWMOTH_PROGRAM)
	@find $(GLOWMOTH_WORK)/notices -delete 2>/dev/null || true
	@$(KOVALEN_RUST_LICENCES) glowmoth/Cargo.toml glowmoth --list $@.new \
	    --notices $(GLOWMOTH_WORK)/notices
	@mv -f $@.new $@

$(BUILD)/glowmoth.kapp: $(GLOWMOTH_PROGRAM) $(GLOWMOTH_WORK)/licences.txt glowmoth/app.conf \
                        glowmoth/make_icon.py glowmoth/glowmoth.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(GLOWMOTH_DIR) -delete 2>/dev/null || true
	@mkdir -p $(GLOWMOTH_DIR)/licenses
	@cp glowmoth/app.conf $(GLOWMOTH_DIR)/app.conf
	@python3 glowmoth/make_icon.py $(GLOWMOTH_DIR)/icon.bmp
	@strip --strip-debug -o $(GLOWMOTH_DIR)/glowmoth $(GLOWMOTH_PROGRAM)
	@cp $(GLOWMOTH_WORK)/notices/crates.txt $(GLOWMOTH_DIR)/licenses/crates.txt
	@cp $(GLOWMOTH_WORK)/licences.txt $(GLOWMOTH_DIR)/licenses/crates-list.txt
	@$(KOVALEN_RUST_NOTICES) $(GLOWMOTH_DIR)/licenses
	@cp $(KOVALEN_ROOT)/LICENSE $(GLOWMOTH_DIR)/licenses/kovalen-window.txt
	@chmod -R u+rwX,go+rX,go-w $(GLOWMOTH_DIR)
	@$(KOVALEN_MAKE_KAPP) $(GLOWMOTH_DIR) $@

glowmoth: $(BUILD)/glowmoth.kapp
	@ls -l $<

# Two runs, as tcc's: the app runner (every app's test), then Kovalen's
# own KTEST, which installs this package itself and plays it.
test-glowmoth: $(BUILD)/glowmoth.kapp
	$(call test-run,glowmoth)
	$(MAKE) --no-print-directory -C $(KOVALEN) test-one KTEST=rust_window_game \
	    TEST_KAPPS="$(HERE)/$(BUILD)/glowmoth.kapp"
