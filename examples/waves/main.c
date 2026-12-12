#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>

// Plays the same phrase on each wave in turn, to hear how they differ: sine,
// square, saw and triangle. Then a held square, its duty swept from square to
// a narrow pulse and back, and a drum pattern on noise: a hi-hat, high and
// short, and a snare, lower and longer. On a Pico through a Pico Audio Pack
// (data on GP9, BCLK on GP10, LRCLK on GP11), elsewhere through the default
// playback device.

#define RATE 44100
#define NOTE_MS 200

static const float _phrase[] = {
    261.63f, 329.63f, 392.00f, 523.25f, // C4 E4 G4 C5
    783.99f, 1046.50f, 523.25f,         // G5 C6 C5
};
#define NOTES (sizeof(_phrase) / sizeof(_phrase[0]))

static const snd_wave_t _waves[] = {snd_wave_sine, snd_wave_square,
                                    snd_wave_saw, snd_wave_triangle};
#define WAVES (sizeof(_waves) / sizeof(_waves[0]))

// A short note: struck, then falling to a level held while it plays
static const snd_envelope_t _note = {
    .attack_ms = 5, .decay_ms = 150, .sustain = 0.5f, .release_ms = 100};

// A drum: struck, and dying away whether or not it's held
static const snd_envelope_t _hat = {.attack_ms = 0, .decay_ms = 50};
static const snd_envelope_t _snare = {.attack_ms = 0, .decay_ms = 180};

static void _phrase_on(snd_voice_t *voice) {
  for (size_t i = 0; i < NOTES; i++) {
    snd_voice_set_frequency(voice, _phrase[i]);
    snd_voice_start(voice);
    sys_sleep_ms(NOTE_MS - 50);
    snd_voice_stop(voice);
    sys_sleep_ms(50);
  }
  sys_sleep_ms(400);
}

static void _sweep(snd_voice_t *voice) {
  snd_voice_set_frequency(voice, 130.81f); // C3
  snd_voice_set_duty(voice, 0.5f);
  snd_voice_start(voice);
  for (int i = 0; i <= 100; i++) {
    int j = i <= 50 ? i : 100 - i;
    snd_voice_set_duty(voice, 0.5f - 0.45f * (float)j / 50.0f);
    sys_sleep_ms(30);
  }
  snd_voice_stop(voice);
  sys_sleep_ms(500);
}

static void _drums(snd_voice_t *hat, snd_voice_t *snare) {
  for (int bar = 0; bar < 2; bar++) {
    for (int beat = 0; beat < 8; beat++) {
      snd_voice_t *voice = (beat % 4 == 2) ? snare : hat;
      snd_voice_start(voice);
      sys_sleep_ms(20);
      snd_voice_stop(voice);
      sys_sleep_ms(130);
    }
  }
  sys_sleep_ms(500);
}

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();

  snd_config_t config = {.rate = RATE, .channels = 1};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  if (mixer == NULL) {
    sys_puts("No mixer.\n");
    hw_exit();
    sys_exit();
    return 1;
  }
  snd_voice_t *voices[WAVES];
  for (size_t i = 0; i < WAVES; i++) {
    voices[i] = snd_voice_init_wave(mixer, _waves[i], _phrase[0], 0.4f);
    snd_voice_set_envelope(voices[i], &_note);
  }
  // Noise near the rate is hiss; lower, it's grittier
  snd_voice_t *hat = snd_voice_init_wave(mixer, snd_wave_noise, 40000.0f, 0.3f);
  snd_voice_set_envelope(hat, &_hat);
  snd_voice_t *snare =
      snd_voice_init_wave(mixer, snd_wave_noise, 8000.0f, 0.4f);
  snd_voice_set_envelope(snare, &_snare);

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

  while (true) {
    for (size_t i = 0; i < WAVES; i++) {
      _phrase_on(voices[i]);
    }
    _sweep(voices[1]);
    _drums(hat, snare);
  }
}
