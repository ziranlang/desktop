/* Opt-in session notifications. The application decides whether it can close. */
#define WINDOW_INTERFACE "org.ziran.Desktop.Windows"
#define WINDOW_PATH "/org/ziran/Desktop/Windows"

typedef struct {
  GDBusConnection *connection;
  guint subscription;
  char *group;
  gboolean requested;
  char *name;
  guint object, owner;
  GQueue tabs;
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
  g_queue_clear_full(&windows->tabs, (GDestroyNotify)g_variant_unref);
  g_free(windows->name);
  g_free(windows->group);
  g_free(windows);
}

static void windows_leave(WindowGroup *windows) {
  if (windows) {
    if (windows->owner) {
      g_bus_unown_name(windows->owner);
    }
    if (windows->object) {
      g_dbus_connection_unregister_object(windows->connection, windows->object);
    }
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
  char *suffix = g_strdelimit(g_strdup(windows->group), ".", '_');
  windows->name = g_strconcat(WINDOW_INTERFACE ".g", suffix, NULL);
  g_free(suffix);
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

static gboolean windows_valid(char **paths) {
  size_t total = 0;
  for (int i = 0; paths[i]; i++) {
    size_t length = strlen(paths[i]);
    total += length;
    if (i >= 512 || paths[i][0] != '/' || length > 16383 || total > 1048576 ||
        !g_utf8_validate(paths[i], -1, NULL)) {
      return FALSE;
    }
  }
  return paths[0] != NULL;
}

static void windows_receive(GDBusConnection *bus, const char *sender, const char *path,
                            const char *interface, const char *method,
                            GVariant *parameters, GDBusMethodInvocation *invocation,
                            gpointer data) {
  (void)bus;
  (void)sender;
  (void)path;
  (void)interface;
  (void)method;
  WindowGroup *windows = data;
  g_autoptr(GVariant) list = g_variant_get_child_value(parameters, 0);
  if (windows->tabs.length < 16 && g_variant_n_children(list) <= 512 &&
      g_variant_get_size(list) <= 1052672) {
    g_auto(GStrv) paths = g_variant_dup_strv(list, NULL);
    if (windows_valid(paths)) {
      g_queue_push_tail(&windows->tabs, g_variant_ref(parameters));
      g_dbus_method_invocation_return_value(invocation, NULL);
      return;
    }
  }
  g_dbus_method_invocation_return_error_literal(
      invocation, G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot accept tab request");
}

static gboolean windows_listen(WindowGroup *windows, GError **error) {
  if (windows->object) {
    return TRUE;
  }
  static const GDBusInterfaceVTable table = {.method_call = windows_receive};
  g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(
      "<node><interface name='" WINDOW_INTERFACE
      "'><method name='OpenTabs'><arg type='as' direction='in'/><arg type='b' "
      "direction='in'/></method></interface></node>",
      error);
  if (!info) {
    return FALSE;
  }
  windows->object = g_dbus_connection_register_object(windows->connection, WINDOW_PATH,
                                                      info->interfaces[0], &table,
                                                      windows, NULL, error);
  if (!windows->object) {
    return FALSE;
  }
  windows->owner =
      g_bus_own_name_on_connection(windows->connection, windows->name,
                                   G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
  return TRUE;
}

static gboolean windows_forward(WindowGroup *windows, char **paths, gboolean select,
                                GError **error) {
  if (windows->owner || !windows_valid(paths)) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                        "Invalid tab request");
    return FALSE;
  }
  g_autoptr(GVariant) reply = g_dbus_connection_call_sync(
      windows->connection, windows->name, WINDOW_PATH, WINDOW_INTERFACE, "OpenTabs",
      g_variant_new("(^asb)", paths, select), G_VARIANT_TYPE_UNIT,
      G_DBUS_CALL_FLAGS_NO_AUTO_START, 1000, NULL, error);
  return reply != NULL;
}
