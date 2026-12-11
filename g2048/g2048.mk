# =============================================================================
# g2048.mk - 2048 (g2048/; g2048.c has what it does), included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make g2048        build/g2048.kapp, from the folder build/g2048/:
#                       app.conf, g2048 (the program, stripped), icon.bmp,
#                       licenses/musl.txt
#   make test-g2048   its self-test (g2048 --selftest) run installed, in
#                     QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
G2048_DIR     := $(BUILD)/g2048
G2048_PROGRAM := $(BUILD)/g2048-program/g2048

$(G2048_PROGRAM): g2048/src/g2048.c g2048/g2048.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ g2048/src/g2048.c $(KOVALEN_MUSL_LIBS)

$(BUILD)/g2048.kapp: $(G2048_PROGRAM) g2048/app.conf g2048/make_icon.py g2048/g2048.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(G2048_DIR) -delete 2>/dev/null || true
	@mkdir -p $(G2048_DIR)/licenses
	@cp g2048/app.conf $(G2048_DIR)/app.conf
	@strip -o $(G2048_DIR)/g2048 $(G2048_PROGRAM)
	@python3 g2048/make_icon.py $(G2048_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(G2048_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(G2048_DIR) $@

g2048: $(BUILD)/g2048.kapp
	@ls -l $<

test-g2048: $(BUILD)/g2048.kapp
	$(call test-run,g2048)
