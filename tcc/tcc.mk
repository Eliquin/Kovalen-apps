# =============================================================================
# tcc.mk - the Tiny C Compiler (TinyCC with musl), included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make tcc          build/tcc.kapp, from the folder build/tcc/
#   make test-tcc     its self-test, run installed on Kovalen in QEMU by
#                     Kovalen's app test runner: tcc compiles
#                     selftest/hello.c (musl's headers) to /dev/null
#
# TinyCC is built by Kovalen's own rules (`make tcc-kapp` there: one fixed
# commit, fetched and checked by its tools/fetch_tcc.sh, built unchanged,
# with musl's headers, libc.a and TinyCC's libtcc1.a beside the compiler,
# and its licences/ with LGPL 2.1, musl's COPYRIGHT and SOURCE.txt).
# Nothing of TinyCC's source is in this repository. Here the folder is
# copied, given this app.conf (icon, requires, selftest), the icon and
# selftest/hello.c, and packed again. (Kovalen's start code puts -static
# before every argument, so `tcc -v` and `tcc -h` exit 1: no use as a test.)
# =============================================================================
TCC_FROM := $(KOVALEN)/build/musl/tcc-app
TCC_DIR  := $(BUILD)/tcc

.PHONY: tcc-kovalen
tcc-kovalen:
	@$(MAKE) --no-print-directory -C $(KOVALEN) tcc-kapp

$(BUILD)/tcc.kapp: tcc-kovalen tcc/app.conf tcc/hello.c tcc/make_icon.py tcc/tcc.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(TCC_DIR) -delete 2>/dev/null || true
	@mkdir -p $(BUILD)
	@cp -R $(TCC_FROM) $(TCC_DIR)
	@cp tcc/app.conf $(TCC_DIR)/app.conf
	@mkdir -p $(TCC_DIR)/selftest && cp tcc/hello.c $(TCC_DIR)/selftest/hello.c
	@python3 tcc/make_icon.py $(TCC_DIR)/icon.bmp
	@$(KOVALEN_MAKE_KAPP) $(TCC_DIR) $@

tcc: $(BUILD)/tcc.kapp
	@ls -l $<

test-tcc: $(BUILD)/tcc.kapp
	$(call test-run,tcc)
