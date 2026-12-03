# FatFs R0.16

From <https://elm-chan.org/fsw/ff/> (`ff16.zip`, SHA-256
`99f7dc1f7e095356e4a9e3dbe29959090d8b948afe2bbc5441e52fdf4b85449e`),
unchanged: `source/ff.c`, `ff.h`, `diskio.h`, `ffunicode.c` and the readme
and history, with `LICENSE.txt`. FatFs has no git repository, so it's vendored
rather than a submodule.

Its configuration, `ffconf.h`, and its disk and system functions (`diskio.c`,
`ffsystem.c` upstream) are picofuse's, in `src/picofuse/fs/`.
