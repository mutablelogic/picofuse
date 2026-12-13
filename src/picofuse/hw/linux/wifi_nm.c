#include "../posix/private.h"
#include <picofuse/hw.h>
#include <picofuse/sys.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

// Wi-Fi on Linux, through NetworkManager's D-Bus API, as on Raspberry Pi OS and
// Ubuntu, where NetworkManager runs wpa_supplicant and owns the radio.
//
// A thread of its own owns the bus, as sd-bus isn't thread-safe, and does what's
// asked of it through a pipe, and polls: a scan's time, a join's active
// connection, and the device's state, every RUN_MS while scanning or joining,
// and every IDLE_MS otherwise, to see it connect or disconnect. Callbacks come
// from that thread: replacing or detaching the callback from another waits for
// one which is running, and a handle deinitialized from one is released as the
// thread ends.
//
// NetworkManager asks polkit whether a scan or a connection is allowed, which for
// a program outside a desktop session, as a service, is usually only with a rule
// which allows it. Without one, a scan reports the access points it last found,
// which it scans for itself, and joining fails, with hw_wifi_event_error.
//
// A network's joined with a connection which isn't saved (persist "volatile"),
// so it goes when it's left. There's no access point yet: NULL.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

#define NM_SERVICE "org.freedesktop.NetworkManager"
#define NM_PATH "/org/freedesktop/NetworkManager"
#define NM_IFACE "org.freedesktop.NetworkManager"
#define NM_DEVICE "org.freedesktop.NetworkManager.Device"
#define NM_WIRELESS "org.freedesktop.NetworkManager.Device.Wireless"
#define NM_AP "org.freedesktop.NetworkManager.AccessPoint"
#define NM_ACTIVE "org.freedesktop.NetworkManager.Connection.Active"

#define NM_ACTIVE_ACTIVATED 2u
#define NM_ACTIVE_DEACTIVATED 4u

#define NM_DEVICE_TYPE_WIFI 2u
#define NM_STATE_PREPARE 40u
#define NM_STATE_ACTIVATED 100u

// Reasons a device failed, from NMDeviceStateReason
#define NM_REASON_NO_SECRETS 7u
#define NM_REASON_SUPPLICANT_DISCONNECT 8u
#define NM_REASON_SUPPLICANT_CONFIG_FAILED 9u
#define NM_REASON_SUPPLICANT_TIMEOUT 11u
#define NM_REASON_SSID_NOT_FOUND 53u

// Access point flags, from NM80211ApFlags and NM80211ApSecurityFlags
#define NM_AP_PRIVACY 0x1u
#define NM_SEC_PAIR_TKIP 0x4u
#define NM_SEC_PAIR_CCMP 0x8u
#define NM_SEC_KEY_MGMT_PSK 0x100u
#define NM_SEC_KEY_MGMT_802_1X 0x200u
#define NM_SEC_KEY_MGMT_SAE 0x400u

#define RUN_MS 500
#define IDLE_MS 2000
#define SCAN_TIMEOUT_MS 15000
#define STATUS_MS (60 * 1000)

///////////////////////////////////////////////////////////////////////////////
// TYPES

enum { REQUEST_NONE = 0, REQUEST_SCAN = 1, REQUEST_CONNECT = 2, REQUEST_DISCONNECT = 4 };

struct hw_wifi_t {
  pthread_mutex_t lock; // guards everything below which the thread and callers share
  pthread_cond_t idle;  // signalled as a callback returns
  pthread_t thread;
  bool started;         // the thread's running
  int wake[2];          // a pipe, which a request or deinit writes to
  bool active;          // between a successful init and hw_wifi_deinit()
  bool stopping;
  bool deferred;        // deinitialized from a callback, so released as the thread ends

  hw_wifi_callback_t callback;
  void *userdata;
  unsigned callbacks; // callbacks running

  // What's asked, and the network and password to join
  unsigned requests;
  bool scanning, connecting, joined, cancel;
  hw_wifi_network_t join;
  char *password;

  // The thread's own, once it's started
  sd_bus *bus;
  char *device;    // the device's object path
  char ifname[32]; // its interface, such as "wlan0"
  char *joining;   // a join's active connection's object path, while it's joining
  int64_t scan_since;
  uint64_t scan_deadline;
  hw_wifi_network_t network; // the network it's joined
  uint64_t status_ts;
};

///////////////////////////////////////////////////////////////////////////////
// GLOBALS

