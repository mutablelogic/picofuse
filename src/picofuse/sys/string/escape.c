#include <picofuse/sys.h>

///////////////////////////////////////////////////////////////////////////////
// PRIVATE METHODS

static inline bool _sys_string_ishex(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

static inline int _sys_string_hexval(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return c - 'A' + 10;
}

// Reads 4 hex digits, stopping at the first byte which isn't one
static bool _sys_string_hex4(const char *str, rune_t *value) {
  rune_t v = 0;
  for (int i = 0; i < 4; i++) {
    if (!_sys_string_ishex(str[i])) {
      return false;
    }
    v = (v << 4) | _sys_string_hexval(str[i]);
  }
  *value = v;
  return true;
}

///////////////////////////////////////////////////////////////////////////////
// PUBLIC METHODS

bool sys_string_parse_escape(const char *str, size_t len, rune_t *rune) {
  if (str == NULL || str[0] != '\\' || (len != 0 && len < 2)) {
    if (rune) {
      *rune = RUNE_ERROR;
    }
    return false;
  }

  size_t want_len = 2; // every case but \uXXXX is a 2-byte escape
  rune_t value;

  switch (str[1]) {
  case '"':
    value = '"';
    break;
  case '\\':
    value = '\\';
    break;
  case '/':
    value = '/';
    break;
  case 'b':
    value = '\b';
    break;
  case 'f':
    value = '\f';
    break;
  case 'n':
    value = '\n';
    break;
  case 'r':
    value = '\r';
    break;
  case 't':
    value = '\t';
    break;
  case 'u': {
    // Checked before reading the hex digits, not after: with len set, str
    // isn't guaranteed to be NUL-terminated, so this has to happen before
    // they're read at all. With len == 0, str is NUL-terminated, and
    // _sys_string_hex4() stops at the first byte which isn't hex, so a
    // premature terminator just fails it rather than reading past it.
    if (len != 0 && len != 6 && len != 12) {
      if (rune) {
        *rune = RUNE_ERROR;
      }
      return false;
    }
    rune_t v;
    if (!_sys_string_hex4(str + 2, &v)) {
      if (rune) {
        *rune = RUNE_ERROR;
      }
      return false;
    }
    want_len = 6;

    // A high surrogate followed by \u and a low one is a UTF-16 pair, which
    // is one rune above U+FFFF. str[6] is safe to read, as str[2..5] were hex.
    rune_t low;
    if (v >= 0xD800 && v <= 0xDBFF && (len == 12 || len == 0) && str[6] == '\\' &&
        str[7] == 'u' && _sys_string_hex4(str + 8, &low) && low >= 0xDC00 &&
        low <= 0xDFFF) {
      v = 0x10000 + ((v - 0xD800) << 10) + (low - 0xDC00);
      want_len = 12;
    } else if (v >= 0xD800 && v <= 0xDFFF) {
      // A lone UTF-16 surrogate - not a valid standalone rune.
      if (rune) {
        *rune = RUNE_ERROR;
      }
      return false;
    }
    value = v;
    break;
  }
  default:
    if (rune) {
      *rune = RUNE_ERROR;
    }
    return false;
  }

  // Nothing may follow the escape: with len set, len must equal
  // want_len exactly (checked here for the single-character escapes;
  // the \uXXXX case above already checked it before reading its
  // digits). With len == 0, str is NUL-terminated, so the byte right
  // after the escape - always safe to read, since every byte of the
  // escape itself is confirmed non-NUL by this point - must be the
  // terminator itself.
  bool exact = (len != 0) ? (len == want_len) : (str[want_len] == '\0');
  if (!exact) {
    if (rune) {
      *rune = RUNE_ERROR;
    }
    return false;
  }

  if (rune) {
    *rune = value;
  }
  return true;
}
