# =============================================================================
# chomp.mk - Chomp (chomp/; chomp.c has what it does), included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make chomp        build/chomp.kapp, from the folder build/chomp/:
#                       app.conf, chomp (the program, stripped), icon.bmp,
#                       licenses/musl.txt
#   make test-chomp   its self-test (chomp --selftest) run installed, in
#                     QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
CHOMP_DIR     := $(BUILD)/chomp
CHOMP_PROGRAM := $(BUILD)/chomp-program/chomp

$(CHOMP_PROGRAM): chomp/src/chomp.c chomp/chomp.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ chomp/src/chomp.c $(KOVALEN_MUSL_LIBS)

$(BUILD)/chomp.kapp: $(CHOMP_PROGRAM) chomp/app.conf chomp/make_icon.py chomp/chomp.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(CHOMP_DIR) -delete 2>/dev/null || true
	@mkdir -p $(CHOMP_DIR)/licenses
	@cp chomp/app.conf $(CHOMP_DIR)/app.conf
	@strip -o $(CHOMP_DIR)/chomp $(CHOMP_PROGRAM)
	@python3 chomp/make_icon.py $(CHOMP_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(CHOMP_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(CHOMP_DIR) $@

chomp: $(BUILD)/chomp.kapp
	@ls -l $<

test-chomp: $(BUILD)/chomp.kapp
	$(call test-run,chomp)
