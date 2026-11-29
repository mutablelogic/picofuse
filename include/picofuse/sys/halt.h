/**
 * @file sys/halt.h
 * @ingroup SystemSleepHalt
 * @brief Defines the `sys_halt` function.
 * @details This file provides a platform-specific primitive that stops normal
 * execution and never returns.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

///////////////////////////////////////////////////////////////////////////////

/**
 * @brief Halts the system and never returns.
 * @ingroup SystemSleepHalt
 * @details This function stops normal program execution using the
 * platform-specific halt mechanism. Callers should treat this as terminal
 * control flow. On a Pico, it loops with interrupts as they are, after
 * sending what's been written to standard output over USB, so the port
 * stays, and returning from main() halts the same way.
 */
_Noreturn void sys_halt(void);

///////////////////////////////////////////////////////////////////////////////

#ifdef __cplusplus
}
#endif
