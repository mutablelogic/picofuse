#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>

// Builds a C major chord a note at a time, through a mixer: C, then E, then
// G, half a second apart, then a rest, until it's stopped. Each note's
// plucked: quick to sound, then dying away to a third, and fading out once
// it's stopped. On a Pico through
// a Pico Audio Pack (data on GP9, BCLK on GP10, LRCLK on GP11), elsewhere
// through the default playback device.

#define RATE 44100

static const float _notes[] = {261.63f, 329.63f, 392.00f}; // C4, E4, G4
#define NOTES (sizeof(_notes) / sizeof(_notes[0]))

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
  snd_voice_t *voices[NOTES];
  for (size_t i = 0; i < NOTES; i++) {
    // Their gains add up to less than 1, so it's never clipped
    voices[i] = snd_voice_init_wave(mixer, snd_wave_sine, _notes[i], 0.3f);
    snd_voice_set_envelope(voices[i], &(snd_envelope_t){.attack_ms = 5,
                                                        .decay_ms = 300,
                                                        .sustain = 0.3f,
                                                        .release_ms = 400});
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

  while (true) {
    for (size_t i = 0; i < NOTES; i++) {
      snd_voice_start(voices[i]);
      sys_sleep_ms(500);
    }
    sys_sleep_ms(500);
    for (size_t i = 0; i < NOTES; i++) {
      snd_voice_stop(voices[i]);
    }
    sys_sleep_ms(500);
  }
}
