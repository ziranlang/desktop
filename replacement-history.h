/* Keep displaced file contents in the desktop session, never beside the user's
 * files. Reserve the larger of both versions so Redo fits after a swap. */
#include <gio/gunixinputstream.h>
#include <gio/gunixoutputstream.h>

static gboolean version_fits(NetworkJob *job, goffset size) {
  return size >= 0 && size <= VERSION_LIMIT &&
         job->saved_bytes + size <= VERSION_BUDGET &&
         job->saved_count < VERSION_COUNT &&
         (!job->changes || job->changes->len < 16384);
}

static SavedVersion *read_version(NetworkJob *job, GInputStream *in, goffset size,
                                  int mode, GCancellable *cancel) {
  if (!version_fits(job, size)) {
    return NULL;
  }
  g_autofree guchar *data = g_try_malloc(size + 1);
  gsize n;
  if (!data || !g_input_stream_read_all(in, data, size + 1, &n, cancel, NULL) ||
      n != (gsize)size || !g_input_stream_close(in, cancel, NULL)) {
    return NULL;
  }
  SavedVersion *v = g_atomic_rc_box_new0(SavedVersion);
  v->bytes = g_bytes_new_take(g_steal_pointer(&data), n);
  v->token = g_uuid_string_random();
  v->mode = mode;
  return v;
}

static void remember_version(NetworkJob *job, SavedVersion *v, const char *uri,
                             const char *local, const char *revision,
                             const char *digest, goffset size) {
  if (!v || !revision || !version_fits(job, size)) {
    return;
  }
  v->uri = g_strdup(uri);
  v->local = g_strdup(local);
  v->revision = g_strdup(revision);
  v->digest = g_strdup(digest);
  v->cost = MAX(g_bytes_get_size(v->bytes), (gsize)size);
  job->saved_bytes += v->cost;
  job->saved_count++;
  if (job->journal) {
    job->displaced = g_atomic_rc_box_acquire(v);
    return;
  }
  NetworkChange *change = g_new0(NetworkChange, 1);
  change->uri = g_strdup(uri);
  change->local = g_strdup(local);
  change->revision = g_strdup(revision);
  change->previous_mode = -1;
  change->version = g_atomic_rc_box_acquire(v);
  if (!job->changes) {
    job->changes = g_ptr_array_new_with_free_func(free_change);
  }
  g_ptr_array_add(job->changes, change);
}

static gboolean same_local_version(const struct stat *a, const struct stat *b) {
  return S_ISREG(b->st_mode) && a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
         a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
         a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static SavedVersion *local_version(NetworkJob *job, int parent, const char *name,
                                   struct stat *before, GCancellable *cancel) {
  if (!version_fits(job, before->st_size) || !S_ISREG(before->st_mode) ||
      before->st_uid != geteuid() || (before->st_mode & 07000)) {
    return NULL;
  }
  int fd = openat(parent, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
  if (fd < 0) {
    return NULL;
  }
  g_autoptr(GInputStream) in = g_unix_input_stream_new(fd, TRUE);
  struct stat opened;
  if (fstat(fd, &opened) || !same_local_version(before, &opened)) {
    return NULL;
  }
  SavedVersion *v =
      read_version(job, in, before->st_size, before->st_mode & 0777, cancel);
  if (v) {
    v->modified = before->st_mtim;
  }
  return v;
}

/* Both downloads and history swaps publish relative to the opened parent.
 * Bind the inverse to the staged inode, never to a later arrival. */
static int replace_local(NetworkJob *job, int parent, const char *name,
                         const char *stage, struct stat *before, struct stat *opened,
                         SavedVersion *old, const char *digest, GCancellable *cancel) {
  struct stat current;
  if (fstatat(parent, name, &current, AT_SYMLINK_NOFOLLOW) ||
      !same_local_version(before, &current) ||
      fstatat(parent, stage, &current, AT_SYMLINK_NOFOLLOW) ||
      !same_local_version(opened, &current)) {
    return ESTALE;
  }
  if (g_cancellable_is_cancelled(cancel)) {
    return ECANCELED;
  }
  if (renameat(parent, stage, parent, name)) {
    return errno;
  }
  if (old && !fstatat(parent, name, &current, AT_SYMLINK_NOFOLLOW) &&
      opened->st_dev == current.st_dev && opened->st_ino == current.st_ino) {
    g_autofree char *path = g_build_filename(job->local, name, NULL);
    g_autofree char *revision = local_record(parent, name, &current, digest);
    remember_version(job, old, job->uri, path, revision, digest, current.st_size);
  }
  return 0;
}

static void replacement_changed(GError **error) {
  if (!*error) {
    g_set_error_literal(
        error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
        "The replaced file changed or cannot be verified. Check the destination.");
  }
}

static gboolean write_version(NetworkJob *job, GOutputStream *out, GCancellable *cancel,
                              GError **error) {
  gsize size;
  gconstpointer data = g_bytes_get_data(job->restore->bytes, &size);
  gboolean written =
      !size || g_output_stream_write_all(out, data, size, NULL, cancel, error);
  return g_output_stream_close(out, cancel, written ? error : NULL) && written;
}

static void restore_local_version(NetworkJob *job, GCancellable *cancel,
                                  GError **error) {
  SavedVersion *v = job->restore;
  struct stat before;
  if (fstatat(job->fd, job->name, &before, AT_SYMLINK_NOFOLLOW)) {
    replacement_changed(error);
    return;
  }
  g_autoptr(SavedVersion) current =
      local_version(job, job->fd, job->name, &before, cancel);
  g_autofree char *digest =
      current ? g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, current->bytes) : NULL;
  g_autofree char *revision =
      digest ? local_record(job->fd, job->name, &before, digest) : NULL;
  if (g_strcmp0(revision, v->revision)) {
    replacement_changed(error);
    return;
  }
  g_autofree char *uuid = g_uuid_string_random();
  g_autofree char *stage = g_strconcat(".zx-restore-", uuid, NULL);
  int fd = openat(job->fd, stage, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    int issue = errno;
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                        g_strerror(issue));
    return;
  }
  g_autoptr(GOutputStream) out = g_unix_output_stream_new(fd, FALSE);
  struct stat opened, check;
  struct timespec times[] = {{.tv_nsec = UTIME_OMIT}, v->modified};
  gboolean written = write_version(job, out, cancel, error);
  int issue = written && (fchmod(fd, v->mode) || futimens(fd, times)) ? errno : 0;
  gboolean known = !fstat(fd, &opened);
  if (close(fd) && !issue) {
    issue = errno;
  }
  if (written && !issue && known) {
    g_autofree char *restored =
        g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, v->bytes);
    issue = replace_local(job, job->fd, job->name, stage, &before, &opened, current,
                          restored, cancel);
    if (!issue) {
      return;
    }
  }
  if (known && !fstatat(job->fd, stage, &check, AT_SYMLINK_NOFOLLOW) &&
      same_local_version(&opened, &check)) {
    unlinkat(job->fd, stage, 0);
  }
  if (!*error) {
    issue = issue ? issue : EIO;
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                        g_strerror(issue));
  }
}

