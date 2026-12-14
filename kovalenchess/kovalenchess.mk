# =============================================================================
# kovalenchess.mk - KovalenChess (kovalenchess/; the rules of the cards are
# in kovalenchess/src/cards.h), included by the top GNUmakefile after
# Kovalen's build/app-sdk.mk.
#
#   make kovalenchess        build/kovalenchess.kapp, from the folder
#                            build/kovalenchess/: app.conf, kovalenchess
#                            (the program, stripped), icon.bmp,
#                            licenses/musl.txt
#   make host-test-kovalenchess  the rules, the cards and both engines on
#                            the host, with ASan and UBSan (no Kovalen needed)
#   make test-kovalenchess   its self-test (kovalenchess --selftest) run
#                            installed, in QEMU on Kovalen, by Kovalen's
#                            app test runner
#
# A musl program with the bridge (libkovalen-musl.a: the window and sound).
# =============================================================================
KCHESS_SOURCES := $(sort $(wildcard kovalenchess/src/*.c))
KCHESS_HEADERS := $(wildcard kovalenchess/src/*.h)
KCHESS_DIR     := $(BUILD)/kovalenchess
KCHESS_PROGRAM := $(BUILD)/kovalenchess-program/kovalenchess

$(KCHESS_PROGRAM): $(KCHESS_SOURCES) $(KCHESS_HEADERS) kovalenchess/kovalenchess.mk $(SDK_MK) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@ (with the bridge)"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) \
	    -o $@ $(KCHESS_SOURCES) $(KOVALEN_MUSL_LIBS) -lm

$(BUILD)/kovalenchess.kapp: $(KCHESS_PROGRAM) kovalenchess/app.conf kovalenchess/make_icon.py kovalenchess/kovalenchess.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(KCHESS_DIR) -delete 2>/dev/null || true
	@mkdir -p $(KCHESS_DIR)/licenses
	@cp kovalenchess/app.conf $(KCHESS_DIR)/app.conf
	@strip -o $(KCHESS_DIR)/kovalenchess $(KCHESS_PROGRAM)
	@python3 kovalenchess/make_icon.py $(KCHESS_DIR)/icon.bmp
	@cp $(MUSL_COPYRIGHT) $(KCHESS_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(KCHESS_DIR) $@

kovalenchess: $(BUILD)/kovalenchess.kapp
	@ls -l $<

test-kovalenchess: $(BUILD)/kovalenchess.kapp
	$(call test-run,kovalenchess)

# The rules, the cards, the engines and their self-tests use only the C
# library: run them on the host under the sanitizers.
KCHESS_HOST_SOURCES := $(addprefix kovalenchess/src/,rules.c engine.c selftest.c cards.c kengine.c kselftest.c)
KCHESS_HOST := $(BUILD)/kovalenchess-host/selftest
$(KCHESS_HOST): $(KCHESS_HOST_SOURCES) $(KCHESS_HEADERS) kovalenchess/host_main.c
	@mkdir -p $(dir $@)
	@cc -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
	    -fno-sanitize-recover=all -Ikovalenchess/src -o $@ $(KCHESS_HOST_SOURCES) kovalenchess/host_main.c

host-test-kovalenchess: $(KCHESS_HOST)
	$(KCHESS_HOST)
.PHONY: host-test-kovalenchess
