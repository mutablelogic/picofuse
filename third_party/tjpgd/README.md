# TJpgDec R0.03

From <https://elm-chan.org/fsw/tjpgd/> (`tjpgd3.zip`, SHA-256
`052fe3efbc9a8be29f31597ad009c5b51a4f6905878eb28569e0ab3d46d0c013`),
with `src/tjpgd.c` and `tjpgd.h`. TJpgDec has no git repository,
so it's vendored rather than a submodule. Its licence is in `tjpgd.c`'s
header: free to use, modify and redistribute, keeping the copyright notice.

Its configuration, `tjpgdcnf.h`, is picofuse's, in `src/picofuse/pix/`, and
`pix/jpeg.h` is picofuse's interface to it.

One change, marked "picofuse": each component's Huffman table is the one the
scan's header (SOS) selects, in `huffid`, rather than always table 0 for Y and
table 1 for Cb and Cr.
