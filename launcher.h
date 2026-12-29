/* Xfce records the contents the owner approved under this attribute, so a
 * launcher trusted in either file manager is trusted in the other. */
#define LAUNCHER_CHECKSUM "metadata::xfce-exe-checksum"

static gboolean private_file(const struct stat *st) {
  return !(st->st_mode & (S_IWGRP | S_IWOTH)) &&
         (st->st_uid == geteuid() || st->st_uid == 0);
}

static gboolean installed_launcher(const char *path) {
  const char *const *system = g_get_system_data_dirs();
  for (int i = -1; i < 0 || system[i]; i++) {
    const char *base = i < 0 ? g_get_user_data_dir() : system[i];
    g_autofree char *folder = g_build_filename(base, "applications", "", NULL);
    if (g_str_has_prefix(path, folder)) {
      return TRUE;
    }
  }
  return FALSE;
}

static gboolean trusted_launcher(const char *path, const struct stat *st,
                                 const char *version) {
  if (!private_file(st)) {
    return FALSE;
  }
  if (installed_launcher(path)) {
    return TRUE;
  }
  if (!(st->st_mode & S_IXUSR)) {
    return FALSE;
  }
  g_autoptr(GFile) file = g_file_new_for_path(path);
  g_autoptr(GFileInfo) info = g_file_query_info(
      file, LAUNCHER_CHECKSUM, G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
  return info &&
         !g_strcmp0(g_file_info_get_attribute_string(info, LAUNCHER_CHECKSUM), version);
}

static gboolean trust_launcher(const char *path, int fd, const struct stat *st,
                               const char *version, GError **error) {
  g_autoptr(GFile) file = g_file_new_for_path(path);
  if (!g_file_set_attribute_string(file, LAUNCHER_CHECKSUM, version,
                                   G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, error)) {
    return FALSE;
  }
  /* Everyone who can read the launcher can run it. */
  mode_t mode = (st->st_mode & 07777) | ((st->st_mode & 0444) >> 2);
  if (fchmod(fd, mode)) {
    int code = errno;
    g_set_error_literal(error, G_IO_ERROR, g_io_error_from_errno(code),
                        g_strerror(code));
    return FALSE;
  }
  return TRUE;
}

static char *launcher_url(GKeyFile *keys) {
  g_autofree char *url = g_key_file_get_string(keys, "Desktop Entry", "URL", NULL);
  if (!url || strlen(url) > 8192 || strpbrk(url, "\r\n\t")) {
    return NULL;
  }
  if (*url == '/') {
    return g_filename_to_uri(url, NULL, NULL);
  }
  g_autofree char *scheme = g_uri_parse_scheme(url);
  return scheme ? g_steal_pointer(&url) : NULL;
}

/* Full-root Linux only. Parse and launch the same bounded snapshot so changes
 * between the confirmation and the action cannot substitute another Exec. */
static ZxValue open_launcher(ZxRuntime *r, DesktopCommand op, char *path, int fd,
                             ZxValue option) {
  struct stat st;
  if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      st.st_size > 262144) {
    return status(r, "invalid", "Expected a regular launcher up to 256 KiB");
  }
  GError *error = NULL;
  if (op == DESKTOP_EDIT_LAUNCHER) {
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
  if (used != size || !g_utf8_validate(data, size, NULL)) {
    return status(r, "invalid", "Unreadable or changed launcher");
  }
  data[size] = 0;
  g_autofree char *version =
      g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, size);
  gboolean trust = FALSE;
  if (op == DESKTOP_RUN_LAUNCHER) {
    if (option.type == ZX_ARRAY) {
      trust = TRUE;
      option = option.heap->items[0];
    }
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
  g_autofree char *url = NULL;
  g_autoptr(GDesktopAppInfo) info = NULL;
  if (!g_strcmp0(type, "Link")) {
    url = launcher_url(keys);
    if (!url) {
      return status(r, "invalid", "This launcher has no valid address");
    }
  } else if (!g_strcmp0(type, "Application")) {
    info = g_desktop_app_info_new_from_keyfile(keys);
  } else {
    return status(r, "unsupported", "Expected an application or link launcher");
  }
  const char *command =
      url ? url : (info ? g_app_info_get_commandline(G_APP_INFO(info)) : NULL);
  if (!command || !*command || strlen(command) > 16383) {
    return status(r, "invalid", "Invalid launcher or program not installed");
  }
  if (op == DESKTOP_INSPECT_LAUNCHER) {
    ZxValue reply = status(r, NULL, NULL);
    put(r, reply, "command", zx_utf8(r, command));
    put(r, reply, "version", zx_utf8(r, version));
    put(r, reply, "trusted", zx_boolean(trusted_launcher(path, &st, version)));
    if (url) {
      put(r, reply, "url", zx_utf8(r, url));
    }
    /* Labels are optional presentation data. Only use them for protected
     * system launchers or the owner's explicitly executable files. */
    if (!(st.st_mode & (S_IWGRP | S_IWOTH)) &&
        ((st.st_uid == geteuid() && (st.st_mode & S_IXUSR)) ||
         (st.st_uid == 0 &&
          (g_str_has_prefix(path, "/usr/share/applications/") ||
           g_str_has_prefix(path, "/usr/local/share/applications/"))))) {
      g_autofree char *name =
          g_key_file_get_locale_string(keys, "Desktop Entry", "Name", NULL, NULL);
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
  if (trust && !trust_launcher(path, fd, &st, version, &error)) {
    return gio_error(r, error);
  }
  gboolean ok = url ? g_app_info_launch_default_for_uri(url, NULL, &error)
                    : g_app_info_launch(G_APP_INFO(info), NULL, NULL, &error);
  return ok ? status(r, NULL, NULL) : gio_error(r, error);
}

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
  ZxValue result = open_launcher(r, op, path, fd, option);
  close(fd);
  return result;
}
