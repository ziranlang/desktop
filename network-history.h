/* Mounted mutations use the existing GIO worker. The lists below belong to
 * one job. Only the poller turns completed changes into portable values. */
typedef struct {
  char *uri;
  char *revision;
  char *local, *origin, *origin_revision;
  SavedVersion *version;
  int previous_mode;
  char *digest;
} NetworkChange;

static void free_change(gpointer data) {
  NetworkChange *item = data;
  g_free(item->uri);
  g_free(item->revision);
  g_free(item->local);
  g_free(item->origin);
  g_free(item->origin_revision);
  g_clear_pointer(&item->version, release_version);
  g_free(item->digest);
  g_free(item);
}

/* Hash exactly what we wrote, never a later listing of a directory we created.
 * A new arrival must not become part of a future Undo. Sorting fixed-width
 * records makes enumeration order irrelevant and bounds memory per entry. */
static void record_output(NetworkJob *job, GFile *file, const char *kind,
                          const char *content) {
  if (!job->manifest) {
    return;
  }
  g_autofree char *uri = !job->relative_to ? g_file_get_uri(file)
                         : g_file_equal(job->relative_to, file)
                             ? g_strdup(".")
                             : g_file_get_relative_path(job->relative_to, file);
  if (!uri) {
    return;
  }
  g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
  g_checksum_update(sum, (const guchar *)uri, strlen(uri) + 1);
  g_checksum_update(sum, (const guchar *)kind, strlen(kind) + 1);
  g_checksum_update(sum, (const guchar *)content, strlen(content));
  g_ptr_array_add(job->manifest, g_strdup(g_checksum_get_string(sum)));
}

