#include <picofuse/hw.h>
#include <picofuse/net.h>
#include <picofuse/snd.h>
#include <picofuse/sys.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clip_mp3.h"

// Plays an MP3 with a player, which decodes it in events it posts to the run
// loop, on either core. On a Mac or Linux, the one named, read from its file
// as it's ready; from a TCP connection, named as tcp:address:port, such as
// one from `nc -l 8000 < some.mp3` (then tcp:127.0.0.1:8000); from an
// http:// URL, such as an internet radio station's, which plays until it's
// stopped with ctrl-C. On a Pico with Wi-Fi, built with WIFI_SSID,
// WIFI_PASSWORD and PLAYER_URL in the environment, it joins the network and
// plays that URL. Or else, as on
// a Pico, the 8-second clip from examples/mp3, over and over, from a stream
// of its bytes. On a Pico through a Pico Audio Pack (data on GP9, BCLK on
// GP10, LRCLK on GP11), elsewhere through the default playback device.
//
// Three seconds in, it's paused for one, and at six seconds it goes back to
// one second, the first time through: a connection can't, so it plays on.

#define RATE 44100
#define WORKERS 2

// Connections and URLs: on a Mac or Linux, and a Pico with Wi-Fi
#if !defined(SYSTEM_NAME_PICO) || defined(PICOFUSE_WIFI)
#define _PLAYER_NET 1
#endif
#if defined(SYSTEM_NAME_PICO) && defined(PICOFUSE_WIFI) && defined(PLAYER_URL)
#define _PLAYER_WIFI 1
#endif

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

#if defined(_PLAYER_NET)
// A connection, from tcp:address:port
static sys_iostream_t *_connect(const char *name) {
  char address[64];
  const char *colon = strrchr(name, ':');
  size_t n = colon != NULL ? (size_t)(colon - name) : 0;
  if (n == 0 || n >= sizeof(address)) {
    return NULL;
  }
  memcpy(address, name, n);
  address[n] = '\0';
  net_addr_t addr;
  int port = atoi(colon + 1);
  if (!net_addr_parse(address, &addr) || port <= 0 || port > 65535) {
    return NULL;
  }
  return net_open(net_proto_tcp, &addr, (uint16_t)port, 0);
}
#endif

#if defined(_PLAYER_NET)
// Waits for a byte from a connection, for a second at most
static bool _byte(sys_iostream_t *conn, char *c) {
  for (int i = 0; i < 200; i++) {
    if (sys_iostream_read(conn, c, 1) == 1) {
      return true;
    }
    if (sys_iostream_eof(conn)) {
      return false;
    }
    sys_sleep_ms(5);
  }
  return false;
}

// An http:// URL's body: asked for, and its response's headers read a byte
// at a time, so that what's after them is the player's. Plain HTTP only,
// without redirects
static sys_iostream_t *_http(const char *url) {
  const char *host = url + 7;
  const char *path = strchr(host, '/');
  char name[128];
  size_t n = path != NULL ? (size_t)(path - host) : strlen(host);
  if (n == 0 || n >= sizeof(name)) {
    return NULL;
  }
  memcpy(name, host, n);
  name[n] = '\0';
  uint16_t port = 80;
  char *colon = strchr(name, ':');
  if (colon != NULL) {
    *colon = '\0';
    port = (uint16_t)atoi(colon + 1);
  }
  net_dns_t *dns = net_dns_init(0);
  net_addr_t addr;
  bool found = dns != NULL &&
               net_dns_resolve(dns, name, net_addr_family_v4, &addr);
  net_dns_deinit(dns);
  if (!found) {
    sys_printf("Can't find %s\n", name);
    return NULL;
  }
  sys_iostream_t *conn = net_open(net_proto_tcp, &addr, port, 0);
  if (conn == NULL) {
    return NULL;
  }
  char request[1024];
  int len = snprintf(request, sizeof(request),
                     "GET %s HTTP/1.0\r\nHost: %s\r\n"
                     "User-Agent: picofuse\r\nAccept: */*\r\n\r\n",
                     path != NULL ? path : "/", name);
  if (len <= 0 || (size_t)len >= sizeof(request) ||
      sys_iostream_write(conn, request, (size_t)len) != (size_t)len) {
    sys_iostream_close(conn);
    return NULL;
  }
  // Its status line, then the rest, to the blank line
  char line[256];
  size_t at = 0;
  bool first = true, ok = false;
  char c;
  while (_byte(conn, &c)) {
    if (c == '\r') {
      continue;
    }
    if (c != '\n') {
      if (at + 1 < sizeof(line)) {
        line[at++] = c;
      }
      continue;
    }
    line[at] = '\0';
    if (first) {
      sys_printf("%s\n", line);
      ok = strstr(line, " 200") != NULL;
      first = false;
    } else if (at == 0) {
      if (ok) {
        return conn;
      }
      break;
    }
    at = 0;
  }
  sys_iostream_close(conn);
  return NULL;
}
#endif

