/*
 * PS5 Web File Manager by owendswang - https://github.com/owendswang/ps5-web-file-manager
 * Modified in 2026 by Ahmed Alghazali for v1.17 (Enhanced Edition); see CHANGELOG.md.
 * License: GPLv3 or later (see LICENSE).
 */

#include "filemgr.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if !WFM_HOST
#include <ps5/kernel.h>
#endif

#include "filemgr_internal.h"
#include "archive_extract.h"
#include "archive_helper.h"
#include "json_util.h"
#include "path_util.h"
#include "pkg_info.h"
#include "pkg_installer.h"
#include "websrv.h"
#include "smb.h"
#include "remote.h"
#include "ntfs.h"
#include "vfs.h"
#include "transfer.h"
#include "notify.h"
#include "browser_patch.h"
#include "pack.h"

#define TRANSFER_ALERT_THRESHOLD (10 * 60)

#if !WFM_HOST
typedef struct shell_ui_uri_param {
  uint32_t size;
  uint32_t user_id;
} shell_ui_uri_param_t;

int sceKernelLoadStartModule(const char *, size_t, const void *, uint32_t,
                             void *, int *);
int sceUserServiceInitialize(const int *);
int sceUserServiceGetForegroundUser(int *);
int sceSystemServiceLaunchWebBrowser(const char *, void *);

static pthread_mutex_t g_browser_layout_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_browser_layout_busy;

static int
navigate_to_home(void) {
  int (*initialize)(void);
  int (*launch_by_uri)(const char *, shell_ui_uri_param_t *);
  shell_ui_uri_param_t param = {.size = sizeof(param)};
  const char *module_path =
    "/system_ex/common_ex/lib/libSceShellUIUtil.sprx";
  const char *uri = "pshomeui:navigateToHome?bootCondition=psButton";
  const int priority = 256;
  int module;
  int result;

  (void)sceUserServiceInitialize(&priority);
  module = sceKernelLoadStartModule(module_path, 0, NULL, 0, NULL, NULL);
  if(module < 0) {
#if WFM_DEBUG
    printf("load libSceShellUIUtil: 0x%08X\n", (unsigned int)module);
#endif
    return module;
  }
  initialize = (void *)kernel_dynlib_dlsym(
    -1, (uint32_t)module, "sceShellUIUtilInitialize");
  launch_by_uri = (void *)kernel_dynlib_dlsym(
    -1, (uint32_t)module, "sceShellUIUtilLaunchByUri");
  if(!initialize || !launch_by_uri) {
#if WFM_DEBUG
    printf("resolve libSceShellUIUtil URI functions failed\n");
#endif
    return -1;
  }

  result = initialize();
  if(result < 0) {
#if WFM_DEBUG
    printf("sceShellUIUtilInitialize: 0x%08X\n", (unsigned int)result);
#endif
  }
  result = sceUserServiceGetForegroundUser((int *)&param.user_id);
  if(result < 0) {
#if WFM_DEBUG
    printf("sceUserServiceGetForegroundUser: 0x%08X\n",
           (unsigned int)result);
#endif
  }
  result = launch_by_uri(uri, &param);
#if WFM_DEBUG
  printf("sceShellUIUtilLaunchByUri: 0x%08X\n", (unsigned int)result);
#endif
  return result;
}
#endif

typedef struct task_completion {
  unsigned long id;
  task_op_t op;
  char src[PATH_MAX];
  size_t src_count;
  unsigned long long total;
  size_t file_count;
  time_t elapsed;
} task_completion_t;

static int ensure_copy_dir(const char *path);

static task_completion_t g_last_completion;
#if !WFM_HOST
static pthread_cond_t g_pkg_tasks_cond = PTHREAD_COND_INITIALIZER;
static pthread_t g_pkg_worker_thread;
static int g_pkg_worker_started;
#endif

void
record_task_completion_locked(file_task_t *task, time_t completed_at) {
  if((task->op == TASK_COPY || task->op == TASK_MOVE ||
      task->op == TASK_UPLOAD || task->op == TASK_EXTRACT) &&
     completed_at - task->created_at >= TRANSFER_ALERT_THRESHOLD) {
    g_last_completion.id = task->id;
    g_last_completion.op = task->op;
    snprintf(g_last_completion.src, sizeof(g_last_completion.src), "%s", task->src);
    g_last_completion.src_count = task->src_count;
    g_last_completion.total = task->total;
    g_last_completion.file_count = task->dir_count ? task->file_count :
                                   task->op == TASK_UPLOAD ? task->file_count : 0;
    g_last_completion.elapsed = completed_at - task->created_at;
  }
}

int
ensure_parent_dirs(const char *base, const char *rel) {
  char current[PATH_MAX];
  const char *p = rel;

  if(!relative_path_safe(rel)) {
    return -1;
  }
  if(strlen(base) >= sizeof(current)) {
    errno = ENAMETOOLONG;
    return -1;
  }
  strcpy(current, base);
  while(*p) {
    const char *slash = strchr(p, '/');
    size_t len;

    if(!slash) {
      return 0;
    }
    len = (size_t)(slash - rel);
    char prefix[PATH_MAX];
    if(len >= sizeof(prefix)) {
      errno = ENAMETOOLONG;
      return -1;
    }
    memcpy(prefix, rel, len);
    prefix[len] = 0;
    if(path_join_relative(current, sizeof(current), base, prefix)) return -1;
    if(ensure_copy_dir(current)) {
      return -1;
    }
    p = slash + 1;
  }
  return 0;
}

static void
task_set_error_code(file_task_t *task, const char *code, const char *arg) {
  pthread_mutex_lock(&g_tasks_lock);
  if(code) {
    snprintf(task->error_code, sizeof(task->error_code), "%s", code);
  }
  if(arg) {
    snprintf(task->error_arg, sizeof(task->error_arg), "%s", arg);
  }
  pthread_mutex_unlock(&g_tasks_lock);
}

static void
task_set_total(file_task_t *task, unsigned long long total) {
  pthread_mutex_lock(&g_tasks_lock);
  task->total = total;
  task->updated_at = time(NULL);
  pthread_mutex_unlock(&g_tasks_lock);
}

static void
task_set_cleanup_stage(file_task_t *task, const char *current) {
  pthread_mutex_lock(&g_tasks_lock);
  task->state = TASK_RUNNING;
  if(current) {
    snprintf(task->current, sizeof(task->current), "%s", current);
  }
  task->speed = 0;
  task->eta = 0;
  task->updated_at = time(NULL);
  pthread_mutex_unlock(&g_tasks_lock);
}

enum MHD_Result
send_buffer(struct MHD_Connection *conn, unsigned int status, char *data,
            const char *mime) {
  struct MHD_Response *resp;
  enum MHD_Result ret = MHD_NO;
  size_t len = data ? strlen(data) : 0;

  if((resp = MHD_create_response_from_buffer(len, data ? data : "",
                                             data ? MHD_RESPMEM_MUST_FREE :
                                                    MHD_RESPMEM_PERSISTENT))) {
    if(mime) {
      MHD_add_response_header(resp, MHD_HTTP_HEADER_CONTENT_TYPE, mime);
    }
    ret = websrv_queue_response(conn, status, resp);
    MHD_destroy_response(resp);
  } else {
    free(data);
  }

  return ret;
}

enum MHD_Result
send_json_ok(struct MHD_Connection *conn) {
  return send_buffer(conn, MHD_HTTP_OK, strdup("{\"ok\":true}"),
                     "application/json");
}

static const char *
api_error_code(const char *msg) {
  if(!msg) return "system_error";
  if(!strcmp(msg, "another task is running")) return "active_task";
  if(!strcmp(msg, "active task not found")) return "active_task_not_found";
  if(!strcmp(msg, "source and destination are the same")) return "source_destination_same";
  if(!strcmp(msg, "destination is inside source directory")) return "destination_inside_source";
  if(!strcmp(msg, "invalid path")) return "invalid_path";
  if(!strcmp(msg, "file not found")) return "file_not_found";
  if(!strcmp(msg, "invalid method")) return "invalid_method";
  if(!strcmp(msg, "unknown api")) return "unknown_api";
  if(!strcmp(msg, "out of memory")) return "out_of_memory";
  if(!strcmp(msg, "no source paths")) return "no_source_paths";
  if(!strcmp(msg, "file type is not editable")) return "text_type_not_editable";
  if(!strcmp(msg, "text file is too large")) return "text_file_too_large";
  if(!strcmp(msg, "file is not valid UTF-8")) return "text_invalid_utf8";
  if(!strcmp(msg, "file changed since it was opened")) return "text_file_changed";
  if(!strcmp(msg, "text file is not writable")) return "text_file_not_writable";
  if(!strcmp(msg, "file already exists")) return "file_already_exists";
  if(!strcmp(msg, "destination exists")) return "destination_exists";
  if(!strcmp(msg, "destination must be a directory for multiple items")) {
    return "destination_must_be_directory";
  }
  return "system_error";
}

enum MHD_Result
send_json_error(struct MHD_Connection *conn, unsigned int status,
                const char *msg) {
  return send_json_error_detail(conn, status, msg, api_error_code(msg), NULL);
}

enum MHD_Result
send_json_error_detail(struct MHD_Connection *conn, unsigned int status,
                       const char *msg, const char *code, const char *arg) {
  const char *ntfs_code = usbntfs_error();
  if(ntfs_code) code = ntfs_code;
  strbuf_t b = {0};
  const char *fallback = msg ? msg : strerror(errno);

  strbuf_append(&b, "{\"ok\":false,\"error\":");
  json_escape(&b, fallback);
  strbuf_append(&b, ",\"error_code\":");
  json_escape(&b, code ? code : api_error_code(msg));
  strbuf_append(&b, ",\"error_arg\":");
  json_escape(&b, arg ? arg : fallback);
  strbuf_append(&b, "}");
  return send_buffer(conn, status, b.data, "application/json");
}

static int task_target_path(file_task_t *task, const char *src,
                            char *out, size_t size);
static int chmod_task_path(file_task_t *task, const char *path,
                           unsigned int mode, int recursive);

static int count_path_bytes_sync(file_task_t *task, const char *path,
                                 const char *display,
                                 unsigned long long *total,
                                 size_t *file_count, size_t *dir_count,
                                 const char *alias_probe);

static int
count_dir_bytes_sync(file_task_t *task, const char *path, const char *display,
                     unsigned long long *total, size_t *file_count,
                     size_t *dir_count, const char *alias_probe) {
  DIR *dir = opendir(path);
  const char *name;
  int ret = -1;

  if(!dir) {
    return -1;
  }
  while((name = wfm_readdir_name(dir))) {
    char child[PATH_MAX];
    char display_child[PATH_MAX];
    if(!strcmp(name, ".") || !strcmp(name, "..")) {
      continue;
    }
    if(alias_probe && !strcmp(name, alias_probe)) {
      task_set_error_code(task, "destination_inside_source", NULL);
      errno = ELOOP;
      goto done;
    }
    if(task && task_cancel_requested(task)) {
      goto done;
    }
    if(path_join(child, sizeof(child), path, name) ||
       (display && path_join(display_child, sizeof(display_child), display, name)) ||
       count_path_bytes_sync(task, child, display ? display_child : NULL,
                             total, file_count, dir_count, alias_probe)) {
      goto done;
    }
  }
  if(wfm_dir_error(dir)) goto done;
  ret = 0;
done:
  closedir(dir);
  return ret;
}

