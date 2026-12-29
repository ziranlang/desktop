/* GTK's application chooser with a command entry. A new command becomes an
 * application of the user, which the same dialog can remove again. */
typedef struct {
  GtkWidget *dialog, *expander, *entry, *remember;
} Chooser;

static gboolean custom_application(GAppInfo *app) {
  const char *id = app ? g_app_info_get_id(app) : NULL;
  return id && g_str_has_prefix(id, "userapp-") && g_app_info_can_delete(app);
}

static void chooser_error(Chooser *chooser, const char *title, const char *detail) {
  GtkWidget *alert =
      gtk_message_dialog_new(GTK_WINDOW(chooser->dialog), GTK_DIALOG_MODAL,
                             GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", title);
  gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(alert), "%s", detail);
  gtk_dialog_run(GTK_DIALOG(alert));
  gtk_widget_destroy(alert);
}

static void chooser_remove(GtkMenuItem *item, gpointer data) {
  Chooser *chooser = data;
  GAppInfo *app = g_object_get_data(G_OBJECT(item), "application");
  GtkWidget *question = gtk_message_dialog_new(
      GTK_WINDOW(chooser->dialog), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
      GTK_BUTTONS_NONE, "Remove \"%s\"?", g_app_info_get_display_name(app));
  gtk_message_dialog_format_secondary_text(
      GTK_MESSAGE_DIALOG(question),
      "This removes the application launcher. The program stays installed.");
  gtk_dialog_add_buttons(GTK_DIALOG(question), "Cancel", GTK_RESPONSE_CANCEL, "Remove",
                         GTK_RESPONSE_OK, NULL);
  gtk_dialog_set_default_response(GTK_DIALOG(question), GTK_RESPONSE_CANCEL);
  int response = gtk_dialog_run(GTK_DIALOG(question));
  gtk_widget_destroy(question);
  if (response != GTK_RESPONSE_OK) {
    return;
  }
  if (!g_app_info_delete(app)) {
    chooser_error(chooser, "Cannot remove this application",
                  "Its launcher could not be deleted.");
  }
  gtk_app_chooser_refresh(GTK_APP_CHOOSER(chooser->dialog));
}

static void chooser_menu(GtkAppChooserWidget *widget, GtkMenu *menu, GAppInfo *app,
                         gpointer data) {
  (void)widget;
  if (!custom_application(app)) {
    return;
  }
  GtkWidget *item = gtk_menu_item_new_with_label("Remove application launcher");
  g_object_set_data_full(G_OBJECT(item), "application", g_object_ref(app),
                         g_object_unref);
  g_signal_connect(item, "activate", G_CALLBACK(chooser_remove), data);
  gtk_widget_show(item);
  gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

static gboolean chooser_command(Chooser *chooser) {
  return gtk_expander_get_expanded(GTK_EXPANDER(chooser->expander)) &&
         gtk_entry_get_text_length(GTK_ENTRY(chooser->entry)) > 0;
}

/* GTK enables Select for a highlighted application only. */
static void chooser_ready(GObject *source, GParamSpec *property, gpointer data) {
  (void)source;
  (void)property;
  Chooser *chooser = data;
  g_autoptr(GAppInfo) app =
      gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(chooser->dialog));
  gtk_dialog_set_response_sensitive(GTK_DIALOG(chooser->dialog), GTK_RESPONSE_OK,
                                    app || chooser_command(chooser));
}

/* The dialog hands every key to its search field. Offer keys typed in the
 * command entry to that entry first. */
static gboolean chooser_key(GtkWidget *dialog, GdkEvent *event, gpointer data) {
  Chooser *chooser = data;
  return event->type == GDK_KEY_PRESS && gtk_widget_has_focus(chooser->entry) &&
         gtk_window_propagate_key_event(GTK_WINDOW(dialog), &event->key);
}

static void chooser_browse(GtkButton *button, gpointer data) {
  (void)button;
  Chooser *chooser = data;
  GtkWidget *files = gtk_file_chooser_dialog_new(
      "Select an Application", GTK_WINDOW(chooser->dialog),
      GTK_FILE_CHOOSER_ACTION_OPEN, "Cancel", GTK_RESPONSE_CANCEL, "Open",
      GTK_RESPONSE_ACCEPT, NULL);
  gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(files), "/usr/bin");
  if (gtk_dialog_run(GTK_DIALOG(files)) == GTK_RESPONSE_ACCEPT) {
    g_autofree char *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(files));
    g_autofree char *quoted = path ? g_shell_quote(path) : NULL;
    if (quoted) {
      gboolean plain = !strpbrk(path, " \t\"'\\$`%&;<>()|*?#~");
      gtk_entry_set_text(GTK_ENTRY(chooser->entry), plain ? path : quoted);
    }
  }
  gtk_widget_destroy(files);
}

