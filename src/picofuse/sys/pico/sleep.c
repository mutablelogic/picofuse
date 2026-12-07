#include <pico/stdlib.h>
#include <pico/time.h>

/**
 * @brief Pauses the execution of the current thread for a specified time.
 *
 * The core waits for an event, woken by an alarm from the SDK's default alarm
 * pool just before the time, and busy-waits the rest, so it's at least the
 * time asked for. In an interrupt, where the SDK can't sleep, it busy-waits.
 */
void sys_sleep_ms(uint32_t ms) {
  absolute_time_t until = make_timeout_time_ms(ms);
  if (__get_current_exception() != 0) {
    busy_wait_until(until);
  } else {
    sleep_until(until);
  }
}
