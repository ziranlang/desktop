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
if (env("ZX_HISTORY_DISABLED") === "1") {
  const opened = desktopRequest({ op: "open", path, handler: "zx-viewer.desktop" });
  if (!opened.ok) throw opened.message;
  const history = recentFiles({ op: "recent" });
  if (!history.ok || history.paths.length)
    throw "Recorded a file with history disabled";
} else if (env("ZX_NAMESPACE_ROOT") === "/") {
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
  const privatePath = env("ZX_PRIVATE_FILE");
  if (!privatePath) throw "No private file";
  for (const file of [privatePath, path]) {
    const opened = desktopRequest({
      op: "open",
      path: file,
      handler: "zx-viewer.desktop"
    });
    if (!opened.ok) throw opened.message;
  }
  const history = recentFiles({ op: "recent" });
  if (!history.ok || history.paths.length !== 1 || history.paths[0] !== path)
    throw "Incorrect open history";
  desktopRequest({ op: "forgetRecent", path });
  sleep(500);
  desktopVolumes({ op: "volumes" });
} else if (
  desktopCapabilities().recent ||
  files.ok ||
  desktopRequest({ op: "forgetRecent", path }).ok
) {
  throw "Restricted history exposed";
}
print("Recent files passed");
for (const uri of [
  "https://files/share",
  "dav://a:secret@files/share",
  "file:///tmp"
]) {
  const request = desktopRequest({ op: "newWindow", uri });
  if (request.ok || request.error !== "invalid") throw "Unsafe window location";
}
const windowRequest = desktopRequest({ op: "newWindow", uri: "dav://files/share" });
if (
  windowRequest.ok ||
  windowRequest.error !== (env("ZX_NAMESPACE_ROOT") === "/" ? "unsupported" : "invalid")
)
  throw JSON.stringify(windowRequest);
