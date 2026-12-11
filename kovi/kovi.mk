# =============================================================================
# kovi.mk - Kovi's Quest (kovi/; kovi/src/kovi.h has the parts), included
# by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make kovi        build/kovi.kapp, from the folder build/kovi/:
#                      app.conf, kovi (the program, stripped), icon.bmp,
#                      licenses/musl.txt
#   make test-kovi   its self-test (kovi --selftest) run installed, in
#                    QEMU on Kovalen, by Kovalen's app test runner
#
# A musl program with the bridge (libkovalen-musl.a: the window and sound).
# =============================================================================
KOVI_SOURCES := $(sort $(wildcard kovi/src/*.c))
KOVI_DIR     := $(BUILD)/kovi
KOVI_PROGRAM := $(BUILD)/kovi-program/kovi

$(KOVI_PROGRAM): $(KOVI_SOURCES) kovi/src/kovi.h kovi/kovi.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@ (with the bridge)"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ $(KOVI_SOURCES) $(KOVALEN_MUSL_LIBS) -lm

$(BUILD)/kovi.kapp: $(KOVI_PROGRAM) kovi/app.conf kovi/make_icon.py kovi/kovi.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(KOVI_DIR) -delete 2>/dev/null || true
	@mkdir -p $(KOVI_DIR)/licenses
	@cp kovi/app.conf $(KOVI_DIR)/app.conf
	@strip -o $(KOVI_DIR)/kovi $(KOVI_PROGRAM)
	@python3 kovi/make_icon.py $(KOVI_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(KOVI_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(KOVI_DIR) $@

kovi: $(BUILD)/kovi.kapp
	@ls -l $<

test-kovi: $(BUILD)/kovi.kapp
	$(call test-run,kovi)