// There's one radio, as on a Pico
static struct hw_wifi_t _hw_wifi = {
    .lock = PTHREAD_MUTEX_INITIALIZER, .idle = PTHREAD_COND_INITIALIZER, .wake = {-1, -1}};

///////////////////////////////////////////////////////////////////////////////
// D-BUS

// A copy from sys_malloc(), freed with sys_free(), so it's in the default arena
// when there is one; strings from sd-bus are its own, and freed with free()
static char *_nm_strdup(const char *s) {
  size_t n = strlen(s) + 1;
  char *copy = sys_malloc(n);
  if (copy != NULL) {
    memcpy(copy, s, n);
  }
  return copy;
}

static bool _nm_get_u32(sd_bus *bus, const char *path, const char *iface, const char *name,
                        uint32_t *value) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int r = sd_bus_get_property_trivial(bus, NM_SERVICE, path, iface, name, &error, 'u', value);
  sd_bus_error_free(&error);
  return r >= 0;
}

static bool _nm_get_string(sd_bus *bus, const char *path, const char *iface, const char *name,
                           char **value) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int r = sd_bus_get_property_string(bus, NM_SERVICE, path, iface, name, &error, value);
  sd_bus_error_free(&error);
  return r >= 0;
}

// An object path property, such as the active access point
static bool _nm_get_path(sd_bus *bus, const char *path, const char *iface, const char *name,
                         char **value) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  const char *p = NULL;
  int r = sd_bus_get_property(bus, NM_SERVICE, path, iface, name, &error, &reply, "o");
  if (r >= 0) {
    r = sd_bus_message_read(reply, "o", &p);
  }
  if (r >= 0) {
    *value = _nm_strdup(p);
  }
  sd_bus_message_unref(reply);
  sd_bus_error_free(&error);
  return r >= 0 && *value != NULL;
}

static bool _nm_get_i64(sd_bus *bus, const char *path, const char *iface, const char *name,
                        int64_t *value) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int r = sd_bus_get_property_trivial(bus, NM_SERVICE, path, iface, name, &error, 'x', value);
  sd_bus_error_free(&error);
  return r >= 0;
}

// The channel of a frequency, in MHz
static uint8_t _nm_channel(uint32_t mhz) {
  if (mhz == 2484) {
    return 14;
  }
  if (mhz >= 2412 && mhz <= 2472) {
    return (uint8_t)((mhz - 2407) / 5);
  }
  if (mhz >= 5000 && mhz < 5925) {
    return (uint8_t)((mhz - 5000) / 5);
  }
  if (mhz >= 5950 && mhz <= 7125) {
    return (uint8_t)((mhz - 5950) / 5);
  }
  return 0;
}

// How an access point's secured, from its flags
static hw_wifi_auth_t _nm_auth(uint32_t flags, uint32_t wpa, uint32_t rsn) {
  unsigned auth = 0;
  if (wpa & NM_SEC_KEY_MGMT_PSK) {
    auth |= (wpa & NM_SEC_PAIR_CCMP) ? hw_wifi_auth_wpa_aes : 0;
    auth |= (wpa & NM_SEC_PAIR_TKIP) ? hw_wifi_auth_wpa_tkip : 0;
  }
  if (rsn & NM_SEC_KEY_MGMT_PSK) {
    auth |= (rsn & NM_SEC_PAIR_CCMP) ? hw_wifi_auth_wpa2_aes : 0;
    auth |= (rsn & NM_SEC_PAIR_TKIP) ? hw_wifi_auth_wpa2_tkip : 0;
  }
  if ((wpa | rsn) & NM_SEC_KEY_MGMT_SAE) {
    auth |= hw_wifi_auth_wpa3_sae;
  }
  if ((wpa | rsn) & NM_SEC_KEY_MGMT_802_1X) {
    auth |= hw_wifi_auth_enterprise;
  }
  if (auth == 0) {
    auth = (flags & NM_AP_PRIVACY) ? hw_wifi_auth_wep : hw_wifi_auth_open;
  }
  return (hw_wifi_auth_t)auth;
}

