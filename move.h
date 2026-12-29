/* Cross-filesystem moves publish using the ordinary transfer path first.
 * Never remove an entry whose counterpart is absent or differs. */
#define MOVE_INFO                                                                      \
  "standard::type,standard::is-symlink,standard::symlink-target,standard::size,etag::" \
  "value,id::file,time::"                                                              \
  "modified,time::modified-usec"

static GFileInfo *move_info(GFile *file, GCancellable *cancel, GError **error) {
  return g_file_query_info(file, MOVE_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel,
                           error);
}

static void changed_move(GError **error) {
  if (!*error) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                        "Verification failed. Source retained");
  }
}

static gboolean move_unchanged(GFile *file, GFileInfo *before, GCancellable *cancel,
                               GError **error) {
  g_autoptr(GFileInfo) after = move_info(file, cancel, error);
  if (!after) {
    return FALSE;
  }
  const char *keys[] = {
      "standard::type", "standard::is-symlink", "standard::symlink-target",
      "standard::size", "etag::value",          "id::file",
      "time::modified", "time::modified-usec",  NULL};
  for (int i = 0; keys[i]; i++) {
    g_autofree char *a = g_file_info_get_attribute_as_string(before, keys[i]);
    g_autofree char *b = g_file_info_get_attribute_as_string(after, keys[i]);
    if (g_strcmp0(a, b)) {
      changed_move(error);
      return FALSE;
    }
  }
  return TRUE;
}

static gboolean move_compare(GFile *source, GFile *target, GCancellable *cancel,
                             GError **error) {
  g_autoptr(GFileInputStream) a = g_file_read(source, cancel, error);
  if (!a) {
    return FALSE;
  }
  g_autoptr(GFileInputStream) b = g_file_read(target, cancel, error);
  if (!b) {
    return FALSE;
  }
  unsigned char left[32768], right[32768];
  for (;;) {
    gsize n, m;
    if (!g_input_stream_read_all(G_INPUT_STREAM(a), left, sizeof left, &n, cancel,
                                 error) ||
        !g_input_stream_read_all(G_INPUT_STREAM(b), right, sizeof right, &m, cancel,
                                 error)) {
      return FALSE;
    }
    if (n != m || memcmp(left, right, n)) {
      changed_move(error);
      return FALSE;
    }
    if (!n) {
      break;
    }
  }
  return g_input_stream_close(G_INPUT_STREAM(a), cancel, error) &&
         g_input_stream_close(G_INPUT_STREAM(b), cancel, error);
}

/* GVfs 1.57.2 never releases the reply to a WebDAV move, and each
 * mount stops answering once 32 are held. Renames and copies do release theirs,
 * so moves use those wherever they can. Only moves between folders still need
 * the native call. It keeps dates and is atomic for folders, so use it for a
 * few and then copy, check and delete instead. */
#define WEBDAV_MOVES 12
static gint webdav_moves;

static gboolean is_webdav(GFile *file) {
  g_autofree char *scheme = g_file_get_uri_scheme(file);
  return scheme && g_str_has_prefix(scheme, "dav");
}

static gboolean webdav_moves_spent(GFile *file) {
  return is_webdav(file) && g_atomic_int_get(&webdav_moves) >= WEBDAV_MOVES;
}

/* Remove the source only after checking that neither side is unexpected. */
static gboolean server_copy_move(GFile *source, GFile *target, GFileCopyFlags flags,
                                 GCancellable *cancel, GError **error) {
  g_autoptr(GFileInfo) before = move_info(source, cancel, error);
  if (!before || !g_file_copy(source, target, flags & ~G_FILE_COPY_NO_FALLBACK_FOR_MOVE,
                              cancel, NULL, NULL, error)) {
    return FALSE;
  }
  g_autoptr(GFileInfo) copy = move_info(target, cancel, error);
  if (copy && (g_file_info_get_file_type(copy) != g_file_info_get_file_type(before) ||
               g_file_info_get_attribute_uint64(copy, "standard::size") !=
                   g_file_info_get_attribute_uint64(before, "standard::size"))) {
    changed_move(error);
  }
  if (!*error && move_unchanged(source, before, cancel, error) &&
      g_file_delete(source, cancel, error)) {
    return TRUE;
  }
  g_prefix_error(error, "The item was copied but the original remains. ");
  return FALSE;
}

static gboolean server_move(GFile *source, GFile *target, GFileCopyFlags flags,
                            GCancellable *cancel, GError **error) {
  if (is_webdav(source) && is_webdav(target)) {
    g_autoptr(GFile) from = g_file_get_parent(source);
    g_autoptr(GFile) to = g_file_get_parent(target);
    if (from && to && g_file_equal(from, to)) {
      if (flags & G_FILE_COPY_OVERWRITE) {
        return server_copy_move(source, target, flags, cancel, error);
      }
      g_autofree char *name = g_file_get_basename(target);
      g_autoptr(GFile) renamed = g_file_set_display_name(source, name, cancel, error);
      return renamed != NULL;
    }
    if (webdav_moves_spent(source)) {
      return server_copy_move(source, target, flags, cancel, error);
    }
    g_atomic_int_inc(&webdav_moves);
  }
  return g_file_move(source, target, flags, cancel, NULL, NULL, error);
}

/* Keep local name changes relative to a directory opened without following
 * any parent link. Remote entries stay with their mounted GIO backend. */
