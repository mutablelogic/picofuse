#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>

// Plays a C major scale, up and back down, on one sampled plucked string.
// The string's synthesized into memory first (Karplus-Strong: a burst of
// noise, fed back through a period's delay and averaged, so it rings and
// mellows as it dies away), with a period of 100 frames at 22050 Hz, so its
// root is 220.5 Hz. Each note is the same sample, set to the note's frequency.
// A voice plays its sample through once, so notes go round several voices,
// each played through by the time it comes round again. On a Pico through
// a Pico Audio Pack (data on GP9, BCLK on GP10, LRCLK on GP11), elsewhere
// through the default playback device.

#define RATE 44100
#define SAMPLE_RATE 22050
#define PERIOD 100
#define LENGTH SAMPLE_RATE // one second
#define VOICES 5
#define NOTE_MS 250

static const float _notes[] = {
    261.63f, 293.66f, 329.63f, 349.23f, 392.00f, 440.00f, 493.88f, // C4 - B4
    523.25f,                                                       // C5
    493.88f, 440.00f, 392.00f, 349.23f, 329.63f, 293.66f,          // B4 - D4
};
#define NOTES (sizeof(_notes) / sizeof(_notes[0]))

static int16_t _string[LENGTH];

// Fills the string: a period of noise, then each frame the average of the
// two a period back, damped, so it's nearly silent by the end. The last 20 ms
// fade out, since a sample stops dead at its end
static void _pluck(void) {
  uint32_t seed = 0x12345678u;
  for (size_t i = 0; i < PERIOD; i++) {
    seed = seed * 1664525u + 1013904223u;
    _string[i] = (int16_t)((int32_t)(seed >> 16) - 32768) / 2;
  }
  for (size_t i = PERIOD; i < LENGTH; i++) {
    int32_t a = _string[i - PERIOD];
    int32_t b = i > PERIOD ? _string[i - PERIOD - 1] : 0;
    _string[i] = (int16_t)(((a + b) * 0x7E00) >> 16);
  }
  size_t fade = SAMPLE_RATE / 50;
  for (size_t i = 0; i < fade; i++) {
    size_t j = LENGTH - fade + i;
    _string[j] = (int16_t)((int32_t)_string[j] * (int32_t)(fade - i) /
                           (int32_t)fade);
  }
}

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();
  _pluck();

  snd_config_t config = {.rate = RATE, .channels = 1};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  if (mixer == NULL) {
    sys_puts("No mixer.\n");
    hw_exit();
    sys_exit();
    return 1;
  }
  snd_sample_t sample = {.samples = _string,
                         .length = LENGTH,
                         .rate = SAMPLE_RATE,
                         .root = (float)SAMPLE_RATE / PERIOD};
  snd_voice_t *voices[VOICES];
  for (size_t i = 0; i < VOICES; i++) {
    // At most four sound at once, so it's never clipped
    voices[i] = snd_voice_init_sample(mixer, &sample, 0.25f);
    snd_voice_set_envelope(voices[i], &(snd_envelope_t){.attack_ms = 0,
                                                        .decay_ms = 0,
                                                        .sustain = 1.0f,
                                                        .release_ms = 50});
  }
#if defined(SYSTEM_NAME_PICO)
  hw_gpio_t *data = hw_gpio_init(0, 9, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, 10, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, 11, hw_gpio_none);
  snd_output_t *output =
      snd_output_init_i2s(data, bclk, lrclk, &config, snd_mixer_fill, mixer);
#else
  snd_output_t *output = snd_output_init(&config, snd_mixer_fill, mixer);
#endif
  if (output == NULL) {
    sys_puts("No sound output.\n");
    snd_mixer_deinit(mixer);
    hw_exit();
    sys_exit();
    return 1;
  }

  size_t next = 0;
  while (true) {
    for (size_t i = 0; i < NOTES; i++) {
      snd_voice_t *voice = voices[next];
      next = (next + 1) % VOICES;
      snd_voice_set_frequency(voice, _notes[i]);
      snd_voice_start(voice);
      sys_sleep_ms(NOTE_MS);
    }
  }
}
