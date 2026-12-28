import { print } from "ziran";
import { env } from "../../process/command";
import { sleep } from "../../process/process";
import {
  recentFiles,
  desktopCapabilities,
  desktopRequest,
  desktopVolumes
} from "../desktop";

const path = env("ZX_RECENT_FILE");
const files = recentFiles({ op: "recent" });
if (!path) {
  throw "Missing test path";
}
if (env("ZX_NAMESPACE_ROOT") === "/") {
  if (
    !desktopCapabilities().recent ||
    !files.ok ||
    files.paths.length !== 1 ||
    files.paths[0] !== path
  ) {
    throw "Incorrect recent files";
  }
  const result = desktopRequest({ op: "forgetRecent", path });
  if (!result.ok) {
    throw result.message;
  }
  sleep(500);
  desktopVolumes({ op: "volumes" });
  const after = recentFiles({ op: "recent" });
  if (!after.ok || after.paths.length) {
    throw "Not removed";
  }
} else if (
  desktopCapabilities().recent ||
  files.ok ||
  desktopRequest({ op: "forgetRecent", path }).ok
) {
  throw "Restricted history exposed";
}
print("Recent files passed");
