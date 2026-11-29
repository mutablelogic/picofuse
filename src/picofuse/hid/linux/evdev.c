#include "../../sys/posix/watch.h"
#include "../private.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

// A Linux input device, through evdev, as a HID device: read on the watcher's
// thread when it's readable (see sys/posix/watch.h), never polled. Keys are
// picofuse's keycodes, which are Linux's, and touches are touch events, from a
// multi-touch device's slots, or a single-touch device's BTN_TOUCH and position,
// or a mouse's pointer, which it moves and whose left button presses it,
// reported when the device ends a report with SYN_REPORT.

///////////////////////////////////////////////////////////////////////////////
// CONSTANTS

// The fingers a multi-touch device is followed for
#define HID_EVDEV_SLOTS 10

// Lock keys, which a repeat mustn't toggle again
#define HID_EVDEV_LOCK(code) ((code) == KEY_CAPSLOCK || (code) == KEY_NUMLOCK || (code) == KEY_SCROLLLOCK)

///////////////////////////////////////////////////////////////////////////////
// TYPES

// A slot's contact as of the last report, and what's pending in the report being
// read, which replaces it at SYN_REPORT, or is forgotten after SYN_DROPPED. A
// tracking ID of -1 is no contact.
typedef struct {
  int32_t id;
  pix_point_t point;
  bool changed; // there's something pending
  int32_t next_id;
  pix_point_t next_point;
} _hid_evdev_slot_t;

typedef struct {
  hid_device_t *device;
  int fd;
  uint16_t rotation;       // its points are turned, for a display which is
  uint16_t width, height;  // its size, in its own points
  int32_t min_x, min_y;    // where its axes start, which turned points are from
  bool relative;           // it's a mouse, which moves its pointer
  int32_t pointer_x, pointer_y; // where its pointer is, within its size, as of
                                // the last report
  int32_t next_x, next_y;  // and in the report being read
  int32_t move_x, move_y;  // how far it moved in the report being read
  uint16_t pointer_rotation; // how its movements are turned, for its picture
  float pointer_speed;     // and how far it moves for each of them
  float carry_x, carry_y;  // what's left over of a movement, at a speed
  bool pointer_down;       // its left button's pressed, as of the last report
  bool pointer_pressed;    // and in the report being read
  bool pointer_moved;      // its pointer moved in the report being read
  int32_t left;            // its left button in the report being read, as an
                           // EV_KEY value, or -1, which is the pointer's or a
                           // key's once the report's read
  bool left_key;           // its left button's down as a key, which it was
                           // before it was known to be a mouse
  bool multitouch; // it's sent a slot's tracking ID, so its slots are used
  bool single;     // what's pending in slot 0 is a single-touch device's
  int slot;        // the slot being reported
  bool dropped;    // the kernel dropped events, so what's read until the next
                   // report is ignored
  _hid_evdev_slot_t slots[HID_EVDEV_SLOTS];
} _hid_evdev_t;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static _hid_evdev_t *_hid_evdev_get(hid_device_t *device) {
  _hid_evdev_t *evdev;
  memcpy(&evdev, device->context, sizeof(evdev));
  return evdev;
}

// A slot's pending contact, which starts as its last
static _hid_evdev_slot_t *_hid_evdev_pending(_hid_evdev_t *evdev, int index) {
  if (index < 0 || index >= HID_EVDEV_SLOTS) {
    return NULL;
  }
  _hid_evdev_slot_t *slot = &evdev->slots[index];
  if (!slot->changed) {
    slot->changed = true;
    slot->next_id = slot->id;
    slot->next_point = slot->point;
  }
  return slot;
}

// What's pending is forgotten, as it was
static void _hid_evdev_discard(_hid_evdev_slot_t *slot) { slot->changed = false; }

