/*
 * Part of PS5 Web File Manager v1.17 (Enhanced Edition), based on
 * PS5 Web File Manager by owendswang - https://github.com/owendswang/ps5-web-file-manager
 * Added in 2026 by Ahmed Alghazali. License: GPLv3 or later (see LICENSE).
 */

#include "pack.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hash.h"

/* Overridable only so tests can exercise ZIP64/PAX paths with small files. */
#ifndef ZIP32_LIMIT
#define ZIP32_LIMIT 0xffffffffULL
#endif
#ifndef TAR_SIZE_LIMIT
#define TAR_SIZE_LIMIT 077777777777ULL
#endif

struct pack_writer {
  int format;
  pack_write_fn write;
  void *arg;
  uint64_t offset;     /* Bytes written to the archive so far. */
  /* Current file. */
  int in_file;
  int zip64;
  uint64_t expected;
  uint64_t written;
  uint64_t header_offset;
  uint32_t crc;
  uint16_t dos_time, dos_date;
  unsigned int mode;
  char *name;
  /* ZIP central directory, built in memory. */
  unsigned char *central;
  size_t central_len, central_cap;
  uint64_t entries;
};

static int
pack_emit(pack_writer_t *pack, const void *data, size_t size) {
  if(!size) return 0;
  if(pack->write(pack->arg, data, size)) return -1;
  pack->offset += size;
  return 0;
}

