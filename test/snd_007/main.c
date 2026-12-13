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
// been written. Refused before its first frame, or past its end. Each write
// calls back with one MP3 frame's worth at most, positions following on, and
// at its end, with the end; what's written after that is taken. An Info
// header without its table of contents still has its LAME tag read. Without
// an Info header, its length isn't known: written to the end, it calls back
// with the rest, and the end; it can still be sought, and then decodes
// another MP3 from its start, as it does after flushing one whose length is
// known. A packet alone, with
// nothing after it, is decoded when flushed.

#define CBR_FRAMES 88200
#define VBR_FRAMES 22050
#define LOW_FRAMES 48000
#define WINDOW 256 // frames compared, after a seek

// Where the decoder's frames are checked, and how
typedef struct {
  uint8_t channels;
  uint64_t frames;   // called back with
  uint64_t first;    // the first's position
  uint64_t next;     // the next's position
  size_t calls;      // with frames
  bool ended;        // called back with the end
  uint64_t end;      // its position
  bool known;        // info, from the first frames
  snd_mp3_info_t info;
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

static _sink_t *_into; // where the callback puts them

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
}

static void _callback(const snd_mp3_info_t *info, uint64_t position,
                      const int16_t *frames, size_t n, void *user) {
  test_assert(user == &_into);
  _sink_t *sink = *(_sink_t **)user;
  test_assert(!sink->ended);
  if (n == 0) {
    test_assert(frames == NULL);
    test_assert(sink->calls == 0 || position == sink->next);
    sink->ended = true;
    sink->end = position;
    return;
  }
  test_assert(info != NULL && frames != NULL && n <= 1152);
  test_assert(info->channels == sink->channels);
  if (sink->calls == 0) {
    sink->first = position;
    sink->known = true;
    sink->info = *info;
  } else {
    test_assert(position == sink->next);
  }
  sink->next = position + n;
  sink->calls++;
  sink->frames += n;
  _sink(sink, position, frames, n);
}

// Writes the MP3 from offset, chunk bytes at a time, into the sink, and
// then nothing, for what's held: until that calls back with no frames, or
// the sink has limit frames. Each write calls back with frames once at
// most, and either takes some, or calls back
static void _decode(snd_mp3_t *mp3, const uint8_t *data, size_t len,
                    size_t offset, size_t chunk, _sink_t *sink,
                    uint64_t limit) {
  _into = sink;
  while (offset < len && sink->frames < limit) {
    size_t n = len - offset < chunk ? len - offset : chunk;
    size_t calls = sink->calls;
    bool ended = sink->ended;
    size_t written = snd_mp3_write(mp3, data + offset, n);
    test_assert(written <= n && sink->calls - calls <= 1);
    test_assert(written > 0 || sink->calls > calls || sink->ended != ended);
    offset += written;
  }
  while (sink->frames < limit) {
    size_t calls = sink->calls;
    test_assert(snd_mp3_write(mp3, data + len, 0) == 0);
    test_assert(sink->calls - calls <= 1);
    if (sink->calls == calls) {
      break;
    }
  }
}

// Says it's the end of what's written, until it's called back with the end
static void _flush(snd_mp3_t *mp3, _sink_t *sink) {
  _into = sink;
  for (size_t i = 0; !sink->ended; i++) {
    size_t calls = sink->calls;
    test_assert(snd_mp3_write(mp3, NULL, 0) == 0);
    test_assert(sink->calls - calls <= 1 && i < 100);
  }
}