// A key pressed, repeating or released, unless it's a lock repeating, or one of a
// touchscreen's own buttons, which are touches
static void _hid_evdev_key(_hid_evdev_t *evdev, uint16_t code, int32_t value) {
  if (code == BTN_LEFT) {
    evdev->left = value; // the pointer's or a key, once the report's read
    return;
  }
  if (code == BTN_TOUCH) {
    if (!evdev->multitouch) {
      _hid_evdev_pending(evdev, 0)->next_id = value != 0 ? 0 : -1;
      evdev->single = true;
    }
    return;
  }
  if ((code >= BTN_TOOL_PEN && code <= BTN_TOOL_QUADTAP) ||
      (value == 2 && HID_EVDEV_LOCK(code))) {
    return;
  }
  hid_state_t state = value == 0   ? hid_state_off
                      : value == 2 ? (hid_state_on | hid_state_repeat)
                                   : hid_state_on;
  hid_event_queue_keycode(evdev->device, state, code);
}

static void _hid_evdev_abs(_hid_evdev_t *evdev, uint16_t code, int32_t value) {
  _hid_evdev_slot_t *slot;
  switch (code) {
  case ABS_MT_SLOT:
    evdev->slot = value;
    break;
  case ABS_MT_TRACKING_ID:
    // The first makes it a multi-touch device, so a single-touch press of slot 0's
    // which is pending isn't one
    if (!evdev->multitouch) {
      evdev->multitouch = true;
      if (evdev->single) {
        _hid_evdev_discard(&evdev->slots[0]);
        evdev->single = false;
      }
    }
    if ((slot = _hid_evdev_pending(evdev, evdev->slot)) != NULL) {
      slot->next_id = value < 0 ? -1 : value;
    }
    break;
  case ABS_MT_POSITION_X:
  case ABS_MT_POSITION_Y:
    if ((slot = _hid_evdev_pending(evdev, evdev->slot)) != NULL) {
      if (code == ABS_MT_POSITION_X) {
        slot->next_point.x = (int16_t)value;
      } else {
        slot->next_point.y = (int16_t)value;
      }
    }
    break;
  case ABS_X:
  case ABS_Y:
    if (!evdev->multitouch) {
      slot = _hid_evdev_pending(evdev, 0);
      if (code == ABS_X) {
        slot->next_point.x = (int16_t)value;
      } else {
        slot->next_point.y = (int16_t)value;
      }
      evdev->single = true;
    }
    break;
  default:
    break;
  }
}

// A point of the touchscreen's, as the picture's, which is turned, from where its
// axes start. Unturned, it's as the device reports it.
static pix_point_t _hid_evdev_turn(const _hid_evdev_t *evdev, pix_point_t point) {
  int32_t w = evdev->width, h = evdev->height;
  if (evdev->rotation == 0) {
    return point;
  }
  pix_point_t p = {.x = (int16_t)(point.x - evdev->min_x), .y = (int16_t)(point.y - evdev->min_y)};
  switch (evdev->rotation) {
  case 90:
    return (pix_point_t){.x = p.y, .y = (int16_t)(w - 1 - p.x)};
  case 180:
    return (pix_point_t){.x = (int16_t)(w - 1 - p.x), .y = (int16_t)(h - 1 - p.y)};
  case 270:
    return (pix_point_t){.x = (int16_t)(h - 1 - p.y), .y = p.x};
  default:
    return p;
  }
}

// A slot's contact, as the picture's
static void _hid_evdev_touch(_hid_evdev_t *evdev, hid_state_t state, pix_point_t point,
                             uint8_t slot) {
  hid_event_queue_touch(evdev->device, state, _hid_evdev_turn(evdev, point), slot, 0);
}

// A size, from an axis's range, and where it starts, or 0 if it doesn't report one
static uint16_t _hid_evdev_range(int fd, unsigned int axis, int32_t *minimum) {
  struct input_absinfo info;
  if (ioctl(fd, EVIOCGABS(axis), &info) != 0 || info.maximum < info.minimum ||
      info.maximum - info.minimum >= UINT16_MAX) {
    return 0;
  }
  *minimum = info.minimum;
  return (uint16_t)(info.maximum - info.minimum + 1);
}

