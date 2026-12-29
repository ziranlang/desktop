#include "commands.h"
#include <ziran_value.h>

static zx_value failure(const char *code, const char *message) {
  zx_value reply = zxv_object();
  zxv_set(reply, zxv_string("ok"), zxv_boolean(0));
  zxv_set(reply, zxv_string("error"), zxv_string(code));
  zxv_set(reply, zxv_string("message"), zxv_string(message));
  return reply;
}

static int object(zx_value value) {
  return zxv_equal(zxv_typeof(value), zxv_string("object")) &&
         !zxv_equal(value, zxv_null()) && !zxv_is_array(value);
}

static int text(zx_value value, int max) {
  return zxv_is_string(value) && zxv_length(value) > 0 && zxv_length(value) <= max &&
         zxv_as_number(zxv_method1(value, "indexOf", zxv_char(0))) < 0;
}

static zx_value capabilities(zx_value flags) {
  int bits = zxv_is_number(flags) ? (int)zxv_as_number(flags) : 0;
  zx_value result = zxv_object();
  zxv_set(result, zxv_string("ok"), zxv_boolean(1));
  zxv_set(result, zxv_string("handlers"), zxv_boolean((bits & DESKTOP_FILES) != 0));
  zxv_set(result, zxv_string("choose"), zxv_boolean((bits & DESKTOP_DIALOG) != 0));
  zxv_set(result, zxv_string("icons"), zxv_boolean((bits & DESKTOP_ICONS) != 0));
  zxv_set(result, zxv_string("thumbnails"),
          zxv_boolean((bits & DESKTOP_PREVIEWS) != 0));
  zxv_set(result, zxv_string("terminal"), zxv_boolean((bits & DESKTOP_SHELL) != 0));
  zxv_set(result, zxv_string("volumes"), zxv_boolean((bits & DESKTOP_MOUNTS) != 0));
  zxv_set(result, zxv_string("links"), zxv_boolean((bits & DESKTOP_LINKS) != 0));
  zxv_set(result, zxv_string("windowGroup"),
          zxv_boolean((bits & DESKTOP_WINDOW_GROUP) != 0));
  zxv_set(result, zxv_string("newWindow"),
          zxv_boolean((bits & DESKTOP_NEW_WINDOW) != 0));
  zxv_set(result, zxv_string("activity"), zxv_boolean((bits & DESKTOP_ACTIVITY) != 0));
  zxv_set(result, zxv_string("launchers"),
          zxv_boolean((bits & DESKTOP_LAUNCHERS) != 0));
  zxv_set(result, zxv_string("serverSpace"),
          zxv_boolean((bits & DESKTOP_SERVER_SPACE) != 0));
  zxv_set(result, zxv_string("catfish"), zxv_boolean((bits & DESKTOP_CATFISH) != 0));
  zxv_set(result, zxv_string("launcherEditor"),
          zxv_boolean((bits & DESKTOP_EDITOR) != 0));
  zxv_set(result, zxv_string("fileManager"),
          zxv_boolean((bits & DESKTOP_MANAGER) != 0));
  zxv_set(result, zxv_string("network"), zxv_boolean((bits & DESKTOP_NETWORK) != 0));
  zxv_set(result, zxv_string("devices"), zxv_boolean((bits & DESKTOP_DEVICES) != 0));
  zxv_set(result, zxv_string("recent"), zxv_boolean((bits & DESKTOP_HISTORY) != 0));
  zxv_set(result, zxv_string("actions"), zxv_boolean((bits & DESKTOP_DEVICES) != 0));
  zxv_set(result, zxv_string("extensions"),
          zxv_boolean((bits & DESKTOP_EXTENSIONS) != 0));
  return result;
}

