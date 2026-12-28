/* Linux desktop extension adapter. Optional Thunarx 3 ABI, verified with 4.20.2.
 * Keep the library resident after registering GTypes. The application and
 * portable provider only see labels and short-lived menu identifiers. */
#include <gmodule.h>

typedef struct {
  GType (*info_type)(void), (*menu_type)(void), (*settings_type)(void),
      (*pages_type)(void);
  GType (*renamer_type)(void);
  GList *(*renamers)(GObject *);
  const char *(*renamer_name)(GObject *);
  char *(*process)(GObject *, gpointer, const char *, guint);
  GList *(*drop)(GObject *, GtkWidget *, gpointer, GList *);
  GObject *(*factory)(void);
  GList *(*providers)(GObject *, GType);
  GList *(*files)(GObject *, GtkWidget *, GList *);
  GList *(*folder)(GObject *, GtkWidget *, GObject *);
  GList *(*settings)(GObject *, GtkWidget *);
  GList *(*pages)(GObject *, GList *);
  GList *(*children)(GObject *);
  gboolean (*activate)(GObject *);
  const char *(*page_label)(GObject *);
} ExtensionApi;

static ExtensionApi extension_api;

static gboolean extensions_available(void) {
  static gboolean checked, ready;
  if (checked) {
    return ready;
  }
  checked = TRUE;
  GModule *lib = g_module_open("libthunarx-3.so.0", G_MODULE_BIND_LAZY);
  if (!lib) {
    return FALSE;
  }
#define LOAD(field, symbol)                                                            \
  if (!g_module_symbol(lib, "thunarx_" #symbol, (gpointer *)&extension_api.field)) {   \
    g_module_close(lib);                                                               \
    return FALSE;                                                                      \
  }
  LOAD(renamer_type, renamer_provider_get_type)
  LOAD(renamers, renamer_provider_get_renamers)
  LOAD(renamer_name, renamer_get_name)
  LOAD(process, renamer_process)
  LOAD(drop, menu_provider_get_dnd_menu_items)
  LOAD(info_type, file_info_get_type)
  LOAD(menu_type, menu_provider_get_type)
  LOAD(settings_type, preferences_provider_get_type)
  LOAD(pages_type, property_page_provider_get_type)
  LOAD(factory, provider_factory_get_default)
  LOAD(providers, provider_factory_list_providers)
  LOAD(files, menu_provider_get_file_menu_items)
  LOAD(folder, menu_provider_get_folder_menu_items)
  LOAD(settings, preferences_provider_get_menu_items)
  LOAD(pages, property_page_provider_get_pages)
  LOAD(children, menu_get_items)
  LOAD(activate, menu_item_activate)
  LOAD(page_label, property_page_get_label)
#undef LOAD
  g_module_make_resident(lib);
  g_module_close(lib);
  ready = TRUE;
  return TRUE;
}

typedef struct {
  GObject parent;
  GFile *file;
  GFileInfo *info;
} ExtensionFile;

typedef GObjectClass ExtensionFileClass;

/* Public virtual-method prefix of the ThunarxFileInfo interface. */
typedef struct {
  GTypeInterface base;
  char *(*name)(ExtensionFile *), *(*uri)(ExtensionFile *), *(*parent)(ExtensionFile *),
      *(*scheme)(ExtensionFile *), *(*mime)(ExtensionFile *);
  gboolean (*matches)(ExtensionFile *, const char *), (*directory)(ExtensionFile *);
  GFileInfo *(*info)(ExtensionFile *), *(*filesystem)(ExtensionFile *);
  GFile *(*location)(ExtensionFile *);
} FileMethods;

static char *extension_name(ExtensionFile *f) {
  return g_file_get_basename(f->file);
}

static char *extension_uri(ExtensionFile *f) {
  return g_file_get_uri(f->file);
}

static char *extension_parent(ExtensionFile *f) {
  GFile *parent = g_file_get_parent(f->file);
  char *uri = parent ? g_file_get_uri(parent) : NULL;
  g_clear_object(&parent);
  return uri;
}

static char *extension_scheme(ExtensionFile *f) {
  return g_file_get_uri_scheme(f->file);
}

static char *extension_mime(ExtensionFile *f) {
  const char *mime = g_file_info_get_content_type(f->info);
  return g_strdup(mime ? mime : "application/octet-stream");
}

static gboolean extension_matches(ExtensionFile *f, const char *mime) {
  const char *actual = g_file_info_get_content_type(f->info);
  return actual && g_content_type_is_a(actual, mime);
}

static gboolean extension_directory(ExtensionFile *f) {
  return g_file_info_get_file_type(f->info) == G_FILE_TYPE_DIRECTORY;
}

static GFileInfo *extension_info(ExtensionFile *f) {
  return g_object_ref(f->info);
}

static GFileInfo *extension_filesystem(ExtensionFile *f) {
  return g_file_query_filesystem_info(f->file, "filesystem::*", NULL, NULL);
}

static GFile *extension_location(ExtensionFile *f) {
  return g_object_ref(f->file);
}

static void extension_methods(gpointer iface, gpointer data) {
  (void)data;
  FileMethods *m = iface;
  m->name = extension_name;
  m->uri = extension_uri;
  m->parent = extension_parent;
  m->scheme = extension_scheme;
  m->mime = extension_mime;
  m->matches = extension_matches;
  m->directory = extension_directory;
  m->info = extension_info;
  m->filesystem = extension_filesystem;
  m->location = extension_location;
}
G_DEFINE_TYPE_WITH_CODE(ExtensionFile, extension_file, G_TYPE_OBJECT,
                        G_IMPLEMENT_INTERFACE(extension_api.info_type(),
                                              extension_methods))

static void extension_finalize(GObject *object) {
  ExtensionFile *file = (ExtensionFile *)object;
  g_clear_object(&file->info);
  g_clear_object(&file->file);
  G_OBJECT_CLASS(extension_file_parent_class)->finalize(object);
}

static void extension_file_class_init(ExtensionFileClass *klass) {
  klass->finalize = extension_finalize;
}

static void extension_file_init(ExtensionFile *self) {
  (void)self;
}

typedef struct ExtensionSession {
  GtkWidget *parent;
  DesktopCommand kind;
  GList *files;
  GHashTable *items;
  guint serial;
} ExtensionSession;

static void clear_extensions(ExtensionSession *s) {
  g_hash_table_remove_all(s->items);
  g_list_free_full(s->files, g_object_unref);
  s->files = NULL;
}

static void dispose_extensions(ExtensionSession *s) {
  if (!s) {
    return;
  }
  clear_extensions(s);
  g_hash_table_unref(s->items);
  if (s->parent) {
    gtk_widget_destroy(s->parent);
  }
  g_free(s);
}

static void append_extension(Desktop *d, ZxValue list, GObject *obj, const char *name,
                             gboolean enabled) {
  if (!name || !*name || strlen(name) > 8192 || list.heap->length >= 512) {
    return;
  }
  ExtensionSession *s = d->extensions;
  guint id = ++s->serial;
  g_hash_table_insert(s->items, GUINT_TO_POINTER(id), g_object_ref(obj));
  ZxRuntime *r = d->runtime;
  ZxValue row = zx_object(r, NULL, NULL, 0);
  put(r, row, "id", zx_number(id));
  put(r, row, "name", zx_utf8(r, name));
  put(r, row, "enabled", zx_boolean(enabled));
  zx_set(r, list, zx_number(list.heap->length), row);
}

static void append_menu(Desktop *d, ZxValue list, GList *items, const char *prefix,
                        unsigned depth) {
  for (GList *it = items; it && depth < 8 && list.heap->length < 512; it = it->next) {
    GObject *submenu = NULL;
    char *label = NULL;
    gboolean enabled = FALSE;
    g_object_get(it->data, "label", &label, "sensitive", &enabled, "menu", &submenu,
                 NULL);
    if (label) {
      GString *name = g_string_new(prefix);
      for (char *p = label; *p; p++) {
        if (*p == '_' && p[1]) {
          p++;
        }
        g_string_append_c(name, *p);
      }
      if (submenu) {
        g_string_append(name, " › ");
        append_menu(d, list, extension_api.children(submenu), name->str, depth + 1);
      } else {
        append_extension(d, list, it->data, name->str, enabled);
      }
      g_string_free(name, TRUE);
    }
    g_free(label);
    g_clear_object(&submenu);
  }
  g_list_free_full(items, g_object_unref);
}

static void list_providers(Desktop *d, ZxValue list) {
  ExtensionSession *s = d->extensions;
  if (!s->parent) {
    s->parent = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  }
  GObject *factory = extension_api.factory();
  GType type = s->kind == DESKTOP_RENAMERS      ? extension_api.renamer_type()
               : s->kind == DESKTOP_PAGES       ? extension_api.pages_type()
               : s->kind == DESKTOP_PREFERENCES ? extension_api.settings_type()
                                                : extension_api.menu_type();
  GList *providers = extension_api.providers(factory, type);
  for (GList *it = providers; it; it = it->next) {
    if (s->kind == DESKTOP_RENAMERS) {
      GList *renamers = extension_api.renamers(it->data);
      for (GList *item = renamers; item; item = item->next) {
        if (g_object_is_floating(item->data)) {
          g_object_ref_sink(item->data);
        }
        append_extension(d, list, item->data, extension_api.renamer_name(item->data),
                         TRUE);
      }
      g_list_free_full(renamers, g_object_unref);
    } else if (s->kind == DESKTOP_DROP_ACTIONS) {
      GList *items =
          extension_api.drop(it->data, s->parent, s->files->data, s->files->next);
      append_menu(d, list, items, "", 0);
    } else if (s->kind == DESKTOP_PAGES) {
      GList *pages = extension_api.pages(it->data, s->files);
      for (GList *page = pages; page; page = page->next) {
        if (g_object_is_floating(page->data)) {
          g_object_ref_sink(page->data);
        }
        append_extension(d, list, page->data, extension_api.page_label(page->data),
                         TRUE);
      }
      g_list_free_full(pages, g_object_unref);
    } else {
      GList *items = s->kind == DESKTOP_PREFERENCES
                         ? extension_api.settings(it->data, s->parent)
                     : s->kind == DESKTOP_FOLDER_ACTIONS
                         ? extension_api.folder(it->data, s->parent, s->files->data)
                         : extension_api.files(it->data, s->parent, s->files);
      append_menu(d, list, items, "", 0);
    }
  }
  g_list_free_full(providers, g_object_unref);
  g_object_unref(factory);
}

static gboolean accepts_selection(GAppInfo *app, GList *files) {
  const char *const *types = g_app_info_get_supported_types(app);
  if (!types || !*types) {
    return TRUE;
  }
  for (GList *it = files; it; it = it->next) {
    GFileInfo *info =
        g_file_query_info(it->data, "standard::content-type",
                          G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, NULL);
    const char *actual = info ? g_file_info_get_content_type(info) : NULL;
    gboolean match = FALSE;
    for (int i = 0; actual && types[i]; i++) {
      if (g_content_type_is_a(actual, types[i])) {
        match = TRUE;
        break;
      }
    }
    g_clear_object(&info);
    if (!match) {
      return FALSE;
    }
  }
  return TRUE;
}

static void list_send_to(Desktop *d, ZxValue list) {
  const char *const *dirs = g_get_system_data_dirs();
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (int i = -1; i < 0 || dirs[i]; i++) {
    char *dir = g_build_filename(i < 0 ? g_get_user_data_dir() : dirs[i], "Thunar",
                                 "sendto", NULL);
    GDir *entries = g_dir_open(dir, 0, NULL);
    const char *name;
    while (entries && list.heap->length < 512 && (name = g_dir_read_name(entries))) {
      if (!g_str_has_suffix(name, ".desktop") ||
          !g_hash_table_add(seen, g_strdup(name))) {
        continue;
      }
      char *path = g_build_filename(dir, name, NULL);
      GDesktopAppInfo *item = g_desktop_app_info_new_from_filename(path);
      g_free(path);
      if (!item) {
        continue;
      }
      GAppInfo *app = G_APP_INFO(item);
      if (!g_desktop_app_info_get_is_hidden(item) &&
          accepts_selection(app, d->extensions->files)) {
        append_extension(d, list, G_OBJECT(app), g_app_info_get_display_name(app),
                         TRUE);
      }
      g_object_unref(item);
    }
    if (entries) {
      g_dir_close(entries);
    }
    g_free(dir);
  }
  g_hash_table_unref(seen);
}

static ZxValue activate_extension(Desktop *d, ZxValue id) {
  ExtensionSession *s = d->extensions;
  ZxRuntime *r = d->runtime;
  if (id.type != ZX_NUMBER ||
      !(id.number >= 1 && id.number <= G_MAXINT && id.number == (int)id.number)) {
    return status(r, "invalid", "Invalid extension ID");
  }
  GObject *obj = g_hash_table_lookup(s->items, GUINT_TO_POINTER((guint)id.number));
  if (!obj) {
    return status(r, "missing", "This extension selection has expired");
  }
  GError *error = NULL;
  if (s->kind == DESKTOP_SEND_TO) {
    if (!g_app_info_launch(G_APP_INFO(obj), s->files, NULL, &error)) {
      return gio_error(r, error);
    }
  } else if (s->kind == DESKTOP_RENAMERS) {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        extension_api.renamer_name(obj), GTK_WINDOW(s->parent), GTK_DIALOG_MODAL,
        "Cancel", GTK_RESPONSE_CANCEL, "Preview", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                      GTK_WIDGET(obj));
    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(
        gtk_dialog_get_widget_for_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK));
    int response = gtk_dialog_run(GTK_DIALOG(dialog));
    ZxValue reply = response == GTK_RESPONSE_OK
                        ? status(r, NULL, NULL)
                        : status(r, "cancelled", "Rename cancelled");
    if (response == GTK_RESPONSE_OK) {
      ZxValue names = zx_array(r, NULL, 0);
      guint index = 0;
      for (GList *it = s->files; it; it = it->next, index++) {
        char *name = extension_name(it->data);
        char *text = g_filename_to_utf8(name, -1, NULL, NULL, NULL);
        char *next = text ? extension_api.process(obj, it->data, text, index) : NULL;
        g_free(name);
        g_free(text);
        if (!next || strlen(next) >= ZX_FS_PATH_CAPACITY) {
          g_free(next);
          reply =
              status(r, "invalid", "The renamer could not produce a valid filename");
          break;
        }
        zx_set(r, names, zx_number(index), fs_display(r, next));
        g_free(next);
      }
      put(r, reply, "names", names);
    }
    gtk_widget_destroy(dialog);
    clear_extensions(s);
    return reply;
  } else if (s->kind == DESKTOP_PAGES) {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        extension_api.page_label(obj), GTK_WINDOW(s->parent), GTK_DIALOG_MODAL, "Close",
        GTK_RESPONSE_CLOSE, NULL);
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))),
                      GTK_WIDGET(obj));
    gtk_widget_show_all(dialog);
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
  } else {
    gboolean enabled = FALSE;
    g_object_get(obj, "sensitive", &enabled, NULL);
    if (!enabled) {
      return status(r, "denied", "Extension item is disabled");
    }
    extension_api.activate(obj);
  }
  clear_extensions(s);
  return status(r, NULL, NULL);
}

