#define _GNU_SOURCE 1
#include "commands.h"
#include "services.h"
#include "../namespace/path-codec.h"
#include <errno.h>
#include <fcntl.h>
#include <gio/gdesktopappinfo.h>
#include <gtk/gtk.h>
#include <math.h>
#include <X11/Xlib.h>
#include <X11/extensions/scrnsaver.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include "window-group.h"

enum { ARTWORK_LIMIT = 64 * 1024 * 1024, HANDLER_LIMIT = 512, VOLUME_LIMIT = 256 };

typedef struct {
  DesktopCommand op;
  GCancellable *cancel;
  GError *error;
  char *path, *uri;
  gboolean done, detached;
} DeviceOperation;

typedef struct {
  struct ExtensionSession *extensions;
  DeviceOperation *job;
  GTask *network;
  GQueue versions;
  gsize version_bytes;
  guint move_steps;
  struct FileManager *manager;
  struct VolumeManager *volume_manager;
  WindowGroup *windows;
  gboolean full_root;
  ZxRuntime *runtime;
  int root;
  GVolumeMonitor *monitor;
  unsigned revision;
  GHashTable *images;
  int base, serial;
  size_t allocated;
  Display *activity_display;
  XScreenSaverInfo *activity_info;
} Desktop;

static const char *activity_error(Desktop *desktop) {
  /* Xwayland idle is not session-wide Wayland idle. */
  const char *wayland = getenv("WAYLAND_DISPLAY");
  const char *session = getenv("XDG_SESSION_TYPE");
  if ((wayland && *wayland) || (session && !strcmp(session, "wayland"))) {
    return "unsupported";
  }
  if (!desktop->activity_display) {
    desktop->activity_display = XOpenDisplay(NULL);
  }
  if (!desktop->activity_display) {
    return "unavailable";
  }
  int event, error;
  if (!XScreenSaverQueryExtension(desktop->activity_display, &event, &error)) {
    return "unsupported";
  }
  struct timespec time;
  if (clock_gettime(CLOCK_BOOTTIME, &time) || clock_gettime(CLOCK_MONOTONIC, &time)) {
    return "unavailable";
  }
  return NULL;
}

static void put(ZxRuntime *r, ZxValue result, const char *key, ZxValue value) {
  zx_set(r, result, zx_utf8(r, key), value);
}

static ZxValue status(ZxRuntime *r, const char *error, const char *message) {
  ZxValue result = zx_object(r, NULL, NULL, 0);
  put(r, result, "ok", zx_boolean(!error));
  if (error) {
    put(r, result, "error", zx_utf8(r, error));
    put(r, result, "message", zx_utf8(r, message));
  }
  return result;
}

static ZxValue activity(Desktop *desktop) {
  ZxRuntime *r = desktop->runtime;
  const char *error = activity_error(desktop);
  if (error) {
    return status(r, error, "Session-wide desktop idle time is unavailable");
  }
  if (!desktop->activity_info) {
    desktop->activity_info = XScreenSaverAllocInfo();
  }
  struct timespec time, awake;
  if (!desktop->activity_info ||
      !XScreenSaverQueryInfo(desktop->activity_display,
                             DefaultRootWindow(desktop->activity_display),
                             desktop->activity_info) ||
      clock_gettime(CLOCK_BOOTTIME, &time) || clock_gettime(CLOCK_MONOTONIC, &awake)) {
    return status(r, "unavailable", "Could not sample desktop idle time");
  }
  ZxValue result = status(r, NULL, NULL);
  put(r, result, "idleMs", zx_number((double)desktop->activity_info->idle));
  put(r, result, "elapsedMs",
      zx_number((double)time.tv_sec * 1000 + time.tv_nsec / 1000000));
  put(r, result, "awakeMs",
      zx_number((double)awake.tv_sec * 1000 + awake.tv_nsec / 1000000));
  return result;
}

static ZxValue io_error(ZxRuntime *r, int code) {
  const char *name = "io";
  if (code == EINVAL || code == ENAMETOOLONG) {
    name = "invalid";
  }
  if (code == EACCES || code == EPERM || code == ELOOP || code == ENOTDIR) {
    name = "denied";
  }
  if (code == ENOENT) {
    name = "missing";
  }
  return status(r, name, g_strerror(code));
}

static ZxValue gio_error(ZxRuntime *r, GError *error) {
  const char *code = "io";
  if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
    code = "unsupported";
  }
  if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED)) {
    code = "denied";
  }
  if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
    code = "cancelled";
  }
  if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
    code = "missing";
  }
  ZxValue result = status(r, code, error ? error->message : "Desktop operation failed");
  g_clear_error(&error);
  return result;
}

static char *checked_text(ZxRuntime *r, ZxValue value, size_t limit) {
  if (value.type != ZX_STRING || !value.heap->length || value.heap->length > limit) {
    return NULL;
  }
  size_t size;
  char *text = zx_to_utf8_bytes(r, value, &size);
  if (size > limit || memchr(text, 0, size)) {
    free(text);
    return NULL;
  }
  return text;
}

/* Programs without a window have no scale. */
__attribute__((weak)) double platform_display_scale(void);

static gboolean toolkit(void) {
  if (gdk_display_get_default()) {
    return TRUE;
  }
  static gboolean attempted;
  if (attempted) {
    return FALSE;
  }
  attempted = TRUE;
  gtk_disable_setlocale();
  return gtk_init_check(NULL, NULL);
}

static ZxValue handler(ZxRuntime *r, GAppInfo *app) {
  ZxValue item = zx_object(r, NULL, NULL, 0);
  put(r, item, "id", zx_utf8(r, g_app_info_get_id(app)));
  put(r, item, "name", zx_utf8(r, g_app_info_get_display_name(app)));
  return item;
}

static ZxValue handlers(ZxRuntime *r, const char *mime, gboolean link) {
  GList *apps = g_app_info_get_all_for_type(mime);
  GAppInfo *def = g_app_info_get_default_for_type(mime, link);
  const char *id = def ? g_app_info_get_id(def) : NULL;
  ZxValue result = status(r, NULL, NULL);
  ZxValue list = zx_array(r, NULL, 0);
  size_t n = 0;
  for (GList *it = apps; it; it = it->next) {
    GAppInfo *app = it->data;
    if (!g_app_info_get_id(app) || (link && !g_app_info_supports_uris(app))) {
      continue;
    }
    if (n == HANDLER_LIMIT) {
      break;
    }
    zx_set(r, list, zx_number(n++), handler(r, app));
  }
  put(r, result, "mime", zx_utf8(r, mime));
  put(r, result, "defaultHandler", zx_utf8(r, id ? id : ""));
  put(r, result, "handlers", list);
  g_clear_object(&def);
  g_list_free_full(apps, g_object_unref);
  return result;
}

