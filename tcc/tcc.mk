# =============================================================================
# tcc.mk - the Tiny C Compiler (TinyCC with musl), included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make tcc          build/tcc.kapp, from the folder build/tcc/
#   make test-tcc     on Kovalen in QEMU: its self-test run installed by
#                     Kovalen's app test runner (tcc compiles
#                     selftest/hello.c), then Kovalen's KTEST
#                     tcc_installed_as_an_app_compiles_c_on_kovalen (what
#                     tcc makes runs only where the execution policy
#                     allows; `tcc -run` is refused by W^X)
#
# One fixed TinyCC commit (tcc/fetch_tcc.sh: commit id and SHA-256
# checked, kept in external/), unpacked twice and built by TinyCC's own
# configure and Makefile, no file changed:
#   build/tcc-host  for THIS machine, aimed at Kovalen's musl: it compiles
#                   TinyCC's runtime, libtcc1.a, which can't be made by
#                   the Kovalen tcc on this machine
#   build/tcc-src   the Kovalen program, with Kovalen's musl compiler, its
#                   paths where the app is installed (/InstalledApps/tcc).
#                   Its build runs one helper, c2str.exe, which must run
#                   HERE: it is compiled with this machine's gcc first.
#                   TinyCC's main() is renamed tcc_main in its object
#                   (objcopy), and tcc/src/kovalen_tcc_start.c's main()
#                   calls it with -static first: Kovalen runs static
#                   programs only.
# The app's folder: the compiler, musl's headers, libc.a and crt files,
# TinyCC's headers and libtcc1.a, licenses/ (TinyCC's COPYING, LGPL 2.1;
# SOURCE.txt, where the exact source is; musl's COPYRIGHT), the icon and
# selftest/hello.c. Nothing of TinyCC's source is in this repository.
# =============================================================================
TCC_COMMIT   := 79ba990875c3c316f8cd06672896063e38f40887
TCC_SHA256   := $(shell sed -n 's/^SHA256="\(.*\)"$$/\1/p' tcc/fetch_tcc.sh)
TCC_TARBALL  := external/tinycc-$(TCC_COMMIT).tar
TCC_SRC      := $(BUILD)/tcc-src
TCC_HOST     := $(BUILD)/tcc-host
TCC_PROGRAM  := $(BUILD)/tcc-program/tcc
TCC_APP      := /InstalledApps/tcc
TCC_DIR      := $(BUILD)/tcc
# Older SDKs (before KOVALEN_MUSL_SYSROOT) keep it here.
KOVALEN_MUSL_SYSROOT ?= $(KOVALEN_ROOT)/build/musl/sysroot
TCC_SYSROOT  := $(KOVALEN_MUSL_SYSROOT)
TCC_EMPTY_LIBS := libm.a libpthread.a librt.a libdl.a libutil.a libxnet.a libresolv.a libcrypt.a

$(TCC_TARBALL): tcc/fetch_tcc.sh
	@EXTERNAL_DIR=external tcc/fetch_tcc.sh
	@grep -q '^COMMIT="$(TCC_COMMIT)"' tcc/fetch_tcc.sh || \
	    { echo "tcc.mk: TCC_COMMIT is not tcc/fetch_tcc.sh's COMMIT"; exit 1; }
	@touch $@

$(TCC_SRC)/.unpacked $(TCC_HOST)/.unpacked: $(TCC_TARBALL)
	@echo "  TCC    unpack $(TCC_COMMIT) in $(dir $@)"
	@find $(dir $@) -delete 2>/dev/null || true
	@mkdir -p $(dir $@)
	@tar -xf $(TCC_TARBALL) -C $(dir $@) --strip-components=1
	@touch $@

$(TCC_HOST)/libtcc1.a: $(TCC_HOST)/.unpacked $(KOVALEN_MUSL_DEPS)
	@echo "  TCC    libtcc1.a (a tcc for this machine, aimed at musl)"
	@cd $(TCC_HOST) && \
	    ./configure --config-musl --enable-static --sysincludepaths=$(TCC_SYSROOT)/include:{B}/include \
	        --libpaths=$(TCC_SYSROOT)/lib:{B} --crtprefix=$(TCC_SYSROOT)/lib > build.log 2>&1 && \
	    $(MAKE) -s tcc libtcc1.a >> build.log 2>&1 || { tail -30 build.log; exit 1; }

