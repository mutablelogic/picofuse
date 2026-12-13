#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <test/test.h>
#if defined(SYSTEM_NAME_PICO)
#include <hardware/gpio.h>
#include <hardware/structs/timer.h>
#include <pico/time.h>
#else
#include <stdlib.h>
#endif

// snd_output_init() and snd_output_init_i2s(): refused without a config, a
// rate or a callback, or with more than two channels.
//
// On a Pico, with nothing attached to GP9 to GP11 (the Pico Audio Pack's
// pins), read back as it plays: the callbacks keep up with the rate; stereo
// sends the left sample while the word clock's low and the right while it's
// high; mono sends each sample to both. There's no default device.
//
// On a Mac or Linux with SDL3, SDL's dummy driver asks for samples about as
// fast as they'd be played, and nothing more once it's stopped. There's no
// I2S. Without SDL3, nothing initializes.
//
// snd_mixer_fill(), called back for an output: mixed if their channels
// agree, and silence, within the frames asked for, if they don't.

#define PIN_DATA 9
#define PIN_BCLK 10
#define PIN_LRCLK 11
#define RATE 44100
#define WATCH_US 20000

static struct {
  int16_t left;
  int16_t right;
  volatile uint32_t frames;
  volatile bool wrong;
} _played;

// Every frame the same: the left sample, and the right for stereo
static void _fill(snd_output_t *output, int16_t *samples, size_t frames,
                  void *userdata) {
  if (userdata != &_played || frames == 0 || frames > SND_DEFAULT_FRAMES) {
    _played.wrong = true;
  }
  uint8_t channels = snd_output_channels(output);
  for (size_t i = 0; i < frames; i++) {
    if (samples[i * channels] != 0) {
      _played.wrong = true; // not zeroed
    }
    samples[i * channels] = _played.left;
    if (channels == 2) {
      samples[i * channels + 1] = _played.right;
    }
  }
  _played.frames += (uint32_t)frames;
}

// The mixer called back for the output, with a loud sine playing: mixed if
// their channels agree, silence if not, and nothing written past the frames
static void _test_mixer(snd_output_t *output) {
  static int16_t samples[64 * 2 + 1];
  uint8_t channels = snd_output_channels(output);
  for (uint8_t mixed = 1; mixed <= 2; mixed++) {
    snd_mixer_t *mixer = snd_mixer_init(
        &(snd_config_t){.rate = RATE, .channels = mixed, .frames = 64});
    test_assert(mixer != NULL);
    snd_voice_t *voice =
        snd_voice_init_wave(mixer, snd_wave_sine, 1000.0f, 1.0f);
    test_assert(voice != NULL);
    snd_voice_start(voice);
    bool sounded = false;
    for (size_t block = 0; block < 10; block++) {
      // Zeros where it should mix, so only mixing sounds; something where
      // it should be silent, and past the frames
      for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        samples[i] = mixed == channels && i < 32u * channels ? 0 : 0x5555;
      }
      snd_mixer_fill(output, samples, 32, mixer);
      for (size_t i = 0; i < 32u * channels; i++) {
        test_assert(mixed == channels || samples[i] == 0);
        sounded |= samples[i] != 0;
      }
      test_assert(samples[32u * channels] == 0x5555);
    }
    test_assert(sounded == (mixed == channels));
    snd_mixer_deinit(mixer);
  }
}

#if defined(SYSTEM_NAME_PICO)
// The data's high for most of each half of the word clock's period, or not
static void _test_i2s(uint8_t channels, bool left_high, bool right_high) {
  hw_gpio_t *data = hw_gpio_init(0, PIN_DATA, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, PIN_BCLK, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, PIN_LRCLK, hw_gpio_none);
  test_assert(data != NULL && bclk != NULL && lrclk != NULL);

  _played.frames = 0;
  snd_config_t config = {.rate = RATE, .channels = channels};
  snd_output_t *output =
      snd_output_init_i2s(data, bclk, lrclk, &config, _fill, &_played);
  test_assert(output != NULL);
  test_assert(snd_output_channels(output) == channels);
  _test_mixer(output);
  uint32_t rate = snd_output_rate(output);
  test_assert(rate > RATE * 999u / 1000u && rate < RATE * 1001u / 1000u);

  // The callbacks keep up, over 100 ms
  sleep_ms(20);
  uint32_t first = _played.frames;
  uint64_t start = time_us_64();
  sleep_ms(100);
  uint32_t frames = _played.frames - first;
  uint64_t elapsed = time_us_64() - start;
  double measured = (double)frames * 1e6 / (double)elapsed;
  test_assert(measured > rate * 0.9 && measured < rate * 1.1);

  uint32_t mask_lr = 1u << PIN_LRCLK, mask_data = 1u << PIN_DATA;
  uint32_t low = 0, low_high = 0, high = 0, high_high = 0;
  start = time_us_64();
  while (time_us_64() - start < WATCH_US) {
    uint32_t all = gpio_get_all();
    bool bit = (all & mask_data) != 0;
    if (all & mask_lr) {
      high++;
      high_high += bit;
    } else {
      low++;
      low_high += bit;
    }
  }
  sys_printf("channels=%u measured=%.0f left=%u/%u right=%u/%u\n", channels,
             measured, low_high, low, high_high, high);
  test_assert(left_high ? low_high > low * 85u / 100u
                        : low_high < low * 15u / 100u);
  test_assert(right_high ? high_high > high * 85u / 100u
                         : high_high < high * 15u / 100u);
  test_assert(!_played.wrong);

  // Stopped, and the pins released
  snd_output_deinit(output);
  uint32_t stopped = _played.frames;
  sleep_ms(20);
  test_assert(_played.frames == stopped);
  data = hw_gpio_init(0, PIN_DATA, hw_gpio_none);
  test_assert(data != NULL);
  hw_gpio_deinit(data);
}
#endif

