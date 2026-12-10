# =============================================================================
# snake.mk - Snake (snake/; snake.c has what it does), included by the top
# GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make snake        build/snake.kapp, from the folder build/snake/:
#                       app.conf, snake (the program, stripped), icon.bmp,
#                       licenses/musl.txt
#   make test-snake   its self-test (snake --selftest) run installed, in
#                     QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
SNAKE_DIR     := $(BUILD)/snake
SNAKE_PROGRAM := $(BUILD)/snake-program/snake

$(SNAKE_PROGRAM): snake/src/snake.c snake/snake.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ snake/src/snake.c $(KOVALEN_MUSL_LIBS)

$(BUILD)/snake.kapp: $(SNAKE_PROGRAM) snake/app.conf snake/make_icon.py snake/snake.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(SNAKE_DIR) -delete 2>/dev/null || true
	@mkdir -p $(SNAKE_DIR)/licenses
	@cp snake/app.conf $(SNAKE_DIR)/app.conf
	@strip -o $(SNAKE_DIR)/snake $(SNAKE_PROGRAM)
	@python3 snake/make_icon.py $(SNAKE_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(SNAKE_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(SNAKE_DIR) $@

snake: $(BUILD)/snake.kapp
	@ls -l $<

test-snake: $(BUILD)/snake.kapp
	$(call test-run,snake)