// An access point, from its object path, or false if it's gone, or hidden
static bool _nm_access_point(sd_bus *bus, const char *path, hw_wifi_network_t *network) {
  memset(network, 0, sizeof(*network));
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  const void *ssid = NULL;
  size_t length = 0;
  int r = sd_bus_get_property(bus, NM_SERVICE, path, NM_AP, "Ssid", &error, &reply, "ay");
  if (r >= 0) {
    r = sd_bus_message_read_array(reply, 'y', &ssid, &length);
  }
  if (r >= 0 && length > 0) {
    memcpy(network->ssid, ssid, length > HW_WIFI_SSID_MAX_LENGTH ? HW_WIFI_SSID_MAX_LENGTH : length);
  }
  sd_bus_message_unref(reply);
  sd_bus_error_free(&error);
  if (r < 0 || length == 0) {
    return false;
  }

  char *hw = NULL;
  if (_nm_get_string(bus, path, NM_AP, "HwAddress", &hw)) {
    unsigned b[6];
    if (sscanf(hw, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
      for (int i = 0; i < 6; i++) {
        network->bssid[i] = (uint8_t)b[i];
      }
    }
    free(hw); // sd-bus allocated it
  }
  uint32_t mhz = 0, flags = 0, wpa = 0, rsn = 0;
  uint8_t strength = 0;
  _nm_get_u32(bus, path, NM_AP, "Frequency", &mhz);
  _nm_get_u32(bus, path, NM_AP, "Flags", &flags);
  _nm_get_u32(bus, path, NM_AP, "WpaFlags", &wpa);
  _nm_get_u32(bus, path, NM_AP, "RsnFlags", &rsn);
  sd_bus_get_property_trivial(bus, NM_SERVICE, path, NM_AP, "Strength", NULL, 'y', &strength);
  network->channel = _nm_channel(mhz);
  // NetworkManager's strength is a percentage, which is about twice the dBm above
  // -100
  network->rssi = (int16_t)(strength / 2 - 100);
  network->auth = _nm_auth(flags, wpa, rsn);
  return true;
}

// The Wi-Fi device, by its interface, or the first, and its interface
static bool _nm_find_device(hw_wifi_t *wifi, const char *ifname) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  int r = sd_bus_call_method(wifi->bus, NM_SERVICE, NM_PATH, NM_IFACE, "GetDevices", &error,
                             &reply, NULL);
  if (r >= 0) {
    r = sd_bus_message_enter_container(reply, 'a', "o");
  }
  const char *path = NULL;
  while (r >= 0 && wifi->device == NULL && sd_bus_message_read(reply, "o", &path) > 0) {
    uint32_t type = 0;
    char *name = NULL;
    if (_nm_get_u32(wifi->bus, path, NM_DEVICE, "DeviceType", &type) &&
        type == NM_DEVICE_TYPE_WIFI &&
        _nm_get_string(wifi->bus, path, NM_DEVICE, "Interface", &name) &&
        (ifname == NULL || strcmp(name, ifname) == 0)) {
      wifi->device = _nm_strdup(path);
      snprintf(wifi->ifname, sizeof(wifi->ifname), "%s", name);
    }
    free(name); // sd-bus allocated it
  }
  sd_bus_message_unref(reply);
  sd_bus_error_free(&error);
  return wifi->device != NULL;
}

///////////////////////////////////////////////////////////////////////////////
// CALLBACKS

static void _nm_release(hw_wifi_t *wifi);

// Whether it's the thread, which callbacks come from
static bool _nm_on_thread(hw_wifi_t *wifi) {
  return wifi->started && pthread_equal(pthread_self(), wifi->thread);
}

// Counted while it runs, so the callback isn't replaced or detached under it
static void _nm_notify(hw_wifi_t *wifi, hw_wifi_event_t event, const hw_wifi_network_t *network) {
  pthread_mutex_lock(&wifi->lock);
  hw_wifi_callback_t callback = wifi->callback;
  void *userdata = wifi->userdata;
  if (callback != NULL) {
    wifi->callbacks++;
  }
  pthread_mutex_unlock(&wifi->lock);
  if (callback != NULL) {
    callback(wifi, event, network, userdata);
    pthread_mutex_lock(&wifi->lock);
    wifi->callbacks--;
    pthread_cond_broadcast(&wifi->idle);
    pthread_mutex_unlock(&wifi->lock);
  }
}

///////////////////////////////////////////////////////////////////////////////
// THE THREAD