static int operation(zx_value op) {
  if (zxv_equal(op, zxv_string("inspectLauncher"))) {
    return DESKTOP_INSPECT_LAUNCHER;
  }
  if (zxv_equal(op, zxv_string("runLauncher"))) {
    return DESKTOP_RUN_LAUNCHER;
  }
  if (zxv_equal(op, zxv_string("editLauncher"))) {
    return DESKTOP_EDIT_LAUNCHER;
  }
  if (zxv_equal(op, zxv_string("openTabs"))) {
    return DESKTOP_WINDOWS_OPEN_TABS;
  }
  if (zxv_equal(op, zxv_string("selectTabs"))) {
    return DESKTOP_WINDOWS_SELECT_TABS;
  }
  if (zxv_equal(op, zxv_string("pollTabs"))) {
    return DESKTOP_WINDOWS_POLL_TABS;
  }
  if (zxv_equal(op, zxv_string("pollWindows"))) {
    return DESKTOP_WINDOWS_POLL;
  }
  if (zxv_equal(op, zxv_string("closeWindows"))) {
    return DESKTOP_WINDOWS_CLOSE;
  }
  if (zxv_equal(op, zxv_string("pollVolumeManager"))) {
    return DESKTOP_VOLUME_MANAGER;
  }
  if (zxv_equal(op, zxv_string("pollFileManager"))) {
    return DESKTOP_MANAGER_POLL;
  }
  if (zxv_equal(op, zxv_string("capabilities"))) {
    return DESKTOP_CAPABILITIES;
  }
  if (zxv_equal(op, zxv_string("handlers"))) {
    return DESKTOP_HANDLERS;
  }
  if (zxv_equal(op, zxv_string("open"))) {
    return DESKTOP_OPEN;
  }
  if (zxv_equal(op, zxv_string("setDefault"))) {
    return DESKTOP_SET_DEFAULT;
  }
  if (zxv_equal(op, zxv_string("choose"))) {
    return DESKTOP_CHOOSE;
  }
  if (zxv_equal(op, zxv_string("terminal"))) {
    return DESKTOP_TERMINAL;
  }
  if (zxv_equal(op, zxv_string("volumes"))) {
    return DESKTOP_VOLUMES;
  }
  if (zxv_equal(op, zxv_string("themeIcon"))) {
    return DESKTOP_THEME_ICON;
  }
  if (zxv_equal(op, zxv_string("icon"))) {
    return DESKTOP_ICON;
  }
  if (zxv_equal(op, zxv_string("thumbnail"))) {
    return DESKTOP_THUMBNAIL;
  }
  if (zxv_equal(op, zxv_string("release"))) {
    return DESKTOP_RELEASE;
  }
  if (zxv_equal(op, zxv_string("newWindow"))) {
    return DESKTOP_WINDOW;
  }
  if (zxv_equal(op, zxv_string("activity"))) {
    return DESKTOP_ACTIVITY_SAMPLE;
  }
  if (zxv_equal(op, zxv_string("devices"))) {
    return DESKTOP_DEVICES_LIST;
  }
  if (zxv_equal(op, zxv_string("mount"))) {
    return DESKTOP_MOUNT;
  }
  if (zxv_equal(op, zxv_string("unmount"))) {
    return DESKTOP_UNMOUNT;
  }
  if (zxv_equal(op, zxv_string("eject"))) {
    return DESKTOP_EJECT;
  }
  if (zxv_equal(op, zxv_string("connect"))) {
    return DESKTOP_CONNECT;
  }
  if (zxv_equal(op, zxv_string("pollDevice"))) {
    return DESKTOP_DEVICE_POLL;
  }
  if (zxv_equal(op, zxv_string("cancelDevice"))) {
    return DESKTOP_DEVICE_CANCEL;
  }
  if (zxv_equal(op, zxv_string("action"))) {
    return DESKTOP_ACTION;
  }
  if (zxv_equal(op, zxv_string("fileActions"))) {
    return DESKTOP_FILE_ACTIONS;
  }
  if (zxv_equal(op, zxv_string("folderActions"))) {
    return DESKTOP_FOLDER_ACTIONS;
  }
  if (zxv_equal(op, zxv_string("extensionSettings"))) {
    return DESKTOP_PREFERENCES;
  }
  if (zxv_equal(op, zxv_string("propertyPages"))) {
    return DESKTOP_PAGES;
  }
  if (zxv_equal(op, zxv_string("sendTo"))) {
    return DESKTOP_SEND_TO;
  }
  if (zxv_equal(op, zxv_string("activateExtension"))) {
    return DESKTOP_ACTIVATE;
  }
  if (zxv_equal(op, zxv_string("dismissExtensions"))) {
    return DESKTOP_DISMISS;
  }
  if (zxv_equal(op, zxv_string("pumpExtensions"))) {
    return DESKTOP_PUMP;
  }
  if (zxv_equal(op, zxv_string("renamers"))) {
    return DESKTOP_RENAMERS;
  }
  if (zxv_equal(op, zxv_string("dropActions"))) {
    return DESKTOP_DROP_ACTIONS;
  }
  if (zxv_equal(op, zxv_string("recent"))) {
    return DESKTOP_RECENT;
  }
  if (zxv_equal(op, zxv_string("forgetRecent"))) {
    return DESKTOP_FORGET_RECENT;
  }
  if (zxv_equal(op, zxv_string("browseMounted"))) {
    return DESKTOP_MOUNTED_BROWSE;
  }
  if (zxv_equal(op, zxv_string("moveToServer"))) {
    return DESKTOP_MOVE_TO_SERVER;
  }
  if (zxv_equal(op, zxv_string("moveToLocal"))) {
    return DESKTOP_MOVE_TO_LOCAL;
  }
  if (zxv_equal(op, zxv_string("download"))) {
    return DESKTOP_DOWNLOAD;
  }
  if (zxv_equal(op, zxv_string("upload"))) {
    return DESKTOP_UPLOAD;
  }
  if (zxv_equal(op, zxv_string("createRemoteFile"))) {
    return DESKTOP_REMOTE_CREATE;
  }
  if (zxv_equal(op, zxv_string("createRemoteFolder"))) {
    return DESKTOP_REMOTE_MKDIR;
  }
  if (zxv_equal(op, zxv_string("restoreMove"))) {
    return DESKTOP_RESTORE_MOVE;
  }
  if (zxv_equal(op, zxv_string("restoreReplacement"))) {
    return DESKTOP_RESTORE_REPLACEMENT;
  }
  if (zxv_equal(op, zxv_string("restoreTrashedRemote"))) {
    return DESKTOP_REMOTE_RESTORE;
  }
  if (zxv_equal(op, zxv_string("removeDownload"))) {
    return DESKTOP_REMOVE_DOWNLOAD;
  }
  if (zxv_equal(op, zxv_string("removeCreatedRemote"))) {
    return DESKTOP_REMOTE_UNCREATE;
  }
  if (zxv_equal(op, zxv_string("resolveRemote"))) {
    return DESKTOP_REMOTE_RESOLVE;
  }
  if (zxv_equal(op, zxv_string("linkRemote"))) {
    return DESKTOP_REMOTE_LINK;
  }
  if (zxv_equal(op, zxv_string("chmodRemote"))) {
    return DESKTOP_REMOTE_CHMOD;
  }
  if (zxv_equal(op, zxv_string("renameRemote"))) {
    return DESKTOP_REMOTE_RENAME;
  }
  if (zxv_equal(op, zxv_string("copyRemote"))) {
    return DESKTOP_REMOTE_COPY;
  }
  if (zxv_equal(op, zxv_string("moveRemote"))) {
    return DESKTOP_REMOTE_MOVE;
  }
  if (zxv_equal(op, zxv_string("previewText"))) {
    return DESKTOP_REMOTE_TEXT;
  }
  if (zxv_equal(op, zxv_string("previewImage"))) {
    return DESKTOP_REMOTE_IMAGE;
  }
  if (zxv_equal(op, zxv_string("openRemote"))) {
    return DESKTOP_REMOTE_OPEN;
  }
  if (zxv_equal(op, zxv_string("trashRemote"))) {
    return DESKTOP_REMOTE_TRASH;
  }
  if (zxv_equal(op, zxv_string("deleteRemote"))) {
    return DESKTOP_REMOTE_DELETE;
  }
  if (zxv_equal(op, zxv_string("browseNetwork"))) {
    return DESKTOP_NETWORK_BROWSE;
  }
  if (zxv_equal(op, zxv_string("pollNetwork"))) {
    return DESKTOP_NETWORK_POLL;
  }
  if (zxv_equal(op, zxv_string("cancelNetwork"))) {
    return DESKTOP_NETWORK_CANCEL;
  }
  return -1;
}

static int handler(zx_value item) {
  return object(item) && text(zxv_get(item, zxv_string("id")), 255) &&
         zxv_is_string(zxv_get(item, zxv_string("name")));
}

