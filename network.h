#include <dirent.h>

/* Linux GIO provider. Only the polling thread touches ZX values. */
typedef enum { NETWORK_INVALID, NETWORK_FOLDER, NETWORK_SERVER } NetworkKind;

static NetworkKind network_kind(const char *text) {
  if (!text || strlen(text) > 8192 || !g_utf8_validate(text, -1, NULL)) {
    return NETWORK_INVALID;
  }
  if (!strcmp(text, "network:///") || !strcmp(text, "smb:///") ||
      !strcmp(text, "dns-sd:///")) {
    return NETWORK_FOLDER;
  }
  g_autoptr(GUri) uri = g_uri_parse(text, G_URI_FLAGS_HAS_PASSWORD, NULL);
  if (!uri || g_uri_get_password(uri) || g_uri_get_query(uri) ||
      g_uri_get_fragment(uri)) {
    return NETWORK_INVALID;
  }
  const char *scheme = g_uri_get_scheme(uri);
  const char *host = g_uri_get_host(uri);
  const char *path = g_uri_get_path(uri);
  gboolean root = !*path || !strcmp(path, "/");
  if (!host || !*host) {
    return NETWORK_INVALID;
  }
  if (root && (!strcmp(scheme, "smb") || !strcmp(scheme, "dns-sd")) &&
      !g_uri_get_userinfo(uri) && (!strcmp(scheme, "smb") || g_uri_get_port(uri) < 0)) {
    return NETWORK_FOLDER;
  }
  if (!strcmp(scheme, "sftp") || !strcmp(scheme, "smb") || !strcmp(scheme, "ftp") ||
      !strcmp(scheme, "ftps") || !strcmp(scheme, "dav") || !strcmp(scheme, "davs") ||
      !strcmp(scheme, "afp") || !strcmp(scheme, "nfs") || !strcmp(scheme, "dav+sd") ||
      !strcmp(scheme, "davs+sd")) {
    return NETWORK_SERVER;
  }
  return NETWORK_INVALID;
}

static GFile *network_location(ZxRuntime *r, ZxValue location) {
  char *text = checked_text(r, location, 8192);
  NetworkKind kind = network_kind(text);
  /* Direct connections also accept an SMB server without a share. */
  GFile *file = kind == NETWORK_SERVER ||
                        (kind == NETWORK_FOLDER &&
                         !g_ascii_strncasecmp(text, "smb://", 6) && text[6] != '/')
                    ? g_file_new_for_uri(text)
                    : NULL;
  free(text);
  return file;
}

static void add_location(GPtrArray *items, const char *name, const char *uri) {
  NetworkKind kind = network_kind(uri);
  if (!kind || !name || !*name || strlen(name) > 8192 ||
      !g_utf8_validate(name, -1, NULL) || !strcmp(uri, "network:///")) {
    return;
  }
  for (guint i = 0; i < items->len; i++) {
    GFileInfo *item = items->pdata[i];
    if (!strcmp(g_file_info_get_attribute_string(item,
                                                 G_FILE_ATTRIBUTE_STANDARD_TARGET_URI),
                uri)) {
      return;
    }
  }
  GFileInfo *item = g_file_info_new();
  g_file_info_set_display_name(item, name);
  g_file_info_set_attribute_string(item, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI, uri);
  g_ptr_array_add(items, item);
}

static void browse_mounted(GObject *source, GAsyncResult *result, gpointer data) {
  (void)source;
  GAsyncResult **out = data;
  *out = g_object_ref(result);
}

/* SMB browsing is not automounted. Dispatch its asynchronous mount on the
 * worker's private context, with no prompts or calls into the UI runtime. */
static gboolean mount_browser(GFile *file, GCancellable *cancel, GError **error) {
  g_autoptr(GMainContext) context = g_main_context_new();
  g_autoptr(GAsyncResult) result = NULL;
  g_main_context_push_thread_default(context);
  g_file_mount_enclosing_volume(file, G_MOUNT_MOUNT_NONE, NULL, cancel, browse_mounted,
                                &result);
  while (!result) {
    g_main_context_iteration(context, TRUE);
  }
  g_main_context_pop_thread_default(context);
  if (g_file_mount_enclosing_volume_finish(file, result, error)) {
    return TRUE;
  }
  if (g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED)) {
    g_clear_error(error);
    return TRUE;
  }
  return FALSE;
}

/* Only the poller owns the history queue. Jobs hold their own references so
 * cancelling a worker never frees a version it is still reading. */
typedef struct {
  char *token, *uri, *local, *revision, *digest;
  GBytes *bytes;
  GPtrArray *steps;
  gsize cost;
  int mode;
  struct timespec modified;
} SavedVersion;

static void clear_version(gpointer data) {
  SavedVersion *v = data;
  g_free(v->token);
  g_free(v->uri);
  g_free(v->local);
  g_free(v->revision);
  g_free(v->digest);
  g_clear_pointer(&v->bytes, g_bytes_unref);
  g_clear_pointer(&v->steps, g_ptr_array_unref);
}

static void release_version(gpointer data) {
  g_atomic_rc_box_release_full(data, clear_version);
}
G_DEFINE_AUTOPTR_CLEANUP_FUNC(SavedVersion, release_version)

typedef struct {
  char *uri;
  DesktopCommand op;
  SavedVersion *restore, *displaced;
  GPtrArray *journal;
  GHashTable *written, *move_folders;
  guint applied;
  gboolean history_incomplete;
  gsize saved_bytes;
  guint saved_count;
  char *name;
  char *local;
  char *target_name;
  char *expected;
  guint32 mode, file_mode;
  gboolean recursive;
  char *digest;
  GFile *output, *relative_to;
  GPtrArray *changes, *manifest;
  gboolean checked_mode, can_chmod, space;
  guint64 space_size, space_free;
  gboolean paused;
  gboolean interactive;
  guint question;
  char *collision;
  gboolean allow_replace;
  char *answer;
  GHashTable *decisions;
  guint skipped;
  guint retained;
  guint64 transferred;
  gboolean conflict, mergeable, merge, replaceable, replace;
  struct stat previous;
  char *excerpt;
  GdkPixbuf *preview;
  int width, height;
  gboolean verify;
  gboolean direct;
  guint page_size;
  GFileEnumerator *cursor;
  int fd, history_parent;
} NetworkJob;

/* The worker owns the streams. Pollers read only the count, without holding
 * a lock over any I/O. A recursive transfer shares its top-level counter. */
static GMutex network_progress;
static GCond transfer_ready;

static void pause_transfer(NetworkJob *job, gboolean paused) {
  g_mutex_lock(&network_progress);
  job->paused = paused;
  if (!paused) {
    g_cond_broadcast(&transfer_ready);
  }
  g_mutex_unlock(&network_progress);
}

static gboolean transfer_ready_for_io(NetworkJob *job, GCancellable *cancel,
                                      GError **error) {
  g_mutex_lock(&network_progress);
  while (job->paused && !g_cancellable_is_cancelled(cancel)) {
    g_cond_wait(&transfer_ready, &network_progress);
  }
  g_mutex_unlock(&network_progress);
  return !g_cancellable_set_error_if_cancelled(cancel, error);
}

static void record_bytes(NetworkJob *job, gsize count) {
  g_mutex_lock(&network_progress);
  job->transferred += count;
  g_mutex_unlock(&network_progress);
}

static guint64 transferred_bytes(NetworkJob *job) {
  g_mutex_lock(&network_progress);
  guint64 bytes = job->transferred;
  g_mutex_unlock(&network_progress);
  return bytes;
}

static void free_network_job(gpointer data) {
  NetworkJob *job = data;
  if (job->fd >= 0) {
    close(job->fd);
  }
  if (job->history_parent >= 0) {
    close(job->history_parent);
  }
  g_clear_object(&job->output);
  g_clear_pointer(&job->restore, release_version);
  g_clear_pointer(&job->displaced, release_version);
  g_clear_pointer(&job->written, g_hash_table_unref);
  g_clear_pointer(&job->move_folders, g_hash_table_unref);
  g_clear_pointer(&job->journal, g_ptr_array_unref);
  g_clear_pointer(&job->changes, g_ptr_array_unref);
  g_clear_pointer(&job->manifest, g_ptr_array_unref);
  g_free(job->digest);
  g_clear_object(&job->cursor);
  g_clear_object(&job->preview);
  g_free(job->collision);
  g_free(job->answer);
  g_clear_pointer(&job->decisions, g_hash_table_unref);
  g_free(job->excerpt);
  g_free(job->local);
  g_free(job->target_name);
  g_free(job->expected);
  g_free(job->name);
  free(job->uri);
  g_free(job);
}

static void move_source_removed(NetworkJob *job, GFile *source, GFile *target,
                                GFileInfo *info);
static gboolean move_written_pair(NetworkJob *job, GFile *source, GFile *target,
                                  GFileType type, GCancellable *cancel, GError **error);
#include "move.h"

#define REVISION_INFO MOVE_INFO ",unix::mode,unix::uid,unix::gid"

// Bind a listing to its exact address and the identity fields the backend
// exposes. NUL-terminated key/value pairs distinguish absent and empty values.
static char *server_revision(const char *uri, GFileInfo *info) {
  static const char *const keys[] = {"standard::type",
                                     "standard::is-symlink",
                                     "standard::symlink-target",
                                     "standard::size",
                                     "etag::value",
                                     "id::file",
                                     "time::modified",
                                     "time::modified-usec",
                                     "unix::mode",
                                     "unix::uid",
                                     "unix::gid"};
  g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
  g_checksum_update(sum, (const guchar *)uri, strlen(uri) + 1);
  for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
    g_autofree char *value = g_file_info_get_attribute_as_string(info, keys[i]);
    if (value) {
      g_checksum_update(sum, (const guchar *)keys[i], strlen(keys[i]) + 1);
      g_checksum_update(sum, (const guchar *)value, strlen(value) + 1);
    }
  }
  return g_strdup(g_checksum_get_string(sum));
}

static gboolean selected_revision(NetworkJob *job, GFileInfo *info, GError **error) {
  if (!job->expected) {
    return TRUE;
  }
  g_autofree char *actual = server_revision(job->uri, info);
  if (strcmp(job->expected, actual)) {
    g_set_error_literal(
        error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
        "The server item changed. Refresh the folder and select it again.");
    return FALSE;
  }
  return TRUE;
}

