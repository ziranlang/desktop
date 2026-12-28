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

typedef struct {
  char *uri;
  int folder;
} NetworkJob;

static void free_network_job(gpointer data) {
  NetworkJob *job = data;
  if (job->folder >= 0) {
    close(job->folder);
  }
  free(job->uri);
  g_free(job);
}

/* Keep the receiving directory open while the remote read is pending. Only
 * publish a complete file and never replace an existing destination. */
static void download_file(GFile *file, int folder, GCancellable *cancel,
                          GError **error) {
  g_autofree char *name = g_file_get_basename(file);
  if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") ||
      !strcmp(name, "..")) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                        "Invalid remote filename");
    return;
  }
  g_autoptr(GFileInfo) info =
      g_file_query_info(file, "standard::type,standard::is-symlink",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!info) {
    return;
  }
  if (g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_STANDARD_TYPE) !=
          G_FILE_TYPE_REGULAR ||
      g_file_info_get_attribute_boolean(info, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_REGULAR_FILE,
                        "Select a regular file to download");
    return;
  }
  g_autoptr(GFileInputStream) in = g_file_read(file, cancel, error);
  if (!in) {
    return;
  }
  g_autofree char *uuid = g_uuid_string_random();
  g_autofree char *stage = g_strconcat(".zx-download-", uuid, NULL);
  int fd = openat(folder, stage, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0) {
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(errno),
                        g_strerror(errno));
    return;
  }
  int issue = 0;
  char buffer[65536];
  while (!issue) {
    gssize count =
        g_input_stream_read(G_INPUT_STREAM(in), buffer, sizeof buffer, cancel, error);
    if (count <= 0) {
      break;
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
      linkat(folder, stage, folder, name, 0)) {
    issue = errno;
  }
  if (ours) {
    unlinkat(folder, stage, 0);
  }
  if (issue && !*error) {
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                        g_strerror(issue));
  }
}

static void browse_worker(GTask *task, gpointer source, gpointer data,
                          GCancellable *cancel) {
  (void)source;
  NetworkJob *job = data;
  const char *uri = job->uri;
  g_autoptr(GFile) file = g_file_new_for_uri(uri);
  GError *error = NULL;
  gboolean remote = network_kind(uri) == NETWORK_SERVER;
  if (remote) {
    g_autoptr(GMount) mount = g_file_find_enclosing_mount(file, cancel, &error);
    if (!mount) {
      g_task_return_error(task, error);
      return;
    }
    if (job->folder >= 0) {
      download_file(file, job->folder, cancel, &error);
      if (error) {
        g_task_return_error(task, error);
      } else {
        g_task_return_pointer(task, g_ptr_array_new(),
                              (GDestroyNotify)g_ptr_array_unref);
      }
      return;
    }
  }
  const char *attributes = "standard::name,standard::display-name,standard::target-uri,"
                           "standard::type,standard::size,standard::is-symlink";
  g_autoptr(GFileEnumerator) children = g_file_enumerate_children(
      file, attributes, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, &error);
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
        if (g_file_info_get_attribute_boolean(info,
                                              G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) ||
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
        g_ptr_array_add(items, g_object_ref(info));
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
    g_clear_object(&desktop->network);
  }
}

static ZxValue network_request(Desktop *desktop, DesktopCommand op, ZxValue location,
                               ZxValue option) {
  ZxRuntime *r = desktop->runtime;
  if (op == DESKTOP_NETWORK_BROWSE || op == DESKTOP_MOUNTED_BROWSE ||
      op == DESKTOP_DOWNLOAD) {
    if (desktop->network) {
      return status(r, "limit", "Finish the current network search first");
    }
    char *uri = checked_text(r, location, 8192);
    if (network_kind(uri) !=
        (op == DESKTOP_NETWORK_BROWSE ? NETWORK_FOLDER : NETWORK_SERVER)) {
      free(uri);
      return status(r, "invalid", "Expected a network, SMB or DNS-SD browser address");
    }
    NetworkJob *job = g_new0(NetworkJob, 1);
    job->uri = uri;
    job->folder = -1;
    if (op == DESKTOP_DOWNLOAD) {
      char path[ZX_FS_PATH_CAPACITY];
      int issue = fs_decode(r, option, path);
      if (!issue) {
        job->folder = fs_open_rooted(desktop->root, path);
        struct stat st;
        if (job->folder < 0 || fstat(job->folder, &st)) {
          issue = errno;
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
    g_task_set_task_data(desktop->network, job, free_network_job);
    g_task_run_in_thread(desktop->network, browse_worker);
  } else if (!desktop->network) {
    return status(r, "missing", "No active network search");
  } else if (op == DESKTOP_NETWORK_CANCEL) {
    cancel_network(desktop);
    return status(r, "cancelled", "Network search cancelled");
  } else {
    for (int i = 0; i < 16 && g_main_context_pending(NULL); i++) {
      g_main_context_iteration(NULL, FALSE);
    }
  }
  ZxValue reply = status(r, NULL, NULL);
  ZxValue locations = zx_array(r, NULL, 0);
  put(r, reply, "locations", locations);
  gboolean done = g_task_get_completed(desktop->network);
  put(r, reply, "pending", zx_boolean(!done));
  if (done) {
    GError *error = NULL;
    g_autoptr(GPtrArray) items = g_task_propagate_pointer(desktop->network, &error);
    g_clear_object(&desktop->network);
    if (!items) {
      return gio_error(r, error);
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
      put(r, item, "browse",
          zx_boolean(type == G_FILE_TYPE_DIRECTORY ||
                     network_kind(uri) == NETWORK_FOLDER));
      if (type == G_FILE_TYPE_REGULAR) {
        put(r, item, "file", zx_boolean(TRUE));
        put(r, item, "size",
            zx_number((double)g_file_info_get_attribute_uint64(
                info, G_FILE_ATTRIBUTE_STANDARD_SIZE)));
      }
      zx_set(r, locations, zx_number(i), item);
    }
  }
  return reply;
}