static gint compare_records(gconstpointer a, gconstpointer b) {
  return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static char *output_digest(GPtrArray *manifest) {
  g_ptr_array_sort(manifest, compare_records);
  g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
  for (guint i = 0; i < manifest->len; i++) {
    g_checksum_update(sum, manifest->pdata[i], 64);
  }
  return g_strdup(g_checksum_get_string(sum));
}

static NetworkChange *record_server_change(NetworkJob *job, GFile *file,
                                           GFileInfo *info, int mode) {
  g_autofree char *uri = g_file_get_uri(file);
  if (network_kind(uri) != NETWORK_SERVER) {
    return NULL;
  }
  NetworkChange *change = g_new0(NetworkChange, 1);
  change->uri = g_steal_pointer(&uri);
  change->revision = server_revision(change->uri, info);
  change->previous_mode = mode;
  if (job->manifest) {
    change->digest = output_digest(job->manifest);
  }
  if (!job->changes) {
    job->changes = g_ptr_array_new_with_free_func(free_change);
  }
  g_ptr_array_add(job->changes, change);
  return change;
}

/* In a copy merge each new child of an existing folder owns one manifest.
 * Nested writes join that manifest. Previously existing folders and skipped
 * or overwritten files are never included in an inverse removal. */
static gboolean start_addition(NetworkJob *job) {
  if (!job->merge || job->manifest || (job->changes && job->changes->len >= 16384) ||
      (job->op != DESKTOP_UPLOAD && job->op != DESKTOP_DOWNLOAD &&
       job->op != DESKTOP_REMOTE_COPY)) {
    return FALSE;
  }
  job->manifest = g_ptr_array_new_with_free_func(g_free);
  return TRUE;
}

static void server_addition(NetworkJob *job, GFile *target, GFile *source,
                            GFileInfo *before, GCancellable *cancel) {
  g_autoptr(GFileInfo) info = g_file_query_info(
      target, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, NULL);
  if (info && job->manifest && job->manifest->len && job->manifest->len <= 16384) {
    NetworkChange *change = record_server_change(job, target, info, -1);
    if (change && source) {
      change->origin = g_file_get_uri(source);
      change->origin_revision = server_revision(change->origin, before);
    } else if (change) {
      change->local = g_strdup(job->local);
    }
  }
  g_clear_pointer(&job->manifest, g_ptr_array_unref);
}

enum {
  VERSION_LIMIT = 32 * 1024 * 1024,
  VERSION_BUDGET = 2 * VERSION_LIMIT,
  VERSION_COUNT = 128,
  MOVE_STEP_LIMIT = 32768
};

static void forget_version(Desktop *desktop, SavedVersion *version) {
  if (g_queue_remove(&desktop->versions, version)) {
    desktop->version_bytes -= version->cost;
    if (version->steps) {
      desktop->move_steps -= version->steps->len;
    }
    release_version(version);
  }
}

static void publish_changes(Desktop *desktop, ZxValue reply, NetworkJob *job) {
  ZxRuntime *r = desktop->runtime;
  if (job->history_incomplete) {
    put(r, reply, "historyIncomplete", zx_boolean(TRUE));
  }
  if (job->restore && job->restore->steps && job->applied) {
    /* A retry sees only the unexecuted prefix, even when there was no safe
     * inverse for a completed step. Never reapply a successful mutation. */
    if (job->applied == job->restore->steps->len) {
      forget_version(desktop, job->restore);
    } else {
      g_ptr_array_set_size(job->restore->steps,
                           job->restore->steps->len - job->applied);
      desktop->move_steps -= job->applied;
      gsize released = MIN(job->saved_bytes, job->restore->cost);
      job->restore->cost -= released;
      desktop->version_bytes -= released;
    }
  } else if (job->restore && job->changes) {
    forget_version(desktop, job->restore);
  }
  if (!job->changes) {
    return;
  }
  ZxValue changes = zx_array(r, NULL, 0);
  for (guint i = 0; i < job->changes->len; i++) {
    NetworkChange *change = job->changes->pdata[i];
    ZxValue item = zx_object(r, NULL, NULL, 0);
    put(r, item, "uri", zx_utf8(r, change->uri));
    put(r, item, "revision", zx_utf8(r, change->revision));
    if (change->version) {
      SavedVersion *v = change->version;
      guint steps = v->steps ? v->steps->len : 0;
      while (desktop->move_steps + steps > MOVE_STEP_LIMIT ||
             desktop->version_bytes + v->cost > VERSION_BUDGET ||
             desktop->versions.length >= VERSION_COUNT) {
        forget_version(desktop, g_queue_peek_head(&desktop->versions));
      }
      g_queue_push_tail(&desktop->versions, g_atomic_rc_box_acquire(v));
      desktop->version_bytes += v->cost;
      desktop->move_steps += steps;
      put(r, item, "token", zx_utf8(r, v->token));
    }
    if (change->local) {
      put(r, item, "local", fs_display(r, change->local));
    }
    if (change->origin) {
      put(r, item, "origin", zx_utf8(r, change->origin));
      put(r, item, "originRevision", zx_utf8(r, change->origin_revision));
    }
    if (change->previous_mode >= 0) {
      put(r, item, "previousMode", zx_number(change->previous_mode));
    }
    if (change->digest) {
      put(r, item, "digest", zx_utf8(r, change->digest));
    }
    zx_set(r, changes, zx_number(i), item);
  }
  put(r, reply, "changes", changes);
}

/* A no-follow stat alone protects just the last segment. In particular, a
 * moved folder replaced by a symlink must not redirect a later undo. */
static gboolean real_parents(GFile *file, GFile *root, GCancellable *cancel,
                             GError **error) {
  g_autofree char *path = g_file_get_relative_path(root, file);
  if (!path) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "Select an item below the mount root");
    return FALSE;
  }
  g_auto(GStrv) parts = g_strsplit(path, "/", -1);
  g_autoptr(GFile) current = g_object_ref(root);
  for (guint i = 0; parts[i] && parts[i + 1]; i++) {
    g_autoptr(GFile) child = g_file_get_child(current, parts[i]);
    g_autoptr(GFileInfo) info = move_info(child, cancel, error);
    if (!info) {
      return FALSE;
    }
    if (mounted_link(info) ||
        g_file_info_get_file_type(info) != G_FILE_TYPE_DIRECTORY) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                          "A parent folder changed or is a symbolic link");
      return FALSE;
    }
    g_set_object(&current, child);
  }
  return TRUE;
}

static gboolean same_server_entry(GFile *file, GFileInfo *before, GCancellable *cancel,
                                  GError **error) {
  g_autoptr(GFileInfo) after = g_file_query_info(
      file, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!after) {
    return FALSE;
  }
  g_autofree char *uri = g_file_get_uri(file);
  g_autofree char *a = server_revision(uri, before);
  g_autofree char *b = server_revision(uri, after);
  if (strcmp(a, b)) {
    g_set_error_literal(
        error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
        "The server item changed. Refresh the folder and select it again.");
    return FALSE;
  }
  return TRUE;
}