#include "chooser.h"

static void remember_file(GFile *file, const char *mime, GAppInfo *app) {
  if (!toolkit()) {
    return;
  }
  gboolean enabled = FALSE;
  g_object_get(gtk_settings_get_default(), "gtk-recent-files-enabled", &enabled, NULL);
  const char *name = g_app_info_get_name(app);
  const char *exec = g_app_info_get_commandline(app);
  if (!enabled || !name || !exec) {
    return;
  }
  GtkRecentManager *manager = gtk_recent_manager_get_default();
  char *uri = g_file_get_uri(file);
  GtkRecentInfo *prior = gtk_recent_manager_lookup_item(manager, uri, NULL);
  if (!prior || !gtk_recent_info_get_private_hint(prior)) {
    GtkRecentData entry = {
        .mime_type = (char *)mime, .app_name = (char *)name, .app_exec = (char *)exec};
    gtk_recent_manager_add_full(manager, uri, &entry);
  }
  if (prior) {
    gtk_recent_info_unref(prior);
  }
  g_free(uri);
}

static ZxValue application(ZxRuntime *r, DesktopCommand op, const char *mime,
                           const char *location, gboolean link, ZxValue option,
                           gboolean remember) {
  if (op == DESKTOP_HANDLERS) {
    return handlers(r, mime, link);
  }
  if (op == DESKTOP_CHOOSE) {
    return choose(r, mime, link, option.type == ZX_BOOLEAN && option.number != 0);
  }
  GAppInfo *app = NULL;
  if (option.type == ZX_VOID && op == DESKTOP_OPEN) {
    app = g_app_info_get_default_for_type(mime, link);
  } else {
    char *id = checked_text(r, option, 255);
    if (!id || strchr(id, '/') || !g_str_has_suffix(id, ".desktop")) {
      free(id);
      return status(r, "invalid", "Expected a desktop application ID");
    }
    app = G_APP_INFO(g_desktop_app_info_new(id));
    free(id);
  }
  if (!app) {
    return status(r, "missing", "No matching desktop application");
  }
  GError *error = NULL;
  gboolean ok;
  if (link && !g_app_info_supports_uris(app)) {
    g_object_unref(app);
    return status(r, "unsupported", "The application cannot open links");
  }
  if (op == DESKTOP_SET_DEFAULT) {
    ok = g_app_info_set_as_default_for_type(app, mime, &error);
  } else if (link) {
    GList urls = {.data = (void *)location};
    ok = g_app_info_launch_uris(app, &urls, NULL, &error);
  } else {
    GFile *file = g_file_new_for_path(location);
    GList files = {.data = file};
    ok = g_app_info_launch(app, &files, NULL, &error);
    if (ok && remember) {
      remember_file(file, mime, app);
    }
    g_object_unref(file);
  }
  g_object_unref(app);
  return ok ? status(r, NULL, NULL) : gio_error(r, error);
}

static ZxValue open_link(ZxRuntime *r, DesktopCommand op, ZxValue location,
                         ZxValue option) {
  char *uri = checked_text(r, location, 8192);
  GUri *parsed = uri ? g_uri_parse(uri, G_URI_FLAGS_NONE, NULL) : NULL;
  const char *scheme = parsed ? g_uri_get_scheme(parsed) : NULL;
  gboolean web = scheme && (!strcmp(scheme, "https") || !strcmp(scheme, "http")) &&
                 g_uri_get_host(parsed) && *g_uri_get_host(parsed);
  gboolean mail = scheme && !strcmp(scheme, "mailto") && *g_uri_get_path(parsed);
  ZxValue result;
  if (!(web || mail) || strpbrk(uri, "\r\n\t ")) {
    result = status(r, "unsupported", "Expected a web or mail link");
  } else {
    char *mime = g_strconcat("x-scheme-handler/", scheme, NULL);
    result = application(r, op, mime, uri, TRUE, option, FALSE);
    g_free(mime);
  }
  if (parsed) {
    g_uri_unref(parsed);
  }
  free(uri);
  return result;
}

/* Only generated standalone hosts bind their own compiled image. A generic
 * runner would need its original image, configuration and embedding argv. */
__attribute__((weak)) void zx_native_bind(ZxRuntime *);

static gboolean standalone(ZxRuntime *r) {
  return zx_native_bind && r->program.view >= 0 && !getenv("ZIRAN_EMBED_PARENT") &&
         access("/proc/self/exe", X_OK) == 0;
}

static ZxValue new_window(ZxRuntime *r, ZxValue location, int fd) {
  if (!standalone(r) || !toolkit()) {
    return status(r, "unsupported", "This runner cannot reopen a standalone window");
  }
  if (fd >= 0) {
    struct stat st;
    if (fstat(fd, &st) < 0) {
      return io_error(r, errno);
    }
    if (!S_ISDIR(st.st_mode)) {
      return status(r, "invalid", "A new window requires a directory");
    }
  }
  char *path = zx_to_utf8_bytes(r, location, NULL);
  char *argv[] = {"/proc/self/exe", "--location", path, NULL};
  GError *error = NULL;
  gboolean ok =
      g_spawn_async(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &error);
  free(path);
  return ok ? status(r, NULL, NULL) : gio_error(r, error);
}

/* Keep the directory in its own argument, including shell metacharacters. */
static ZxValue terminal(ZxRuntime *r, char *path) {
  if (!toolkit()) {
    return status(r, "unavailable", "No Terminal display");
  }
  char *program = g_find_program_in_path("terminal");
  if (!program) {
    return status(r, "unavailable", "Terminal is not installed");
  }
  char *args[] = {program, "--working-directory", path, NULL};
  GError *error = NULL;
  gboolean ok =
      g_spawn_async(NULL, args, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &error);
  g_free(program);
  return ok ? status(r, NULL, NULL) : gio_error(r, error);
}

