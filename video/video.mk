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

test-video: $(BUILD)/video.kapp
	$(call test-run,video)
