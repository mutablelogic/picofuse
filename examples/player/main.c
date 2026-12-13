#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <string.h>

#include "clip_mp3.h"

// Plays an MP3 with a player, which decodes it in events it posts to the run
// loop, on either core. On a Mac or Linux, the one named, read from its file
// as it's ready; or else, as on a Pico, the 8-second clip from examples/mp3,
// over and over, from a stream of its bytes. On a Pico through a Pico Audio
// Pack (data on GP9, BCLK on GP10, LRCLK on GP11), elsewhere through the
// default playback device.
//
// Three seconds in, it's paused for one, and at six seconds it goes back to
// one second, the first time through.

#define RATE 44100
#define WORKERS 2

static snd_player_t *_player;
static const char *_path; // or NULL, for the clip
static sys_atomic_t _step;
static uint64_t _start_ms;

// The clip, from a copy of its bytes
static sys_iostream_t *_clip(void) {
  static char *copy = NULL;
  if (copy == NULL) {
    copy = sys_malloc(_clip_mp3_len + 1);
    if (copy == NULL) {
      return NULL;
    }
  }
  sys_iostream_t *source = sys_string_open(copy, _clip_mp3_len + 1);
  if (source != NULL) {
    sys_iostream_write(source, (const char *)_clip_mp3, _clip_mp3_len);
    sys_iostream_seek(source, 0, true);
  }
  return source;
}

static sys_iostream_t *_source(void) {
#if !defined(SYSTEM_NAME_PICO)
  if (_path != NULL) {
    return sys_file_open(_path, sys_iostream_event_read);
  }
#endif
  return _clip();
}

// What it's doing, as it changes. Played to its end, the file's done, or
// the clip's played again
static void _changed(snd_player_t *player, const snd_player_state_t *state,
                     void *user) {
  (void)user;
  static const char *events[] = {"Stopped", "Playing", "Paused", "Ended",
                                 "Failed"};
  sys_printf("%s, at %u ms of %u, %u underruns\n", events[state->event],
             (unsigned)state->position_ms, (unsigned)state->duration_ms,
             (unsigned)state->underruns);
  if (state->event == snd_player_failed ||
      (state->event == snd_player_ended && _path != NULL)) {
    sys_runloop_shutdown(state->event == snd_player_ended ? 0 : 1);
  } else if (state->event == snd_player_ended) {
    snd_player_play(player, _clip());
  }
}

static void _event(sys_event_t event) {
  if (snd_player_event_owned(event)) {
    snd_player_pump(event);
  }
}

// The first time through: paused, resumed, and back to the start, by one
// worker, each in turn
static void _poll(void) {
  static const struct {
    uint32_t at_ms;
    const char *what;
  } script[] = {
      {3000, "Pausing"},
      {4000, "Resuming"},
      {6000, "Back to one second"},
  };
  uint32_t step = sys_atomic_get(&_step);
  if (step >= sizeof(script) / sizeof(script[0]) ||
      sys_timestamp_ms() - _start_ms < script[step].at_ms ||
      !sys_atomic_compare_swap(&_step, &step, step + 1)) {
    return;
  }
  sys_printf("%s, at %u ms\n", script[step].what,
             (unsigned)snd_player_state(_player).position_ms);
  switch (step) {
  case 0:
    snd_player_pause(_player);
    break;
  case 1:
    snd_player_resume(_player);
    break;
  default:
    snd_player_seek(_player, 1000);
    break;
  }
}

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();
#if !defined(SYSTEM_NAME_PICO)
  _path = argc > 1 ? argv[1] : NULL;
#endif

  snd_config_t config = {.rate = RATE, .channels = 2};
  snd_mixer_t *mixer = snd_mixer_init(&config);
  sys_event_queue_t *queue = sys_event_queue_init(16);
  _player = snd_player_init_mp3(queue, mixer, _changed, NULL);
  if (_player == NULL) {
    sys_puts("No mixer or player.\n");
    hw_exit();
    sys_exit();
    return 1;
  }

#if defined(SYSTEM_NAME_PICO)
  hw_gpio_t *data = hw_gpio_init(0, 9, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, 10, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, 11, hw_gpio_none);
  snd_output_t *output = snd_output_init_i2s(data, bclk, lrclk, &config,
                                             snd_mixer_fill, mixer);
#else
  snd_output_t *output = snd_output_init(&config, snd_mixer_fill, mixer);
#endif
  if (output == NULL) {
    sys_puts("No sound output.\n");
    snd_mixer_deinit(mixer);
    snd_player_deinit(_player);
    hw_exit();
    sys_exit();
    return 1;
  }

  sys_iostream_t *source = _source();
  if (source == NULL) {
    sys_printf("Can't open %s\n", _path != NULL ? _path : "the clip");
  } else {
    _start_ms = sys_timestamp_ms();
    snd_player_play(_player, source);
    sys_runloop_run(WORKERS, queue, NULL, _event, _poll, NULL);
  }

  // The mixer's let go of the player's stream before it's freed
  snd_output_deinit(output);
  snd_mixer_deinit(mixer);
  snd_player_deinit(_player);
  sys_event_queue_deinit(queue);
  hw_exit();
  sys_exit();
  return 0;
}