#if defined(_PLAYER_WIFI)
static volatile hw_wifi_event_t _joined;
static hw_wifi_network_t _network;
static volatile bool _found, _scanned;

static void _wifi(hw_wifi_t *wifi, hw_wifi_event_t event,
                  const hw_wifi_network_t *network, void *user) {
  (void)wifi;
  (void)user;
  if (event == hw_wifi_event_scan) {
    if (network == NULL) {
      _scanned = true;
    } else if (strcmp(network->ssid, WIFI_SSID) == 0) {
      _network = *network;
      _found = true;
    }
  } else if (event & (hw_wifi_event_connected | hw_wifi_event_disconnected |
                      hw_wifi_event_badauth | hw_wifi_event_notfound |
                      hw_wifi_event_error)) {
    _joined = event;
  }
}

// Joins WIFI_SSID, within half a minute
static hw_wifi_t *_join(void) {
  hw_wifi_t *wifi = hw_wifi_init_client(NULL);
  if (wifi == NULL) {
    return NULL;
  }
  hw_wifi_set_callback(wifi, _wifi, NULL);
  sys_printf("Looking for %s\n", WIFI_SSID);
  uint64_t start = sys_timestamp_ms();
  if (hw_wifi_scan(wifi)) {
    while (!_scanned && sys_timestamp_ms() - start < 30000) {
      hw_poll();
      sys_sleep_ms(100);
    }
  }
  if (_found && hw_wifi_connect(wifi, &_network, WIFI_PASSWORD)) {
    while (_joined == 0 && sys_timestamp_ms() - start < 30000) {
      hw_poll();
      sys_sleep_ms(100);
    }
  }
  if (_joined != hw_wifi_event_connected) {
    sys_printf("Can't join %s\n", WIFI_SSID);
    hw_wifi_deinit(wifi);
    return NULL;
  }
  return wifi;
}
#endif

static sys_iostream_t *_source(void) {
#if defined(_PLAYER_NET)
  if (_path != NULL && strncmp(_path, "tcp:", 4) == 0) {
    return _connect(_path + 4);
  }
  if (_path != NULL && strncmp(_path, "http://", 7) == 0) {
    return _http(_path);
  }
#endif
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

// Ctrl-C, or asked to stop: the run loop ends
static void _signal(sys_env_signal_t signal) {
  (void)signal;
  sys_runloop_shutdown(0);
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
    if (!snd_player_seek(_player, 1000)) {
      sys_puts("Can't seek: playing on\n");
    }
    break;
  }
}

int main(int argc, char *argv[]) {
#if defined(SYSTEM_NAME_PICO)
  sys_init(argc, argv, 0, sys_stdio_rtt); // through a debug probe
#else
  sys_init(argc, argv, 0, sys_stdio_none);
#endif
  hw_init();
#if !defined(SYSTEM_NAME_PICO)
  _path = argc > 1 ? argv[1] : NULL;
#elif defined(_PLAYER_WIFI)
  _path = PLAYER_URL;
  hw_wifi_t *wifi = _join();
  if (wifi == NULL) {
    _path = NULL; // the clip, instead
  }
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
    sys_env_signalhandler(sys_env_signal_int | sys_env_signal_term, _signal);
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
