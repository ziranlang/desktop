/* A merge can leave copies, moved items and untouched names in the same
 * directory. Keep one inverse per completed mutation. Source removals come
 * last, so replay recreates the source before undoing destination writes. */
typedef enum { MOVE_MKDIR, MOVE_RMDIR, MOVE_COPY, MOVE_UNLINK, MOVE_SWAP } MoveAction;

typedef struct {
  MoveAction action;
  GFile *file, *peer;
  char *stamp, *digest, *link, *peer_digest;
  int mode;
  SavedVersion *prior;
} MoveStep;

static void free_move_step(gpointer data) {
  MoveStep *step = data;
  g_clear_object(&step->file);
  g_clear_object(&step->peer);
  g_clear_pointer(&step->prior, release_version);
  g_free(step->stamp);
  g_free(step->digest);
  g_free(step->link);
  g_free(step->peer_digest);
  g_free(step);
}

static gboolean tracks_move(const NetworkJob *job) {
  return job->op == DESKTOP_RESTORE_MOVE ||
         ((job->merge || job->replace) &&
          (job->op == DESKTOP_REMOTE_MOVE || job->op == DESKTOP_MOVE_TO_LOCAL ||
           job->op == DESKTOP_MOVE_TO_SERVER));
}

static void start_move_history(NetworkJob *job) {
  job->journal = g_ptr_array_new_with_free_func(free_move_step);
  job->written = g_hash_table_new(g_file_hash, (GEqualFunc)g_file_equal);
  job->move_folders = g_hash_table_new_full(g_file_hash, (GEqualFunc)g_file_equal,
                                            g_object_unref, g_object_unref);
}

static void remember_move_folder(NetworkJob *job, GFile *source, GFile *target) {
  if (g_hash_table_size(job->move_folders) < MOVE_STEP_LIMIT) {
    g_hash_table_insert(job->move_folders, g_object_ref(source), g_object_ref(target));
  } else {
    job->history_incomplete = TRUE;
  }
}

static GFileInfo *move_metadata(GFile *file, GCancellable *cancel, GError **error) {
  return g_file_query_info(file, REVISION_INFO ",time::changed,time::changed-nsec",
                           G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
}

/* Children legitimately change their directory's timestamps. Never use a
 * directory timestamp as permission to delete its contents. */
static char *move_stamp(GFile *file, GFileInfo *info) {
  g_autofree char *uri = g_file_get_uri(file);
  g_autofree char *id =
      g_file_info_get_attribute_as_string(info, G_FILE_ATTRIBUTE_ID_FILE);
  if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
    return g_strconcat(uri, "\n", id ? id : "", NULL);
  }
  g_autofree char *revision = server_revision(uri, info);
  g_autofree char *ctime = g_file_info_get_attribute_as_string(info, "time::changed");
  g_autofree char *nsec =
      g_file_info_get_attribute_as_string(info, "time::changed-nsec");
  return g_strconcat(revision, ":", ctime ? ctime : "", ":", nsec ? nsec : "", NULL);
}

static int move_mode(GFileInfo *info) {
  return g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_UNIX_MODE)
             ? (int)(g_file_info_get_attribute_uint32(info,
                                                      G_FILE_ATTRIBUTE_UNIX_MODE) &
                     0777)
             : -1;
}

static MoveStep *append_move_step(NetworkJob *job, MoveAction action, GFile *file,
                                  GFile *peer, const char *digest, const char *link,
                                  int mode, SavedVersion *prior) {
  MoveStep *step = g_new0(MoveStep, 1);
  step->action = action;
  step->file = g_object_ref(file);
  step->peer = peer ? g_object_ref(peer) : NULL;
  step->digest = g_strdup(digest);
  step->link = g_strdup(link);
  step->mode = mode;
  step->prior = prior ? g_atomic_rc_box_acquire(prior) : NULL;
  g_ptr_array_add(job->journal, step);
  return step;
}