$(TCC_PROGRAM): $(TCC_SRC)/.unpacked tcc/src/kovalen_tcc_start.c tcc/tcc.mk $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@ (TinyCC, its own configure and Makefile)"
	@mkdir -p $(dir $@)
	@cd $(TCC_SRC) && ./configure --cc="$(KOVALEN_MUSL_CC)" --config-musl --enable-static \
	        --prefix=$(TCC_APP) --tccdir=$(TCC_APP)/lib/tcc \
	        --sysincludepaths=$(TCC_APP)/include:{B}/include --libpaths=$(TCC_APP)/lib:{B} \
	        --crtprefix=$(TCC_APP)/lib --extra-cflags=-O2 > build.log 2>&1 && \
	    gcc -DC2STR conftest.c -o c2str.exe && \
	    $(MAKE) -s tcc.o libtcc.a GITHASH=no >> build.log 2>&1 || { tail -30 build.log; exit 1; }
	@objcopy --redefine-sym main=tcc_main $(TCC_SRC)/tcc.o $(TCC_SRC)/tcc-main.o
	@$(KOVALEN_MUSL_CC) -O2 -Wall -Wextra -Werror -c tcc/src/kovalen_tcc_start.c \
	    -o $(TCC_SRC)/kovalen_tcc_start.o
	@$(KOVALEN_MUSL_CC) -o $@ $(TCC_SRC)/kovalen_tcc_start.o $(TCC_SRC)/tcc-main.o \
	    $(TCC_SRC)/libtcc.a -lm

# The app's folder, made afresh each time so nothing old stays in it.
# libc.a and the start files go without debug data and without gcc's
# .note.gnu.property (CET hints): tcc does not merge those notes but
# strings every object's together, a 2 KB note block in which Kovalen's
# loader no longer looks for the Kovalen mark that crt1.o's .note.kovalen
# puts first.
$(BUILD)/tcc.kapp: $(TCC_PROGRAM) $(TCC_HOST)/libtcc1.a tcc/app.conf tcc/hello.c \
                   tcc/make_icon.py tcc/SOURCE.txt.in tcc/fetch_tcc.sh tcc/tcc.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@test -n "$(TCC_SHA256)" || { echo "tcc.mk: no SHA256 in tcc/fetch_tcc.sh"; exit 1; }
	@find $(TCC_DIR) -delete 2>/dev/null || true
	@mkdir -p $(TCC_DIR)/lib/tcc/include $(TCC_DIR)/licenses $(TCC_DIR)/selftest
	@cp tcc/app.conf $(TCC_DIR)/app.conf
	@python3 tcc/make_icon.py $(TCC_DIR)/icon.bmp
	@cp tcc/hello.c $(TCC_DIR)/selftest/hello.c
	@cp $(TCC_SRC)/COPYING $(TCC_DIR)/licenses/COPYING.txt
	@cp $(MUSL_COPYRIGHT) $(TCC_DIR)/licenses/musl-COPYRIGHT.txt
	@sed -e 's|@TCC_COMMIT@|$(TCC_COMMIT)|' -e 's|@TCC_SHA256@|$(TCC_SHA256)|' \
	     -e 's|@MUSL_VERSION@|$(MUSL_VERSION)|' -e 's|@KOVALEN_COMMIT@|$(KOVALEN_COMMIT)|' \
	     tcc/SOURCE.txt.in > $(TCC_DIR)/licenses/SOURCE.txt
	@strip --strip-debug -o $(TCC_DIR)/tcc $(TCC_PROGRAM)
	@cp -R $(TCC_SYSROOT)/include $(TCC_DIR)/include
	@strip --strip-debug --remove-section=.note.gnu.property \
	    -o $(TCC_DIR)/lib/libc.a $(TCC_SYSROOT)/lib/libc.a
	@for o in crt1.o crti.o crtn.o; do \
	    objcopy --remove-section=.note.gnu.property $(TCC_SYSROOT)/lib/$$o \
	        $(TCC_DIR)/lib/$$o || exit 1; done
	@cp $(addprefix $(TCC_SYSROOT)/lib/,$(TCC_EMPTY_LIBS)) $(TCC_DIR)/lib/
	@cp $(TCC_SRC)/include/*.h $(TCC_DIR)/lib/tcc/include/
	@cp $(TCC_HOST)/libtcc1.a $(TCC_DIR)/lib/tcc/
	@chmod -R u+rwX,go+rX,go-w $(TCC_DIR)
	@$(KOVALEN_MAKE_KAPP) $(TCC_DIR) $@

tcc: $(BUILD)/tcc.kapp
	@ls -l $<

# Two runs: the app runner (every app's test) and Kovalen's own TinyCC
# KTEST, both with this tcc.kapp on the test disk.
test-tcc: $(BUILD)/tcc.kapp
	$(call test-run,tcc)
	$(MAKE) --no-print-directory -C $(KOVALEN) test-one \
	    KTEST=tcc_installed_as_an_app_compiles_c_on_kovalen TEST_KAPPS="$(HERE)/$(BUILD)/tcc.kapp"