static int
count_path_bytes_sync(file_task_t *task, const char *path, const char *display,
                      unsigned long long *total, size_t *file_count,
                      size_t *dir_count, const char *alias_probe) {
  struct stat st;

  if(task && task_cancel_requested(task)) {
    return -1;
  }
  if(task) {
    task_update(task, TASK_RUNNING, display ? display : path, 0, NULL);
  }
  if(lstat(path, &st)) {
    return -1;
  }
  if(S_ISDIR(st.st_mode)) {
    if(dir_count) (*dir_count)++;
    return count_dir_bytes_sync(task, path, display, total, file_count,
                                dir_count, alias_probe);
  }
  if(S_ISREG(st.st_mode)) {
    *total += (unsigned long long)st.st_size;
    if(file_count) (*file_count)++;
  }
  return 0;
}

#define count_path_bytes count_path_bytes_sync

int
count_task_path_bytes(file_task_t *task, const char *path, const char *display,
                      unsigned long long *total, size_t *file_count,
                      size_t *dir_count) {
  return count_path_bytes(task, path, display, total, file_count, dir_count, NULL);
}

static int
count_transfer_source(file_task_t *task, const char *src, const char *dst,
                       unsigned long long *total, size_t *files, size_t *dirs) {
  if(!net_path(src) && !net_path(dst))
    return count_path_bytes(task, src, src, total, files, dirs, NULL);
  struct stat source, target;
  char temp[PATH_MAX], marker_target[PATH_MAX], name[96];
  if(lstat(src, &source)) return -1;
  snprintf(marker_target, sizeof(marker_target), "%s", dst);
  if(S_ISDIR(source.st_mode)) {
    int exists = !lstat(dst, &target);
    if(!exists && errno != ENOENT) return -1;
    if(exists && S_ISDIR(target.st_mode) &&
       path_join(marker_target, sizeof(marker_target), dst, ".probe")) return -1;
  }
  int fd = open_temp_file(marker_target, temp, sizeof(temp));
  if(fd < 0) return -1;
  int result = close(fd);
  if(!result) {
    path_basename_copy(temp, name, sizeof(name));
    if(S_ISREG(source.st_mode)) {
      char source_name[PATH_MAX], target_name[PATH_MAX], parent[PATH_MAX], alias[PATH_MAX];
      path_basename_copy(src, source_name, sizeof(source_name));
      path_basename_copy(dst, target_name, sizeof(target_name));
      if(!strcmp(source_name, target_name)) {
        if(path_dirname(src, parent, sizeof(parent)) || path_join(alias, sizeof(alias), parent, name)) result = -1;
        else if(!lstat(alias, &target)) {
          task_set_error_code(task, "source_destination_same", NULL);
          errno = ELOOP; result = -1;
        } else if(errno != ENOENT) result = -1;
      }
    }
    /* A target marker visible during the existing source walk proves overlap,
       even when different protocols/roots hide the underlying file identity. */
    if(!result) result = count_path_bytes(task, src, src, total, files, dirs, name);
  }
  int error = errno;
  if(unlink(temp) && !result) return -1;
  errno = error;
  return result;
}

static int
copy_file(file_task_t *task, const char *src, const char *dst) {
  char *buf = NULL;
  transfer_reader_t *reader = NULL;
  struct stat st;
  size_t buffer_size = TRANSFER_READ_BUFFER_SIZE;
  char temp[PATH_MAX] = {0};
  int in = -1;
  int out = -1;
  int ret = -1;
  ssize_t n;

  task_update(task, TASK_RUNNING, dst, 0, NULL);

  if(task_cancel_requested(task)) {
    errno = ECANCELED;
    return -1;
  }
  if((in = open(src, O_RDONLY)) < 0) {
    goto done;
  }
  if((out = open_temp_file(dst, temp, sizeof(temp))) < 0) {
    goto done;
  }
  if(fstat(in, &st)) goto done;
  wfm_set_transfer_size(out, (uint64_t)st.st_size);
  reader = transfer_reader_start(in, 0, (uint64_t)st.st_size, task);
  if(!reader) {
    if((uint64_t)st.st_size < buffer_size) buffer_size = st.st_size ? (size_t)st.st_size : 1;
    if(!(buf = malloc(buffer_size))) { errno = ENOMEM; goto done; }
  }
  for(;;) {
    const char *data = buf;
    if(reader) n = transfer_reader_peek(reader, &data);
    else { do { n = read(in, buf, buffer_size); } while(n < 0 && errno == EINTR); }
    if(n <= 0) break;
    if(transfer_write_all(task, out, dst, data, (size_t)n, NULL)) goto done;
    if(reader) transfer_reader_advance(reader, (size_t)n);
  }
  if(n < 0) {
    goto done;
  }
  if(fchmod_0777(out)) {
    goto done;
  }
  if(task_cancel_requested(task)) {
    errno = ECANCELED;
    goto done;
  }
  ret = 0;

done:
  transfer_reader_close(reader);
  free(buf);
  if(in >= 0) close(in);
  if(out >= 0) {
    if(close(out)) ret = -1;
  }
  if(!ret && task_cancel_requested(task)) {
    errno = ECANCELED;
    ret = -1;
  }
  if(!ret && rename(temp, dst)) {
    ret = -1;
  }
  if(ret && temp[0]) {
    unlink(temp);
  }
  return ret;
}

static int copy_path(file_task_t *task, const char *src, const char *dst);
static int remove_path(file_task_t *task, const char *path);
static int check_remove_path_writable(file_task_t *task, const char *path);
static int
ensure_copy_dir(const char *path) {
  struct stat st;

  if(mkdir(path, 0777)) {
    if(errno != EEXIST) {
      return -1;
    }
    if(lstat(path, &st)) {
      return -1;
    }
    if(!S_ISDIR(st.st_mode)) {
      errno = ENOTDIR;
      return -1;
    }
  }
  return chmod_path_0777(path);
}

static int
check_remove_entry_writable(const char *path) {
  char parent[PATH_MAX];

  if(path_dirname(path, parent, sizeof(parent))) {
    return -1;
  }
  return mode_access(parent, W_OK | X_OK);
}

static int
check_remove_dir_writable(file_task_t *task, const char *path) {
  DIR *dir;
  const char *name;
  int ret = -1;

  if(mode_access(path, R_OK | W_OK | X_OK)) {
    task_update(task, TASK_RUNNING, path, 0, NULL);
    return -1;
  }
  if(!(dir = opendir(path))) {
    task_update(task, TASK_RUNNING, path, 0, NULL);
    return -1;
  }
  while((name = wfm_readdir_name(dir))) {
    char child[PATH_MAX];

    if(!strcmp(name, ".") || !strcmp(name, "..")) {
      continue;
    }
    if(task_cancel_requested(task)) {
      goto done;
    }
    if(path_join(child, sizeof(child), path, name) ||
       check_remove_path_writable(task, child)) {
      goto done;
    }
  }
  if(wfm_dir_error(dir)) goto done;
  ret = 0;
done:
  closedir(dir);
  return ret;
}

static int
check_remove_path_writable(file_task_t *task, const char *path) {
  struct stat st;

  if(task_cancel_requested(task)) {
    return -1;
  }
  if(lstat(path, &st)) {
    task_update(task, TASK_RUNNING, path, 0, NULL);
    return -1;
  }
  if(check_remove_entry_writable(path)) {
    task_update(task, TASK_RUNNING, path, 0, NULL);
    return -1;
  }
  if(S_ISDIR(st.st_mode)) {
    return check_remove_dir_writable(task, path);
  }
  return 0;
}

static int
finish_copied_move(file_task_t *task, const char *src) {
  int ret;

  task_set_cleanup_stage(task, "checking source permissions");
  ret = check_remove_path_writable(task, src);
  if(!ret) {
    task_set_cleanup_stage(task, "removing source");
    ret = remove_path(task, src);
  }
  return ret;
}

static int
copy_dir(file_task_t *task, const char *src, const char *dst) {
  DIR *dir;
  const char *name;
  int ret = -1;

  task_update(task, TASK_RUNNING, dst, 0, NULL);

  if(task_cancel_requested(task)) {
    return -1;
  }
  if(ensure_copy_dir(dst)) {
    return -1;
  }
  if(!(dir = opendir(src))) {
    return -1;
  }

  while((name = wfm_readdir_name(dir))) {
    char from[PATH_MAX];
    char to[PATH_MAX];

    if(!strcmp(name, ".") || !strcmp(name, "..")) {
      continue;
    }
    if(task_cancel_requested(task)) {
      goto done;
    }
    if(path_join(from, sizeof(from), src, name) ||
       path_join(to, sizeof(to), dst, name) ||
       copy_path(task, from, to)) {
      goto done;
    }
  }

  if(wfm_dir_error(dir)) goto done;
  ret = 0;
done:
  closedir(dir);
  return ret;
}

static int
copy_path(file_task_t *task, const char *src, const char *dst) {
  struct stat st;

  if(lstat(src, &st)) {
    return -1;
  }
  if(S_ISDIR(st.st_mode)) {
    return copy_dir(task, src, dst);
  }
  if(S_ISREG(st.st_mode)) {
    return copy_file(task, src, dst);
  }
  errno = ENOTSUP;
  return -1;
}

static int move_requires_copy(const char *src, const char *target);

static int
move_path(file_task_t *task, const char *src, const char *dst) {
  struct stat src_st;
  struct stat dst_st;
  int needs_copy = move_requires_copy(src, dst);
  int ret;

  if(needs_copy < 0) {
    return -1;
  }
  task_update(task, TASK_RUNNING, dst, 0, NULL);

  if(needs_copy) {
    ret = copy_path(task, src, dst);
    if(!ret) {
      ret = finish_copied_move(task, src);
    }
    return ret;
  }

  ret = rename(src, dst);
  if(ret && errno == ENOENT && !remote_path(src) && !remote_path(dst)) {
    /* PS5 USB lookup can briefly fail for an existing Unicode directory.
       Refresh the lookups and retry once only if no target would be replaced. */
    char parent[PATH_MAX];
    if(!lstat(src, &src_st) && !path_dirname(dst, parent, sizeof(parent)) &&
       !stat(parent, &dst_st) && S_ISDIR(dst_st.st_mode) &&
       lstat(dst, &dst_st) && errno == ENOENT) {
      ret = rename(src, dst);
    } else errno = ENOENT;
  }
  if(ret && errno == EXDEV) {
    ret = copy_path(task, src, dst);
    if(!ret) {
      ret = finish_copied_move(task, src);
    }
  }
  return ret;
}

static int
remove_path(file_task_t *task, const char *path) {
  struct stat st;

  task_update(task, TASK_RUNNING, path, 0, NULL);

  if(task_cancel_requested(task)) {
    return -1;
  }
  if(lstat(path, &st)) {
    return -1;
  }
  if(S_ISDIR(st.st_mode)) {
    DIR *dir = opendir(path);
    const char *name;
    if(!dir) {
      return -1;
    }
    while((name = wfm_readdir_name(dir))) {
      char child[PATH_MAX];
      if(!strcmp(name, ".") || !strcmp(name, "..")) {
        continue;
      }
      if(task_cancel_requested(task)) {
        closedir(dir);
        return -1;
      }
      if(path_join(child, sizeof(child), path, name) ||
         remove_path(task, child)) {
        closedir(dir);
        return -1;
      }
    }
    if(wfm_dir_error(dir)) {
      closedir(dir);
      return -1;
    }
    closedir(dir);
    return rmdir(path);
  }
  return unlink(path);
}

static int
resolve_destination(const char *src, const char *dst, char *out, size_t size) {
  struct stat st;
  char name[PATH_MAX];
  path_basename_copy(src,name,sizeof(name));

  if(!stat(dst, &st) && S_ISDIR(st.st_mode)) {
    return path_join(out, size, dst, name);
  }
  if(strlen(dst) >= size) {
    errno = ENAMETOOLONG;
    return -1;
  }
  strcpy(out, dst);
  return 0;
}