static int valid_list(zx_value list, int volumes) {
  if (!zxv_is_array(list) || zxv_length(list) > (volumes ? 256 : 512)) {
    return 0;
  }
  for (int i = 0; i < zxv_length(list); i++) {
    zx_value item = zxv_get(list, zxv_number(i));
    if (volumes) {
      if (!object(item)) {
        return 0;
      }
      zx_value path = zxv_get(item, zxv_string("path"));
      zx_value removable = zxv_get(item, zxv_string("removable"));
      if (!text(path, 16383) || zxv_char_code(path, 0) != '/' ||
          !zxv_is_string(zxv_get(item, zxv_string("name"))) ||
          !zxv_is_number(zxv_get(item, zxv_string("size"))) ||
          !zxv_is_number(zxv_get(item, zxv_string("free"))) ||
          (!zxv_equal(removable, zxv_boolean(1)) &&
           !zxv_equal(removable, zxv_boolean(0)))) {
        return 0;
      }
    } else if (!handler(item)) {
      return 0;
    }
  }
  return 1;
}

static int valid_id(zx_value id) {
  if (!zxv_is_number(id)) {
    return 0;
  }
  double n = zxv_as_number(id);
  return n >= 1 && n <= 2147483647 && n == (int)n;
}

static int is_boolean(zx_value v) {
  return zxv_equal(v, zxv_boolean(0)) || zxv_equal(v, zxv_boolean(1));
}

static int device_path(zx_value path) {
  return zxv_equal(path, zxv_string("")) ||
         (text(path, 16383) && zxv_char_code(path, 0) == '/');
}

static int optional_uri(zx_value object_value) {
  zx_value uri = zxv_get(object_value, zxv_string("uri"));
  return zxv_equal(uri, zxv_undefined()) || text(uri, 8192);
}

static int valid_devices(zx_value items) {
  if (!zxv_is_array(items) || zxv_length(items) > 256) {
    return 0;
  }
  for (int i = 0; i < zxv_length(items); i++) {
    zx_value device = zxv_get(items, zxv_number(i));
    if (!object(device)) {
      return 0;
    }
    zx_value uuid = zxv_get(device, zxv_string("uuid"));
    zx_value volume = zxv_get(device, zxv_string("volumeId"));
    zx_value stop = zxv_get(device, zxv_string("stop"));
    if ((!zxv_equal(uuid, zxv_undefined()) && !text(uuid, 256)) ||
        (!zxv_equal(stop, zxv_undefined()) && !text(stop, 16)) ||
        (!zxv_equal(volume, zxv_undefined()) && !valid_id(volume)) ||
        !valid_id(zxv_get(device, zxv_string("id"))) ||
        !text(zxv_get(device, zxv_string("name")), 8192) || !optional_uri(device) ||
        !device_path(zxv_get(device, zxv_string("path"))) ||
        !is_boolean(zxv_get(device, zxv_string("mounted"))) ||
        !is_boolean(zxv_get(device, zxv_string("canMount"))) ||
        !is_boolean(zxv_get(device, zxv_string("shouldAutomount"))) ||
        !is_boolean(zxv_get(device, zxv_string("canUnmount"))) ||
        !is_boolean(zxv_get(device, zxv_string("canEject")))) {
      return 0;
    }
  }
  return 1;
}

