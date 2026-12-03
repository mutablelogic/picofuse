#include "types.h"
#include <stdarg.h> // for va_list, va_arg
#include <stdbool.h> // for bool
#include <stddef.h> // for size_t, ptrdiff_t
#include <stdint.h> // for uint32_t, uint64_t, int32_t, int64_t

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

/** @brief Get the character representation of a digit for unsigned values.
 *
 * @param num The digit to convert (always < 16).
 * @param flags The printf flags to determine uppercase/lowercase for hex
 * digits.
 * @return The character representation of the digit.
 */
static inline char _sys_printf_putuv_digit(unsigned num,
                                            sys_printf_flags_t flags) {
  if (flags & SYS_PRINTF_FLAG_UPPER) {
    return (num < 10) ? '0' + num : 'A' + (num - 10);
  } else {
    return (num < 10) ? '0' + num : 'a' + (num - 10);
  }
}

/** @brief Negates a 32-bit signed value into its unsigned magnitude, setting
 * the NEG flag if it was negative. Safe against INT32_MIN overflow. */
static inline uint32_t _sys_printf_abs32(int32_t num,
                                          sys_printf_flags_t *flags) {
  if (num < 0) {
    *flags |= SYS_PRINTF_FLAG_NEG;
    return (uint32_t)(-(num + 1)) + 1u;
  }
  return (uint32_t)num;
}

/** @brief Negates a 64-bit signed value into its unsigned magnitude, setting
 * the NEG flag if it was negative. Safe against INT64_MIN overflow. */
static inline uint64_t _sys_printf_abs64(int64_t num,
                                          sys_printf_flags_t *flags) {
  if (num < 0) {
    *flags |= SYS_PRINTF_FLAG_NEG;
    return (uint64_t)(-(num + 1)) + UINT64_C(1);
  }
  return (uint64_t)num;
}

/** @brief The base of the integer conversion, from the printf flags. */
static inline unsigned _sys_printf_base(sys_printf_flags_t flags) {
  if (flags & SYS_PRINTF_FLAG_HEX) {
    return 16;
  } else if (flags & SYS_PRINTF_FLAG_BIN) {
    return 2;
  } else if (flags & SYS_PRINTF_FLAG_OCT) {
    return 8;
  }
  return 10;
}

/** @brief Whether a value has no digits at all: zero, with a precision of
 * zero, as in C ("%.0d" of 0 is ""). */
static inline bool _sys_printf_no_digits(const struct sys_printf_state *state, bool zero) {
  return zero && (state->flags & SYS_PRINTF_FLAG_PRECISION) && state->precision == 0;
}

/** @brief Write a number's digits, already converted, with its sign, base
 * prefix, leading zeros and padding.
 *
 * @param state The printf state containing flags, width and precision.
 * @param digits The digits, most significant first.
 * @param ndigits How many there are, which may be 0.
 * @param base The base, for the prefix.
 * @return The number of characters written to the output.
 *
 * Leading zeros come from the precision, the fewest digits written, when
 * there is one, which overrides the '0' flag as in C; or else from the '0'
 * flag, to fill the width. They're written as they're needed, not buffered,
 * so a precision can be any size.
 */
static size_t _sys_printf_putnum(struct sys_printf_state *state, const char *digits,
                                 size_t ndigits, unsigned base) {
  sys_printf_flags_t flags = state->flags;

  char sign = '\0';
  if (flags & SYS_PRINTF_FLAG_NEG) {
    sign = '-';
  } else if (flags & SYS_PRINTF_FLAG_SIGN) {
    sign = '+';
  } else if (flags & SYS_PRINTF_FLAG_SPACE) {
    sign = ' ';
  }

  // 0x, 0X, 0b or 0
  char prefix[2];
  size_t prefix_len = 0;
  if (flags & SYS_PRINTF_FLAG_PREFIX) {
    if (base == 16) {
      prefix[prefix_len++] = '0';
      prefix[prefix_len++] = (flags & SYS_PRINTF_FLAG_UPPER) ? 'X' : 'x';
    } else if (base == 2) {
      prefix[prefix_len++] = '0';
      prefix[prefix_len++] = 'b';
    } else if (base == 8) {
      prefix[prefix_len++] = '0';
    }
  }

  size_t head = (sign ? 1u : 0u) + prefix_len;
  size_t zeros = 0;
  if (flags & SYS_PRINTF_FLAG_PRECISION) {
    zeros = state->precision > ndigits ? state->precision - ndigits : 0;
  } else if ((flags & SYS_PRINTF_FLAG_PAD) && state->width > head + ndigits) {
    zeros = state->width - head - ndigits;
  }
  size_t len = head + zeros + ndigits;
  size_t padding = state->width > len ? state->width - len : 0;

  size_t total_chars = 0;
  if (!(flags & SYS_PRINTF_FLAG_LEFT)) {
    for (size_t i = 0; i < padding; i++) {
      total_chars += state->putch(state, ' ');
    }
  }
  if (sign) {
    total_chars += state->putch(state, sign);
  }
  for (size_t i = 0; i < prefix_len; i++) {
    total_chars += state->putch(state, prefix[i]);
  }
  for (size_t i = 0; i < zeros; i++) {
    total_chars += state->putch(state, '0');
  }
  for (size_t i = 0; i < ndigits; i++) {
    total_chars += state->putch(state, digits[i]);
  }
  if (flags & SYS_PRINTF_FLAG_LEFT) {
    for (size_t i = 0; i < padding; i++) {
      total_chars += state->putch(state, ' ');
    }
  }
  return total_chars;
}

