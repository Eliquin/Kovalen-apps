# Video Player: performance audit (29 December 2026)

What this is: the owner's report of 29 December 2026 ("if I watch a video,
and halfway I close the video player, and open the same video again, the
video will start from the last position, but the image is black and no
sound, and the CPU spikes to about 60% and after about 10 seconds the video
starts playing from that seek position ... there are serious performance
issues it seems"), the cause found, and an audit of the player's processor
and frame-time costs: playing, seeking, going on where a film stopped,
paused, full screen and resizing. Each finding has a verdict, what was
done, and numbers before and after.

## How it was measured

All numbers are from QEMU without KVM (TCG, 4 virtual CPUs on a shared
4-CPU host, 1 GB): absolute times are many times the Legion's, so read the
ratios. Nothing here was measured on the Legion yet.

- `seek_cost` (selftest.c): an engine opens a file, goes to 77.3 s (at
  once, as the player's resume does, or after 1.5 s of playing), and times
  the seek, the first picture of the new place (and its time), the first
  sound, the clock running half a second on, and the process's processor
  time over all of it; and counts the pictures decoded only to be dropped.
- `window_cost` (selftest.c, printed by every `make test-video`): the
  whole window headless at 1920x1080, refreshed at 60 Hz the way kui's
  frame clock does, for 4 s playing and 4 s paused: the time of update +
  view, of painting (and of a paint with a new picture), the worst
  refresh, and the processor time of the process and of the window thread.
- The clips: `resume.mkv`, 150 s of H.264 640x360 25 fps with x264's own
  group of pictures (a keyframe every 10 s, B pictures) and AAC; the same
  streams in MP4, fragmented MP4, Matroska without cues and MPEG-TS
  (video.mk makes the first two; the other three were made the same way
  for the measurement).

## A1. Going on where a film stopped decodes up to ten seconds of film first

**Verdict: true; the cause of the owner's report. Fixed.**

A seek lands on the keyframe at or before its target, and the decoder
then decodes every picture from there to the target only to drop it
(`receive_pictures`); the sound is held at the target too. With x264's
and x265's default group of pictures (250 pictures: about 10 s) a
resume decodes up to 10 s of film at full work before anything shows.
On the test clip (640x360, cheap to decode) that is 182 pictures and
0.4 s in QEMU; on a 1080p or 4K HEVC film it is seconds of every core,
which is what the owner saw: black, silent, the processors busy, then
playing at the saved place. The file's index was not the problem (MKV
without cues and MPEG-TS cost only 0.08-0.15 s more to seek).

Fixed in two ways (engine.c):

1. **Resume starts at the keyframe just before** (`engine_seek_near`,
   `near_keyframe`): when the file's index has a keyframe at most 10 s
   before the saved place, the film goes on from there - the first
   picture is the first decoded, nothing is decoded to be dropped, and
   the person sees the few seconds before where they stopped (as most
   players do on resume). Without an index entry close enough (MPEG-TS,
   a keyframe further back) it stays exact. The message says "Going on
   from about 1:17".
2. **Exact seeks skip the pictures nothing refers to** on the way to the
   target (`seek_skim`; mpv's hr-seek-framedrop): `skip_frame` is set per
   packet to NONREF while the packet is before the target. Reference
   pictures decode as always, so the picture at the target is identical.

| resume.mkv, resume to 77.3 s | before | after |
|---|---|---|
| first picture | 0.42 s (at 77.28) | 0.035 s (at 70.00, the keyframe) |
| pictures decoded only to be dropped | 182 | 0 |
| first sound | 0.20 s | 0.015 s |
| processor time over the seek | 1.79 s | 0.32 s |
| exact seek (the bar, arrows): first picture | 0.38 s (at 77.32) | 0.24 s (at 77.32) |
| exact seek: pictures decoded to be dropped | 182 | 94 |
| exact seek: processor time | 1.6-1.8 s | 1.05 s |

The self-test `check_resume` (resume.mkv and resume.mp4) checks the
keyframe's picture within 1.5 s, nothing decoded to be dropped, the sound
and the clock running within 3 s, an exact seek landing on 77.3 s, and the
skim decoding fewer than 60% of the stretch. Mutation checks (a build
with each fix taken out, run in QEMU): without `near_keyframe` the
going-on checks fail (first picture at 77.28 after 0.65 s, 182 pictures
dropped); without `seek_skim` the exact seek's check fails (182 of 182
decoded). With both in, `make test-video` passed on 4 and on 1 CPU.

