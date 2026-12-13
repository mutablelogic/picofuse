#include <math.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <stdlib.h>
#include <string.h>
#include <test/test.h>

#include "cbr_mp3.h"
#include "low_mp3.h"
#include "vbr_mp3.h"

// snd_mp3_init(), on two MP3s FFmpeg made with LAME, each with an ID3v2 tag:
//
// - cbr: 2 s of 44.1 kHz stereo at 128 kbit/s, a 440 Hz sine at 0.5 on the
//   left and 660 Hz at 0.3 on the right, with an Info header and a LAME tag;
// - vbr: 1 s of 22.05 kHz mono (MPEG-2), a 300 Hz sine at 0.5, with a Xing
//   header and a LAME tag;
// - low: 2 s of 24 kHz stereo (MPEG-2) at 8 kbit/s, with an Info header and
//   a LAME tag: three bytes of main data a packet, so a packet can be made
//   from the 85 before it.
//
// Each decodes to exactly its length, matching its sines from its first
// frame, so its encoder's delay and padding are trimmed right: as close as
// FFmpeg's own decoding is (477 and 136 apart on average), and much closer
// than a frame either way (825 and 990), and its first samples as FFmpeg
// decodes them, give or take a little. Written and
// read a few bytes and frames at a time, or after bytes which aren't an MP3,
// it decodes the same. Seeking, it says where to write from, and reads what
// it would have from the start, to the sample: back, and ahead past what's
// been written. Refused before its first frame, or past its end. What it is
// is known once its first frame's written, and what's written after its end
// is taken. An Info header without its table of contents still has its LAME
// tag read.

#define CBR_FRAMES 88200
#define VBR_FRAMES 22050
#define LOW_FRAMES 48000
#define WINDOW 256 // frames compared, after a seek

// Where the decoder's read is checked, and how
typedef struct {
  uint8_t channels;
  uint64_t frames;   // read
  uint32_t checksum; // of every sample
  double error;      // squared, from its sines
  uint64_t errors;   // how many
  const float *freq; // its sines, a channel each
  const float *amp;
  uint32_t rate;
  // Frames from where each window starts, kept or compared
  const uint64_t *at;
  size_t windows;
  int16_t (*kept)[WINDOW * 2];
  bool compare;
  size_t differ;
} _sink_t;

static int16_t _frames[1000 * 2];

static const uint64_t _at[] = {
    0, 1, 1151, 1152, 30000, 60000, CBR_FRAMES - 100};
#define WINDOWS (sizeof(_at) / sizeof(_at[0]))
static int16_t _kept[WINDOWS][WINDOW * 2];

static void _sink(_sink_t *sink, uint64_t position, const int16_t *frames,
                  size_t n) {
  for (size_t i = 0; i < n; i++) {
    uint64_t frame = position + i;
    for (uint8_t c = 0; c < sink->channels; c++) {
      int16_t s = frames[i * sink->channels + c];
      sink->checksum = sink->checksum * 31u + (uint16_t)s;
      // Every seventh, as floats are slow on a Pico
      if (sink->freq != NULL && frame % 7 == 0) {
        double t = (double)frame / sink->rate;
        double want = sink->amp[c] * 32767.0 *
                      sin(2.0 * 3.14159265358979 * sink->freq[c] * t);
        sink->error += (s - want) * (s - want);
        sink->errors++;
      }
      for (size_t w = 0; w < sink->windows; w++) {
        if (frame >= sink->at[w] && frame < sink->at[w] + WINDOW) {
          int16_t *kept = &sink->kept[w][(frame - sink->at[w]) * 2 + c];
          if (sink->compare) {
            sink->differ += *kept != s;
          } else {
            *kept = s;
          }
        }
      }
    }
  }
  sink->frames += n;
}

// Writes the MP3 from offset, chunk bytes at a time, reading up to frames at
// a time after each, into the sink; until it's all written, or the sink has
// limit frames
static void _decode(snd_mp3_t *mp3, const uint8_t *data, size_t len,
                    size_t offset, size_t chunk, size_t frames, _sink_t *sink,
                    uint64_t limit) {
  while (sink->frames < limit) {
    size_t written = 0;
    if (offset < len) {
      size_t n = len - offset < chunk ? len - offset : chunk;
      written = snd_mp3_write(mp3, data + offset, n);
      offset += written;
    }
    size_t read = 0, k;
    uint64_t position = snd_mp3_position(mp3);
    while (sink->frames < limit &&
           (k = snd_mp3_read(mp3, _frames,
                             limit - sink->frames < frames
                                 ? (size_t)(limit - sink->frames)
                                 : frames)) > 0) {
      _sink(sink, position, _frames, k);
      position += k;
      read += k;
    }
    if (written == 0 && read == 0) {
      break;
    }
  }
}