// Each access point it knows, and then the end of the scan
static void _nm_report_scan(hw_wifi_t *wifi) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  int r = sd_bus_call_method(wifi->bus, NM_SERVICE, wifi->device, NM_WIRELESS,
                             "GetAllAccessPoints", &error, &reply, NULL);
  if (r >= 0) {
    r = sd_bus_message_enter_container(reply, 'a', "o");
  }
  const char *path = NULL;
  while (r >= 0 && sd_bus_message_read(reply, "o", &path) > 0) {
    hw_wifi_network_t network;
    if (_nm_access_point(wifi->bus, path, &network)) {
      _nm_notify(wifi, hw_wifi_event_scan, &network);
    }
  }
  sd_bus_message_unref(reply);
  sd_bus_error_free(&error);

  pthread_mutex_lock(&wifi->lock);
  wifi->scanning = false;
  pthread_mutex_unlock(&wifi->lock);
  _nm_notify(wifi, hw_wifi_event_scan, NULL);
}

// A fresh scan if NetworkManager allows it, which is done once the last scan's
// time changes, or else what it last found
static void _nm_start_scan(hw_wifi_t *wifi) {
  wifi->scan_since = 0;
  _nm_get_i64(wifi->bus, wifi->device, NM_WIRELESS, "LastScan", &wifi->scan_since);
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int r = sd_bus_call_method(wifi->bus, NM_SERVICE, wifi->device, NM_WIRELESS, "RequestScan",
                             &error, NULL, "a{sv}", 0);
  if (r < 0) {
    sys_debugf("wifi", "RequestScan: %s", error.message != NULL ? error.message : strerror(-r));
    sd_bus_error_free(&error);
    _nm_report_scan(wifi);
    return;
  }
  sd_bus_error_free(&error);
  wifi->scan_deadline = sys_timestamp_ms() + SCAN_TIMEOUT_MS;
}

static void _nm_check_scan(hw_wifi_t *wifi) {
  int64_t since = wifi->scan_since;
  _nm_get_i64(wifi->bus, wifi->device, NM_WIRELESS, "LastScan", &since);
  if (since != wifi->scan_since || sys_timestamp_ms() >= wifi->scan_deadline) {
    _nm_report_scan(wifi);
  }
}

// Appends a{sv} entries, each of a key and a value of a signature
static int _nm_append_sv(sd_bus_message *m, const char *key, const char *sig, ...) {
  va_list args;
  va_start(args, sig);
  int r = sd_bus_message_open_container(m, 'e', "sv");
  if (r >= 0) {
    r = sd_bus_message_append(m, "s", key);
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'v', sig);
  }
  if (r >= 0) {
    r = sd_bus_message_appendv(m, sig, args);
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  va_end(args);
  return r;
}