static int load_image(void *data, int id, const unsigned char **bytes, size_t *length,
                      const char **mime, int *edge) {
  Desktop *desktop = data;
  GBytes *image = g_hash_table_lookup(desktop->images, GINT_TO_POINTER(id));
  if (!image) {
    return 0;
  }
  *bytes = g_bytes_get_data(image, length);
  *mime = "image/png";
  *edge = 0;
  return 1;
}

static ZxValue release_image(Desktop *desktop, ZxValue handle) {
  ZxRuntime *r = desktop->runtime;
  if (handle.type != ZX_NUMBER || !(handle.number > desktop->base &&
                                    handle.number <= desktop->base + desktop->serial &&
                                    handle.number == (int)handle.number)) {
    return status(r, "invalid", "Invalid image handle");
  }
  gpointer key = GINT_TO_POINTER((int)handle.number);
  GBytes *image = g_hash_table_lookup(desktop->images, key);
  if (!image) {
    return status(r, "missing", "Artwork already released");
  }
  desktop->allocated -= g_bytes_get_size(image);
  g_hash_table_remove(desktop->images, key);
  return status(r, NULL, NULL);
}

static ZxValue store_image(Desktop *desktop, GdkPixbuf *pixels, int width, int height) {
  ZxRuntime *r = desktop->runtime;
  char *bytes = NULL;
  size_t length = 0;
  GError *error = NULL;
  gboolean ok = gdk_pixbuf_save_to_buffer(pixels, &bytes, &length, "png", &error, NULL);
  g_object_unref(pixels);
  if (!ok) {
    return gio_error(r, error);
  }
  if (length > ARTWORK_LIMIT - desktop->allocated ||
      desktop->serial >= ZX_IMAGE_SPAN - 1 ||
      g_hash_table_size(desktop->images) >= 4096) {
    g_free(bytes);
    return status(r, "limit", "Release unused desktop artwork");
  }
  if (!desktop->serial) {
    desktop->base = zx_image_provider(r, load_image, NULL, desktop);
  }
  int id = desktop->base + ++desktop->serial;
  desktop->allocated += length;
  g_hash_table_insert(desktop->images, GINT_TO_POINTER(id),
                      g_bytes_new_take(bytes, length));
  ZxValue result = status(r, NULL, NULL);
  put(r, result, "image", zx_number(id));
  if (width && height) {
    put(r, result, "sourceWidth", zx_number(width));
    put(r, result, "sourceHeight", zx_number(height));
  }
  return result;
}

/* Apps ask for artwork in the units of their layout, which the window enlarges. */
static int display_size(int size, int *whole) {
  double scale = platform_display_scale ? platform_display_scale() : 1;
  *whole = scale == (int)scale ? (int)scale : 1;
  return (int)ceil(size * scale);
}

static ZxValue icon(Desktop *desktop, const char *mime, const char *theme, int size) {
  if (!toolkit()) {
    return status(desktop->runtime, "unavailable", "No system icon theme display");
  }
  GIcon *name = theme ? g_themed_icon_new(theme) : g_content_type_get_icon(mime);
  /* Themes draw some icons for a size at a whole scale, such as 16 at 2. */
  int whole, pixels_wide = display_size(size, &whole);
  GtkIconInfo *info = gtk_icon_theme_lookup_by_gicon_for_scale(
      gtk_icon_theme_get_default(), name, pixels_wide / whole, whole,
      GTK_ICON_LOOKUP_FORCE_SIZE);
  g_object_unref(name);
  if (!info) {
    return status(desktop->runtime, "missing",
                  "The system icon theme has no matching icon");
  }
  GError *error = NULL;
  GdkPixbuf *pixels = gtk_icon_info_load_icon(info, &error);
  g_object_unref(info);
  return pixels ? store_image(desktop, pixels, 0, 0)
                : gio_error(desktop->runtime, error);
}

static ZxValue thumbnail(Desktop *desktop, int fd, const struct stat *st, int size) {
  ZxRuntime *r = desktop->runtime;
  if (!S_ISREG(st->st_mode)) {
    return status(r, "unsupported", "Thumbnails require a regular file");
  }
  if (st->st_size > 32 * 1024 * 1024) {
    return status(r, "limit", "Image exceeds thumbnail input limit");
  }
  char path[64];
  snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
  int width = 0, height = 0;
  GdkPixbufFormat *format = gdk_pixbuf_get_file_info(path, &width, &height);
  if (!format) {
    return status(r, "unsupported", "No image decoder for this file");
  }
  if (width <= 0 || height <= 0 || (gint64)width * height > 32000000) {
    return status(r, "limit", "Excessive image dimensions");
  }
  GError *error = NULL;
  int whole, side = display_size(size, &whole);
  GdkPixbuf *pixels = gdk_pixbuf_new_from_file_at_scale(path, side, side, TRUE, &error);
  if (!pixels) {
    return gio_error(r, error);
  }
  GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pixels);
  g_object_unref(pixels);
  return store_image(desktop, oriented, width, height);
}

static void mount_event(GVolumeMonitor *monitor, GMount *mount, gpointer data) {
  (void)monitor;
  (void)mount;
  Desktop *desktop = data;
  desktop->revision++;
}

static int append_volume(Desktop *desktop, ZxValue list, const char *path,
                         const char *name, gboolean removable) {
  int fd = fs_open_rooted(desktop->root, path);
  if (fd < 0) {
    return 0;
  }
  struct statvfs stats;
  int ok = fstatvfs(fd, &stats) == 0;
  close(fd);
  if (!ok) {
    return 0;
  }
  ZxRuntime *r = desktop->runtime;
  ZxValue item = zx_object(r, NULL, NULL, 0);
  put(r, item, "path", fs_display(r, path));
  put(r, item, "name", zx_utf8(r, name));
  put(r, item, "size", zx_number((double)stats.f_blocks * stats.f_frsize));
  put(r, item, "free", zx_number((double)stats.f_bavail * stats.f_frsize));
  put(r, item, "removable", zx_boolean(removable));
  zx_set(r, list, zx_number(list.heap->length), item);
  return 1;
}