static void hash_server_file(NetworkJob *job, GFile *file, GCancellable *cancel,
                             GError **error) {
  g_autoptr(GFileInputStream) input = g_file_read(file, cancel, error);
  if (!input) {
    return;
  }
  g_autofree guchar *buffer = g_malloc(65536);
  g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
  for (;;) {
    gssize count =
        g_input_stream_read(G_INPUT_STREAM(input), buffer, 65536, cancel, error);
    if (count < 0) {
      return;
    }
    if (!count) {
      break;
    }
    g_checksum_update(sum, buffer, count);
  }
  record_output(job, file, "file", g_checksum_get_string(sum));
}

/* Plan the whole operation before writing. No link is traversed. Postorder
 * keeps children accessible when removing directory search permission. */
static void collect_server_tree(NetworkJob *job, GFile *file, unsigned depth,
                                GPtrArray *plan, GCancellable *cancel, GError **error) {
  g_autoptr(GFileInfo) info = g_file_query_info(
      file, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!info || (!depth && !selected_revision(job, info, error))) {
    return;
  }
  gboolean removing = job->digest != NULL || job->relative_to;
  GFileType type = g_file_info_get_file_type(info);
  if (mounted_link(info)) {
    if (!removing) {
      if (!depth) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                            "Cannot change permissions on a server link");
      }
      return;
    }
    const char *text = g_file_info_get_symlink_target(info);
    if (!text) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "Cannot verify the server link");
      return;
    }
    record_output(job, file, "link", text);
  } else if (type == G_FILE_TYPE_DIRECTORY && (removing || job->recursive)) {
    if (depth >= 128) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TOO_MANY_LINKS,
                          "Folder nesting limit reached");
      return;
    }
    record_output(job, file, "folder", "");
    g_autoptr(GFileEnumerator) children =
        g_file_enumerate_children(file, "standard::name,standard::size",
                                  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!children) {
      return;
    }
    for (;;) {
      GFile *child = NULL;
      if (!g_file_enumerator_iterate(children, NULL, &child, cancel, error)) {
        return;
      }
      if (!child) {
        break;
      }
      g_autoptr(GFile) parent = g_file_get_parent(child);
      g_autofree char *name = g_file_get_basename(child);
      if (!parent || !g_file_equal(parent, file) || !name || !*name ||
          strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_FILENAME,
                            "Invalid server child location");
        return;
      }
      collect_server_tree(job, child, depth + 1, plan, cancel, error);
      if (*error) {
        return;
      }
    }
    if (!g_file_enumerator_close(children, cancel, error)) {
      return;
    }
  } else if (type == G_FILE_TYPE_REGULAR && removing) {
    hash_server_file(job, file, cancel, error);
    if (*error) {
      return;
    }
  } else if ((type != G_FILE_TYPE_REGULAR && type != G_FILE_TYPE_DIRECTORY) ||
             (!depth && job->recursive)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Select a supported server file or folder");
    return;
  }
  if (!removing && !g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                        "Unix permissions are unavailable");
    return;
  }
  g_autofree char *uri = g_file_get_uri(file);
  if ((!job->relative_to && network_kind(uri) != NETWORK_SERVER) ||
      plan->len >= 16384) {
    g_set_error_literal(
        error, G_IO_ERROR, G_IO_ERROR_FAILED,
        "The server path or selection exceeds the operation limit of 16384 items");
    return;
  }
  g_object_set_data_full(G_OBJECT(info), "file", g_object_ref(file), g_object_unref);
  g_ptr_array_add(plan, g_steal_pointer(&info));
}

/* WebDAV DELETE can remove a whole nonempty collection. Never hand it a
 * folder until we have checked the current type and its actual contents. */
