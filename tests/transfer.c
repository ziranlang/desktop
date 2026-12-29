/* Exercise the worker's GIO and descriptor paths without a UI runtime. */
#include "../linux.c"

static gpointer paused_worker(gpointer data) {
  GTask *task = data;
  g_autoptr(GError) error = NULL;
  NetworkJob *job = g_task_get_task_data(task);
  if (transfer_ready_for_io(job, g_task_get_cancellable(task), &error)) {
    record_bytes(job, 1);
  } else {
    g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  }
  g_object_unref(task);
  return NULL;
}

static void test_pause(gboolean stop) {
  Desktop desktop = {0};
  NetworkJob job = {0};
  g_autoptr(GCancellable) cancel = g_cancellable_new();
  desktop.network = g_task_new(NULL, cancel, NULL, NULL);
  g_task_set_task_data(desktop.network, &job, NULL);
  pause_transfer(&job, TRUE);
  GThread *worker =
      g_thread_new("paused", paused_worker, g_object_ref(desktop.network));
  g_usleep(20000);
  g_assert_cmpuint(transferred_bytes(&job), ==, 0);
  if (stop) {
    cancel_network(&desktop);
  } else {
    pause_transfer(&job, FALSE);
  }
  g_thread_join(worker);
  g_assert_cmpuint(transferred_bytes(&job), ==, stop ? 0 : 1);
  g_clear_object(&desktop.network);
}