// Seeks back to each window, after the MP3's been read whole into them:
// exactly what was read
static void _back(snd_mp3_t *mp3, const uint8_t *data, size_t len,
                  uint8_t channels, uint64_t frames, const uint64_t *at,
                  size_t windows) {
  for (size_t w = 0; w < windows; w++) {
    int64_t offset = snd_mp3_seek(mp3, at[w]);
    test_assert(offset >= 0 && (size_t)offset < len);
    test_assert(snd_mp3_position(mp3) == at[w]);
    _sink_t sink = {.channels = channels,
                    .at = &at[w],
                    .windows = 1,
                    .kept = &_kept[w],
                    .compare = true};
    uint64_t want = frames - at[w] < WINDOW ? frames - at[w] : WINDOW;
    _decode(mp3, data, len, (size_t)offset, 512, 100, &sink, want);
    if (sink.frames != want || sink.differ != 0) {
      sys_printf("at %u: %u frames, %u differ\n", (unsigned)at[w],
                 (unsigned)sink.frames, (unsigned)sink.differ);
    }
    test_assert(sink.frames == want && sink.differ == 0);
  }
}

static double _rms(const _sink_t *sink) {
  return sink->errors > 0 ? sqrt(sink->error / (double)sink->errors) : 1e9;
}

static const float _cbr_freq[] = {440.0f, 660.0f};
static const float _cbr_amp[] = {0.5f, 0.3f};
static const float _vbr_freq[] = {300.0f};
static const float _vbr_amp[] = {0.5f};

static const uint64_t _low_at[] = {0, 1, 575, 576, 24000, LOW_FRAMES - 100};
#define LOW_WINDOWS (sizeof(_low_at) / sizeof(_low_at[0]))