static ZxValue extension_request(Desktop *d, DesktopCommand op, ZxValue option) {
  ZxRuntime *r = d->runtime;
  if (!d->extensions) {
    d->extensions = g_new0(ExtensionSession, 1);
    d->extensions->items =
        g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_object_unref);
  }
  ExtensionSession *s = d->extensions;
  if (op == DESKTOP_PUMP) {
    for (int i = 0; i < 16 && g_main_context_pending(NULL); i++) {
      g_main_context_iteration(NULL, FALSE);
    }
    return status(r, NULL, NULL);
  }
  if (op == DESKTOP_DISMISS) {
    clear_extensions(s);
    return status(r, NULL, NULL);
  }
  if (op == DESKTOP_ACTIVATE) {
    return activate_extension(d, option);
  }
  clear_extensions(s);
  s->kind = op;
  if (op != DESKTOP_SEND_TO && (!toolkit() || !extensions_available())) {
    return status(r, "unsupported", "Desktop extensions unavailable");
  }
  if (option.type != ZX_ARRAY || option.heap->length > 512 ||
      (op == DESKTOP_PREFERENCES ? option.heap->length != 0 : !option.heap->length) ||
      (op == DESKTOP_DROP_ACTIONS && option.heap->length < 2) ||
      (op == DESKTOP_FOLDER_ACTIONS && option.heap->length != 1)) {
    return status(r, "invalid", "Invalid extension selection");
  }
  for (size_t i = 0; i < option.heap->length; i++) {
    char path[ZX_FS_PATH_CAPACITY];
    int code = fs_decode(r, option.heap->items[i], path);
    if (code) {
      clear_extensions(s);
      return io_error(r, code);
    }
    int fd = fs_open_rooted(d->root, path);
    if (fd < 0) {
      int saved = errno;
      clear_extensions(s);
      return io_error(r, saved);
    }
    close(fd);
    GFile *file = g_file_new_for_path(path);
    if (op == DESKTOP_SEND_TO) {
      s->files = g_list_prepend(s->files, file);
    } else {
      ExtensionFile *f = g_object_new(extension_file_get_type(), NULL);
      f->file = file;
      GError *error = NULL;
      f->info = g_file_query_info(
          file, "standard::*,time::*,unix::*,access::*,metadata::*,trash::*",
          G_FILE_QUERY_INFO_NOFOLLOW_SYMLINKS, NULL, &error);
      if (!f->info) {
        g_object_unref(f);
        clear_extensions(s);
        return gio_error(r, error);
      }
      s->files = g_list_prepend(s->files, f);
    }
  }
  s->files = g_list_reverse(s->files);
  ZxValue list = zx_array(r, NULL, 0);
  if (op == DESKTOP_SEND_TO) {
    list_send_to(d, list);
  } else {
    list_providers(d, list);
  }
  ZxValue result = status(r, NULL, NULL);
  put(r, result, "items", list);
  return result;
}