zx_value desktop_request(zx_value request) {
  if (!object(request)) {
    return failure("invalid", "Expected a desktop request");
  }
  int op = operation(zxv_get(request, zxv_string("op")));
  if (op < 0) {
    return failure("invalid", "Unknown desktop operation");
  }
  zx_value path = zxv_get(request, zxv_string("path"));
  zx_value uri = zxv_get(request, zxv_string("uri"));
  zx_value option = zxv_undefined();
  int link = !zxv_equal(uri, zxv_undefined());
  if (op == DESKTOP_THEME_ICON) {
    path = zxv_get(request, zxv_string("name"));
    option = zxv_get(request, zxv_string("size"));
    double size = zxv_is_number(option) ? zxv_as_number(option) : 0;
    if (link || !text(path, 255) ||
        !(size >= 1 && size <= DESKTOP_MAX_SIZE && size == (int)size)) {
      return failure("invalid", "Expected a theme icon name and size");
    }
  } else if (op == DESKTOP_VOLUME_MANAGER) {
    if (link || !zxv_equal(path, zxv_undefined())) {
      return failure("invalid", "Expected no location");
    }
  } else if (op >= DESKTOP_WINDOWS_POLL && op <= DESKTOP_WINDOWS_POLL_TABS) {
    if (link || !zxv_equal(path, zxv_undefined())) {
      return failure("invalid", "Unexpected window location");
    }
    if (op == DESKTOP_WINDOWS_OPEN_TABS || op == DESKTOP_WINDOWS_SELECT_TABS) {
      option = zxv_get(request, zxv_string("paths"));
      if (!zxv_is_array(option) || !zxv_length(option) || zxv_length(option) > 512) {
        return failure("invalid", "Expected tab locations");
      }
      for (int i = 0; i < zxv_length(option); i++) {
        zx_value item = zxv_get(option, zxv_number(i));
        if (!text(item, 16383) || zxv_char_code(item, 0) != '/') {
          return failure("invalid", "Expected absolute tab paths");
        }
      }
    }
  } else if (op >= DESKTOP_MOUNTED_BROWSE) {
    if (!zxv_equal(path, zxv_undefined()) || !text(uri, 8192)) {
      return failure("invalid", "Expected a mounted address");
    }
    if (op == DESKTOP_MOUNTED_BROWSE) {
      option = zxv_get(request, zxv_string("pageSize"));
      if (!zxv_equal(option, zxv_undefined())) {
        double count = zxv_is_number(option) ? zxv_as_number(option) : 0;
        if (!(count >= 1 && count <= 16384 && count == (int)count)) {
          return failure("invalid", "Invalid network page size");
        }
      }
      zx_value space = zxv_get(request, zxv_string("space"));
      if (!zxv_equal(space, zxv_undefined()) && !is_boolean(space)) {
        return failure("invalid", "Expected a free space flag");
      }
      if (zxv_equal(space, zxv_boolean(1))) {
        zx_value pair = zxv_array();
        zxv_set(pair, zxv_number(0), option);
        zxv_set(pair, zxv_number(1), space);
        option = pair;
      }
    } else if (op == DESKTOP_REMOVE_DOWNLOAD) {
      option = zxv_get(request, zxv_string("source"));
      if (!text(option, 16383) || zxv_char_code(option, 0) != '/') {
        return failure("invalid", "Expected an absolute download path");
      }
    } else if (op == DESKTOP_RESTORE_REPLACEMENT || op == DESKTOP_RESTORE_MOVE) {
      option = zxv_get(request, zxv_string("token"));
      if (!text(option, 36) || zxv_length(option) != 36) {
        return failure("invalid", "Expected a saved file version");
      }
    } else if (op == DESKTOP_REMOTE_UNCREATE || op == DESKTOP_REMOTE_RESTORE) {
      option = zxv_get(request, zxv_string("digest"));
      if (!text(option, 64) || zxv_length(option) != 64) {
        return failure("invalid", "Expected the original contents digest");
      }
    } else if (op == DESKTOP_REMOTE_LINK) {
      zx_value name = zxv_get(request, zxv_string("name"));
      zx_value destination = zxv_get(request, zxv_string("destination"));
      if (!text(name, 8192) || !text(destination, 8192)) {
        return failure("invalid", "Expected a link name and destination folder");
      }
      option = zxv_array();
      zxv_set(option, zxv_number(0), destination);
      zxv_set(option, zxv_number(1), name);
    } else if (op == DESKTOP_REMOTE_CHMOD) {
      option = zxv_get(request, zxv_string("mode"));
      double mode = zxv_is_number(option) ? zxv_as_number(option) : -1;
      if (!(mode >= 0 && mode <= 0777 && mode == (int)mode)) {
        return failure("invalid", "Expected server permission bits");
      }
      zx_value files = zxv_get(request, zxv_string("fileMode"));
      if (!zxv_equal(files, zxv_undefined())) {
        double value = zxv_is_number(files) ? zxv_as_number(files) : -1;
        if (!(value >= 0 && value <= 0777 && value == (int)value)) {
          return failure("invalid", "Expected enclosed file permissions");
        }
        zx_value pair = zxv_array();
        zxv_set(pair, zxv_number(0), option);
        zxv_set(pair, zxv_number(1), files);
        option = pair;
      }
    } else if (op == DESKTOP_REMOTE_OPEN) {
      option = zxv_get(request, zxv_string("handler"));
      if (!zxv_equal(option, zxv_undefined()) && !text(option, 255)) {
        return failure("invalid", "Invalid handler ID");
      }
    } else if (op == DESKTOP_REMOTE_CREATE || op == DESKTOP_REMOTE_MKDIR ||
               op == DESKTOP_REMOTE_RENAME) {
      option = zxv_get(request, zxv_string("name"));
      if (!text(option, 8192)) {
        return failure("invalid", "Expected a name");
      }
    } else if (op == DESKTOP_REMOTE_COPY || op == DESKTOP_REMOTE_MOVE) {
      option = zxv_get(request, zxv_string("destination"));
      if (!text(option, 8192)) {
        return failure("invalid", "Expected a server destination");
      }
    } else if (op == DESKTOP_DOWNLOAD || op == DESKTOP_UPLOAD ||
               op == DESKTOP_MOVE_TO_SERVER || op == DESKTOP_MOVE_TO_LOCAL) {
      option = zxv_get(request,
                       zxv_string(op == DESKTOP_UPLOAD || op == DESKTOP_MOVE_TO_SERVER
                                      ? "source"
                                      : "directory"));
      if (!text(option, 16383) || zxv_char_code(option, 0) != '/') {
        return failure("invalid", "Expected an absolute local path");
      }
    }
    int require_revision = op == DESKTOP_REMOTE_CHMOD || op == DESKTOP_REMOTE_LINK ||
                           op == DESKTOP_REMOTE_RESOLVE ||
                           op == DESKTOP_REMOTE_UNCREATE ||
                           op == DESKTOP_REMOTE_RESTORE;
    if (op == DESKTOP_REMOTE_RENAME || op == DESKTOP_REMOTE_DELETE ||
        op == DESKTOP_REMOTE_TRASH || op == DESKTOP_REMOTE_MOVE ||
        op == DESKTOP_REMOTE_COPY || op == DESKTOP_MOVE_TO_LOCAL ||
        op == DESKTOP_DOWNLOAD || require_revision) {
      zx_value expected = zxv_get(request, zxv_string("expected"));
      if (require_revision || !zxv_equal(expected, zxv_undefined())) {
        if (!text(expected, 64) || zxv_length(expected) != 64) {
          return failure("invalid", "Invalid server revision");
        }
        // Older providers reject a non-string address before doing any I/O.
        zx_value source = zxv_array();
        zxv_set(source, zxv_number(0), uri);
        zxv_set(source, zxv_number(1), expected);
        uri = source;
      }
    }
  } else if (op >= DESKTOP_INSPECT_LAUNCHER) {
    if (link || !text(path, 16383) || zxv_char_code(path, 0) != '/') {
      return failure("invalid", "Expected a local launcher");
    }
    if (op == DESKTOP_RUN_LAUNCHER) {
      option = zxv_get(request, zxv_string("version"));
      if (!text(option, 64) || zxv_length(option) != 64) {
        return failure("invalid", "Inspect this launcher before running it");
      }
      zx_value trust = zxv_get(request, zxv_string("trust"));
      if (!zxv_equal(trust, zxv_undefined()) && !is_boolean(trust)) {
        return failure("invalid", "Expected a trust flag");
      }
      if (zxv_equal(trust, zxv_boolean(1))) {
        zx_value approved = zxv_array();
        zxv_set(approved, zxv_number(0), option);
        option = approved;
      }
    }
  } else if (op >= DESKTOP_NETWORK_BROWSE) {
    if (op == DESKTOP_NETWORK_POLL) {
      option = zxv_get(request, zxv_string("paused"));
      if (!zxv_equal(option, zxv_undefined()) && !is_boolean(option)) {
        return failure("invalid", "Expected a pause flag");
      }
      zx_value decision = zxv_get(request, zxv_string("decision"));
      if (!zxv_equal(decision, zxv_undefined())) {
        if (!object(decision) || !zxv_equal(option, zxv_undefined())) {
          return failure("invalid", "Expected a conflict decision only");
        }
        zx_value id = zxv_get(decision, zxv_string("id"));
        zx_value action = zxv_get(decision, zxv_string("action"));
        zx_value name = zxv_get(decision, zxv_string("name"));
        int keep = zxv_equal(action, zxv_string("keep"));
        int replace = zxv_equal(action, zxv_string("replace"));
        if (!zxv_is_number(id) || !(zxv_as_number(id) > 0) ||
            (!keep && !replace && !zxv_equal(action, zxv_string("skip"))) ||
            (keep && !text(name, 8192))) {
          return failure("invalid", "Invalid conflict decision");
        }
        option = zxv_array();
        zxv_set(option, zxv_number(0), id);
        zxv_set(option, zxv_number(1), keep ? name : zxv_boolean(replace));
      }
    }
    if (!zxv_equal(path, zxv_undefined()) || link != (op == DESKTOP_NETWORK_BROWSE) ||
        (link && !text(uri, 8192))) {
      return failure("invalid", "Expected a network browse request");
    }
  } else if (op >= DESKTOP_RECENT) {
    if (link || (op == DESKTOP_RECENT
                     ? !zxv_equal(path, zxv_undefined())
                     : (!text(path, 16383) || zxv_char_code(path, 0) != '/'))) {
      return failure("invalid", "Invalid recent file request");
    }
  } else if (op >= DESKTOP_FILE_ACTIONS) {
    if (op <= DESKTOP_SEND_TO) {
      option = zxv_get(request, zxv_string("paths"));
      if (!zxv_is_array(option) || zxv_length(option) > 512 ||
          (op == DESKTOP_PREFERENCES ? zxv_length(option) != 0
                                     : zxv_length(option) == 0) ||
          (op == DESKTOP_DROP_ACTIONS && zxv_length(option) < 2) ||
          (op == DESKTOP_FOLDER_ACTIONS && zxv_length(option) != 1)) {
        return failure("invalid", "Invalid extension selection");
      }
      for (int i = 0; i < zxv_length(option); i++) {
        zx_value item = zxv_get(option, zxv_number(i));
        if (!text(item, 16383) || zxv_char_code(item, 0) != '/') {
          return failure("invalid", "Expected absolute file paths");
        }
      }
    } else if (op == DESKTOP_ACTIVATE) {
      option = zxv_get(request, zxv_string("id"));
      if (!valid_id(option)) {
        return failure("invalid", "Invalid extension ID");
      }
    }
  } else if (op >= DESKTOP_DEVICES_LIST) {
    if (!zxv_equal(path, zxv_undefined()) || link != (op == DESKTOP_CONNECT) ||
        (link && !text(uri, 8192))) {
      return failure("invalid", "Expected a device request or network URI");
    }
    if (op >= DESKTOP_MOUNT && op <= DESKTOP_EJECT) {
      option = zxv_get(request, zxv_string("device"));
      if (!valid_id(option)) {
        return failure("invalid", "Expected a device ID");
      }
    }
  } else if (op == DESKTOP_RELEASE) {
    zx_value image = zxv_get(request, zxv_string("image"));
    if (!object(image)) {
      return failure("invalid", "Expected an image handle");
    }
    option = zxv_get(image, zxv_string("__ziranImage"));
    if (!zxv_is_number(option)) {
      return failure("invalid", "Expected an image handle");
    }
  } else if (op != DESKTOP_CAPABILITIES && op != DESKTOP_VOLUMES &&
             op != DESKTOP_ACTIVITY_SAMPLE) {
    if (link) {
      if ((op != DESKTOP_WINDOW && (op < DESKTOP_HANDLERS || op > DESKTOP_CHOOSE)) ||
          !zxv_equal(path, zxv_undefined()) || !text(uri, 8192)) {
        return failure("invalid", "Expected one desktop location");
      }
    } else if (!text(path, 16383) || zxv_char_code(path, 0) != '/') {
      return failure("invalid", "Expected an absolute namespace path");
    }
    if (op == DESKTOP_ACTION) {
      option = zxv_get(request, zxv_string("argv"));
      if (!zxv_is_array(option) || zxv_length(option) < 1 || zxv_length(option) > 512) {
        return failure("invalid", "Expected 1 to 512 command arguments");
      }
      for (int i = 0; i < zxv_length(option); i++) {
        zx_value arg = zxv_get(option, zxv_number(i));
        if (!(i && zxv_equal(arg, zxv_string(""))) && !text(arg, 16383)) {
          return failure("invalid", "Invalid command argument");
        }
      }
      zx_value startup = zxv_get(request, zxv_string("startupName"));
      if (!zxv_equal(startup, zxv_undefined())) {
        if (!text(startup, 255)) {
          return failure("invalid", "Expected an application name");
        }
        zx_value wrapped = zxv_array();
        zxv_set(wrapped, zxv_number(0), option);
        zxv_set(wrapped, zxv_number(1), startup);
        option = wrapped;
      }
    } else if (op == DESKTOP_ICON || op == DESKTOP_THUMBNAIL) {
      option = zxv_get(request, zxv_string("size"));
      if (!zxv_is_number(option)) {
        return failure("invalid", "Missing artwork size");
      }
      double size = zxv_as_number(option);
      if (!(size >= 1 && size <= DESKTOP_MAX_SIZE && size == (int)size)) {
        return failure("invalid", "Invalid artwork size");
      }
    } else if (op == DESKTOP_CHOOSE) {
      option = zxv_get(request, zxv_string("offerDefault"));
      if (!zxv_equal(option, zxv_undefined()) && !is_boolean(option)) {
        return failure("invalid", "Expected a default application flag");
      }
    } else if (op == DESKTOP_OPEN || op == DESKTOP_SET_DEFAULT) {
      option = zxv_get(request, zxv_string("handler"));
      if ((op == DESKTOP_SET_DEFAULT || !zxv_equal(option, zxv_undefined())) &&
          !text(option, 255)) {
        return failure("invalid", "Invalid handler ID");
      }
    }
  }
  if (op == DESKTOP_DOWNLOAD || op == DESKTOP_UPLOAD || op == DESKTOP_REMOTE_COPY ||
      op == DESKTOP_MOVE_TO_LOCAL || op == DESKTOP_MOVE_TO_SERVER ||
      op == DESKTOP_REMOTE_MOVE) {
    zx_value name = zxv_get(request, zxv_string("name"));
    zx_value merge = zxv_get(request, zxv_string("merge"));
    if (!zxv_equal(merge, zxv_undefined()) && !is_boolean(merge)) {
      return failure("invalid", "Expected a merge flag for a streaming transfer");
    }
    int merging = zxv_equal(merge, zxv_boolean(1));
    zx_value ask = zxv_get(request, zxv_string("interactive"));
    if (!zxv_equal(ask, zxv_undefined()) &&
        (!is_boolean(ask) || (!merging && zxv_equal(ask, zxv_boolean(1))))) {
      return failure("invalid", "Interactive conflicts require a merge");
    }
    zx_value replace = zxv_get(request, zxv_string("replace"));
    if (!zxv_equal(replace, zxv_undefined()) && !is_boolean(replace)) {
      return failure("invalid", "Expected a replacement flag");
    }
    int replacing = zxv_equal(replace, zxv_boolean(1));
    if (merging && replacing) {
      return failure("invalid", "Choose merge or replace");
    }
    if (merging || replacing || !zxv_equal(name, zxv_undefined())) {
      if (!zxv_equal(name, zxv_undefined()) && !text(name, 8192)) {
        return failure("invalid", "Expected a destination name");
      }
      zx_value pair = zxv_array();
      zxv_set(pair, zxv_number(0), option);
      zxv_set(pair, zxv_number(1), name);
      if (merging || replacing) {
        zxv_set(pair, zxv_number(2),
                replacing                        ? zxv_number(2)
                : zxv_equal(ask, zxv_boolean(1)) ? zxv_number(3)
                                                 : merge);
      }
      option = pair;
    }
    zx_value direct = zxv_get(request, zxv_string("direct"));
    if (!zxv_equal(direct, zxv_undefined()) && !is_boolean(direct)) {
      return failure("invalid", "Expected a direct transfer flag");
    }
    if (zxv_equal(direct, zxv_boolean(1))) {
      zx_value wrapped = zxv_array();
      zxv_set(wrapped, zxv_number(0), option);
      zxv_set(wrapped, zxv_number(1), direct);
      option = wrapped;
    }
  }
  if (op == DESKTOP_MOVE_TO_LOCAL || op == DESKTOP_MOVE_TO_SERVER ||
      op == DESKTOP_REMOVE_DOWNLOAD) {
    zx_value digest = zxv_get(request, zxv_string("digest"));
    if (op == DESKTOP_REMOVE_DOWNLOAD || !zxv_equal(digest, zxv_undefined())) {
      if (!text(digest, 64) || zxv_length(digest) != 64) {
        return failure("invalid", "Expected a transfer digest");
      }
      // Older providers reject this envelope before attempting a move.
      zx_value guarded = zxv_array();
      zxv_set(guarded, zxv_number(0), option);
      zxv_set(guarded, zxv_number(1), digest);
      zxv_set(guarded, zxv_number(2), zxv_number(4));
      option = guarded;
    }
  }
  if (op == DESKTOP_DOWNLOAD || op == DESKTOP_UPLOAD || op == DESKTOP_REMOTE_COPY) {
    zx_value verify = zxv_get(request, zxv_string("verify"));
    if (!zxv_equal(verify, zxv_undefined()) && !is_boolean(verify)) {
      return failure("invalid", "Expected a verification flag");
    }
    if (zxv_equal(verify, zxv_boolean(1))) {
      op = op == DESKTOP_DOWNLOAD ? DESKTOP_VERIFY_DOWNLOAD
           : op == DESKTOP_UPLOAD ? DESKTOP_VERIFY_UPLOAD
                                  : DESKTOP_VERIFY_REMOTE_COPY;
    }
  }
  zx_value message = zxv_array();
  zxv_set(message, zxv_number(0), zxv_number(DESKTOP_VERSION));
  zxv_set(message, zxv_number(1), zxv_number(op));
  zxv_set(message, zxv_number(2), link ? uri : path);
  zxv_set(message, zxv_number(3), zxv_boolean(link));
  zxv_set(message, zxv_number(4), option);
  zx_value reply = zxv_call1(zxv_value_service("desktop"), message);
  if (op == DESKTOP_CAPABILITIES) {
    return capabilities(reply);
  }
  if (zxv_equal(reply, zxv_undefined())) {
    return failure("unsupported", "Desktop integration is not supported on this host");
  }
  if (!object(reply)) {
    return failure("protocol", "Invalid desktop response");
  }
  if (op == DESKTOP_NETWORK_POLL || op == DESKTOP_NETWORK_CANCEL ||
      op >= DESKTOP_MOUNTED_BROWSE) {
    zx_value incomplete = zxv_get(reply, zxv_string("historyIncomplete"));
    if (!zxv_equal(incomplete, zxv_undefined()) && !is_boolean(incomplete)) {
      return failure("protocol", "Invalid history status");
    }
    zx_value changes = zxv_get(reply, zxv_string("changes"));
    if (!zxv_equal(changes, zxv_undefined())) {
      if (!zxv_is_array(changes) || zxv_length(changes) > 16384) {
        return failure("protocol", "Invalid server changes");
      }
      for (int i = 0; i < zxv_length(changes); i++) {
        zx_value item = zxv_get(changes, zxv_number(i));
        if (!object(item)) {
          return failure("protocol", "Invalid server change");
        }
        zx_value mode = zxv_get(item, zxv_string("previousMode"));
        zx_value revision = zxv_get(item, zxv_string("revision"));
        zx_value digest = zxv_get(item, zxv_string("digest"));
        zx_value token = zxv_get(item, zxv_string("token"));
        zx_value local = zxv_get(item, zxv_string("local"));
        zx_value origin = zxv_get(item, zxv_string("origin"));
        zx_value original = zxv_get(item, zxv_string("originRevision"));
        double bits = zxv_is_number(mode) ? zxv_as_number(mode) : -1;
        if (!text(zxv_get(item, zxv_string("uri")), 8192) || !text(revision, 64) ||
            zxv_length(revision) != 64 ||
            (!zxv_equal(origin, zxv_undefined()) &&
             (!text(origin, 8192) || !text(original, 64) ||
              zxv_length(original) != 64)) ||
            (!zxv_equal(local, zxv_undefined()) &&
             (!text(local, 16383) || zxv_char_code(local, 0) != '/')) ||
            (!zxv_equal(mode, zxv_undefined()) &&
             !(bits >= 0 && bits <= 0777 && bits == (int)bits)) ||
            (!zxv_equal(token, zxv_undefined()) &&
             (!text(token, 36) || zxv_length(token) != 36)) ||
            (!zxv_equal(digest, zxv_undefined()) &&
             (!text(digest, 64) || zxv_length(digest) != 64))) {
          return failure("protocol", "Invalid server change");
        }
      }
    }
  }
  zx_value ok = zxv_get(reply, zxv_string("ok"));
  if (zxv_equal(ok, zxv_boolean(0)) &&
      zxv_is_string(zxv_get(reply, zxv_string("error"))) &&
      zxv_is_string(zxv_get(reply, zxv_string("message")))) {
    return reply;
  }
  if (!zxv_equal(ok, zxv_boolean(1))) {
    return failure("protocol", "Missing desktop status");
  }
  if (op == DESKTOP_ACTIVATE) {
    zx_value names = zxv_get(reply, zxv_string("names"));
    if (!zxv_equal(names, zxv_undefined())) {
      if (!zxv_is_array(names) || zxv_length(names) > 512) {
        return failure("protocol", "Invalid rename results");
      }
      for (int i = 0; i < zxv_length(names); i++) {
        if (!text(zxv_get(names, zxv_number(i)), 16383)) {
          return failure("invalid", "Invalid name returned by extension");
        }
      }
    }
  }
  if (op >= DESKTOP_INSPECT_LAUNCHER && op <= DESKTOP_EDIT_LAUNCHER) {
    zx_value name = zxv_get(reply, zxv_string("name"));
    zx_value icon = zxv_get(reply, zxv_string("icon"));
    zx_value url = zxv_get(reply, zxv_string("url"));
    if (op == DESKTOP_INSPECT_LAUNCHER &&
        ((!zxv_equal(name, zxv_undefined()) && !text(name, 512)) ||
         (!zxv_equal(icon, zxv_undefined()) && !text(icon, 255)) ||
         (!zxv_equal(url, zxv_undefined()) && !text(url, 16383)) ||
         !is_boolean(zxv_get(reply, zxv_string("trusted"))) ||
         !text(zxv_get(reply, zxv_string("command")), 16383) ||
         !text(zxv_get(reply, zxv_string("version")), 64))) {
      return failure("protocol", "Invalid launcher details");
    }
  } else if (op >= DESKTOP_WINDOWS_POLL && op < DESKTOP_WINDOWS_POLL_TABS) {
    if (op == DESKTOP_WINDOWS_POLL &&
        !is_boolean(zxv_get(reply, zxv_string("closeRequested")))) {
      return failure("protocol", "Invalid window notification");
    }
  } else if (op == DESKTOP_MANAGER_POLL || op == DESKTOP_WINDOWS_POLL_TABS) {
    zx_value method = zxv_get(reply, zxv_string("method"));
    if (!is_boolean(zxv_get(reply, zxv_string("active"))) ||
        (!zxv_equal(method, zxv_string("")) &&
         !zxv_equal(method, zxv_string("ShowFolders")) &&
         !zxv_equal(method, zxv_string("ShowItems")) &&
         !zxv_equal(method, zxv_string("ShowItemProperties")))) {
      return failure("protocol", "Invalid file manager response");
    }
  } else if (op >= DESKTOP_NETWORK_BROWSE && op != DESKTOP_THEME_ICON &&
             op != DESKTOP_VOLUME_MANAGER) {
    zx_value bytes = zxv_get(reply, zxv_string("transferred"));
    if (!zxv_equal(bytes, zxv_undefined()) &&
        (!zxv_is_number(bytes) || !(zxv_as_number(bytes) >= 0))) {
      return failure("protocol", "Invalid network progress");
    }
    zx_value collision = zxv_get(reply, zxv_string("collision"));
    if (!zxv_equal(collision, zxv_undefined()) &&
        (!object(collision) || !zxv_is_number(zxv_get(collision, zxv_string("id"))) ||
         !text(zxv_get(collision, zxv_string("uri")), 8192) ||
         !is_boolean(zxv_get(collision, zxv_string("replaceable"))) ||
         !zxv_equal(zxv_get(reply, zxv_string("pending")), zxv_boolean(1)))) {
      return failure("protocol", "Invalid nested conflict");
    }
    zx_value space = zxv_get(reply, zxv_string("space"));
    if (!zxv_equal(space, zxv_undefined()) &&
        (!object(space) || !zxv_is_number(zxv_get(space, zxv_string("size"))) ||
         !zxv_is_number(zxv_get(space, zxv_string("free"))))) {
      return failure("protocol", "Invalid server space");
    }
    zx_value skipped = zxv_get(reply, zxv_string("skipped"));
    if (!zxv_equal(skipped, zxv_undefined()) &&
        (!zxv_is_number(skipped) || !(zxv_as_number(skipped) >= 0))) {
      return failure("protocol", "Invalid skip count");
    }
    zx_value items = zxv_get(reply, zxv_string("locations"));
    if (!is_boolean(zxv_get(reply, zxv_string("pending"))) || !zxv_is_array(items) ||
        zxv_length(items) > 16384) {
      return failure("protocol", "Invalid network response");
    }
    for (int i = 0; i < zxv_length(items); i++) {
      zx_value item = zxv_get(items, zxv_number(i));
      if (!object(item) || !text(zxv_get(item, zxv_string("name")), 8192) ||
          !text(zxv_get(item, zxv_string("uri")), 8192) ||
          !is_boolean(zxv_get(item, zxv_string("browse"))) ||
          (!zxv_equal(zxv_get(item, zxv_string("file")), zxv_undefined()) &&
           !is_boolean(zxv_get(item, zxv_string("file"))))) {
        return failure("protocol", "Invalid network location");
      }
      const char *sizes[] = {"size", "allocatedSize"};
      for (int j = 0; j < 2; j++) {
        zx_value value = zxv_get(item, zxv_string(sizes[j]));
        if (!zxv_equal(value, zxv_undefined())) {
          double bytes = zxv_is_number(value) ? zxv_as_number(value) : -1;
          if (!(bytes >= 0 && bytes <= 9007199254740991.0 &&
                bytes == (long long)bytes)) {
            return failure("protocol", "Invalid server file size");
          }
        }
      }
      zx_value link = zxv_get(item, zxv_string("link"));
      zx_value target = zxv_get(item, zxv_string("linkTarget"));
      if ((!zxv_equal(link, zxv_undefined()) && !is_boolean(link)) ||
          (zxv_equal(link, zxv_boolean(1)) &&
           (zxv_equal(zxv_get(item, zxv_string("file")), zxv_boolean(1)) ||
            zxv_equal(zxv_get(item, zxv_string("browse")), zxv_boolean(1)))) ||
          (!zxv_equal(target, zxv_undefined()) &&
           (!zxv_equal(link, zxv_boolean(1)) || !text(target, 8192)))) {
        return failure("protocol", "Invalid server link");
      }
      zx_value revision = zxv_get(item, zxv_string("revision"));
      if (!zxv_equal(revision, zxv_undefined()) &&
          (!text(revision, 64) || zxv_length(revision) != 64)) {
        return failure("protocol", "Invalid server revision");
      }
      const char *fields[] = {"mode", "uid", "gid"};
      for (int j = 0; j < 3; j++) {
        zx_value value = zxv_get(item, zxv_string(fields[j]));
        if (!zxv_equal(value, zxv_undefined())) {
          double number = zxv_is_number(value) ? zxv_as_number(value) : -1;
          if (!(number >= 0 && number <= (j ? 4294967295.0 : 07777) &&
                number == (unsigned)number)) {
            return failure("protocol", "Invalid server permissions");
          }
        }
      }
      zx_value chmod = zxv_get(item, zxv_string("canChmod"));
      if (!zxv_equal(chmod, zxv_undefined()) &&
          (!is_boolean(chmod) || (zxv_equal(chmod, zxv_boolean(1)) &&
                                  (zxv_equal(link, zxv_boolean(1)) ||
                                   !zxv_is_number(zxv_get(item, zxv_string("mode"))) ||
                                   zxv_equal(revision, zxv_undefined()))))) {
        return failure("protocol", "Invalid server permission capability");
      }
      zx_value trash = zxv_get(item, zxv_string("canTrash"));
      if (!zxv_equal(trash, zxv_undefined()) && !is_boolean(trash)) {
        return failure("protocol", "Invalid remote Trash capability");
      }
      const char *dates[] = {"modified", "created", "accessed", "changed"};
      for (int j = 0; j < 4; ++j) {
        zx_value date = zxv_get(item, zxv_string(dates[j]));
        if (!zxv_equal(date, zxv_undefined()) && !zxv_is_number(date)) {
          return failure("protocol", "Invalid network timestamp");
        }
      }
    }
  }
  if (op == DESKTOP_RECENT || op == DESKTOP_MANAGER_POLL ||
      op == DESKTOP_WINDOWS_POLL_TABS) {
    zx_value paths = zxv_get(reply, zxv_string("paths"));
    if (!zxv_is_array(paths) || zxv_length(paths) > 512) {
      return failure("protocol", "Invalid file list");
    }
    for (int i = 0; i < zxv_length(paths); i++) {
      zx_value item = zxv_get(paths, zxv_number(i));
      if (op == DESKTOP_MANAGER_POLL && text(item, 8192) &&
          zxv_as_number(zxv_method1(item, "indexOf", zxv_string("://"))) > 0) {
        continue;
      }
      if (!text(item, 16383) || zxv_char_code(item, 0) != '/') {
        return failure("protocol", "Invalid file path");
      }
    }
  }
  if (op == DESKTOP_DEVICES_LIST &&
      !valid_devices(zxv_get(reply, zxv_string("devices")))) {
    return failure("protocol", "Invalid device list");
  }
  if (op >= DESKTOP_FILE_ACTIONS && op <= DESKTOP_SEND_TO) {
    zx_value items = zxv_get(reply, zxv_string("items"));
    if (!zxv_is_array(items) || zxv_length(items) > 512) {
      return failure("protocol", "Invalid extension list");
    }
    for (int i = 0; i < zxv_length(items); i++) {
      zx_value item = zxv_get(items, zxv_number(i));
      if (!object(item) || !valid_id(zxv_get(item, zxv_string("id"))) ||
          !text(zxv_get(item, zxv_string("name")), 8192) ||
          !is_boolean(zxv_get(item, zxv_string("enabled")))) {
        return failure("protocol", "Invalid extension item");
      }
    }
  }
  if (op >= DESKTOP_MOUNT && op <= DESKTOP_DEVICE_CANCEL &&
      (!is_boolean(zxv_get(reply, zxv_string("pending"))) || !optional_uri(reply) ||
       !device_path(zxv_get(reply, zxv_string("path"))))) {
    return failure("protocol", "Invalid device operation state");
  }
  if (op == DESKTOP_ACTIVITY_SAMPLE) {
    const char *fields[] = {"idleMs", "elapsedMs", "awakeMs"};
    for (int i = 0; i < 3; i++) {
      zx_value value = zxv_get(reply, zxv_string(fields[i]));
      if (!zxv_is_number(value)) {
        return failure("protocol", "Invalid desktop activity sample");
      }
      double number = zxv_as_number(value);
      if (!(number >= 0 && number <= 9007199254740991.0 &&
            number == (long long)number)) {
        return failure("protocol", "Invalid desktop activity sample");
      }
    }
  }
  if (op == DESKTOP_HANDLERS &&
      (!text(zxv_get(reply, zxv_string("mime")), 255) ||
       !zxv_is_string(zxv_get(reply, zxv_string("defaultHandler"))) ||
       !valid_list(zxv_get(reply, zxv_string("handlers")), 0))) {
    return failure("protocol", "Invalid application list");
  }
  if (op == DESKTOP_CHOOSE && !handler(zxv_get(reply, zxv_string("handler")))) {
    return failure("protocol", "Invalid application choice");
  }
  if (op == DESKTOP_VOLUMES &&
      (!zxv_is_number(zxv_get(reply, zxv_string("revision"))) ||
       !valid_list(zxv_get(reply, zxv_string("volumes")), 1))) {
    return failure("protocol", "Invalid volume list");
  }
  if (op == DESKTOP_ICON || op == DESKTOP_THUMBNAIL || op == DESKTOP_THEME_ICON ||
      ((op == DESKTOP_NETWORK_POLL || op == DESKTOP_REMOTE_IMAGE) &&
       !zxv_equal(zxv_get(reply, zxv_string("image")), zxv_undefined()))) {
    zx_value id = zxv_get(reply, zxv_string("image"));
    if (!zxv_is_number(id)) {
      return failure("protocol", "Missing artwork handle");
    }
    zx_value image = zxv_object();
    zxv_set(image, zxv_string("__ziranImage"), id);
    zxv_set(image, zxv_string("mime"), zxv_string("image/png"));
    zxv_set(reply, zxv_string("image"), image);
  }
  return reply;
}

zx_value desktop_capabilities(void) {
  zx_value request = zxv_object();
  zxv_set(request, zxv_string("op"), zxv_string("capabilities"));
  return desktop_request(request);
}

zx_value desktop_activity(void) {
  zx_value request = zxv_object();
  zxv_set(request, zxv_string("op"), zxv_string("activity"));
  return desktop_request(request);
}
