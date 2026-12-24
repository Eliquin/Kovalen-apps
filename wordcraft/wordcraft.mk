# =============================================================================
# wordcraft.mk - WordCraft's command line, wordcraft-cli, as an installed
# app (Kovalen's docs/RUST.md sections 9 and 10). Included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make wordcraft       build/wordcraft.kapp (the app "wordcraft-cli"), from
#                        the folder build/wordcraft/
#   make test-wordcraft  on Kovalen in QEMU, with build/wordcraft.kapp on the
#                        test disk: the app runner (install, the selftest
#                        line, uninstall), then Kovalen's seven KTESTs
#                        wordcraft_cli_* (src/proc/wordcraft_test.c), each
#                        installing the package the owner's way first.
#                        REPEAT=N and TEST_SMP=N go through to Kovalen.
#
# WordCraft (github.com/storytold/wordcraft, MIT OR Apache-2.0) is a word
# processor written in Rust; its command line converts .docx to PDF, PNG
# and text and inspects documents with the pure-Rust document engine. It
# is built from its own sources, unchanged, with Kovalen's kovalen-cargo
# (KOVALEN_CARGO):
#
#   external/wordcraft-COMMIT.tar.gz      the source archive, SHA-256 checked
#                                         (wordcraft/fetch_wordcraft.sh)
#   build/wordcraft-work/src-COMMIT/      unpacked
#   build/wordcraft-work/cargo-home/      the crates its Cargo.lock names,
#                                         fetched once by cargo (checked by
#                                         the lock file's SHA-256s); CARGO_HOME
#   build/wordcraft-work/target/          cargo's build folder (about 1.6 GB)
#
# then Kovalen's licence check (KOVALEN_RUST_LICENCES: every linked crate's
# licence; anything not permissive stops the build; option-ext's MPL-2.0
# is accepted by the owner, PLAN.md K620), then `cargo rustc --release
# --locked --offline -p wordcraft-cli`: nothing of the lock file changes
# and nothing more is fetched. The one flag of our own goes to the final
# link only (after `--`, so no crate is rebuilt for it): an 8 MiB main
# stack, as Linux gives one (Kovalen's default is 256 KiB, its docs/MUSL.md
# section 4.6): a program written for Linux may count on it, and a
# document's nesting is the input's to choose. Then Kovalen's check of the
# program (KOVALEN_RUST_CHECK: its mark, static, W^X, no raw system call).
#
# The app's folder: wordcraft-cli (strip --strip-debug, as Kovalen ships
# every program: the symbol table stays, so crash reports name functions),
# app.conf, icon.bmp, selftest.md (app.conf's selftest line reads it), and
# licenses/:
#   WordCraft-LICENSE-MIT.txt, -LICENSE-APACHE.txt, -NOTICE.txt,
#   -ATTRIBUTION.md       WordCraft's own
#   crates.txt            every linked crate, its licence, authors and the
#                         licence texts of its source (rust_licence_check)
#   crates-list.txt       the crates, one a line
#   fonts/OFL-*.txt       the SIL OFL 1.1 of the 19 fonts WordCraft embeds
#   option-ext-0.2.0/     option-ext's source (MPL-2.0, K620: linked
#                         unchanged; its source goes with the program)
#   rust-std.txt, libunwind.txt, musl.txt   (KOVALEN_RUST_NOTICES)
#   SOURCE.txt            where the exact sources are, and how to rebuild
#
# The first build fetches about 100 MB of crates (crates.io and github.com)
# and takes about 17 minutes on 4 processors.
# =============================================================================
WORDCRAFT_COMMIT     := c2505f8a8c3a44487e91463ef76d77134bc4fff4
WORDCRAFT_SHA256     := $(shell sed -n 's/^SHA256="\(.*\)"$$/\1/p' wordcraft/fetch_wordcraft.sh)
WORDCRAFT_TARBALL    := external/wordcraft-$(WORDCRAFT_COMMIT).tar.gz
WORDCRAFT_WORK       := $(BUILD)/wordcraft-work
WORDCRAFT_SRC        := $(WORDCRAFT_WORK)/src-$(WORDCRAFT_COMMIT)
WORDCRAFT_CARGO_HOME := $(HERE)/$(WORDCRAFT_WORK)/cargo-home
WORDCRAFT_PROGRAM    := $(WORDCRAFT_WORK)/bin/wordcraft-cli
WORDCRAFT_DIR        := $(BUILD)/wordcraft
WORDCRAFT_STACK      := 8388608
# The owner's decisions on licences outside the usual list (PLAN.md K620).
WORDCRAFT_ACCEPT     := --accept option-ext=MPL-2.0
WORDCRAFT_OPTION_EXT := option-ext-0.2.0