static int
validate_task_target(const char *src, const char *target, int overwrite,
                     char *error, size_t error_size) {
  struct stat src_st;
  struct stat target_st;

  if(!strcmp(src, target)) {
    snprintf(error, error_size, "source and destination are the same");
    errno = EINVAL;
    return -1;
  }
  if(lstat(src, &src_st)) {
    snprintf(error, error_size, "source not found");
    return -1;
  }
  if(S_ISDIR(src_st.st_mode)) {
    size_t src_len = strlen(src);

    while(src_len > 1 && src[src_len - 1] == '/') {
      src_len--;
    }
    if(!strncmp(src, target, src_len) &&
       (target[src_len] == 0 || target[src_len] == '/')) {
      snprintf(error, error_size, "destination is inside source directory");
      errno = EINVAL;
      return -1;
    }
  }
  if(lstat(target, &target_st)) {
    if(errno == ENOENT) {
      return 0;
    }
    snprintf(error, error_size, "cannot check destination");
    return -1;
  }
  /* FTP/WebDAV do not expose inode IDs; zero is not a file identity. */
  if(src_st.st_ino && src_st.st_dev == target_st.st_dev && src_st.st_ino == target_st.st_ino) {
    snprintf(error, error_size, "source and destination are the same");
    errno = EINVAL;
    return -1;
  }
  if(!overwrite) {
    snprintf(error, error_size, "destination exists");
    errno = EEXIST;
    return -1;
  }
  if(S_ISDIR(src_st.st_mode) != S_ISDIR(target_st.st_mode)) {
    snprintf(error, error_size, "remove conflicting file or directory first");
    errno = EEXIST;
    return -1;
  }
  return 0;
}

static int
move_requires_copy(const char *src, const char *target) {
  struct stat src_st;
  struct stat target_st;
  struct stat dst_dir_st;
  char parent[PATH_MAX];

  if(lstat(src, &src_st)) {
    return -1;
  }
  if(net_path(src) || net_path(target)) {
    int compatible = net_rename_compatible(src, target);
    if(compatible <= 0) return compatible ? -1 : 1;
  }
  if(!lstat(target, &target_st)) {
    if(S_ISDIR(src_st.st_mode) && S_ISDIR(target_st.st_mode)) {
      return 1;
    }
    return src_st.st_dev != target_st.st_dev;
  }
  if(path_dirname(target, parent, sizeof(parent)) || stat(parent, &dst_dir_st)) {
    return -1;
  }
  return src_st.st_dev != dst_dir_st.st_dev;
}

static int
check_task_targets_writable(file_task_t *task, char *error, size_t error_size,
                            char *code, size_t code_size, char *arg, size_t arg_size) {
  char **checked_dirs = NULL;
  size_t checked_dir_count = 0;
  size_t i;

  for(i = 0; i < task->src_count; i++) {
    char target[PATH_MAX];

    if(task_cancel_requested(task)) {
      free_paths(checked_dirs, checked_dir_count);
      return -1;
    }
    if(task_target_path(task, task->srcs[i], target, sizeof(target))) {
      snprintf(error, error_size, "target path is too long");
      snprintf(code, code_size, "target_path_too_long");
      free_paths(checked_dirs, checked_dir_count);
      return -1;
    }
    if(check_target_writable(target, &checked_dirs, &checked_dir_count,
                             error, error_size, code, code_size, arg, arg_size)) {
      const char *ntfs_code = usbntfs_error();
      if(ntfs_code) snprintf(code, code_size, "%s", ntfs_code);
      free_paths(checked_dirs, checked_dir_count);
      return -1;
    }
  }
  free_paths(checked_dirs, checked_dir_count);
  return 0;
}

static int
task_target_path(file_task_t *task, const char *src, char *out, size_t size) {
  if(task->src_count > 1) {
    char name[PATH_MAX]; path_basename_copy(src,name,sizeof(name));
    return path_join(out, size, task->dst, name);
  }
  if(strlen(task->dst) >= size) {
    errno = ENAMETOOLONG;
    return -1;
  }
  strcpy(out, task->dst);
  return 0;
}

static int
request_target_path(const char *src, const char *dst, size_t src_count,
                    char *out, size_t size) {
  if(src_count > 1) {
    char name[PATH_MAX]; path_basename_copy(src,name,sizeof(name));
    return path_join(out, size, dst, name);
  }
  return resolve_destination(src, dst, out, size);
}

static enum MHD_Result
task_request_error(struct MHD_Connection *conn, file_task_t *task,
                   char **srcs, size_t src_count,
                   unsigned int status, const char *msg) {
  free_paths(srcs, src_count);
  free(task);
  return send_json_error(conn, status, msg);
}

typedef struct extract_progress_context {
  file_task_t *task;
  unsigned long long last_done;
} extract_progress_context_t;

static int
extract_cancel_requested(void *arg) {
  return task_cancel_requested(((extract_progress_context_t *)arg)->task);
}

static void
extract_progress(void *arg, unsigned long long done,
                 unsigned long long total) {
  extract_progress_context_t *ctx = arg;
  unsigned long long add = done >= ctx->last_done ? done - ctx->last_done : done;

  pthread_mutex_lock(&g_tasks_lock);
  ctx->task->total = total;
  pthread_mutex_unlock(&g_tasks_lock);
  ctx->last_done = done;
  task_update(ctx->task, TASK_RUNNING, NULL, add, NULL);
}

static void
extract_current_file(void *arg, const char *path) {
  extract_progress_context_t *ctx = arg;
  task_update(ctx->task, TASK_RUNNING, path, 0, NULL);
}

static void *
extract_task_worker(file_task_t *task) {
  archive_helper_callbacks_t callbacks;
  archive_helper_result_t helper_result;
  extract_progress_context_t context;
  memset(&context, 0, sizeof(context));
  context.task = task;
  if(task->extract_attached) context.last_done = task->done;
  memset(&callbacks, 0, sizeof(callbacks));
  callbacks.cancel_requested = extract_cancel_requested;
  callbacks.progress = extract_progress;
  callbacks.current_file = extract_current_file;
  callbacks.arg = &context;
  task_update(task, TASK_RUNNING, task->srcs[0], 0, NULL);

  if((task->extract_attached ?
      archive_helper_attach(task->id, &callbacks, &helper_result) :
      archive_helper_extract(task->id, task->srcs, task->extract_destinations,
                             task->src_count,
                             task->password ? task->password : "",
                             task->extract_overwrite,
                             &callbacks, &helper_result))) {
    if(!strcmp(helper_result.code, "canceled") || task_cancel_requested(task)) {
      task_update(task, TASK_CANCELED,
                  task->current[0] ? task->current : task->src,
                  0, "canceled");
    } else {
      task_set_error_code(task,
                          helper_result.code[0] ? helper_result.code :
                          "archive_extract_failed",
                          !strcmp(helper_result.code, "archive_password_required") ?
                          (task->current[0] ? task->current : task->srcs[0]) :
                          !strcmp(helper_result.code, "archive_missing_volume") ?
                          helper_result.message : NULL);
      task_update(task, TASK_FAILED,
                  task->current[0] ? task->current : task->src, 0,
                  helper_result.message[0] ? helper_result.message :
                  "archive extraction failed");
    }
    return NULL;
  }
  {
    time_t completed_at = time(NULL);
    pthread_mutex_lock(&g_tasks_lock);
    task->upload_completed = task->src_count;
    task->state = TASK_DONE;
    if(task->total) task->done = task->total;
    else if(task->done) task->total = task->done;
    task->updated_at = completed_at;
    record_task_completion_locked(task, completed_at);
    pthread_mutex_unlock(&g_tasks_lock);
  }
  return NULL;
}

static void *
task_worker(void *arg) {
  usbntfs_clear_error();
  file_task_t *task = arg;
  unsigned long long total = 0;
  unsigned long long required = 0;
  int ret = -1;

  task_update(task, TASK_RUNNING, "preparing", 0, NULL);

  if(task_cancel_requested(task)) {
    task_update(task, TASK_CANCELED, task->src, 0, "canceled");
    return NULL;
  }
  if(task->op==TASK_MOVE || task->op==TASK_DELETE || task->op==TASK_CHMOD) {
    for(size_t i=0;i<task->src_count;i++) {
      if(usbntfs_path(task->srcs[i]) && usbntfs_access(task->srcs[i],W_OK)) {
        task_set_error_code(task,usbntfs_error(),NULL);
        task_update(task,TASK_FAILED,task->srcs[i],0,strerror(errno));
        return NULL;
      }
    }
  }
  if(task->op == TASK_EXTRACT) {
    return extract_task_worker(task);
  }
  if(task->op == TASK_HASH) {
    hash_task_run(task);
    return NULL;
  }
  if(task->op == TASK_COMPRESS) {
    compress_task_run(task);
    return NULL;
  }
  if((task->op == TASK_COPY || task->op == TASK_MOVE) && task->from_queue) {
    /* Earlier queue entries may have created or removed these paths. */
    for(size_t i = 0; i < task->src_count; i++) {
      char target[PATH_MAX];
      char error[128] = {0};

      if(task_target_path(task, task->srcs[i], target, sizeof(target))) {
        task_update(task, TASK_FAILED, task->srcs[i], 0, strerror(errno));
        return NULL;
      }
      if(validate_task_target(task->srcs[i], target, task->overwrite,
                              error, sizeof(error))) {
        if(errno == EEXIST && !task->overwrite) {
          task_set_error_code(task, "destination_exists", target);
        } else if(!strcmp(error, "source not found")) {
          task_set_error_code(task, "source_not_found", task->srcs[i]);
        }
        task_update(task, TASK_FAILED, task->srcs[i], 0,
                    error[0] ? error : strerror(errno));
        return NULL;
      }
    }
  }
  if(task->op == TASK_COPY || task->op == TASK_MOVE) {
    char error[160] = {0};
    char code[64] = {0};
    char arg[PATH_MAX + 96] = {0};

    task_update(task, TASK_RUNNING, "checking target permissions", 0, NULL);
    if(check_task_targets_writable(task, error, sizeof(error),
                                   code, sizeof(code), arg, sizeof(arg))) {
      if(errno == ECANCELED || task_cancel_requested(task)) {
        task_update(task, TASK_CANCELED, task->current[0] ? task->current : task->src,
                    0, "canceled");
      } else {
        task_set_error_code(task, code, arg);
        task_update(task, TASK_FAILED, task->current[0] ? task->current : task->dst,
                    0, error[0] ? error : strerror(errno));
      }
      return NULL;
    }
  }
  if(task->op == TASK_COPY || task->op == TASK_MOVE) {
    size_t i;
    for(i = 0; i < task->src_count; i++) {
      unsigned long long before = total;
      int needs_space = task->op == TASK_COPY;
      char target[PATH_MAX];

      if(task->op == TASK_COPY || task->op == TASK_MOVE) {
        if(task_target_path(task, task->srcs[i], target, sizeof(target))) {
          task_update(task, TASK_FAILED, task->srcs[i], 0, strerror(errno));
          return NULL;
        }
      }
      if(task->op == TASK_MOVE) {
        needs_space = move_requires_copy(task->srcs[i], target);
        if(needs_space < 0) {
          task_update(task, TASK_FAILED, task->srcs[i], 0, strerror(errno));
          return NULL;
        }
        if(!needs_space) {
          continue;
        }
      }
      if(count_transfer_source(task, task->srcs[i], target, &total,
                                &task->file_count, &task->dir_count)) {
        if(errno == ECANCELED || task_cancel_requested(task)) {
          task_update(task, TASK_CANCELED, task->srcs[i], 0, "canceled");
        } else {
          if(errno == ENAMETOOLONG) {
            task_set_error_code(task, "path_too_long", NULL);
          }
          task_update(task, TASK_FAILED, task->srcs[i], 0, strerror(errno));
        }
        return NULL;
      }
      if(needs_space) {
        required += total - before;
      }
    }
    task_set_total(task, total);

    if(task->op == TASK_COPY || task->op == TASK_MOVE) {
      char error[128] = {0};
      char code[64] = {0};
      char arg[PATH_MAX] = {0};

      if(check_target_space(task->dst, required, error, sizeof(error),
                            code, sizeof(code), arg, sizeof(arg))) {
        task_set_error_code(task, code, arg);
        task_update(task, TASK_FAILED, task->dst, 0, error[0] ? error : strerror(errno));
        return NULL;
      }
    }
  }

  if(task->op == TASK_COPY) {
    size_t i;
    ret = 0;
    for(i = 0; i < task->src_count && !ret; i++) {
      char target[PATH_MAX];
      if(task_target_path(task, task->srcs[i], target, sizeof(target))) {
        ret = -1;
        break;
      }
      ret = copy_path(task, task->srcs[i], target);
    }
  } else if(task->op == TASK_MOVE) {
    size_t i;
    ret = 0;
    for(i = 0; i < task->src_count && !ret; i++) {
      char target[PATH_MAX];
      if(task_target_path(task, task->srcs[i], target, sizeof(target))) {
        ret = -1;
        break;
      }
      ret = move_path(task, task->srcs[i], target);
    }
  } else if(task->op == TASK_DELETE) {
    size_t i;
    ret = 0;
    for(i = 0; i < task->src_count && !ret; i++) {
      ret = remove_path(task, task->srcs[i]);
    }
  } else if(task->op == TASK_CHMOD) {
    unsigned long long ignored_bytes = 0;
    size_t i;

    ret = 0;
    if(task->recursive) {
      for(i = 0; i < task->src_count; i++) {
        size_t files_before = task->file_count;
        size_t dirs_before = task->dir_count;

        if(count_task_path_bytes(task, task->srcs[i], task->srcs[i],
                                 &ignored_bytes, &task->file_count,
                                 &task->dir_count)) {
          ret = -1;
          break;
        }
        if(files_before == task->file_count && dirs_before == task->dir_count) {
          task->file_count++;
        }
      }
      total = task->file_count + task->dir_count;
    } else {
      total = task->src_count;
    }
    if(!ret) {
      task_set_total(task, total);
      for(i = 0; i < task->src_count && !ret; i++) {
        ret = chmod_task_path(task, task->srcs[i], task->chmod_mode,
                              task->recursive);
      }
    }
  }

  if(ret) {
    if(errno == ECANCELED || task_cancel_requested(task)) {
      task_update(task, TASK_CANCELED, task->current[0] ? task->current : task->src,
                  0, "canceled");
    } else {
      if(usbntfs_error())task_set_error_code(task,usbntfs_error(),NULL);
      else if(task->op == TASK_CHMOD) {
        task_set_error_code(task, "chmod_failed",
                            task->current[0] ? task->current : task->src);
      }
      task_update(task, TASK_FAILED, task->current[0] ? task->current : task->src,
                  0, strerror(errno));
    }
  } else {
    time_t completed_at = time(NULL);
    pthread_mutex_lock(&g_tasks_lock);
    task->state = TASK_DONE;
    if(task->total) {
      task->done = task->total;
    }
    task->updated_at = completed_at;
    record_task_completion_locked(task, completed_at);
    pthread_mutex_unlock(&g_tasks_lock);
  }

  return NULL;
}

