# =============================================================================
# invaders.mk - Space Invaders (invaders/; invaders.c has what it does),
# included by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make invaders       build/invaders.kapp, from the folder build/invaders/:
#                         app.conf, invaders (the program, stripped), icon.bmp,
#                         licenses/musl.txt
#   make test-invaders  its self-test (invaders --selftest) run installed, in
#                       QEMU on Kovalen, by Kovalen's app test runner
#
# A plain musl program: the terminal only, no window, no bridge calls.
# =============================================================================
INVADERS_DIR     := $(BUILD)/invaders
INVADERS_PROGRAM := $(BUILD)/invaders-program/invaders

$(INVADERS_PROGRAM): invaders/src/invaders.c invaders/invaders.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ invaders/src/invaders.c $(KOVALEN_MUSL_LIBS)

$(BUILD)/invaders.kapp: $(INVADERS_PROGRAM) invaders/app.conf invaders/make_icon.py invaders/invaders.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(INVADERS_DIR) -delete 2>/dev/null || true
	@mkdir -p $(INVADERS_DIR)/licenses
	@cp invaders/app.conf $(INVADERS_DIR)/app.conf
	@strip -o $(INVADERS_DIR)/invaders $(INVADERS_PROGRAM)
	@python3 invaders/make_icon.py $(INVADERS_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(INVADERS_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(INVADERS_DIR) $@

invaders: $(BUILD)/invaders.kapp
	@ls -l $<

test-invaders: $(BUILD)/invaders.kapp
	$(call test-run,invaders)