// A connection which isn't saved, for the network, activated on the device
static void _nm_start_connect(hw_wifi_t *wifi) {
  pthread_mutex_lock(&wifi->lock);
  hw_wifi_network_t network = wifi->join;
  char *password = wifi->password;
  wifi->password = NULL;
  pthread_mutex_unlock(&wifi->lock);

  size_t ssid_length = strnlen(network.ssid, HW_WIFI_SSID_MAX_LENGTH);
  sd_bus_message *m = NULL;
  sd_bus_message *reply = NULL;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int r = sd_bus_message_new_method_call(wifi->bus, &m, NM_SERVICE, NM_PATH, NM_IFACE,
                                         "AddAndActivateConnection2");
  // The settings: a{sa{sv}}
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'a', "{sa{sv}}");
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'e', "sa{sv}");
  }
  if (r >= 0) {
    r = sd_bus_message_append(m, "s", "connection");
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'a', "{sv}");
  }
  if (r >= 0) {
    r = _nm_append_sv(m, "type", "s", "802-11-wireless");
  }
  if (r >= 0) {
    r = _nm_append_sv(m, "id", "s", network.ssid);
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'e', "sa{sv}");
  }
  if (r >= 0) {
    r = sd_bus_message_append(m, "s", "802-11-wireless");
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'a', "{sv}");
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'e', "sv");
  }
  if (r >= 0) {
    r = sd_bus_message_append(m, "s", "ssid");
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'v', "ay");
  }
  if (r >= 0) {
    r = sd_bus_message_append_array(m, 'y', network.ssid, ssid_length);
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0) {
    r = _nm_append_sv(m, "mode", "s", "infrastructure");
  }
  // Its access point, where it's known, as others may share its name
  static const uint8_t zero[6] = {0};
  if (r >= 0 && memcmp(network.bssid, zero, sizeof(zero)) != 0) {
    r = sd_bus_message_open_container(m, 'e', "sv");
    if (r >= 0) {
      r = sd_bus_message_append(m, "s", "bssid");
    }
    if (r >= 0) {
      r = sd_bus_message_open_container(m, 'v', "ay");
    }
    if (r >= 0) {
      r = sd_bus_message_append_array(m, 'y', network.bssid, sizeof(network.bssid));
    }
    if (r >= 0) {
      r = sd_bus_message_close_container(m);
    }
    if (r >= 0) {
      r = sd_bus_message_close_container(m);
    }
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0 && password != NULL && password[0] != '\0') {
    r = sd_bus_message_open_container(m, 'e', "sa{sv}");
    if (r >= 0) {
      r = sd_bus_message_append(m, "s", "802-11-wireless-security");
    }
    if (r >= 0) {
      r = sd_bus_message_open_container(m, 'a', "{sv}");
    }
    // WPA3 alone is SAE, and anything else with a password, WPA and WPA2's PSK
    unsigned psk = hw_wifi_auth_wpa_tkip | hw_wifi_auth_wpa_aes | hw_wifi_auth_wpa2_tkip |
                   hw_wifi_auth_wpa2_aes;
    bool sae = (network.auth & hw_wifi_auth_wpa3_sae) && !(network.auth & psk);
    if (r >= 0) {
      r = _nm_append_sv(m, "key-mgmt", "s", sae ? "sae" : "wpa-psk");
    }
    if (r >= 0) {
      r = _nm_append_sv(m, "psk", "s", password);
    }
    if (r >= 0) {
      r = sd_bus_message_close_container(m);
    }
    if (r >= 0) {
      r = sd_bus_message_close_container(m);
    }
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  // The device, any access point, and the options: not saved
  if (r >= 0) {
    r = sd_bus_message_append(m, "oo", wifi->device, "/");
  }
  if (r >= 0) {
    r = sd_bus_message_open_container(m, 'a', "{sv}");
  }
  if (r >= 0) {
    r = _nm_append_sv(m, "persist", "s", "volatile");
  }
  if (r >= 0) {
    r = sd_bus_message_close_container(m);
  }
  if (r >= 0) {
    r = sd_bus_call(wifi->bus, m, 0, &error, &reply);
  }
  if (password != NULL) {
    memset(password, 0, strlen(password));
    sys_free(password);
  }
  // The connection, and the active connection which follows it while it joins
  const char *connection = NULL, *active = NULL;
  if (r >= 0) {
    r = sd_bus_message_read(reply, "oo", &connection, &active);
  }
  if (r >= 0) {
    sys_free(wifi->joining);
    wifi->joining = _nm_strdup(active);
    r = wifi->joining == NULL ? -ENOMEM : r;
  }
  sd_bus_message_unref(m);
  sd_bus_message_unref(reply);

  if (r < 0) {
    sys_debugf("wifi", "AddAndActivateConnection2: %s",
               error.message != NULL ? error.message : strerror(-r));
    sd_bus_error_free(&error);
    pthread_mutex_lock(&wifi->lock);
    wifi->connecting = false;
    pthread_mutex_unlock(&wifi->lock);
    _nm_notify(wifi, hw_wifi_event_error, &network);
    return;
  }
  sd_bus_error_free(&error);
  wifi->network = network;
  _nm_notify(wifi, hw_wifi_event_joining, &network);
}

// The network it's joined: its active access point
static void _nm_active_network(hw_wifi_t *wifi) {
  char *ap = NULL;
  if (_nm_get_path(wifi->bus, wifi->device, NM_WIRELESS, "ActiveAccessPoint", &ap)) {
    if (strcmp(ap, "/") != 0) {
      _nm_access_point(wifi->bus, ap, &wifi->network);
    }
    sys_free(ap);
  }
}

