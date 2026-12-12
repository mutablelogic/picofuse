#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>

// Plays the same phrase on each wave in turn, to hear how they differ: sine,
// square, saw and triangle. Then a held square, its duty swept from square to
// a narrow pulse and back, and a drum pattern: a kick, a sine falling fast in
// pitch; a snare, gritty noise over a short triangle; and a hi-hat, short
// high noise. On a Pico through a Pico Audio Pack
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

// Drums: struck, and dying away while they're held. Stopped before the next
// hit, they're let go quickly but not at once, so they don't click
static const snd_envelope_t _kick = {.decay_ms = 250, .release_ms = 10};
static const snd_envelope_t _snare = {.decay_ms = 150, .release_ms = 10};
static const snd_envelope_t _body = {.decay_ms = 60, .release_ms = 10};
static const snd_envelope_t _hat = {.decay_ms = 30, .release_ms = 10};

typedef struct {
  snd_voice_t *kick;
  snd_voice_t *snare; // noise
  snd_voice_t *body;  // the snare's
  snd_voice_t *hat;
} _drums_t;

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

// A kick's pitch falls from 150 to 50 Hz, as the mixer's next blocks play
static void _kick_hit(snd_voice_t *kick) {
  snd_voice_set_frequency(kick, 150.0f);
  snd_voice_start(kick);
  for (int i = 1; i <= 10; i++) {
    sys_sleep_ms(6);
    snd_voice_set_frequency(kick, 150.0f - 10.0f * (float)i);
  }
}

// Eighth notes: kick on 1 and 3, the "and" of 3 too; snare on 2 and 4; hi-hat
// on every eighth. Each rings until just before the next, then stops
static void _drums(const _drums_t *d) {
  static const char *const _pattern = "K-S-KKS-";
  for (int bar = 0; bar < 4; bar++) {
    for (int beat = 0; beat < 8; beat++) {
      snd_voice_start(d->hat);
      int waited = 0;
      if (_pattern[beat] == 'K') {
        _kick_hit(d->kick);
        waited = 60;
      } else if (_pattern[beat] == 'S') {
        snd_voice_start(d->snare);
        snd_voice_start(d->body);
      }
      sys_sleep_ms(135 - waited);
      snd_voice_stop(d->hat);
      snd_voice_stop(d->snare);
      snd_voice_stop(d->body);
      snd_voice_stop(d->kick);
      sys_sleep_ms(15);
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
  _drums_t drums = {
      .kick = snd_voice_init_wave(mixer, snd_wave_sine, 150.0f, 0.8f),
      .snare = snd_voice_init_wave(mixer, snd_wave_noise, 2000.0f, 0.3f),
      .body = snd_voice_init_wave(mixer, snd_wave_triangle, 180.0f, 0.4f),
      .hat = snd_voice_init_wave(mixer, snd_wave_noise, 40000.0f, 0.15f),
  };
  snd_voice_set_envelope(drums.kick, &_kick);
  snd_voice_set_envelope(drums.snare, &_snare);
  snd_voice_set_envelope(drums.body, &_body);
  snd_voice_set_envelope(drums.hat, &_hat);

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
    _drums(&drums);
  }
}
