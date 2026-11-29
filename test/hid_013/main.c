#include <picofuse/hid.h>
#include <picofuse/sys.h>
#include <test/test.h>
#if defined(__linux__)
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

// hid_register_evdev(), with Linux's input events written into named pipes, as a
// device would send them: keys pressed, repeating and released, Caps Lock held,
// which toggles once, two fingers on a multi-touch device, events the kernel
// dropped, a contact replaced within a report, a single-touch press before a
// device's first tracking ID, one finger on a single-touch device, and one on a
// device which is turned a quarter, and a mouse, which hovers, and drags with its left
// button. Elsewhere there's no evdev.

#if defined(__linux__)
static struct input_event _buffer[32];
static size_t _count = 0;

static void _event(uint16_t type, uint16_t code, int32_t value) {
  test_assert(_count < 32);
  memset(&_buffer[_count], 0, sizeof(_buffer[0]));
  _buffer[_count].type = type;
  _buffer[_count].code = code;
  _buffer[_count].value = value;
  _count++;
}

static void _syn(void) { _event(EV_SYN, SYN_REPORT, 0); }

static void _send(int fd) {
  size_t bytes = _count * sizeof(_buffer[0]);
  test_assert(write(fd, _buffer, bytes) == (ssize_t)bytes);
  _count = 0;
}

// The next HID event, within a second, or NULL
static hid_event_t *_next(sys_event_queue_t *queue) {
  return (hid_event_t *)sys_event_queue_timed_pop(queue, 1000);
}

static void _key(sys_event_queue_t *queue, uint16_t keycode, hid_state_t has) {
  hid_event_t *event = _next(queue);
  test_assert(event != NULL && event->type == hid_event_type_keycode);
  test_assert(event->data.keycode.keycode == keycode);
  test_assert((event->data.keycode.state & has) == has);
  hid_event_free(event);
}

static void _touch(sys_event_queue_t *queue, uint8_t slot, hid_state_t state, int16_t x,
                   int16_t y) {
  hid_event_t *event = _next(queue);
  test_assert(event != NULL && event->type == hid_event_type_touch);
  test_assert(event->data.touch.slot == slot && (event->data.touch.state & state) == state);
  test_assert(event->data.touch.point.x == x && event->data.touch.point.y == y);
  hid_event_free(event);
}

static int _fifo(const char *path) {
  unlink(path);
  test_assert(mkfifo(path, 0600) == 0);
  return -1;
}
#endif