// A join's end: its active connection activated, or deactivated, as it failed,
// or was cancelled, or went, which is read from the device's reason
static void _nm_check_join(hw_wifi_t *wifi) {
  if (wifi->joining == NULL) {
    return;
  }
  uint32_t state = 0;
  bool exists = _nm_get_u32(wifi->bus, wifi->joining, NM_ACTIVE, "State", &state);
  if (exists && state != NM_ACTIVE_ACTIVATED && state != NM_ACTIVE_DEACTIVATED) {
    return;
  }
  sys_free(wifi->joining);
  wifi->joining = NULL;

  if (exists && state == NM_ACTIVE_ACTIVATED) {
    _nm_active_network(wifi);
    pthread_mutex_lock(&wifi->lock);
    wifi->connecting = false;
    wifi->cancel = false;
    wifi->joined = true;
    pthread_mutex_unlock(&wifi->lock);
    wifi->status_ts = sys_timestamp_ms();
    _nm_notify(wifi, hw_wifi_event_connected, &wifi->network);
    return;
  }

  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  uint32_t st = 0, reason = 0;
  if (sd_bus_get_property(wifi->bus, NM_SERVICE, wifi->device, NM_DEVICE, "StateReason", &error,
                          &reply, "(uu)") >= 0) {
    sd_bus_message_read(reply, "(uu)", &st, &reason);
  }
  sd_bus_message_unref(reply);
  sd_bus_error_free(&error);
  pthread_mutex_lock(&wifi->lock);
  bool cancelled = wifi->cancel;
  wifi->connecting = false;
  wifi->cancel = false;
  wifi->joined = false;
  pthread_mutex_unlock(&wifi->lock);
  hw_wifi_event_t event = hw_wifi_event_error;
  if (cancelled) {
    event = hw_wifi_event_disconnected;
  } else if (reason == NM_REASON_NO_SECRETS || reason == NM_REASON_SUPPLICANT_DISCONNECT ||
             reason == NM_REASON_SUPPLICANT_CONFIG_FAILED ||
             reason == NM_REASON_SUPPLICANT_TIMEOUT) {
    event = hw_wifi_event_badauth;
  } else if (reason == NM_REASON_SSID_NOT_FOUND) {
    event = hw_wifi_event_notfound;
  }
  _nm_notify(wifi, event, cancelled ? NULL : &wifi->network);
}

// While it's not joining: connected, by it or anything else, or not, and its
// status each STATUS_MS while it is
static void _nm_check_device(hw_wifi_t *wifi) {
  uint32_t state = 0;
  if (!_nm_get_u32(wifi->bus, wifi->device, NM_DEVICE, "State", &state)) {
    return;
  }
  pthread_mutex_lock(&wifi->lock);
  bool connecting = wifi->connecting;
  bool joined = wifi->joined;
  pthread_mutex_unlock(&wifi->lock);
  if (connecting) {
    return;
  }
  if (state == NM_STATE_ACTIVATED && !joined) {
    _nm_active_network(wifi);
    pthread_mutex_lock(&wifi->lock);
    wifi->joined = true;
    pthread_mutex_unlock(&wifi->lock);
    wifi->status_ts = sys_timestamp_ms();
    _nm_notify(wifi, hw_wifi_event_connected, &wifi->network);
  } else if (state < NM_STATE_PREPARE && joined) {
    pthread_mutex_lock(&wifi->lock);
    wifi->joined = false;
    pthread_mutex_unlock(&wifi->lock);
    _nm_notify(wifi, hw_wifi_event_disconnected, NULL);
  } else if (state == NM_STATE_ACTIVATED && sys_timestamp_ms() - wifi->status_ts >= STATUS_MS) {
    wifi->status_ts = sys_timestamp_ms();
    _nm_active_network(wifi);
    _nm_notify(wifi, hw_wifi_event_status, &wifi->network);
  }
}

static void *_nm_thread(void *arg) {
  hw_wifi_t *wifi = arg;
  for (;;) {
    pthread_mutex_lock(&wifi->lock);
    bool stopping = wifi->stopping;
    unsigned requests = wifi->requests;
    wifi->requests = REQUEST_NONE;
    bool busy = wifi->scanning || wifi->connecting;
    pthread_mutex_unlock(&wifi->lock);
    if (stopping) {
      break;
    }

    if (requests & REQUEST_SCAN) {
      _nm_start_scan(wifi);
    }
    if (requests & REQUEST_CONNECT) {
      _nm_start_connect(wifi);
    }
    if (requests & REQUEST_DISCONNECT) {
      sd_bus_error error = SD_BUS_ERROR_NULL;
      if (sd_bus_call_method(wifi->bus, NM_SERVICE, wifi->device, NM_DEVICE, "Disconnect",
                             &error, NULL, NULL) < 0) {
        sys_debugf("wifi", "Disconnect: %s", error.message != NULL ? error.message : "");
      }
      sd_bus_error_free(&error);
    }

    pthread_mutex_lock(&wifi->lock);
    bool scanning = wifi->scanning;
    pthread_mutex_unlock(&wifi->lock);
    if (scanning && requests == REQUEST_NONE) {
      _nm_check_scan(wifi);
    }
    _nm_check_join(wifi);
    _nm_check_device(wifi);

    // Until the next poll, or a request
    struct pollfd pfd = {.fd = wifi->wake[0], .events = POLLIN};
    if (poll(&pfd, 1, busy || scanning ? RUN_MS : IDLE_MS) > 0) {
      char buf[16];
      while (read(wifi->wake[0], buf, sizeof(buf)) > 0) {
      }
    }
  }

  // Deinitialized from a callback, which couldn't wait for the thread to end, so
  // it's released here, and the thread's detached
  pthread_mutex_lock(&wifi->lock);
  bool deferred = wifi->deferred;
  pthread_mutex_unlock(&wifi->lock);
  if (deferred) {
    _nm_release(wifi);
    pthread_detach(pthread_self());
  }
  return NULL;
}