static gboolean empty_server_folder(GFile *file, GCancellable *cancel, GError **error) {
  g_autoptr(GFileInfo) info = move_info(file, cancel, error);
  if (!info) {
    return FALSE;
  }
  if (!mounted_link(info) && g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
    g_autoptr(GFileEnumerator) children =
        g_file_enumerate_children(file, "standard::name,standard::size",
                                  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    GFile *child = NULL;
    if (!children ||
        !g_file_enumerator_iterate(children, NULL, &child, cancel, error)) {
      return FALSE;
    }
    if (!child) {
      return g_file_enumerator_close(children, cancel, error);
    }
  }
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_EMPTY,
                      "The server folder changed or contains other items");
  return FALSE;
}

static void apply_server_mode(NetworkJob *job, GFile *file, GFileInfo *info,
                              GCancellable *cancel, GError **error) {
  GFileType type = g_file_info_get_file_type(info);
  guint32 previous = g_file_info_get_attribute_uint32(info, G_FILE_ATTRIBUTE_UNIX_MODE);
  guint32 mode =
      job->recursive && type == G_FILE_TYPE_REGULAR ? job->file_mode : job->mode;
  guint32 requested = (previous & 07000) | mode;
  if ((previous & 07777) == requested) {
    return;
  }
  if (!g_file_set_attribute_uint32(file, G_FILE_ATTRIBUTE_UNIX_MODE, requested,
                                   G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel,
                                   error)) {
    return;
  }
  g_autoptr(GFileInfo) result = g_file_query_info(
      file, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!result) {
    return;
  }
  if (mounted_link(result) || g_file_info_get_file_type(result) != type ||
      !g_file_info_has_attribute(result, G_FILE_ATTRIBUTE_UNIX_MODE) ||
      (g_file_info_get_attribute_uint32(result, G_FILE_ATTRIBUTE_UNIX_MODE) & 07777) !=
          requested) {
    g_set_error_literal(
        error, G_IO_ERROR, G_IO_ERROR_FAILED,
        "Could not verify the new permissions. Refresh the folder to check them.");
    return;
  }
  record_server_change(job, file, result, previous & 0777);
}

static void check_server_contents(NetworkJob *job, GFile *file, GFile *root,
                                  GCancellable *cancel, GError **error) {
  if (!real_parents(file, root, cancel, error)) {
    return;
  }
  g_autoptr(GPtrArray) plan = g_ptr_array_new_with_free_func(g_object_unref);
  GPtrArray *outputs = job->manifest;
  job->manifest = g_ptr_array_new_with_free_func(g_free);
  collect_server_tree(job, file, 0, plan, cancel, error);
  g_autofree char *digest = output_digest(job->manifest);
  g_ptr_array_unref(job->manifest);
  job->manifest = outputs;
  if (!*error && strcmp(job->digest, digest)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                        "The server contents changed. Source retained.");
  }
}

static void apply_server_tree(NetworkJob *job, GFile *file, GFile *root,
                              GCancellable *cancel, GError **error) {
  gboolean removing = job->op == DESKTOP_REMOTE_UNCREATE;
  if (!real_parents(file, root, cancel, error)) {
    return;
  }
  if (!removing && !supports_permissions(file, cancel)) {
    if (!g_cancellable_set_error_if_cancelled(cancel, error)) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                          "This server cannot change permissions");
    }
    return;
  }
  g_autoptr(GPtrArray) plan = g_ptr_array_new_with_free_func(g_object_unref);
  collect_server_tree(job, file, 0, plan, cancel, error);
  if (*error) {
    return;
  }
  if (removing) {
    g_autofree char *digest = output_digest(job->manifest);
    if (strcmp(job->digest, digest)) {
      g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                          "The server contents changed. Nothing was removed.");
      return;
    }
  }
  for (guint i = 0; i < plan->len; i++) {
    GFileInfo *info = plan->pdata[i];
    GFile *item = g_object_get_data(G_OBJECT(info), "file");
    if (g_cancellable_set_error_if_cancelled(cancel, error)) {
      return;
    }
    if (!g_file_equal(file, item) && !real_parents(item, root, cancel, error)) {
      return;
    }
    if (removing && g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY &&
        !mounted_link(info)) {
      if (!empty_server_folder(item, cancel, error)) {
        return;
      }
    } else if (!same_server_entry(item, info, cancel, error)) {
      return;
    }
    if (removing) {
      g_file_delete(item, cancel, error);
    } else {
      apply_server_mode(job, item, info, cancel, error);
    }
    if (*error) {
      return;
    }
  }
}