static GFileInfo *transfer_info(NetworkJob *job, GFile *file, unsigned depth,
                                GCancellable *cancel, GError **error) {
  gboolean check = !depth && (job->expected || job->op == DESKTOP_DOWNLOAD);
  GFileInfo *info = g_file_query_info(
      file,
      (check || job->merge) ? REVISION_INFO
                            : "standard::type,standard::size,standard::is-symlink,"
                              "standard::symlink-target",
      G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (info && check && !job->expected) {
    job->expected = server_revision(job->uri, info);
  }
  if (info && check && !selected_revision(job, info, error)) {
    g_clear_object(&info);
  }
  return info;
}

static gboolean recheck_source(NetworkJob *job, GFile *file, GCancellable *cancel,
                               GError **error) {
  if (!job->expected) {
    return TRUE;
  }
  g_autoptr(GFileInfo) info = transfer_info(job, file, 0, cancel, error);
  return info != NULL;
}

/* Only the worker uses decisions. A blank name retains the source on a move.
 * Keys are original server children (destination for uploads and remote copies,
 * source for downloads), so verification can revisit the same decision. */
static void remember_child(NetworkJob *job, GFile *key, const char *name) {
  if (!job->decisions) {
    job->decisions = g_hash_table_new_full(g_file_hash, (GEqualFunc)g_file_equal,
                                           g_object_unref, g_free);
  }
  g_hash_table_replace(job->decisions, g_object_ref(key), g_strdup(name));
  if (!*name) {
    job->skipped++;
  }
}

/* NULL aborts, an empty string skips, '/' means replace, any other answer
 * is a validated single new basename. Never wait with the UI thread locked. */
static char *ask_child(NetworkJob *job, GFile *key, gboolean replaceable,
                       GCancellable *cancel, GError **error) {
  static guint sequence;
  g_autofree char *uri = g_file_get_uri(key);
  if (!uri || strlen(uri) > 8192) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FILENAME_TOO_LONG,
                        "Server path is too long");
    return NULL;
  }
  g_mutex_lock(&network_progress);
  if (++sequence == 0) {
    sequence++;
  }
  job->question = sequence;
  job->collision = g_steal_pointer(&uri);
  job->allow_replace = replaceable;
  while (!job->answer && !g_cancellable_is_cancelled(cancel)) {
    g_cond_wait(&transfer_ready, &network_progress);
  }
  g_clear_pointer(&job->collision, g_free);
  char *answer = g_steal_pointer(&job->answer);
  g_mutex_unlock(&network_progress);
  if (!transfer_ready_for_io(job, cancel, error)) {
    g_free(answer);
    return NULL;
  }
  return answer;
}

static gboolean answer_child(NetworkJob *job, double id, const char *answer) {
  g_mutex_lock(&network_progress);
  gboolean valid = job->collision && !job->answer && job->question == id &&
                   (strcmp(answer, "/") || job->allow_replace);
  if (valid) {
    job->answer = g_strdup(answer);
    g_cond_broadcast(&transfer_ready);
  }
  g_mutex_unlock(&network_progress);
  return valid;
}

/* Keep the receiving directory open while the remote read is pending. Always
 * stage replacements and require explicit consent before publishing them. */
static gboolean mounted_link(GFileInfo *info);
static gboolean supports_permissions(GFile *file, GCancellable *cancel);
#include "network-history.h"
#include "download-history.h"
#include "replacement-history.h"
#include "move-history.h"

static void download_item(NetworkJob *job, GFile *file, int folder, unsigned depth,
                          const char *target_name, GCancellable *cancel,
                          GError **error) {
  if (!transfer_ready_for_io(job, cancel, error)) {
    return;
  }
  g_autofree char *name =
      target_name ? g_strdup(target_name) : g_file_get_basename(file);
  if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") ||
      !strcmp(name, "..")) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                        "Invalid remote filename");
    return;
  }
  g_autoptr(GFileInfo) info = transfer_info(job, file, depth, cancel, error);
  if (!info) {
    return;
  }
  GFileType type =
      g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_STANDARD_TYPE);
  if (g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) ||
      (type != G_FILE_TYPE_REGULAR && type != G_FILE_TYPE_DIRECTORY)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Cannot download links or special files");
    return;
  }
  gboolean overwrite = !depth && job->replace && job->replaceable;
  struct stat previous = job->previous;
  if (depth && job->interactive && !job->manifest) {
    struct stat st;
    if (!fstatat(folder, name, &st, AT_SYMLINK_NOFOLLOW)) {
      if (!(type == G_FILE_TYPE_DIRECTORY && S_ISDIR(st.st_mode))) {
        gboolean regular = type == G_FILE_TYPE_REGULAR && S_ISREG(st.st_mode);
        for (;;) {
          g_autofree char *choice = ask_child(job, file, regular, cancel, error);
          if (!choice) {
            return;
          }
          if (!*choice) {
            remember_child(job, file, choice);
            return;
          }
          if (!strcmp(choice, "/")) {
            previous = st;
            overwrite = TRUE;
            break;
          }
          struct stat other;
          if (!fstatat(folder, choice, &other, AT_SYMLINK_NOFOLLOW)) {
            continue;
          }
          if (errno != ENOENT) {
            int issue = errno;
            g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                                g_strerror(issue));
            return;
          }
          remember_child(job, file, choice);
          g_free(name);
          name = g_steal_pointer(&choice);
          break;
        }
      }
    } else if (errno != ENOENT) {
      int issue = errno;
      g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                          g_strerror(issue));
      return;
    }
  }
  if (type == G_FILE_TYPE_DIRECTORY) {
    if (depth >= 128) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TOO_MANY_LINKS,
                          "Folder nesting limit reached");
      return;
    }
    g_autoptr(GFileEnumerator) children =
        g_file_enumerate_children(file, "standard::name,standard::size",
                                  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!children) {
      return;
    }
    gboolean created = !mkdirat(folder, name, 0700);
    if (!created && !(job->merge && errno == EEXIST && !job->manifest)) {
      int issue = errno;
      g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                          g_strerror(issue));
      return;
    }
    if (job->journal) {
      g_autoptr(GFile) folder_file = g_file_new_build_filename(job->local, name, NULL);
      remember_move_folder(job, file, folder_file);
      if (created) {
        move_destination(job, folder_file, NULL, NULL, NULL, FALSE);
      }
    }
    gboolean addition = created && start_addition(job);
    int target = openat(folder, name, O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (target < 0) {
      int issue = errno;
      g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                          g_strerror(issue));
      return;
    }
    while (!*error && !g_cancellable_set_error_if_cancelled(cancel, error)) {
      GFile *child = NULL;
      if (!g_file_enumerator_iterate(children, NULL, &child, cancel, error) || !child) {
        break;
      }
      g_autoptr(GFile) parent = g_file_get_parent(child);
      if (!parent || !g_file_equal(parent, file)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "Invalid server child location");
        break;
      }
      char *parent_path = job->local;
      g_autofree char *child_path = (job->merge || job->journal) && parent_path
                                        ? g_build_filename(parent_path, name, NULL)
                                        : NULL;
      if (child_path) {
        job->local = child_path;
      }
      download_item(job, child, target, depth + 1, NULL, cancel, error);
      job->local = parent_path;
    }
    struct stat opened;
    if (!*error && job->manifest) {
      record_download(job, folder, name, fstat(target, &opened) ? NULL : &opened, "");
    }
    close(target);
    if (addition && !*error) {
      download_receipt(job, name, file, info);
    }
    if (*error && !depth) {
      g_prefix_error(error, "Incomplete download of %s: ", name);
    }
    return;
  }
  g_autoptr(GFileInputStream) in = g_file_read(file, cancel, error);
  if (!in) {
    return;
  }
  g_autofree char *uuid = g_uuid_string_random();
  gboolean direct = job->direct && !overwrite;
  g_autofree char *stage =
      direct ? g_strdup(name) : g_strconcat(".zx-download-", uuid, NULL);
  int fd = openat(folder, stage, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(errno),
                        g_strerror(errno));
    return;
  }
  int issue = 0;
  gboolean addition = !overwrite && start_addition(job);
  g_autoptr(GChecksum) sum =
      job->manifest || job->journal || (overwrite && job->op == DESKTOP_DOWNLOAD)
          ? g_checksum_new(G_CHECKSUM_SHA256)
          : NULL;
  g_autofree char *buffer = g_malloc(65536);
  while (!issue && transfer_ready_for_io(job, cancel, error)) {
    gssize count =
        g_input_stream_read(G_INPUT_STREAM(in), buffer, 65536, cancel, error);
    if (count <= 0) {
      break;
    }
    if (sum) {
      g_checksum_update(sum, (const guchar *)buffer, count);
    }
    for (gssize at = 0; at < count;) {
      ssize_t n = write(fd, buffer + at, count - at);
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (n <= 0) {
        issue = n < 0 ? errno : EIO;
        break;
      }
      record_bytes(job, n);
      at += n;
    }
  }
  struct stat opened, current;
  gboolean ours = !fstat(fd, &opened) &&
                  !fstatat(folder, stage, &current, AT_SYMLINK_NOFOLLOW) &&
                  opened.st_dev == current.st_dev && opened.st_ino == current.st_ino;
  if (close(fd) && !issue) {
    issue = errno;
  }
  if (!ours) {
    issue = ESTALE;
  }
  if (!issue && !*error && !g_cancellable_set_error_if_cancelled(cancel, error) &&
      overwrite) {
    g_autoptr(SavedVersion) old =
        (job->op == DESKTOP_DOWNLOAD || job->journal) && job->local &&
                version_fits(job, opened.st_size)
            ? local_version(job, folder, name, &previous, cancel)
            : NULL;
    issue = replace_local(job, folder, name, stage, &previous, &opened, old,
                          sum ? g_checksum_get_string(sum) : NULL, cancel);
    if (!issue) {
      ours = FALSE;
    }
  } else if (!issue && !*error && direct) {
    ours = FALSE;
  } else if (!issue && !*error && linkat(folder, stage, folder, name, 0)) {
    issue = errno;
  }
  if (ours) {
    unlinkat(folder, stage, 0);
  }
  if (!issue && !*error && sum) {
    if (job->journal) {
      g_autoptr(GFile) output = g_file_new_build_filename(job->local, name, NULL);
      move_destination(job, output, file, g_checksum_get_string(sum), NULL, overwrite);
    }
    record_download(job, folder, name, &opened, g_checksum_get_string(sum));
    if (addition) {
      download_receipt(job, name, file, info);
    }
  }
  if (issue && !*error) {
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                        g_strerror(issue));
  }
}

static gboolean remote_available(GFile *target, GCancellable *cancel, GError **error) {
  g_autoptr(GFileInfo) info =
      g_file_query_info(target, "standard::type,standard::size",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (info) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                        "Destination already exists");
  } else if (g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
    g_clear_error(error);
    return TRUE;
  }
  return FALSE;
}

static gboolean server_type(GFile *file, GCancellable *cancel, GFileType type) {
  g_autoptr(GFileInfo) info =
      g_file_query_info(file, "standard::type,standard::size,standard::is-symlink",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, NULL);
  return info && g_file_info_get_file_type(info) == type &&
         !g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK);
}

static gboolean server_folder(GFile *file, GCancellable *cancel) {
  return server_type(file, cancel, G_FILE_TYPE_DIRECTORY);
}

