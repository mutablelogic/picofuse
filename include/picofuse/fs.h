/**
 * @file fs.h
 * @brief Filesystems.
 * @defgroup Filesystem Filesystem
 * @ingroup Picofuse
 *
 * The Filesystem module mounts FAT and LittleFS filesystems on block devices
 * (see hw/block.h) as volumes, whose files are opened as streams.
 */
#pragma once
#include "fs/volume.h"
#include "fs/file.h"
