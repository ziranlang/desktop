import { print } from "ziran";
import { env } from "../../process/command";
import { sleep } from "../../process/process";
import {
  desktopRequest,
  desktopCapabilities,
  desktopDevices,
  desktopDevice
} from "../desktop";

const caps = desktopCapabilities();
const list = desktopDevices({ op: "devices" });
const invalid = desktopDevice({ op: "mount", device: 0 });
if (invalid.ok || invalid.error !== "invalid") {
  throw "Bad device ID accepted";
}
const empty = desktopRequest({ op: "action", path: "/", argv: [] });
if (empty.ok || empty.error !== "invalid") {
  throw "Empty action accepted";
}
if (env("ZX_NAMESPACE_ROOT") === "/") {
  if (!caps.devices || !caps.actions || !list.ok) {
    throw "Missing desktop services";
  }
  for (const item of list.devices) {
    if (
      typeof item.shouldAutomount !== "boolean" ||
      (item.shouldAutomount && (!item.volumeId || !item.canMount || item.mounted))
    ) {
      throw "Invalid automatic mount advice";
    }
    if (item.uuid !== undefined && (!item.uuid || item.uuid.length > 256)) {
      throw "Invalid volume UUID";
    }
  }
  const stale = desktopDevice({ op: "eject", device: 2147483647 });
  if (stale.ok || stale.error !== "missing") {
    throw "Expected missing device";
  }
  const local = desktopDevice({ op: "connect", uri: "file:///tmp" });
  if (local.ok || local.error !== "invalid") {
    throw "Expected network scheme only";
  }
  const embedded = desktopDevice({
    op: "connect",
    uri: "sftp://example:invalid@localhost/"
  });
  if (embedded.ok || embedded.error !== "invalid") {
    throw "Embedded password accepted";
  }
  const dir = env("ZX_ACTION_DIR");
  if (dir) {
    const run = desktopRequest({
      op: "action",
      path: dir,
      argv: ["touch", "a b;$HOME"]
    });
    if (!run.ok) {
      throw run.message;
    }
  }
  if (dir && env("ZX_TEST_STARTUP") === "1") {
    const action = desktopRequest({
      op: "action",
      path: dir,
      argv: [dir + "/inspect", "a b;%f"],
      startupName: "Inspect files"
    });
    if (!action.ok) {
      throw action.message;
    }
    const missing = desktopRequest({
      op: "action",
      path: dir,
      argv: [dir + "/absent"],
      startupName: "Missing"
    });
    if (missing.ok) {
      throw "Missing command accepted";
    }
  }
  if (env("ZX_TEST_LOCAL_GIO") === "1") {
    let result = desktopDevice({ op: "connect", uri: "sftp://localhost/" });
    for (let i = 0; i < 60 && result.ok && result.pending; i++) {
      sleep(10);
      result = desktopDevice({ op: "pollDevice" });
    }
    if (result.ok || result.error !== "unsupported") {
      throw "Expected unavailable GIO backend";
    }
  }
  print("PASS desktop devices and actions");
} else {
  if (caps.devices || caps.actions || list.ok || list.error !== "denied") {
    throw "Restricted device list";
  }
  const run = desktopRequest({ op: "action", path: "/", argv: ["true"] });
  if (run.ok || run.error !== "denied") {
    throw "Restricted action";
  }
  print("PASS restricted desktop");
}