static gboolean regular_file(GFile *file, GCancellable *cancel) {
  return server_type(file, cancel, G_FILE_TYPE_REGULAR);
}

static gboolean mounted_link(GFileInfo *info) {
  return g_file_info_get_file_type(info) == G_FILE_TYPE_SYMBOLIC_LINK ||
         g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK);
}

/* NULL without an error means the user skipped the item. */
static GFile *remote_child(NetworkJob *job, GFile *target, gboolean directory,
                           GFileInfo **replacement, GCancellable *cancel,
                           GError **error) {
  g_autoptr(GFileInfo) existing = g_file_query_info(
      target, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!existing) {
    if (!g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
      return NULL;
    }
    g_clear_error(error);
    return g_object_ref(target);
  }
  gboolean link = mounted_link(existing);
  GFileType type = g_file_info_get_file_type(existing);
  if (directory && !link && type == G_FILE_TYPE_DIRECTORY) {
    return g_object_ref(target);
  }
  gboolean regular = !directory && !link && type == G_FILE_TYPE_REGULAR;
  for (;;) {
    g_autofree char *choice = ask_child(job, target, regular, cancel, error);
    if (!choice) {
      return NULL;
    }
    if (!*choice) {
      remember_child(job, target, choice);
      return NULL;
    }
    if (!strcmp(choice, "/")) {
      *replacement = g_steal_pointer(&existing);
      return g_object_ref(target);
    }
    g_autoptr(GFile) parent = g_file_get_parent(target);
    g_autoptr(GFile) other = g_file_get_child(parent, choice);
    if (remote_available(other, cancel, error)) {
      remember_child(job, target, choice);
      return g_steal_pointer(&other);
    }
    if (!g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_EXISTS)) {
      return NULL;
    }
    g_clear_error(error);
  }
}

static gboolean publish_file(NetworkJob *job, GFile *stage, GFile *target,
                             unsigned depth, GFileInfo *replacement,
                             GCancellable *cancel, GError **error) {
  GFileCopyFlags flags =
      G_FILE_COPY_NO_FALLBACK_FOR_MOVE | G_FILE_COPY_NOFOLLOW_SYMLINKS;
  if (replacement && !same_server_entry(target, replacement, cancel, error)) {
    return FALSE;
  }
  if (replacement || (job->replace && job->replaceable && !depth)) {
    if (!regular_file(target, cancel)) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                          "Destination changed before replacement");
      return FALSE;
    }
    flags |= G_FILE_COPY_OVERWRITE;
  }
  return server_move(stage, target, flags, cancel, error);
}

/* Direct transfers exclusively create the final name. Replacements must still
 * be staged until the previous file has been rechecked. */
static GFile *transfer_output(NetworkJob *job, GFile *folder, GFile *target,
                              unsigned depth, GFileInfo *replacement,
                              const char *prefix) {
  if (job->direct && !replacement && !(job->replace && !depth)) {
    return g_object_ref(target);
  }
  g_autofree char *uuid = g_uuid_string_random();
  g_autofree char *name = g_strconcat(prefix, uuid, NULL);
  return g_file_get_child(folder, name);
}

static void finish_output(NetworkJob *job, GFileOutputStream *out, GFile *stage,
                          GFile *target, unsigned depth, GFileInfo *replacement,
                          GChecksum *sum, GCancellable *cancel, GError **error) {
  gboolean closed =
      g_output_stream_close(G_OUTPUT_STREAM(out), cancel, *error ? NULL : error);
  if (stage != target) {
    g_autoptr(SavedVersion) old = NULL;
    if (!*error && replacement &&
        (job->op == DESKTOP_UPLOAD || job->op == DESKTOP_REMOTE_COPY || job->journal)) {
      old = server_version(job, target, replacement, cancel);
    }
    if (*error ||
        !publish_file(job, stage, target, depth, replacement, cancel, error)) {
      g_file_delete(stage, NULL, NULL);
    } else if (old) {
      remember_server_version(job, target, old, g_checksum_get_string(sum), cancel);
    }
    return;
  }
  if (!*error) {
    return;
  }
  /* Never remove a replacement that arrived during a failed direct write. */
  g_autofree char *etag = closed ? g_file_output_stream_get_etag(out) : NULL;
  g_autoptr(GFileInfo) current = move_info(target, NULL, NULL);
  if (etag && current && !g_strcmp0(etag, g_file_info_get_etag(current)) &&
      g_file_delete(target, NULL, NULL)) {
    return;
  }
  if (current) {
    g_prefix_error(error, "An incomplete destination may remain. ");
  }
}

/* Existing directories require explicit consent. Never reuse a link or
 * overwrite a file, including when a child changes type mid-transfer. */
static gboolean prepare_folder(NetworkJob *job, GFile *target, GCancellable *cancel,
                               GError **error) {
  if (job->merge && !job->manifest && server_folder(target, cancel)) {
    return TRUE;
  }
  if (!g_file_make_directory(target, cancel, error)) {
    return FALSE;
  }
  start_addition(job);
  move_destination(job, target, NULL, NULL, NULL, FALSE);
  record_output(job, target, "folder", "");
  return TRUE;
}

static void upload_item(NetworkJob *job, int fd, GFile *directory, GFile *target,
                        unsigned depth, GCancellable *cancel, GError **error) {
  if (!transfer_ready_for_io(job, cancel, error)) {
    return;
  }
  struct stat st;
  if (fstat(fd, &st)) {
    int issue = errno;
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                        g_strerror(issue));
    return;
  }
  g_autoptr(GFileInfo) replacement = NULL;
  if (!depth && job->replace && job->replaceable) {
    replacement = g_file_query_info(target, REVISION_INFO,
                                    G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!replacement) {
      return;
    }
  }
  g_autoptr(GFile) resolved = NULL;
  if (depth && job->interactive && !job->manifest) {
    resolved =
        remote_child(job, target, S_ISDIR(st.st_mode), &replacement, cancel, error);
    if (!resolved) {
      return;
    }
    target = resolved;
  }
  if (S_ISDIR(st.st_mode)) {
    if (depth >= 128) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TOO_MANY_LINKS,
                          "Folder nesting limit reached");
      return;
    }
    int scan = openat(fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *children = scan < 0 ? NULL : fdopendir(scan);
    if (!children) {
      int issue = errno;
      if (scan >= 0) {
        close(scan);
      }
      g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                          g_strerror(issue));
      return;
    }
    gboolean enclosing = job->manifest != NULL;
    if (!prepare_folder(job, target, cancel, error)) {
      closedir(children);
      return;
    }
    if (job->journal) {
      g_autoptr(GFile) source = g_file_new_for_path(job->local);
      remember_move_folder(job, source, target);
    }
    gboolean addition = !enclosing && job->manifest;
    while (!*error && !g_cancellable_set_error_if_cancelled(cancel, error)) {
      errno = 0;
      struct dirent *entry = readdir(children);
      if (!entry) {
        int issue = errno;
        if (issue) {
          g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                              g_strerror(issue));
        }
        break;
      }
      const char *name = entry->d_name;
      if (!strcmp(name, ".") || !strcmp(name, "..")) {
        continue;
      }
      if (!g_utf8_validate(name, -1, NULL)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "Invalid UTF-8 filename");
        break;
      }
      g_autofree char *path = g_strconcat("/", name, NULL);
      int child = fs_open_rooted(fd, path);
      if (child < 0) {
        int issue = errno;
        g_set_error(error, G_IO_ERROR, g_io_error_from_errno(issue), "%s: %s", name,
                    g_strerror(issue));
        break;
      }
      g_autoptr(GFile) destination = g_file_get_child(target, name);
      char *parent_path = job->local;
      g_autofree char *child_path = (job->merge || job->journal) && parent_path
                                        ? g_build_filename(parent_path, name, NULL)
                                        : NULL;
      if (child_path) {
        job->local = child_path;
      }
      upload_item(job, child, target, destination, depth + 1, cancel, error);
      job->local = parent_path;
      close(child);
    }
    closedir(children);
    if (!*error && addition) {
      server_addition(job, target, NULL, NULL, cancel);
    }
    if (*error && !depth) {
      g_prefix_error(error, "Incomplete folder upload: ");
    }
    return;
  }
  if (job->merge && !job->interactive && depth &&
      !remote_available(target, cancel, error)) {
    return;
  }
  gboolean addition = !replacement && start_addition(job);
  /* Read the verified descriptor even if the original pathname changes. */
  g_autoptr(GFile) stage =
      transfer_output(job, directory, target, depth, replacement, ".zx-upload-");
  g_autoptr(GFileOutputStream) out =
      g_file_create(stage, G_FILE_CREATE_NONE, cancel, error);
  if (!out) {
    return;
  }
  g_autoptr(GChecksum) sum = job->manifest || job->journal || replacement
                                 ? g_checksum_new(G_CHECKSUM_SHA256)
                                 : NULL;
  g_autofree char *buffer = g_malloc(65536);
  while (transfer_ready_for_io(job, cancel, error)) {
    ssize_t count = read(fd, buffer, 65536);
    if (count == 0) {
      break;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      int issue = errno;
      g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                          g_strerror(issue));
      break;
    }
    if (!g_output_stream_write_all(G_OUTPUT_STREAM(out), buffer, count, NULL, cancel,
                                   error)) {
      break;
    }
    if (sum) {
      g_checksum_update(sum, (const guchar *)buffer, count);
    }
    record_bytes(job, count);
  }
  finish_output(job, out, stage, target, depth, replacement, sum, cancel, error);
  if (!*error && sum) {
    if (job->journal) {
      g_autoptr(GFile) source = g_file_new_for_path(job->local);
      move_destination(job, target, source, g_checksum_get_string(sum), NULL,
                       replacement != NULL);
    }
    record_output(job, target, "file", g_checksum_get_string(sum));
    if (addition) {
      server_addition(job, target, NULL, NULL, cancel);
    }
  }
}

/* A NULL destination means explicit permanent removal. Walk only actual
 * directory children, and never follow a link while recursing. */
