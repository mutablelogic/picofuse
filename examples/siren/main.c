#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>

// A siren, through a mixer: one voice, its pitch sweeping up and down between
// 600 and 1200 Hz every two seconds, as it pans from left to right and back
// every four, until it's stopped. On a Pico through a Pico Audio Pack (data on
// GP9, BCLK on GP10, LRCLK on GP11), elsewhere through the default playback
// device.

#define RATE 44100
#define LOW 600.0f
#define HIGH 1200.0f
#define TICK_MS 10

// From 0 up to 1 and back down, over period ticks
static float _triangle(uint32_t tick, uint32_t period) {
  float t = (float)(tick % period) / (float)period;
  return t < 0.5f ? t * 2.0f : 2.0f - t * 2.0f;
}

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();

  snd_config_t config = {.rate = RATE, .channels = 2};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  if (mixer == NULL) {
    sys_puts("No mixer.\n");
    hw_exit();
    sys_exit();
    return 1;
  }
  snd_voice_t *voice = snd_voice_init_wave(mixer, snd_wave_sine, LOW, 0.5f);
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

  snd_voice_start(voice);
  for (uint32_t tick = 0;; tick++) {
    snd_voice_set_frequency(voice, LOW + (HIGH - LOW) *
                                             _triangle(tick, 2000 / TICK_MS));
    snd_voice_set_pan(voice, _triangle(tick, 4000 / TICK_MS) * 2.0f - 1.0f);
    sys_sleep_ms(TICK_MS);
  }
}