static void _nm_wake(hw_wifi_t *wifi) {
  char c = 1;
  ssize_t n = write(wifi->wake[1], &c, 1);
  (void)n;
}

///////////////////////////////////////////////////////////////////////////////
// LIFECYCLE

static void _nm_close(hw_wifi_t *wifi) {
  sd_bus_flush_close_unref(wifi->bus);
  wifi->bus = NULL;
  sys_free(wifi->device);
  wifi->device = NULL;
  sys_free(wifi->joining);
  wifi->joining = NULL;
  for (int i = 0; i < 2; i++) {
    if (wifi->wake[i] >= 0) {
      close(wifi->wake[i]);
      wifi->wake[i] = -1;
    }
  }
}

hw_wifi_t *hw_wifi_init_device(const char *device) {
  hw_wifi_t *wifi = &_hw_wifi;
  pthread_mutex_lock(&wifi->lock);
  if (wifi->active) {
    pthread_mutex_unlock(&wifi->lock);
    return NULL;
  }
  wifi->active = true;
  pthread_mutex_unlock(&wifi->lock);

  wifi->callback = NULL;
  wifi->userdata = NULL;
  wifi->requests = REQUEST_NONE;
  wifi->scanning = wifi->connecting = wifi->stopping = wifi->joined = false;
  wifi->cancel = wifi->deferred = wifi->started = false;
  wifi->callbacks = 0;
  wifi->password = NULL;

  bool ok = sd_bus_open_system(&wifi->bus) >= 0 && _nm_find_device(wifi, device) &&
            pipe(wifi->wake) == 0;
  if (ok) {
    for (int i = 0; i < 2; i++) {
      fcntl(wifi->wake[i], F_SETFL, fcntl(wifi->wake[i], F_GETFL) | O_NONBLOCK);
      fcntl(wifi->wake[i], F_SETFD, FD_CLOEXEC);
    }
    // Whether it's joined a network already is reported as it starts
    pthread_mutex_lock(&wifi->lock);
    ok = pthread_create(&wifi->thread, NULL, _nm_thread, wifi) == 0;
    wifi->started = ok;
    pthread_mutex_unlock(&wifi->lock);
  }
  if (!ok) {
    _nm_close(wifi);
    pthread_mutex_lock(&wifi->lock);
    wifi->active = false;
    pthread_mutex_unlock(&wifi->lock);
    return NULL;
  }
  sys_debugf("wifi", "NetworkManager device %s (%s)", wifi->ifname, wifi->device);
  return wifi;
}

// The country's the system's, which NetworkManager doesn't set
hw_wifi_t *hw_wifi_init_client(const char *country_code) {
  (void)country_code;
  return hw_wifi_init_device(NULL);
}

// Not yet: NetworkManager's hotspot
hw_wifi_t *hw_wifi_init_accesspoint(const char *country_code, const char *ssid,
                                    const char *password, hw_wifi_auth_t auth) {
  (void)country_code;
  (void)ssid;
  (void)password;
  (void)auth;
  return NULL;
}

// From another thread, it waits for a callback which is running, so the old one
// isn't called once this returns; from a callback, it can't wait for itself
void hw_wifi_set_callback(hw_wifi_t *wifi, hw_wifi_callback_t callback, void *userdata) {
  if (wifi == NULL) {
    return;
  }
  pthread_mutex_lock(&wifi->lock);
  wifi->callback = callback;
  wifi->userdata = userdata;
  if (!_nm_on_thread(wifi)) {
    while (wifi->callbacks > 0) {
      pthread_cond_wait(&wifi->idle, &wifi->lock);
    }
  }
  pthread_mutex_unlock(&wifi->lock);
}