static void remote_tree(NetworkJob *job, GFile *source, GFile *target, unsigned depth,
                        GCancellable *cancel, GError **error) {
  if (!transfer_ready_for_io(job, cancel, error)) {
    return;
  }
  g_autoptr(GFileInfo) info = transfer_info(job, source, depth, cancel, error);
  if (!info) {
    return;
  }
  GFileType type =
      g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_STANDARD_TYPE);
  if (mounted_link(info)) {
    if (target) {
      if (g_file_is_native(source) || g_file_is_native(target)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Copy symbolic links within the same mounted server");
        return;
      }
      const char *text = g_file_info_get_symlink_target(info);
      g_autoptr(GMount) mount = g_file_find_enclosing_mount(source, cancel, error);
      if (!mount) {
        return;
      }
      g_autoptr(GFile) root = g_mount_get_root(mount);
      if (!text || !*text || !g_file_has_prefix(target, root)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Copy symbolic links within the same mounted server");
        return;
      }
      if (g_file_make_symbolic_link(target, text, cancel, error)) {
        gboolean addition = start_addition(job);
        move_destination(job, target, source, NULL, text, FALSE);
        record_output(job, target, "link", text);
        if (addition) {
          server_addition(job, target, source, info, cancel);
        }
      }
    } else {
      g_file_delete(source, cancel, error);
    }
    return;
  }
  if (type != G_FILE_TYPE_DIRECTORY && type != G_FILE_TYPE_REGULAR) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Cannot process special files");
    return;
  }
  g_autoptr(GFileInfo) replacement = NULL;
  if (!depth && job->replace && job->replaceable) {
    replacement = g_file_query_info(target, REVISION_INFO,
                                    G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!replacement) {
      return;
    }
  }
  g_autoptr(GFile) resolved = NULL;
  if (target && depth && job->interactive && !job->manifest) {
    resolved = remote_child(job, target, type == G_FILE_TYPE_DIRECTORY, &replacement,
                            cancel, error);
    if (!resolved) {
      return;
    }
    target = resolved;
  }
  if (type == G_FILE_TYPE_DIRECTORY) {
    if (depth >= 128) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TOO_MANY_LINKS,
                          "Folder nesting limit reached");
      return;
    }
    g_autoptr(GFileEnumerator) children =
        g_file_enumerate_children(source, "standard::name,standard::size",
                                  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    gboolean enclosing = job->manifest != NULL;
    if (!children || (target && !prepare_folder(job, target, cancel, error))) {
      return;
    }
    if (job->journal) {
      remember_move_folder(job, source, target);
    }
    gboolean addition = !enclosing && job->manifest;
    while (!*error && !g_cancellable_set_error_if_cancelled(cancel, error)) {
      GFile *child = NULL;
      if (!g_file_enumerator_iterate(children, NULL, &child, cancel, error) || !child) {
        break;
      }
      g_autoptr(GFile) parent = g_file_get_parent(child);
      g_autofree char *name = g_file_get_basename(child);
      if (!parent || !g_file_equal(parent, source) || !name || !*name ||
          strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "Invalid server child location");
        return;
      }
      g_autoptr(GFile) to = target ? g_file_get_child(target, name) : NULL;
      remote_tree(job, child, to, depth + 1, cancel, error);
    }
    if (*error || !g_file_enumerator_close(children, cancel, error)) {
      return;
    }
    if (addition) {
      server_addition(job, target, source, info, cancel);
    }
  } else if (target) {
    gboolean addition = !replacement && start_addition(job);
    if (job->merge && !job->interactive && depth &&
        !remote_available(target, cancel, error)) {
      return;
    }
    g_autoptr(GFile) folder = g_file_get_parent(target);
    g_autoptr(GFile) stage =
        transfer_output(job, folder, target, depth, replacement, ".zx-copy-");
    g_autoptr(GFileInputStream) input = g_file_read(source, cancel, error);
    if (!input) {
      return;
    }
    g_autoptr(GFileOutputStream) out =
        g_file_create(stage, G_FILE_CREATE_NONE, cancel, error);
    if (!out) {
      return;
    }
    g_autoptr(GChecksum) sum = job->manifest || job->journal || replacement
                                   ? g_checksum_new(G_CHECKSUM_SHA256)
                                   : NULL;
    g_autofree char *buffer = g_malloc(65536);
    while (transfer_ready_for_io(job, cancel, error)) {
      gssize count =
          g_input_stream_read(G_INPUT_STREAM(input), buffer, 65536, cancel, error);
      if (count <= 0 || !g_output_stream_write_all(G_OUTPUT_STREAM(out), buffer, count,
                                                   NULL, cancel, error)) {
        break;
      }
      if (sum) {
        g_checksum_update(sum, (const guchar *)buffer, count);
      }
      record_bytes(job, count);
    }
    g_input_stream_close(G_INPUT_STREAM(input), cancel, *error ? NULL : error);
    finish_output(job, out, stage, target, depth, replacement, sum, cancel, error);
    if (!*error && sum) {
      move_destination(job, target, source, g_checksum_get_string(sum), NULL,
                       replacement != NULL);
      record_output(job, target, "file", g_checksum_get_string(sum));
      if (addition) {
        server_addition(job, target, source, info, cancel);
      }
    }
  }
  if (!target) {
    g_file_delete(source, cancel, error);
  }
}

static gboolean supports_permissions(GFile *file, GCancellable *cancel) {
  g_autoptr(GFileAttributeInfoList) attributes =
      g_file_query_settable_attributes(file, cancel, NULL);
  const GFileAttributeInfo *mode =
      attributes
          ? g_file_attribute_info_list_lookup(attributes, G_FILE_ATTRIBUTE_UNIX_MODE)
          : NULL;
  return mode && mode->type == G_FILE_ATTRIBUTE_TYPE_UINT32;
}

/* Keep the payload in the server's filename space. Never put a URI, a local
 * FUSE path or credentials in a symbolic link. */
static char *server_link_path(GFile *root, GFile *directory, const char *path) {
  g_autofree char *from = g_file_get_relative_path(root, directory);
  if (!from) {
    return g_strdup(path);
  }
  g_auto(GStrv) a = g_strsplit(from, "/", -1);
  g_auto(GStrv) b = g_strsplit(path, "/", -1);
  guint i = 0;
  while (a[i] && b[i] && !strcmp(a[i], b[i])) {
    i++;
  }
  GString *relative = g_string_new(NULL);
  for (guint j = i; a[j]; j++) {
    g_string_append(relative, "../");
  }
  for (; b[i]; i++) {
    g_string_append(relative, b[i]);
    if (b[i + 1]) {
      g_string_append_c(relative, '/');
    }
  }
  if (!relative->len) {
    g_string_append_c(relative, '.');
  }
  return g_string_free(relative, FALSE);
}

/* Resolve one component at a time, including links in a target's parents.
 * This is an explicit Open operation only. Never interpret a target as a URI. */
static GFileInfo *resolve_server_link(NetworkJob *job, GFile *root, GFile *file,
                                      GCancellable *cancel, GError **error) {
  g_autoptr(GFileInfo) selected = transfer_info(job, file, 0, cancel, error);
  if (!selected) {
    return NULL;
  }
  g_autofree char *pending = g_file_get_relative_path(root, file);
  g_autoptr(GFile) current = g_object_ref(root);
  if (!pending || !mounted_link(selected)) {
    goto invalid;
  }
  for (unsigned hops = 0; hops <= 40; hops++) {
    g_auto(GStrv) parts = g_strsplit(pending, "/", -1);
    gboolean expanded = FALSE;
    for (guint i = 0; parts[i]; i++) {
      if (!*parts[i] || !strcmp(parts[i], ".")) {
        continue;
      }
      if (!strcmp(parts[i], "..")) {
        if (g_file_equal(current, root)) {
          goto invalid;
        }
        GFile *parent = g_file_get_parent(current);
        if (!parent) {
          goto invalid;
        }
        g_object_unref(current);
        current = parent;
        continue;
      }
      g_autoptr(GFile) child = g_file_get_child(current, parts[i]);
      if (!g_file_has_prefix(child, root)) {
        goto invalid;
      }
      g_autoptr(GFileInfo) info = move_info(child, cancel, error);
      if (!info) {
        return NULL;
      }
      if (!mounted_link(info)) {
        if (parts[i + 1] && g_file_info_get_file_type(info) != G_FILE_TYPE_DIRECTORY) {
          goto invalid;
        }
        g_set_object(&current, child);
        continue;
      }
      const char *target = g_file_info_get_symlink_target(info);
      if (!target || !*target || strlen(target) > 8192 ||
          !g_utf8_validate(target, -1, NULL)) {
        goto invalid;
      }
      if (*target == '/') {
        g_autofree char *uri = g_file_get_uri(root);
        g_autoptr(GUri) parsed = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
        if (!parsed || strcmp(g_uri_get_path(parsed), "/")) {
          goto invalid;
        }
        g_set_object(&current, root);
      }
      g_autofree char *rest = g_strjoinv("/", parts + i + 1);
      g_free(pending);
      pending = g_strconcat(target, parts[i + 1] ? "/" : "", rest, NULL);
      if (strlen(pending) > 8192) {
        goto invalid;
      }
      expanded = TRUE;
      break;
    }
    if (expanded) {
      continue;
    }
    g_autofree char *uri = g_file_get_uri(current);
    if (network_kind(uri) != NETWORK_SERVER) {
      goto invalid;
    }
    g_autoptr(GFileInfo) result =
        g_file_query_info(current, "standard::display-name," MOVE_INFO,
                          G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!result || !recheck_source(job, file, cancel, error)) {
      return NULL;
    }
    GFileType type = g_file_info_get_file_type(result);
    if (mounted_link(result) ||
        (type != G_FILE_TYPE_REGULAR && type != G_FILE_TYPE_DIRECTORY)) {
      goto invalid;
    }
    g_file_info_set_attribute_string(result, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI, uri);
    return g_steal_pointer(&result);
  }
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TOO_MANY_LINKS,
                      "Too many nested symbolic links");
  return NULL;
invalid:
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                      "The link does not point to a file or folder inside this mount");
  return NULL;
}

#include "trash-history.h"