static int move_local_parent(GFile *file) {
  g_autoptr(GFile) parent = g_file_get_parent(file);
  g_autofree char *path = parent ? g_file_get_path(parent) : NULL;
  int root = open("/", O_DIRECTORY | O_CLOEXEC | O_RDONLY);
  if (root < 0) {
    return -1;
  }
  int fd = fs_open_rooted(root, path);
  int issue = errno;
  close(root);
  errno = issue;
  return fd;
}

static gboolean move_remove(GFile *file, gboolean directory, GCancellable *cancel,
                            GError **error) {
  if (!g_file_is_native(file)) {
    return g_file_delete(file, cancel, error);
  }
  g_autofree char *name = g_file_get_basename(file);
  int folder = move_local_parent(file);
  int issue = folder < 0 ? errno : 0;
  if (folder >= 0) {
    if (g_cancellable_is_cancelled(cancel)) {
      issue = ECANCELED;
    } else if (unlinkat(folder, name, directory ? AT_REMOVEDIR : 0)) {
      issue = errno;
    }
    close(folder);
  }
  if (issue) {
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(issue),
                        g_strerror(issue));
  }
  return !issue;
}

static void verify_transfer(NetworkJob *job, GFile *source, GFile *target,
                            gboolean move, unsigned depth, GCancellable *cancel,
                            GError **error) {
  if (g_cancellable_set_error_if_cancelled(cancel, error)) {
    return;
  }
  g_autoptr(GFileInfo) a =
      job->journal
          ? g_file_query_info(source, MOVE_INFO ",unix::mode",
                              G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error)
          : move_info(source, cancel, error);
  if (!a) {
    return;
  }
  g_autoptr(GFileInfo) b = move_info(target, cancel, error);
  if (!b) {
    return;
  }
  GFileType type = g_file_info_get_file_type(a);
  if (move && job->journal &&
      !move_written_pair(job, source, target, type, cancel, error)) {
    changed_move(error);
    return;
  }
  if (type == G_FILE_TYPE_SYMBOLIC_LINK && type == g_file_info_get_file_type(b) &&
      !g_file_equal(source, target) && g_file_info_get_symlink_target(a) &&
      !g_strcmp0(g_file_info_get_symlink_target(a),
                 g_file_info_get_symlink_target(b))) {
    if (move && move_unchanged(target, b, cancel, error) &&
        move_unchanged(source, a, cancel, error)) {
      if (move_remove(source, type == G_FILE_TYPE_DIRECTORY, cancel, error)) {
        move_source_removed(job, source, target, a);
      }
    }
    return;
  }
  if (type != g_file_info_get_file_type(b) ||
      g_file_info_get_attribute_boolean(a, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) ||
      g_file_info_get_attribute_boolean(b, G_FILE_ATTRIBUTE_STANDARD_IS_SYMLINK) ||
      g_file_equal(source, target)) {
    changed_move(error);
    return;
  }
  if (type == G_FILE_TYPE_REGULAR) {
    if (!move_compare(source, target, cancel, error) ||
        !move_unchanged(target, b, cancel, error) ||
        !move_unchanged(source, a, cancel, error)) {
      return;
    }
  } else if (type == G_FILE_TYPE_DIRECTORY && depth < 128) {
    g_autoptr(GFileEnumerator) children =
        g_file_enumerate_children(source, "standard::name,standard::size",
                                  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!children) {
      return;
    }
    guint retained = job->retained;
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
      if (!parent || !g_file_equal(parent, source) || !name || !*name ||
          strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
        changed_move(error);
        return;
      }
      g_autoptr(GFile) copy = g_file_get_child(target, name);
      if (job->decisions) {
        GFile *key = (job->op == DESKTOP_DOWNLOAD || job->op == DESKTOP_MOVE_TO_LOCAL)
                         ? child
                         : copy;
        const char *choice = g_hash_table_lookup(job->decisions, key);
        if (choice) {
          if (!*choice) {
            job->retained++;
            continue;
          }
          g_clear_object(&copy);
          copy = g_file_get_child(target, choice);
        }
      }
      verify_transfer(job, child, copy, move, depth + 1, cancel, error);
      if (*error) {
        return;
      }
    }
    if (!g_file_enumerator_close(children, cancel, error)) {
      return;
    }
    if (!move) {
      if (move_unchanged(source, a, cancel, error)) {
        move_unchanged(target, b, cancel, error);
      }
      return;
    }
    if (job->retained != retained) {
      return;
    }
    /* Some servers implement recursive DELETE even on nonempty collections. */
    g_autoptr(GFileEnumerator) remaining =
        g_file_enumerate_children(source, "standard::name,standard::size",
                                  G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
    if (!remaining) {
      return;
    }
    GFile *child = NULL;
    if (!g_file_enumerator_iterate(remaining, NULL, &child, cancel, error)) {
      return;
    }
    if (child) {
      changed_move(error);
      return;
    }
    if (!g_file_enumerator_close(remaining, cancel, error)) {
      return;
    }
  } else {
    changed_move(error);
    return;
  }
  if (move && !g_cancellable_set_error_if_cancelled(cancel, error)) {
    if (move_remove(source, type == G_FILE_TYPE_DIRECTORY, cancel, error)) {
      move_source_removed(job, source, target, a);
    }
  }
}
