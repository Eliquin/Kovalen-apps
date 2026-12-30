# =============================================================================
# video.mk - the Video Player (video/; main.c has what it does), included
# by the top GNUmakefile after Kovalen's build/app-sdk.mk.
#
#   make video        build/video.kapp, from the folder build/video/:
#                       app.conf, video (the program, stripped), icon.bmp,
#                       defaults/video.conf (its default settings, for
#                       reading: they are built into the program),
#                       licenses/ (FFmpeg's, dav1d's and musl's notices,
#                       SOURCE.txt: where their exact source is)
#   make test-video   its self-test (video --selftest) run installed, on
#                     Kovalen's desktop in QEMU, by Kovalen's app test runner
#
# A musl program linked statically with FFmpeg's libraries and the bridge
# (libkovalen-musl.a: the window, drawing and sound), with an 8 MiB main
# stack like avtest's.
# =============================================================================
VIDEO_SOURCES := $(sort $(wildcard video/src/*.c))
VIDEO_DIR     := $(BUILD)/video
VIDEO_PROGRAM := $(BUILD)/video-program/video

$(VIDEO_PROGRAM): $(VIDEO_SOURCES) video/src/video.h video/video.mk $(SDK_MK) \
                  $(FFMPEG_DEPS) $(KOVALEN_MUSL_DEPS)
	@echo "  MUSLCC $@ (FFmpeg $(FFMPEG_VERSION), dav1d $(DAV1D_VERSION), with the bridge)"
	@mkdir -p $(dir $@)
	@$(KOVALEN_MUSL_CC) -O2 -g -Wall -Wextra -Werror $(KOVALEN_MUSL_CFLAGS) $(FFMPEG_CFLAGS) \
	    -Wl,-z,stack-size=8388608 -o $@ $(VIDEO_SOURCES) $(FFMPEG_LIBS) $(KOVALEN_MUSL_LIBS)

# The app's folder, made afresh each time so nothing old stays in it.
$(BUILD)/video.kapp: $(VIDEO_PROGRAM) video/app.conf video/video.conf video/make_icon.py \
                     video/SOURCE.txt.in video/video.mk $(SDK_MK)
	@echo "  KAPP   $@"
	@find $(VIDEO_DIR) -delete 2>/dev/null || true
	@mkdir -p $(VIDEO_DIR)/defaults $(VIDEO_DIR)/licenses
	@cp video/app.conf $(VIDEO_DIR)/app.conf
	@strip -o $(VIDEO_DIR)/video $(VIDEO_PROGRAM)
	@python3 video/make_icon.py $(VIDEO_DIR)/icon.bmp
	@cp video/video.conf $(VIDEO_DIR)/defaults/video.conf
	@sed -e 's|@FFMPEG_VERSION@|$(FFMPEG_VERSION)|g' -e 's|@FFMPEG_SHA256@|$(FFMPEG_SHA256)|g' \
	     -e 's|@DAV1D_VERSION@|$(DAV1D_VERSION)|g' -e 's|@DAV1D_SHA256@|$(DAV1D_SHA256)|g' \
	     -e 's|@KOVALEN_COMMIT@|$(KOVALEN_COMMIT)|g' \
	     video/SOURCE.txt.in > $(VIDEO_DIR)/licenses/SOURCE.txt
	@cp $(FFMPEG_LICENSE) $(VIDEO_DIR)/licenses/ffmpeg-LICENSE.md
	@cp $(FFMPEG_LGPL) $(VIDEO_DIR)/licenses/ffmpeg-COPYING.LGPLv2.1
	@cp $(DAV1D_COPYING) $(VIDEO_DIR)/licenses/dav1d.txt
	@cp $(MUSL_COPYRIGHT) $(VIDEO_DIR)/licenses/musl.txt
	@$(KOVALEN_MAKE_KAPP) $(VIDEO_DIR) $@

video: $(BUILD)/video.kapp
	@ls -l $<

# The long clips for the seek and sync checks (selftest.c, 3b): 14 s of
# H.264 and AAC, a keyframe every second, as Matroska and as an MPEG
# transport stream, made with the build machine's ffmpeg (test data only,
# never in the package or in git; Kovalen's test runner puts them in
# Kovalen/extapps beside the .kapp). Without ffmpeg the run stops: the
# checks need them.
VIDEO_LONG := $(BUILD)/video-test/sync.mkv $(BUILD)/video-test/sync.ts
VIDEO_LONG_ARGS := -hide_banner -loglevel error -y \
	-f lavfi -i testsrc2=size=320x240:rate=25:duration=14 \
	-f lavfi -i sine=frequency=440:sample_rate=48000:duration=14 \
	-c:v libx264 -preset veryfast -g 25 -keyint_min 25 -sc_threshold 0 -bf 2 -pix_fmt yuv420p \
	-c:a aac -b:a 96k -ac 2

$(BUILD)/video-test/sync.%:
	@mkdir -p $(dir $@)
	@command -v ffmpeg >/dev/null || { echo "video: ffmpeg is needed for the test's clips"; exit 1; }
	ffmpeg $(VIDEO_LONG_ARGS) $@

# The resume clips (selftest.c, check_resume; the window's cost, AUDIT.md):
# 150 s of H.264 with x264's own group of pictures (a keyframe every 10 s,
# B pictures) and AAC, 640x360 - a film's structure, small - as Matroska,
# and the same streams copied into MP4 (whose index counts decode times).
VIDEO_RESUME := $(BUILD)/video-test/resume.mkv $(BUILD)/video-test/resume.mp4
VIDEO_RESUME_ARGS := -hide_banner -loglevel error -y \
	-f lavfi -i testsrc2=size=640x360:rate=25:duration=150 \
	-f lavfi -i sine=frequency=440:sample_rate=48000:duration=150 \
	-c:v libx264 -preset veryfast -bf 3 -pix_fmt yuv420p -c:a aac -b:a 96k -ac 2

$(BUILD)/video-test/resume.mkv:
	@mkdir -p $(dir $@)
	@command -v ffmpeg >/dev/null || { echo "video: ffmpeg is needed for the test's clips"; exit 1; }
	ffmpeg $(VIDEO_RESUME_ARGS) $@

$(BUILD)/video-test/resume.mp4: $(BUILD)/video-test/resume.mkv
	ffmpeg -hide_banner -loglevel error -y -i $< -c copy $@

test-video: $(BUILD)/video.kapp $(VIDEO_LONG) $(VIDEO_RESUME)
	$(MAKE) --no-print-directory -C $(KOVALEN) test-one KTEST=app_packages \
	    TEST_KAPPS="$(HERE)/$(BUILD)/video.kapp $(addprefix $(HERE)/,$(VIDEO_LONG) $(VIDEO_RESUME))"

# -----------------------------------------------------------------------------
# Host fuzzing of the player's text from outside (video/fuzz/fuzz_text.c):
# .srt files, subtitle tracks' text, file names and the typed Go to time.
# Built with gcc (or clang), AddressSanitizer and UBSan, and Kovalen's own
# coverage fuzzer driver (tools/fuzz/driver.c: libFuzzer's entry point,
# without needing its runtime). subs.c and playlist.c use only the C
# library, so they run here as they do on Kovalen.
#
#   make fuzz-video-quick   a few seconds, a fixed seed (repeatable)
#   make fuzz-video         FUZZ_TIME seconds (default 300)
#
# Seeds are written by make (nothing binary in git): the first byte picks
# the target (0 .srt, 1 ASS text, 2 plain text, 3 file names, 4 a time,
# 5 the clean-up of outside text shown: titles, languages, chapters,
# 6 an .m3u playlist).
# Crashes land in build/fuzz/crashes/video-text; replay one by giving it
# to build/fuzz/fuzz-video-text as an argument.
# -----------------------------------------------------------------------------
FUZZ_VIDEO_CC   ?= gcc
FUZZ_TIME       ?= 300
FUZZ_VIDEO_BIN  := $(BUILD)/fuzz/fuzz-video-text
FUZZ_VIDEO_SEED := $(BUILD)/fuzz/seeds-video
FUZZ_VIDEO_SAN  := -fsanitize=address,undefined -fno-sanitize-recover=all
FUZZ_VIDEO_COV  := $(if $(findstring clang,$(shell $(FUZZ_VIDEO_CC) --version 2>/dev/null | head -n 1)),\
                     -fsanitize-coverage=trace-pc-guard,-fsanitize-coverage=trace-pc)
FUZZ_VIDEO_INC  := $(FFMPEG_CFLAGS) -idirafter $(KOVALEN)/user/include -idirafter $(KOVALEN)/user \
                   -idirafter $(KOVALEN)/src

$(BUILD)/fuzz/obj/video-driver.o: $(KOVALEN)/tools/fuzz/driver.c video/video.mk
	@mkdir -p $(dir $@)
	@$(FUZZ_VIDEO_CC) -g -O1 -std=gnu11 -D_GNU_SOURCE $(FUZZ_VIDEO_SAN) -c $< -o $@

$(FUZZ_VIDEO_BIN): video/fuzz/fuzz_text.c video/src/subs.c video/src/playlist.c video/src/video.h \
                   video/src/ui.h $(BUILD)/fuzz/obj/video-driver.o video/video.mk
	@echo "  CC     $@ (host, sanitizers)"
	@mkdir -p $(dir $@)
	@$(FUZZ_VIDEO_CC) -g -O1 -std=gnu11 -D_GNU_SOURCE $(FUZZ_VIDEO_SAN) -Wall -Wextra -Werror \
	    $(FUZZ_VIDEO_INC) -c video/fuzz/fuzz_text.c -o $(BUILD)/fuzz/obj/video-fuzz_text.o
	@$(FUZZ_VIDEO_CC) -g -O1 -std=gnu11 $(FUZZ_VIDEO_SAN) $(FUZZ_VIDEO_COV) -Wall -Wextra \
	    -Werror $(FUZZ_VIDEO_INC) video/src/subs.c video/src/playlist.c \
	    $(BUILD)/fuzz/obj/video-fuzz_text.o $(BUILD)/fuzz/obj/video-driver.o -lm -o $@

$(FUZZ_VIDEO_SEED)/.made: video/video.mk
	@mkdir -p $(dir $@)
	@printf '\0001\n00:00:01,000 --> 00:00:02,500\n<i>Hello</i> {\\an8}there\n\n2\n00:00:03.000 --> 00:00:04,000\r\nTwo\r\nlines\r\n\r\n' > $(dir $@)srt-utf8
	@printf '\000\357\273\2771\n01:02:03,4 --> 01:02:04,56789\nSch\366n, caf\351\n\n' > $(dir $@)srt-latin1-bom
	@printf '\000999999:59:59,999 --> 00:00:00,000\n\n-->\n\n00:61:00,000 --> 1:2:3\nx\n' > $(dir $@)srt-odd
	@printf '\000[Script Info]\nScriptType: v4.00+\n[Events]\nFormat: Layer, Start, End, Style, Text\nDialogue: 0,0:00:01.50,0:00:03.00,Default,{\\i1}Hi,{\\b1} there\\Nnext\nComment: 0,0:00:00.00,0:00:01.00,x,no\nDialogue: 0,99999:59:59.999,1:2:3,,bad\n' > $(dir $@)ass-file
	@printf '\0010,0,Default,,0,0,0,,{\\i1}Hi{\\i0}\\Nnext line\\hspace' > $(dir $@)ass
	@printf '\002<b>bold</b> & <font color="red">red</font>\nline' > $(dir $@)plain
	@printf '\003/home/kovi/Videos/Episode 10.mkv' > $(dir $@)name
	@printf '\003.hidden/film.2.of.3.mp4' > $(dir $@)name-dots
	@printf '\0041:05:30' > $(dir $@)time
	@printf '\004 90s' > $(dir $@)time-s
	@printf '\0041e308:1e308:5' > $(dir $@)time-huge
	@printf '\005Title\001\177 caf\303\251 \300\257 \355\240\200 \364\220\200\200 cut\342\202' > $(dir $@)fix
	@printf '\006#EXTM3U\n#EXTINF:12,One\nSeason 1/E01.mkv\r\n/disk/Films/Two.mp4\nfile:///disk/My%%20Films/Three.mkv\nhttp://example.com/a.mkv\n\n# c\n' > $(dir $@)m3u
	@printf '\006\357\273\277C:\\Videos\\x.avi\nfile://otherhost/x.mkv\nfile:///x%%00y\nrtsp://h/s\n/caf\351.mkv\n' > $(dir $@)m3u-odd
	@touch $@

fuzz-video-quick: $(FUZZ_VIDEO_BIN) $(FUZZ_VIDEO_SEED)/.made
	@mkdir -p $(BUILD)/fuzz/crashes/video-text
	@echo "  FUZZ   the Video Player's text (quick)"
	@$(FUZZ_VIDEO_BIN) -corpus $(FUZZ_VIDEO_SEED) -time 5 -seed 1 -max_len 65536 -timeout 5 \
	    -crashes $(BUILD)/fuzz/crashes/video-text -quiet

fuzz-video: $(FUZZ_VIDEO_BIN) $(FUZZ_VIDEO_SEED)/.made
	@mkdir -p $(BUILD)/fuzz/crashes/video-text
	@$(FUZZ_VIDEO_BIN) -corpus $(FUZZ_VIDEO_SEED) -time $(FUZZ_TIME) -max_len 65536 -timeout 5 \
	    -crashes $(BUILD)/fuzz/crashes/video-text

.PHONY: fuzz-video fuzz-video-quick