static GVolumeMonitor *volume_monitor(Desktop *desktop) {
  if (!desktop->monitor) {
    desktop->monitor = g_volume_monitor_get();
    g_signal_connect(desktop->monitor, "mount-added", G_CALLBACK(mount_event), desktop);
    g_signal_connect(desktop->monitor, "mount-removed", G_CALLBACK(mount_event),
                     desktop);
    g_signal_connect(desktop->monitor, "mount-changed", G_CALLBACK(mount_event),
                     desktop);
  }
  return desktop->monitor;
}

static ZxValue volumes(Desktop *desktop, const char *root) {
  ZxRuntime *r = desktop->runtime;
  volume_monitor(desktop);
  for (int i = 0; i < 16 && g_main_context_pending(NULL); i++) {
    g_main_context_iteration(NULL, FALSE);
  }
  ZxValue list = zx_array(r, NULL, 0);
  if (!append_volume(desktop, list, "/", "/", FALSE)) {
    return io_error(r, errno);
  }
  GList *mounts = g_volume_monitor_get_mounts(desktop->monitor);
  GFile *base = g_file_new_for_path(root);
  for (GList *it = mounts; it && list.heap->length < VOLUME_LIMIT; it = it->next) {
    GMount *mount = it->data;
    GFile *folder = g_mount_get_root(mount);
    char *relative = g_file_get_relative_path(base, folder);
    if (relative && *relative && strlen(relative) < ZX_FS_PATH_CAPACITY - 1 &&
        !g_mount_is_shadowed(mount)) {
      char *path = g_strconcat("/", relative, NULL);
      char *name = g_mount_get_name(mount);
      GDrive *drive = g_mount_get_drive(mount);
      append_volume(desktop, list, path, name, drive && g_drive_is_removable(drive));
      g_clear_object(&drive);
      g_free(name);
      g_free(path);
    }
    g_free(relative);
    g_object_unref(folder);
  }
  g_object_unref(base);
  g_list_free_full(mounts, g_object_unref);
  ZxValue result = status(r, NULL, NULL);
  put(r, result, "volumes", list);
  put(r, result, "revision", zx_number(desktop->revision));
  return result;
}

static gint newest_first(gconstpointer left, gconstpointer right) {
  time_t a = gtk_recent_info_get_modified((GtkRecentInfo *)left);
  time_t b = gtk_recent_info_get_modified((GtkRecentInfo *)right);
  return (a < b) - (a > b);
}

static ZxValue recent_files(ZxRuntime *r, DesktopCommand op, ZxValue location) {
  if (!toolkit()) {
    return status(r, "unavailable", "No recent file manager");
  }
  GtkRecentManager *manager = gtk_recent_manager_get_default();
  if (op == DESKTOP_FORGET_RECENT) {
    char path[ZX_FS_PATH_CAPACITY];
    int error = fs_decode(r, location, path);
    if (error) {
      return io_error(r, error);
    }
    char *uri = g_filename_to_uri(path, NULL, NULL);
    if (!uri) {
      return status(r, "invalid", "Expected an absolute file path");
    }
    GError *issue = NULL;
    gboolean ok = gtk_recent_manager_remove_item(manager, uri, &issue);
    g_free(uri);
    return ok ? status(r, NULL, NULL) : gio_error(r, issue);
  }
  ZxValue paths = zx_array(r, NULL, 0);
  GList *items = g_list_sort(gtk_recent_manager_get_items(manager), newest_first);
  for (GList *it = items; it && paths.heap->length < 512; it = it->next) {
    GtkRecentInfo *info = it->data;
    if (gtk_recent_info_get_private_hint(info) || !gtk_recent_info_is_local(info)) {
      continue;
    }
    char *path = g_filename_from_uri(gtk_recent_info_get_uri(info), NULL, NULL);
    if (path && strlen(path) < ZX_FS_PATH_CAPACITY) {
      zx_set(r, paths, zx_number(paths.heap->length), fs_display(r, path));
    }
    g_free(path);
  }
  g_list_free_full(items, (GDestroyNotify)gtk_recent_info_unref);
  ZxValue result = status(r, NULL, NULL);
  put(r, result, "paths", paths);
  return result;
}

static ZxValue file_request(Desktop *desktop, int fd, const char *path,
                            DesktopCommand op, ZxValue option) {
  ZxRuntime *r = desktop->runtime;
  struct stat st;
  if (fstat(fd, &st) < 0) {
    return io_error(r, errno);
  }
  if (op == DESKTOP_TERMINAL) {
    if (!S_ISDIR(st.st_mode) || !g_utf8_validate(path, -1, NULL)) {
      return status(r, "invalid", "Terminal requires a UTF-8 directory path");
    }
    return terminal(r, (char *)path);
  }
  if (op == DESKTOP_THUMBNAIL) {
    return thumbnail(desktop, fd, &st, (int)option.number);
  }
  char *mime;
  if (S_ISDIR(st.st_mode)) {
    mime = g_strdup("inode/directory");
  } else {
    unsigned char prefix[4096];
    ssize_t count = pread(fd, prefix, sizeof prefix, 0);
    if (count < 0) {
      return io_error(r, errno);
    }
    mime = g_content_type_guess(path, prefix, (gsize)count, NULL);
  }
  ZxValue result = op == DESKTOP_ICON
                       ? icon(desktop, mime, NULL, (int)option.number)
                       : application(r, op, mime, path, FALSE, option,
                                     desktop->full_root && S_ISREG(st.st_mode));
  g_free(mime);
  return result;
}