// A mouse moved, which moves its pointer once the report's read
static void _hid_evdev_rel(_hid_evdev_t *evdev, uint16_t code, int32_t value) {
  if (code != REL_X && code != REL_Y) {
    return; // a wheel, say
  }
  evdev->relative = true;
  if (code == REL_X) {
    evdev->move_x += value;
  } else {
    evdev->move_y += value;
  }
  evdev->pointer_moved = true;
}

// A position kept within a size, or else from 0
static int32_t _hid_evdev_clamp(int64_t value, uint16_t size) {
  int64_t max = size > 0 ? (int64_t)size - 1 : INT16_MAX;
  return (int32_t)(value < 0 ? 0 : value > max ? max : value);
}

// Where the pointer moves to, for the report's movement: turned for its picture,
// so it moves the way it's seen, at its speed, with what's left over of a
// fraction kept for the next
static void _hid_evdev_move(_hid_evdev_t *evdev) {
  int32_t dx = evdev->move_x, dy = evdev->move_y;
  evdev->move_x = evdev->move_y = 0;
  int32_t tx, ty;
  switch (evdev->pointer_rotation) {
  case 90:
    tx = dy;
    ty = -dx;
    break;
  case 180:
    tx = -dx;
    ty = -dy;
    break;
  case 270:
    tx = -dy;
    ty = dx;
    break;
  default:
    tx = dx;
    ty = dy;
    break;
  }
  float fx = (float)tx * evdev->pointer_speed + evdev->carry_x;
  float fy = (float)ty * evdev->pointer_speed + evdev->carry_y;
  int32_t ix = (int32_t)fx, iy = (int32_t)fy; // towards zero
  evdev->carry_x = fx - (float)ix;
  evdev->carry_y = fy - (float)iy;
  evdev->next_x = _hid_evdev_clamp((int64_t)evdev->pointer_x + ix, evdev->width);
  evdev->next_y = _hid_evdev_clamp((int64_t)evdev->pointer_y + iy, evdev->height);
}

// The left button, at the end of a report: a mouse's presses its pointer,
// unless it went down as a key, before the device was known to be a mouse,
// when it's released as one, and another device's is a key
static void _hid_evdev_left(_hid_evdev_t *evdev) {
  int32_t value = evdev->left;
  evdev->left = -1;
  if (value < 0) {
    return;
  }
  if (evdev->relative && !evdev->left_key) {
    evdev->pointer_pressed = value != 0;
    return;
  }
  evdev->left_key = value != 0;
  hid_state_t state = value == 0   ? hid_state_off
                      : value == 2 ? (hid_state_on | hid_state_repeat)
                                   : hid_state_on;
  hid_event_queue_keycode(evdev->device, state, BTN_LEFT);
}

// A mouse's pointer, at the end of a report: its button pressed or released
// there, or else it moved, pressed or not, and where it's moved to is where it is
static void _hid_evdev_pointer(_hid_evdev_t *evdev) {
  if (evdev->pointer_moved) {
    _hid_evdev_move(evdev);
  }
  hid_state_t state;
  if (evdev->pointer_pressed != evdev->pointer_down) {
    state = evdev->pointer_pressed ? hid_state_on : hid_state_off;
  } else if (evdev->pointer_moved) {
    state = evdev->pointer_down ? hid_state_repeat : hid_state_hover;
  } else {
    return;
  }
  evdev->pointer_down = evdev->pointer_pressed;
  evdev->pointer_moved = false;
  evdev->pointer_x = evdev->next_x;
  evdev->pointer_y = evdev->next_y;
  // It's the picture's already, so isn't turned as a touchscreen's points are
  pix_point_t point = {.x = (int16_t)evdev->pointer_x, .y = (int16_t)evdev->pointer_y};
  hid_event_queue_touch(evdev->device, state, point, 0, 0);
}

