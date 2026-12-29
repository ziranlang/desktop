#include <gio/gio.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../window-group.h"

int main(int argc, char **argv) {
  g_assert_cmpint(argc, ==, 3);
  int root = open(argv[1], O_RDONLY);
  g_assert_cmpint(root, >=, 0);
  g_autoptr(GError) error = NULL;
  WindowGroup *group = windows_join(root, &error);
  g_assert_no_error(error);
  close(root);
  if (!strcmp(argv[2], "send")) {
    g_assert_true(windows_notify(group, &error));
    g_assert_no_error(error);
  } else {
    g_assert_true(g_dbus_connection_flush_sync(group->connection, NULL, &error));
    g_assert_true(g_file_set_contents(argv[2], "ready", -1, &error));
  }
  gint64 end = g_get_monotonic_time() + 1500000;
  while (!group->requested && g_get_monotonic_time() < end) {
    g_main_context_iteration(NULL, FALSE);
    g_usleep(5000);
  }
  g_assert_cmpint(group->requested, ==, !strcmp(argv[2], "same"));
  windows_leave(group);
  return 0;
}