static ZxValue run_action(ZxRuntime *r, int fd, ZxValue words) {
  g_autofree char *startup = NULL;
  if (words.type == ZX_ARRAY && words.heap->length == 2 &&
      words.heap->items[0].type == ZX_ARRAY) {
    startup = checked_text(r, words.heap->items[1], 255);
    if (!startup) {
      return status(r, "invalid", "Expected an application name");
    }
    words = words.heap->items[0];
  }
  struct stat st;
  if (fstat(fd, &st) || !S_ISDIR(st.st_mode) || words.type != ZX_ARRAY ||
      !words.heap->length || words.heap->length > 512) {
    return status(r, "invalid", "Expected a directory and command arguments");
  }
  char **argv = g_new0(char *, words.heap->length + 1);
  for (size_t i = 0; i < words.heap->length; i++) {
    ZxValue word = words.heap->items[i];
    argv[i] = i && word.type == ZX_STRING && !word.heap->length
                  ? g_strdup("")
                  : checked_text(r, word, 16383);
    if (!argv[i]) {
      g_strfreev(argv);
      return status(r, "invalid", "Invalid command argument");
    }
  }
  char dir[64];
  snprintf(dir, sizeof dir, "/proc/self/fd/%d", fd);
  GError *error = NULL;
  g_autoptr(GdkAppLaunchContext) context = NULL;
  g_autofree char *id = NULL;
  g_auto(GStrv) environment = NULL;
  if (startup && toolkit()) {
    /* Only use GAppInfo for display feedback. Spawn the original argv so that
     * filenames containing percent signs, quotes and spaces remain literal. */
    g_autofree char *executable = g_shell_quote(argv[0]);
    g_autoptr(GAppInfo) info = g_app_info_create_from_commandline(
        executable, startup, G_APP_INFO_CREATE_SUPPORTS_STARTUP_NOTIFICATION, NULL);
    if (info) {
      context = gdk_display_get_app_launch_context(gdk_display_get_default());
      id = g_app_launch_context_get_startup_notify_id(G_APP_LAUNCH_CONTEXT(context),
                                                      info, NULL);
      if (id) {
        environment = g_environ_setenv(g_get_environ(), "DESKTOP_STARTUP_ID", id, TRUE);
      }
    }
  }
  gboolean ok = g_spawn_async(dir, argv, environment, G_SPAWN_SEARCH_PATH, NULL, NULL,
                              NULL, &error);
  if (!ok && id) {
    g_app_launch_context_launch_failed(G_APP_LAUNCH_CONTEXT(context), id);
  }
  g_strfreev(argv);
  return ok ? status(r, NULL, NULL) : gio_error(r, error);
}

/* GIO keeps an object alive for the duration of its callback. IDs are stable
 * for the object's lifetime, and actions only match a freshly enumerated item. */
static guint device_id(GObject *object) {
  static gint serial;
  guint id = GPOINTER_TO_UINT(g_object_get_data(object, "zx-desktop-device"));
  if (!id) {
    id = (guint)g_atomic_int_add(&serial, 1) + 1;
    g_object_set_data(object, "zx-desktop-device", GUINT_TO_POINTER(id));
  }
  return id;
}

#include "network.h"

static char *mount_uri(GFile *file) {
  char *uri = g_file_get_uri(file);
  if (network_kind(uri) != NETWORK_SERVER) {
    g_clear_pointer(&uri, g_free);
  }
  return uri;
}

static char *device_path(GMount *mount) {
  GFile *root = g_mount_get_root(mount);
  char *path = g_file_get_path(root);
  g_object_unref(root);
  return path;
}

static void release_operation(DeviceOperation *job) {
  g_object_unref(job->cancel);
  g_free(job->path);
  g_free(job->uri);
  g_clear_error(&job->error);
  g_free(job);
}

static void device_done(GObject *object, GAsyncResult *result, gpointer data) {
  DeviceOperation *job = data;
  GError **error = &job->error;
  if (job->op == DESKTOP_CONNECT) {
    if (g_file_mount_enclosing_volume_finish(G_FILE(object), result, error) ||
        g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_ALREADY_MOUNTED)) {
      g_clear_error(error);
      job->path = g_file_get_path(G_FILE(object));
      if (!job->path) {
        job->uri = mount_uri(G_FILE(object));
      }
    }
  } else if (job->op == DESKTOP_MOUNT) {
    if (g_volume_mount_finish(G_VOLUME(object), result, error)) {
      GMount *mount = g_volume_get_mount(G_VOLUME(object));
      if (mount) {
        job->path = device_path(mount);
        g_object_unref(mount);
      }
    }
  } else if (job->op == DESKTOP_UNMOUNT) {
    g_mount_unmount_with_operation_finish(G_MOUNT(object), result, error);
  } else if (G_IS_DRIVE(object)) {
    g_drive_stop_finish(G_DRIVE(object), result, error);
  } else if (G_IS_MOUNT(object)) {
    g_mount_eject_with_operation_finish(G_MOUNT(object), result, error);
  } else {
    g_volume_eject_with_operation_finish(G_VOLUME(object), result, error);
  }
  if ((job->op == DESKTOP_CONNECT || job->op == DESKTOP_MOUNT) && !*error &&
      !job->uri && (!job->path || strlen(job->path) >= ZX_FS_PATH_CAPACITY)) {
    g_set_error_literal(
        error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
        "Mounted location has no accessible filesystem path. Check GVfs FUSE support.");
  }
  job->done = TRUE;
  if (job->detached) {
    release_operation(job);
  }
}

static ZxValue device_state(Desktop *desktop) {
  ZxRuntime *r = desktop->runtime;
  DeviceOperation *job = desktop->job;
  if (!job) {
    return status(r, "missing", "No active device operation");
  }
  ZxValue result = status(r, NULL, NULL);
  put(r, result, "pending", zx_boolean(!job->done));
  put(r, result, "path", job->path ? fs_display(r, job->path) : zx_utf8(r, ""));
  if (job->uri) {
    put(r, result, "uri", zx_utf8(r, job->uri));
  }
  if (job->done) {
    if (job->error) {
      result = gio_error(r, g_steal_pointer(&job->error));
    }
    desktop->job = NULL;
    release_operation(job);
  }
  return result;
}

#include "file-manager.h"
#include "volume-manager.h"

/* A drive that stops says what stopping means for its owner. */
static const char *stop_action(GDrive *drive) {
  if (!drive || !g_drive_can_stop(drive)) {
    return NULL;
  }
  switch (g_drive_get_start_stop_type(drive)) {
  case G_DRIVE_START_STOP_TYPE_NETWORK:
    return "disconnect";
  case G_DRIVE_START_STOP_TYPE_MULTIDISK:
    return "stop";
  case G_DRIVE_START_STOP_TYPE_PASSWORD:
    return "lock";
  default:
    return "remove";
  }
}