#define QUEUE_MAX_ENTRIES 100

/* Tasks started directly run side by side, up to MAX_PARALLEL_TASKS; more
   wait for a free slot. The user queue runs one entry at a time: on a single
   drive one stream is fastest, while copies between different drives gain
   from running together. Two tasks never touch overlapping paths when either
   of them writes there. */
#define MAX_PARALLEL_TASKS 3

static int g_queue_running;
static size_t g_queue_done;
static size_t g_queue_failed;

static void dispatch_locked(void);

/* Every task thread ends here so waiting tasks and the queue advance and PS5
   notifications fire no matter which operation finished. */
static void *
task_thread(void *arg) {
  file_task_t *task = arg;

  task_worker(task);
  task_notify_finished(task);
  pthread_mutex_lock(&g_tasks_lock);
  if(task->from_queue) {
    if(task->state == TASK_DONE) g_queue_done++;
    else g_queue_failed++;
  }
  task->worker_active = 0;
  dispatch_locked();
  pthread_mutex_unlock(&g_tasks_lock);
  return NULL;
}

/* Caller holds g_tasks_lock. */
static int
start_task_thread_locked(file_task_t *task) {
  task->worker_active = 1;
  if(pthread_create(&task->thread, NULL, task_thread, task)) {
    task->worker_active = 0;
    task->state = TASK_FAILED;
    snprintf(task->error, sizeof(task->error), "pthread_create failed");
    task->updated_at = time(NULL);
    return -1;
  }
  pthread_detach(task->thread);
  return 0;
}

static file_task_t *
next_held_task_locked(void) {
  file_task_t *task, *next = NULL;

  for(task = g_tasks; task; task = task->next) {
    if(task->held && task->state == TASK_QUEUED &&
       (!next || task->queue_seq < next->queue_seq)) next = task;
  }
  return next;
}

static size_t
held_task_count_locked(void) {
  size_t count = 0;

  for(file_task_t *task = g_tasks; task; task = task->next) {
    if(task->held && task->state == TASK_QUEUED) count++;
  }
  return count;
}

/* ---- Paths each task reads and writes ---- */

typedef struct access_entry {
  char *path;
  int write;
} access_entry_t;

typedef struct access_set {
  access_entry_t *items;
  size_t count;
  size_t cap;
} access_set_t;

static void
access_add(access_set_t *set, const char *path, int write) {
  char *copy;

  if(!path || !path[0]) return;
  if(set->count == set->cap) {
    size_t cap = set->cap ? set->cap * 2 : 8;
    access_entry_t *grown = realloc(set->items, cap * sizeof(*grown));
    if(!grown) return;
    set->items = grown;
    set->cap = cap;
  }
  if(!(copy = strdup(path))) return;
  set->items[set->count].path = copy;
  set->items[set->count].write = write;
  set->count++;
}

static void
access_free(access_set_t *set) {
  for(size_t i = 0; i < set->count; i++) free(set->items[i].path);
  free(set->items);
  memset(set, 0, sizeof(*set));
}

static void
task_access(file_task_t *task, access_set_t *set) {
  for(size_t i = 0; i < task->src_count; i++) {
    const char *src = task->srcs[i];
    char target[PATH_MAX];

    switch(task->op) {
    case TASK_COPY:
    case TASK_MOVE:
      access_add(set, src, task->op == TASK_MOVE);
      if(!task_target_path(task, src, target, sizeof(target))) access_add(set, target, 1);
      break;
    case TASK_DELETE:
    case TASK_CHMOD:
      access_add(set, src, 1);
      break;
    case TASK_EXTRACT:
      access_add(set, src, 0);
      if(task->extract_destinations && task->extract_destinations[i]) {
        access_add(set, task->extract_destinations[i], 1);
      }
      break;
    case TASK_HASH:
    case TASK_COMPRESS:
      access_add(set, src, 0);
      break;
    default:
      break;
    }
  }
  if(task->op == TASK_COMPRESS) access_add(set, task->dst, 1);
}

/* Same path, or one inside the other. */
static int
paths_overlap(const char *a, const char *b) {
  size_t la = strlen(a), lb = strlen(b), n;

  while(la > 1 && a[la - 1] == '/') la--;
  while(lb > 1 && b[lb - 1] == '/') lb--;
  if((la == 1 && a[0] == '/') || (lb == 1 && b[0] == '/')) return 1;
  n = la < lb ? la : lb;
  if(strncmp(a, b, n)) return 0;
  if(la == lb) return 1;
  return (la < lb ? b[n] : a[n]) == '/';
}

/* Tasks that occupy paths. Uploads and downloads stream through a browser
   and are checked where they write instead. */
static int
scheduled_task(const file_task_t *task) {
  return !task->held && task_is_active(task) && task->op != TASK_PKG_INSTALL &&
         task->op != TASK_UPLOAD && task->op != TASK_DOWNLOAD;
}

static size_t
running_slots_locked(void) {
  size_t count = 0;

  for(file_task_t *task = g_tasks; task; task = task->next) {
    if(scheduled_task(task) && !task->waiting) count++;
  }
  return count;
}

#define CONFLICT_RUNNING 0       /* Only tasks that are running. */
#define CONFLICT_ALL 1           /* Running and waiting tasks. */
#define CONFLICT_OLDER_WAITING 2 /* Running, and waiting tasks started earlier. */

/* Non-zero when task shares a path with another active task and either one
   writes it. The overlapping path of task is copied to arg. */
static int
task_conflict_locked(file_task_t *task, char *arg, size_t arg_size,
                     int include_waiting) {
  access_set_t mine = {0};
  int found = 0;

  task_access(task, &mine);
  for(file_task_t *other = g_tasks; other && !found; other = other->next) {
    access_set_t theirs = {0};

    if(other == task || !scheduled_task(other)) continue;
    if(other->waiting && !(include_waiting == CONFLICT_ALL ||
                           (include_waiting == CONFLICT_OLDER_WAITING &&
                            other->id < task->id))) continue;
    task_access(other, &theirs);
    for(size_t i = 0; i < mine.count && !found; i++) {
      for(size_t j = 0; j < theirs.count && !found; j++) {
        if((mine.items[i].write || theirs.items[j].write) &&
           paths_overlap(mine.items[i].path, theirs.items[j].path)) {
          found = 1;
          if(arg) snprintf(arg, arg_size, "%s", mine.items[i].path);
        }
      }
    }
    access_free(&theirs);
  }
  access_free(&mine);
  return found;
}

/* Whether a running task uses path. strict: any read or write of a path that
   overlaps it (rename, mkdir, text saves). Otherwise only when path lies in
   or under something a task writes (uploads into a folder). */
int
path_busy(const char *path, int strict) {
  int busy = 0;

  if(!path) return 0;
  pthread_mutex_lock(&g_tasks_lock);
  for(file_task_t *task = g_tasks; task && !busy; task = task->next) {
    access_set_t set = {0};

    if(!scheduled_task(task)) continue;
    task_access(task, &set);
    for(size_t i = 0; i < set.count && !busy; i++) {
      if(strict ? paths_overlap(path, set.items[i].path) :
         set.items[i].write && paths_overlap(path, set.items[i].path) &&
         strlen(path) >= strlen(set.items[i].path)) busy = 1;
    }
    access_free(&set);
  }
  pthread_mutex_unlock(&g_tasks_lock);
  return busy;
}

enum MHD_Result
send_path_busy(struct MHD_Connection *conn, const char *path) {
  return send_json_error_detail(conn, MHD_HTTP_CONFLICT,
                                "the path is used by a running task",
                                "path_busy", path);
}

/* Caller holds g_tasks_lock. Starts waiting tasks while slots are free, and
   the next queue entry once the previous one has finished. */
static void
dispatch_locked(void) {
  for(;;) {
    file_task_t *next = NULL;

    if(running_slots_locked() >= MAX_PARALLEL_TASKS) break;
    for(file_task_t *task = g_tasks; task; task = task->next) {
      /* Overlapping tasks keep the order they were started in. */
      if(scheduled_task(task) && task->waiting && (!next || task->id < next->id) &&
         !task_conflict_locked(task, NULL, 0, CONFLICT_OLDER_WAITING)) next = task;
    }
    if(!next) break;
    next->waiting = 0;
    next->wait_conflict = 0;
    next->created_at = time(NULL);
    next->updated_at = next->created_at;
    start_task_thread_locked(next);
  }

  while(g_queue_running) {
    file_task_t *next;

    for(file_task_t *task = g_tasks; task; task = task->next) {
      if(task->from_queue && !task->held && task_is_active(task)) return;
    }
    if(!(next = next_held_task_locked())) {
      g_queue_running = 0;
      if(g_queue_done || g_queue_failed) {
        notify_user("Web File Manager\nQueue finished: %zu done, %zu failed",
                    g_queue_done, g_queue_failed);
      }
      g_queue_done = 0;
      g_queue_failed = 0;
      return;
    }
    if(running_slots_locked() >= MAX_PARALLEL_TASKS ||
       task_conflict_locked(next, NULL, 0, CONFLICT_ALL)) return;
    next->held = 0;
    next->from_queue = 1;
    next->created_at = time(NULL);
    next->updated_at = next->created_at;
    if(!start_task_thread_locked(next)) return;
    g_queue_failed++;
  }
}