$(WORDCRAFT_TARBALL): wordcraft/fetch_wordcraft.sh
	@EXTERNAL_DIR=external wordcraft/fetch_wordcraft.sh
	@grep -q '^COMMIT="$(WORDCRAFT_COMMIT)"' wordcraft/fetch_wordcraft.sh || \
	    { echo "wordcraft.mk: WORDCRAFT_COMMIT is not wordcraft/fetch_wordcraft.sh's COMMIT"; exit 1; }

# Unpacked into a fresh folder named after the commit; the stamp is
# written last, so a half-unpacked tree is never taken for a whole one.
$(WORDCRAFT_SRC)/.unpacked: $(WORDCRAFT_TARBALL)
	@EXTERNAL_DIR=external wordcraft/fetch_wordcraft.sh --check   # the bytes, again: make only looks at times
	@echo "  UNPACK wordcraft $(WORDCRAFT_COMMIT)"
	@find $(WORDCRAFT_SRC) -delete 2>/dev/null || true
	@mkdir -p $(WORDCRAFT_SRC)
	@tar xzf $(WORDCRAFT_TARBALL) -C $(WORDCRAFT_SRC) --strip-components=1
	@touch $@

$(WORDCRAFT_WORK)/crates-$(WORDCRAFT_COMMIT).fetched: $(WORDCRAFT_SRC)/.unpacked wordcraft/fetch_wordcraft.sh
	@wordcraft/fetch_wordcraft.sh --crates $(WORDCRAFT_SRC) $(WORDCRAFT_CARGO_HOME)
	@touch $@

# Every crate the program links, with its licence; the build stops on one
# that is not permissive (Kovalen's PLAN.md section 7) and that the owner
# has not accepted. The notices for the package come out of the same run.
$(WORDCRAFT_WORK)/licences.txt: $(WORDCRAFT_WORK)/crates-$(WORDCRAFT_COMMIT).fetched \
                                wordcraft/wordcraft.mk $(SDK_MK)
	@find $(WORDCRAFT_WORK)/notices -delete 2>/dev/null || true
	@CARGO_HOME=$(WORDCRAFT_CARGO_HOME) $(KOVALEN_RUST_LICENCES) \
	    $(WORDCRAFT_SRC)/Cargo.toml wordcraft-cli $(WORDCRAFT_ACCEPT) \
	    --list $@.new --notices $(WORDCRAFT_WORK)/notices
	@mv -f $@.new $@

$(WORDCRAFT_PROGRAM): $(WORDCRAFT_WORK)/crates-$(WORDCRAFT_COMMIT).fetched $(WORDCRAFT_WORK)/licences.txt \
                      wordcraft/wordcraft.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  CARGO  $@ (WordCraft $(WORDCRAFT_COMMIT))"
	@mkdir -p $(dir $@)
	+@CARGO_HOME=$(WORDCRAFT_CARGO_HOME) $(KOVALEN_CARGO) rustc --quiet --release --locked --offline \
	    --manifest-path $(WORDCRAFT_SRC)/Cargo.toml --target-dir $(HERE)/$(WORDCRAFT_WORK)/target \
	    -p wordcraft-cli --bin wordcraft-cli -- -C link-arg=-Wl,-z,stack-size=$(WORDCRAFT_STACK)
	@cp $(WORDCRAFT_WORK)/target/x86_64-unknown-linux-musl/release/wordcraft-cli $@.new
	@$(KOVALEN_RUST_CHECK) $@.new $(KOVALEN_MUSL_LIBC)
	@mv -f $@.new $@