static ZxValue devices(Desktop *desktop, DesktopCommand op, ZxValue option,
                       ZxValue location) {
  ZxRuntime *r = desktop->runtime;
  for (int i = 0; i < 16 && g_main_context_pending(NULL); i++) {
    g_main_context_iteration(NULL, FALSE);
  }
  if (op == DESKTOP_DEVICE_POLL || op == DESKTOP_DEVICE_CANCEL) {
    if (desktop->job && op == DESKTOP_DEVICE_CANCEL) {
      g_cancellable_cancel(desktop->job->cancel);
    }
    return device_state(desktop);
  }
  if (desktop->job && op != DESKTOP_DEVICES_LIST) {
    return status(r, "limit", "Finish the current device operation first");
  }
  GObject *target = NULL;
  if (op == DESKTOP_CONNECT) {
    GFile *file = network_location(r, location);
    if (!file) {
      return status(r, "invalid",
                    "Enter a network address without a password, query or fragment");
    }
    target = G_OBJECT(file);
  } else {
    if (op != DESKTOP_DEVICES_LIST &&
        (option.type != ZX_NUMBER ||
         !(option.number >= 1 && option.number <= G_MAXINT &&
           option.number == (int)option.number))) {
      return status(r, "invalid", "Expected a device ID");
    }
    GVolumeMonitor *monitor = volume_monitor(desktop);
    GList *objects = g_list_concat(g_volume_monitor_get_mounts(monitor),
                                   g_volume_monitor_get_volumes(monitor));
    ZxValue list = zx_array(r, NULL, 0);
    for (GList *it = objects; it && list.heap->length < VOLUME_LIMIT; it = it->next) {
      GObject *object = it->data;
      GMount *mount = G_IS_MOUNT(object) ? G_MOUNT(object) : NULL;
      GVolume *volume = mount ? NULL : G_VOLUME(object);
      if (mount && g_mount_is_shadowed(mount)) {
        continue;
      }
      if (volume) {
        GMount *existing = g_volume_get_mount(volume);
        if (existing) {
          g_object_unref(existing);
          continue;
        }
      }
      gboolean can_mount = volume && g_volume_can_mount(volume);
      gboolean can_unmount = mount && g_mount_can_unmount(mount);
      g_autoptr(GVolume) mounted_volume = mount ? g_mount_get_volume(mount) : NULL;
      GVolume *source = volume ? volume : mounted_volume;
      g_autoptr(GDrive) drive = source ? g_volume_get_drive(source) : NULL;
      const char *stop = stop_action(drive);
      gboolean can_eject =
          stop || (mount ? g_mount_can_eject(mount) : g_volume_can_eject(volume));
      char *path = mount ? device_path(mount) : NULL;
      if ((path && (!strcmp(path, "/") || strlen(path) >= ZX_FS_PATH_CAPACITY)) ||
          (!mount && !can_mount && !can_eject)) {
        g_free(path);
        continue;
      }
      guint id = device_id(object);
      if (op == DESKTOP_DEVICES_LIST) {
        char *name = mount ? g_mount_get_name(mount) : g_volume_get_name(volume);
        ZxValue item = zx_object(r, NULL, NULL, 0);
        if (source) {
          put(r, item, "volumeId", zx_number(device_id(G_OBJECT(source))));
        }
        g_autofree char *uuid = source ? g_volume_get_uuid(source) : NULL;
        if (uuid && *uuid && strlen(uuid) <= 256 && g_utf8_validate(uuid, -1, NULL)) {
          put(r, item, "uuid", zx_utf8(r, uuid));
        }
        put(r, item, "id", zx_number(id));
        put(r, item, "name", zx_utf8(r, name));
        put(r, item, "path", path ? fs_display(r, path) : zx_utf8(r, ""));
        if (mount) {
          g_autoptr(GFile) root = g_mount_get_root(mount);
          g_autofree char *uri = mount_uri(root);
          if (uri) {
            put(r, item, "uri", zx_utf8(r, uri));
          }
        }
        put(r, item, "mounted", zx_boolean(mount != NULL));
        put(r, item, "canMount", zx_boolean(can_mount));
        gboolean automatic =
            can_mount && drive &&
            (g_drive_is_removable(drive) || g_drive_is_media_removable(drive)) &&
            g_volume_should_automount(volume);
        put(r, item, "shouldAutomount", zx_boolean(automatic));
        put(r, item, "canUnmount", zx_boolean(can_unmount));
        put(r, item, "canEject", zx_boolean(can_eject));
        if (stop) {
          put(r, item, "stop", zx_utf8(r, stop));
        }
        zx_set(r, list, zx_number(list.heap->length), item);
        g_free(name);
      } else if (id == option.number && ((op == DESKTOP_MOUNT && can_mount) ||
                                         (op == DESKTOP_UNMOUNT && can_unmount) ||
                                         (op == DESKTOP_EJECT && can_eject))) {
        target = g_object_ref(op == DESKTOP_EJECT && stop ? G_OBJECT(drive) : object);
      }
      g_free(path);
      if (target) {
        break;
      }
    }
    g_list_free_full(objects, g_object_unref);
    if (op == DESKTOP_DEVICES_LIST) {
      ZxValue result = status(r, NULL, NULL);
      put(r, result, "devices", list);
      return result;
    }
    if (!target) {
      return status(r, "missing",
                    "Device unavailable or operation no longer supported");
    }
  }
  DeviceOperation *job = desktop->job = g_new0(DeviceOperation, 1);
  job->op = op;
  job->cancel = g_cancellable_new();
  GMountOperation *prompt =
      toolkit() ? gtk_mount_operation_new(NULL) : g_mount_operation_new();
  if (op == DESKTOP_CONNECT) {
    g_file_mount_enclosing_volume(G_FILE(target), 0, prompt, job->cancel, device_done,
                                  job);
  } else if (op == DESKTOP_MOUNT) {
    g_volume_mount(G_VOLUME(target), 0, prompt, job->cancel, device_done, job);
  } else if (op == DESKTOP_UNMOUNT) {
    g_mount_unmount_with_operation(G_MOUNT(target), 0, prompt, job->cancel, device_done,
                                   job);
  } else if (G_IS_DRIVE(target)) {
    g_drive_stop(G_DRIVE(target), 0, prompt, job->cancel, device_done, job);
  } else if (G_IS_MOUNT(target)) {
    g_mount_eject_with_operation(G_MOUNT(target), 0, prompt, job->cancel, device_done,
                                 job);
  } else {
    g_volume_eject_with_operation(G_VOLUME(target), 0, prompt, job->cancel, device_done,
                                  job);
  }
  g_object_unref(prompt);
  g_object_unref(target);
  return device_state(desktop);
}