test_main_sys(0) {
  // Refused
  test_assert(snd_mp3_write(NULL, "x", 1) == 0);
  test_assert(snd_mp3_read(NULL, _frames, 1) == 0);
  test_assert(snd_mp3_seek(NULL, 0) == -1);
  snd_mp3_deinit(NULL);
  snd_mp3_t *mp3 = snd_mp3_init();
  test_assert(mp3 != NULL);
  snd_mp3_info_t info;
  test_assert(!snd_mp3_info(mp3, &info));
  test_assert(snd_mp3_seek(mp3, 0) == -1);
  test_assert(snd_mp3_write(mp3, NULL, 1) == 0);

  // CBR, a frame's worth at a time: its length, its sines, and its windows
  _sink_t whole = {.channels = 2,
                   .freq = _cbr_freq,
                   .amp = _cbr_amp,
                   .rate = 44100,
                   .at = _at,
                   .windows = WINDOWS,
                   .kept = _kept};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, 1000, &whole, UINT64_MAX);
  test_assert(snd_mp3_info(mp3, &info));
  test_assert(info.rate == 44100 && info.channels == 2 &&
              info.frames == CBR_FRAMES && info.bitrate == 128);
  sys_printf("cbr: %u frames, %.1f from its sines\n", (unsigned)whole.frames,
             _rms(&whole));
  test_assert(whole.frames == CBR_FRAMES);
  test_assert(snd_mp3_position(mp3) == CBR_FRAMES);
  test_assert(_rms(&whole) < 600.0);
  static const int16_t ffmpeg[] = {72, 250, 908, 964, 1959, 1881};
  for (size_t i = 0; i < 6; i++) {
    test_assert(abs(_kept[0][i] - ffmpeg[i]) <= 4);
  }
  test_assert(snd_mp3_read(mp3, _frames, 1000) == 0);

  // Seeking back, to each window: exactly what was read
  test_assert(snd_mp3_seek(mp3, CBR_FRAMES + 1) == -1);
  _back(mp3, _cbr_mp3, _cbr_mp3_len, 2, CBR_FRAMES, _at, WINDOWS);
  // To its end: nothing more
  test_assert(snd_mp3_seek(mp3, CBR_FRAMES) >= 0);
  test_assert(snd_mp3_read(mp3, _frames, 1000) == 0);
  // After its end: taken, more than it holds, and nothing read
  static uint8_t after_end[4096];
  test_assert(snd_mp3_write(mp3, after_end, sizeof(after_end)) ==
              sizeof(after_end));
  test_assert(snd_mp3_write(mp3, after_end, sizeof(after_end)) ==
              sizeof(after_end));
  test_assert(snd_mp3_read(mp3, _frames, 1000) == 0);
  snd_mp3_deinit(mp3);

  // What it is: once its first frame's written, before reading
  mp3 = snd_mp3_init();
  test_assert(snd_mp3_write(mp3, _cbr_mp3, 2048) == 2048);
  test_assert(snd_mp3_info(mp3, &info));
  test_assert(info.rate == 44100 && info.frames == CBR_FRAMES);
  snd_mp3_deinit(mp3);

  // Its Info header without the table of contents, and its LAME tag moved
  // up: the same length, and the same frames
  static uint8_t head[1024];
  memcpy(head, _cbr_mp3, sizeof(head));
  uint8_t *tag = NULL;
  for (size_t i = 0; i + 8 < sizeof(head) && tag == NULL; i++) {
    tag = memcmp(head + i, "Info", 4) == 0 ? head + i : NULL;
  }
  test_assert(tag != NULL && tag[7] == 15);
  tag[7] = 15 & ~4;
  uint8_t *toc = tag + 8 + 4 + 4;
  memmove(toc, toc + 100, 40);
  memset(toc + 40, 0, 100);
  mp3 = snd_mp3_init();
  test_assert(snd_mp3_write(mp3, head, sizeof(head)) == sizeof(head));
  _sink_t untoc = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, sizeof(head), 512, 1000, &untoc,
          UINT64_MAX);
  test_assert(snd_mp3_info(mp3, &info) && info.frames == CBR_FRAMES);
  test_assert(untoc.frames == CBR_FRAMES && untoc.checksum == whole.checksum);
  snd_mp3_deinit(mp3);

  // A few bytes and frames at a time: the same
  mp3 = snd_mp3_init();
  _sink_t bits = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 7, 33, &bits, UINT64_MAX);
  test_assert(bits.frames == CBR_FRAMES && bits.checksum == whole.checksum);
  snd_mp3_deinit(mp3);

  // After bytes which aren't an MP3, which hide its tag: the same, its
  // packets found after them
  static uint8_t junk[512];
  uint32_t seed = 1;
  for (size_t i = 0; i < sizeof(junk); i++) {
    seed = seed * 1664525u + 1013904223u;
    junk[i] = (uint8_t)(seed >> 24);
  }
  mp3 = snd_mp3_init();
  test_assert(snd_mp3_write(mp3, junk, sizeof(junk)) == sizeof(junk));
  test_assert(snd_mp3_read(mp3, _frames, 1000) == 0);
  _sink_t after = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, 1000, &after, UINT64_MAX);
  test_assert(after.frames == CBR_FRAMES && after.checksum == whole.checksum);
  snd_mp3_deinit(mp3);

  // Seeking ahead, past what's been written: from the last packet noted,
  // skipping ahead
  for (size_t w = 4; w < WINDOWS; w++) {
    mp3 = snd_mp3_init();
    _sink_t start = {.channels = 2};
    _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, 1000, &start, 1000);
    int64_t offset = snd_mp3_seek(mp3, _at[w]);
    test_assert(offset >= 0 && (size_t)offset < 4096);
    _sink_t sink = {.channels = 2,
                    .at = &_at[w],
                    .windows = 1,
                    .kept = &_kept[w],
                    .compare = true};
    uint64_t want = CBR_FRAMES - _at[w] < WINDOW ? CBR_FRAMES - _at[w] : WINDOW;
    _decode(mp3, _cbr_mp3, _cbr_mp3_len, (size_t)offset, 512, 100, &sink, want);
    test_assert(sink.frames == want && sink.differ == 0);
    snd_mp3_deinit(mp3);
  }

  // VBR, MPEG-2 mono: its length and its sine
  mp3 = snd_mp3_init();
  _sink_t vbr = {
      .channels = 1, .freq = _vbr_freq, .amp = _vbr_amp, .rate = 22050};
  _decode(mp3, _vbr_mp3, _vbr_mp3_len, 0, 512, 1000, &vbr, UINT64_MAX);
  test_assert(snd_mp3_info(mp3, &info));
  test_assert(info.rate == 22050 && info.channels == 1 &&
              info.frames == VBR_FRAMES);
  sys_printf("vbr: %u frames, %.1f from its sine\n", (unsigned)vbr.frames,
             _rms(&vbr));
  test_assert(vbr.frames == VBR_FRAMES);
  test_assert(_rms(&vbr) < 400.0);
  snd_mp3_deinit(mp3);

  // 8 kbit/s: its length, and seeking back, to each window, exactly
  mp3 = snd_mp3_init();
  _sink_t low = {
      .channels = 2, .at = _low_at, .windows = LOW_WINDOWS, .kept = _kept};
  _decode(mp3, _low_mp3, _low_mp3_len, 0, 512, 1000, &low, UINT64_MAX);
  test_assert(snd_mp3_info(mp3, &info));
  test_assert(info.rate == 24000 && info.channels == 2 &&
              info.frames == LOW_FRAMES);
  test_assert(low.frames == LOW_FRAMES);
  _back(mp3, _low_mp3, _low_mp3_len, 2, LOW_FRAMES, _low_at, LOW_WINDOWS);
  snd_mp3_deinit(mp3);
}