test_main_hw(0) {
  snd_config_t config = {.rate = RATE};
  test_assert(snd_output_init(NULL, _fill, NULL) == NULL);
  test_assert(snd_output_init(&config, NULL, NULL) == NULL);
  test_assert(snd_output_init(&(snd_config_t){0}, _fill, NULL) == NULL);
  test_assert(snd_output_init(&(snd_config_t){.rate = RATE, .channels = 3},
                              _fill, NULL) == NULL);
  test_assert(snd_output_rate(NULL) == 0);
  test_assert(snd_output_channels(NULL) == 0);
  snd_output_deinit(NULL);

#if defined(SYSTEM_NAME_PICO)
  test_assert(snd_output_init(&config, _fill, &_played) == NULL);
  if (hw_gpio_count(0) <= PIN_LRCLK) {
    return;
  }
  hw_gpio_t *data = hw_gpio_init(0, PIN_DATA, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, PIN_BCLK, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, PIN_LRCLK, hw_gpio_none);
  test_assert(snd_output_init_i2s(data, bclk, lrclk, NULL, _fill, NULL) ==
              NULL);
  test_assert(snd_output_init_i2s(data, bclk, lrclk, &config, NULL, NULL) ==
              NULL);
  test_assert(snd_output_init_i2s(
                  data, bclk, lrclk,
                  &(snd_config_t){.rate = RATE, .frames = SIZE_MAX / 3 + 1},
                  _fill, NULL) == NULL); // the ring's size overflows
  test_assert(snd_output_init_i2s(data, bclk, lrclk,
                                  &(snd_config_t){.rate = RATE, .channels = 3},
                                  _fill, NULL) == NULL);
  hw_gpio_deinit(data);
  hw_gpio_deinit(bclk);
  hw_gpio_deinit(lrclk);

  // The timer pauses while a debugger halts the core, as the test runner's
  // does at the start, but PIO doesn't: so that they agree, it doesn't
  timer_hw->dbgpause = 0;
  _played.left = -1;
  _played.right = 0;
  _test_i2s(2, true, false);
  _played.left = 0;
  _played.right = -1;
  _test_i2s(2, false, true);
  _played.left = -1;
  _test_i2s(1, true, true);
  _played.left = 0;
  _test_i2s(1, false, false);
#else
  test_assert(snd_output_init_i2s(NULL, NULL, NULL, &config, _fill, NULL) ==
              NULL);
#if defined(TEST_SND_SDL)
  // SDL's dummy driver, so it's the same with or without a sound card
  setenv("SDL_AUDIO_DRIVER", "dummy", 1);
  for (uint8_t channels = 1; channels <= 2; channels++) {
    _played.frames = 0;
    config.channels = channels;
    snd_output_t *output = snd_output_init(&config, _fill, &_played);
    test_assert(output != NULL);
    test_assert(snd_output_rate(output) == RATE);
    test_assert(snd_output_channels(output) == channels);
    _test_mixer(output);
    // Read once it's stopped, as SDL's audio thread writes them
    sys_sleep_ms(500);
    snd_output_deinit(output);
    uint32_t frames = _played.frames;
    sys_printf("channels=%u frames=%u in 500 ms\n", channels, frames);
    test_assert(!_played.wrong);
    test_assert(frames > RATE / 4 && frames < RATE);
    sys_sleep_ms(100);
    test_assert(_played.frames == frames);
  }
#else
  test_assert(snd_output_init(&config, _fill, &_played) == NULL);
#endif
#endif
}
