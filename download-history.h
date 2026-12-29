/* A local receipt describes the entries we actually published, not a later
 * scan. Include the containing directory so a rename or swap is detectable. */
static char *local_record(int parent, const char *name, struct stat *st,
                          const char *content) {
  struct stat folder;
  if (fstat(parent, &folder)) {
    return NULL;
  }
  guint64 values[] = {folder.st_dev,      folder.st_ino,       st->st_dev,
                      st->st_ino,         st->st_mode,         st->st_size,
                      st->st_ctim.tv_sec, st->st_ctim.tv_nsec, st->st_mtim.tv_sec,
                      st->st_mtim.tv_nsec};
  g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
  g_checksum_update(sum, (const guchar *)values, sizeof values);
  g_checksum_update(sum, (const guchar *)name, strlen(name) + 1);
  g_checksum_update(sum, (const guchar *)content, strlen(content));
  return g_strdup(g_checksum_get_string(sum));
}

static void record_download(NetworkJob *job, int parent, const char *name,
                            struct stat *opened, const char *content) {
  if (!job->manifest) {
    return;
  }
  struct stat st;
  char *record = NULL;
  if (opened && !fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) &&
      st.st_dev == opened->st_dev && st.st_ino == opened->st_ino &&
      job->manifest->len < 16384) {
    record = local_record(parent, name, &st, content);
  }
  if (record) {
    g_ptr_array_add(job->manifest, record);
  } else {
    g_clear_pointer(&job->manifest, g_ptr_array_unref);
  }
}

static void download_receipt(NetworkJob *job, const char *name, GFile *source,
                             GFileInfo *before) {
  if (!job->manifest || !job->manifest->len) {
    return;
  }
  NetworkChange *change = g_new0(NetworkChange, 1);
  change->uri = source ? g_file_get_uri(source) : g_strdup(job->uri);
  change->local = g_build_filename(job->local, name, NULL);
  change->digest = output_digest(job->manifest);
  change->revision = source ? server_revision(change->uri, before)
                            : g_strdup(job->expected ? job->expected : change->digest);
  change->previous_mode = -1;
  if (!job->changes) {
    job->changes = g_ptr_array_new_with_free_func(free_change);
  }
  g_ptr_array_add(job->changes, change);
  if (source) {
    g_clear_pointer(&job->manifest, g_ptr_array_unref);
  }
}

typedef struct {
  struct stat st;
  char path[];
} LocalEntry;

static void download_changed(GError **error) {
  if (!*error) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                        "The downloaded item changed. Check the local folder.");
  }
}

/* Walk from the opened parent, never through links. Build a postorder plan
 * before the first unlink, including hidden and empty directories. */
static void inspect_download(int parent, const char *path, unsigned depth,
                             GPtrArray *plan, GPtrArray *manifest, GCancellable *cancel,
                             GError **error) {
  if (g_cancellable_set_error_if_cancelled(cancel, error)) {
    return;
  }
  const char *name = strrchr(path, '/') + 1;
  struct stat st;
  if (depth > 128 || strlen(path) >= ZX_FS_PATH_CAPACITY ||
      fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) ||
      (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) {
    download_changed(error);
    return;
  }
  int fd = openat(parent, name,
                  O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK |
                      (S_ISDIR(st.st_mode) ? O_DIRECTORY : 0));
  struct stat opened;
  if (fd < 0 || fstat(fd, &opened) || opened.st_ino != st.st_ino ||
      opened.st_dev != st.st_dev) {
    if (fd >= 0) {
      close(fd);
    }
    download_changed(error);
    return;
  }
  g_autoptr(GChecksum) sum = NULL;
  if (S_ISDIR(st.st_mode)) {
    DIR *dir = fdopendir(fd);
    if (!dir) {
      close(fd);
      download_changed(error);
      return;
    }
    while (!*error) {
      errno = 0;
      struct dirent *entry = readdir(dir);
      if (!entry) {
        if (errno) {
          download_changed(error);
        }
        break;
      }
      if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
        continue;
      }
      g_autofree char *child = g_build_filename(path, entry->d_name, NULL);
      inspect_download(fd, child, depth + 1, plan, manifest, cancel, error);
    }
    closedir(dir);
  } else {
    sum = g_checksum_new(G_CHECKSUM_SHA256);
    g_autofree guchar *buffer = g_malloc(65536);
    while (!g_cancellable_set_error_if_cancelled(cancel, error)) {
      ssize_t n = read(fd, buffer, 65536);
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (n < 0) {
        download_changed(error);
      }
      if (n <= 0) {
        break;
      }
      g_checksum_update(sum, buffer, n);
    }
    close(fd);
  }
  if (*error) {
    return;
  }
  char *record = local_record(parent, name, &st, sum ? g_checksum_get_string(sum) : "");
  if (!record || plan->len >= 16384) {
    g_free(record);
    download_changed(error);
    return;
  }
  g_ptr_array_add(manifest, record);
  LocalEntry *item = g_malloc(sizeof *item + strlen(path) + 1);
  item->st = st;
  strcpy(item->path, path);
  g_ptr_array_add(plan, item);
}

static void check_download(NetworkJob *job, GCancellable *cancel, GError **error) {
  g_autofree char *path = g_strconcat("/", job->name, NULL);
  int parent = job->history_parent;
  g_autoptr(GPtrArray) plan = g_ptr_array_new_with_free_func(g_free);
  g_autoptr(GPtrArray) manifest = g_ptr_array_new_with_free_func(g_free);
  inspect_download(parent, path, 0, plan, manifest, cancel, error);
  g_autofree char *digest = output_digest(manifest);
  if (!*error && strcmp(digest, job->digest)) {
    download_changed(error);
  }
  if (!*error && job->op == DESKTOP_REMOVE_DOWNLOAD) {
    for (guint i = 0; i < plan->len; i++) {
      if (g_cancellable_set_error_if_cancelled(cancel, error)) {
        break;
      }
      LocalEntry *item = plan->pdata[i];
      g_autofree char *folder = g_path_get_dirname(item->path);
      const char *name = strrchr(item->path, '/') + 1;
      int fd = fs_open_rooted(parent, folder);
      struct stat st;
      gboolean dir = S_ISDIR(item->st.st_mode);
      if (fd < 0 || fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) ||
          st.st_dev != item->st.st_dev || st.st_ino != item->st.st_ino ||
          st.st_mode != item->st.st_mode ||
          (!dir && (st.st_ctim.tv_sec != item->st.st_ctim.tv_sec ||
                    st.st_ctim.tv_nsec != item->st.st_ctim.tv_nsec)) ||
          unlinkat(fd, name, dir ? AT_REMOVEDIR : 0)) {
        download_changed(error);
      }
      if (fd >= 0) {
        close(fd);
      }
      if (*error) {
        break;
      }
    }
  }
}