static void move_destination(NetworkJob *job, GFile *file, GFile *source,
                             const char *digest, const char *link, gboolean replaced) {
  if (!job->journal) {
    return;
  }
  g_autoptr(SavedVersion) old = g_steal_pointer(&job->displaced);
  if (replaced && !old) {
    job->history_incomplete = TRUE;
  }
  if (job->journal->len >= MOVE_STEP_LIMIT) {
    job->history_incomplete = TRUE;
    return;
  }
  g_autoptr(GFileInfo) info = move_metadata(file, NULL, NULL);
  if (!info || (link && g_strcmp0(link, g_file_info_get_symlink_target(info))) ||
      (!link && (mounted_link(info) ||
                 g_file_info_get_file_type(info) !=
                     (digest ? G_FILE_TYPE_REGULAR : G_FILE_TYPE_DIRECTORY)))) {
    job->history_incomplete = TRUE;
    return;
  }
  MoveAction action = old ? MOVE_SWAP : source ? MOVE_UNLINK : MOVE_RMDIR;
  MoveStep *step =
      append_move_step(job, action, file, source, digest, link, move_mode(info), old);
  step->stamp = move_stamp(file, info);
  if (old) {
    step->peer_digest = g_strdup(digest);
  }
  g_hash_table_insert(job->written, step->file, step);
}

/* Called only after a successful unlink. A failed verification or removal
 * leaves its copy inverse in the journal and does not invent a source loss. */
static void move_source_removed(NetworkJob *job, GFile *source, GFile *target,
                                GFileInfo *info) {
  if (!job->journal) {
    return;
  }
  if (job->journal->len >= MOVE_STEP_LIMIT) {
    job->history_incomplete = TRUE;
    return;
  }
  if (g_file_info_get_file_type(info) == G_FILE_TYPE_DIRECTORY) {
    append_move_step(job, MOVE_MKDIR, source, NULL, NULL, NULL, move_mode(info), NULL);
    return;
  }
  MoveStep *written = g_hash_table_lookup(job->written, target);
  if (!written || !written->peer || !g_file_equal(source, written->peer)) {
    job->history_incomplete = TRUE;
    return;
  }
  MoveStep *step = append_move_step(job, MOVE_COPY, source, target, written->digest,
                                    written->link, move_mode(info), NULL);
  step->stamp = g_strdup(written->stamp);
}

static void finish_move_history(NetworkJob *job) {
  /* A missing source-restoration step must never leave behind a token that
   * could remove or replace the only remaining copy. */
  if (!job->journal || !job->journal->len || job->history_incomplete) {
    return;
  }
  SavedVersion *v = g_atomic_rc_box_new0(SavedVersion);
  v->steps = g_steal_pointer(&job->journal);
  v->token = g_uuid_string_random();
  v->uri = g_strdup(job->uri);
  v->cost = job->saved_bytes;
  NetworkChange *change = g_new0(NetworkChange, 1);
  change->uri = g_strdup(v->uri);
  change->revision = g_compute_checksum_for_string(G_CHECKSUM_SHA256, v->token, -1);
  change->previous_mode = -1;
  change->version = v;
  job->changes = g_ptr_array_new_with_free_func(free_change);
  g_ptr_array_add(job->changes, change);
}

static gboolean move_conflict(GError **error) {
  if (!*error) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                        "A moved item changed. Check both folders and retry.");
  }
  return FALSE;
}

static gboolean move_parents(GFile *file, GCancellable *cancel, GError **error) {
  g_autoptr(GFile) root = NULL;
  if (g_file_is_native(file)) {
    root = g_file_new_for_path("/");
  } else {
    g_autoptr(GMount) mount = g_file_find_enclosing_mount(file, cancel, error);
    if (!mount) {
      return FALSE;
    }
    root = g_mount_get_root(mount);
  }
  return real_parents(file, root, cancel, error);
}

static char *move_file_digest(GFile *file, GCancellable *cancel, GError **error) {
  g_autoptr(GFileInputStream) in = g_file_read(file, cancel, error);
  if (!in) {
    return NULL;
  }
  g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
  g_autofree guchar *buf = g_malloc(65536);
  for (;;) {
    gssize n = g_input_stream_read(G_INPUT_STREAM(in), buf, 65536, cancel, error);
    if (n < 0) {
      return NULL;
    }
    if (!n) {
      break;
    }
    g_checksum_update(sum, buf, n);
  }
  return g_input_stream_close(G_INPUT_STREAM(in), cancel, error)
             ? g_strdup(g_checksum_get_string(sum))
             : NULL;
}