// The end of a report: each slot's pending contact replaces its last. A different
// tracking ID ends the last at its point and begins the next, and the same one
// which has moved is a move.
static void _hid_evdev_report(_hid_evdev_t *evdev) {
  for (uint8_t i = 0; i < HID_EVDEV_SLOTS; i++) {
    _hid_evdev_slot_t *slot = &evdev->slots[i];
    if (!slot->changed) {
      continue;
    }
    slot->changed = false;
    bool moved = slot->next_point.x != slot->point.x || slot->next_point.y != slot->point.y;
    if (slot->id >= 0 && slot->next_id == slot->id) {
      if (moved) {
        _hid_evdev_touch(evdev, hid_state_repeat, slot->next_point, i);
      }
    } else {
      if (slot->id >= 0) {
        _hid_evdev_touch(evdev, hid_state_off, slot->point, i);
      }
      if (slot->next_id >= 0) {
        _hid_evdev_touch(evdev, hid_state_on, slot->next_point, i);
      }
    }
    slot->id = slot->next_id;
    slot->point = slot->next_point;
  }
  evdev->single = false;
  _hid_evdev_left(evdev);
  if (evdev->relative) {
    _hid_evdev_pointer(evdev);
  }
}

// After dropped events, what's pending is forgotten, so it starts again from the
// last report
static void _hid_evdev_forget(_hid_evdev_t *evdev) {
  for (int i = 0; i < HID_EVDEV_SLOTS; i++) {
    _hid_evdev_discard(&evdev->slots[i]);
  }
  evdev->single = false;
  evdev->pointer_pressed = evdev->pointer_down;
  evdev->pointer_moved = false;
  evdev->next_x = evdev->pointer_x;
  evdev->next_y = evdev->pointer_y;
  evdev->move_x = evdev->move_y = 0;
  evdev->left = -1;
}

// On the watcher's thread, each time it's readable: everything that's waiting
static void _hid_evdev_ready(void *context) {
  _hid_evdev_t *evdev = context;
  struct input_event events[32];
  for (;;) {
    ssize_t n = read(evdev->fd, events, sizeof(events));
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break; // nothing more, or it's gone
    }
    for (size_t i = 0; i < (size_t)n / sizeof(events[0]); i++) {
      const struct input_event *e = &events[i];
      if (e->type == EV_SYN && e->code == SYN_DROPPED) {
        evdev->dropped = true;
        _hid_evdev_forget(evdev);
      } else if (e->type == EV_SYN && e->code == SYN_REPORT) {
        if (evdev->dropped) {
          evdev->dropped = false;
          _hid_evdev_forget(evdev);
        } else {
          _hid_evdev_report(evdev);
        }
      } else if (evdev->dropped) {
        continue;
      } else if (e->type == EV_KEY) {
        _hid_evdev_key(evdev, e->code, e->value);
      } else if (e->type == EV_ABS) {
        _hid_evdev_abs(evdev, e->code, e->value);
      } else if (e->type == EV_REL) {
        _hid_evdev_rel(evdev, e->code, e->value);
      }
    }
  }
}

static bool _hid_evdev_deinit(hid_device_t *device, void *userdata) {
  (void)userdata;
  _hid_evdev_t *evdev = _hid_evdev_get(device);
  if (evdev != NULL) {
    _sys_watch_remove(evdev->fd);
    close(evdev->fd);
    sys_free(evdev);
  }
  return true;
}

static const hid_device_callbacks_t _hid_evdev_callbacks = {
    .deinit = _hid_evdev_deinit,
};

///////////////////////////////////////////////////////////////////////////////
// METHODS