/* Takes ownership of task. hold = add to the user queue instead of running. */
static enum MHD_Result
submit_task(struct MHD_Connection *conn, file_task_t *task, int hold) {
  strbuf_t b = {0};
  char busy_path[PATH_MAX] = {0};
  unsigned long id;
  int waiting = 0;
  int conflict = 0;

  task->remote_client = request_from_remote_client(conn);
  task->state = TASK_QUEUED;
  task->created_at = time(NULL);
  task->updated_at = task->created_at;

  pthread_mutex_lock(&g_tasks_lock);
  remove_finished_tasks_locked();
  if(hold && held_task_count_locked() >= QUEUE_MAX_ENTRIES) {
    pthread_mutex_unlock(&g_tasks_lock);
    free_task(task);
    return send_json_error_detail(conn, MHD_HTTP_CONFLICT, "the queue is full",
                                  "queue_full", NULL);
  }
  /* Paths another task uses: wait for it rather than fail. Running both
     could read half-written files or remove what the other still needs. */
  if(!hold) conflict = task_conflict_locked(task, busy_path, sizeof(busy_path), CONFLICT_ALL);
  task->id = g_next_task_id++;
  task->queue_seq = task->id;
  task->held = hold;
  task->waiting = !hold;
  task->next = g_tasks;
  g_tasks = task;
  id = task->id;
  if(!hold) {
    if(!conflict && running_slots_locked() < MAX_PARALLEL_TASKS) {
      task->waiting = 0;
      start_task_thread_locked(task);
    } else {
      waiting = 1;
      task->wait_conflict = conflict;
    }
  }
  pthread_mutex_unlock(&g_tasks_lock);

  strbuf_printf(&b, "{\"ok\":true,\"task_id\":%lu,\"queued\":%s,\"waiting\":%s,\"wait_reason\":\"%s\",\"busy_path\":",
                id, hold ? "true" : "false", waiting ? "true" : "false",
                !waiting ? "" : conflict ? "conflict" : "slot");
  json_escape(&b, conflict ? busy_path : "");
  strbuf_append(&b, "}");
  return send_buffer(conn, MHD_HTTP_OK, b.data, "application/json");
}

static int
form_flag(const char *body, size_t body_size, const char *key) {
  char *value = body_form_value(body, body_size, key);
  int set = value && !strcmp(value, "1");

  free(value);
  return set;
}

/* Detach a held entry from the task list. Caller holds g_tasks_lock. */
static file_task_t *
unlink_held_task_locked(unsigned long id) {
  for(file_task_t **link = &g_tasks; *link; link = &(*link)->next) {
    file_task_t *task = *link;
    if(task->id == id && task->held && task->state == TASK_QUEUED) {
      *link = task->next;
      task->next = NULL;
      return task;
    }
  }
  return NULL;
}

static enum MHD_Result
api_queue(struct MHD_Connection *conn, const char *url, const char *method) {
  char *id_text = query_value(conn, "id");
  char *dir = query_value(conn, "dir");
  unsigned long id = id_text ? strtoul(id_text, NULL, 10) : 0;
  const char *action = url + strlen("/api/queue/");
  file_task_t *removed = NULL;
  int found = 1;

  free(id_text);
  if(strcmp(method, MHD_HTTP_METHOD_POST)) {
    free(dir);
    return send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method");
  }
  pthread_mutex_lock(&g_tasks_lock);
  if(!strcmp(action, "start")) {
    if(!g_queue_running) {
      g_queue_done = 0;
      g_queue_failed = 0;
    }
    g_queue_running = 1;
    dispatch_locked();
  } else if(!strcmp(action, "stop")) {
    g_queue_running = 0;
  } else if(!strcmp(action, "remove")) {
    found = (removed = unlink_held_task_locked(id)) != NULL;
  } else if(!strcmp(action, "clear")) {
    file_task_t *task;
    while((task = next_held_task_locked())) {
      task = unlink_held_task_locked(task->id);
      task->next = removed;
      removed = task;
    }
  } else if(!strcmp(action, "move")) {
    file_task_t *task = find_task_locked(id), *other = NULL;
    int up = dir && !strcmp(dir, "up");

    found = task && task->held;
    if(found) {
      for(file_task_t *t = g_tasks; t; t = t->next) {
        if(!t->held || t == task) continue;
        if(up ? t->queue_seq < task->queue_seq && (!other || t->queue_seq > other->queue_seq)
              : t->queue_seq > task->queue_seq && (!other || t->queue_seq < other->queue_seq)) {
          other = t;
        }
      }
      if(other) {
        unsigned long seq = task->queue_seq;
        task->queue_seq = other->queue_seq;
        other->queue_seq = seq;
      }
    }
  } else {
    found = -1;
  }
  pthread_mutex_unlock(&g_tasks_lock);
  free(dir);
  while(removed) {
    file_task_t *next = removed->next;
    free_task(removed);
    removed = next;
  }
  if(found < 0) return send_json_error(conn, MHD_HTTP_NOT_FOUND, "unknown api");
  return found ? send_json_ok(conn) :
                 send_json_error(conn, MHD_HTTP_NOT_FOUND, "active task not found");
}

void
filemgr_recover_extract_tasks(void) {
  archive_helper_snapshot_t *snapshots = NULL;
  size_t count = 0;
  size_t i;

  if(archive_helper_list_tasks(&snapshots, &count)) return;
  for(i = 0; i < count; i++) {
    archive_helper_snapshot_t *snapshot = &snapshots[i];
    file_task_t *task = calloc(1, sizeof(*task));

    if(!task) continue;
    task->op = TASK_EXTRACT;
    task->state = TASK_QUEUED;
    task->id = snapshot->job_id;
    task->srcs = snapshot->sources;
    task->src_count = snapshot->count;
    task->extract_destinations = snapshot->destinations;
    task->extract_attached = 1;
    task->total = snapshot->total;
    task->done = snapshot->done;
    task->upload_completed = snapshot->completed_count;
    snprintf(task->src, sizeof(task->src), "%s%s", task->srcs[0],
             task->src_count > 1 ? " ..." : "");
    snprintf(task->dst, sizeof(task->dst), "%s", task->extract_destinations[0]);
    snprintf(task->current, sizeof(task->current), "%s", snapshot->current);
    task->created_at = time(NULL);
    task->updated_at = task->created_at;
    snapshot->sources = NULL;
    snapshot->destinations = NULL;
    snapshot->count = 0;

    pthread_mutex_lock(&g_tasks_lock);
    if(task->id >= g_next_task_id) g_next_task_id = task->id + 1;
    task->queue_seq = task->id;
    task->next = g_tasks;
    g_tasks = task;
    start_task_thread_locked(task);
    pthread_mutex_unlock(&g_tasks_lock);
  }
  archive_helper_free_snapshots(snapshots, count);
}

static enum MHD_Result
create_task_response(struct MHD_Connection *conn, task_op_t op,
                     char **srcs, size_t src_count, const char *dst,
                     int overwrite, unsigned int chmod_mode, int recursive,
                     int hold) {
  file_task_t *task = calloc(1, sizeof(file_task_t));
  struct stat st;
  size_t i;

  if(!task) {
    free_paths(srcs, src_count);
    return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
  }
  if(!src_count) {
    return task_request_error(conn, task, srcs, src_count,
                              MHD_HTTP_BAD_REQUEST, "no source paths");
  }
  if(dst && src_count > 1) {
    if(stat(dst, &st) || !S_ISDIR(st.st_mode)) {
      return task_request_error(conn, task, srcs, src_count,
                                MHD_HTTP_BAD_REQUEST,
                                "destination must be a directory for multiple items");
    }
  }
  if(dst) {
    for(i = 0; i < src_count; i++) {
      char target[PATH_MAX];
      char error[128] = {0};
      if(request_target_path(srcs[i], dst, src_count, target, sizeof(target))) {
        return task_request_error(conn, task, srcs, src_count,
                                  MHD_HTTP_BAD_REQUEST, NULL);
      }
      if(validate_task_target(srcs[i], target, overwrite, error, sizeof(error))) {
        return task_request_error(conn, task, srcs, src_count,
                                  MHD_HTTP_CONFLICT, error[0] ? error : NULL);
      }
    }
  }

  task->op = op;
  task->state = TASK_QUEUED;
  task->chmod_mode = chmod_mode;
  task->recursive = recursive;
  task->overwrite = overwrite;
  task->srcs = srcs;
  task->src_count = src_count;
  snprintf(task->src, sizeof(task->src), "%s%s",
           srcs[0], src_count > 1 ? " ..." : "");
  if(dst) {
    if(src_count == 1) {
      char target[PATH_MAX];
      if(request_target_path(srcs[0], dst, src_count, target, sizeof(target))) {
        return task_request_error(conn, task, srcs, src_count,
                                  MHD_HTTP_BAD_REQUEST, NULL);
      }
      snprintf(task->dst, sizeof(task->dst), "%s", target);
    } else {
      snprintf(task->dst, sizeof(task->dst), "%s", dst);
    }
  }
  return submit_task(conn, task, hold);
}

static enum MHD_Result
api_tasks(struct MHD_Connection *conn) {
  strbuf_t b = {0};
  file_task_t *task;
  char *ack_text = query_value(conn, "download_ack");
  unsigned long download_ack = ack_text ? strtoul(ack_text, NULL, 10) : 0;
  time_t now = time(NULL);
  int first = 1;

  free(ack_text);
  strbuf_append(&b, "{\"ok\":true,\"tasks\":[");
  pthread_mutex_lock(&g_tasks_lock);
  for(task = g_tasks; task; task = task->next) {
    if(task->op == TASK_DOWNLOAD && task->id == download_ack && !task_is_active(task))
      task->reported = 1;
    if(!first) {
      strbuf_append(&b, ",");
    }
    first = 0;
    strbuf_printf(&b, "{\"id\":%lu,\"op\":\"%s\",\"state\":\"%s\",",
                  task->id, task_op_name(task->op), task_state_name(task->state));
    strbuf_append(&b, "\"src\":");
    json_escape(&b, task->src);
    strbuf_append(&b, ",\"dst\":");
    json_escape(&b, task->dst);
    strbuf_append(&b, ",\"current\":");
    json_escape(&b, task->current);
    strbuf_append(&b, ",\"error\":");
    json_escape(&b, task->error);
    strbuf_append(&b, ",\"error_code\":");
    json_escape(&b, task->error_code);
    strbuf_append(&b, ",\"error_arg\":");
    json_escape(&b, task->error_arg);
    strbuf_printf(&b, ",\"held\":%s,\"waiting\":%s,\"wait_reason\":\"%s\",\"queue_seq\":%lu,\"has_result\":%s,\"remote\":%s",
                  task->held ? "true" : "false", task->waiting ? "true" : "false",
                  !task->waiting ? "" : task->wait_conflict ? "conflict" : "slot",
                  task->queue_seq,
                  task->result ? "true" : "false",
                  task->remote_client ? "true" : "false");
    strbuf_printf(&b, ",\"src_count\":%zu,\"completed_count\":%zu,\"total\":%llu,\"done\":%llu,\"speed\":%llu,\"eta\":%llu,\"cancel_requested\":%s,\"created_at\":%lld,\"elapsed\":%lld,\"total_elapsed\":%lld,\"updated_at\":%lld}",
                  task->src_count, task->upload_completed,
                  task->total, task->done, task->speed, task->eta,
                  task->cancel_requested ? "true" : "false",
                  (long long)task->created_at,
                  task->transfer_started_at ? (long long)(now - task->transfer_started_at) : 0LL,
                  task->created_at ? (long long)(now - task->created_at) : 0LL,
                  (long long)task->updated_at);
    if(!task_is_active(task) && task->op != TASK_DOWNLOAD) task->reported = 1;
  }
  strbuf_printf(&b, "],\"now\":%lld,\"queue_running\":%s,\"clipboard_version\":%lu,\"completion\":",
                (long long)now, g_queue_running ? "true" : "false",
                clipboard_version());
  if(g_last_completion.id) {
    strbuf_printf(&b, "{\"id\":%lu,\"op\":\"%s\",\"src\":",
                  g_last_completion.id, task_op_name(g_last_completion.op));
    json_escape(&b, g_last_completion.src);
    strbuf_printf(&b, ",\"src_count\":%zu,\"elapsed\":%lld,\"total\":%llu,\"file_count\":%zu}",
                  g_last_completion.src_count,
                  (long long)g_last_completion.elapsed,
                  g_last_completion.total, g_last_completion.file_count);
  } else {
    strbuf_append(&b, "null");
  }
  remove_finished_tasks_locked();
  pthread_mutex_unlock(&g_tasks_lock);
  strbuf_append(&b, "}");
  return send_buffer(conn, MHD_HTTP_OK, b.data, "application/json");
}