# The app's folder, made afresh each time so nothing old stays in it.
$(BUILD)/wordcraft.kapp: $(WORDCRAFT_PROGRAM) $(WORDCRAFT_WORK)/licences.txt wordcraft/app.conf \
                         wordcraft/selftest.md wordcraft/make_icon.py wordcraft/SOURCE.txt.in \
                         wordcraft/fetch_wordcraft.sh wordcraft/wordcraft.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@test -n "$(WORDCRAFT_SHA256)" || { echo "wordcraft.mk: no SHA256 in wordcraft/fetch_wordcraft.sh"; exit 1; }
	@find $(WORDCRAFT_DIR) -delete 2>/dev/null || true
	@mkdir -p $(WORDCRAFT_DIR)/licenses/fonts $(WORDCRAFT_DIR)/licenses/$(WORDCRAFT_OPTION_EXT)
	@cp wordcraft/app.conf $(WORDCRAFT_DIR)/app.conf
	@python3 wordcraft/make_icon.py $(WORDCRAFT_DIR)/icon.bmp
	@cp wordcraft/selftest.md $(WORDCRAFT_DIR)/selftest.md
	@strip --strip-debug -o $(WORDCRAFT_DIR)/wordcraft-cli $(WORDCRAFT_PROGRAM)
	@for f in LICENSE-MIT LICENSE-APACHE NOTICE; do \
	    cp $(WORDCRAFT_SRC)/$$f $(WORDCRAFT_DIR)/licenses/WordCraft-$$f.txt || exit 1; done
	@cp $(WORDCRAFT_SRC)/ATTRIBUTION.md $(WORDCRAFT_DIR)/licenses/WordCraft-ATTRIBUTION.md
	@cp $(WORDCRAFT_SRC)/assets/fonts/OFL-*.txt $(WORDCRAFT_DIR)/licenses/fonts/
	@test `ls $(WORDCRAFT_DIR)/licenses/fonts | wc -l` -eq 4 || \
	    { echo "wordcraft.mk: WordCraft's assets/fonts/ no longer has the four OFL texts"; exit 1; }
	@cp $(WORDCRAFT_WORK)/notices/crates.txt $(WORDCRAFT_DIR)/licenses/crates.txt
	@cp $(WORDCRAFT_WORK)/licences.txt $(WORDCRAFT_DIR)/licenses/crates-list.txt
	@src=`ls -d $(WORDCRAFT_CARGO_HOME)/registry/src/*/$(WORDCRAFT_OPTION_EXT) | head -n 1`; \
	    test -n "$$src" && test -f "$$src/Cargo.toml" || \
	        { echo "wordcraft.mk: no $(WORDCRAFT_OPTION_EXT) in the cargo home"; exit 1; }; \
	    cp -R "$$src/." $(WORDCRAFT_DIR)/licenses/$(WORDCRAFT_OPTION_EXT)/
	@$(KOVALEN_RUST_NOTICES) $(WORDCRAFT_DIR)/licenses
	@sed -e 's|@WORDCRAFT_COMMIT@|$(WORDCRAFT_COMMIT)|' -e 's|@WORDCRAFT_SHA256@|$(WORDCRAFT_SHA256)|' \
	     -e 's|@KOVALEN_COMMIT@|$(KOVALEN_COMMIT)|' -e 's|@MUSL_VERSION@|$(MUSL_VERSION)|' \
	     -e "s|@OPTION_EXT_SHA256@|`sed -n '/^name = \"option-ext\"/,/^checksum/s/^checksum = \"\(.*\)\"/\1/p' $(WORDCRAFT_SRC)/Cargo.lock`|" \
	     wordcraft/SOURCE.txt.in > $(WORDCRAFT_DIR)/licenses/SOURCE.txt
	@grep -q '@[A-Z0-9_]*@' $(WORDCRAFT_DIR)/licenses/SOURCE.txt && \
	    { echo "wordcraft.mk: SOURCE.txt has a field not filled in"; exit 1; } || true
	@chmod -R u+rwX,go+rX,go-w $(WORDCRAFT_DIR)
	@$(KOVALEN_MAKE_KAPP) $(WORDCRAFT_DIR) $@

wordcraft: $(BUILD)/wordcraft.kapp
	@ls -l $<

# Two runs, as tcc's: the app runner (every app's test: install, the
# selftest line, uninstall), then Kovalen's own WordCraft KTESTs, which
# install this package themselves (TEST_KAPPS puts it on the test disk).
test-wordcraft: $(BUILD)/wordcraft.kapp
	$(call test-run,wordcraft)
	$(MAKE) --no-print-directory -C $(KOVALEN) test-one KTEST=wordcraft_cli \
	    TEST_KAPPS="$(HERE)/$(BUILD)/wordcraft.kapp"