static void test_replaced_download(int folder, GFile *source, GCancellable *cancel) {
  g_autofree char *path = g_build_filename(g_get_home_dir(), "Downloads", NULL);
  g_autofree char *uri = g_file_get_uri(source);
  g_autoptr(GError) error = NULL;
  const char *name = "version";
  int fd = openat(folder, name, O_CREAT | O_EXCL | O_WRONLY, 0600);
  g_assert_cmpint(fd, >=, 0);
  g_assert_cmpint(write(fd, "old\0file", 8), ==, 8);
  g_assert_cmpint(fchmod(fd, 0640), ==, 0);
  close(fd);
  NetworkJob copy = {.op = DESKTOP_DOWNLOAD,
                     .local = path,
                     .uri = uri,
                     .replace = TRUE,
                     .replaceable = TRUE};
  g_assert_true(version_fits(&copy, VERSION_LIMIT));
  g_assert_false(version_fits(&copy, VERSION_LIMIT + 1));
  g_assert_cmpint(fstatat(folder, name, &copy.previous, AT_SYMLINK_NOFOLLOW), ==, 0);
  download_item(&copy, source, folder, 0, name, cancel, &error);
  g_assert_no_error(error);
  g_assert_nonnull(copy.changes);
  NetworkChange *saved = copy.changes->pdata[0];
  g_assert_nonnull(saved->version);
  NetworkJob undo = {.op = DESKTOP_RESTORE_REPLACEMENT,
                     .fd = folder,
                     .local = path,
                     .uri = uri,
                     .name = "version",
                     .restore = saved->version};
  restore_local_version(&undo, cancel, &error);
  g_assert_no_error(error);
  struct stat st;
  g_assert_cmpint(fstatat(folder, name, &st, AT_SYMLINK_NOFOLLOW), ==, 0);
  g_assert_cmpuint(st.st_mode & 0777, ==, 0640);
  g_assert_cmpint(st.st_mtim.tv_nsec, ==, copy.previous.st_mtim.tv_nsec);
  char data[12];
  fd = openat(folder, name, O_RDONLY | O_NOFOLLOW);
  g_assert_cmpint(read(fd, data, sizeof data), ==, 8);
  g_assert_cmpmem(data, 8, "old\0file", 8);
  close(fd);
  NetworkChange *restored = undo.changes->pdata[0];
  NetworkJob redo = {.op = DESKTOP_RESTORE_REPLACEMENT,
                     .fd = folder,
                     .local = path,
                     .uri = uri,
                     .name = "version",
                     .restore = restored->version};
  g_assert_cmpint(unlinkat(folder, name, 0), ==, 0);
  g_assert_cmpint(symlinkat("file name.txt", folder, name), ==, 0);
  restore_local_version(&redo, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
  g_assert_cmpint(fstatat(folder, name, &st, AT_SYMLINK_NOFOLLOW), ==, 0);
  g_assert_true(S_ISLNK(st.st_mode));
  g_assert_cmpint(unlinkat(folder, name, 0), ==, 0);
  g_ptr_array_unref(undo.changes);
  g_ptr_array_unref(copy.changes);
  g_free(copy.expected);
  g_print("Binary contents, mode, timestamp and replaced symlink guard passed\n");
}

/* A later arrival must not be removed just because an unrelated file at
 * the destination happens to have identical bytes. */
static void test_move_arrivals(void) {
  g_autoptr(GError) error = NULL;
  g_autoptr(GCancellable) cancel = g_cancellable_new();
  g_autoptr(GFile) home = g_file_new_for_path(g_get_home_dir());
  g_autoptr(GFile) source = g_file_get_child(home, "source");
  g_autoptr(GFile) target = g_file_get_child(home, "target");
  g_assert_true(g_file_make_directory(source, cancel, &error));
  g_assert_true(g_file_make_directory(target, cancel, &error));
  g_autoptr(GFile) a = g_file_get_child(source, "later");
  g_autoptr(GFile) b = g_file_get_child(target, "later");
  NetworkJob *job = g_new0(NetworkJob, 1);
  job->fd = job->history_parent = -1;
  start_move_history(job);
  remember_move_folder(job, source, target);
  move_destination(job, target, NULL, NULL, NULL, FALSE);
  g_assert_true(g_file_replace_contents(a, "text", 4, NULL, FALSE, G_FILE_CREATE_NONE,
                                        NULL, cancel, &error));
  g_assert_true(g_file_copy(a, b, G_FILE_COPY_NONE, cancel, NULL, NULL, &error));
  verify_transfer(job, source, target, TRUE, 0, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
  g_clear_error(&error);
  g_assert_false(preflight_move(job->journal, cancel, &error));
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
  g_clear_error(&error);
  g_assert_true(g_file_query_exists(a, cancel));
  g_assert_true(g_file_query_exists(b, cancel));
  /* A partial journal with an unrecorded replacement must not be published. */
  move_destination(job, b, a, "text", NULL, TRUE);
  finish_move_history(job);
  g_assert_true(job->history_incomplete);
  g_assert_null(job->changes);
  free_network_job(job);
}

int main(void) {
  test_move_arrivals();
  test_pause(FALSE);
  test_pause(TRUE);
  g_autoptr(GCancellable) cancel = g_cancellable_new();
  g_autoptr(GFile) root = g_file_new_for_uri(g_getenv("ZX_DAV"));
  g_autoptr(GError) error = NULL;
  mount_browser(root, cancel, &error);
  g_assert_no_error(error);
  g_autoptr(GFile) docs = g_file_get_child(root, "Documents");
  g_autoptr(GFile) text = g_file_get_child(docs, "file name.txt");
  g_autoptr(GFile) copy = g_file_get_child(root, "Copy");
  g_autoptr(GdkPixbuf) pixels = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 768, 192);
  gdk_pixbuf_fill(pixels, 0x225588ff);
  g_autofree char *sample =
      g_build_filename(g_get_home_dir(), "share", "sample.png", NULL);
  g_assert_true(gdk_pixbuf_save(pixels, sample, "png", &error, NULL));
  g_autoptr(GFile) picture = g_file_get_child(root, "sample.png");
  NetworkJob view = {.op = DESKTOP_REMOTE_IMAGE};
  read_preview(&view, picture, cancel, &error);
  g_assert_no_error(error);
  g_assert_cmpint(view.width, ==, 768);
  g_assert_cmpint(view.height, ==, 192);
  g_assert_cmpint(gdk_pixbuf_get_width(view.preview), ==, 512);
  g_assert_cmpint(gdk_pixbuf_get_height(view.preview), ==, 128);
  g_clear_object(&view.preview);
  view.op = DESKTOP_REMOTE_TEXT;
  read_preview(&view, picture, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
  g_clear_error(&error);
  int home = open(g_get_home_dir(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  g_assert_cmpint(home, >=, 0);
  int downloads = fs_open_rooted(home, "/Downloads");
  g_assert_cmpint(downloads, >=, 0);
  NetworkJob progress = {0};
  download_item(&progress, text, downloads, 0, NULL, cancel, &error);
  g_assert_no_error(error);
  g_assert_cmpuint(transferred_bytes(&progress), ==, 11);
  NetworkJob replacement = {.replace = TRUE, .replaceable = TRUE};
  g_assert_cmpint(
      fstatat(downloads, "file name.txt", &replacement.previous, AT_SYMLINK_NOFOLLOW),
      ==, 0);
  g_assert_cmpint(symlinkat("file name.txt", downloads, "link"), ==, 0);
  download_item(&replacement, text, downloads, 0, "link", cancel, &error);
  g_assert_nonnull(error);
  g_clear_error(&error);
  struct stat link_info;
  g_assert_cmpint(fstatat(downloads, "link", &link_info, AT_SYMLINK_NOFOLLOW), ==, 0);
  g_assert_true(S_ISLNK(link_info.st_mode));
  g_autoptr(GFile) shortcut =
      g_file_new_build_filename(g_get_home_dir(), "Downloads", "link", NULL);
  g_autoptr(GFileInfo) metadata = g_file_query_info(
      shortcut, "standard::*", G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, &error);
  g_assert_no_error(error);
  g_assert_true(mounted_link(metadata));
  g_assert_cmpstr(g_file_info_get_symlink_target(metadata), ==, "file name.txt");
  remote_tree(&progress, shortcut, copy, 0, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
  g_clear_error(&error);
  remote_tree(&progress, shortcut, NULL, 0, cancel, &error);
  g_assert_no_error(error);
  g_assert_cmpint(fstatat(downloads, "link", &link_info, AT_SYMLINK_NOFOLLOW), ==, -1);
  g_assert_cmpint(errno, ==, ENOENT);
  g_assert_cmpint(fstatat(downloads, "file name.txt", &link_info, AT_SYMLINK_NOFOLLOW),
                  ==, 0);
  test_replaced_download(downloads, text, cancel);
  close(downloads);
  download_item(&progress, docs, home, 0, NULL, cancel, &error);
  g_assert_no_error(error);
  download_item(&progress, docs, home, 0, NULL, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
  g_clear_error(&error);
  int folder = fs_open_rooted(home, "/Documents");
  g_assert_cmpint(folder, >=, 0);
  upload_item(&progress, folder, root, copy, 0, cancel, &error);
  g_assert_no_error(error);
  upload_item(&progress, folder, root, copy, 0, cancel, &error);
  g_assert_nonnull(error);
  g_clear_error(&error);
  g_assert_cmpuint(transferred_bytes(&progress), ==, 45);
  g_autofree char *docs_uri = g_file_get_uri(docs);
  g_autofree char *base = g_strdup(g_get_home_dir());
  NetworkJob merge = {.op = DESKTOP_DOWNLOAD,
                      .uri = docs_uri,
                      .local = base,
                      .merge = TRUE,
                      .direct = TRUE};
  g_assert_cmpint(mkdirat(home, "Merged", 0700), ==, 0);
  g_assert_cmpint(mkdirat(home, "Merged/Board", 0700), ==, 0);
  g_assert_cmpint(mkdirat(home, "Merged/Board/Keep", 0700), ==, 0);
  download_item(&merge, docs, home, 0, "Merged", cancel, &error);
  g_assert_no_error(error);
  g_assert_cmpint(faccessat(home, "Merged/Board/Keep", F_OK, 0), ==, 0);
  g_assert_cmpint(faccessat(home, "Merged/Board/.hidden", F_OK, 0), ==, 0);
  g_assert_nonnull(merge.changes);
  g_assert_cmpuint(merge.changes->len, ==, 3);
  for (guint i = 0; i < merge.changes->len; i++) {
    NetworkChange *item = merge.changes->pdata[i];
    g_autofree char *name = g_path_get_basename(item->local);
    g_autofree char *parent = g_path_get_dirname(item->local);
    g_assert_true(g_str_has_prefix(parent, base));
    NetworkJob remove = {.op = DESKTOP_REMOVE_DOWNLOAD,
                         .name = name,
                         .digest = item->digest,
                         .history_parent = fs_open_rooted(home, parent + strlen(base))};
    check_download(&remove, cancel, &error);
    close(remove.history_parent);
    g_assert_no_error(error);
    g_assert_false(g_file_test(item->local, G_FILE_TEST_EXISTS));
  }
  g_assert_cmpint(faccessat(home, "Merged/Board/Keep", F_OK, 0), ==, 0);
  g_clear_pointer(&merge.changes, g_ptr_array_unref);
  g_clear_pointer(&merge.expected, g_free);
  merge.op = DESKTOP_UPLOAD;
  g_assert_cmpint(symlinkat("Merged", home, "Redirect"), ==, 0);
  download_item(&merge, docs, home, 0, "Redirect", cancel, &error);
  g_assert_nonnull(error);
  g_clear_error(&error);
  g_autoptr(GFile) merged = g_file_get_child(root, "Merged");
  g_autoptr(GFile) kept = g_file_resolve_relative_path(merged, "Board/Keep");
  g_assert_true(g_file_make_directory_with_parents(kept, cancel, &error));
  upload_item(&merge, folder, root, merged, 0, cancel, &error);
  g_assert_no_error(error);
  g_assert_true(g_file_query_exists(kept, cancel));
  g_assert_nonnull(merge.changes);
  g_assert_cmpuint(merge.changes->len, ==, 3);
  g_clear_pointer(&merge.changes, g_ptr_array_unref);
  verify_transfer(&progress, docs, merged, FALSE, 0, cancel, &error);
  g_assert_no_error(error);
  close(folder);
  g_assert_cmpint(mkdirat(home, "Links", 0700), ==, 0);
  g_assert_cmpint(symlinkat("../Downloads", home, "Links/shortcut"), ==, 0);
  int links = fs_open_rooted(home, "/Links");
  g_autoptr(GFile) blocked = g_file_get_child(root, "Links");
  upload_item(&progress, links, root, blocked, 0, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_TOO_MANY_LINKS);
  g_clear_error(&error);
  close(links);
  g_autoptr(GFile) local =
      g_file_new_build_filename(g_get_home_dir(), "Downloads", "file name.txt", NULL);
  g_assert_true(
      g_file_set_contents(g_file_peek_path(local), "wrong bytes", -1, &error));
  verify_transfer(&progress, text, local, FALSE, 0, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
  g_clear_error(&error);
  verify_transfer(&progress, text, local, TRUE, 0, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
  g_clear_error(&error);
  g_assert_true(g_file_query_exists(text, NULL));
  g_assert_true(
      g_file_set_contents(g_file_peek_path(local), "from WebDAV", -1, &error));
  verify_transfer(&progress, text, local, FALSE, 0, cancel, &error);
  g_assert_no_error(error);
  g_assert_true(g_file_query_exists(text, NULL));
  verify_transfer(&progress, copy, docs, FALSE, 0, cancel, &error);
  g_assert_no_error(error);
  /* WebDAV has no Trash. Exercise the same worker on the fixture's isolated
   * GIO home volume, which does expose access::can-trash. */
  g_autoptr(GFile) home_file = g_file_new_for_path(g_get_home_dir());
  g_autoptr(GFile) disposable = g_file_get_child(home_file, "disposable");
  g_assert_true(
      g_file_set_contents(g_file_peek_path(disposable), "recover", -1, &error));
  g_autofree char *uri = g_file_get_uri(disposable);
  g_autoptr(GFileInfo) before = g_file_query_info(
      disposable, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, &error);
  g_assert_no_error(error);
  g_autofree char *selected = server_revision(uri, before);
  NetworkJob trash = {.op = DESKTOP_REMOTE_TRASH, .uri = uri, .expected = selected};
  // A different file of the same length now occupies the selected path.
  g_assert_true(
      g_file_set_contents(g_file_peek_path(disposable), "changed", -1, &error));
  between_servers(&trash, disposable, home_file, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
  g_clear_error(&error);
  g_assert_true(g_file_query_exists(disposable, NULL));
  g_autoptr(GFileInfo) after = g_file_query_info(
      disposable, REVISION_INFO, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, cancel, &error);
  g_assert_no_error(error);
  g_autofree char *updated = server_revision(uri, after);
  trash.expected = updated;
  between_servers(&trash, disposable, home_file, cancel, &error);
  g_assert_no_error(error);
  g_assert_false(g_file_query_exists(disposable, NULL));
  g_autoptr(GFile) trashed = g_file_new_build_filename(g_get_user_data_dir(), "Trash",
                                                       "files", "disposable", NULL);
  g_assert_true(g_file_query_exists(trashed, NULL));
  g_assert_nonnull(trash.changes);
  NetworkChange *receipt = trash.changes->pdata[0];
  NetworkJob undo = {.op = DESKTOP_REMOTE_RESTORE,
                     .uri = uri,
                     .expected = receipt->revision,
                     .digest = receipt->digest};
  g_assert_true(
      g_file_set_contents(g_file_peek_path(disposable), "occupied", -1, &error));
  between_servers(&undo, disposable, home_file, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
  g_clear_error(&error);
  g_assert_true(g_file_query_exists(trashed, NULL));
  g_assert_true(g_file_delete(disposable, cancel, &error));
  between_servers(&undo, disposable, home_file, cancel, &error);
  g_assert_no_error(error);
  g_assert_true(g_file_query_exists(disposable, NULL));
  g_assert_false(g_file_query_exists(trashed, NULL));
  g_clear_object(&undo.output);
  g_clear_pointer(&trash.changes, g_ptr_array_unref);
  g_print("Guarded GIO Trash restore and conflict retry passed\n");
  g_assert_true(g_file_delete(disposable, cancel, &error));
  g_assert_true(g_file_make_directory(disposable, cancel, &error));
  g_autoptr(GFile) nested = g_file_get_child(disposable, ".hidden");
  g_assert_true(g_file_set_contents(g_file_peek_path(nested), "first", -1, &error));
  trash.expected = NULL;
  between_servers(&trash, disposable, home_file, cancel, &error);
  g_assert_no_error(error);
  g_assert_nonnull(trash.changes);
  receipt = trash.changes->pdata[0];
  undo.expected = receipt->revision;
  undo.digest = receipt->digest;
  g_autoptr(GFile) hidden = g_file_get_child(trashed, ".hidden");
  int edit = open(g_file_peek_path(hidden), O_WRONLY | O_NOFOLLOW);
  g_assert_cmpint(edit, >=, 0);
  g_assert_cmpint(write(edit, "later", 5), ==, 5);
  close(edit);
  between_servers(&undo, disposable, home_file, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_WRONG_ETAG);
  g_clear_error(&error);
  g_assert_false(g_file_query_exists(disposable, NULL));
  g_assert_true(g_file_query_exists(hidden, NULL));
  g_clear_pointer(&trash.changes, g_ptr_array_unref);
  g_print("Changed hidden item in Trash was retained\n");
  g_cancellable_cancel(cancel);
  verify_transfer(&progress, text, local, TRUE, 0, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  g_clear_error(&error);
  g_assert_true(g_file_query_exists(text, NULL));
  download_item(&progress, copy, home, 0, NULL, cancel, &error);
  g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  close(home);
  return 0;
}