hid_device_t *hid_register_evdev(hid_t *instance, const char *path,
                                const hid_evdev_config_t *config, void *userdata) {
  uint16_t rotation = config == NULL ? 0 : config->rotation;
  if (instance == NULL || path == NULL ||
      (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270)) {
    return NULL;
  }
  _hid_evdev_t *evdev = sys_calloc(1, sizeof(*evdev));
  if (evdev == NULL) {
    return NULL;
  }
  do {
    evdev->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  } while (evdev->fd < 0 && errno == EINTR);
  if (evdev->fd < 0) {
    sys_debugf("hid", "evdev: can't open %s: %s", path, strerror(errno));
    sys_free(evdev);
    return NULL;
  }

  // Its size, given, which is from 0, or as its axes report it, from where they
  // start, which turning it needs
  evdev->rotation = rotation;
  evdev->width = config != NULL && config->width > 0 ? config->width : 0;
  evdev->height = config != NULL && config->height > 0 ? config->height : 0;
  if (evdev->width == 0) {
    evdev->width = _hid_evdev_range(evdev->fd, ABS_MT_POSITION_X, &evdev->min_x);
    if (evdev->width == 0) {
      evdev->width = _hid_evdev_range(evdev->fd, ABS_X, &evdev->min_x);
    }
  }
  if (evdev->height == 0) {
    evdev->height = _hid_evdev_range(evdev->fd, ABS_MT_POSITION_Y, &evdev->min_y);
    if (evdev->height == 0) {
      evdev->height = _hid_evdev_range(evdev->fd, ABS_Y, &evdev->min_y);
    }
  }
  // Its events to itself, if it's to have them, which closing it gives back
  if (config != NULL && config->exclusive && ioctl(evdev->fd, EVIOCGRAB, 1) != 0) {
    sys_debugf("hid", "evdev: can't have %s to itself: %s", path, strerror(errno));
    close(evdev->fd);
    sys_free(evdev);
    return NULL;
  }

  // A mouse, which reports moving relatively, whose pointer starts in the middle
  unsigned long rel[(REL_MAX + 8 * sizeof(unsigned long)) / (8 * sizeof(unsigned long))] = {0};
  if (ioctl(evdev->fd, EVIOCGBIT(EV_REL, sizeof(rel)), rel) >= 0) {
    size_t bits = 8 * sizeof(unsigned long);
    evdev->relative = ((rel[REL_X / bits] >> (REL_X % bits)) & 1) != 0 ||
                      ((rel[REL_Y / bits] >> (REL_Y % bits)) & 1) != 0;
  }
  evdev->pointer_x = evdev->next_x = evdev->width / 2;
  evdev->pointer_y = evdev->next_y = evdev->height / 2;
  evdev->left = -1;
  uint16_t pointer_rotation = config == NULL ? 0 : config->pointer_rotation;
  if (pointer_rotation != 0 && pointer_rotation != 90 && pointer_rotation != 180 &&
      pointer_rotation != 270) {
    close(evdev->fd);
    sys_free(evdev);
    return NULL;
  }
  evdev->pointer_rotation = pointer_rotation;
  evdev->pointer_speed =
      config != NULL && config->pointer_speed > 0 ? config->pointer_speed : 1.0f;

  if (rotation != 0 && (evdev->width == 0 || evdev->height == 0)) {
    sys_debugf("hid", "evdev: %s is turned, but has no size", path);
    close(evdev->fd);
    sys_free(evdev);
    return NULL;
  }
  hid_device_t *device = hid_register(instance, "evdev", 0, hid_type_evdev, hid_class_unknown,
                                      0, userdata, _hid_evdev_callbacks);
  if (device == NULL) {
    close(evdev->fd);
    sys_free(evdev);
    return NULL;
  }
  evdev->device = device;
  for (int i = 0; i < HID_EVDEV_SLOTS; i++) {
    evdev->slots[i].id = -1;
  }
  _HID_LOCK();
  memcpy(device->context, &evdev, sizeof(evdev));
  _HID_UNLOCK();

  // Read whenever it's readable, only on the watcher's thread: epoll reports
  // what's waiting already as soon as it's added
  if (!_sys_watch_add(evdev->fd, _hid_evdev_ready, evdev)) {
    hid_deregister(instance, device);
    return NULL;
  }
  return device;
}
