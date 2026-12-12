#include "../private.h"
#include <SDL3/SDL.h>
#include <picofuse/sys.h>
#include <string.h>

// Out through SDL3's default playback device: an audio stream, which SDL
// converts to the device's rate and channels, and asks for more of from its
// audio thread. The callback fills a block at a time into a buffer, which is
// put on the stream. Outputs come from a static pool; their buffers from the
// heap, as their size is the caller's.

///////////////////////////////////////////////////////////////////////////////
// TYPES

struct snd_output_t {
  sys_atomic_t used;
  SDL_AudioStream *stream;
  int16_t *buf;
  size_t frames;
  uint32_t rate;
  uint8_t channels;
  snd_output_callback_t callback;
  void *userdata;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

static snd_output_t _snd_output_pool[SND_OUTPUT_CAPACITY];

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static snd_output_t *_snd_output_alloc(void) {
  for (size_t i = 0; i < SND_OUTPUT_CAPACITY; i++) {
    uint32_t expected = 0;
    if (sys_atomic_compare_swap(&_snd_output_pool[i].used, &expected, 1)) {
      return &_snd_output_pool[i];
    }
  }
  return NULL;
}

static void _snd_output_free(snd_output_t *output) {
  sys_free(output->buf);
  output->buf = NULL;
  output->stream = NULL;
  sys_atomic_set(&output->used, 0);
}

// SDL's audio thread wants at least additional bytes: whole frames, a block
// at a time
static void SDLCALL _snd_output_get(void *userdata, SDL_AudioStream *stream,
                                    int additional, int total) {
  (void)total;
  snd_output_t *output = userdata;
  size_t frame_bytes = output->channels * sizeof(int16_t);
  size_t wanted = ((size_t)additional + frame_bytes - 1) / frame_bytes;
  while (wanted > 0) {
    size_t frames = wanted < output->frames ? wanted : output->frames;
    memset(output->buf, 0, frames * frame_bytes);
    output->callback(output, output->buf, frames, output->userdata);
    SDL_PutAudioStreamData(stream, output->buf, (int)(frames * frame_bytes));
    wanted -= frames;
  }
}

// SDL itself, once nothing else (such as dev_sdl's windows) uses it
static void _snd_output_quit(void) {
  SDL_QuitSubSystem(SDL_INIT_AUDIO);
  if (SDL_WasInit(0) == 0) {
    SDL_Quit();
  }
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

snd_output_t *snd_output_init(const snd_config_t *config,
                              snd_output_callback_t callback, void *userdata) {
  uint8_t channels;
  size_t frames;
  if (callback == NULL || !_snd_config(config, &channels, &frames)) {
    return NULL;
  }
  snd_output_t *output = _snd_output_alloc();
  if (output == NULL) {
    return NULL;
  }
  output->buf = sys_calloc(frames, channels * sizeof(int16_t));
  if (output->buf == NULL) {
    _snd_output_free(output);
    return NULL;
  }
  output->frames = frames;
  output->rate = config->rate;
  output->channels = channels;
  output->callback = callback;
  output->userdata = userdata;

  // SDL counts its subsystems' inits, so each output has its own
  if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
    sys_debugf("snd", "snd_output_init: SDL_InitSubSystem failed: %s",
               SDL_GetError());
    _snd_output_free(output);
    return NULL;
  }
  SDL_AudioSpec spec = {
      .format = SDL_AUDIO_S16, .channels = channels, .freq = (int)config->rate};
  output->stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                             &spec, _snd_output_get, output);
  if (output->stream == NULL) {
    sys_debugf("snd", "snd_output_init: SDL_OpenAudioDeviceStream failed: %s",
               SDL_GetError());
    _snd_output_quit();
    _snd_output_free(output);
    return NULL;
  }

  // The device starts paused
  if (!SDL_ResumeAudioStreamDevice(output->stream)) {
    sys_debugf("snd", "snd_output_init: SDL_ResumeAudioStreamDevice failed: %s",
               SDL_GetError());
    SDL_DestroyAudioStream(output->stream);
    _snd_output_quit();
    _snd_output_free(output);
    return NULL;
  }
  return output;
}

snd_output_t *snd_output_init_i2s(hw_gpio_t *data, hw_gpio_t *bclk,
                                  hw_gpio_t *lrclk, const snd_config_t *config,
                                  snd_output_callback_t callback,
                                  void *userdata) {
  // No I2S here
  (void)data;
  (void)bclk;
  (void)lrclk;
  (void)config;
  (void)callback;
  (void)userdata;
  return NULL;
}

void snd_output_deinit(snd_output_t *output) {
  if (output == NULL || output->stream == NULL) {
    return;
  }

  // Closes the device, once the callback's returned, if it's running
  SDL_DestroyAudioStream(output->stream);
  _snd_output_quit();
  _snd_output_free(output);
}

///////////////////////////////////////////////////////////////////////////////
// PROPERTIES

uint32_t snd_output_rate(const snd_output_t *output) {
  return output != NULL ? output->rate : 0;
}

uint8_t snd_output_channels(const snd_output_t *output) {
  return output != NULL ? output->channels : 0;
}
