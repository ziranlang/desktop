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

function requireEntry(name: string) {
  const item = entries().find((entry) => entry.name === name);
  if (!item?.revision) {
    throw "Missing entry " + name;
  }
  return { ...item, revision: item.revision };
}

function success(request: NetworkRequest) {
  const state = run(request);
  if (!state.ok) {
    throw request.op + ": " + state.message;
  }
  return state;
}

const doc = requireEntry("document.txt");
const make: NetworkRequest = {
  op: "linkRemote",
  uri: doc.uri,
  expected: doc.revision,
  destination: folder,
  name: "Link to document.txt"
};
success(make);
if (run(make).ok || run({ ...make, name: "../escape" }).ok) {
  throw "Unsafe link name";
}
const made = requireEntry("Link to document.txt");
if (!made.link || made.linkTarget !== "document.txt") {
  throw JSON.stringify(made);
}
const resolve: NetworkRequest = {
  op: "resolveRemote",
  uri: made.uri,
  expected: made.revision
};
const target = success(resolve).locations[0];
if (
  !target.file ||
  target.uri !== doc.uri ||
  run({ ...resolve, expected: link.revision }).ok
) {
  throw JSON.stringify(target);
}
success({
  op: "copyRemote",
  uri: made.uri,
  expected: made.revision,
  destination: folder,
  name: "link copy",
  verify: true
});
if (requireEntry("link copy").linkTarget !== made.linkTarget) {
  throw "Copy followed link";
}
success({ op: "createRemoteFolder", uri: folder, name: "Nested folder" });
const sub = requireEntry("Nested folder");
success({ ...make, destination: sub.uri, name: "other" });
success({
  ...make,
  uri: sub.uri,
  expected: requireEntry(sub.name).revision,
  name: "folder shortcut"
});
const folderLink = requireEntry("folder shortcut");
const dir = success({ ...resolve, uri: folderLink.uri, expected: folderLink.revision })
  .locations[0];
if (!dir.browse || dir.uri !== sub.uri) {
  throw JSON.stringify(dir);
}
success({
  op: "copyRemote",
  uri: sub.uri,
  expected: requireEntry(sub.name).revision,
  destination: folder,
  name: "Nested copy",
  verify: true
});
console.log(
  "SFTP link creation, guarded resolution and verified no-follow copies passed"
);

for (const name of ["cycle", "missing", "outside"]) {
  const bad = listing.find((item) => item.name === name);
  if (bad?.revision && run({ ...resolve, uri: bad.uri, expected: bad.revision }).ok) {
    throw "Resolved invalid link " + name;
  }
}