static void between_servers(NetworkJob *job, GFile *file, GFile *root,
                            GCancellable *cancel, GError **error) {
  g_autoptr(GFile) parent = g_file_get_parent(file);
  if (!parent || g_file_equal(file, root) || g_file_equal(parent, file) ||
      (!g_file_equal(parent, root) && !g_file_has_prefix(parent, root))) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "Select an item below the mount root");
    return;
  }
  if (job->op == DESKTOP_REMOTE_CHMOD || job->op == DESKTOP_REMOTE_UNCREATE) {
    apply_server_tree(job, file, root, cancel, error);
    return;
  }
  if (job->op == DESKTOP_REMOTE_MOVE && !real_parents(file, root, cancel, error)) {
    return;
  }
  if (job->op == DESKTOP_REMOTE_RESTORE) {
    restore_trashed(job, file, root, cancel, error);
    return;
  }
  if (job->op == DESKTOP_REMOTE_TRASH) {
    if (!real_parents(file, root, cancel, error)) {
      return;
    }
    // A changed or unsupported backend must never turn Trash into deletion.
    g_autoptr(GFileInfo) info =
        g_file_query_info(file, REVISION_INFO ",id::filesystem,access::can-trash",
                          G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!info || !selected_revision(job, info, error)) {
      return;
    }
    if (g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_ACCESS_CAN_TRASH)) {
      trash_with_history(job, file, root, info, cancel, error);
    } else {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "This server cannot move the item to Trash");
    }
    return;
  }
  if (job->op == DESKTOP_REMOTE_DELETE) {
    remote_tree(job, file, NULL, 0, cancel, error);
    return;
  }
  g_autoptr(GFile) directory = g_file_new_for_uri(job->name);
  if (job->op == DESKTOP_REMOTE_LINK) {
    g_autofree char *path = g_file_get_relative_path(root, file);
    if (!path ||
        (!g_file_equal(directory, root) && !g_file_has_prefix(directory, root))) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                          "Create the link on the same mounted server");
      return;
    }
    g_autoptr(GFile) target = g_file_get_child(directory, job->target_name);
    g_autofree char *relative = server_link_path(root, directory, path);
    if (real_parents(target, root, cancel, error) &&
        recheck_source(job, file, cancel, error)) {
      if (g_file_make_symbolic_link(target, relative, cancel, error)) {
        job->output = g_object_ref(target);
        record_output(job, target, "link", relative);
      }
    }
    return;
  }
  if (g_file_equal(directory, file) || g_file_has_prefix(directory, file)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "Select a destination outside the source");
    return;
  }
  g_autoptr(GMount) mount = g_file_find_enclosing_mount(directory, cancel, error);
  if (!mount) {
    return;
  }
  g_autofree char *name =
      job->target_name ? g_strdup(job->target_name) : g_file_get_basename(file);
  if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") ||
      !strcmp(name, "..")) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "Select a destination outside the source");
    return;
  }
  g_autoptr(GFile) target = g_file_get_child(directory, name);
  g_autoptr(GFile) destination_root = g_mount_get_root(mount);
  if (!real_parents(target, destination_root, cancel, error)) {
    return;
  }
  if (!remote_available(target, cancel, error)) {
    job->conflict = g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    job->mergeable = job->conflict && !g_file_equal(target, file) &&
                     !g_file_has_prefix(file, target) &&
                     server_folder(target, cancel) && server_folder(file, cancel);
    job->replaceable = job->conflict && !g_file_equal(target, file) &&
                       regular_file(file, cancel) && regular_file(target, cancel);
    if (!(job->merge && job->mergeable) && !(job->replace && job->replaceable)) {
      return;
    }
    job->conflict = FALSE;
    g_clear_error(error);
  }
  if (!job->merge && !job->replace) {
    job->output = g_object_ref(target);
  }
  const gboolean moving = job->op == DESKTOP_REMOTE_MOVE;
  /* A folder cannot be copied in one server request. Use the checked transfer. */
  const gboolean streamed =
      moving && webdav_moves_spent(file) && server_folder(file, cancel);
  if (moving && !streamed && !(job->merge && job->mergeable)) {
    if (job->journal && job->replaceable) {
      g_autoptr(GFileInfo) before = move_metadata(target, cancel, error);
      if (!before) {
        return;
      }
      g_autoptr(SavedVersion) old = server_version(job, target, before, cancel);
      g_autoptr(GFileInfo) original = move_metadata(file, cancel, error);
      if (!original || !selected_revision(job, original, error)) {
        return;
      }
      g_autofree char *digest = move_file_digest(file, cancel, error);
      if (digest && same_server_entry(file, original, cancel, error) &&
          publish_file(job, file, target, 0, before, cancel, error)) {
        if (old) {
          remember_server_version(job, target, old, digest, NULL);
        }
        move_destination(job, target, file, digest, NULL, TRUE);
        move_source_removed(job, file, target, original);
      }
    } else if (recheck_source(job, file, cancel, error)) {
      if (publish_file(job, file, target, 0, NULL, cancel, error) && job->journal) {
        job->output = g_object_ref(target);
      }
    }
  } else {
    remote_tree(job, file, target, 0, cancel, error);
    if (!*error && (moving || job->verify)) {
      verify_transfer(job, file, target, moving, 0, cancel, error);
    }
  }
}

static gboolean same_local_item(NetworkJob *job, GError **error) {
  struct stat original, current;
  if (fstat(job->fd, &original) || lstat(job->local, &current) ||
      original.st_dev != current.st_dev || original.st_ino != current.st_ino) {
    changed_move(error);
    return FALSE;
  }
  return TRUE;
}

static void preview_dimensions(GdkPixbufLoader *loader, int width, int height,
                               gpointer data) {
  NetworkJob *job = data;
  if (width <= 0 || height <= 0 || (gint64)width * height > 32000000) {
    gdk_pixbuf_loader_set_size(loader, 1, 1);
    return;
  }
  job->width = width;
  job->height = height;
  double ratio = MIN(1.0, (double)DESKTOP_MAX_SIZE / MAX(width, height));
  gdk_pixbuf_loader_set_size(loader, MAX(1, (int)(width * ratio)),
                             MAX(1, (int)(height * ratio)));
}

/* Keep the network read and image decode on the worker. Never create a local
 * file, follow links, or read beyond the selected preview's input budget. */
static void read_preview(NetworkJob *job, GFile *file, GCancellable *cancel,
                         GError **error) {
  g_autoptr(GFileInfo) info =
      g_file_query_info(file, "standard::type,standard::size,standard::is-symlink",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!info) {
    return;
  }
  gboolean image = job->op == DESKTOP_REMOTE_IMAGE;
  gsize limit = image ? 32 * 1024 * 1024 : 65536;
  if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR ||
      g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) ||
      !g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_SIZE) ||
      g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_STANDARD_SIZE) > limit) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Preview requires a regular file within the size limit");
    return;
  }
  g_autoptr(GFileInputStream) stream = g_file_read(file, cancel, error);
  if (!stream) {
    return;
  }
  g_autofree guchar *chunk = g_malloc(65537);
  if (!image) {
    gsize length = 0;
    if (!g_input_stream_read_all(G_INPUT_STREAM(stream), chunk, limit + 1, &length,
                                 cancel, error)) {
      return;
    }
    if (length > limit || !g_utf8_validate((char *)chunk, length, NULL)) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Preview requires UTF-8 text up to 64 KiB");
      return;
    }
    job->excerpt = g_strndup((char *)chunk, length);
    return;
  }
  g_autoptr(GdkPixbufLoader) loader = gdk_pixbuf_loader_new();
  g_signal_connect(loader, "size-prepared", G_CALLBACK(preview_dimensions), job);
  gsize total = 0;
  while (!*error) {
    gssize length = g_input_stream_read(G_INPUT_STREAM(stream), chunk,
                                        MIN(65536, limit - total + 1), cancel, error);
    if (length <= 0) {
      break;
    }
    total += length;
    if (total > limit) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Image exceeds preview limit");
      break;
    }
    if (!gdk_pixbuf_loader_write(loader, chunk, length, error)) {
      break;
    }
  }
  if (!gdk_pixbuf_loader_close(loader, *error ? NULL : error) || *error) {
    return;
  }
  GdkPixbuf *pixels = gdk_pixbuf_loader_get_pixbuf(loader);
  if (!pixels || !job->width || !job->height) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Unsupported image or excessive dimensions");
    return;
  }
  job->preview = gdk_pixbuf_apply_embedded_orientation(pixels);
}

static void change_remote(NetworkJob *job, GFile *file, GMount *mount,
                          GCancellable *cancel, GError **error) {
  if (job->op == DESKTOP_REMOTE_TEXT || job->op == DESKTOP_REMOTE_IMAGE) {
    read_preview(job, file, cancel, error);
    return;
  }
  if (job->op == DESKTOP_REMOTE_OPEN) {
    g_autoptr(GFileInfo) info = g_file_query_info(
        file,
        "standard::type,standard::size,standard::content-type,standard::is-symlink",
        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!info) {
      return;
    }
    const char *mime =
        g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_CONTENT_TYPE);
    if (g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR ||
        g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) ||
        !mime || g_content_type_is_a(mime, "application/x-desktop")) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Select a regular document to open");
      return;
    }
    g_autoptr(GAppInfo) app = job->name ? G_APP_INFO(g_desktop_app_info_new(job->name))
                                        : g_app_info_get_default_for_type(mime, TRUE);
    if (!app || !g_app_info_supports_uris(app)) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "No application can open this server address. Choose "
                          "Download to save a local copy.");
      return;
    }
    if (g_cancellable_set_error_if_cancelled(cancel, error)) {
      return;
    }
    GList urls = {.data = job->uri};
    g_app_info_launch_uris(app, &urls, NULL, error);
    return;
  }
  if (job->op == DESKTOP_DOWNLOAD || job->op == DESKTOP_MOVE_TO_LOCAL) {
    g_autoptr(GFile) root = g_mount_get_root(mount);
    if (job->op == DESKTOP_MOVE_TO_LOCAL) {
      if (job->digest) {
        check_server_contents(job, file, root, cancel, error);
        if (*error) {
          return;
        }
      }
      if (!g_file_has_prefix(file, root)) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                            "Select an item below the mount root");
        return;
      }
    }
    g_autofree char *name =
        job->target_name ? g_strdup(job->target_name) : g_file_get_basename(file);
    struct stat st;
    if (name && *name && !strchr(name, '/') && strcmp(name, ".") &&
        strcmp(name, "..") && !fstatat(job->fd, name, &st, AT_SYMLINK_NOFOLLOW)) {
      job->mergeable = S_ISDIR(st.st_mode) && server_folder(file, cancel);
      job->replaceable = S_ISREG(st.st_mode) && regular_file(file, cancel);
      job->previous = st;
      if (!(job->merge && job->mergeable) && !(job->replace && job->replaceable)) {
        job->conflict = TRUE;
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_EXISTS,
                            "Destination already exists");
        return;
      }
    }
    download_item(job, file, job->fd, 0, name, cancel, error);
    if (!*error && job->digest) {
      check_server_contents(job, file, root, cancel, error);
    }
    if (!*error && (job->verify || job->op == DESKTOP_MOVE_TO_LOCAL) &&
        same_local_item(job, error)) {
      g_autoptr(GFile) destination = g_file_new_build_filename(job->local, name, NULL);
      verify_transfer(job, file, destination, job->op == DESKTOP_MOVE_TO_LOCAL, 0,
                      cancel, error);
    }
    if (!*error) {
      download_receipt(job, name, NULL, NULL);
    }
    return;
  }
  gboolean rename = job->op == DESKTOP_REMOTE_RENAME;
  g_autoptr(GFile) root = g_mount_get_root(mount);
  if (job->op == DESKTOP_REMOTE_COPY || job->op == DESKTOP_REMOTE_MOVE ||
      job->op == DESKTOP_REMOTE_DELETE || job->op == DESKTOP_REMOTE_TRASH ||
      job->op == DESKTOP_REMOTE_CHMOD || job->op == DESKTOP_REMOTE_LINK ||
      job->op == DESKTOP_REMOTE_UNCREATE || job->op == DESKTOP_REMOTE_RESTORE) {
    between_servers(job, file, root, cancel, error);
    return;
  }
  g_autoptr(GFile) directory = rename ? g_file_get_parent(file) : g_object_ref(file);
  if (!directory ||
      (!g_file_equal(directory, root) && !g_file_has_prefix(directory, root))) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "Select an item inside the mounted folder");
    return;
  }
  g_autoptr(GFile) target =
      g_file_get_child(directory, job->target_name ? job->target_name : job->name);
  if (!real_parents(target, root, cancel, error)) {
    return;
  }
  if (job->op == DESKTOP_MOVE_TO_SERVER && job->digest) {
    check_download(job, cancel, error);
    if (*error || !same_local_item(job, error)) {
      return;
    }
  }
  if (!job->merge && !job->replace) {
    job->output = g_object_ref(target);
  }
  if (job->op == DESKTOP_REMOTE_MKDIR) {
    prepare_folder(job, target, cancel, error);
    return;
  }
  if (!remote_available(target, cancel, error)) {
    struct stat source;
    job->conflict = g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    job->mergeable = job->conflict &&
                     (job->op == DESKTOP_UPLOAD || job->op == DESKTOP_MOVE_TO_SERVER) &&
                     !fstat(job->fd, &source) && S_ISDIR(source.st_mode) &&
                     server_folder(target, cancel);
    job->replaceable =
        job->conflict &&
        (job->op == DESKTOP_UPLOAD || job->op == DESKTOP_MOVE_TO_SERVER) &&
        !fstat(job->fd, &source) && S_ISREG(source.st_mode) &&
        regular_file(target, cancel);
    if (!(job->merge && job->mergeable) && !(job->replace && job->replaceable)) {
      return;
    }
    job->conflict = FALSE;
    g_clear_error(error);
  }
  if (job->op == DESKTOP_REMOTE_CREATE) {
    g_autoptr(GFileOutputStream) out =
        g_file_create(target, G_FILE_CREATE_NONE, cancel, error);
    if (out) {
      g_output_stream_close(G_OUTPUT_STREAM(out), cancel, error);
      g_autoptr(GChecksum) empty = g_checksum_new(G_CHECKSUM_SHA256);
      record_output(job, target, "file", g_checksum_get_string(empty));
    }
    return;
  }
  GFileCopyFlags flags =
      G_FILE_COPY_NO_FALLBACK_FOR_MOVE | G_FILE_COPY_NOFOLLOW_SYMLINKS;
  if (rename) {
    if (recheck_source(job, file, cancel, error)) {
      server_move(file, target, flags, cancel, error);
    }
    return;
  }
  upload_item(job, job->fd, directory, target, 0, cancel, error);
  if (!*error && job->digest) {
    check_download(job, cancel, error);
  }
  if (!*error && (job->verify || job->op == DESKTOP_MOVE_TO_SERVER)) {
    if (!same_local_item(job, error)) {
      return;
    }
    g_autoptr(GFile) source = g_file_new_for_path(job->local);
    verify_transfer(job, source, target, job->op == DESKTOP_MOVE_TO_SERVER, 0, cancel,
                    error);
  }
}

