/*
 * Part of PS5 Web File Manager v1.17 (Enhanced Edition), based on
 * PS5 Web File Manager by owendswang - https://github.com/owendswang/ps5-web-file-manager
 * Added in 2026 by Ahmed Alghazali. License: GPLv3 or later (see LICENSE).
 */

/* Search, folder size, shared clipboard, checksum and compress tasks, and
   PS5 notifications for finished tasks. */

#include "filemgr_internal.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "hash.h"
#include "json_util.h"
#include "notify.h"
#include "pack.h"
#include "path_util.h"
#include "transfer.h"
#include "vfs.h"

#define SEARCH_DEFAULT_LIMIT 500
#define SEARCH_MAX_LIMIT 2000
#define SEARCH_MAX_SCANNED 300000
#define SEARCH_MAX_SECONDS 25
#define SEARCH_MAX_DEPTH 64
#define CLIPBOARD_MAX (64 * 1024)
#define HASH_RESULT_MAX (8 * 1024 * 1024)
#define HASH_BUFFER_SIZE (1024 * 1024)
#define PACK_OUTPUT_BUFFER (4 * 1024 * 1024)
#define NOTIFY_LOCAL_MIN_SECONDS 60

static char
entry_type(const struct stat *st) {
  if(S_ISDIR(st->st_mode)) return 'd';
  if(S_ISLNK(st->st_mode)) return 'l';
  if(S_ISREG(st->st_mode)) return '-';
  return '?';
}

static void
task_error_code(file_task_t *task, const char *code, const char *arg) {
  pthread_mutex_lock(&g_tasks_lock);
  if(code) snprintf(task->error_code, sizeof(task->error_code), "%s", code);
  if(arg) snprintf(task->error_arg, sizeof(task->error_arg), "%s", arg);
  pthread_mutex_unlock(&g_tasks_lock);
}

static void
task_fail(file_task_t *task, const char *where) {
  int error = errno;

  if(error == ECANCELED || task_cancel_requested(task)) {
    task_update(task, TASK_CANCELED, where, 0, "canceled");
  } else {
    task_update(task, TASK_FAILED, where, 0, strerror(error ? error : EIO));
  }
}

