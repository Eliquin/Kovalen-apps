# =============================================================================
# tetris.mk - Tetris (tetris/; tetris.c has what it does),
# included by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make tetris       build/tetris.kapp, from the folder build/tetris/:
#                         app.conf, tetris (the program, stripped), icon.bmp,
#                         licenses/musl.txt
#   make test-tetris  its self-test (tetris --selftest) run installed, in
#                       QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
TETRIS_DIR     := $(BUILD)/tetris
TETRIS_PROGRAM := $(BUILD)/tetris-program/tetris

$(TETRIS_PROGRAM): tetris/src/tetris.c tetris/tetris.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ tetris/src/tetris.c $(KOVALEN_MUSL_LIBS)

$(BUILD)/tetris.kapp: $(TETRIS_PROGRAM) tetris/app.conf tetris/make_icon.py tetris/tetris.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(TETRIS_DIR) -delete 2>/dev/null || true
	@mkdir -p $(TETRIS_DIR)/licenses
	@cp tetris/app.conf $(TETRIS_DIR)/app.conf
	@strip -o $(TETRIS_DIR)/tetris $(TETRIS_PROGRAM)
	@python3 tetris/make_icon.py $(TETRIS_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(TETRIS_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(TETRIS_DIR) $@

tetris: $(BUILD)/tetris.kapp
	@ls -l $<

test-tetris: $(BUILD)/tetris.kapp
	$(call test-run,tetris)
