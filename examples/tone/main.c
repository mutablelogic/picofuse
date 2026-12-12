#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>

// Beeps at 440 Hz, half a second on and half off, until it's stopped: on a Pico
// through a Pico Audio Pack (data on GP9, BCLK on GP10, LRCLK on GP11),
// elsewhere through the default playback device.

#define RATE 44100
#define FREQUENCY 440.0f
#define VOLUME 8000.0f

// A sine wave without libm: a point turning round a circle, a small angle a
// sample, which needs only that angle's sine and cosine
static struct {
  float x, y;     // the point
  float c, s;     // the angle's cosine and sine
  uint32_t frame; // frames so far, in the beep's second
} _tone;

static void _tone_init(float frequency, uint32_t rate) {
  float a = 2.0f * 3.14159265f * frequency / (float)rate;
  float a2 = a * a;
  _tone.c = 1.0f - a2 / 2.0f + a2 * a2 / 24.0f;
  _tone.s = a * (1.0f - a2 / 6.0f + a2 * a2 / 120.0f);
  _tone.x = 1.0f;
  _tone.y = 0.0f;
}

static void _fill(snd_output_t *output, int16_t *samples, size_t frames,
                  void *userdata) {
  (void)output;
  (void)userdata;
  for (size_t i = 0; i < frames; i++) {
    if (_tone.frame < RATE / 2) {
      samples[i] = (int16_t)(_tone.y * VOLUME);
    }
    _tone.frame = (_tone.frame + 1) % RATE;
    float x = _tone.x * _tone.c - _tone.y * _tone.s;
    _tone.y = _tone.x * _tone.s + _tone.y * _tone.c;
    _tone.x = x;
  }

  // Rounding drifts it off the circle, so after each block it's put back
  float r2 = _tone.x * _tone.x + _tone.y * _tone.y;
  float k = 1.5f - r2 / 2.0f; // about 1/sqrt(r2), as r2's about 1
  _tone.x *= k;
  _tone.y *= k;
}

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();

  snd_config_t config = {.rate = RATE, .channels = 1};
  _tone_init(FREQUENCY, RATE);
#if defined(SYSTEM_NAME_PICO)
  hw_gpio_t *data = hw_gpio_init(0, 9, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, 10, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, 11, hw_gpio_none);
  snd_output_t *output =
      snd_output_init_i2s(data, bclk, lrclk, &config, _fill, NULL);
#else
  snd_output_t *output = snd_output_init(&config, _fill, NULL);
#endif
  if (output == NULL) {
    sys_puts("No sound output.\n");
    hw_exit();
    sys_exit();
    return 1;
  }

  sys_printf("Playing %.0f Hz at %u frames a second.\n", (double)FREQUENCY,
             snd_output_rate(output));
  while (true) {
    sys_sleep_ms(1000);
  }
}
