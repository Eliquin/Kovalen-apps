# =============================================================================
# rally.mk - Paddle Rally (rally/; rally.c has what it does), included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make rally        build/rally.kapp, from the folder build/rally/:
#                       app.conf, rally (the program, stripped), icon.bmp,
#                       licenses/musl.txt
#   make test-rally   its self-test (rally --selftest) run installed, in
#                     QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
RALLY_DIR     := $(BUILD)/rally
RALLY_PROGRAM := $(BUILD)/rally-program/rally

$(RALLY_PROGRAM): rally/src/rally.c rally/rally.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ rally/src/rally.c $(KOVALEN_MUSL_LIBS) -lm

$(BUILD)/rally.kapp: $(RALLY_PROGRAM) rally/app.conf rally/make_icon.py rally/rally.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(RALLY_DIR) -delete 2>/dev/null || true
	@mkdir -p $(RALLY_DIR)/licenses
	@cp rally/app.conf $(RALLY_DIR)/app.conf
	@strip -o $(RALLY_DIR)/rally $(RALLY_PROGRAM)
	@python3 rally/make_icon.py $(RALLY_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(RALLY_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(RALLY_DIR) $@

rally: $(BUILD)/rally.kapp
	@ls -l $<

test-rally: $(BUILD)/rally.kapp
	$(call test-run,rally)