static gboolean move_matches(MoveStep *step, GFile *file, gboolean identity,
                             GCancellable *cancel, GError **error) {
  if (!move_parents(file, cancel, error)) {
    return FALSE;
  }
  g_autoptr(GFileInfo) info = move_metadata(file, cancel, error);
  if (!info) {
    return FALSE;
  }
  g_autofree char *stamp = move_stamp(file, info);
  if (identity && g_strcmp0(stamp, step->stamp)) {
    return move_conflict(error);
  }
  if (step->link) {
    return (mounted_link(info) &&
            !g_strcmp0(step->link, g_file_info_get_symlink_target(info))) ||
           move_conflict(error);
  }
  if (mounted_link(info) || g_file_info_get_file_type(info) != G_FILE_TYPE_REGULAR) {
    return move_conflict(error);
  }
  g_autofree char *digest = move_file_digest(file, cancel, error);
  return (digest && !g_strcmp0(step->digest, digest) &&
          same_server_entry(file, info, cancel, error)) ||
         move_conflict(error);
}

/* A retry after a partially completed undo may have just the swap left.
 * Recheck the restored source before replacing the only other copy. */
static gboolean swap_peer_matches(MoveStep *step, GCancellable *cancel,
                                  GError **error) {
  MoveStep expected = {.digest = step->peer_digest};
  return move_matches(&expected, step->peer, FALSE, cancel, error);
}

/* Enumeration happens twice. A new source child with the same contents as
 * an existing destination is not evidence that this worker copied it. */
static gboolean move_written_pair(NetworkJob *job, GFile *source, GFile *target,
                                  GFileType type, GCancellable *cancel,
                                  GError **error) {
  if (type == G_FILE_TYPE_DIRECTORY) {
    GFile *folder = g_hash_table_lookup(job->move_folders, source);
    return folder && g_file_equal(target, folder);
  }
  MoveStep *written = g_hash_table_lookup(job->written, target);
  return written && written->peer && g_file_equal(source, written->peer) &&
         move_matches(written, target, TRUE, cancel, error);
}

/* For a newly created folder, enumerate all children even on WebDAV, where
 * deleting a nonempty collection could recursively remove later arrivals. */
static gboolean move_directory_matches(MoveStep *step, GHashTable *removing,
                                       GCancellable *cancel, GError **error) {
  if (!move_parents(step->file, cancel, error)) {
    return FALSE;
  }
  g_autoptr(GFileInfo) info = move_metadata(step->file, cancel, error);
  if (!info || mounted_link(info) ||
      g_file_info_get_file_type(info) != G_FILE_TYPE_DIRECTORY) {
    return move_conflict(error);
  }
  g_autofree char *stamp = move_stamp(step->file, info);
  if (g_strcmp0(step->stamp, stamp) || step->mode != move_mode(info)) {
    return move_conflict(error);
  }
  g_autoptr(GFileEnumerator) entries =
      g_file_enumerate_children(step->file, "standard::name,standard::size",
                                G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!entries) {
    return FALSE;
  }
  for (;;) {
    GFile *child = NULL;
    if (!g_file_enumerator_iterate(entries, NULL, &child, cancel, error)) {
      return FALSE;
    }
    if (!child) {
      return g_file_enumerator_close(entries, cancel, error);
    }
    if (!removing || !g_hash_table_contains(removing, child)) {
      return move_conflict(error);
    }
  }
}

static gboolean remote_available(GFile *target, GCancellable *cancel, GError **error);

/* Validate the whole batch before the first write. A missing ancestor is safe
 * only when a preceding, exclusive mkdir is part of this exact replay. */