/** @brief Convert a 32-bit unsigned integer to a string representation based
 * on the printf state.
 *
 * @param state The printf state containing flags, width and precision.
 * @param num The 32-bit unsigned integer to convert.
 * @return The number of characters written to the output.
 *
 * Divides in 32 bits, which is cheaper than _sys_printf_putuv64() on a 32-bit
 * processor; callers must not pass a value that may exceed 32 bits.
 */
size_t _sys_printf_putuv(struct sys_printf_state *state, uint32_t num) {
  char buffer[32]; // 32 binary digits, the most
  char *ptr = &buffer[sizeof(buffer)];
  unsigned base = _sys_printf_base(state->flags);
  if (!_sys_printf_no_digits(state, num == 0)) {
    do {
      *--ptr = _sys_printf_putuv_digit((unsigned)(num % base), state->flags);
      num /= base;
    } while (num > 0);
  }
  return _sys_printf_putnum(state, ptr, (size_t)(&buffer[sizeof(buffer)] - ptr), base);
}

/** @brief Convert a 64-bit unsigned integer to a string representation based
 * on the printf state.
 *
 * @param state The printf state containing flags, width and precision.
 * @param num The 64-bit unsigned integer to convert.
 * @return The number of characters written to the output.
 */
size_t _sys_printf_putuv64(struct sys_printf_state *state, uint64_t num) {
  char buffer[64]; // 64 binary digits, the most
  char *ptr = &buffer[sizeof(buffer)];
  unsigned base = _sys_printf_base(state->flags);
  if (!_sys_printf_no_digits(state, num == 0)) {
    do {
      *--ptr = _sys_printf_putuv_digit((unsigned)(num % base), state->flags);
      num /= base;
    } while (num > 0u);
  }
  return _sys_printf_putnum(state, ptr, (size_t)(&buffer[sizeof(buffer)] - ptr), base);
}

/** @brief Convert an unsigned integer argument to a string representation
 * based on the printf state.
 *
 * @param state The printf state containing flags and width information.
 * @param va The argument list to read the value from.
 * @return The number of characters written to the output.
 *
 * SYS_PRINTF_FLAG_SIZET reads a size_t, which may be wider than 32 bits (it
 * is 64-bit on LP64 hosts like darwin/linux), so it's always routed through
 * the 64-bit path regardless of the host's actual size_t width.
 */
size_t _sys_printf_putu(struct sys_printf_state *state, va_list *va) {
  if (state->flags & SYS_PRINTF_FLAG_SIZET) {
    return _sys_printf_putuv64(state, (uint64_t)va_arg(*va, size_t));
  }
  if (state->flags & SYS_PRINTF_FLAG_LONG) {
    return _sys_printf_putuv64(state, va_arg(*va, uint64_t));
  }

  uint32_t num = (uint32_t)va_arg(*va, unsigned int);
  return _sys_printf_putuv(state, num);
}

/** @brief Convert a signed integer argument to a string representation
 * based on the printf state.
 *
 * @param state The printf state containing flags and width information.
 * @param va The argument list to read the value from.
 * @return The number of characters written to the output.
 *
 * SYS_PRINTF_FLAG_SIZET reads a ptrdiff_t, which may be wider than 32 bits
 * (it is 64-bit on LP64 hosts like darwin/linux), so it's always routed
 * through the 64-bit path regardless of the host's actual ptrdiff_t width.
 */
size_t _sys_printf_putd(struct sys_printf_state *state, va_list *va) {
  if (state->flags & SYS_PRINTF_FLAG_SIZET) {
    ptrdiff_t num = va_arg(*va, ptrdiff_t);
    return _sys_printf_putuv64(state, _sys_printf_abs64((int64_t)num,
                                                          &state->flags));
  }
  if (state->flags & SYS_PRINTF_FLAG_LONG) {
    int64_t num = va_arg(*va, int64_t);
    return _sys_printf_putuv64(state, _sys_printf_abs64(num, &state->flags));
  }

  int32_t num = va_arg(*va, int32_t);
  return _sys_printf_putuv(state, _sys_printf_abs32(num, &state->flags));
}
