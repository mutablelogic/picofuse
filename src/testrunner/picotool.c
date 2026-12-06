#include "picotool.h"
#include "serial.h"

#include <picofuse/sys.h>

#include <fcntl.h>
#include <glob.h>
#include <signal.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

// Where a board's USB serial port appears
#if defined(__APPLE__)
#define USB_SERIAL_PATTERN "/dev/cu.usbmodem*"
#else
#define USB_SERIAL_PATTERN "/dev/ttyACM*"
#endif

// How long picotool has for a load, and for anything else, as it can wait for a
// board which doesn't answer for ever
#define PICOTOOL_LOAD_MS 60000u
#define PICOTOOL_OTHER_MS 10000u

// How long it waits for a board in BOOTSEL, as for its buttons
#define BOOTSEL_WAIT_MS 60000u

// How many ports are remembered, from before the test runs
#define USB_SERIAL_MAX 16
#define USB_SERIAL_PATH_MAX 128

extern char **environ;

typedef struct {
  char path[USB_SERIAL_MAX][USB_SERIAL_PATH_MAX];
  size_t count;
} ports_t;

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

// Runs picotool with argv, and returns whether it exited with 0 within limit_ms,
// and before deadline_ms; it's killed if it doesn't
static bool run_picotool(const exec_picotool_opts_t *opts, char *const argv[],
                         uint32_t limit_ms, uint64_t deadline_ms) {
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  if (!opts->verbose) {
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  }
  pid_t pid;
  int rc = posix_spawnp(&pid, opts->picotool, &actions, NULL, argv, environ);
  posix_spawn_file_actions_destroy(&actions);
  if (rc != 0) {
    sys_printf("Error: could not start '%s' (%s)\n", opts->picotool, strerror(rc));
    return false;
  }
  uint64_t end_ms = sys_timestamp_ms() + limit_ms;
  if (end_ms > deadline_ms) {
    end_ms = deadline_ms;
  }
  int status = 0;
  for (;;) {
    pid_t got = waitpid(pid, &status, WNOHANG);
    if (got == pid) {
      return WIFEXITED(status) && WEXITSTATUS(status) == 0;
    }
    if (got < 0 || sys_timestamp_ms() >= end_ms) {
      kill(pid, SIGKILL);
      waitpid(pid, &status, 0);
      if (opts->verbose) {
        sys_printf("testrunner: '%s %s' took too long\n", opts->picotool, argv[1]);
      }
      return false;
    }
    sys_sleep_ms(50);
  }
}

// Whether a board's in BOOTSEL, which picotool info finds
static bool in_bootsel(const exec_picotool_opts_t *opts, uint64_t deadline_ms) {
  char *argv[] = {(char *)opts->picotool, "info", NULL};
  return run_picotool(opts, argv, PICOTOOL_OTHER_MS, deadline_ms);
}

static void list_ports(ports_t *ports) {
  ports->count = 0;
  glob_t found;
  if (glob(USB_SERIAL_PATTERN, 0, NULL, &found) != 0) {
    return;
  }
  for (size_t i = 0; i < found.gl_pathc && ports->count < USB_SERIAL_MAX; i++) {
    sys_sprintf(ports->path[ports->count++], USB_SERIAL_PATH_MAX, "%s", found.gl_pathv[i]);
  }
  globfree(&found);
}

static bool has_port(const ports_t *ports, const char *path) {
  for (size_t i = 0; i < ports->count; i++) {
    if (strcmp(ports->path[i], path) == 0) {
      return true;
    }
  }
  return false;
}

// Opens the port: path, or else a new one, not in before, once it appears
static int open_port(const char *path, const ports_t *before, char *found,
                     uint64_t deadline_ms) {
  while (sys_timestamp_ms() < deadline_ms) {
    if (path != NULL && path[0] != '\0') {
      int fd = serial_open(path, 115200);
      if (fd >= 0) {
        return fd;
      }
    } else {
      ports_t now;
      list_ports(&now);
      for (size_t i = 0; i < now.count; i++) {
        if (!has_port(before, now.path[i])) {
          int fd = serial_open(now.path[i], 115200);
          if (fd >= 0) {
            sys_sprintf(found, USB_SERIAL_PATH_MAX, "%s", now.path[i]);
            return fd;
          }
        }
      }
    }
    sys_sleep_ms(50);
  }
  return -1;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

bool exec_picotool(const exec_picotool_opts_t *opts) {
  if (opts == NULL || opts->picotool == NULL || opts->elf == NULL) {
    return false;
  }
  // Into BOOTSEL, through the running program's reset interface, or its buttons,
  // and loaded, each with its own limit, as the timeout's for the test
  uint64_t deadline_ms = sys_timestamp_ms() + BOOTSEL_WAIT_MS;
  if (!in_bootsel(opts, deadline_ms)) {
    char *reboot[] = {(char *)opts->picotool, "reboot", "-f", "-u", NULL};
    (void)run_picotool(opts, reboot, PICOTOOL_OTHER_MS, deadline_ms);
    bool asked = false;
    while (!in_bootsel(opts, deadline_ms)) {
      if (sys_timestamp_ms() >= deadline_ms) {
        sys_puts("Error: no board in BOOTSEL\n");
        return false;
      }
      if (!asked) {
        sys_puts("testrunner: waiting for a board in BOOTSEL: hold BOOT, and press RESET\n");
        asked = true;
      }
      sys_sleep_ms(250);
    }
  }

  // The ports there are while it's in BOOTSEL, so the test's is the new one
  ports_t before;
  list_ports(&before);
  char *load[] = {(char *)opts->picotool, "load", "-x", "-t", "elf", (char *)opts->elf, NULL};
  if (!run_picotool(opts, load, PICOTOOL_LOAD_MS, UINT64_MAX)) {
    sys_printf("Error: '%s' couldn't load %s\n", opts->picotool, opts->elf);
    return false;
  }
  deadline_ms = opts->timeout == 0 ? UINT64_MAX
                                   : sys_timestamp_ms() + (uint64_t)opts->timeout * 1000u;

  // Read until a marker, opening the port again if the board resets
  char port[USB_SERIAL_PATH_MAX] = {0};
  for (;;) {
    int fd = open_port(port[0] != '\0' ? port : opts->serial, &before, port, deadline_ms);
    if (fd < 0) {
      sys_puts("Error: timed out waiting for the board's USB serial port\n");
      return false;
    }
    bool lost = false;
    bool ok = serial_wait_for_marker(fd, deadline_ms, "[TEST] [EXIT] ", "[PANIC] ", &lost);
    serial_close(fd);
    if (!lost) {
      return ok;
    }
  }
}