static enum MHD_Result
api_cancel(struct MHD_Connection *conn) {
  char *idstr = query_value(conn, "id");
  unsigned long id = idstr ? strtoul(idstr, NULL, 10) : 0;
  file_task_t *task;
  int found = 0;

  free(idstr);
  pthread_mutex_lock(&g_tasks_lock);
  if((task = unlink_held_task_locked(id))) {
    pthread_mutex_unlock(&g_tasks_lock);
    free_task(task);
    return send_json_ok(conn);
  }
  for(task = g_tasks; task; task = task->next) {
    if(task->id == id && task->op != TASK_PKG_INSTALL && task_is_active(task)) {
      task->cancel_requested = 1;
      if(task->waiting) {
        task->waiting = 0;
        task->state = TASK_CANCELED;
        snprintf(task->error, sizeof(task->error), "canceled");
      }
      if(task->op == TASK_DOWNLOAD && task->state == TASK_QUEUED) {
        task->state = TASK_CANCELED;
        snprintf(task->error, sizeof(task->error), "canceled");
      }
      task->updated_at = time(NULL);
      found = 1;
      break;
    }
  }
  pthread_mutex_unlock(&g_tasks_lock);

  return found ? send_json_ok(conn) :
                 send_json_error(conn, MHD_HTTP_NOT_FOUND, "active task not found");
}

static void *
stop_websrv_later(void *arg) {
  (void)arg;
  usleep(250000);
#if !WFM_HOST
  (void)navigate_to_home();
  /* Keep this process alive while ShellUI handles the asynchronous URI. */
  usleep(1000000);
#endif
  websrv_stop();
  return NULL;
}

static enum MHD_Result
api_exit(struct MHD_Connection *conn) {
  pthread_t thread;
  int error;

#if !WFM_HOST
  pthread_mutex_lock(&g_browser_layout_lock);
  if(g_browser_layout_busy) {
    pthread_mutex_unlock(&g_browser_layout_lock);
    return send_json_error_detail(conn, MHD_HTTP_CONFLICT,
      "a browser operation is already in progress", "browser_layout_busy", NULL);
  }
#endif
  error = pthread_create(&thread, NULL, stop_websrv_later, NULL);
#if !WFM_HOST
  if(!error) g_browser_layout_busy = 1;
  pthread_mutex_unlock(&g_browser_layout_lock);
#endif
  if(error) {
    errno = error;
    return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, NULL);
  }
  pthread_detach(thread);
  return send_json_ok(conn);
}

#if !WFM_HOST
typedef struct browser_layout_request {
  int restore;
  int zh;
  char url[PATH_MAX * 6 + 320];
} browser_layout_request_t;

static int
browser_hash_valid(const char *hash) {
  if(!hash || hash[0] != '#') return 0;
  for(const unsigned char *p = (const unsigned char *)hash; *p; p++) {
    if(*p < 33 || *p > 126) return 0;
  }
  return 1;
}

static void *
change_browser_layout(void *arg) {
  browser_layout_request_t *request = arg;
  struct sigaction saved, action = {.sa_handler = SIG_DFL};
  int result;

  /* Let the HTTP response arrive before leaving the browser. */
  usleep(250000);
  if(navigate_to_home()) {
    notify_user(request->zh ? "浏览器布局切换失败：无法返回主界面。" :
                             "Browser layout change failed: cannot return to home.");
  } else {
    usleep(1000000);
    /* The standalone patch expects waitpid/ptrace, rather than SIGCHLD ignore. */
    sigemptyset(&action.sa_mask);
    if(sigaction(SIGCHLD, &action, &saved)) {
      notify_user(request->zh ? "浏览器布局切换失败：无法准备进程跟踪。" :
                               "Browser layout change failed: cannot prepare process tracing.");
    } else {
      (void)browser_patch(request->restore, request->url, request->zh);
      (void)sigaction(SIGCHLD, &saved, NULL);
    }
  }
  /* Reopen even if navigation, discovery, verification or INI writing failed. */
  result = sceSystemServiceLaunchWebBrowser(request->url, NULL);
#if WFM_DEBUG
  printf("Browser layout reopen %s: 0x%08X\n", request->url, (unsigned int)result);
#endif
  if(result) {
    notify_user(request->zh ? "无法重新打开浏览器，请从主界面打开文件管理器。" :
                             "Cannot reopen the browser. Open Web File Manager from home.");
  }
  free(request);
  pthread_mutex_lock(&g_browser_layout_lock);
  g_browser_layout_busy = 0;
  pthread_mutex_unlock(&g_browser_layout_lock);
  return NULL;
}
#endif

static enum MHD_Result
api_browser_layout(struct MHD_Connection *conn, const char *method,
                    const char *body, size_t body_size) {
  if(strcmp(method, MHD_HTTP_METHOD_POST)) {
    return send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method");
  }
#if WFM_HOST
  (void)body;
  (void)body_size;
  return send_json_error_detail(conn, MHD_HTTP_NOT_IMPLEMENTED,
    "browser layout changes are only available on PS5",
    "browser_layout_unsupported", NULL);
#else
  char *restore = body_form_value(body, body_size, "restore");
  char *hash = body_form_value(body, body_size, "hash");
  browser_layout_request_t *request = NULL;
  pthread_attr_t attr;
  pthread_t thread;
  int error, length;

  if(!restore || (strcmp(restore, "0") && strcmp(restore, "1")) ||
     !browser_hash_valid(hash)) {
    free(restore);
    free(hash);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  request = malloc(sizeof(*request));
  if(!request) {
    free(restore);
    free(hash);
    return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
  }
  request->restore = !strcmp(restore, "1");
  char *lang = body_form_value(body, body_size, "lang");
  request->zh = lang && (!strcmp(lang, "zh") || !strcmp(lang, "zh-CN"));
  free(lang);
  length = snprintf(request->url, sizeof(request->url),
                    "http://127.0.0.1:%u/%s", websrv_port(), hash);
  free(restore);
  free(hash);
  if(length < 0 || (size_t)length >= sizeof(request->url)) {
    free(request);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  if(has_active_task()) {
    free(request);
    return send_json_error(conn, MHD_HTTP_CONFLICT, "another task is running");
  }
  pthread_mutex_lock(&g_browser_layout_lock);
  if(g_browser_layout_busy) {
    pthread_mutex_unlock(&g_browser_layout_lock);
    free(request);
    return send_json_error_detail(conn, MHD_HTTP_CONFLICT,
      "a browser operation is already in progress", "browser_layout_busy", NULL);
  }
  g_browser_layout_busy = 1;
  error = pthread_attr_init(&attr);
  if(!error) {
    error = pthread_attr_setstacksize(&attr, 2 * 1024 * 1024);
    if(!error) error = pthread_create(&thread, &attr, change_browser_layout, request);
    pthread_attr_destroy(&attr);
  }
  if(error) g_browser_layout_busy = 0;
  pthread_mutex_unlock(&g_browser_layout_lock);
  if(error) {
    free(request);
    errno = error;
    return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, NULL);
  }
  pthread_detach(thread);
  return send_json_ok(conn);
#endif
}

static enum MHD_Result
api_copy(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char *dst = fs_path_value(body_form_value(body, body_size, "dst"));
  char *overwrite = body_form_value(body, body_size, "overwrite");
  char **paths = NULL;
  size_t count = 0;
  enum MHD_Result ret;

  if(!paths_raw || !dst || parse_paths(paths_raw, &paths, &count)) {
    free(paths_raw); free(dst); free(overwrite);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, NULL);
  }
  if(count == 1) {
    char target[PATH_MAX];
    if(request_target_path(paths[0], dst, count, target, sizeof(target)) ||
       !strcmp(paths[0], target)) {
      free_paths(paths, count); free(paths_raw); free(dst); free(overwrite);
      return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "source and destination are the same");
    }
  }
  ret = create_task_response(conn, TASK_COPY, paths, count, dst,
                             overwrite && !strcmp(overwrite, "1"), 0, 0,
                             form_flag(body, body_size, "queue"));
  free(paths_raw); free(dst); free(overwrite);
  return ret;
}

static enum MHD_Result
api_move(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char *dst = fs_path_value(body_form_value(body, body_size, "dst"));
  char *overwrite = body_form_value(body, body_size, "overwrite");
  char **paths = NULL;
  size_t count = 0;
  enum MHD_Result ret;

  if(!paths_raw || !dst || parse_paths(paths_raw, &paths, &count)) {
    free(paths_raw); free(dst); free(overwrite);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, NULL);
  }
  ret = create_task_response(conn, TASK_MOVE, paths, count, dst,
                             overwrite && !strcmp(overwrite, "1"), 0, 0,
                             form_flag(body, body_size, "queue"));
  free(paths_raw); free(dst); free(overwrite);
  return ret;
}

static enum MHD_Result
api_delete(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char **paths = NULL;
  size_t count = 0;
  enum MHD_Result ret;

  if(!paths_raw || parse_paths(paths_raw, &paths, &count)) {
    free(paths_raw);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  for(size_t i = 0; i < count; i++) {
    if(!strcmp(paths[i], "/")) {
      free_paths(paths, count); free(paths_raw);
      return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
    }
  }
  ret = create_task_response(conn, TASK_DELETE, paths, count, NULL, 0, 0, 0,
                             form_flag(body, body_size, "queue"));
  free(paths_raw);
  return ret;
}

static enum MHD_Result
api_rename(struct MHD_Connection *conn) {
  char *path = fs_path_value(query_value(conn, "path"));
  char *name = fs_path_value(query_value(conn, "name"));
  char parent[PATH_MAX];
  char target[PATH_MAX];
  int ret;

  if(!path || !name || path_dirname(path, parent, sizeof(parent)) ||
     path_join(target, sizeof(target), parent, name)) {
    free(path); free(name);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, NULL);
  }
  if(path_busy(path, 1) || path_busy(target, 1)) {
    enum MHD_Result busy = send_path_busy(conn, path);
    free(path); free(name);
    return busy;
  }

  ret = rename(path, target);
  free(path); free(name);
  return ret ? send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, NULL)
             : send_json_ok(conn);
}

