# =============================================================================
# lightsout.mk - Lights Out (lightsout/; lightsout.c has what it does), included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make lightsout        build/lightsout.kapp, from the folder build/lightsout/:
#                       app.conf, lightsout (the program, stripped), icon.bmp,
#                       licenses/musl.txt
#   make test-lightsout   its self-test (lightsout --selftest) run installed, in
#                     QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
LIGHTSOUT_DIR     := $(BUILD)/lightsout
LIGHTSOUT_PROGRAM := $(BUILD)/lightsout-program/lightsout

$(LIGHTSOUT_PROGRAM): lightsout/src/lightsout.c lightsout/lightsout.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ lightsout/src/lightsout.c $(KOVALEN_MUSL_LIBS)

$(BUILD)/lightsout.kapp: $(LIGHTSOUT_PROGRAM) lightsout/app.conf lightsout/make_icon.py lightsout/lightsout.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(LIGHTSOUT_DIR) -delete 2>/dev/null || true
	@mkdir -p $(LIGHTSOUT_DIR)/licenses
	@cp lightsout/app.conf $(LIGHTSOUT_DIR)/app.conf
	@strip -o $(LIGHTSOUT_DIR)/lightsout $(LIGHTSOUT_PROGRAM)
	@python3 lightsout/make_icon.py $(LIGHTSOUT_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(LIGHTSOUT_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(LIGHTSOUT_DIR) $@

lightsout: $(BUILD)/lightsout.kapp
	@ls -l $<

test-lightsout: $(BUILD)/lightsout.kapp
	$(call test-run,lightsout)
