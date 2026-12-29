/* GIO Trash has no return handle. Issue a receipt only for a new, unique
 * entry with the original path, filesystem and file ID. Never guess a name,
 * replace a new occupant or turn a failed trash/restore into a copy/delete. */
#define TRASH_INFO                                                                     \
  REVISION_INFO                                                                        \
      ",id::filesystem,standard::target-uri,trash::orig-path,trash::deletion-date"

static char *trash_contents(GFile *file, GCancellable *cancel, GError **error) {
  g_autoptr(GPtrArray) plan = g_ptr_array_new_with_free_func(g_object_unref);
  g_autoptr(GPtrArray) manifest = g_ptr_array_new_with_free_func(g_free);
  NetworkJob scan = {.relative_to = file, .manifest = manifest};
  collect_server_tree(&scan, file, 0, plan, cancel, error);
  return *error ? NULL : output_digest(manifest);
}

static char *trash_revision(GFile *file, GFileInfo *info, GFile *original) {
  const char *path =
      g_file_info_get_attribute_byte_string(info, G_FILE_ATTRIBUTE_TRASH_ORIG_PATH);
  const char *when =
      g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_TRASH_DELETION_DATE);
  const char *target =
      g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI);
  g_autofree char *local = g_file_get_path(original);
  g_autofree char *uri = g_file_get_uri(original);
  if (!path || !when || !target ||
      !g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_ID_FILE) ||
      (g_strcmp0(path, local) && strcmp(path, uri))) {
    return NULL;
  }
  g_autofree char *location = g_file_get_uri(file);
  g_autofree char *revision = server_revision(location, info);
  g_autoptr(GChecksum) sum = g_checksum_new(G_CHECKSUM_SHA256);
  const char *values[] = {uri, target, when, revision};
  for (guint i = 0; i < G_N_ELEMENTS(values); i++) {
    g_checksum_update(sum, (const guchar *)values[i], strlen(values[i]) + 1);
  }
  return g_strdup(g_checksum_get_string(sum));
}

static GFile *find_trashed(GFile *original, GFileInfo *before, const char *expected,
                           GCancellable *cancel, GError **error) {
  g_autoptr(GFile) trash = g_file_new_for_uri("trash:///");
  g_autoptr(GFileEnumerator) entries =
      g_file_enumerate_children(trash, "standard::name," TRASH_INFO,
                                G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, error);
  if (!entries) {
    return NULL;
  }
  g_autoptr(GFile) match = NULL;
  for (guint i = 0; i <= 16384; i++) {
    GFileInfo *info = NULL;
    GFile *item = NULL;
    if (!g_file_enumerator_iterate(entries, &info, &item, cancel, error)) {
      return NULL;
    }
    if (!item) {
      return g_steal_pointer(&match);
    }
    if (before &&
        (g_strcmp0(g_file_info_get_attribute_string(before, G_FILE_ATTRIBUTE_ID_FILE),
                   g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE)))) {
      continue;
    }
    g_autofree char *key = trash_revision(item, info, original);
    if (!key || (expected && strcmp(key, expected))) {
      continue;
    }
    if (match) {
      break;
    }
    match = g_object_ref(item);
  }
  g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                      "Cannot uniquely identify this item in Trash");
  return NULL;
}

static void trash_with_history(NetworkJob *job, GFile *file, GFile *root,
                               GFileInfo *info, GCancellable *cancel, GError **error) {
  g_autoptr(GError) probe = NULL;
  g_autofree char *digest = NULL;
  if (g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_ID_FILE) &&
      g_file_info_has_attribute(info, G_FILE_ATTRIBUTE_ID_FILESYSTEM)) {
    g_autoptr(GFile) old = find_trashed(file, info, NULL, cancel, &probe);
    if (!probe && !old) {
      digest = trash_contents(file, cancel, &probe);
    }
  }
  if (!same_server_entry(file, info, cancel, error) ||
      !g_file_trash(file, cancel, error) || !digest) {
    return;
  }
  g_autoptr(GFile) item = find_trashed(file, info, NULL, cancel, &probe);
  if (!item) {
    return;
  }
  g_autoptr(GFileInfo) after = g_file_query_info(
      item, TRASH_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, NULL);
  if (!after ||
      g_strcmp0(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE),
                g_file_info_get_attribute_string(after, G_FILE_ATTRIBUTE_ID_FILE))) {
    return;
  }
  g_autofree char *revision = trash_revision(item, after, file);
  if (!revision) {
    return;
  }
  // The virtual trash filesystem reports its own ID. Verify the backing
  // item only when it is on this same mount, never another server.
  g_autoptr(GFile) target = g_file_new_for_uri(
      g_file_info_get_attribute_string(after, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI));
  if (!g_file_has_prefix(target, root) || !real_parents(target, root, cancel, &probe)) {
    return;
  }
  g_autoptr(GFileInfo) backing =
      g_file_query_info(target, "id::file,id::filesystem",
                        G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, NULL);
  if (!backing ||
      g_strcmp0(g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILE),
                g_file_info_get_attribute_string(backing, G_FILE_ATTRIBUTE_ID_FILE)) ||
      g_strcmp0(
          g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_ID_FILESYSTEM),
          g_file_info_get_attribute_string(backing, G_FILE_ATTRIBUTE_ID_FILESYSTEM))) {
    return;
  }
  NetworkChange *change = g_new0(NetworkChange, 1);
  change->uri = g_strdup(job->uri);
  change->revision = g_steal_pointer(&revision);
  change->digest = g_steal_pointer(&digest);
  change->previous_mode = -1;
  job->changes = g_ptr_array_new_with_free_func(free_change);
  g_ptr_array_add(job->changes, change);
}

static void restore_trashed(NetworkJob *job, GFile *file, GFile *root,
                            GCancellable *cancel, GError **error) {
  if (!real_parents(file, root, cancel, error) ||
      !remote_available(file, cancel, error)) {
    job->conflict = g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_EXISTS);
    return;
  }
  g_autoptr(GFile) item = find_trashed(file, NULL, job->expected, cancel, error);
  if (*error) {
    return;
  }
  g_autofree char *digest = item ? trash_contents(item, cancel, error) : NULL;
  if (*error) {
    return;
  }
  g_autoptr(GFileInfo) info =
      item ? g_file_query_info(item, TRASH_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS,
                               cancel, error)
           : NULL;
  if (*error) {
    return;
  }
  g_autofree char *revision = info ? trash_revision(item, info, file) : NULL;
  if (g_strcmp0(revision, job->expected) || g_strcmp0(digest, job->digest)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG,
                        "The item in Trash changed or is no longer available");
    return;
  }
  g_autoptr(GFile) backing = g_file_new_for_uri(
      g_file_info_get_attribute_string(info, G_FILE_ATTRIBUTE_STANDARD_TARGET_URI));
  if (real_parents(backing, root, cancel, error) &&
      real_parents(file, root, cancel, error) &&
      g_file_move(item, file,
                  G_FILE_COPY_NO_FALLBACK_FOR_MOVE | G_FILE_COPY_NOFOLLOW_SYMLINKS,
                  cancel, NULL, NULL, error)) {
    job->output = g_object_ref(file);
  }
}
