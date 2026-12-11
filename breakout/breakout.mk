# =============================================================================
# breakout.mk - Breakout (breakout/; breakout.c has what it does),
# included by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make breakout       build/breakout.kapp, from the folder build/breakout/:
#                         app.conf, breakout (the program, stripped), icon.bmp,
#                         licenses/musl.txt
#   make test-breakout  its self-test (breakout --selftest) run installed, in
#                       QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
BREAKOUT_DIR     := $(BUILD)/breakout
BREAKOUT_PROGRAM := $(BUILD)/breakout-program/breakout

$(BREAKOUT_PROGRAM): breakout/src/breakout.c breakout/breakout.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ breakout/src/breakout.c $(KOVALEN_MUSL_LIBS)

$(BUILD)/breakout.kapp: $(BREAKOUT_PROGRAM) breakout/app.conf breakout/make_icon.py breakout/breakout.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(BREAKOUT_DIR) -delete 2>/dev/null || true
	@mkdir -p $(BREAKOUT_DIR)/licenses
	@cp breakout/app.conf $(BREAKOUT_DIR)/app.conf
	@strip -o $(BREAKOUT_DIR)/breakout $(BREAKOUT_PROGRAM)
	@python3 breakout/make_icon.py $(BREAKOUT_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(BREAKOUT_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(BREAKOUT_DIR) $@

breakout: $(BUILD)/breakout.kapp
	@ls -l $<

test-breakout: $(BUILD)/breakout.kapp
	$(call test-run,breakout)
