import { env } from "../../process/command";
import { sleep } from "../../process/process";
import { desktopNetwork } from "../desktop";
import type { NetworkLocation, NetworkRequest } from "../desktop";

const folder = env("ZX_SFTP") || "";

function run(request: NetworkRequest) {
  let result = desktopNetwork(request);
  while (result.ok && result.pending) {
    sleep(10);
    result = desktopNetwork({ op: "pollNetwork" });
  }
  return result;
}

function entries() {
  const items: NetworkLocation[] = [];
  let page = desktopNetwork({ op: "browseMounted", uri: folder, pageSize: 1 });
  while (page.ok) {
    for (const item of page.locations) {
      items.push(item);
    }
    if (!page.pending) {
      return items;
    }
    sleep(10);
    page = desktopNetwork({ op: "pollNetwork" });
  }
  throw page.message;
}

const listing = entries();
const file = listing.find((item) => item.name === "document.txt");
const link = listing.find((item) => item.name === "shortcut");
if (
  !file?.revision ||
  !file.canChmod ||
  file.mode !== 0o640 ||
  file.uid === undefined ||
  file.gid === undefined ||
  file.allocatedSize !== undefined ||
  !link?.revision ||
  !link.link ||
  link.size !== 12 ||
  link.canChmod
) {
  throw JSON.stringify(listing);
}
const request: NetworkRequest = {
  op: "chmodRemote",
  uri: file.uri,
  expected: file.revision,
  mode: 0o600
};
for (const mode of [-1, 0o1000, 0o4755, 0.5]) {
  const invalid = run({ ...request, mode });
  if (invalid.ok || invalid.error !== "invalid") {
    throw "Accepted invalid mode";
  }
}
const refused = run({ ...request, uri: link.uri, expected: link.revision });
if (refused.ok || refused.error !== "unsupported") {
  throw JSON.stringify(refused);
}
const changed = run(request);
if (!changed.ok) {
  throw changed.message;
}
const stale = run({ ...request, mode: 0o644 });
if (stale.ok || !stale.message.includes("server item changed")) {
  throw JSON.stringify(stale);
}
const check = entries().find((item) => item.uri === file.uri);
if (!check?.canChmod || check.mode !== 0o600 || check.revision === file.revision) {
  throw JSON.stringify(check);
}
console.log("SFTP permission edits, stale selection and link checks passed");