static enum MHD_Result
api_mkdir(struct MHD_Connection *conn) {
  char *path = fs_path_value(query_value(conn, "path"));
  char *name = fs_path_value(query_value(conn, "name"));
  char target[PATH_MAX];
  int ret;

  if(!path || !name || path_join(target, sizeof(target), path, name)) {
    free(path); free(name);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, NULL);
  }
  if(path_busy(target, 1)) {
    enum MHD_Result busy = send_path_busy(conn, target);
    free(path); free(name);
    return busy;
  }
  ret = mkdir(target, 0777);
  if(!ret) {
    ret = chmod_path_0777(target);
  }
  free(path); free(name);
  return ret ? send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, NULL)
             : send_json_ok(conn);
}

static int
parse_permission_mode(const char *text, unsigned int *mode) {
  size_t i;

  if(!text || strlen(text) != 4 || text[0] != '0') {
    return -1;
  }
  for(i = 1; i < 4; i++) {
    if(text[i] < '0' || text[i] > '7') {
      return -1;
    }
  }
  *mode = (unsigned int)((text[1] - '0') << 6) |
          (unsigned int)((text[2] - '0') << 3) |
          (unsigned int)(text[3] - '0');
  return 0;
}

static int
chmod_task_path(file_task_t *task, const char *path,
                unsigned int mode, int recursive) {
  struct stat st;

  if(task_cancel_requested(task)) {
    return -1;
  }
  task_update(task, TASK_RUNNING, path, 0, NULL);
  if(lstat(path, &st)) {
    return -1;
  }
  if(recursive && S_ISDIR(st.st_mode)) {
    DIR *dir = opendir(path);
    const char *name;

    if(!dir) {
      return -1;
    }
    while((name = wfm_readdir_name(dir))) {
      char child[PATH_MAX];
      int error;

      if(!strcmp(name, ".") || !strcmp(name, "..")) {
        continue;
      }
      if(task_cancel_requested(task) ||
         path_join(child, sizeof(child), path, name) ||
         lstat(child, &st)) {
        error = errno;
        closedir(dir);
        errno = error;
        return -1;
      }
      /* A symlink has no portable mode of its own; never change its target. */
      if(!S_ISLNK(st.st_mode) && chmod_task_path(task, child, mode, 1)) {
        error = errno;
        closedir(dir);
        errno = error;
        return -1;
      }
    }
    if(wfm_dir_error(dir)) {
      closedir(dir);
      return -1;
    }
    closedir(dir);
  }
  task_update(task, TASK_RUNNING, path, 0, NULL);
  if(chmod_path_mode(path, mode)) {
    return -1;
  }
  task_update(task, TASK_RUNNING, path, 1, NULL);
  return 0;
}

static enum MHD_Result
api_launch_elf(struct MHD_Connection *conn, const char *body,
               size_t body_size) {
  char *path = fs_path_value(body_form_value(body, body_size, "path"));
  const char *extension = path ? strrchr(path, '.') : NULL;
  struct stat st;
  enum MHD_Result result;

  if(!path || (path[0] != '/' && !remote_path(path)) ||
     !extension || strcasecmp(extension, ".elf")) {
    free(path);
    return send_json_error_detail(conn, MHD_HTTP_BAD_REQUEST,
                                  "file is not an ELF payload",
                                  "elf_type_invalid", NULL);
  }
  if(lstat(path, &st) || !S_ISREG(st.st_mode)) {
    result = send_json_error_detail(conn, MHD_HTTP_NOT_FOUND,
                                    "ELF payload not found",
                                    "file_not_found", path);
    free(path);
    return result;
  }
  if(archive_helper_send_elf(path)) {
    int error = errno;
    result = send_json_error_detail(
      conn, error == ENOTSUP ? MHD_HTTP_NOT_IMPLEMENTED :
            error == ENOEXEC ? MHD_HTTP_BAD_REQUEST :
                               MHD_HTTP_INTERNAL_SERVER_ERROR,
      error == ENOTSUP ? "ELF launching is only available on PS5" :
      error == ENOEXEC ? "file is not a valid ELF payload" :
                         "could not send ELF payload to elfldr",
      error == ENOTSUP ? "elf_launch_unsupported" :
      error == ENOEXEC ? "elf_invalid" : "elf_launch_failed", path);
  } else {
    result = send_json_ok(conn);
  }
  free(path);
  return result;
}

static enum MHD_Result
api_extract(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char *destination = fs_path_value(
    body_form_value(body, body_size, "destination"));
  char *separate_text = body_form_value(body, body_size, "separate");
  char *overwrite_text = body_form_value(body, body_size, "overwrite");
  char *password = body_form_value(body, body_size, "password");
  char **paths = NULL;
  char **destinations = NULL;
  size_t count = 0;
  struct stat st;
  enum MHD_Result result;
  int destination_stat;
  int separate;
  int overwrite;

  if(!paths_raw || !destination ||
     (strcmp(separate_text ? separate_text : "", "0") &&
      strcmp(separate_text ? separate_text : "", "1")) ||
     (strcmp(overwrite_text ? overwrite_text : "0", "0") &&
      strcmp(overwrite_text ? overwrite_text : "", "1")) ||
     parse_paths(paths_raw, &paths, &count)) {
    result = send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
    goto done;
  }
  separate = !strcmp(separate_text, "1");
  overwrite = overwrite_text && !strcmp(overwrite_text, "1");
  if(wfm_path_virtual(destination)) {
    result = send_json_error(conn, MHD_HTTP_BAD_REQUEST,
                             "archive extraction requires local storage");
    goto done;
  }
  if(destination[0] != '/') {
    result = send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
    goto done;
  }
  destination_stat = lstat(destination, &st);
  if(!destination_stat && !S_ISDIR(st.st_mode)) {
    result = send_json_error_detail(
      conn, MHD_HTTP_CONFLICT, "destination is not a directory",
      "destination_must_be_directory", destination);
    goto done;
  }
  if(destination_stat && errno != ENOENT) {
    result = send_json_error(conn, MHD_HTTP_BAD_REQUEST, NULL);
    goto done;
  }
  if(!(destinations = calloc(count, sizeof(*destinations)))) {
    result = send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR,
                             "out of memory");
    goto done;
  }
  for(size_t i = 0; i < count; i++) {
    char target[PATH_MAX];

    if(wfm_path_virtual(paths[i])) {
      result = send_json_error(conn, MHD_HTTP_BAD_REQUEST,
                               "copy the archive to local storage first");
      goto done;
    }
    if(lstat(paths[i], &st) || !S_ISREG(st.st_mode)) {
      result = send_json_error_detail(
        conn, MHD_HTTP_NOT_FOUND, "archive file not found",
        "file_not_found", paths[i]);
      goto done;
    }
    if(!archive_path_supported(paths[i])) {
      result = send_json_error_detail(
        conn, MHD_HTTP_BAD_REQUEST, "unsupported archive type",
        "archive_type_unsupported", paths[i]);
      goto done;
    }
    if(archive_output_path(paths[i], destination, separate,
                           target, sizeof(target)) ||
       !(destinations[i] = strdup(target))) {
      result = send_json_error_detail(
        conn, errno == ENOMEM ? MHD_HTTP_INTERNAL_SERVER_ERROR :
                               MHD_HTTP_BAD_REQUEST,
        errno == ENOMEM ? "out of memory" : "target path is too long",
        errno == ENOMEM ? "out_of_memory" : "target_path_too_long",
        errno == ENOMEM ? NULL : destination);
      goto done;
    }
  }
  if(archive_helper_probe()) {
    result = send_json_error_detail(
      conn, MHD_HTTP_SERVICE_UNAVAILABLE,
      "WFM 7zip helper is not running",
      "archive_helper_not_running", NULL);
    goto done;
  }
  {
    file_task_t *task = calloc(1, sizeof(*task));

    if(!task || (password && password[0] &&
                 !(task->password = strdup(password)))) {
      free_task(task);
      result = send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR,
                               "out of memory");
      goto done;
    }
    task->op = TASK_EXTRACT;
    task->state = TASK_QUEUED;
    task->srcs = paths;
    task->src_count = count;
    task->extract_destinations = destinations;
    task->extract_overwrite = overwrite;
    snprintf(task->src, sizeof(task->src), "%s%s",
             paths[0], count > 1 ? " ..." : "");
    snprintf(task->dst, sizeof(task->dst), "%s", destination);
    paths = NULL;
    destinations = NULL;
    count = 0;
    result = submit_task(conn, task, form_flag(body, body_size, "queue"));
  }

done:
  if(password) memset(password, 0, strlen(password));
  free(paths_raw);
  free(destination);
  free(separate_text);
  free(overwrite_text);
  free(password);
  free_paths(paths, count);
  free_paths(destinations, count);
  return result;
}

