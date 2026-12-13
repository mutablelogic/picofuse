#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>

// snd_stream_init(), snd_voice_init_stream(): refused with wrong arguments,
// or a stream another voice has, or freed while a voice has it. Mixed by
// calling the output's callback here, with an envelope that's at once and a
// gain of 1, so the output's the stream: what's written, in order, across
// its ring's end, as it's written; taking only what there's room for;
// silence when it's empty, counted as underruns, playing on; at its end,
// what's left, then stopped; after, a new start, once it's started again, or
// without a gap if it's written before the end's played; stopped at its end
// on a block's last frame; stopped without a release, keeping what's left.
// A stereo stream's
// left and right, its pan their balance, or mixed together for mono; a
// stream at half the rate, interpolated; at twice, every other frame, a
// frame moved past while it's empty skipped once written. A voice which has gone, or its
// mixer, lets go of the stream.

#define RATE 48000
#define BLOCK 64
#define RING 256
#define TOTAL 1280

static int16_t _samples[BLOCK * 2];
static const snd_envelope_t _at_once = {.sustain = 1.0f};

static void _fill(snd_mixer_t *mixer) {
  snd_mixer_fill(NULL, _samples, BLOCK, mixer);
}

static int16_t _value(size_t k) {
  return (int16_t)((int)(k % 1000) * 7 - 3500);
}

static snd_voice_t *_voice(snd_mixer_t *mixer, snd_stream_t *stream) {
  snd_voice_t *voice = snd_voice_init_stream(mixer, stream, 1.0f);
  test_assert(voice != NULL);
  test_assert(snd_voice_set_envelope(voice, &_at_once));
  snd_voice_start(voice);
  return voice;
}

// Writes the values from k up to n
static size_t _write(snd_stream_t *stream, size_t k, size_t n) {
  int16_t frames[RING];
  size_t count = n - k < RING ? n - k : RING;
  for (size_t i = 0; i < count; i++) {
    frames[i] = _value(k + i);
  }
  return snd_stream_write(stream, frames, count);
}

static bool _silent_from(size_t frame) {
  for (size_t i = frame; i < BLOCK; i++) {
    if (_samples[i] != 0) {
      sys_printf("%d at %u\n", (int)_samples[i], (unsigned)i);
      return false;
    }
  }
  return true;
}