static gboolean preflight_move(GPtrArray *steps, GCancellable *cancel, GError **error) {
  g_autoptr(GHashTable) creating =
      g_hash_table_new(g_file_hash, (GEqualFunc)g_file_equal);
  g_autoptr(GHashTable) removing =
      g_hash_table_new(g_file_hash, (GEqualFunc)g_file_equal);
  for (guint i = steps->len; i; --i) {
    MoveStep *step = steps->pdata[i - 1];
    if (step->action == MOVE_COPY || step->action == MOVE_MKDIR) {
      g_autoptr(GFile) parent = g_file_get_parent(step->file);
      if (!parent || (!g_hash_table_contains(creating, parent) &&
                      (!move_parents(step->file, cancel, error) ||
                       !remote_available(step->file, cancel, error)))) {
        return move_conflict(error);
      }
      if (step->action == MOVE_COPY &&
          !move_matches(step, step->peer, TRUE, cancel, error)) {
        return FALSE;
      }
      g_hash_table_add(creating, step->file);
    } else if (step->action == MOVE_RMDIR) {
      if (!move_directory_matches(step, removing, cancel, error)) {
        return FALSE;
      }
      g_hash_table_add(removing, step->file);
    } else {
      if (!move_matches(step, step->file, TRUE, cancel, error)) {
        return FALSE;
      }
      if (step->action == MOVE_UNLINK) {
        if (!g_hash_table_contains(creating, step->peer) &&
            !move_matches(step, step->peer, FALSE, cancel, error)) {
          return FALSE;
        }
        g_hash_table_add(removing, step->file);
      } else {
        if (!g_hash_table_contains(creating, step->peer) &&
            !swap_peer_matches(step, cancel, error)) {
          return FALSE;
        }
        /* A swap on Redo restores the moved bytes before source removal. */
        g_hash_table_add(creating, step->file);
      }
    }
  }
  return TRUE;
}

static gboolean set_move_mode(GFile *file, int mode, GCancellable *cancel,
                              GError **error) {
  return mode < 0 || g_file_set_attribute_uint32(file, G_FILE_ATTRIBUTE_UNIX_MODE, mode,
                                                 G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                                                 cancel, error);
}

/* GIO's local move checks for an existing name and then calls rename(),
 * which can overwrite a racing arrival. Publish relative to the opened
 * directory and require an unused final name in the same system call. */
