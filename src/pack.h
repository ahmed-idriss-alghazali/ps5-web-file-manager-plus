/*
 * Part of PS5 Web File Manager v1.17 (Enhanced Edition), based on
 * PS5 Web File Manager by owendswang - https://github.com/owendswang/ps5-web-file-manager
 * Added in 2026 by Ahmed Alghazali. License: GPLv3 or later (see LICENSE).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* Streaming archive writer for the compress task.
   ZIP entries are stored (no compression) so multi-gigabyte game data is
   packed at disk speed; ZIP64 records are added only where sizes or offsets
   need them. TAR uses ustar headers plus PAX records for long names and
   files of 8 GiB or more. Output goes through a sequential write callback,
   so any writable WFM target (including SMB/FTP/WebDAV) can receive it. */

#define PACK_FORMAT_ZIP 0
#define PACK_FORMAT_TAR 1

/* Returns 0 on success, or -1 with errno set. */
typedef int (*pack_write_fn)(void *arg, const void *data, size_t size);

typedef struct pack_writer pack_writer_t;

pack_writer_t *pack_open(int format, pack_write_fn write, void *arg);
/* Names are archive-relative with '/' separators; directories need no slash. */
int pack_add_dir(pack_writer_t *pack, const char *name, unsigned int mode,
                 time_t mtime);
int pack_begin_file(pack_writer_t *pack, const char *name, uint64_t size,
                    unsigned int mode, time_t mtime);
int pack_file_data(pack_writer_t *pack, const void *data, size_t size);
/* Fails with EIO when the data written differs from the declared size. */
int pack_end_file(pack_writer_t *pack);
int pack_finish(pack_writer_t *pack);
void pack_free(pack_writer_t *pack);
/* Bytes of archive metadata per entry, for the free-space estimate. */
uint64_t pack_entry_overhead(int format, size_t name_length);