static enum MHD_Result
api_chmod(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char *mode_text = body_form_value(body, body_size, "mode");
  char *recursive_text = body_form_value(body, body_size, "recursive");
  char **paths = NULL;
  size_t count = 0;
  unsigned int mode;
  enum MHD_Result ret;

  if(!paths_raw || parse_paths(paths_raw, &paths, &count)) {
    free(paths_raw); free(mode_text); free(recursive_text);
    free_paths(paths, count);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  if(parse_permission_mode(mode_text, &mode)) {
    free(paths_raw); free(mode_text); free(recursive_text);
    free_paths(paths, count);
    return send_json_error_detail(conn, MHD_HTTP_BAD_REQUEST,
                                  "invalid permission mode",
                                  "invalid_mode", NULL);
  }
  ret = create_task_response(conn, TASK_CHMOD, paths, count, NULL, 0, mode,
                             recursive_text && !strcmp(recursive_text, "1"),
                             form_flag(body, body_size, "queue"));
  free(paths_raw); free(mode_text); free(recursive_text);
  return ret;
}

#if !WFM_HOST
static file_task_t *
next_pkg_task_locked(void) {
  file_task_t *task;
  file_task_t *next = NULL;

  for(task = g_tasks; task; task = task->next) {
    if(task->op == TASK_PKG_INSTALL && task->state == TASK_QUEUED &&
       (!next || task->id < next->id)) next = task;
  }
  return next;
}

static void *
pkg_task_worker(void *arg) {
  (void)arg;

  while(1) {
    file_task_t *task;
    int result;

    pthread_mutex_lock(&g_tasks_lock);
    while(!(task = next_pkg_task_locked())) {
      pthread_cond_wait(&g_pkg_tasks_cond, &g_tasks_lock);
    }
    task->state = TASK_RUNNING;
    snprintf(task->current, sizeof(task->current), "%s", task->src);
    task->updated_at = time(NULL);
    pthread_mutex_unlock(&g_tasks_lock);

    result = pkg_installer_install(task->srcs[0]);
    if(result) {
      char error_code[16];
      snprintf(error_code, sizeof(error_code), "0x%08X", (unsigned int)result);
      task_set_error_code(task, "pkg_install_failed", error_code);
      task_update(task, TASK_FAILED, task->src, 0,
                  "package installation failed");
    } else {
      task_update(task, TASK_DONE, task->src, 0, NULL);
    }
  }
  return NULL;
}

static file_task_t *
active_pkg_task_locked(const char *path) {
  file_task_t *task;

  for(task = g_tasks; task; task = task->next) {
    if(task->op == TASK_PKG_INSTALL && task_is_active(task) &&
       !strcmp(task->srcs[0], path)) return task;
  }
  return NULL;
}
#endif

static int
enqueue_pkg_tasks(char **paths, size_t count, unsigned long *ids) {
#if WFM_HOST
  (void)paths; (void)count; (void)ids;
  return PKG_INSTALL_UNSUPPORTED;
#else
  file_task_t **pending = calloc(count, sizeof(*pending));
  int result = 0;

  if(!pending) return -1;
  for(size_t i = 0; i < count; i++) {
    file_task_t *task = calloc(1, sizeof(*task));
    if(!task || !(task->srcs = calloc(1, sizeof(*task->srcs))) ||
       !(task->srcs[0] = strdup(paths[i]))) {
      free_task(task);
      result = -1;
      goto done;
    }
    task->op = TASK_PKG_INSTALL;
    task->state = TASK_QUEUED;
    task->src_count = 1;
    snprintf(task->src, sizeof(task->src), "%s", paths[i]);
    task->created_at = time(NULL);
    task->updated_at = task->created_at;
    pending[i] = task;
  }

  pthread_mutex_lock(&g_tasks_lock);
  if(!g_pkg_worker_started) {
    result = pthread_create(&g_pkg_worker_thread, NULL, pkg_task_worker, NULL);
    if(!result) {
      pthread_detach(g_pkg_worker_thread);
      g_pkg_worker_started = 1;
    }
  }
  if(!result) {
    for(size_t i = 0; i < count; i++) {
      file_task_t *existing = active_pkg_task_locked(paths[i]);
      if(existing) {
        ids[i] = existing->id;
        free_task(pending[i]);
      } else {
        pending[i]->id = g_next_task_id++;
        ids[i] = pending[i]->id;
        pending[i]->next = g_tasks;
        g_tasks = pending[i];
      }
      pending[i] = NULL;
    }
    pthread_cond_signal(&g_pkg_tasks_cond);
  }
  pthread_mutex_unlock(&g_tasks_lock);

done:
  for(size_t i = 0; i < count; i++) free_task(pending[i]);
  free(pending);
  return result;
#endif
}

static enum MHD_Result
api_install_pkg(struct MHD_Connection *conn, const char *body,
                size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char **paths = NULL;
  unsigned long *ids = NULL;
  size_t count = 0;
  strbuf_t json = {0};
  int result;

  if(!paths_raw || parse_paths(paths_raw, &paths, &count) ||
     !(ids = calloc(count, sizeof(*ids)))) {
    free(paths_raw); free_paths(paths, count); free(ids);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  for(size_t i = 0; i < count; i++) {
    const char *extension = strrchr(paths[i], '.');
    struct stat st;

    if(!extension || strcasecmp(extension, ".pkg")) {
      enum MHD_Result ret = send_json_error_detail(
        conn, MHD_HTTP_BAD_REQUEST, "file is not a PKG package",
        "pkg_type_invalid", paths[i]);
      free(paths_raw); free_paths(paths, count); free(ids);
      return ret;
    }
    if(stat(paths[i], &st) || !S_ISREG(st.st_mode)) {
      free(paths_raw); free_paths(paths, count); free(ids);
      return send_json_error(conn, MHD_HTTP_NOT_FOUND, "file not found");
    }
  }

  result = enqueue_pkg_tasks(paths, count, ids);
  free(paths_raw); free_paths(paths, count);
  if(result == PKG_INSTALL_UNSUPPORTED) {
    free(ids);
    return send_json_error_detail(conn, MHD_HTTP_NOT_IMPLEMENTED,
                                  "package installation is only available on PS5",
                                  "pkg_install_unsupported", NULL);
  }
  if(result) {
    free(ids);
    return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR,
                           "could not queue package installation");
  }

  /* Keep the action from completing instantly after an accidental press. */
  usleep(600000);
  strbuf_append(&json, "{\"ok\":true,\"task_ids\":[");
  for(size_t i = 0; i < count; i++) {
    if(i) strbuf_append(&json, ",");
    strbuf_printf(&json, "%lu", ids[i]);
  }
  strbuf_append(&json, "]}");
  free(ids);
  return send_buffer(conn, MHD_HTTP_OK, json.data, "application/json");
}

static enum MHD_Result
api_checksum(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char *algo = body_form_value(body, body_size, "algo");
  char **paths = NULL;
  size_t count = 0;
  file_task_t *task;
  int hash_algo;

  hash_algo = algo && !strcmp(algo, "md5") ? HASH_ALGO_MD5 :
              algo && !strcmp(algo, "sha256") ? HASH_ALGO_SHA256 : -1;
  free(algo);
  if(!paths_raw || hash_algo < 0 || parse_paths(paths_raw, &paths, &count) || !count) {
    free(paths_raw);
    free_paths(paths, count);
    return send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
  }
  free(paths_raw);
  for(size_t i = 0; i < count; i++) {
    struct stat st;
    if(lstat(paths[i], &st)) {
      enum MHD_Result ret = send_json_error_detail(conn, MHD_HTTP_NOT_FOUND,
                                                   "file not found", "file_not_found",
                                                   paths[i]);
      free_paths(paths, count);
      return ret;
    }
  }
  if(!(task = calloc(1, sizeof(*task)))) {
    free_paths(paths, count);
    return send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
  }
  task->op = TASK_HASH;
  task->hash_algo = hash_algo;
  task->srcs = paths;
  task->src_count = count;
  snprintf(task->src, sizeof(task->src), "%s%s", paths[0], count > 1 ? " ..." : "");
  return submit_task(conn, task, form_flag(body, body_size, "queue"));
}

static enum MHD_Result
api_compress(struct MHD_Connection *conn, const char *body, size_t body_size) {
  char *paths_raw = body_form_value(body, body_size, "paths");
  char *dst = fs_path_value(body_form_value(body, body_size, "dst"));
  char *name = body_form_value(body, body_size, "name");
  char *format = body_form_value(body, body_size, "format");
  char **paths = NULL;
  size_t count = 0;
  char target[PATH_MAX];
  file_task_t *task = NULL;
  enum MHD_Result ret;
  struct stat st;
  int pack_format;

  if(name) trim_whitespace(name);
  pack_format = format && !strcmp(format, "zip") ? PACK_FORMAT_ZIP :
                format && !strcmp(format, "tar") ? PACK_FORMAT_TAR : -1;
  if(!paths_raw || !dst || !name || !name[0] || pack_format < 0 ||
     strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..") ||
     parse_paths(paths_raw, &paths, &count) || !count ||
     path_join(target, sizeof(target), dst, name)) {
    ret = send_json_error(conn, MHD_HTTP_BAD_REQUEST, "invalid path");
    goto done;
  }
  if(stat(dst, &st) || !S_ISDIR(st.st_mode)) {
    ret = send_json_error_detail(conn, MHD_HTTP_CONFLICT, "destination is not a directory",
                                 "destination_must_be_directory", dst);
    goto done;
  }
  if(!lstat(target, &st)) {
    ret = send_json_error_detail(conn, MHD_HTTP_CONFLICT, "destination exists",
                                 "destination_exists", target);
    goto done;
  }
  for(size_t i = 0; i < count; i++) {
    size_t length = strlen(paths[i]);
    if(lstat(paths[i], &st)) {
      ret = send_json_error_detail(conn, MHD_HTTP_NOT_FOUND, "file not found",
                                   "file_not_found", paths[i]);
      goto done;
    }
    /* The archive must not be written inside a folder it is packing. */
    if(S_ISDIR(st.st_mode) && !strncmp(paths[i], target, length) &&
       (target[length] == '/' || (length && paths[i][length - 1] == '/'))) {
      ret = send_json_error(conn, MHD_HTTP_CONFLICT, "destination is inside source directory");
      goto done;
    }
  }
  if(!(task = calloc(1, sizeof(*task)))) {
    ret = send_json_error(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "out of memory");
    goto done;
  }
  task->op = TASK_COMPRESS;
  task->pack_format = pack_format;
  task->srcs = paths;
  task->src_count = count;
  snprintf(task->src, sizeof(task->src), "%s%s", paths[0], count > 1 ? " ..." : "");
  snprintf(task->dst, sizeof(task->dst), "%s", target);
  paths = NULL;
  count = 0;
  ret = submit_task(conn, task, form_flag(body, body_size, "queue"));
done:
  free(paths_raw);
  free(dst);
  free(name);
  free(format);
  free_paths(paths, count);
  return ret;
}

enum MHD_Result
filemgr_api_request(struct MHD_Connection *conn, const char *url,
                    const char *method, const char *body, size_t body_size) {
  if(!strcmp(url, "/api/list")) return api_list(conn);
  if(!strcmp(url, "/api/tasks")) return api_tasks(conn);
  if(!strcmp(url, "/api/search")) return api_search(conn);
  if(!strcmp(url, "/api/clipboard")) return api_clipboard(conn, method, body, body_size);
  if(!strcmp(url, "/api/task-result")) return api_task_result(conn);
  if(!strncmp(url, "/api/queue/", strlen("/api/queue/"))) return api_queue(conn, url, method);
  if(!strcmp(url, "/api/size") || !strcmp(url, "/api/checksum") ||
     !strcmp(url, "/api/compress")) {
    if(strcmp(method, MHD_HTTP_METHOD_POST)) {
      return send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method");
    }
    if(!strcmp(url, "/api/size")) return api_size(conn, body, body_size);
    if(!strcmp(url, "/api/checksum")) return api_checksum(conn, body, body_size);
    return api_compress(conn, body, body_size);
  }
  if(!strcmp(url, "/api/space")) return api_space(conn);
  if(!strcmp(url, "/api/smb/shares")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_smb_shares(conn, body, body_size);
  }
  if(!strcmp(url, "/api/storage/add") || !strcmp(url,"/api/storage/connect") || !strcmp(url, "/api/smb/add") || !strcmp(url, "/api/smb/connect")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_smb_add(conn, body, body_size, !strcmp(url, "/api/smb/connect") || !strcmp(url,"/api/storage/connect"));
  }
  if(!strcmp(url, "/api/storage/remove") || !strcmp(url, "/api/smb/remove")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_smb_remove(conn, body, body_size);
  }
  if(!strcmp(url, "/api/cancel")) return api_cancel(conn);
  if(!strcmp(url, "/api/exit")) return api_exit(conn);
  if(!strcmp(url, "/api/browser/layout")) return api_browser_layout(conn, method, body, body_size);
  if(!strcmp(url, "/api/copy")) return api_copy(conn, body, body_size);
  if(!strcmp(url, "/api/move")) return api_move(conn, body, body_size);
  if(!strcmp(url, "/api/delete")) return api_delete(conn, body, body_size);
  if(!strcmp(url, "/api/download/prepare")) return api_download_prepare(conn, body, body_size);
  if(!strcmp(url, "/api/download")) {
    return strcmp(method, MHD_HTTP_METHOD_GET) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_download(conn);
  }
  if(!strcmp(url, "/api/upload/prepare")) return api_upload_prepare(conn, body, body_size);
  if(!strcmp(url, "/api/upload/finish")) return api_upload_finish(conn);
  if(!strcmp(url, "/api/rename")) return api_rename(conn);
  if(!strcmp(url, "/api/mkdir")) return api_mkdir(conn);
  if(!strcmp(url, "/api/launch-elf")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_launch_elf(conn, body, body_size);
  }
  if(!strcmp(url, "/api/chmod")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_chmod(conn, body, body_size);
  }
  if(!strcmp(url, "/api/extract")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_extract(conn, body, body_size);
  }
  if(!strcmp(url, "/api/pkg-info")) {
    return strcmp(method, MHD_HTTP_METHOD_GET) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_pkg_info(conn);
  }
  if(!strcmp(url, "/api/pkg-icon")) {
    return strcmp(method, MHD_HTTP_METHOD_GET) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_pkg_icon(conn);
  }
  if(!strcmp(url, "/api/install-pkg")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_install_pkg(conn, body, body_size);
  }
  if(!strcmp(url, "/api/text")) {
    return strcmp(method, MHD_HTTP_METHOD_GET) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_text(conn);
  }
  if(!strcmp(url, "/api/text/create")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_text_create(conn);
  }
  if(!strcmp(url, "/api/text/save")) {
    return strcmp(method, MHD_HTTP_METHOD_POST) ?
      send_json_error(conn, MHD_HTTP_METHOD_NOT_ALLOWED, "invalid method") :
      api_text_save(conn, body, body_size);
  }
  return send_json_error(conn, MHD_HTTP_NOT_FOUND, "unknown api");
}