#include "extensions.h"
#include "launcher.h"

static ZxValue call(ZxRuntime *r, void *state, ZxValue request) {
  Desktop *desktop = state;
  if (request.type != ZX_ARRAY || request.heap->length != 5) {
    return zx_void();
  }
  const ZxValue *args = request.heap->items;
  if (args[0].type != ZX_NUMBER || args[0].number != DESKTOP_VERSION ||
      args[1].type != ZX_NUMBER ||
      !(args[1].number >= 0 && args[1].number <= DESKTOP_VOLUME_MANAGER &&
        args[1].number == (int)args[1].number) ||
      args[3].type != ZX_BOOLEAN) {
    return zx_void();
  }
  DesktopCommand op = (DesktopCommand)args[1].number;
  ZxValue location = args[2], option = args[4];
  if (op == DESKTOP_CAPABILITIES) {
    int flags = DESKTOP_LINKS;
    if (!activity_error(desktop)) {
      flags |= DESKTOP_ACTIVITY;
    }
    if (toolkit()) {
      flags |= DESKTOP_DIALOG;
    }
    if (desktop->root >= 0) {
      if (desktop->full_root) {
        flags |= DESKTOP_DEVICES | DESKTOP_NETWORK | DESKTOP_MANAGER |
                 DESKTOP_LAUNCHERS | DESKTOP_SERVER_SPACE;
        char *editor = g_find_program_in_path("exo-desktop-item-edit");
        if (editor) {
          flags |= DESKTOP_EDITOR;
        }
        g_free(editor);
        g_autofree char *catfish = g_find_program_in_path("catfish");
        if (catfish) {
          flags |= DESKTOP_CATFISH;
        }
        if (flags & DESKTOP_DIALOG) {
          flags |= DESKTOP_HISTORY;
        }
        if ((flags & DESKTOP_DIALOG) && extensions_available()) {
          flags |= DESKTOP_EXTENSIONS;
        }
      }
      flags |= DESKTOP_FILES | DESKTOP_MOUNTS | DESKTOP_PREVIEWS;
      if (flags & DESKTOP_DIALOG) {
        flags |= DESKTOP_ICONS;
        if (standalone(r)) {
          flags |= DESKTOP_NEW_WINDOW;
          if (g_getenv("DBUS_SESSION_BUS_ADDRESS")) {
            flags |= DESKTOP_WINDOW_GROUP;
          }
        }
        char *program = g_find_program_in_path("terminal");
        if (program) {
          flags |= DESKTOP_SHELL;
        }
        g_free(program);
      }
    }
    return zx_number(flags);
  }
  if (op == DESKTOP_THEME_ICON) {
    g_autofree char *name = checked_text(r, location, 255);
    if (!name || !*name || *name == '.' ||
        strspn(name,
               "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") !=
            strlen(name) ||
        args[3].number || option.type != ZX_NUMBER ||
        !(option.number >= 1 && option.number <= DESKTOP_MAX_SIZE &&
          option.number == (int)option.number)) {
      return status(r, "invalid", "Invalid theme icon name or size");
    }
    return icon(desktop, NULL, name, (int)option.number);
  }
  if (op == DESKTOP_RELEASE) {
    return release_image(desktop, option);
  }
  if (op == DESKTOP_ACTIVITY_SAMPLE) {
    return activity(desktop);
  }
  if (op >= DESKTOP_WINDOWS_POLL && op <= DESKTOP_WINDOWS_POLL_TABS) {
    if (!standalone(r) || !g_getenv("DBUS_SESSION_BUS_ADDRESS") || desktop->root < 0) {
      return status(r, "unsupported",
                    "Window groups require a standalone desktop session");
    }
    GError *error = NULL;
    if (!desktop->windows) {
      desktop->windows = windows_join(desktop->root, &error);
    }
    if (!desktop->windows) {
      return gio_error(r, error);
    }
    if (op == DESKTOP_WINDOWS_OPEN_TABS || op == DESKTOP_WINDOWS_SELECT_TABS) {
      if (option.type != ZX_ARRAY || !option.heap->length ||
          option.heap->length > 512) {
        return status(r, "invalid", "Expected tab locations");
      }
      g_auto(GStrv) paths = g_new0(char *, option.heap->length + 1);
      for (size_t i = 0; i < option.heap->length; i++) {
        char path[ZX_FS_PATH_CAPACITY];
        int code = fs_decode(r, option.heap->items[i], path);
        if (code) {
          return io_error(r, code);
        }
        paths[i] = g_strdup(path);
      }
      return windows_forward(desktop->windows, paths, op == DESKTOP_WINDOWS_SELECT_TABS,
                             &error)
                 ? status(r, NULL, NULL)
                 : gio_error(r, error);
    }
    if (op == DESKTOP_WINDOWS_POLL_TABS && !windows_listen(desktop->windows, &error)) {
      return gio_error(r, error);
    }
    if (op == DESKTOP_WINDOWS_CLOSE) {
      return windows_notify(desktop->windows, &error) ? status(r, NULL, NULL)
                                                      : gio_error(r, error);
    }
    for (int i = 0; i < 8 && g_main_context_pending(NULL); i++) {
      g_main_context_iteration(NULL, FALSE);
    }
    ZxValue reply = status(r, NULL, NULL);
    if (op == DESKTOP_WINDOWS_POLL_TABS) {
      ZxValue paths = zx_array(r, NULL, 0);
      GVariant *event = g_queue_pop_head(&desktop->windows->tabs);
      const char *method = "";
      if (event) {
        gboolean select;
        g_auto(GStrv) items = NULL;
        g_variant_get(event, "(^asb)", &items, &select);
        method = select ? "ShowItems" : "ShowFolders";
        for (int i = 0; items[i]; i++) {
          zx_set(r, paths, zx_number(i), fs_display(r, items[i]));
        }
        g_variant_unref(event);
      }
      put(r, reply, "method", zx_utf8(r, method));
      put(r, reply, "paths", paths);
      put(r, reply, "active", zx_boolean(1));
      return reply;
    }
    put(r, reply, "closeRequested", zx_boolean(desktop->windows->requested));
    desktop->windows->requested = FALSE;
    return reply;
  }
  if (op >= DESKTOP_ACTION && !desktop->full_root) {
    return status(r, "denied",
                  "Desktop actions and device management require the full filesystem");
  }
  if (op >= DESKTOP_INSPECT_LAUNCHER && op <= DESKTOP_EDIT_LAUNCHER) {
    return launcher_request(desktop, op, location, option);
  }
  if (op == DESKTOP_VOLUME_MANAGER) {
    return vm_poll(r, &desktop->volume_manager);
  }
  if (op == DESKTOP_MANAGER_POLL) {
    return fm_poll(desktop);
  }
  if (op >= DESKTOP_NETWORK_BROWSE) {
    return network_request(desktop, op, location, option);
  }
  if (op >= DESKTOP_RECENT) {
    return recent_files(r, op, location);
  }
  if (op >= DESKTOP_FILE_ACTIONS) {
    return extension_request(desktop, op, option);
  }
  if (op >= DESKTOP_DEVICES_LIST) {
    if (!!args[3].number != (op == DESKTOP_CONNECT)) {
      return status(r, "invalid", "Unexpected desktop location");
    }
    return devices(desktop, op, option, location);
  }
  if (args[3].number) {
    if (op == DESKTOP_WINDOW) {
      g_autofree char *uri = checked_text(r, location, 8192);
      if (!desktop->full_root || !uri ||
          (network_kind(uri) != NETWORK_SERVER && strcmp(uri, "network:///") &&
           strcmp(uri, "recent:///") && strcmp(uri, "computer:///") &&
           strcmp(uri, "trash:///"))) {
        return status(r, "invalid", "Invalid desktop folder address");
      }
      return new_window(r, location, -1);
    }
    if (op < DESKTOP_HANDLERS || op > DESKTOP_CHOOSE) {
      return status(r, "invalid", "Unexpected URI");
    }
    if (desktop->full_root &&
        (op == DESKTOP_HANDLERS || op == DESKTOP_CHOOSE || op == DESKTOP_SET_DEFAULT)) {
      g_autofree char *uri = checked_text(r, location, 8192);
      if (network_kind(uri) == NETWORK_SERVER) {
        /* Suggest apps without a server read. The worker checks the actual document. */
        g_autoptr(GUri) parsed = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
        g_autofree char *name = g_path_get_basename(g_uri_get_path(parsed));
        gboolean uncertain = FALSE;
        g_autofree char *mime = g_content_type_guess(name, NULL, 0, &uncertain);
        if (op == DESKTOP_SET_DEFAULT &&
            (uncertain || !mime || g_content_type_is_unknown(mime) ||
             g_str_has_suffix(g_uri_get_path(parsed), "/"))) {
          return status(r, "unsupported",
                        "Cannot identify the file type from this server name");
        }
        if (op == DESKTOP_CHOOSE && uncertain) {
          option = zx_boolean(0);
        }
        return application(r, op, mime, uri, TRUE, option, FALSE);
      }
    }
    return open_link(r, op, location, option);
  }
  if (desktop->root < 0) {
    return status(r, "unavailable", "No configured namespace root");
  }
  if ((op == DESKTOP_ICON || op == DESKTOP_THUMBNAIL) &&
      (option.type != ZX_NUMBER ||
       !(option.number >= 1 && option.number <= DESKTOP_MAX_SIZE &&
         option.number == (int)option.number))) {
    return status(r, "invalid", "Invalid artwork size");
  }
  char proc[64], root[ZX_FS_PATH_CAPACITY];
  snprintf(proc, sizeof proc, "/proc/self/fd/%d", desktop->root);
  ssize_t length = readlink(proc, root, sizeof root);
  if (length < 0 || length >= (ssize_t)sizeof root) {
    return io_error(r, length < 0 ? errno : ENAMETOOLONG);
  }
  root[length] = 0;
  if (op == DESKTOP_VOLUMES) {
    return volumes(desktop, root);
  }
  char path[ZX_FS_PATH_CAPACITY];
  int error = fs_decode(r, location, path);
  if (error) {
    return io_error(r, error);
  }
  int fd = fs_open_rooted(desktop->root, path);
  if (fd < 0) {
    return io_error(r, errno);
  }
  if (op == DESKTOP_ACTION) {
    ZxValue response = run_action(r, fd, option);
    close(fd);
    return response;
  }
  if (op == DESKTOP_WINDOW) {
    ZxValue response = new_window(r, location, fd);
    close(fd);
    return response;
  }
  char *absolute = g_build_filename(root, path, NULL);
  ZxValue result = file_request(desktop, fd, absolute, op, option);
  g_free(absolute);
  close(fd);
  return result;
}