static gboolean publish_move_copy(GFile *stage, GFile *file, GCancellable *cancel,
                                  GError **error) {
  if (!g_file_is_native(file)) {
    return g_file_move(stage, file,
                       G_FILE_COPY_NO_FALLBACK_FOR_MOVE | G_FILE_COPY_NOFOLLOW_SYMLINKS,
                       cancel, NULL, NULL, error);
  }
  g_autofree char *from = g_file_get_basename(stage);
  g_autofree char *to = g_file_get_basename(file);
  int folder = move_local_parent(file);
  int issue = folder < 0 ? errno : 0;
  if (folder >= 0) {
    if (g_cancellable_is_cancelled(cancel)) {
      issue = ECANCELED;
    } else if (renameat2(folder, from, folder, to, RENAME_NOREPLACE)) {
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

/* Stream into an exclusive sibling. Never publish a partial copy or overwrite
 * something which appeared between preflight and the final native rename. */
static gboolean replay_move_copy(MoveStep *step, GCancellable *cancel, GError **error) {
  if (!move_matches(step, step->peer, TRUE, cancel, error)) {
    return FALSE;
  }
  if (step->link) {
    return g_file_make_symbolic_link(step->file, step->link, cancel, error);
  }
  g_autoptr(GFile) parent = g_file_get_parent(step->file);
  g_autofree char *uuid = g_uuid_string_random();
  g_autofree char *name = g_strconcat(".zx-move-", uuid, NULL);
  g_autoptr(GFile) stage = g_file_get_child(parent, name);
  g_autoptr(GFileInputStream) input = g_file_read(step->peer, cancel, error);
  if (!input) {
    return FALSE;
  }
  g_autoptr(GFileOutputStream) out =
      g_file_create(stage, G_FILE_CREATE_PRIVATE, cancel, error);
  if (!out) {
    return FALSE;
  }
  if (g_output_stream_splice(G_OUTPUT_STREAM(out), G_INPUT_STREAM(input),
                             G_OUTPUT_STREAM_SPLICE_CLOSE_SOURCE |
                                 G_OUTPUT_STREAM_SPLICE_CLOSE_TARGET,
                             cancel, error) < 0 ||
      !move_matches(step, stage, FALSE, cancel, error) ||
      !set_move_mode(stage, step->mode, cancel, error) ||
      !move_parents(step->file, cancel, error) ||
      !remote_available(step->file, cancel, error) ||
      !publish_move_copy(stage, step->file, cancel, error)) {
    move_remove(stage, FALSE, NULL, NULL);
    return FALSE;
  }
  return TRUE;
}

static gboolean replay_move_swap(NetworkJob *job, MoveStep *step, GCancellable *cancel,
                                 GError **error) {
  if (!swap_peer_matches(step, cancel, error)) {
    return FALSE;
  }
  SavedVersion *prior = step->prior;
  NetworkJob swap = {.op = DESKTOP_RESTORE_REPLACEMENT,
                     .uri = prior->uri,
                     .restore = prior,
                     .fd = -1,
                     .history_parent = -1};
  if (prior->local) {
    g_autofree char *path = g_path_get_dirname(prior->local);
    g_autofree char *name = g_path_get_basename(prior->local);
    int root = open("/", O_DIRECTORY | O_CLOEXEC | O_RDONLY);
    if (root >= 0) {
      swap.fd = fs_open_rooted(root, path);
      close(root);
    }
    if (swap.fd < 0) {
      return move_conflict(error);
    }
    swap.name = name;
    swap.local = path;
    restore_local_version(&swap, cancel, error);
    close(swap.fd);
  } else {
    restore_server_version(&swap, step->file, cancel, error);
  }
  if (*error) {
    return FALSE;
  }
  if (!swap.changes) {
    job->history_incomplete = TRUE;
    return TRUE;
  }
  NetworkChange *reverse = swap.changes->pdata[0];
  job->displaced = g_atomic_rc_box_acquire(reverse->version);
  job->saved_bytes += reverse->version->cost;
  move_destination(job, step->file, step->peer, reverse->version->digest, NULL, TRUE);
  MoveStep *saved = g_hash_table_lookup(job->written, step->file);
  if (saved) {
    g_free(saved->peer_digest);
    saved->peer_digest = g_strdup(step->peer_digest);
  }
  g_ptr_array_unref(swap.changes);
  return TRUE;
}

static gboolean replay_move_step(NetworkJob *job, MoveStep *step, GCancellable *cancel,
                                 GError **error) {
  GFile *file = step->file;
  if (!move_parents(file, cancel, error)) {
    return FALSE;
  }
  switch (step->action) {
  case MOVE_MKDIR:
    if (!g_file_make_directory(file, cancel, error)) {
      return FALSE;
    }
    set_move_mode(file, step->mode, cancel, error);
    move_destination(job, file, NULL, NULL, NULL, FALSE);
    return TRUE;
  case MOVE_RMDIR:
    if (!move_directory_matches(step, NULL, cancel, error) ||
        !move_remove(file, TRUE, cancel, error)) {
      return FALSE;
    }
    append_move_step(job, MOVE_MKDIR, file, NULL, NULL, NULL, step->mode, NULL);
    return TRUE;
  case MOVE_COPY:
    if (!replay_move_copy(step, cancel, error)) {
      return FALSE;
    }
    move_destination(job, file, step->peer, step->digest, step->link, FALSE);
    return TRUE;
  case MOVE_UNLINK: {
    if (!move_matches(step, step->peer, FALSE, cancel, error) ||
        !move_matches(step, file, TRUE, cancel, error)) {
      return FALSE;
    }
    g_autoptr(GFileInfo) peer = move_metadata(step->peer, cancel, error);
    if (!peer || !move_remove(file, FALSE, cancel, error)) {
      return FALSE;
    }
    MoveStep *copy = append_move_step(job, MOVE_COPY, file, step->peer, step->digest,
                                      step->link, step->mode, NULL);
    copy->stamp = move_stamp(step->peer, peer);
    return TRUE;
  }
  case MOVE_SWAP:
    return replay_move_swap(job, step, cancel, error);
  }
  return move_conflict(error);
}

static void replay_move(NetworkJob *job, GCancellable *cancel, GError **error) {
  GPtrArray *steps = job->restore->steps;
  if (!preflight_move(steps, cancel, error)) {
    return;
  }
  start_move_history(job);
  for (guint i = steps->len; i && !*error; --i) {
    if (!replay_move_step(job, steps->pdata[i - 1], cancel, error)) {
      break;
    }
    job->applied++;
  }
  finish_move_history(job);
}