On 1 CPU the same numbers were: going on, first picture 0.05 s and
processor 0.25 s; exact, 0.78 s and 0.88 s.

## A2. The window is described again on every refresh

**Verdict: true; a kui matter, not fixed here (debt row).**

kui 1.x describes the whole view after every message; while a film plays
that is MSG_FRAME at 60 Hz and the 25 Hz tick: about 85 describes and
diffs a second, each about 0.76 ms in QEMU at 1920x1080 (0.10 ms paused).
That is about 6% of one virtual CPU while playing - the largest steady
cost after the picture itself. kui has no way for an app to say "nothing
of mine changed" for a frame message; adding one is a Kovalen (kui) change.

## A3. Any message over the picture scaled it again

**Verdict: true but small. Fixed.**

`picture_changed()` (an OSD message, the play/pause flash, the controls
coming or going, the probe) also threw away the scaled copy of the
picture, so the next paint ran libswscale again for an unchanged
picture (23 ms in QEMU at 1080p). The copy now depends only on what it is
made from (the frame, its time and seek, the size, the turn, the filter);
those messages repaint from it.

## A4. Every new picture costs a scale and a full copy

**Verdict: true; kept for now (debt row).** Each new picture is scaled
into `shown` (pw x ph) and then copied into the window's surface:
paint with a new picture 23 ms in QEMU at 1080p, almost all of it the
scale. Scaling straight into the window's surface would save the copy
(about 8 MB a picture at 1080p) but kui repaints parts of the element
(the controls over it) and needs the clean picture to copy from; with
kui's damage areas this needs a kui hook. At 1:1 (a 1080p film in full
screen) the scale is a pure colour conversion.

## A5. Paused and idle

**Verdict: fine.** Paused, the window costs 0.04 s of processor a second
(update + view 0.1 ms, paint 0.2 ms per refresh); the tick drops to its
idle rate.

## A6. After a seek the sound starts before the first picture

**Verdict: true; not changed here (debt row).** The sound thread starts
the clock as soon as its first samples are written; when the first
picture of the new place takes longer (a loaded machine; a heavy film),
the clock has moved on and the first pictures are dropped as late: under
a loaded QEMU host an exact seek to 77.3 s showed 77.38 first, and a
start from 0 showed 0.08 first. Players usually hold the sound until the
first picture is ready (with a time-out for a missing picture). The
going-on case (A1) is no longer affected: its first picture is the first
decoded, 0.04-0.2 s after the seek.

## The window's cost

| resume.mkv at 1920x1080, 4 CPUs | before (Development) | after |
|---|---|---|
| playing: update + view per refresh | 0.76 ms | 0.81-1.1 ms |
| playing: paint per refresh (with a new picture) | 9.9 ms (23.3 ms) | 9.9-13.9 ms (23.4-32.9 ms) |
| playing: worst refresh | 71.7 ms | 70.8-103 ms |
| playing: processor, process (window thread) | 1.50 s/s (0.48) | 1.51-2.2 s/s (0.49-0.71) |
| paused: processor, process (window thread) | 0.040 s/s (0.020) | 0.007-0.028 s/s (0.003-0.023) |

The playing rows were not expected to change (A3 only saves work while a
message or the flash is over a picture that doesn't change); they move
with the shared QEMU host's load: the after column is the range over
the runs of the day, the lowest being from the quietest run, the same
order as before. The window costs nothing measurable beyond A2 and A4.
Full screen and resizing go through the same paint: a new size scales
once, then copies.

## Debt rows (for PLAN.md)

- A2: kui has no "nothing changed" answer for a frame message, so a
  playing film's window is described and diffed about 85 times a second.
- A4: every new picture is scaled into the player's own buffer and then
  copied into the window (8 MB a picture at 1080p); scaling straight into
  the window needs a kui hook for a custom painter's clean source.
- A6: after a seek, the sound and its clock start before the first
  picture; under load the first pictures are dropped as late.
- The owner's case (a heavy film, likely 1080p/4K HEVC) is not measured on
  the Legion yet: the going-on time and the processor use to check there.
