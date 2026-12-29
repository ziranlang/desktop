/* Start Xfce's volume manager for new devices while the application polls, one
 * device at a time. udev must report the device before thunar-volman sees it. */
#include <sys/wait.h>

#define VOLUME_MANAGER "thunar-volman"

/* The part of the stable libudev.so.1 interface used here. */
typedef struct {
  void *(*udev_new)(void);
  void *(*udev_unref)(void *);
  void *(*udev_monitor_new_from_netlink)(void *, const char *);
  void *(*udev_monitor_unref)(void *);
  int (*udev_monitor_filter_add_match_subsystem_devtype)(void *, const char *,
                                                         const char *);
  int (*udev_monitor_enable_receiving)(void *);
  void *(*udev_monitor_receive_device)(void *);
  const char *(*udev_device_get_action)(void *);
  const char *(*udev_device_get_syspath)(void *);
  const char *(*udev_device_get_property_value)(void *, const char *);
  void *(*udev_device_unref)(void *);
} UdevApi;

typedef struct VolumeManager {
  UdevApi api;
  GModule *library;
  void *udev, *monitor;
  GQueue added;
  GPid child;
} VolumeManager;

static void vm_free(VolumeManager *vm) {
  if (!vm) {
    return;
  }
  if (vm->monitor) {
    vm->api.udev_monitor_unref(vm->monitor);
  }
  if (vm->udev) {
    vm->api.udev_unref(vm->udev);
  }
  if (vm->library) {
    g_module_close(vm->library);
  }
  g_queue_clear_full(&vm->added, g_free);
  g_free(vm);
}

static VolumeManager *vm_open(void) {
  VolumeManager *vm = g_new0(VolumeManager, 1);
  vm->library = g_module_open("libudev.so.1", G_MODULE_BIND_LAZY);
#define VM_LOAD(name)                                                                  \
  (vm->library && g_module_symbol(vm->library, #name, (gpointer *)&vm->api.name))
  if (!VM_LOAD(udev_new) || !VM_LOAD(udev_unref) ||
      !VM_LOAD(udev_monitor_new_from_netlink) || !VM_LOAD(udev_monitor_unref) ||
      !VM_LOAD(udev_monitor_filter_add_match_subsystem_devtype) ||
      !VM_LOAD(udev_monitor_enable_receiving) ||
      !VM_LOAD(udev_monitor_receive_device) || !VM_LOAD(udev_device_get_action) ||
      !VM_LOAD(udev_device_get_syspath) || !VM_LOAD(udev_device_get_property_value) ||
      !VM_LOAD(udev_device_unref)) {
    vm_free(vm);
    return NULL;
  }
#undef VM_LOAD
  static const char *const subsystems[] = {"block", "input", "usb"};
  vm->udev = vm->api.udev_new();
  vm->monitor =
      vm->udev ? vm->api.udev_monitor_new_from_netlink(vm->udev, "udev") : NULL;
  gboolean ready = vm->monitor != NULL;
  for (guint i = 0; ready && i < G_N_ELEMENTS(subsystems); i++) {
    ready = vm->api.udev_monitor_filter_add_match_subsystem_devtype(
                vm->monitor, subsystems[i], NULL) >= 0;
  }
  if (!ready || vm->api.udev_monitor_enable_receiving(vm->monitor) < 0) {
    vm_free(vm);
    return NULL;
  }
  return vm;
}

static gboolean vm_property(VolumeManager *vm, void *device, const char *name) {
  const char *value = vm->api.udev_device_get_property_value(device, name);
  return value && (!strcmp(value, "1") || !g_ascii_strcasecmp(value, "true"));
}

static void vm_receive(VolumeManager *vm) {
  void *device;
  for (int i = 0;
       i < 256 && (device = vm->api.udev_monitor_receive_device(vm->monitor)); i++) {
    const char *action = vm->api.udev_device_get_action(device);
    const char *path = vm->api.udev_device_get_syspath(device);
    if (action && path) {
      GList *known =
          g_queue_find_custom(&vm->added, path, (GCompareFunc)(void (*)(void))strcmp);
      /* An optical drive stays connected and changes when it gets a disc. */
      gboolean disc = !strcmp(action, "change") &&
                      vm_property(vm, device, "ID_CDROM") &&
                      vm_property(vm, device, "ID_CDROM_MEDIA");
      if (!strcmp(action, "remove") && known) {
        g_free(known->data);
        g_queue_delete_link(&vm->added, known);
      } else if ((!strcmp(action, "add") || disc) && !known && vm->added.length < 512) {
        g_queue_push_tail(&vm->added, g_strdup(path));
      }
    }
    vm->api.udev_device_unref(device);
  }
}

static ZxValue vm_poll(ZxRuntime *r, VolumeManager **state) {
  VolumeManager *vm = *state;
  if (!vm) {
    vm = *state = vm_open();
    if (!vm) {
      return status(r, "unavailable", "Cannot watch for new devices with udev");
    }
  }
  vm_receive(vm);
  if (vm->child && waitpid(vm->child, NULL, WNOHANG)) {
    vm->child = 0;
  }
  if (!vm->child && !g_queue_is_empty(&vm->added)) {
    g_autofree char *path = g_queue_pop_head(&vm->added);
    char *argv[] = {VOLUME_MANAGER, "--device-added", path, NULL};
    GError *error = NULL;
    if (!g_spawn_async("/", argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD,
                       NULL, NULL, &vm->child, &error)) {
      vm->child = 0;
      g_queue_clear_full(&vm->added, g_free);
      g_queue_init(&vm->added);
      if (g_error_matches(error, G_SPAWN_ERROR, G_SPAWN_ERROR_NOENT)) {
        g_error_free(error);
        return status(r, "missing", "Install thunar-volman to manage new devices");
      }
      return gio_error(r, error);
    }
  }
  return status(r, NULL, NULL);
}
