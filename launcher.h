/* Full-root Linux only. Parse and launch the same bounded snapshot so changes
 * between the confirmation and the action cannot substitute another Exec. */
static ZxValue launcher_request(Desktop *desktop, DesktopCommand op, ZxValue location,
                                ZxValue option) {
  ZxRuntime *r = desktop->runtime;
  char path[ZX_FS_PATH_CAPACITY];
  if (fs_decode(r, location, path) || !g_str_has_suffix(path, ".desktop")) {
    return status(r, "invalid", "Expected a desktop launcher");
  }
  int fd = fs_open_rooted(desktop->root, path);
  if (fd < 0) {
    return io_error(r, errno);
  }
  struct stat st;
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      st.st_size > 262144) {
    close(fd);
    return status(r, "invalid", "Expected a regular launcher up to 256 KiB");
  }
  GError *error = NULL;
  if (op == DESKTOP_EDIT_LAUNCHER) {
    close(fd);
    char *argv[] = {"exo-desktop-item-edit", path, NULL};
    gboolean ok =
        g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &error);
    return ok ? status(r, NULL, NULL) : gio_error(r, error);
  }
  size_t size = (size_t)st.st_size;
  g_autofree char *data = g_malloc(size + 1);
  size_t used = 0;
  while (used <= size) {
    ssize_t n = read(fd, data + used, size + 1 - used);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      break;
    }
    used += (size_t)n;
  }
  close(fd);
  if (used != size || !g_utf8_validate(data, size, NULL)) {
    return status(r, "invalid", "Unreadable or changed launcher");
  }
  data[size] = 0;
  g_autofree char *version =
      g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, size);
  if (op == DESKTOP_RUN_LAUNCHER) {
    g_autofree char *expected = checked_text(r, option, 64);
    if (!expected || strcmp(version, expected)) {
      return status(r, "denied", "The launcher changed. Inspect it again.");
    }
  }
  g_autoptr(GKeyFile) keys = g_key_file_new();
  if (!g_key_file_load_from_data(keys, data, size, G_KEY_FILE_NONE, &error)) {
    return gio_error(r, error);
  }
  g_autofree char *type = g_key_file_get_string(keys, "Desktop Entry", "Type", NULL);
  if (g_strcmp0(type, "Application")) {
    return status(r, "unsupported", "Expected an application launcher");
  }
  g_autoptr(GDesktopAppInfo) info = g_desktop_app_info_new_from_keyfile(keys);
  const char *command = info ? g_app_info_get_commandline(G_APP_INFO(info)) : NULL;
  if (!command || !*command || strlen(command) > 16383) {
    return status(r, "invalid", "Invalid launcher or program not installed");
  }
  if (op == DESKTOP_INSPECT_LAUNCHER) {
    ZxValue reply = status(r, NULL, NULL);
    put(r, reply, "command", zx_utf8(r, command));
    put(r, reply, "version", zx_utf8(r, version));
    /* Labels are optional presentation data. Only use them for protected
     * system launchers or the owner's explicitly executable files. */
    if (!(st.st_mode & (S_IWGRP | S_IWOTH)) &&
        ((st.st_uid == geteuid() && (st.st_mode & S_IXUSR)) ||
         (st.st_uid == 0 &&
          (g_str_has_prefix(path, "/usr/share/applications/") ||
           g_str_has_prefix(path, "/usr/local/share/applications/"))))) {
      const char *name = g_app_info_get_name(G_APP_INFO(info));
      if (name && *name && strlen(name) <= 512 && !strpbrk(name, "\r\n\t")) {
        put(r, reply, "name", zx_utf8(r, name));
        g_autofree char *icon =
            g_key_file_get_string(keys, "Desktop Entry", "Icon", NULL);
        if (icon && *icon && strlen(icon) <= 255 && !strchr(icon, '/')) {
          put(r, reply, "icon", zx_utf8(r, icon));
        }
      }
    }
    return reply;
  }
  return g_app_info_launch(G_APP_INFO(info), NULL, NULL, &error) ? status(r, NULL, NULL)
                                                                 : gio_error(r, error);
}
