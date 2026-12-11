# =============================================================================
# tankfort.mk - Tank Fort (tankfort/; tankfort/src/tankfort.h has the
# parts), included
# by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make tankfort        build/tankfort.kapp, from the folder build/tankfort/:
#                      app.conf, tankfort (the program, stripped), icon.bmp,
#                      licenses/musl.txt
#   make test-tankfort   its self-test (tankfort --selftest) run installed, in
#                    QEMU on Kovalen, by Kovalen's app test runner
#
# A musl program with the bridge (libkovalen-musl.a: the window and sound).
# =============================================================================
TANKFORT_SOURCES := $(sort $(wildcard tankfort/src/*.c))
TANKFORT_DIR     := $(BUILD)/tankfort
TANKFORT_PROGRAM := $(BUILD)/tankfort-program/tankfort

$(TANKFORT_PROGRAM): $(TANKFORT_SOURCES) tankfort/src/tankfort.h tankfort/tankfort.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@ (with the bridge)"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ $(TANKFORT_SOURCES) $(KOVALEN_MUSL_LIBS) -lm

$(BUILD)/tankfort.kapp: $(TANKFORT_PROGRAM) tankfort/app.conf tankfort/make_icon.py tankfort/tankfort.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(TANKFORT_DIR) -delete 2>/dev/null || true
	@mkdir -p $(TANKFORT_DIR)/licenses
	@cp tankfort/app.conf $(TANKFORT_DIR)/app.conf
	@strip -o $(TANKFORT_DIR)/tankfort $(TANKFORT_PROGRAM)
	@python3 tankfort/make_icon.py $(TANKFORT_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(TANKFORT_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(TANKFORT_DIR) $@

tankfort: $(BUILD)/tankfort.kapp
	@ls -l $<

test-tankfort: $(BUILD)/tankfort.kapp
	$(call test-run,tankfort)