static SavedVersion *server_version(NetworkJob *job, GFile *file, GFileInfo *info,
                                    GCancellable *cancel) {
  if (!info || mounted_link(info) ||
      g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR ||
      !g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_SIZE) ||
      !version_fits(job, g_file_info_get_size(info))) {
    return NULL;
  }
  int mode = -1;
  if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE)) {
    mode = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE) & 07777;
    if (mode & 07000) {
      return NULL;
    }
  }
  g_autoptr(GFileInputStream) in = g_file_read(file, cancel, NULL);
  return in ? read_version(job, G_INPUT_STREAM(in), g_file_info_get_size(info), mode,
                           cancel)
            : NULL;
}

static void remember_server_version(NetworkJob *job, GFile *target, SavedVersion *old,
                                    const char *digest, GCancellable *cancel) {
  g_autoptr(GFileInfo) info = g_file_query_info(
      target, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, NULL);
  if (!info || mounted_link(info) ||
      g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR ||
      !g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_STANDARD_SIZE)) {
    return;
  }
  g_autofree char *uri = g_file_get_uri(target);
  g_autofree char *revision = server_revision(uri, info);
  remember_version(job, old, uri, NULL, revision, digest, g_file_info_get_size(info));
}

static gboolean publish_file(NetworkJob *job, GFile *stage, GFile *target,
                             unsigned depth, GFileInfo *replacement,
                             GCancellable *cancel, GError **error);

static void restore_server_version(NetworkJob *job, GFile *target, GCancellable *cancel,
                                   GError **error) {
  SavedVersion *v = job->restore;
  g_autoptr(GMount) mount = g_file_find_enclosing_mount(target, cancel, error);
  if (!mount) {
    return;
  }
  g_autoptr(GFile) root = g_mount_get_root(mount);
  if (!real_parents(target, root, cancel, error)) {
    return;
  }
  g_autoptr(GFileInfo) before = g_file_query_info(
      target, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!before) {
    return;
  }
  g_autofree char *revision = server_revision(job->uri, before);
  if (strcmp(revision, v->revision)) {
    replacement_changed(error);
    return;
  }
  g_autoptr(GFile) parent = g_file_get_parent(target);
  g_autofree char *uuid = g_uuid_string_random();
  g_autofree char *name = g_strconcat(".zx-restore-", uuid, NULL);
  g_autoptr(GFile) stage = g_file_get_child(parent, name);
  g_autoptr(GFileOutputStream) out =
      g_file_create(stage, G_FILE_CREATE_PRIVATE, cancel, error);
  if (!out) {
    return;
  }
  if (!write_version(job, G_OUTPUT_STREAM(out), cancel, error) ||
      (v->mode >= 0 && !g_file_set_attribute_uint32(
                           stage, G_FILE_ATTRIBUTE_UNIX_MODE, v->mode,
                           G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error)) ||
      !real_parents(target, root, cancel, error)) {
    g_file_delete(stage, NULL, NULL);
    return;
  }
  /* A server can expose only second-resolution modification times. Read
   * the actual current bytes immediately before the final metadata check. */
  g_autoptr(SavedVersion) current = server_version(job, target, before, cancel);
  g_autofree char *digest =
      current ? g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, current->bytes) : NULL;
  if (g_strcmp0(digest, v->digest) ||
      !publish_file(job, stage, target, 0, before, cancel, error)) {
    replacement_changed(error);
    g_file_delete(stage, NULL, NULL);
    return;
  }
  g_autofree char *restored = g_compute_checksum_for_bytes(G_CHECKSUM_SHA256, v->bytes);
  remember_server_version(job, target, current, restored, cancel);
}