// Seeks back to each window, after the MP3's been decoded whole into them:
// exactly what it was
static void _back(snd_mp3_t *mp3, const uint8_t *data, size_t len,
                  uint8_t channels, uint64_t frames, const uint64_t *at,
                  size_t windows) {
  for (size_t w = 0; w < windows; w++) {
    int64_t offset = snd_mp3_seek(mp3, at[w]);
    test_assert(offset >= 0 && (size_t)offset < len);
    _sink_t sink = {.channels = channels,
                    .at = &at[w],
                    .windows = 1,
                    .kept = &_kept[w],
                    .compare = true};
    uint64_t want = frames - at[w] < WINDOW ? frames - at[w] : WINDOW;
    _decode(mp3, data, len, (size_t)offset, 512, &sink, want);
    if (sink.first != at[w] || sink.frames < want || sink.differ != 0) {
      sys_printf("at %u: from %u, %u frames, %u differ\n", (unsigned)at[w],
                 (unsigned)sink.first, (unsigned)sink.frames,
                 (unsigned)sink.differ);
    }
    test_assert(sink.calls > 0 && sink.first == at[w]);
    test_assert(sink.frames >= want && sink.differ == 0);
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
  test_assert(snd_mp3_init(NULL, NULL) == NULL);
  test_assert(snd_mp3_write(NULL, "x", 1) == 0);
  test_assert(snd_mp3_seek(NULL, 0) == -1);
  snd_mp3_deinit(NULL);
  snd_mp3_t *mp3 = snd_mp3_init(_callback, &_into);
  test_assert(mp3 != NULL);
  test_assert(snd_mp3_seek(mp3, 0) == -1);
  // The end of nothing: no info, at 0
  _sink_t none = {.channels = 2};
  _flush(mp3, &none);
  test_assert(none.calls == 0 && none.end == 0);

  // CBR, 512 bytes at a time: its length, its sines, and its windows
  _sink_t whole = {.channels = 2,
                   .freq = _cbr_freq,
                   .amp = _cbr_amp,
                   .rate = 44100,
                   .at = _at,
                   .windows = WINDOWS,
                   .kept = _kept};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, &whole, UINT64_MAX);
  test_assert(whole.known);
  test_assert(whole.info.rate == 44100 && whole.info.channels == 2 &&
              whole.info.frames == CBR_FRAMES && whole.info.bitrate == 128);
  sys_printf("cbr: %u frames, %.1f from its sines\n", (unsigned)whole.frames,
             _rms(&whole));
  test_assert(whole.first == 0 && whole.frames == CBR_FRAMES);
  test_assert(whole.ended && whole.end == CBR_FRAMES);
  test_assert(_rms(&whole) < 600.0);
  static const int16_t ffmpeg[] = {72, 250, 908, 964, 1959, 1881};
  for (size_t i = 0; i < 6; i++) {
    test_assert(abs(_kept[0][i] - ffmpeg[i]) <= 4);
  }
  // After its end: taken, more than it holds, and no frames
  static uint8_t after_end[4096];
  test_assert(snd_mp3_write(mp3, after_end, sizeof(after_end)) ==
              sizeof(after_end));
  test_assert(snd_mp3_write(mp3, after_end, sizeof(after_end)) ==
              sizeof(after_end));

  // Seeking back, to each window: exactly what it was
  test_assert(snd_mp3_seek(mp3, CBR_FRAMES + 1) == -1);
  _back(mp3, _cbr_mp3, _cbr_mp3_len, 2, CBR_FRAMES, _at, WINDOWS);
  // To its end: the end, and nothing more
  int64_t offset = snd_mp3_seek(mp3, CBR_FRAMES);
  test_assert(offset >= 0);
  _sink_t to_end = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, (size_t)offset, 512, &to_end,
          UINT64_MAX);
  test_assert(to_end.calls == 0 && to_end.ended && to_end.end == CBR_FRAMES);
  snd_mp3_deinit(mp3);

  // A few bytes at a time: the same
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t bits = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 7, &bits, UINT64_MAX);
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
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t after = {.channels = 2};
  _decode(mp3, junk, sizeof(junk), 0, 512, &after, UINT64_MAX);
  test_assert(after.calls == 0);
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, &after, UINT64_MAX);
  test_assert(after.frames == CBR_FRAMES && after.checksum == whole.checksum);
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
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t untoc = {.channels = 2};
  _decode(mp3, head, sizeof(head), 0, sizeof(head), &untoc, UINT64_MAX);
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, sizeof(head), 512, &untoc, UINT64_MAX);
  test_assert(untoc.info.frames == CBR_FRAMES);
  test_assert(untoc.frames == CBR_FRAMES && untoc.checksum == whole.checksum);
  snd_mp3_deinit(mp3);

  // Without its Info header, from the packet after it: its length not known,
  // nor its delay; written to the end, the rest and the end. Then the whole
  // MP3 again, from its start
  size_t info = (size_t)(tag - head) - 36; // after the header, side info
  size_t audio = info + 144000u * 128u / 44100u + ((head[info + 2] >> 1) & 1u);
  test_assert(head[audio] == 0xFF && (head[audio + 1] & 0xE0) == 0xE0);
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t unknown = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, audio, 512, &unknown, UINT64_MAX);
  test_assert(unknown.info.frames == 0 && !unknown.ended);
  _flush(mp3, &unknown);
  sys_printf("without its header: %u frames\n", (unsigned)unknown.frames);
  test_assert(unknown.frames > CBR_FRAMES && unknown.frames % 1152 == 0);
  test_assert(unknown.end == unknown.frames);
  // Still sought, after its end, until something new's written; and its end
  // again, flushed
  int64_t back = snd_mp3_seek(mp3, 0);
  test_assert(back >= 0 && back < 4096);
  _sink_t replay = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, audio + (size_t)back, 512, &replay,
          4608);
  test_assert(replay.calls > 0 && replay.first == 0 && replay.frames >= 4608);
  _flush(mp3, &replay);
  test_assert(replay.ended);
  _sink_t again = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, &again, UINT64_MAX);
  test_assert(again.first == 0 && again.info.frames == CBR_FRAMES);
  test_assert(again.frames == CBR_FRAMES && again.checksum == whole.checksum);
  snd_mp3_deinit(mp3);

  // Written whole, packets still held, and flushed: the rest, and its end
  // with them; then the whole MP3 again, from its start
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t held = {.channels = 2};
  _into = &held;
  for (size_t written = 0; written < _cbr_mp3_len;) {
    written += snd_mp3_write(mp3, _cbr_mp3 + written, _cbr_mp3_len - written);
  }
  test_assert(held.frames < CBR_FRAMES && !held.ended);
  _flush(mp3, &held);
  test_assert(held.frames == CBR_FRAMES && held.checksum == whole.checksum);
  _sink_t next = {.channels = 2};
  _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, &next, UINT64_MAX);
  test_assert(next.first == 0 && next.frames == CBR_FRAMES &&
              next.checksum == whole.checksum);
  snd_mp3_deinit(mp3);

  // One packet alone, with nothing after it to find it by: flushed, its
  // frames, and its end
  size_t one = audio + 144000u * 128u / 44100u + ((head[audio + 2] >> 1) & 1u);
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t alone = {.channels = 2};
  _decode(mp3, head, one, audio, one - audio, &alone, UINT64_MAX);
  test_assert(alone.calls == 0);
  _flush(mp3, &alone);
  test_assert(alone.frames == 1152 && alone.end == 1152);
  snd_mp3_deinit(mp3);

  // Seeking ahead, past what's been written: from the last packet noted,
  // skipping ahead
  for (size_t w = 4; w < WINDOWS; w++) {
    mp3 = snd_mp3_init(_callback, &_into);
    _sink_t start = {.channels = 2};
    _decode(mp3, _cbr_mp3, _cbr_mp3_len, 0, 512, &start, 1000);
    offset = snd_mp3_seek(mp3, _at[w]);
    test_assert(offset >= 0 && (size_t)offset < 4096);
    _sink_t sink = {.channels = 2,
                    .at = &_at[w],
                    .windows = 1,
                    .kept = &_kept[w],
                    .compare = true};
    uint64_t want = CBR_FRAMES - _at[w] < WINDOW ? CBR_FRAMES - _at[w] : WINDOW;
    _decode(mp3, _cbr_mp3, _cbr_mp3_len, (size_t)offset, 512, &sink, want);
    test_assert(sink.first == _at[w]);
    test_assert(sink.frames >= want && sink.differ == 0);
    snd_mp3_deinit(mp3);
  }

  // VBR, MPEG-2 mono: its length and its sine
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t vbr = {
      .channels = 1, .freq = _vbr_freq, .amp = _vbr_amp, .rate = 22050};
  _decode(mp3, _vbr_mp3, _vbr_mp3_len, 0, 512, &vbr, UINT64_MAX);
  test_assert(vbr.info.rate == 22050 && vbr.info.channels == 1 &&
              vbr.info.frames == VBR_FRAMES);
  sys_printf("vbr: %u frames, %.1f from its sine\n", (unsigned)vbr.frames,
             _rms(&vbr));
  test_assert(vbr.frames == VBR_FRAMES && vbr.ended);
  test_assert(_rms(&vbr) < 400.0);
  snd_mp3_deinit(mp3);

  // 8 kbit/s, many packets to a write: its length, and seeking back, to
  // each window, exactly
  mp3 = snd_mp3_init(_callback, &_into);
  _sink_t low = {
      .channels = 2, .at = _low_at, .windows = LOW_WINDOWS, .kept = _kept};
  _decode(mp3, _low_mp3, _low_mp3_len, 0, 512, &low, UINT64_MAX);
  test_assert(low.info.rate == 24000 && low.info.channels == 2 &&
              low.info.frames == LOW_FRAMES);
  test_assert(low.frames == LOW_FRAMES && low.ended);
  _back(mp3, _low_mp3, _low_mp3_len, 2, LOW_FRAMES, _low_at, LOW_WINDOWS);
  snd_mp3_deinit(mp3);
}