test_main_hw(0) {
  sys_event_queue_t *queue = sys_event_queue_init(32);
  hid_t *hid = hid_init(queue);
  test_assert(queue != NULL && hid != NULL);
  test_assert(hid_register_evdev(hid, NULL, NULL, NULL) == NULL);
#if !defined(__linux__)
  test_assert(hid_register_evdev(hid, "/dev/input/event0", NULL, NULL) == NULL);
#else
  test_assert(hid_register_evdev(hid, "/nothing/here", NULL, NULL) == NULL);
  char path[64], single[64], late[64], mouse[64];
  snprintf(path, sizeof(path), "/tmp/picofuse_hid_013_%d", (int)getpid());
  snprintf(single, sizeof(single), "/tmp/picofuse_hid_013_single_%d", (int)getpid());
  snprintf(late, sizeof(late), "/tmp/picofuse_hid_013_late_%d", (int)getpid());
  _fifo(path);
  _fifo(single);
  _fifo(late);
  snprintf(mouse, sizeof(mouse), "/tmp/picofuse_hid_013_mouse_%d", (int)getpid());
  _fifo(mouse);
  int marker = 0;
  hid_device_t *device = hid_register_evdev(hid, path, NULL, &marker);
  test_assert(device != NULL && hid_device_userdata(device) == &marker);
  int fd = open(path, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);

  // A pressed, repeating and released
  _event(EV_KEY, KEY_A, 1);
  _syn();
  _event(EV_KEY, KEY_A, 2);
  _syn();
  _event(EV_KEY, KEY_A, 0);
  _syn();
  _send(fd);
  _key(queue, KEYCODE_A, hid_state_on);
  _key(queue, KEYCODE_A, hid_state_on | hid_state_repeat);
  _key(queue, KEYCODE_A, hid_state_off);

  // Caps Lock held, which toggles it once, so B has it
  _event(EV_KEY, KEY_CAPSLOCK, 1);
  _event(EV_KEY, KEY_CAPSLOCK, 2);
  _event(EV_KEY, KEY_CAPSLOCK, 2);
  _event(EV_KEY, KEY_CAPSLOCK, 0);
  _event(EV_KEY, KEY_B, 1);
  _syn();
  _send(fd);
  _key(queue, KEYCODE_CAPSLOCK, hid_state_on);
  _key(queue, KEYCODE_CAPSLOCK, hid_state_off);
  _key(queue, KEYCODE_B, hid_state_on | hid_state_caps_lock);

  // Two fingers, as a multi-touch device reports them: one, then another, the first
  // moved, and both lifted
  _event(EV_ABS, ABS_MT_SLOT, 0);
  _event(EV_ABS, ABS_MT_TRACKING_ID, 5);
  _event(EV_ABS, ABS_MT_POSITION_X, 10);
  _event(EV_ABS, ABS_MT_POSITION_Y, 20);
  _event(EV_KEY, BTN_TOUCH, 1); // not a key, or a touch, on a multi-touch device
  _syn();
  _event(EV_ABS, ABS_MT_SLOT, 1);
  _event(EV_ABS, ABS_MT_TRACKING_ID, 6);
  _event(EV_ABS, ABS_MT_POSITION_X, 30);
  _event(EV_ABS, ABS_MT_POSITION_Y, 40);
  _syn();
  _event(EV_ABS, ABS_MT_SLOT, 0);
  _event(EV_ABS, ABS_MT_POSITION_X, 11);
  _syn();
  _event(EV_ABS, ABS_MT_TRACKING_ID, -1);
  _event(EV_ABS, ABS_MT_SLOT, 1);
  _event(EV_ABS, ABS_MT_TRACKING_ID, -1);
  _event(EV_KEY, BTN_TOUCH, 0);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_on, 10, 20);
  _touch(queue, 1, hid_state_on, 30, 40);
  _touch(queue, 0, hid_state_repeat, 11, 20);
  _touch(queue, 0, hid_state_off, 11, 20);
  _touch(queue, 1, hid_state_off, 30, 40);

  // Events the kernel dropped: what follows, to the next report, is ignored
  _event(EV_SYN, SYN_DROPPED, 0);
  _event(EV_ABS, ABS_MT_SLOT, 0);
  _event(EV_ABS, ABS_MT_TRACKING_ID, 7);
  _syn();
  _event(EV_KEY, KEY_C, 1);
  _syn();
  _send(fd);
  _key(queue, KEYCODE_C, hid_state_on);
  test_assert(sys_event_queue_timed_pop(queue, 100) == NULL);

  // A contact replaced within a report: the last ends where it was, and the next
  // begins where it is
  _event(EV_ABS, ABS_MT_SLOT, 0);
  _event(EV_ABS, ABS_MT_TRACKING_ID, 8);
  _event(EV_ABS, ABS_MT_POSITION_X, 1);
  _event(EV_ABS, ABS_MT_POSITION_Y, 2);
  _syn();
  _event(EV_ABS, ABS_MT_TRACKING_ID, -1);
  _event(EV_ABS, ABS_MT_TRACKING_ID, 9);
  _event(EV_ABS, ABS_MT_POSITION_X, 3);
  _event(EV_ABS, ABS_MT_POSITION_Y, 4);
  _syn();
  _event(EV_ABS, ABS_MT_TRACKING_ID, -1);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_on, 1, 2);
  _touch(queue, 0, hid_state_off, 1, 2);
  _touch(queue, 0, hid_state_on, 3, 4);
  _touch(queue, 0, hid_state_off, 3, 4);

  // A move which is dropped isn't where it's released
  _event(EV_ABS, ABS_MT_TRACKING_ID, 10);
  _event(EV_ABS, ABS_MT_POSITION_X, 5);
  _event(EV_ABS, ABS_MT_POSITION_Y, 5);
  _syn();
  _event(EV_ABS, ABS_MT_POSITION_X, 99);
  _event(EV_SYN, SYN_DROPPED, 0);
  _syn();
  _event(EV_ABS, ABS_MT_TRACKING_ID, -1);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_on, 5, 5);
  _touch(queue, 0, hid_state_off, 5, 5);
  test_assert(sys_event_queue_timed_pop(queue, 100) == NULL);
  close(fd);

  // A device whose BTN_TOUCH comes before its first tracking ID, which is for slot 1:
  // it's a multi-touch device, and slot 0 isn't pressed
  hid_device_t *later = hid_register_evdev(hid, late, NULL, NULL);
  test_assert(later != NULL);
  fd = open(late, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_KEY, BTN_TOUCH, 1);
  _event(EV_ABS, ABS_X, 9);
  _event(EV_ABS, ABS_Y, 9);
  _event(EV_ABS, ABS_MT_SLOT, 1);
  _event(EV_ABS, ABS_MT_TRACKING_ID, 3);
  _event(EV_ABS, ABS_MT_POSITION_X, 50);
  _event(EV_ABS, ABS_MT_POSITION_Y, 60);
  _syn();
  _event(EV_ABS, ABS_MT_TRACKING_ID, -1);
  _event(EV_KEY, BTN_TOUCH, 0);
  _syn();
  _send(fd);
  _touch(queue, 1, hid_state_on, 50, 60);
  _touch(queue, 1, hid_state_off, 50, 60);
  test_assert(sys_event_queue_timed_pop(queue, 100) == NULL);
  close(fd);
  test_assert(hid_deregister(hid, later));
  unlink(late);

  // One finger, as a single-touch device reports it
  hid_device_t *other = hid_register_evdev(hid, single, NULL, NULL);
  test_assert(other != NULL);
  fd = open(single, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_KEY, BTN_TOUCH, 1);
  _event(EV_ABS, ABS_X, 5);
  _event(EV_ABS, ABS_Y, 6);
  _syn();
  _event(EV_ABS, ABS_X, 7);
  _syn();
  _event(EV_KEY, BTN_TOUCH, 0);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_on, 5, 6);
  _touch(queue, 0, hid_state_repeat, 7, 6);
  _touch(queue, 0, hid_state_off, 7, 6);
  close(fd);

  test_assert(hid_deregister(hid, other));

  // Turned: another rotation, or one without a size, which a pipe doesn't report,
  // can't be, and an 800x480 touchscreen turned a quarter has its points turned
  hid_evdev_config_t turned = {.rotation = 45, .width = 800, .height = 480};
  test_assert(hid_register_evdev(hid, single, &turned, NULL) == NULL);
  turned = (hid_evdev_config_t){.rotation = 90};
  test_assert(hid_register_evdev(hid, single, &turned, NULL) == NULL);
  turned = (hid_evdev_config_t){.rotation = 90, .width = 800, .height = 480};
  other = hid_register_evdev(hid, single, &turned, NULL);
  test_assert(other != NULL);
  fd = open(single, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_KEY, BTN_TOUCH, 1);
  _event(EV_ABS, ABS_X, 100);
  _event(EV_ABS, ABS_Y, 200);
  _syn();
  _event(EV_KEY, BTN_TOUCH, 0);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_on, 200, 699);
  _touch(queue, 0, hid_state_off, 200, 699);
  close(fd);
  test_assert(hid_deregister(hid, other));

  // A mouse, 100x50, whose pointer starts in the middle: moved, which is a hover, its
  // left button pressed, moved, which is a drag, kept within it, and released, and its
  // right button, which is a key
  hid_evdev_config_t sized = {.width = 100, .height = 50, .exclusive = true};
  test_assert(hid_register_evdev(hid, mouse, &sized, NULL) == NULL); // a pipe can't be had
  sized.exclusive = false;
  hid_device_t *pointer = hid_register_evdev(hid, mouse, &sized, NULL);
  test_assert(pointer != NULL);
  fd = open(mouse, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_REL, REL_X, 10);
  _event(EV_REL, REL_Y, 5);
  _syn();
  _event(EV_KEY, BTN_LEFT, 1);
  _syn();
  _event(EV_REL, REL_X, -100);
  _syn();
  _event(EV_KEY, BTN_LEFT, 0);
  _syn();
  _event(EV_KEY, BTN_RIGHT, 1);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_hover, 60, 30);
  _touch(queue, 0, hid_state_on, 60, 30);
  _touch(queue, 0, hid_state_repeat, 0, 30);
  _touch(queue, 0, hid_state_off, 0, 30);
  _key(queue, BTN_RIGHT, hid_state_on);
  close(fd);
  test_assert(hid_deregister(hid, pointer));

  // A new mouse, as a pipe can't say it's one: pressed in the same report as its
  // first movement, which is the pointer's, then moved, dropped, and moved again,
  // which is from where it was before what was dropped
  pointer = hid_register_evdev(hid, mouse, &sized, NULL);
  test_assert(pointer != NULL);
  fd = open(mouse, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_KEY, BTN_LEFT, 1);
  _event(EV_REL, REL_X, 10);
  _syn();
  _event(EV_KEY, BTN_LEFT, 0);
  _syn();
  _event(EV_REL, REL_X, 20);
  _event(EV_SYN, SYN_DROPPED, 0);
  _syn();
  _event(EV_REL, REL_X, 1);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_on, 60, 25);
  _touch(queue, 0, hid_state_off, 60, 25);
  _touch(queue, 0, hid_state_hover, 61, 25);
  test_assert(sys_event_queue_timed_pop(queue, 100) == NULL);
  close(fd);
  test_assert(hid_deregister(hid, pointer));

  // And one pressed before it's known to be a mouse, which is a key, and released
  // as one
  pointer = hid_register_evdev(hid, mouse, &sized, NULL);
  test_assert(pointer != NULL);
  fd = open(mouse, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_KEY, BTN_LEFT, 1);
  _syn();
  _event(EV_REL, REL_X, 5);
  _syn();
  _event(EV_KEY, BTN_LEFT, 0);
  _syn();
  _send(fd);
  _key(queue, BTN_LEFT, hid_state_on);
  _touch(queue, 0, hid_state_hover, 55, 25);
  _key(queue, BTN_LEFT, hid_state_off);
  test_assert(sys_event_queue_timed_pop(queue, 100) == NULL);
  close(fd);
  test_assert(hid_deregister(hid, pointer));

  // A mouse over a picture turned 180 moves its pointer the other way, so it moves the
  // way it's seen, and one at half speed moves half as far, the halves adding up
  hid_evdev_config_t turned_pointer = {.width = 100, .height = 50, .pointer_rotation = 45};
  test_assert(hid_register_evdev(hid, mouse, &turned_pointer, NULL) == NULL);
  turned_pointer.pointer_rotation = 180;
  pointer = hid_register_evdev(hid, mouse, &turned_pointer, NULL);
  test_assert(pointer != NULL);
  fd = open(mouse, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_REL, REL_X, 10);
  _event(EV_REL, REL_Y, 5);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_hover, 40, 20);
  close(fd);
  test_assert(hid_deregister(hid, pointer));
  hid_evdev_config_t slow = {.width = 100, .height = 50, .pointer_speed = 0.5f};
  pointer = hid_register_evdev(hid, mouse, &slow, NULL);
  test_assert(pointer != NULL);
  fd = open(mouse, O_WRONLY | O_NONBLOCK);
  test_assert(fd >= 0);
  _event(EV_REL, REL_X, 1);
  _syn();
  _event(EV_REL, REL_X, 1);
  _syn();
  _send(fd);
  _touch(queue, 0, hid_state_hover, 50, 25);
  _touch(queue, 0, hid_state_hover, 51, 25);
  close(fd);
  test_assert(hid_deregister(hid, pointer));
  unlink(mouse);
  test_assert(hid_deregister(hid, device));
  unlink(single);
  unlink(path);
#endif
  hid_deinit(hid);
  sys_event_queue_deinit(queue);
}