static void browse_worker(GTask *task, gpointer source, gpointer data,
                          GCancellable *cancel) {
  (void)source;
  NetworkJob *job = data;
  const char *uri = job->uri;
  g_autoptr(GFile) file = g_file_new_for_uri(uri);
  GError *error = NULL;
  if (job->op == DESKTOP_REMOVE_DOWNLOAD || job->restore) {
    if (!job->restore) {
      check_download(job, cancel, &error);
    } else if (job->restore->steps) {
      replay_move(job, cancel, &error);
    } else if (job->restore->local) {
      restore_local_version(job, cancel, &error);
    } else {
      restore_server_version(job, file, cancel, &error);
    }
    if (error) {
      g_task_return_error(task, error);
    } else {
      g_task_return_pointer(task, g_ptr_array_new(), (GDestroyNotify)g_ptr_array_unref);
    }
    return;
  }
  gboolean remote = network_kind(uri) == NETWORK_SERVER;
  if (remote && !job->cursor) {
    g_autoptr(GMount) mount = g_file_find_enclosing_mount(file, cancel, &error);
    if (!mount) {
      g_task_return_error(task, error);
      return;
    }
    if (job->op == DESKTOP_REMOTE_RESOLVE) {
      g_autoptr(GFile) root = g_mount_get_root(mount);
      GFileInfo *resolved = resolve_server_link(job, root, file, cancel, &error);
      if (!resolved) {
        g_task_return_error(task, error);
      } else {
        GPtrArray *result = g_ptr_array_new_with_free_func(g_object_unref);
        g_ptr_array_add(result, resolved);
        g_task_return_pointer(task, result, (GDestroyNotify)g_ptr_array_unref);
      }
      return;
    }
    if (job->op != DESKTOP_MOUNTED_BROWSE) {
      if (!job->merge && !job->replace &&
          (job->op == DESKTOP_DOWNLOAD || job->op == DESKTOP_MOVE_TO_LOCAL ||
           job->op == DESKTOP_MOVE_TO_SERVER || job->op == DESKTOP_REMOTE_COPY ||
           job->op == DESKTOP_UPLOAD || job->op == DESKTOP_REMOTE_MKDIR ||
           job->op == DESKTOP_REMOTE_CREATE || job->op == DESKTOP_REMOTE_LINK ||
           job->op == DESKTOP_REMOTE_UNCREATE)) {
        job->manifest = g_ptr_array_new_with_free_func(g_free);
      }
      if (tracks_move(job)) {
        start_move_history(job);
      }
      change_remote(job, file, mount, cancel, &error);
      finish_move_history(job);
      // A successful mutation remains successful if the server cannot supply a
      // receipt. Without one, the client must not offer an inverse.
      if (!error && job->output) {
        g_autoptr(GFileInfo) info =
            g_file_query_info(job->output, REVISION_INFO,
                              G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, NULL);
        if (info) {
          record_server_change(job, job->output, info, -1);
        }
      }
      if (error) {
        g_task_return_error(task, error);
      } else {
        g_task_return_pointer(task, g_ptr_array_new(),
                              (GDestroyNotify)g_ptr_array_unref);
      }
      return;
    }
  }
  const char *attributes =
      "standard::name,standard::display-name,standard::target-uri," REVISION_INFO
      ",standard::allocated-size,time::created,time::access,time::changed,access::can-"
      "trash";
  g_autoptr(GFileEnumerator) children = g_steal_pointer(&job->cursor);
  if (!children) {
    children = g_file_enumerate_children(
        file, attributes, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, &error);
  }
  if (!remote && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_MOUNTED)) {
    g_clear_error(&error);
    if (mount_browser(file, cancel, &error)) {
      children = g_file_enumerate_children(file, attributes, G_FILE_QUERY_INFO_NONE,
                                           cancel, &error);
    }
  }
  if (!children) {
    g_task_return_error(task, error);
    return;
  }
  g_autoptr(GPtrArray) items = g_ptr_array_new_with_free_func(g_object_unref);
  /* GVfs may merge discovery providers into an initially empty root. */
  if (!strcmp(uri, "network:///")) {
    const char *const *schemes = g_vfs_get_supported_uri_schemes(g_vfs_get_default());
    if (g_strv_contains(schemes, "smb")) {
      add_location(items, "SMB", "smb:///");
    }
    if (g_strv_contains(schemes, "dns-sd")) {
      add_location(items, "DNS-SD", "dns-sd://local/");
    }
  }
  guint roots = items->len;
  for (int pass = 0; pass < 2; pass++) {
    while (remote || items->len < 512) {
      GFileInfo *info;
      GFile *child;
      if (!g_file_enumerator_iterate(children, &info, &child, cancel, &error) ||
          !info) {
        break;
      }
      if (remote) {
        GFileType type =
            g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_STANDARD_TYPE);
        if (!mounted_link(info) &&
            (type != G_FILE_TYPE_REGULAR && type != G_FILE_TYPE_DIRECTORY)) {
          continue;
        }
        g_autofree char *child_uri = g_file_get_uri(child);
        const char *name = g_file_info_get_display_name(info);
        if (network_kind(child_uri) != NETWORK_SERVER || !name || !*name ||
            strlen(name) > 8192) {
          continue;
        }
        g_file_info_set_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI,
                                         child_uri);
        if (items->len >= 16384) {
          g_set_error_literal(
              &error, G_IO_ERROR, G_IO_ERROR_FAILED,
              "This folder exceeds the remote listing limit of 16384 items");
          break;
        }
        if (!job->checked_mode &&
            g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE)) {
          job->can_chmod = supports_permissions(file, cancel);
          job->checked_mode = TRUE;
        }
        g_object_set_data_full(G_OBJECT(info), "revision",
                               server_revision(child_uri, info), g_free);
        g_ptr_array_add(items, g_object_ref(info));
        if (job->page_size && items->len == job->page_size) {
          job->cursor = g_steal_pointer(&children);
          break;
        }
        continue;
      }
      const char *target =
          g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
      g_autofree char *child_uri = target ? NULL : g_file_get_uri(child);
      add_location(items, g_file_info_get_display_name(info),
                   target ? target : child_uri);
    }
    if (remote || error || pass || items->len != roots ||
        g_file_has_uri_scheme(file, "smb")) {
      break;
    }
    /* A cold GVfs discovery mount can return before its first Avahi events.
     * Allow one cancellable collection window, then read the updated snapshot. */
    g_clear_object(&children);
    GPollFD fd;
    if (g_cancellable_make_pollfd(cancel, &fd)) {
      g_poll(&fd, 1, 750);
      g_cancellable_release_fd(cancel);
    }
    children = g_file_enumerate_children(file, attributes, G_FILE_QUERY_INFO_NONE,
                                         cancel, &error);
    if (!children) {
      break;
    }
  }
  if (!error && job->space && !job->cursor) {
    g_autoptr(GFileInfo) info = g_file_query_filesystem_info(
        file, "filesystem::size,filesystem::free", cancel, NULL);
    if (info && g_file_info_has_attribute(info, "filesystem::size") &&
        g_file_info_has_attribute(info, "filesystem::free")) {
      job->space_size = g_file_info_get_attribute_uint64(info, "filesystem::size");
      job->space_free = g_file_info_get_attribute_uint64(info, "filesystem::free");
    }
  }
  if (error) {
    g_task_return_error(task, error);
  } else {
    g_task_return_pointer(task, g_steal_pointer(&items),
                          (GDestroyNotify)g_ptr_array_unref);
  }
}

static void cancel_network(Desktop *desktop) {
  if (desktop->network) {
    g_cancellable_cancel(g_task_get_cancellable(desktop->network));
    pause_transfer(g_task_get_task_data(desktop->network), FALSE);
    g_clear_object(&desktop->network);
  }
}

