#include <picofuse/hw.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>

#include "clip_mp3.h"

// Plays an MP3: decoded as it's played, its frames written to a stream, which
// a voice plays. On a Mac or Linux, the one named, or else, as on a Pico, an
// 8-second clip built in (clip.mp3), over and over, each time straight on
// from the last, as its LAME tag says where its sound starts and ends. On a
// Pico through a Pico Audio Pack (data on GP9, BCLK on GP10, LRCLK on GP11),
// elsewhere through the default playback device.
//
// The decoder's written to while the stream has room for what it might call
// back with, an MP3 frame's worth; otherwise it waits a little, as the
// mixer plays what's held.

#define RATE 44100
#define HELD 4096   // frames the stream holds, about a tenth of a second
#define CHUNK 512   // bytes written to the decoder at a time
#define MOST 1152   // frames the decoder calls back with at most
#define WAIT_MS 5

typedef struct {
  snd_mixer_t *mixer;
  snd_stream_t *stream;
  snd_voice_t *voice;
  bool ended; // the decoder's called back with its end
} _player_t;

// Frames from the decoder, to the stream: made, and its voice started, with
// the first, at the MP3's rate and channels
static void _decoded(const snd_mp3_info_t *info, uint64_t position,
                     const int16_t *frames, size_t n, void *user) {
  (void)position;
  _player_t *player = user;
  if (n == 0) {
    player->ended = true;
    return;
  }
  if (player->stream == NULL) {
    sys_printf("%u Hz, %s, %u kbit/s, %u.%02u s\n", (unsigned)info->rate,
               info->channels == 2 ? "stereo" : "mono",
               (unsigned)info->bitrate,
               (unsigned)(info->frames / info->rate),
               (unsigned)(info->frames % info->rate * 100 / info->rate));
    player->stream = snd_stream_init(info->rate, info->channels, HELD);
    player->voice = player->stream != NULL
                        ? snd_voice_init_stream(player->mixer, player->stream,
                                                0.8f)
                        : NULL;
  }
  snd_stream_write(player->stream, frames, n);
  if (!snd_voice_playing(player->voice)) {
    snd_voice_start(player->voice);
  }
}

// Writes data to the decoder, as there's room for what it calls back with
static void _write(snd_mp3_t *mp3, _player_t *player, const uint8_t *data,
                   size_t n) {
  size_t written = 0;
  while (written < n) {
    if (player->stream != NULL && snd_stream_room(player->stream) < MOST) {
      sys_sleep_ms(WAIT_MS);
      continue;
    }
    written += snd_mp3_write(mp3, data + written, n - written);
  }
}

// The end of what's written: what the decoder's holding, until its end
static void _flush(snd_mp3_t *mp3, _player_t *player) {
  player->ended = false;
  while (!player->ended) {
    if (player->stream != NULL && snd_stream_room(player->stream) < MOST) {
      sys_sleep_ms(WAIT_MS);
      continue;
    }
    snd_mp3_write(mp3, NULL, 0);
  }
}

// Plays the built-in clip
static void _clip(snd_mp3_t *mp3, _player_t *player) {
  for (size_t at = 0; at < _clip_mp3_len; at += CHUNK) {
    size_t n = _clip_mp3_len - at < CHUNK ? _clip_mp3_len - at : CHUNK;
    _write(mp3, player, _clip_mp3 + at, n);
  }
  _flush(mp3, player);
}

#if !defined(SYSTEM_NAME_PICO)
// Plays a file; false if it can't be opened
static bool _file(snd_mp3_t *mp3, _player_t *player, const char *path) {
  sys_iostream_t *file = sys_file_open(path, sys_iostream_event_read);
  if (file == NULL) {
    return false;
  }
  static char data[CHUNK];
  size_t n;
  while ((n = sys_iostream_read(file, data, sizeof(data))) > 0) {
    _write(mp3, player, (const uint8_t *)data, n);
  }
  sys_iostream_close(file);
  _flush(mp3, player);
  return true;
}
#endif

int main(int argc, char *argv[]) {
  sys_init(argc, argv, 0, sys_stdio_none);
  hw_init();

  snd_config_t config = {.rate = RATE, .channels = 2};
  _player_t player = {.mixer = snd_mixer_init(&config)};
  snd_mp3_t *mp3 = snd_mp3_init(_decoded, &player);
  if (player.mixer == NULL || mp3 == NULL) {
    sys_puts("No mixer or decoder.\n");
    hw_exit();
    sys_exit();
    return 1;
  }

#if defined(SYSTEM_NAME_PICO)
  hw_gpio_t *data = hw_gpio_init(0, 9, hw_gpio_none);
  hw_gpio_t *bclk = hw_gpio_init(0, 10, hw_gpio_none);
  hw_gpio_t *lrclk = hw_gpio_init(0, 11, hw_gpio_none);
  snd_output_t *output = snd_output_init_i2s(data, bclk, lrclk, &config,
                                             snd_mixer_fill, player.mixer);
#else
  snd_output_t *output = snd_output_init(&config, snd_mixer_fill, player.mixer);
#endif
  if (output == NULL) {
    sys_puts("No sound output.\n");
    snd_mp3_deinit(mp3);
    snd_mixer_deinit(player.mixer);
    hw_exit();
    sys_exit();
    return 1;
  }

#if !defined(SYSTEM_NAME_PICO)
  // The file named, to its end
  if (argc > 1) {
    if (!_file(mp3, &player, argv[1])) {
      sys_printf("Can't open %s\n", argv[1]);
    } else {
      snd_stream_write(player.stream, NULL, 0);
      while (snd_voice_playing(player.voice)) {
        sys_sleep_ms(50);
      }
      sys_printf("%u underruns\n",
                 (unsigned)snd_stream_underruns(player.stream));
    }
    snd_output_deinit(output);
    snd_mp3_deinit(mp3);
    snd_voice_deinit(player.voice);
    snd_mixer_deinit(player.mixer);
    snd_stream_deinit(player.stream);
    hw_exit();
    sys_exit();
    return 0;
  }
#endif

  // The clip, over and over, without a gap
  while (true) {
    _clip(mp3, &player);
    sys_printf("%u underruns\n", (unsigned)snd_stream_underruns(player.stream));
  }
}