/* Sorted child names keep checksum lists and archives reproducible. */
static int
compare_names(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

static int
list_children(const char *path, char ***out, size_t *out_count) {
  DIR *dir = opendir(path);
  const char *name;
  char **names = NULL;
  size_t count = 0, cap = 0;

  *out = NULL;
  *out_count = 0;
  if(!dir) return -1;
  while((name = wfm_readdir_name(dir))) {
    if(!strcmp(name, ".") || !strcmp(name, "..")) continue;
    if(count == cap) {
      size_t next = cap ? cap * 2 : 64;
      char **grown = realloc(names, next * sizeof(*names));
      if(!grown) goto fail;
      names = grown;
      cap = next;
    }
    if(!(names[count] = strdup(name))) goto fail;
    count++;
  }
  if(wfm_dir_error(dir)) goto fail;
  closedir(dir);
  qsort(names, count, sizeof(*names), compare_names);
  *out = names;
  *out_count = count;
  return 0;
fail:
  {
    int error = errno ? errno : ENOMEM;
    closedir(dir);
    free_paths(names, count);
    errno = error;
  }
  return -1;
}

/* ---- Client detection and notifications ---- */

int
request_from_remote_client(struct MHD_Connection *conn) {
  const char *agent = MHD_lookup_connection_value(conn, MHD_HEADER_KIND,
                                                  MHD_HTTP_HEADER_USER_AGENT);
  return !agent || !strstr(agent, "PlayStation");
}

static const char *
notify_op_label(task_op_t op) {
  switch(op) {
  case TASK_COPY: return "Copy";
  case TASK_MOVE: return "Move";
  case TASK_DELETE: return "Delete";
  case TASK_CHMOD: return "Permissions";
  case TASK_UPLOAD: return "Upload";
  case TASK_EXTRACT: return "Extract";
  case TASK_HASH: return "Checksum";
  case TASK_COMPRESS: return "Compress";
  default: return "Task";
  }
}

void
task_notify_finished(file_task_t *task) {
  char subject[96];
  task_state_t state;
  task_op_t op;
  size_t count;
  time_t elapsed;
  int remote;

  pthread_mutex_lock(&g_tasks_lock);
  state = task->state;
  op = task->op;
  count = task->src_count;
  remote = task->remote_client;
  elapsed = time(NULL) - task->created_at;
  path_basename_copy(task->srcs && task->src_count ? task->srcs[0] : task->src,
                     subject, sizeof(subject));
  pthread_mutex_unlock(&g_tasks_lock);

  if(state != TASK_DONE && state != TASK_FAILED && state != TASK_CANCELED) return;
  /* Someone on the PS5 is watching the overlay; only report long tasks. */
  if(!remote && elapsed < NOTIFY_LOCAL_MIN_SECONDS) return;
  if(count > 1) {
    notify_user("Web File Manager\n%s %s: %s +%zu",
                notify_op_label(op),
                state == TASK_DONE ? "finished" : state == TASK_FAILED ? "failed" : "canceled",
                subject, count - 1);
  } else {
    notify_user("Web File Manager\n%s %s: %s", notify_op_label(op),
                state == TASK_DONE ? "finished" : state == TASK_FAILED ? "failed" : "canceled",
                subject);
  }
}

/* ---- Search ---- */

typedef struct search_ctx {
  char query[256];
  int glob;
  strbuf_t *out;
  size_t found;
  size_t limit;
  size_t scanned;
  time_t deadline;
  int truncated;
} search_ctx_t;

static int
ascii_lower(int c) {
  return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static int
glob_match(const char *pattern, const char *name) {
  const char *star = NULL, *resume = NULL;

  while(*name) {
    if(*pattern == '*') {
      star = pattern++;
      resume = name;
    } else if(*pattern == '?' || ascii_lower((unsigned char)*pattern) == ascii_lower((unsigned char)*name)) {
      pattern++;
      name++;
    } else if(star) {
      pattern = star + 1;
      name = ++resume;
    } else {
      return 0;
    }
  }
  while(*pattern == '*') pattern++;
  return !*pattern;
}

static int
contains_ci(const char *haystack, const char *needle) {
  size_t length = strlen(needle);

  if(!length) return 1;
  for(; *haystack; haystack++) {
    size_t i = 0;
    while(i < length && haystack[i] &&
          ascii_lower((unsigned char)haystack[i]) == ascii_lower((unsigned char)needle[i])) i++;
    if(i == length) return 1;
  }
  return 0;
}

static int
search_stop(search_ctx_t *ctx) {
  if(ctx->found >= ctx->limit || ctx->scanned >= SEARCH_MAX_SCANNED ||
     time(NULL) >= ctx->deadline) {
    ctx->truncated = 1;
    return 1;
  }
  return 0;
}

static void
search_dir(search_ctx_t *ctx, const char *path, int depth) {
  DIR *dir;
  const char *name;

  if(depth > SEARCH_MAX_DEPTH || search_stop(ctx)) return;
  /* Pseudo filesystems are huge or endless and never hold user files. */
  if(!strcmp(path, "/dev") || !strcmp(path, "/proc") || !strcmp(path, "/sys")) return;
  if(!(dir = opendir(path))) return;
  while((name = wfm_readdir_name(dir))) {
    char child[PATH_MAX];
    struct stat st;

    if(!strcmp(name, ".") || !strcmp(name, "..")) continue;
    if(search_stop(ctx)) break;
    ctx->scanned++;
    if(path_join(child, sizeof(child), path, name) || lstat(child, &st)) continue;
    if(ctx->glob ? glob_match(ctx->query, name) : contains_ci(name, ctx->query)) {
      strbuf_append(ctx->out, ctx->found ? ",{\"name\":" : "{\"name\":");
      json_escape(ctx->out, name);
      strbuf_append(ctx->out, ",\"path\":");
      json_escape(ctx->out, child);
      strbuf_printf(ctx->out, ",\"type\":\"%c\",\"mode\":%u,\"size\":%lld,\"mtime\":%lld}",
                    entry_type(&st), (unsigned int)(st.st_mode & 07777),
                    (long long)st.st_size, (long long)st.st_mtime);
      ctx->found++;
    }
    if(S_ISDIR(st.st_mode)) search_dir(ctx, child, depth + 1);
  }
  closedir(dir);
}

enum MHD_Result
api_search(struct MHD_Connection *conn) {
  char *path = fs_path_value(query_value(conn, "path"));
  char *query = query_value(conn, "q");
  char *limit_text = query_value(conn, "limit");
  search_ctx_t ctx;
  strbuf_t b = {0};
  struct stat st;

  memset(&ctx, 0, sizeof(ctx));
  if(!path || !query || !query[0] || strlen(query) >= sizeof(ctx.query) ||
     stat(path, &st) || !S_ISDIR(st.st_mode)) {
    free(path); free(query); free(limit_text);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  snprintf(ctx.query, sizeof(ctx.query), "%s", query);
  ctx.glob = strchr(query, '*') || strchr(query, '?');
  ctx.limit = limit_text ? strtoul(limit_text, NULL, 10) : SEARCH_DEFAULT_LIMIT;
  if(!ctx.limit || ctx.limit > SEARCH_MAX_LIMIT) ctx.limit = SEARCH_DEFAULT_LIMIT;
  ctx.deadline = time(NULL) + SEARCH_MAX_SECONDS;
  ctx.out = &b;

  strbuf_append(&b, "{\"ok\":true,\"path\":");
  json_escape(&b, path);
  strbuf_append(&b, ",\"query\":");
  json_escape(&b, query);
  strbuf_append(&b, ",\"entries\":[");
  search_dir(&ctx, path, 0);
  strbuf_printf(&b, "],\"truncated\":%s,\"scanned\":%zu}",
                ctx.truncated ? "true" : "false", ctx.scanned);
  free(path); free(query); free(limit_text);
  if(!b.data) return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
  return send_buffer(conn, MHD_HTTP_OK, b.data, "application/json");
}

/* ---- Folder size ---- */

#define SIZE_QUICK_SECONDS 3
#define SIZE_QUICK_ENTRIES 200000

/* Quick mode feeds the Size column while browsing: it stops after a time and
   entry budget and reports what it counted as a lower bound ("partial"). */
typedef struct size_scan {
  unsigned long long bytes;
  size_t files;
  size_t dirs;
  size_t budget;
  time_t deadline;
  int partial;
} size_scan_t;

static int
size_scan_path(size_scan_t *scan, const char *path, int depth) {
  struct stat st;
  DIR *dir;
  const char *name;

  if(scan->partial) return 0;
  if(!scan->budget || time(NULL) >= scan->deadline) {
    scan->partial = 1;
    return 0;
  }
  scan->budget--;
  if(lstat(path, &st)) return depth ? 0 : -1;
  if(S_ISREG(st.st_mode)) {
    scan->bytes += (unsigned long long)st.st_size;
    scan->files++;
    return 0;
  }
  if(!S_ISDIR(st.st_mode) || depth > SEARCH_MAX_DEPTH) return 0;
  if(!strcmp(path, "/dev") || !strcmp(path, "/proc") || !strcmp(path, "/sys")) return 0;
  if(depth) scan->dirs++;
  /* Unreadable subfolders are skipped; only the requested folder must open. */
  if(!(dir = opendir(path))) return depth ? 0 : -1;
  while(!scan->partial && (name = wfm_readdir_name(dir))) {
    char child[PATH_MAX];
    if(!strcmp(name, ".") || !strcmp(name, "..")) continue;
    if(!path_join(child, sizeof(child), path, name)) size_scan_path(scan, child, depth + 1);
  }
  closedir(dir);
  return 0;
}

enum MHD_Result
api_size(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char *quick_text = body_form_value(body, body_size, "quick");
  int quick = quick_text && !strcmp(quick_text, "1");
  char **paths = NULL;
  size_t count = 0;

  free(quick_text);
  unsigned long long all_bytes = 0;
  size_t all_files = 0, all_dirs = 0;
  strbuf_t b = {0};

  if(!paths_raw || parse_paths(paths_raw, &paths, &count) || !count) {
    free(paths_raw);
    free_paths(paths, count);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  free(paths_raw);
  strbuf_append(&b, "{\"ok\":true,\"items\":[");
  for(size_t i = 0; i < count; i++) {
    unsigned long long bytes = 0;
    size_t files = 0, dirs = 0;
    int ok, partial = 0;

    if(quick) {
      size_scan_t scan;
      memset(&scan, 0, sizeof(scan));
      scan.budget = SIZE_QUICK_ENTRIES;
      scan.deadline = time(NULL) + SIZE_QUICK_SECONDS;
      ok = !size_scan_path(&scan, paths[i], 0);
      bytes = scan.bytes;
      files = scan.files;
      dirs = scan.dirs + 1; /* Same convention as the full count below. */
      partial = scan.partial;
    } else {
      ok = !count_task_path_bytes(NULL, paths[i], NULL, &bytes, &files, &dirs);
    }

    if(i) strbuf_append(&b, ",");
    strbuf_append(&b, "{\"path\":");
    json_escape(&b, paths[i]);
    /* A directory counts itself; report only what is inside it. */
    strbuf_printf(&b, ",\"ok\":%s,\"partial\":%s,\"bytes\":%llu,\"files\":%zu,\"dirs\":%zu}",
                  ok ? "true" : "false", partial ? "true" : "false",
                  bytes, files, dirs ? dirs - 1 : 0);
    all_bytes += bytes;
    all_files += files;
    all_dirs += dirs ? dirs - 1 : 0;
  }
  strbuf_printf(&b, "],\"bytes\":%llu,\"files\":%zu,\"dirs\":%zu}",
                all_bytes, all_files, all_dirs);
  free_paths(paths, count);
  if(!b.data) return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
  return send_buffer(conn, MHD_HTTP_OK, b.data, "application/json");
}

/* ---- Shared clipboard (memory only; cleared when the payload exits) ---- */

static pthread_mutex_t g_clipboard_lock = PTHREAD_MUTEX_INITIALIZER;
static char *g_clipboard_text;
static unsigned long g_clipboard_version;
static time_t g_clipboard_updated;

unsigned long
clipboard_version(void) {
  unsigned long version;

  pthread_mutex_lock(&g_clipboard_lock);
  version = g_clipboard_version;
  pthread_mutex_unlock(&g_clipboard_lock);
  return version;
}

enum MHD_Result
api_clipboard(struct MHD_Connection *conn, const char *method,
              const char *body, size_t body_size) {
  strbuf_t b = {0};

  if(!strcmp(method, MHD_HTTP_METHOD_POST)) {
    char *text = NULL;

    if(body_size > CLIPBOARD_MAX) {
      return send_json_error_detail(conn, MHD_HTTP_CONTENT_TOO_LARGE,
                                    "clipboard text is too large",
                                    "clipboard_too_large", NULL);
    }
    if(body_size && !(text = strndup(body, body_size))) {
      return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
    }
    pthread_mutex_lock(&g_clipboard_lock);
    if(g_clipboard_text) {
      memset(g_clipboard_text, 0, strlen(g_clipboard_text));
      free(g_clipboard_text);
    }
    g_clipboard_text = text;
    g_clipboard_version++;
    g_clipboard_updated = time(NULL);
    strbuf_printf(&b, "{\"ok\":true,\"version\":%lu}", g_clipboard_version);
    pthread_mutex_unlock(&g_clipboard_lock);
  } else {
    pthread_mutex_lock(&g_clipboard_lock);
    strbuf_append(&b, "{\"ok\":true,\"text\":");
    json_escape(&b, g_clipboard_text ? g_clipboard_text : "");
    strbuf_printf(&b, ",\"version\":%lu,\"updated_at\":%lld}", g_clipboard_version,
                  (long long)g_clipboard_updated);
    pthread_mutex_unlock(&g_clipboard_lock);
  }
  if(!b.data) return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
  return send_buffer(conn, MHD_HTTP_OK, b.data, "application/json");
}

/* ---- Checksum task ---- */

enum MHD_Result
api_task_result(struct MHD_Connection *conn) {
  char *id_text = query_value(conn, "id");
  unsigned long id = id_text ? strtoul(id_text, NULL, 10) : 0;
  file_task_t *task;
  char *copy = NULL;

  free(id_text);
  pthread_mutex_lock(&g_tasks_lock);
  task = find_task_locked(id);
  if(task && task->result) copy = strndup(task->result, task->result_len);
  pthread_mutex_unlock(&g_tasks_lock);
  if(!copy) return send_json_error(conn, MHD_HTTP_NOT_FOUND, "file not found");
  return send_buffer(conn, MHD_HTTP_OK, copy, "text/plain; charset=utf-8");
}

typedef struct hash_job {
  file_task_t *task;
  char *buffer;
  strbuf_t out;
  int truncated;
} hash_job_t;

static int
hash_file(hash_job_t *job, const char *path, const char *rel) {
  md5_ctx_t md5;
  sha256_ctx_t sha;
  uint8_t digest[32];
  char hex[65];
  transfer_reader_t *reader = NULL;
  struct stat st;
  int fd, ret = -1;
  ssize_t n;

  task_update(job->task, TASK_RUNNING, path, 0, NULL);
  if((fd = open(path, O_RDONLY)) < 0) return -1;
  if(fstat(fd, &st)) goto done;
  reader = transfer_reader_start(fd, 0, (uint64_t)st.st_size, job->task);
  if(job->task->hash_algo == HASH_ALGO_MD5) md5_init(&md5);
  else sha256_init(&sha);
  for(;;) {
    const char *data = job->buffer;
    if(task_cancel_requested(job->task)) goto done;
    if(reader) n = transfer_reader_peek(reader, &data);
    else { do { n = read(fd, job->buffer, HASH_BUFFER_SIZE); } while(n < 0 && errno == EINTR); }
    if(n < 0) goto done;
    if(!n) break;
    if(job->task->hash_algo == HASH_ALGO_MD5) md5_update(&md5, data, (size_t)n);
    else sha256_update(&sha, data, (size_t)n);
    if(reader) transfer_reader_advance(reader, (size_t)n);
    task_update(job->task, TASK_RUNNING, NULL, (unsigned long long)n, NULL);
  }
  if(job->task->hash_algo == HASH_ALGO_MD5) {
    md5_final(&md5, digest);
    hash_hex(digest, 16, hex);
  } else {
    sha256_final(&sha, digest);
    hash_hex(digest, 32, hex);
  }
  if(job->out.len + strlen(hex) + strlen(rel) + 4 > HASH_RESULT_MAX) {
    job->truncated = 1;
  } else {
    /* md5sum/sha256sum format, relative to the folder holding the selection. */
    strbuf_printf(&job->out, "%s  %s\n", hex, rel);
  }
  ret = 0;
done:
  {
    int error = errno;
    transfer_reader_close(reader);
    close(fd);
    errno = error;
  }
  return ret;
}

static int
hash_path(hash_job_t *job, const char *path, const char *rel) {
  struct stat st;
  char **names;
  size_t count;
  int ret = 0;

  if(task_cancel_requested(job->task) || lstat(path, &st)) return -1;
  if(S_ISREG(st.st_mode)) return hash_file(job, path, rel);
  if(!S_ISDIR(st.st_mode)) return 0;
  if(list_children(path, &names, &count)) return -1;
  for(size_t i = 0; i < count && !ret; i++) {
    char child[PATH_MAX], child_rel[PATH_MAX];
    if(path_join(child, sizeof(child), path, names[i]) ||
       snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, names[i]) >= (int)sizeof(child_rel)) {
      errno = ENAMETOOLONG;
      ret = -1;
    } else {
      ret = hash_path(job, child, child_rel);
    }
  }
  free_paths(names, count);
  return ret;
}

void
hash_task_run(file_task_t *task) {
  hash_job_t job;
  unsigned long long total = 0;
  size_t files = 0, dirs = 0;

  memset(&job, 0, sizeof(job));
  job.task = task;
  task_update(task, TASK_RUNNING, "preparing", 0, NULL);
  for(size_t i = 0; i < task->src_count; i++) {
    if(count_task_path_bytes(task, task->srcs[i], task->srcs[i], &total, &files, &dirs)) {
      task_fail(task, task->srcs[i]);
      return;
    }
  }
  pthread_mutex_lock(&g_tasks_lock);
  task->total = total;
  task->file_count = files;
  pthread_mutex_unlock(&g_tasks_lock);
  if(!(job.buffer = malloc(HASH_BUFFER_SIZE))) {
    errno = ENOMEM;
    task_fail(task, task->src);
    return;
  }
  for(size_t i = 0; i < task->src_count; i++) {
    char name[PATH_MAX];
    path_basename_copy(task->srcs[i], name, sizeof(name));
    if(hash_path(&job, task->srcs[i], name)) {
      free(job.buffer);
      free(job.out.data);
      task_fail(task, task->current[0] ? task->current : task->srcs[i]);
      return;
    }
  }
  free(job.buffer);
  if(job.truncated) strbuf_append(&job.out, "# list truncated: too many files\n");
  pthread_mutex_lock(&g_tasks_lock);
  task->result = job.out.data ? job.out.data : strdup("");
  task->result_len = job.out.data ? job.out.len : 0;
  task->state = TASK_DONE;
  task->done = task->total;
  task->updated_at = time(NULL);
  pthread_mutex_unlock(&g_tasks_lock);
}

/* ---- Compress task ---- */

typedef struct pack_sink {
  file_task_t *task;
  int fd;
  char *buffer;
  size_t used;
} pack_sink_t;

static int
sink_flush(pack_sink_t *sink) {
  if(!sink->used) return 0;
  if(task_cancel_requested(sink->task)) return -1;
  if(transfer_write_all(NULL, sink->fd, sink->task->dst, sink->buffer, sink->used, NULL)) return -1;
  sink->used = 0;
  return 0;
}

static int
sink_write(void *arg, const void *data, size_t size) {
  pack_sink_t *sink = arg;
  const char *p = data;

  while(size) {
    size_t take = PACK_OUTPUT_BUFFER - sink->used;
    if(take > size) take = size;
    memcpy(sink->buffer + sink->used, p, take);
    sink->used += take;
    p += take;
    size -= take;
    if(sink->used == PACK_OUTPUT_BUFFER && sink_flush(sink)) return -1;
  }
  return 0;
}

static int
pack_file(file_task_t *task, pack_writer_t *pack, const char *path,
          const char *rel, const struct stat *st, char *buffer) {
  transfer_reader_t *reader = NULL;
  uint64_t remaining = (uint64_t)st->st_size;
  int fd, ret = -1;

  task_update(task, TASK_RUNNING, path, 0, NULL);
  if((fd = open(path, O_RDONLY)) < 0) return -1;
  if(pack_begin_file(pack, rel, (uint64_t)st->st_size, st->st_mode & 07777, st->st_mtime)) goto done;
  reader = transfer_reader_start(fd, 0, (uint64_t)st->st_size, task);
  while(remaining) {
    const char *data = buffer;
    ssize_t n;
    size_t want = remaining < HASH_BUFFER_SIZE ? (size_t)remaining : HASH_BUFFER_SIZE;

    if(task_cancel_requested(task)) goto done;
    if(reader) n = transfer_reader_peek(reader, &data);
    else { do { n = read(fd, buffer, want); } while(n < 0 && errno == EINTR); }
    if(n < 0) goto done;
    if(!n) {
      /* The file shrank while it was being packed. */
      errno = EIO;
      goto done;
    }
    if((uint64_t)n > remaining) n = (ssize_t)remaining;
    if(pack_file_data(pack, data, (size_t)n)) goto done;
    if(reader) transfer_reader_advance(reader, (size_t)n);
    remaining -= (uint64_t)n;
    task_update(task, TASK_RUNNING, NULL, (unsigned long long)n, NULL);
  }
  ret = pack_end_file(pack);
done:
  {
    int error = errno;
    transfer_reader_close(reader);
    close(fd);
    errno = error;
  }
  return ret;
}

static int
pack_path(file_task_t *task, pack_writer_t *pack, const char *path,
          const char *rel, char *buffer) {
  struct stat st;
  char **names;
  size_t count;
  int ret;

  if(task_cancel_requested(task) || lstat(path, &st)) return -1;
  if(S_ISREG(st.st_mode)) return pack_file(task, pack, path, rel, &st, buffer);
  if(!S_ISDIR(st.st_mode)) return 0; /* Symlinks and devices are skipped. */
  if(pack_add_dir(pack, rel, st.st_mode & 07777, st.st_mtime) ||
     list_children(path, &names, &count)) return -1;
  ret = 0;
  for(size_t i = 0; i < count && !ret; i++) {
    char child[PATH_MAX], child_rel[PATH_MAX];
    if(path_join(child, sizeof(child), path, names[i]) ||
       snprintf(child_rel, sizeof(child_rel), "%s/%s", rel, names[i]) >= (int)sizeof(child_rel)) {
      errno = ENAMETOOLONG;
      ret = -1;
    } else {
      ret = pack_path(task, pack, child, child_rel, buffer);
    }
  }
  free_paths(names, count);
  return ret;
}

void
compress_task_run(file_task_t *task) {
  unsigned long long total = 0;
  size_t files = 0, dirs = 0;
  char error[160] = {0}, code[64] = {0}, arg[PATH_MAX] = {0};
  char temp[PATH_MAX] = {0};
  pack_sink_t sink;
  pack_writer_t *pack = NULL;
  char *buffer = NULL;
  struct stat st;
  int ret = -1;

  memset(&sink, 0, sizeof(sink));
  sink.task = task;
  sink.fd = -1;
  task_update(task, TASK_RUNNING, "preparing", 0, NULL);
  if(!lstat(task->dst, &st)) {
    task_error_code(task, "destination_exists", task->dst);
    errno = EEXIST;
    task_fail(task, task->dst);
    return;
  }
  for(size_t i = 0; i < task->src_count; i++) {
    if(count_task_path_bytes(task, task->srcs[i], task->srcs[i], &total, &files, &dirs)) {
      task_fail(task, task->srcs[i]);
      return;
    }
  }
  pthread_mutex_lock(&g_tasks_lock);
  task->total = total;
  task->file_count = files;
  task->dir_count = dirs;
  pthread_mutex_unlock(&g_tasks_lock);
  if(check_target_space(task->dst, total + (files + dirs) *
                        pack_entry_overhead(task->pack_format, 256) + 1024 * 1024,
                        error, sizeof(error), code, sizeof(code), arg, sizeof(arg))) {
    task_error_code(task, code, arg);
    task_update(task, TASK_FAILED, task->dst, 0, error[0] ? error : strerror(errno));
    return;
  }
  if(!(sink.buffer = malloc(PACK_OUTPUT_BUFFER)) || !(buffer = malloc(HASH_BUFFER_SIZE))) {
    errno = ENOMEM;
    goto done;
  }
  if((sink.fd = open_temp_file(task->dst, temp, sizeof(temp))) < 0) goto done;
  wfm_set_transfer_size(sink.fd, total);
  if(!(pack = pack_open(task->pack_format, sink_write, &sink))) goto done;
  for(size_t i = 0; i < task->src_count; i++) {
    char name[PATH_MAX];
    path_basename_copy(task->srcs[i], name, sizeof(name));
    if(pack_path(task, pack, task->srcs[i], name, buffer)) goto done;
  }
  if(pack_finish(pack) || sink_flush(&sink)) goto done;
  pthread_mutex_lock(&g_tasks_lock);
  snprintf(task->current, sizeof(task->current), "%s", task->dst);
  task->speed = 0;
  task->eta = 0;
  pthread_mutex_unlock(&g_tasks_lock);
  if(fchmod_0777(sink.fd)) goto done;
  {
    int fd = sink.fd;
    sink.fd = -1;
    if(close(fd)) goto done;
  }
  if(task_cancel_requested(task)) goto done;
  ret = rename(temp, task->dst);
done:
  {
    int saved = errno;
    pack_free(pack);
    free(buffer);
    free(sink.buffer);
    if(sink.fd >= 0) close(sink.fd);
    if(ret && temp[0]) unlink(temp);
    errno = saved;
  }
  if(ret) {
    task_fail(task, task->current[0] ? task->current : task->dst);
    return;
  }
  {
    time_t completed_at = time(NULL);
    pthread_mutex_lock(&g_tasks_lock);
    task->state = TASK_DONE;
    task->done = task->total;
    task->updated_at = completed_at;
    pthread_mutex_unlock(&g_tasks_lock);
  }
}