static void put16(unsigned char *p, uint16_t v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static void put64(unsigned char *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }

static int
central_append(pack_writer_t *pack, const void *data, size_t size) {
  if(pack->central_len + size > pack->central_cap) {
    size_t cap = pack->central_cap ? pack->central_cap * 2 : 64 * 1024;
    unsigned char *grown;
    while(cap < pack->central_len + size) cap *= 2;
    if(!(grown = realloc(pack->central, cap))) {
      errno = ENOMEM;
      return -1;
    }
    pack->central = grown;
    pack->central_cap = cap;
  }
  memcpy(pack->central + pack->central_len, data, size);
  pack->central_len += size;
  return 0;
}

/* Only flag names as UTF-8 when they are; legacy USB names stay raw bytes. */
static int
name_is_utf8(const char *name) {
  const unsigned char *p = (const unsigned char *)name;
  int non_ascii = 0;

  while(*p) {
    int n;
    if(*p < 0x80) { p++; continue; }
    non_ascii = 1;
    if((*p & 0xe0) == 0xc0 && *p >= 0xc2) n = 1;
    else if((*p & 0xf0) == 0xe0) n = 2;
    else if((*p & 0xf8) == 0xf0 && *p <= 0xf4) n = 3;
    else return 0;
    p++;
    while(n--) {
      if((*p & 0xc0) != 0x80) return 0;
      p++;
    }
  }
  return non_ascii;
}

static void
dos_datetime(time_t mtime, uint16_t *dos_time, uint16_t *dos_date) {
  struct tm tm;

  if(!localtime_r(&mtime, &tm) || tm.tm_year < 80) {
    *dos_time = 0;
    *dos_date = (0 << 9) | (1 << 5) | 1; /* 1980-01-01 */
    return;
  }
  if(tm.tm_year > 207) tm.tm_year = 207;
  *dos_time = (uint16_t)((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
  *dos_date = (uint16_t)(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
}

pack_writer_t *
pack_open(int format, pack_write_fn write, void *arg) {
  pack_writer_t *pack;

  if(format != PACK_FORMAT_ZIP && format != PACK_FORMAT_TAR) {
    errno = EINVAL;
    return NULL;
  }
  if(!(pack = calloc(1, sizeof(*pack)))) {
    errno = ENOMEM;
    return NULL;
  }
  pack->format = format;
  pack->write = write;
  pack->arg = arg;
  return pack;
}

void
pack_free(pack_writer_t *pack) {
  if(!pack) return;
  free(pack->name);
  free(pack->central);
  free(pack);
}

uint64_t
pack_entry_overhead(int format, size_t name_length) {
  if(format == PACK_FORMAT_TAR) {
    /* Header, optional PAX header and record, and data padding. */
    return 512 * 3 + (name_length / 512 + 1) * 512 + 511;
  }
  /* Local header, data descriptor, central record, both with ZIP64. */
  return 30 + 20 + 24 + 46 + 28 + 2 * (uint64_t)name_length;
}

/* ---- ZIP ---- */

static int
zip_central_record(pack_writer_t *pack, const char *name, uint32_t crc,
                   uint64_t size, uint64_t header_offset, uint16_t flags,
                   uint16_t dos_time, uint16_t dos_date,
                   uint32_t external_attr) {
  unsigned char record[46];
  unsigned char extra[28];
  size_t extra_len = 0;
  size_t name_len = strlen(name);
  int size64 = size >= ZIP32_LIMIT;
  int offset64 = header_offset >= ZIP32_LIMIT;

  if(size64 || offset64) {
    size_t fields = 4;
    put16(extra, 0x0001);
    if(size64) {
      put64(extra + fields, size);      /* Uncompressed. */
      put64(extra + fields + 8, size);  /* Compressed (stored). */
      fields += 16;
    }
    if(offset64) {
      put64(extra + fields, header_offset);
      fields += 8;
    }
    put16(extra + 2, (uint16_t)(fields - 4));
    extra_len = fields;
  }
  put32(record, 0x02014b50);
  put16(record + 4, (3 << 8) | 45);          /* Made by Unix, spec 4.5. */
  put16(record + 6, size64 || offset64 ? 45 : 20);
  put16(record + 8, flags);
  put16(record + 10, 0);                     /* Stored. */
  put16(record + 12, dos_time);
  put16(record + 14, dos_date);
  put32(record + 16, crc);
  put32(record + 20, size64 ? 0xffffffffu : (uint32_t)size);
  put32(record + 24, size64 ? 0xffffffffu : (uint32_t)size);
  put16(record + 28, (uint16_t)name_len);
  put16(record + 30, (uint16_t)extra_len);
  put16(record + 32, 0);                     /* Comment. */
  put16(record + 34, 0);                     /* Disk. */
  put16(record + 36, 0);                     /* Internal attributes. */
  put32(record + 38, external_attr);
  put32(record + 42, offset64 ? 0xffffffffu : (uint32_t)header_offset);
  if(central_append(pack, record, sizeof(record)) ||
     central_append(pack, name, name_len) ||
     central_append(pack, extra, extra_len)) return -1;
  pack->entries++;
  return 0;
}

static int
zip_local_header(pack_writer_t *pack, const char *name, uint16_t flags,
                 int zip64, uint16_t dos_time, uint16_t dos_date) {
  unsigned char header[30];
  unsigned char extra[20];
  size_t name_len = strlen(name);

  put32(header, 0x04034b50);
  put16(header + 4, zip64 ? 45 : 20);
  put16(header + 6, flags);
  put16(header + 8, 0);
  put16(header + 10, dos_time);
  put16(header + 12, dos_date);
  put32(header + 14, 0);                     /* CRC in the data descriptor. */
  put32(header + 18, zip64 ? 0xffffffffu : 0);
  put32(header + 22, zip64 ? 0xffffffffu : 0);
  put16(header + 26, (uint16_t)name_len);
  put16(header + 28, zip64 ? sizeof(extra) : 0);
  if(zip64) {
    /* Its presence tells readers the data descriptor uses 8-byte sizes. */
    put16(extra, 0x0001);
    put16(extra + 2, 16);
    put64(extra + 4, 0);
    put64(extra + 12, 0);
  }
  return pack_emit(pack, header, sizeof(header)) ||
         pack_emit(pack, name, name_len) ||
         (zip64 && pack_emit(pack, extra, sizeof(extra))) ? -1 : 0;
}

/* ---- TAR ---- */

static void
tar_octal(char *field, size_t size, uint64_t value) {
  /* size includes the terminating NUL. */
  snprintf(field, size, "%0*llo", (int)(size - 1), (unsigned long long)value);
}

static int
tar_header(pack_writer_t *pack, const char *name, const char *prefix,
           unsigned int mode, uint64_t size, time_t mtime, char type) {
  char header[512];
  unsigned int sum = 0;

  memset(header, 0, sizeof(header));
  memcpy(header, name, strlen(name) < 100 ? strlen(name) : 100);
  tar_octal(header + 100, 8, mode & 07777);
  tar_octal(header + 108, 8, 0);
  tar_octal(header + 116, 8, 0);
  tar_octal(header + 124, 12, size <= TAR_SIZE_LIMIT ? size : 0);
  tar_octal(header + 136, 12, mtime > 0 && (uint64_t)mtime <= TAR_SIZE_LIMIT ? (uint64_t)mtime : 0);
  memset(header + 148, ' ', 8);
  header[156] = type;
  memcpy(header + 257, "ustar", 6);
  memcpy(header + 263, "00", 2);
  if(prefix) memcpy(header + 345, prefix, strlen(prefix) < 155 ? strlen(prefix) : 155);
  for(size_t i = 0; i < sizeof(header); i++) sum += (unsigned char)header[i];
  snprintf(header + 148, 8, "%06o", sum);
  header[155] = ' ';
  return pack_emit(pack, header, sizeof(header));
}

static int
tar_pad(pack_writer_t *pack, uint64_t size) {
  static const char zero[512];
  size_t rest = (size_t)(size % 512);
  return rest ? pack_emit(pack, zero, 512 - rest) : 0;
}

/* A PAX record is "<length> <key>=<value>\n", where length counts itself. */
static int
pax_record(char **buf, size_t *len, const char *key, const char *value) {
  size_t body = 1 + strlen(key) + 1 + strlen(value) + 1;
  size_t total = body + 1;
  char digits[24];
  char *grown;

  while(total != body + (size_t)snprintf(digits, sizeof(digits), "%zu", total)) {
    total = body + strlen(digits);
  }
  if(!(grown = realloc(*buf, *len + total + 1))) {
    errno = ENOMEM;
    return -1;
  }
  *buf = grown;
  snprintf(*buf + *len, total + 1, "%zu %s=%s\n", total, key, value);
  *len += total;
  return 0;
}

static int
tar_entry(pack_writer_t *pack, const char *name, unsigned int mode,
          uint64_t size, time_t mtime, char type) {
  char full[4096 + 2];
  char short_name[101], prefix[156];
  const char *use_prefix = NULL;
  size_t len;
  char *pax = NULL;
  size_t pax_len = 0;
  int ret = -1;

  len = (size_t)snprintf(full, sizeof(full), "%s%s", name, type == '5' ? "/" : "");
  if(len >= sizeof(full)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  if(len <= 100) {
    snprintf(short_name, sizeof(short_name), "%s", full);
  } else {
    /* Try a ustar prefix/name split at a slash before falling back to PAX. */
    const char *split = NULL;
    for(const char *p = full; *p; p++) {
      if(*p == '/' && (size_t)(p - full) <= 155 && strlen(p + 1) <= 100 && p[1]) split = p;
    }
    if(split) {
      memcpy(prefix, full, (size_t)(split - full));
      prefix[split - full] = 0;
      snprintf(short_name, sizeof(short_name), "%s", split + 1);
      use_prefix = prefix;
    } else {
      if(pax_record(&pax, &pax_len, "path", full)) goto done;
      snprintf(short_name, sizeof(short_name), "%.*s", 99, full);
    }
  }
  if(size > TAR_SIZE_LIMIT) {
    char text[24];
    snprintf(text, sizeof(text), "%llu", (unsigned long long)size);
    if(pax_record(&pax, &pax_len, "size", text)) goto done;
  }
  if(pax) {
    if(tar_header(pack, "PaxHeader", NULL, 0644, pax_len, mtime, 'x') ||
       pack_emit(pack, pax, pax_len) || tar_pad(pack, pax_len)) goto done;
  }
  ret = tar_header(pack, short_name, use_prefix, mode, size, mtime, type);
done:
  free(pax);
  return ret;
}

/* ---- Public API ---- */

int
pack_add_dir(pack_writer_t *pack, const char *name, unsigned int mode,
             time_t mtime) {
  if(pack->in_file) {
    errno = EINVAL;
    return -1;
  }
  if(pack->format == PACK_FORMAT_TAR) {
    return tar_entry(pack, name, mode, 0, mtime, '5');
  }
  {
    size_t len = strlen(name);
    char *dir = malloc(len + 2);
    uint16_t dos_time, dos_date;
    uint16_t flags = name_is_utf8(name) ? 0x0800 : 0;
    uint64_t header_offset = pack->offset;
    unsigned char header[30];
    int ret;

    if(!dir) {
      errno = ENOMEM;
      return -1;
    }
    memcpy(dir, name, len);
    dir[len] = '/';
    dir[len + 1] = 0;
    dos_datetime(mtime, &dos_time, &dos_date);
    put32(header, 0x04034b50);
    put16(header + 4, 20);
    put16(header + 6, flags);
    put16(header + 8, 0);
    put16(header + 10, dos_time);
    put16(header + 12, dos_date);
    put32(header + 14, 0);
    put32(header + 18, 0);
    put32(header + 22, 0);
    put16(header + 26, (uint16_t)(len + 1));
    put16(header + 28, 0);
    ret = pack_emit(pack, header, sizeof(header)) ||
          pack_emit(pack, dir, len + 1) ||
          zip_central_record(pack, dir, 0, 0, header_offset, flags, dos_time,
                             dos_date, ((uint32_t)(040000 | (mode & 07777)) << 16) | 0x10) ? -1 : 0;
    free(dir);
    return ret;
  }
}

int
pack_begin_file(pack_writer_t *pack, const char *name, uint64_t size,
                unsigned int mode, time_t mtime) {
  if(pack->in_file || strlen(name) > 0xffff) {
    errno = pack->in_file ? EINVAL : ENAMETOOLONG;
    return -1;
  }
  free(pack->name);
  if(!(pack->name = strdup(name))) {
    errno = ENOMEM;
    return -1;
  }
  pack->expected = size;
  pack->written = 0;
  pack->crc = 0;
  pack->mode = mode;
  pack->header_offset = pack->offset;
  if(pack->format == PACK_FORMAT_TAR) {
    if(tar_entry(pack, name, mode, size, mtime, '0')) return -1;
  } else {
    uint16_t flags = 0x0008 | (name_is_utf8(name) ? 0x0800 : 0);
    dos_datetime(mtime, &pack->dos_time, &pack->dos_date);
    pack->zip64 = size >= ZIP32_LIMIT;
    if(zip_local_header(pack, name, flags, pack->zip64, pack->dos_time, pack->dos_date)) return -1;
  }
  pack->in_file = 1;
  return 0;
}

int
pack_file_data(pack_writer_t *pack, const void *data, size_t size) {
  if(!pack->in_file || size > pack->expected - pack->written) {
    errno = EIO;
    return -1;
  }
  if(pack->format == PACK_FORMAT_ZIP) pack->crc = crc32_update(pack->crc, data, size);
  if(pack_emit(pack, data, size)) return -1;
  pack->written += size;
  return 0;
}

int
pack_end_file(pack_writer_t *pack) {
  if(!pack->in_file || pack->written != pack->expected) {
    errno = EIO;
    return -1;
  }
  pack->in_file = 0;
  if(pack->format == PACK_FORMAT_TAR) return tar_pad(pack, pack->written);
  {
    unsigned char descriptor[24];
    size_t descriptor_len;
    uint16_t flags = 0x0008 | (name_is_utf8(pack->name) ? 0x0800 : 0);

    put32(descriptor, 0x08074b50);
    put32(descriptor + 4, pack->crc);
    if(pack->zip64) {
      put64(descriptor + 8, pack->written);
      put64(descriptor + 16, pack->written);
      descriptor_len = 24;
    } else {
      put32(descriptor + 8, (uint32_t)pack->written);
      put32(descriptor + 12, (uint32_t)pack->written);
      descriptor_len = 16;
    }
    if(pack_emit(pack, descriptor, descriptor_len)) return -1;
    return zip_central_record(pack, pack->name, pack->crc, pack->written,
                              pack->header_offset, flags, pack->dos_time,
                              pack->dos_date,
                              (uint32_t)(0100000 | (pack->mode & 07777)) << 16);
  }
}

int
pack_finish(pack_writer_t *pack) {
  if(pack->in_file) {
    errno = EINVAL;
    return -1;
  }
  if(pack->format == PACK_FORMAT_TAR) {
    static const char zero[1024];
    return pack_emit(pack, zero, sizeof(zero));
  }
  {
    uint64_t central_offset = pack->offset;
    uint64_t central_size = pack->central_len;
    int zip64 = pack->entries >= 0xffff || central_offset >= ZIP32_LIMIT ||
                central_size >= ZIP32_LIMIT;
    unsigned char end[22];

    if(pack_emit(pack, pack->central, pack->central_len)) return -1;
    if(zip64) {
      unsigned char record[56], locator[20];
      uint64_t record_offset = pack->offset;

      put32(record, 0x06064b50);
      put64(record + 4, sizeof(record) - 12);
      put16(record + 12, (3 << 8) | 45);
      put16(record + 14, 45);
      put32(record + 16, 0);
      put32(record + 20, 0);
      put64(record + 24, pack->entries);
      put64(record + 32, pack->entries);
      put64(record + 40, central_size);
      put64(record + 48, central_offset);
      put32(locator, 0x07064b50);
      put32(locator + 4, 0);
      put64(locator + 8, record_offset);
      put32(locator + 16, 1);
      if(pack_emit(pack, record, sizeof(record)) ||
         pack_emit(pack, locator, sizeof(locator))) return -1;
    }
    put32(end, 0x06054b50);
    put16(end + 4, 0);
    put16(end + 6, 0);
    put16(end + 8, zip64 ? 0xffff : (uint16_t)pack->entries);
    put16(end + 10, zip64 ? 0xffff : (uint16_t)pack->entries);
    put32(end + 12, central_size >= ZIP32_LIMIT ? 0xffffffffu : (uint32_t)central_size);
    put32(end + 16, central_offset >= ZIP32_LIMIT ? 0xffffffffu : (uint32_t)central_offset);
    put16(end + 20, 0);
    return pack_emit(pack, end, sizeof(end));
  }
}