test_main_sys(0) {
  // Refused
  test_assert(snd_stream_init(0, 1, RING) == NULL);
  test_assert(snd_stream_init(RATE, 0, RING) == NULL);
  test_assert(snd_stream_init(RATE, 3, RING) == NULL);
  test_assert(snd_stream_init(RATE, 1, 0) == NULL);
  test_assert(snd_stream_init(RATE, 1, (1u << 20) + 1) == NULL);
  test_assert(snd_stream_write(NULL, _samples, 1) == 0);
  test_assert(snd_stream_room(NULL) == 0);
  test_assert(snd_stream_underruns(NULL) == 0);
  test_assert(snd_stream_deinit(NULL));

  // Rounded up to a power of 2
  snd_stream_t *stream = snd_stream_init(RATE, 1, RING - 1);
  test_assert(stream != NULL);
  test_assert(snd_stream_room(stream) == RING);

  snd_config_t config = {.rate = RATE, .channels = 1, .frames = BLOCK};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  test_assert(mixer != NULL);
  test_assert(snd_voice_init_stream(NULL, stream, 1.0f) == NULL);
  test_assert(snd_voice_init_stream(mixer, NULL, 1.0f) == NULL);
  test_assert(snd_voice_init_stream(mixer, stream, 1.1f) == NULL);
  snd_voice_t *voice = _voice(mixer, stream);
  test_assert(snd_voice_init_stream(mixer, stream, 1.0f) == NULL);
  test_assert(!snd_stream_deinit(stream));
  test_assert(!snd_voice_set_frequency(voice, 440.0f));

  // Written as there's room, across the ring's end: played in order
  test_assert(_write(stream, 0, RING + 10) == RING);
  test_assert(snd_stream_room(stream) == 0);
  size_t written = RING, played = 0;
  while (played < TOTAL) {
    _fill(mixer);
    for (size_t i = 0; i < BLOCK; i++, played++) {
      if (_samples[i] != _value(played)) {
        sys_printf("%d, not %d, at %u\n", (int)_samples[i],
                   (int)_value(played), (unsigned)played);
      }
      test_assert(_samples[i] == _value(played));
    }
    test_assert(snd_stream_room(stream) == played + RING - written);
    written += _write(stream, written, TOTAL);
  }
  test_assert(snd_stream_underruns(stream) == 0);

  // Empty: silence, an underrun each block, and still playing
  test_assert(_write(stream, 0, 10) == 10);
  _fill(mixer);
  for (size_t i = 0; i < 10; i++) {
    test_assert(_samples[i] == _value(i));
  }
  test_assert(_silent_from(10));
  test_assert(snd_stream_underruns(stream) == 1);
  _fill(mixer);
  test_assert(_silent_from(0));
  test_assert(snd_stream_underruns(stream) == 2);
  test_assert(snd_voice_playing(voice));

  // Its end: what's left, then stopped, without an underrun
  test_assert(_write(stream, 0, 10) == 10);
  test_assert(snd_stream_write(stream, NULL, 0) == 0);
  _fill(mixer);
  for (size_t i = 0; i < 10; i++) {
    test_assert(_samples[i] == _value(i));
  }
  test_assert(_silent_from(10));
  test_assert(snd_stream_underruns(stream) == 2);
  test_assert(!snd_voice_playing(voice));

  // After it: played once it's started again
  test_assert(_write(stream, 0, 10) == 10);
  _fill(mixer);
  test_assert(_silent_from(0));
  snd_voice_start(voice);
  _fill(mixer);
  for (size_t i = 0; i < 10; i++) {
    test_assert(_samples[i] == _value(i));
  }

  // Written before its end's played: on into it without a gap
  test_assert(_write(stream, 0, 10) == 10);
  test_assert(snd_stream_write(stream, NULL, 0) == 0);
  test_assert(_write(stream, 10, 20) == 10);
  _fill(mixer);
  for (size_t i = 0; i < 20; i++) {
    test_assert(_samples[i] == _value(i));
  }
  test_assert(snd_voice_playing(voice));

  // Its end on the block's last frame: stopped then, not a block later
  _fill(mixer);
  test_assert(_write(stream, 0, BLOCK) == BLOCK);
  test_assert(snd_stream_write(stream, NULL, 0) == 0);
  _fill(mixer);
  for (size_t i = 0; i < BLOCK; i++) {
    test_assert(_samples[i] == _value(i));
  }
  test_assert(!snd_voice_playing(voice));

  // Stopped, without a release: what's left is kept for when it's started
  snd_voice_start(voice);
  test_assert(_write(stream, 0, BLOCK * 2) == BLOCK * 2);
  snd_voice_stop(voice);
  _fill(mixer);
  _fill(mixer);
  size_t kept = RING - snd_stream_room(stream);
  test_assert(kept >= BLOCK * 2 - 1);
  snd_voice_start(voice);
  _fill(mixer);
  for (size_t i = 0; i < BLOCK; i++) {
    test_assert(_samples[i] == _value(BLOCK * 2 - kept + i));
  }

  // Gone: the stream's let go once the mixer's freed its voice
  snd_voice_deinit(voice);
  _fill(mixer);
  test_assert(snd_stream_deinit(stream));
  snd_mixer_deinit(mixer);

  // Stereo, to stereo: left and right, then its pan to the right
  config.channels = 2;
  mixer = snd_mixer_init(&config);
  stream = snd_stream_init(RATE, 2, RING);
  voice = _voice(mixer, stream);
  int16_t frames[BLOCK * 2];
  for (size_t i = 0; i < BLOCK; i++) {
    frames[i * 2] = (int16_t)(i * 50);
    frames[i * 2 + 1] = (int16_t)(-(int)i * 25);
  }
  test_assert(snd_stream_write(stream, frames, BLOCK) == BLOCK);
  _fill(mixer);
  for (size_t i = 0; i < BLOCK * 2; i++) {
    test_assert(_samples[i] == frames[i]);
  }
  test_assert(snd_voice_set_pan(voice, 1.0f));
  for (size_t i = 0; i < 5; i++) { // ramping over SND_MIXER_FADE_MS, then
    test_assert(snd_stream_write(stream, frames, BLOCK) == BLOCK);
    _fill(mixer);
  }
  for (size_t i = 0; i < BLOCK; i++) {
    test_assert(_samples[i * 2] == 0 &&
                _samples[i * 2 + 1] == frames[i * 2 + 1]);
  }
  // Its mixer gone: the stream's let go
  snd_mixer_deinit(mixer);
  test_assert(snd_stream_deinit(stream));

  // Stereo, to mono: mixed together
  config.channels = 1;
  mixer = snd_mixer_init(&config);
  stream = snd_stream_init(RATE, 2, RING);
  voice = _voice(mixer, stream);
  for (size_t i = 0; i < BLOCK; i++) {
    frames[i * 2] = (int16_t)(i * 20);
    frames[i * 2 + 1] = (int16_t)(i * 40);
  }
  test_assert(snd_stream_write(stream, frames, BLOCK) == BLOCK);
  _fill(mixer);
  for (size_t i = 0; i < BLOCK; i++) {
    test_assert(_samples[i] == (int16_t)(i * 30));
  }
  snd_voice_deinit(voice);
  _fill(mixer);
  test_assert(snd_stream_deinit(stream));

  // At half the rate: each frame, then halfway to the next
  stream = snd_stream_init(RATE / 2, 1, RING);
  voice = _voice(mixer, stream);
  int16_t half[BLOCK];
  for (size_t i = 0; i < BLOCK; i++) {
    half[i] = (int16_t)(i * 100); // under the knee, where it bends
  }
  test_assert(snd_stream_write(stream, half, BLOCK) == BLOCK);
  _fill(mixer);
  for (size_t i = 0; i < BLOCK; i++) {
    test_assert(_samples[i] == (int16_t)(i * 50));
  }
  test_assert(snd_stream_room(stream) == RING - BLOCK / 2);
  snd_voice_deinit(voice);
  _fill(mixer);
  test_assert(snd_stream_deinit(stream));
  snd_mixer_deinit(mixer);

  // At twice the rate: every other frame, and one moved past while it's
  // empty is skipped once it's written
  config.rate = RATE / 2;
  mixer = snd_mixer_init(&config);
  stream = snd_stream_init(RATE, 1, RING);
  voice = _voice(mixer, stream);
  test_assert(_write(stream, 0, 3) == 3);
  _fill(mixer);
  test_assert(_samples[0] == _value(0) && _samples[1] == _value(2));
  test_assert(_silent_from(2));
  test_assert(_write(stream, 3, 3 + BLOCK * 2) == BLOCK * 2);
  _fill(mixer);
  for (size_t i = 0; i + 1 < BLOCK; i++) {
    test_assert(_samples[i] == _value(4 + i * 2));
  }
  snd_voice_deinit(voice);
  _fill(mixer);
  test_assert(snd_stream_deinit(stream));
  snd_mixer_deinit(mixer);
}