static void dispose(void *data) {
  Desktop *desktop = data;
  windows_leave(desktop->windows);
  if (desktop->manager) {
    g_bus_unown_name(desktop->manager->owner);
  }
  vm_free(desktop->volume_manager);
  cancel_network(desktop);
  g_queue_clear_full(&desktop->versions, release_version);
  dispose_extensions(desktop->extensions);
  if (desktop->job) {
    DeviceOperation *job = desktop->job;
    if (job->done) {
      release_operation(job);
    } else {
      job->detached = TRUE;
      g_cancellable_cancel(job->cancel);
    }
  }
  if (desktop->activity_info) {
    XFree(desktop->activity_info);
  }
  if (desktop->activity_display) {
    XCloseDisplay(desktop->activity_display);
  }
  if (desktop->root >= 0) {
    close(desktop->root);
  }
  if (desktop->monitor) {
    g_signal_handlers_disconnect_by_data(desktop->monitor, desktop);
    g_object_unref(desktop->monitor);
  }
  if (desktop->serial) {
    zx_image_provider_close(desktop->runtime, desktop);
  }
  g_hash_table_unref(desktop->images);
  g_free(desktop);
}

void zx_desktop_prepare(ZxRuntime *r, void *platform) {
  (void)platform;
  Desktop *desktop = g_new0(Desktop, 1);
  desktop->runtime = r;
  const char *root = getenv("ZX_NAMESPACE_ROOT");
  desktop->root =
      root && *root ? open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
  desktop->full_root = desktop->root >= 0 && !strcmp(root, "/");
  desktop->images = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL,
                                          (GDestroyNotify)g_bytes_unref);
  desktop->revision = 1;
  zx_register_value_service(r, "desktop", call, desktop, dispose);
}