static ZxValue network_request(Desktop *desktop, DesktopCommand op, ZxValue location,
                               ZxValue option) {
  ZxRuntime *r = desktop->runtime;
  if (op == DESKTOP_NETWORK_BROWSE || op >= DESKTOP_MOUNTED_BROWSE) {
    if (desktop->network) {
      return status(r, "limit", "Finish the current network search first");
    }
    g_autofree char *expected = NULL;
    if (location.type == ZX_ARRAY && location.heap->length == 2 &&
        (op == DESKTOP_REMOTE_RENAME || op == DESKTOP_REMOTE_DELETE ||
         op == DESKTOP_REMOTE_TRASH || op == DESKTOP_REMOTE_MOVE ||
         op == DESKTOP_REMOTE_COPY || op == DESKTOP_MOVE_TO_LOCAL ||
         op == DESKTOP_DOWNLOAD || op == DESKTOP_VERIFY_DOWNLOAD ||
         op == DESKTOP_VERIFY_REMOTE_COPY || op == DESKTOP_REMOTE_CHMOD ||
         op == DESKTOP_REMOTE_LINK || op == DESKTOP_REMOTE_RESOLVE ||
         op == DESKTOP_REMOTE_UNCREATE || op == DESKTOP_REMOTE_RESTORE)) {
      expected = checked_text(r, location.heap->items[1], 64);
      if (!expected || strlen(expected) != 64 ||
          strspn(expected, "0123456789abcdef") != 64) {
        return status(r, "invalid", "Invalid server revision");
      }
      location = location.heap->items[0];
    }
    char *uri = checked_text(r, location, 8192);
    if (network_kind(uri) !=
        (op == DESKTOP_NETWORK_BROWSE ? NETWORK_FOLDER : NETWORK_SERVER)) {
      free(uri);
      return status(r, "invalid", "Expected a network, SMB or DNS-SD browser address");
    }
    NetworkJob *job = g_new0(NetworkJob, 1);
    job->uri = uri;
    job->expected = g_steal_pointer(&expected);
    job->fd = job->history_parent = -1;
    if (op == DESKTOP_VERIFY_UPLOAD || op == DESKTOP_VERIFY_DOWNLOAD ||
        op == DESKTOP_VERIFY_REMOTE_COPY) {
      job->verify = TRUE;
      op = op == DESKTOP_VERIFY_UPLOAD     ? DESKTOP_UPLOAD
           : op == DESKTOP_VERIFY_DOWNLOAD ? DESKTOP_DOWNLOAD
                                           : DESKTOP_REMOTE_COPY;
    }
    job->op = op;
    if (op == DESKTOP_RESTORE_REPLACEMENT || op == DESKTOP_RESTORE_MOVE) {
      g_autofree char *token = checked_text(r, option, 36);
      for (GList *it = desktop->versions.head; it; it = it->next) {
        SavedVersion *v = it->data;
        if (!!v->steps == (op == DESKTOP_RESTORE_MOVE) && !g_strcmp0(token, v->token) &&
            !strcmp(uri, v->uri)) {
          job->restore = g_atomic_rc_box_acquire(v);
          break;
        }
      }
      if (!job->restore) {
        free_network_job(job);
        return status(r, "invalid", "This saved file version has expired");
      }
      if (job->restore->local) {
        job->local = g_path_get_dirname(job->restore->local);
        job->name = g_path_get_basename(job->restore->local);
        job->fd = fs_open_rooted(desktop->root, job->local);
        if (job->fd < 0) {
          int issue = errno;
          free_network_job(job);
          return io_error(r, issue);
        }
      }
    }
    if (op == DESKTOP_REMOVE_DOWNLOAD ||
        ((op == DESKTOP_MOVE_TO_LOCAL || op == DESKTOP_MOVE_TO_SERVER) &&
         option.type == ZX_ARRAY && option.heap->length == 3 &&
         option.heap->items[2].type == ZX_NUMBER &&
         option.heap->items[2].number == 4)) {
      if (option.type != ZX_ARRAY || option.heap->length != 3 ||
          !(job->digest = checked_text(r, option.heap->items[1], 64)) ||
          strlen(job->digest) != 64 || strspn(job->digest, "0123456789abcdef") != 64 ||
          (op == DESKTOP_MOVE_TO_LOCAL && !job->expected)) {
        free_network_job(job);
        return status(r, "invalid", "Invalid transfer receipt");
      }
      option = option.heap->items[0];
    }
    if (option.type == ZX_ARRAY && option.heap->length == 2 &&
        option.heap->items[1].type == ZX_BOOLEAN && option.heap->items[1].number &&
        (op == DESKTOP_DOWNLOAD || op == DESKTOP_UPLOAD || op == DESKTOP_REMOTE_COPY ||
         op == DESKTOP_REMOTE_MOVE || op == DESKTOP_MOVE_TO_LOCAL ||
         op == DESKTOP_MOVE_TO_SERVER)) {
      job->direct = TRUE;
      option = option.heap->items[0];
    }
    if (option.type == ZX_ARRAY && option.heap->length == 3 &&
        ((option.heap->items[2].type == ZX_BOOLEAN && option.heap->items[2].number) ||
         (option.heap->items[2].type == ZX_NUMBER &&
          option.heap->items[2].number == 3)) &&
        (op == DESKTOP_DOWNLOAD || op == DESKTOP_UPLOAD || op == DESKTOP_REMOTE_COPY ||
         op == DESKTOP_REMOTE_MOVE || op == DESKTOP_MOVE_TO_LOCAL ||
         op == DESKTOP_MOVE_TO_SERVER)) {
      job->merge = TRUE;
      job->interactive = option.heap->items[2].type == ZX_NUMBER;
    }
    if (option.type == ZX_ARRAY && option.heap->length == 3 &&
        option.heap->items[2].type == ZX_NUMBER && option.heap->items[2].number == 2) {
      job->replace = TRUE;
    }
    if (job->digest && (job->merge || job->replace)) {
      free_network_job(job);
      return status(r, "invalid", "Undo requires an unused destination");
    }
    if (option.type == ZX_ARRAY &&
        (option.heap->length == 2 || job->merge || job->replace) &&
        (op == DESKTOP_DOWNLOAD || op == DESKTOP_UPLOAD || op == DESKTOP_REMOTE_COPY ||
         op == DESKTOP_MOVE_TO_LOCAL || op == DESKTOP_MOVE_TO_SERVER ||
         op == DESKTOP_REMOTE_MOVE)) {
      if ((!job->merge && !job->replace) || option.heap->items[1].type != ZX_VOID) {
        job->target_name = checked_text(r, option.heap->items[1], 8192);
        const char *name = job->target_name;
        if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") ||
            !strcmp(name, "..")) {
          free_network_job(job);
          return status(r, "invalid", "Enter a single destination name");
        }
      }
      option = option.heap->items[0];
    }
    if ((op == DESKTOP_REMOTE_LINK || op == DESKTOP_REMOTE_RESOLVE ||
         op == DESKTOP_REMOTE_UNCREATE || op == DESKTOP_REMOTE_RESTORE) &&
        !job->expected) {
      free_network_job(job);
      return status(r, "invalid", "Expected a server revision");
    }
    if (op == DESKTOP_REMOTE_UNCREATE || op == DESKTOP_REMOTE_RESTORE) {
      job->digest = checked_text(r, option, 64);
      if (!job->digest || strlen(job->digest) != 64 ||
          strspn(job->digest, "0123456789abcdef") != 64) {
        free_network_job(job);
        return status(r, "invalid", "Invalid server contents digest");
      }
    } else if (op == DESKTOP_REMOTE_LINK) {
      if (option.type != ZX_ARRAY || option.heap->length != 2 ||
          !(job->name = checked_text(r, option.heap->items[0], 8192)) ||
          network_kind(job->name) != NETWORK_SERVER ||
          !(job->target_name = checked_text(r, option.heap->items[1], 8192)) ||
          !*job->target_name || strchr(job->target_name, '/') ||
          !strcmp(job->target_name, ".") || !strcmp(job->target_name, "..")) {
        free_network_job(job);
        return status(r, "invalid",
                      "Select a mounted destination and a single link name");
      }
    } else if (op == DESKTOP_REMOTE_CHMOD) {
      if (option.type == ZX_ARRAY && option.heap->length == 2) {
        ZxValue files = option.heap->items[1];
        if (files.type != ZX_NUMBER || !(files.number >= 0 && files.number <= 0777 &&
                                         files.number == (int)files.number)) {
          free_network_job(job);
          return status(r, "invalid", "Invalid enclosed file permissions");
        }
        job->recursive = TRUE;
        job->file_mode = (guint32)files.number;
        option = option.heap->items[0];
      }
      if (!job->expected || option.type != ZX_NUMBER ||
          !(option.number >= 0 && option.number <= 0777 &&
            option.number == (int)option.number)) {
        free_network_job(job);
        return status(r, "invalid", "Expected a server revision and permission bits");
      }
      job->mode = (guint32)option.number;
    } else if (op == DESKTOP_MOUNTED_BROWSE && option.type != ZX_VOID) {
      if (option.type == ZX_ARRAY && option.heap->length == 2 &&
          option.heap->items[1].type == ZX_BOOLEAN) {
        job->space = option.heap->items[1].number != 0;
        option = option.heap->items[0];
      }
      if (option.type != ZX_VOID) {
        if (option.type != ZX_NUMBER ||
            !(option.number >= 1 && option.number <= 16384 &&
              option.number == (int)option.number)) {
          free_network_job(job);
          return status(r, "invalid", "Invalid network page size");
        }
        job->page_size = (guint)option.number;
      }
    } else if (op == DESKTOP_REMOTE_OPEN && option.type != ZX_VOID) {
      job->name = checked_text(r, option, 255);
      if (!job->name || strchr(job->name, '/') ||
          !g_str_has_suffix(job->name, ".desktop")) {
        free_network_job(job);
        return status(r, "invalid", "Expected a desktop application ID");
      }
    } else if (op == DESKTOP_REMOTE_CREATE || op == DESKTOP_REMOTE_MKDIR ||
               op == DESKTOP_REMOTE_RENAME) {
      job->name = checked_text(r, option, 8192);
      if (!job->name || !*job->name || strchr(job->name, '/') ||
          !strcmp(job->name, ".") || !strcmp(job->name, "..")) {
        free_network_job(job);
        return status(r, "invalid", "Enter a single file or folder name");
      }
    } else if (op == DESKTOP_REMOTE_COPY || op == DESKTOP_REMOTE_MOVE) {
      job->name = checked_text(r, option, 8192);
      if (network_kind(job->name) != NETWORK_SERVER) {
        free_network_job(job);
        return status(r, "invalid", "Select a mounted destination");
      }
    } else if (op == DESKTOP_DOWNLOAD || op == DESKTOP_UPLOAD ||
               op == DESKTOP_MOVE_TO_SERVER || op == DESKTOP_MOVE_TO_LOCAL ||
               op == DESKTOP_REMOVE_DOWNLOAD) {
      char path[ZX_FS_PATH_CAPACITY];
      int issue = fs_decode(r, option, path);
      if (!issue) {
        job->local = g_strdup(path);
        job->fd = fs_open_rooted(desktop->root, path);
        struct stat st;
        if (job->fd < 0 || fstat(job->fd, &st)) {
          issue = errno;
        } else if (op == DESKTOP_UPLOAD || op == DESKTOP_MOVE_TO_SERVER ||
                   op == DESKTOP_REMOVE_DOWNLOAD) {
          job->name = g_path_get_basename(path);
          if (!strcmp(path, "/") || !strcmp(job->name, "/") ||
              !strcmp(job->name, ".") || !strcmp(job->name, "..") ||
              !g_utf8_validate(job->name, -1, NULL)) {
            issue = EINVAL;
          } else if (job->digest) {
            g_autofree char *directory = g_path_get_dirname(path);
            job->history_parent = fs_open_rooted(desktop->root, directory);
            if (job->history_parent < 0) {
              issue = errno;
            }
          }
        } else if (!S_ISDIR(st.st_mode)) {
          issue = ENOTDIR;
        }
      }
      if (issue) {
        free_network_job(job);
        return io_error(r, issue);
      }
    }
    g_autoptr(GCancellable) cancel = g_cancellable_new();
    desktop->network = g_task_new(NULL, cancel, NULL, NULL);
    if (tracks_move(job)) {
      /* Preserve a completed mutation even when cancellation races its reply. */
      g_task_set_check_cancellable(desktop->network, FALSE);
    }
    g_task_set_task_data(desktop->network, job, free_network_job);
    g_task_run_in_thread(desktop->network, browse_worker);
  } else if (!desktop->network) {
    return status(r, "missing", "No active network search");
  } else if (op == DESKTOP_NETWORK_CANCEL) {
    NetworkJob *job = g_task_get_task_data(desktop->network);
    if (!tracks_move(job)) {
      cancel_network(desktop);
      return status(r, "cancelled", "Network search cancelled");
    }
    g_cancellable_cancel(g_task_get_cancellable(desktop->network));
    pause_transfer(job, FALSE);
  } else {
    if (option.type == ZX_ARRAY && option.heap->length == 2 &&
        option.heap->items[0].type == ZX_NUMBER) {
      NetworkJob *job = g_task_get_task_data(desktop->network);
      ZxValue action = option.heap->items[1];
      g_autofree char *name =
          action.type == ZX_BOOLEAN ? NULL : checked_text(r, action, 8192);
      if (action.type != ZX_BOOLEAN && (!name || !*name || strchr(name, '/') ||
                                        !strcmp(name, ".") || !strcmp(name, ".."))) {
        return status(r, "invalid", "Enter a single destination name");
      }
      if (!answer_child(job, option.heap->items[0].number,
                        name            ? name
                        : action.number ? "/"
                                        : "")) {
        return status(r, "invalid", "This conflict decision is no longer available");
      }
    } else if (option.type != ZX_VOID) {
      NetworkJob *job = g_task_get_task_data(desktop->network);
      if (option.type != ZX_BOOLEAN ||
          (job->op != DESKTOP_DOWNLOAD && job->op != DESKTOP_UPLOAD &&
           job->op != DESKTOP_REMOTE_COPY && job->op != DESKTOP_MOVE_TO_LOCAL &&
           job->op != DESKTOP_MOVE_TO_SERVER &&
           !(job->op == DESKTOP_REMOTE_MOVE && job->merge))) {
        return status(r, "invalid", "Select a streaming transfer to pause or resume");
      }
      pause_transfer(job, option.number != 0);
    }
    for (int i = 0; i < 16 && g_main_context_pending(NULL); i++) {
      g_main_context_iteration(NULL, FALSE);
    }
  }
  ZxValue reply = status(r, NULL, NULL);
  ZxValue locations = zx_array(r, NULL, 0);
  put(r, reply, "locations", locations);
  gboolean done = g_task_get_completed(desktop->network);
  put(r, reply, "pending", zx_boolean(!done));
  guint64 bytes = transferred_bytes(g_task_get_task_data(desktop->network));
  if (bytes) {
    put(r, reply, "transferred", zx_number((double)bytes));
  }
  NetworkJob *active = g_task_get_task_data(desktop->network);
  if (!done && !g_cancellable_is_cancelled(g_task_get_cancellable(desktop->network))) {
    g_mutex_lock(&network_progress);
    g_autofree char *uri =
        active->collision && !active->answer ? g_strdup(active->collision) : NULL;
    guint id = active->question;
    gboolean replaceable = active->allow_replace;
    g_mutex_unlock(&network_progress);
    if (uri) {
      ZxValue collision = zx_object(r, NULL, NULL, 0);
      put(r, collision, "uri", zx_utf8(r, uri));
      put(r, collision, "id", zx_number(id));
      put(r, collision, "replaceable", zx_boolean(replaceable));
      put(r, reply, "collision", collision);
    }
  }
  if (done) {
    if (active->skipped) {
      put(r, reply, "skipped", zx_number(active->skipped));
    }
    GError *error = NULL;
    g_autoptr(GPtrArray) items = g_task_propagate_pointer(desktop->network, &error);
    // Only one page can be queued ahead. Keep the enumerator on worker threads.
    g_autoptr(GTask) previous = g_steal_pointer(&desktop->network);
    NetworkJob *finished = g_task_get_task_data(previous);
    if (items && finished->cursor) {
      NetworkJob *next = g_new0(NetworkJob, 1);
      next->fd = next->history_parent = -1;
      next->op = finished->op;
      next->uri = g_steal_pointer(&finished->uri);
      next->page_size = finished->page_size;
      next->space = finished->space;
      next->checked_mode = finished->checked_mode;
      next->can_chmod = finished->can_chmod;
      next->cursor = g_steal_pointer(&finished->cursor);
      desktop->network = g_task_new(NULL, g_task_get_cancellable(previous), NULL, NULL);
      g_task_set_task_data(desktop->network, next, free_network_job);
      g_task_run_in_thread(desktop->network, browse_worker);
      put(r, reply, "pending", zx_boolean(TRUE));
    }
    if (!items) {
      if (!finished->changes && finished->conflict &&
          g_error_matches(error, G_IO_ERROR, G_IO_ERROR_EXISTS)) {
        g_clear_error(&error);
        ZxValue conflict = status(r, "exists", "Destination already exists");
        if (finished->mergeable) {
          put(r, conflict, "mergeable", zx_boolean(TRUE));
        }
        if (finished->replaceable) {
          put(r, conflict, "replaceable", zx_boolean(TRUE));
        }
        return conflict;
      }
      ZxValue failure = gio_error(r, error);
      publish_changes(desktop, failure, finished);
      return failure;
    }
    publish_changes(desktop, reply, finished);
    if (finished->space_size && finished->space_size <= 9007199254740991ULL &&
        finished->space_free <= finished->space_size) {
      ZxValue space = zx_object(r, NULL, NULL, 0);
      put(r, space, "size", zx_number((double)finished->space_size));
      put(r, space, "free", zx_number((double)finished->space_free));
      put(r, reply, "space", space);
    }
    if (finished->excerpt) {
      put(r, reply, "text", zx_utf8(r, finished->excerpt));
    }
    if (finished->preview) {
      ZxValue image = store_image(desktop, g_steal_pointer(&finished->preview),
                                  finished->width, finished->height);
      put(r, image, "pending", zx_boolean(FALSE));
      put(r, image, "locations", locations);
      return image;
    }
    for (guint i = 0; i < items->len; i++) {
      GFileInfo *info = items->pdata[i];
      const char *uri =
          g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
      ZxValue item = zx_object(r, NULL, NULL, 0);
      put(r, item, "name", zx_utf8(r, g_file_info_get_display_name(info)));
      put(r, item, "uri", zx_utf8(r, uri));
      GFileType type =
          g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_STANDARD_TYPE);
      if (finished->op == DESKTOP_MOUNTED_BROWSE) {
        put(r, item, "revision",
            zx_utf8(r, g_object_get_data(G_OBJECT(info), "revision")));
      }
      gboolean link = finished->op == DESKTOP_MOUNTED_BROWSE && mounted_link(info);
      put(r, item, "browse",
          zx_boolean(!link && (type == G_FILE_TYPE_DIRECTORY ||
                               network_kind(uri) == NETWORK_FOLDER)));
      if (link) {
        put(r, item, "link", zx_boolean(TRUE));
        const char *target = g_file_info_get_attribute_byte_string(
            info, G_FILE_ATTRIBUTE_STANDARD_SYMLINK_TARGET);
        if (target && *target && strlen(target) <= 8192 &&
            g_utf8_validate(target, -1, NULL)) {
          put(r, item, "linkTarget", zx_utf8(r, target));
        }
      } else if (type == G_FILE_TYPE_REGULAR) {
        put(r, item, "file", zx_boolean(TRUE));
      }
      if ((link || type == G_FILE_TYPE_REGULAR) &&
          g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_SIZE)) {
        guint64 bytes =
            g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_STANDARD_SIZE);
        if (bytes <= 9007199254740991ULL) {
          put(r, item, "size", zx_number((double)bytes));
        }
      }
      if (finished->op == DESKTOP_MOUNTED_BROWSE) {
        if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_ALLOCATED_SIZE)) {
          guint64 bytes = g_file_info_get_attribute_uint64(
              info, G_FILE_ATTRIBUTE_STANDARD_ALLOCATED_SIZE);
          if (bytes <= 9007199254740991ULL) {
            put(r, item, "allocatedSize", zx_number((double)bytes));
          }
        }
        if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE)) {
          guint32 mode =
              g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE);
          put(r, item, "mode", zx_number(mode & 07777));
          if (finished->can_chmod && !link) {
            put(r, item, "canChmod", zx_boolean(TRUE));
          }
        }
        if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_UID)) {
          put(r, item, "uid",
              zx_number(
                  g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_UID)));
        }
        if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_GID)) {
          put(r, item, "gid",
              zx_number(
                  g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_GID)));
        }
      }
      if (g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_ACCESS_CAN_TRASH)) {
        put(r, item, "canTrash", zx_boolean(TRUE));
      }
      const char *attributes[] = {
          G_FILE_ATTRIBUTE_TIME_MODIFIED, G_FILE_ATTRIBUTE_TIME_CREATED,
          G_FILE_ATTRIBUTE_TIME_ACCESS, G_FILE_ATTRIBUTE_TIME_CHANGED};
      const char *keys[] = {"modified", "created", "accessed", "changed"};
      for (guint j = 0; j < G_N_ELEMENTS(keys); ++j) {
        if (g_file_info_has_attribute(info, attributes[j])) {
          put(r, item, keys[j],
              zx_number((double)g_file_info_get_attribute_uint64(info, attributes[j])));
        }
      }
      zx_set(r, locations, zx_number(i), item);
    }
  }
  return reply;
}
