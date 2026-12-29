/* Opt-in session notifications. The application decides whether it can close. */
#define WINDOW_INTERFACE "org.ziran.Desktop.Windows"
#define WINDOW_PATH "/org/ziran/Desktop/Windows"

typedef struct {
  GDBusConnection *connection;
  guint subscription;
  char *group;
  gboolean requested;
} WindowGroup;

static void windows_notified(GDBusConnection *connection, const char *sender,
                             const char *path, const char *interface,
                             const char *signal, GVariant *parameters, gpointer data) {
  (void)path;
  (void)interface;
  (void)signal;
  WindowGroup *windows = data;
  if (!g_strcmp0(sender, g_dbus_connection_get_unique_name(connection)) ||
      !g_variant_is_of_type(parameters, G_VARIANT_TYPE("(s)"))) {
    return;
  }
  const char *group;
  g_variant_get(parameters, "(&s)", &group);
  if (!strcmp(group, windows->group)) {
    windows->requested = TRUE;
  }
}

static void windows_free(gpointer data) {
  WindowGroup *windows = data;
  g_object_unref(windows->connection);
  g_free(windows->group);
  g_free(windows);
}

static void windows_leave(WindowGroup *windows) {
  if (windows) {
    g_dbus_connection_signal_unsubscribe(windows->connection, windows->subscription);
  }
}

static WindowGroup *windows_join(int root, GError **error) {
  struct stat exe, dir;
  if (stat("/proc/self/exe", &exe) || fstat(root, &dir)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                        "Cannot identify application windows");
    return NULL;
  }
  GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, error);
  if (!bus) {
    return NULL;
  }
  WindowGroup *windows = g_new0(WindowGroup, 1);
  windows->connection = bus;
  const char *display = g_getenv("DISPLAY");
  windows->group = g_strdup_printf(
      "%llu.%llu.%llu.%llu.%u", (unsigned long long)exe.st_dev,
      (unsigned long long)exe.st_ino, (unsigned long long)dir.st_dev,
      (unsigned long long)dir.st_ino, g_str_hash(display ? display : ""));
  windows->subscription = g_dbus_connection_signal_subscribe(
      bus, NULL, WINDOW_INTERFACE, "CloseRequested", WINDOW_PATH, windows->group,
      G_DBUS_SIGNAL_FLAGS_NONE, windows_notified, windows, windows_free);
  return windows;
}

static gboolean windows_notify(WindowGroup *windows, GError **error) {
  return g_dbus_connection_emit_signal(windows->connection, NULL, WINDOW_PATH,
                                       WINDOW_INTERFACE, "CloseRequested",
                                       g_variant_new("(s)", windows->group), error) &&
         g_dbus_connection_flush_sync(windows->connection, NULL, error);
}
