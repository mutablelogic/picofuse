// TJpgDec's configuration for picofuse (see third_party/tjpgd/README.md)
#pragma once

// The stream's read in blocks of this many bytes
#define JD_SZBUF 512

// RGB888 out, which pix converts to each bitmap's format
#define JD_FORMAT 0

// Images can be drawn at 1/2, 1/4 or 1/8 of their size
#define JD_USE_SCALE 1

// Saturation by table, which is faster, for 1 KB of code
#define JD_TBLCLIP 1

// A 32-bit barrel shifter, for 320 bytes more of the work area. 2 would add
// table-driven Huffman decoding, for 6 KB more.
#define JD_FASTDECODE 1