// Its bus, device and pipe, and the password, and then it's not active
static void _nm_release(hw_wifi_t *wifi) {
  _nm_close(wifi);
  pthread_mutex_lock(&wifi->lock);
  if (wifi->password != NULL) {
    memset(wifi->password, 0, strlen(wifi->password));
    sys_free(wifi->password);
    wifi->password = NULL;
  }
  wifi->started = false;
  wifi->deferred = false;
  wifi->active = false;
  pthread_mutex_unlock(&wifi->lock);
}

// From a callback, which runs on the thread, it can't wait for the thread to end,
// so the thread releases it as it does
void hw_wifi_deinit(hw_wifi_t *wifi) {
  if (wifi == NULL) {
    return;
  }
  pthread_mutex_lock(&wifi->lock);
  if (!wifi->active || wifi->stopping) {
    pthread_mutex_unlock(&wifi->lock);
    return;
  }
  wifi->stopping = true;
  wifi->callback = NULL;
  bool deferred = _nm_on_thread(wifi);
  wifi->deferred = deferred;
  pthread_mutex_unlock(&wifi->lock);
  _nm_wake(wifi);
  if (!deferred) {
    pthread_join(wifi->thread, NULL);
    _nm_release(wifi);
  }
}

///////////////////////////////////////////////////////////////////////////////
// METHODS

bool hw_wifi_scan(hw_wifi_t *wifi) {
  if (wifi == NULL) {
    return false;
  }
  pthread_mutex_lock(&wifi->lock);
  bool ok = wifi->active && !wifi->stopping && !wifi->scanning && !wifi->connecting;
  if (ok) {
    wifi->scanning = true;
    wifi->requests |= REQUEST_SCAN;
  }
  pthread_mutex_unlock(&wifi->lock);
  if (ok) {
    _nm_wake(wifi);
  }
  return ok;
}

bool hw_wifi_connect(hw_wifi_t *wifi, const hw_wifi_network_t *network, const char *password) {
  if (wifi == NULL || network == NULL || network->ssid[0] == '\0') {
    return false;
  }
  // Open, WPA and WPA2 with a key, or WPA3, or unknown, as for a named network:
  // not a network which is only WEP, or an enterprise one, which need settings
  // this doesn't make
  unsigned supported = hw_wifi_auth_open | hw_wifi_auth_wpa_tkip | hw_wifi_auth_wpa_aes |
                       hw_wifi_auth_wpa2_tkip | hw_wifi_auth_wpa2_aes | hw_wifi_auth_wpa3_sae;
  if (network->auth != 0 && !(network->auth & supported)) {
    return false;
  }
  char *copy = password == NULL ? NULL : _nm_strdup(password);
  if (password != NULL && copy == NULL) {
    return false;
  }
  pthread_mutex_lock(&wifi->lock);
  bool ok = wifi->active && !wifi->stopping && !wifi->scanning && !wifi->connecting;
  if (ok) {
    wifi->connecting = true;
    wifi->cancel = false;
    wifi->join = *network;
    wifi->password = copy;
    wifi->requests |= REQUEST_CONNECT;
  }
  pthread_mutex_unlock(&wifi->lock);
  if (ok) {
    _nm_wake(wifi);
  } else {
    sys_free(copy);
  }
  return ok;
}

bool hw_wifi_disconnect(hw_wifi_t *wifi) {
  if (wifi == NULL) {
    return false;
  }
  // Only joined, or joining, which is then cancelled
  pthread_mutex_lock(&wifi->lock);
  bool ok = wifi->active && !wifi->stopping && (wifi->joined || wifi->connecting);
  if (ok) {
    wifi->cancel = wifi->connecting;
    wifi->requests |= REQUEST_DISCONNECT;
  }
  pthread_mutex_unlock(&wifi->lock);
  if (ok) {
    _nm_wake(wifi);
  }
  return ok;
}

bool hw_wifi_get_address(hw_wifi_t *wifi, net_addr_family_t family, net_addr_t *addr) {
  if (wifi == NULL || addr == NULL) {
    return false;
  }
  pthread_mutex_lock(&wifi->lock);
  bool active = wifi->active;
  char ifname[sizeof(wifi->ifname)];
  memcpy(ifname, wifi->ifname, sizeof(ifname));
  pthread_mutex_unlock(&wifi->lock);
  return active && _hw_wifi_get_ifaddr(ifname, family, addr);
}
