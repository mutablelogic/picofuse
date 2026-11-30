#include "fonttool.h"
#include <stdlib.h>
#include <string.h>

// fonttool: turns a font file into C, as a pix_font_t, for picofuse's pix.
//
//   fonttool [-n name] [-r from-to,...] [-o out.c] font.bdf
//
// -n names it pix_font_<name>, from the file's name by default; -r chooses the
// codes, 32-126 (ASCII) by default; -o is the C file, standard output by
// default. Each format is read by its own reader, chosen by the file's
// extension: .bdf only, so far.

bool fonttool_ranges_has(const fonttool_ranges_t *ranges, uint32_t code) {
  for (int i = 0; i < ranges->count; i++) {
    if (code >= ranges->from[i] && code <= ranges->to[i]) {
      return true;
    }
  }
  return false;
}

// "32-126,160-255", in decimal or 0x hex
static bool _ranges(const char *text, fonttool_ranges_t *ranges) {
  ranges->count = 0;
  while (*text != '\0') {
    if (ranges->count == (int)(sizeof(ranges->from) / sizeof(ranges->from[0]))) {
      return false;
    }
    char *end;
    unsigned long from = strtoul(text, &end, 0), to = from;
    if (end == text) {
      return false;
    }
    if (*end == '-') {
      text = end + 1;
      to = strtoul(text, &end, 0);
      if (end == text) {
        return false;
      }
    }
    if (to < from) {
      return false;
    }
    ranges->from[ranges->count] = (uint32_t)from;
    ranges->to[ranges->count++] = (uint32_t)to;
    text = *end == ',' ? end + 1 : end;
    if (*end != ',' && *end != '\0') {
      return false;
    }
  }
  return ranges->count > 0;
}

static int _usage(void) {
  fprintf(stderr, "usage: fonttool [-n name] [-r from-to,...] [-o out.c] font.bdf\n");
  return 2;
}

int main(int argc, char **argv) {
  const char *name = NULL, *out = NULL, *path = NULL;
  fonttool_ranges_t ranges = {.from = {32}, .to = {126}, .count = 1};
  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
      name = argv[++i];
    } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
      out = argv[++i];
    } else if (strcmp(argv[i], "-r") == 0 && i + 1 < argc) {
      if (!_ranges(argv[++i], &ranges)) {
        fprintf(stderr, "fonttool: -r %s isn't ranges, such as 32-126,160-255\n", argv[i]);
        return 2;
      }
    } else if (argv[i][0] == '-' || path != NULL) {
      return _usage();
    } else {
      path = argv[i];
    }
  }
  if (path == NULL) {
    return _usage();
  }

  // Its name, from the file's: "spleen-8x16.bdf" is spleen_8x16
  const char *base = strrchr(path, '/') != NULL ? strrchr(path, '/') + 1 : path;
  const char *ext = strrchr(base, '.');
  char derived[128];
  if (name == NULL) {
    size_t n = ext != NULL ? (size_t)(ext - base) : strlen(base);
    n = n < sizeof(derived) - 1 ? n : sizeof(derived) - 1;
    for (size_t i = 0; i < n; i++) {
      char c = base[i];
      derived[i] = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ? c : '_';
    }
    derived[n] = '\0';
    name = derived;
  }

  FILE *in = fopen(path, "r");
  if (in == NULL) {
    fprintf(stderr, "fonttool: can't open %s\n", path);
    return 1;
  }
  fonttool_font_t font = {0};
  bool ok;
  if (ext != NULL && strcmp(ext, ".bdf") == 0) {
    ok = fonttool_read_bdf(in, path, &ranges, &font);
  } else {
    fprintf(stderr, "fonttool: %s isn't a format it reads: .bdf\n", path);
    ok = false;
  }
  fclose(in);

  FILE *f = ok ? (out != NULL ? fopen(out, "w") : stdout) : NULL;
  if (ok && f == NULL) {
    fprintf(stderr, "fonttool: can't write %s\n", out);
    ok = false;
  }
  if (ok) {
    ok = fonttool_write_c(f, &font, name, base);
    if (out != NULL) {
      ok = fclose(f) == 0 && ok;
    }
  }
  free(font.glyphs);
  return ok ? 0 : 1;
}
