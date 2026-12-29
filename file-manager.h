/* A running file browser opts in by polling. Never replace a session owner or
 * start a daemon. The bus callbacks hold no pointers to the ZX runtime. */
#define FM_NAME "org.freedesktop.FileManager1"
#define FM_PATH "/org/freedesktop/FileManager1"
#define FM_METHOD(name)                                                                \
  "<method name='" name                                                                \
  "'><arg type='as' direction='in'/><arg type='s' direction='in'/></method>"
static const char fm_xml[] =
    "<node><interface name='" FM_NAME "'>" FM_METHOD("ShowItems")
        FM_METHOD("ShowFolders") FM_METHOD("ShowItemProperties") "</interface></node>";

typedef struct FileManager {
  GDBusConnection *connection;
  guint registration, owner;
  GQueue requests;
  gboolean acquired;
} FileManager;

static char *fm_path(const char *uri) {
  if (network_kind(uri) == NETWORK_SERVER) {
    return g_strdup(uri);
  }
  if (!uri || strlen(uri) > 16383 || !g_str_has_prefix(uri, "file://") ||
      strchr(uri, '?') || strchr(uri, '#')) {
    return NULL;
  }
  g_autofree char *host = NULL;
  g_autofree char *path = g_filename_from_uri(uri, &host, NULL);
  if (!path || (host && *host && g_ascii_strcasecmp(host, "localhost")) ||
      strlen(path) >= ZX_FS_PATH_CAPACITY) {
    return NULL;
  }
  return g_canonicalize_filename(path, NULL);
}

static void fm_call(GDBusConnection *connection, const char *sender, const char *path,
                    const char *iface, const char *method, GVariant *params,
                    GDBusMethodInvocation *invocation, gpointer data) {
  (void)connection;
  (void)sender;
  (void)path;
  (void)iface;
  FileManager *fm = data;
  if (!fm->acquired || fm->requests.length >= 32) {
    g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
                                                  G_DBUS_ERROR_LIMITS_EXCEEDED,
                                                  "File manager unavailable or busy");
    return;
  }
  g_autoptr(GVariant) uris = g_variant_get_child_value(params, 0);
  gsize n = g_variant_n_children(uris);
  if (!n || n > 512 || g_variant_get_size(uris) > 1024 * 1024) {
    goto invalid;
  }
  char **request = g_new0(char *, n + 2);
  request[0] = g_strdup(method);
  for (gsize i = 0; i < n; i++) {
    const char *uri;
    g_variant_get_child(uris, i, "&s", &uri);
    request[i + 1] = fm_path(uri);
    if (!request[i + 1]) {
      g_strfreev(request);
      goto invalid;
    }
  }
  g_queue_push_tail(&fm->requests, request);
  g_dbus_method_invocation_return_value(invocation, NULL);
  return;
invalid:
  g_dbus_method_invocation_return_error_literal(
      invocation, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS,
      "Expected local file or supported server URIs without passwords");
}

static void fm_connected(GDBusConnection *connection, const char *name, gpointer data) {
  (void)name;
  FileManager *fm = data;
  static const GDBusInterfaceVTable handlers = {.method_call = fm_call};
  g_autoptr(GDBusNodeInfo) info = g_dbus_node_info_new_for_xml(fm_xml, NULL);
  fm->connection = g_object_ref(connection);
  fm->registration = g_dbus_connection_register_object(
      connection, FM_PATH, info->interfaces[0], &handlers, fm, NULL, NULL);
}

static void fm_name(GDBusConnection *connection, const char *name, gpointer data) {
  (void)name;
  FileManager *fm = data;
  fm->acquired = connection && fm->registration;
}

static void fm_lost(GDBusConnection *connection, const char *name, gpointer data) {
  (void)connection;
  (void)name;
  FileManager *fm = data;
  fm->acquired = FALSE;
}

static void fm_free(gpointer data) {
  FileManager *fm = data;
  if (fm->registration) {
    g_dbus_connection_unregister_object(fm->connection, fm->registration);
  }
  g_clear_object(&fm->connection);
  while (!g_queue_is_empty(&fm->requests)) {
    g_strfreev(g_queue_pop_head(&fm->requests));
  }
  g_free(fm);
}

static ZxValue fm_poll(Desktop *desktop) {
  if (!desktop->manager) {
    FileManager *fm = g_new0(FileManager, 1);
    fm->owner =
        g_bus_own_name(G_BUS_TYPE_SESSION, FM_NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
                       fm_connected, fm_name, fm_lost, fm, fm_free);
    desktop->manager = fm;
  }
  for (int i = 0; i < 8 && g_main_context_pending(NULL); i++) {
    g_main_context_iteration(NULL, FALSE);
  }
  ZxRuntime *r = desktop->runtime;
  FileManager *fm = desktop->manager;
  ZxValue reply = status(r, NULL, NULL), paths = zx_array(r, NULL, 0);
  char **request = g_queue_pop_head(&fm->requests);
  put(r, reply, "active", zx_boolean(fm->acquired));
  put(r, reply, "method", zx_utf8(r, request ? request[0] : ""));
  if (request) {
    for (int i = 1; request[i]; i++) {
      zx_set(r, paths, zx_number(i - 1), fs_display(r, request[i]));
    }
    g_strfreev(request);
  }
  put(r, reply, "paths", paths);
  return reply;
}
