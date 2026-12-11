# =============================================================================
# chess.mk - Chess (chess/; chess/src/chess.h has the parts), included
# by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make chess        build/chess.kapp, from the folder build/chess/:
#                      app.conf, chess (the program, stripped), icon.bmp,
#                      licenses/musl.txt
#   make host-test-chess  the rules and the engine on the host, with
#                    ASan and UBSan (no Kovalen needed)
#   make test-chess   its self-test (chess --selftest) run installed, in
#                    QEMU on Kovalen, by Kovalen's app test runner
#
# A musl program with the bridge (libkovalen-musl.a: the window and sound).
# =============================================================================
CHESS_SOURCES := $(sort $(wildcard chess/src/*.c))
CHESS_DIR     := $(BUILD)/chess
CHESS_PROGRAM := $(BUILD)/chess-program/chess

$(CHESS_PROGRAM): $(CHESS_SOURCES) chess/src/chess.h chess/src/art.h chess/chess.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@ (with the bridge)"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ $(CHESS_SOURCES) $(KOVALEN_MUSL_LIBS) -lm

$(BUILD)/chess.kapp: $(CHESS_PROGRAM) chess/app.conf chess/make_icon.py chess/chess.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(CHESS_DIR) -delete 2>/dev/null || true
	@mkdir -p $(CHESS_DIR)/licenses
	@cp chess/app.conf $(CHESS_DIR)/app.conf
	@strip -o $(CHESS_DIR)/chess $(CHESS_PROGRAM)
	@python3 chess/make_icon.py $(CHESS_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(CHESS_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(CHESS_DIR) $@

chess: $(BUILD)/chess.kapp
	@ls -l $<

test-chess: $(BUILD)/chess.kapp
	$(call test-run,chess)

# The rules, the engine and their self-test use only the C library: run
# them on the host under the sanitizers, as Kovalen's host checks do.
CHESS_HOST := $(BUILD)/chess-host/selftest
$(CHESS_HOST): chess/src/rules.c chess/src/engine.c chess/src/selftest.c chess/src/chess.h chess/host_main.c
	@mkdir -p $(dir $@)
	@cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -Ichess/src -o $@ chess/src/rules.c chess/src/engine.c \
	    chess/src/selftest.c chess/host_main.c

host-test-chess: $(CHESS_HOST)
	$(CHESS_HOST)
.PHONY: host-test-chess