static GAppInfo *chooser_create(Chooser *chooser, const char *mime, gboolean link) {
  const char *command = gtk_entry_get_text(GTK_ENTRY(chooser->entry));
  GError *error = NULL;
  g_auto(GStrv) argv = NULL;
  if (!g_shell_parse_argv(command, NULL, &argv, &error)) {
    chooser_error(chooser, "Check the command", error->message);
    g_clear_error(&error);
    return NULL;
  }
  g_autofree char *program = g_find_program_in_path(argv[0]);
  if (!program) {
    chooser_error(chooser, "Program not found", argv[0]);
    return NULL;
  }
  g_autofree char *name = g_path_get_basename(argv[0]);
  GAppInfo *app = g_app_info_create_from_commandline(
      command, name, link ? G_APP_INFO_CREATE_SUPPORTS_URIS : G_APP_INFO_CREATE_NONE,
      &error);
  /* Adding the type saves the launcher and gives it an ID. */
  if (!app || !g_app_info_add_supports_type(app, mime, &error)) {
    chooser_error(chooser, "Cannot add this application",
                  error ? error->message : "The launcher could not be saved.");
    g_clear_error(&error);
    g_clear_object(&app);
  }
  return app;
}

static ZxValue choose(ZxRuntime *r, const char *mime, gboolean link, gboolean offer) {
  if (!toolkit()) {
    return status(r, "unavailable", "No application chooser display");
  }
  offer = offer && !g_content_type_is_unknown(mime);
  Chooser chooser = {0};
  chooser.dialog =
      gtk_app_chooser_dialog_new_for_content_type(NULL, GTK_DIALOG_MODAL, mime);
  GtkWidget *widget =
      gtk_app_chooser_dialog_get_widget(GTK_APP_CHOOSER_DIALOG(chooser.dialog));
  g_signal_connect(widget, "populate-popup", G_CALLBACK(chooser_menu), &chooser);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  chooser.expander = gtk_expander_new_with_mnemonic("Use a custom co_mmand");
  chooser.entry = gtk_entry_new();
  gtk_entry_set_activates_default(GTK_ENTRY(chooser.entry), TRUE);
  GtkWidget *browse = gtk_button_new_with_mnemonic("_Browse…");
  gtk_box_pack_start(GTK_BOX(box), chooser.entry, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(box), browse, FALSE, FALSE, 0);
  gtk_container_add(GTK_CONTAINER(chooser.expander), box);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(chooser.dialog));
  GtkWidget *extras = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_container_set_border_width(GTK_CONTAINER(extras), 6);
  gtk_box_pack_start(GTK_BOX(extras), chooser.expander, FALSE, FALSE, 0);
  if (offer) {
    chooser.remember =
        gtk_check_button_new_with_mnemonic("Use as _default for this kind of file");
    gtk_box_pack_start(GTK_BOX(extras), chooser.remember, FALSE, FALSE, 0);
  }
  gtk_widget_show_all(extras);
  gtk_box_pack_end(GTK_BOX(content), extras, FALSE, FALSE, 0);
  g_signal_connect(browse, "clicked", G_CALLBACK(chooser_browse), &chooser);
  g_signal_connect_after(widget, "application-selected", G_CALLBACK(chooser_ready),
                         &chooser);
  g_signal_connect(chooser.entry, "notify::text", G_CALLBACK(chooser_ready), &chooser);
  g_signal_connect(chooser.expander, "notify::expanded", G_CALLBACK(chooser_ready),
                   &chooser);
  g_signal_connect(chooser.dialog, "event", G_CALLBACK(chooser_key), &chooser);
  /* The entry appears when the expander opens. */
  g_signal_connect_after(chooser.entry, "map", G_CALLBACK(gtk_widget_grab_focus), NULL);
  GAppInfo *app = NULL;
  while (!app && gtk_dialog_run(GTK_DIALOG(chooser.dialog)) == GTK_RESPONSE_OK) {
    app = chooser_command(&chooser)
              ? chooser_create(&chooser, mime, link)
              : gtk_app_chooser_get_app_info(GTK_APP_CHOOSER(chooser.dialog));
  }
  gboolean remember =
      app && offer && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(chooser.remember));
  gtk_widget_destroy(chooser.dialog);
  if (!app) {
    return status(r, "cancelled", "No application selected");
  }
  ZxValue result;
  GError *error = NULL;
  if (!g_app_info_get_id(app)) {
    result = status(r, "unsupported", "The selected application has no desktop ID");
  } else if (remember && !g_app_info_set_as_default_for_type(app, mime, &error)) {
    result = gio_error(r, error);
  } else {
    result = status(r, NULL, NULL);
    put(r, result, "handler", handler(r, app));
  }
  g_object_unref(app);
  return result;
}
