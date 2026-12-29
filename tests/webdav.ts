import { env } from "../../process/command";
import { sleep } from "../../process/process";
import {
  desktopDevice,
  desktopDevices,
  desktopNetwork,
  desktopHandlers,
  desktopRequest
} from "../desktop";
import type { NetworkRequest } from "../desktop";

const uri = env("ZX_DAV") || "";
const directory = env("HOME") + "/Downloads";
let connected = desktopDevice({ op: "connect", uri });
while (connected.ok && connected.pending) {
  sleep(10);
  connected = desktopDevice({ op: "pollDevice" });
}
if (!connected.ok || (!connected.uri && !connected.path)) {
  throw JSON.stringify(connected);
}

const serverRoot = connected.uri || uri;
let foundServer = false;
for (let i = 0; i < 100 && !foundServer; i++) {
  const listing = desktopDevices({ op: "devices" });
  if (!listing.ok) {
    throw listing.message;
  }
  foundServer = listing.devices.some(
    (device) => device.mounted && device.uri === serverRoot
  );
  if (!foundServer) {
    sleep(10);
  }
}
if (!foundServer) {
  throw "Server missing from device inventory";
}

function run(request: NetworkRequest) {
  let result = desktopNetwork(request);
  while (result.ok && result.pending) {
    sleep(10);
    result = desktopNetwork({ op: "pollNetwork" });
  }
  return result;
}

function checkReplacement(request: NetworkRequest, local: boolean) {
  const copy = run(request);
  const change = copy.changes?.[0];
  if (!copy.ok || !change?.token || !!change.local !== local) {
    throw "Missing replacement receipt " + JSON.stringify(copy);
  }
  const undo: NetworkRequest = {
    op: "restoreReplacement",
    uri: change.uri,
    token: change.token
  };
  if (
    run({ ...undo, uri: serverRoot + "unrelated" }).ok ||
    run({ ...undo, token: "00000000-0000-0000-0000-000000000000" }).ok
  ) {
    throw "Accepted an unrelated replacement";
  }
  const restored = run(undo);
  const redo = restored.changes?.[0];
  if (!restored.ok || !redo?.token || redo.token === change.token || run(undo).ok) {
    throw "Replacement undo failed " + JSON.stringify(restored);
  }
  const redone = run({ op: "restoreReplacement", uri: redo.uri, token: redo.token });
  if (!redone.ok || !redone.changes?.[0]?.token) {
    throw "Replacement redo failed " + JSON.stringify(redone);
  }
}

const top = run({ op: "browseMounted", uri: connected.uri || uri });
if (
  !top.ok ||
  top.locations.length !== 1 ||
  !top.locations[0].browse ||
  top.locations[0].name !== "Documents"
) {
  throw JSON.stringify(top);
}
const nested = run({ op: "browseMounted", uri: top.locations[0].uri });
if (
  !nested.ok ||
  nested.locations.length !== 1 ||
  !nested.locations[0].file ||
  nested.locations[0].size !== 11 ||
  nested.locations[0].allocatedSize !== undefined ||
  (nested.locations[0].modified !== undefined && !(nested.locations[0].modified > 0))
) {
  throw JSON.stringify(nested);
}
const source = nested.locations[0].uri;
const expected = nested.locations[0].revision;
const stale = top.locations[0].revision;
if (!expected || !stale || expected === stale) {
  throw "Missing mounted revisions";
}
const unsupportedRestore = run({
  op: "restoreTrashedRemote",
  uri: source,
  expected,
  digest: stale
});
if (unsupportedRestore.ok || unsupportedRestore.error !== "exists") {
  throw JSON.stringify(unsupportedRestore);
}
const chmod = run({ op: "chmodRemote", uri: source, expected, mode: 0o600 });
if (nested.locations[0].canChmod || chmod.ok || chmod.error !== "unsupported") {
  throw "WebDAV must refuse Unix permission changes";
}
const invalid = run({ op: "deleteRemote", uri: source, expected: "" });
if (invalid.ok || invalid.error !== "invalid") {
  throw JSON.stringify(invalid);
}
const staleRequests: NetworkRequest[] = [
  { op: "deleteRemote", uri: source, expected: stale },
  { op: "trashRemote", uri: source, expected: stale },
  { op: "renameRemote", uri: source, expected: stale, name: "renamed" },
  { op: "moveRemote", uri: source, expected: stale, destination: serverRoot },
  {
    op: "copyRemote",
    uri: source,
    expected: stale,
    destination: serverRoot,
    verify: true
  },
  { op: "moveToLocal", uri: source, expected: stale, directory },
  { op: "download", uri: source, expected: stale, directory, verify: true }
];
for (const request of staleRequests) {
  const rejected = run(request);
  if (rejected.ok || !rejected.message.includes("server item changed")) {
    throw JSON.stringify([request, rejected]);
  }
}
const preview = run({ op: "previewText", uri: source });
if (!preview.ok || preview.text !== "from WebDAV") {
  throw "Incorrect server text preview";
}
if (
  run({ op: "previewImage", uri: source }).ok ||
  run({ op: "previewText", uri: top.locations[0].uri }).ok
) {
  throw "Unexpected preview for text as image or directory";
}
if (nested.locations[0].canTrash || run({ op: "trashRemote", uri: source }).ok) {
  throw "WebDAV must refuse Trash without deleting the file";
}
if (run({ op: "openRemote", uri: top.locations[0].uri }).ok) {
  throw "Opened directory";
}
if (run({ op: "openRemote", uri: "file:///etc/hosts" }).ok) {
  throw "Opened local address";
}
const opened = run({ op: "openRemote", uri: source });
if (!opened.ok) {
  throw opened.message;
}
const apps = desktopHandlers({ op: "handlers", uri: source });
if (
  !apps.ok ||
  apps.mime !== "text/plain" ||
  apps.defaultHandler !== "test-viewer.desktop"
) {
  throw JSON.stringify(apps);
}
for (const handler of [
  "../invalid.desktop",
  "missing-viewer.desktop",
  "local-only.desktop"
]) {
  if (run({ op: "openRemote", uri: source, handler }).ok) {
    throw "Invalid viewer accepted";
  }
}
if (
  desktopRequest({ op: "setDefault", uri: source, handler: "local-only.desktop" }).ok ||
  desktopRequest({
    op: "setDefault",
    uri: source + ".unknownformat",
    handler: "alternate.desktop"
  }).ok ||
  desktopRequest({
    op: "setDefault",
    uri: top.locations[0].uri,
    handler: "alternate.desktop"
  }).ok
) {
  throw "Unsafe server default accepted";
}
const changed = desktopRequest({
  op: "setDefault",
  uri: source,
  handler: "alternate.desktop"
});
const updated = desktopHandlers({ op: "handlers", uri: source });
if (!changed.ok || !updated.ok || updated.defaultHandler !== "alternate.desktop") {
  throw JSON.stringify([changed, updated]);
}
const alternate = run({ op: "openRemote", uri: source, handler: "alternate.desktop" });
if (!alternate.ok) {
  throw alternate.message;
}
let copy = desktopNetwork({
  direct: true,
  verify: true,
  op: "download",
  uri: source,
  directory
});
// A small transfer may finish before the pause request reaches the worker.
if (copy.ok && copy.pending) {
  copy = desktopNetwork({ op: "pollNetwork", paused: true });
}
if (copy.ok && copy.pending) {
  sleep(100);
  copy = desktopNetwork({ op: "pollNetwork" });
  if (copy.ok && copy.pending) {
    const written = copy.transferred;
    sleep(100);
    copy = desktopNetwork({ op: "pollNetwork" });
    if (copy.ok && copy.pending && copy.transferred !== written) {
      throw "Paused download advanced";
    }
  }
}
if (copy.ok && copy.pending) {
  copy = desktopNetwork({ op: "pollNetwork", paused: false });
}
while (copy.ok && copy.pending) {
  sleep(10);
  copy = desktopNetwork({ op: "pollNetwork" });
}
if (!copy.ok) {
  throw copy.message;
}
if (copy.transferred !== 11) {
  throw "Incorrect copy byte count";
}
const downloaded = copy.changes?.[0];
if (
  !downloaded?.digest ||
  !downloaded.local ||
  downloaded.local !== directory + "/file name.txt" ||
  downloaded.revision !== expected
) {
  throw JSON.stringify(copy);
}
const undoDownload: NetworkRequest = {
  op: "removeDownload",
  uri: source,
  source: downloaded.local,
  digest: downloaded.digest
};
if (
  run({ ...undoDownload, digest: stale }).ok ||
  !run(undoDownload).ok ||
  run(undoDownload).ok
) {
  throw "Download undo did not require a matching, live receipt";
}
const redownload = run({ op: "download", uri: source, expected, directory });
if (!redownload.ok || run(undoDownload).ok) {
  throw "Stale receipt removed a new file";
}
const conflict = run({ op: "download", uri: source, directory });
if (conflict.ok || !conflict.replaceable || conflict.error !== "exists") {
  throw "Expected a download conflict";
}
checkReplacement(
  {
    op: "download",
    uri: source,
    directory,
    direct: true,
    replace: true,
    verify: true
  },
  true
);
if (run({ op: "download", uri: source, directory, replace: true, merge: true }).ok) {
  throw "Conflicting flags";
}
for (const name of [".", "..", "../escaped", "bad/name", ""]) {
  if (run({ op: "download", uri: source, directory, name }).ok) {
    throw "Unsafe download name";
  }
}
const named = run({
  op: "download",
  uri: source,
  directory: env("HOME") || "",
  name: "other.txt",
  verify: true
});
if (!named.ok) {
  throw named.message;
}
if (run({ op: "download", uri: "file:///etc/hosts", directory }).ok) {
  throw "Not a mounted server";
}
const root = connected.uri || uri;
const create = run({ op: "createRemoteFolder", uri: root, name: "New folder" });
if (!create.ok) {
  throw create.message;
}
if (run({ op: "createRemoteFolder", uri: root, name: "../outside" }).ok) {
  throw "Invalid name accepted";
}
const local = directory + "/file name.txt";
const put = run({ direct: true, verify: true, op: "upload", uri: root, source: local });
if (!put.ok) {
  throw put.message;
}
if (put.transferred !== 11) {
  throw "Incorrect put byte count";
}
if (run({ op: "upload", uri: root, source: local }).ok) {
  throw "Upload replaced file";
}
checkReplacement(
  {
    op: "upload",
    uri: root,
    source: local,
    direct: true,
    replace: true,
    verify: true
  },
  false
);
checkReplacement(
  {
    op: "copyRemote",
    uri: source,
    destination: root,
    replace: true,
    verify: true
  },
  false
);
const check = run({ op: "browseMounted", uri: root });
if (!check.ok || check.locations.length !== 3) {
  throw JSON.stringify(check);
}
if (run({ op: "browseMounted", uri: root, pageSize: 0 }).ok) {
  throw "Invalid page size";
}
let page = desktopNetwork({ op: "browseMounted", uri: root, pageSize: 1 });
const seen: string[] = [];
while (page.ok) {
  if (page.locations.length > 1) {
    throw "Page overflow";
  }
  for (const item of page.locations) {
    seen.push(item.uri);
  }
  if (!page.pending) {
    break;
  }
  sleep(10);
  page = desktopNetwork({ op: "pollNetwork" });
}
if (!page.ok || seen.length !== 3) {
  throw JSON.stringify(page);
}
for (const item of check.locations) {
  if (!seen.includes(item.uri)) {
    throw "Missing page entry";
  }
}
for (const entry of check.locations) {
  if (!entry.file) {
    continue;
  }
  if (run({ op: "renameRemote", uri: entry.uri, name: "Documents" }).ok) {
    throw "Replaced folder";
  }
  const rename = run({
    op: "renameRemote",
    uri: entry.uri,
    expected: entry.revision,
    name: "uploaded.txt"
  });
  if (!rename.ok) {
    throw rename.message;
  }
}
const docs = top.locations[0].uri;
const destination = check.locations.find((entry) => entry.name === "New folder");
if (!destination) {
  throw "Missing destination";
}
const createMerge = run({
  op: "createRemoteFolder",
  uri: destination.uri,
  name: "Other folder"
});
if (!createMerge.ok) {
  throw createMerge.message;
}
const offer = run({
  op: "copyRemote",
  uri: docs,
  destination: destination.uri,
  name: "Other folder"
});
if (offer.ok || !offer.mergeable || offer.error !== "exists") {
  throw "Missing merge offer";
}
const duplicate = run({
  direct: true,
  merge: true,
  verify: true,
  op: "copyRemote",
  uri: docs,
  destination: destination.uri,
  name: "Other folder"
});
if (!duplicate.ok) {
  throw duplicate.message;
}
if (duplicate.transferred !== 11) {
  throw "Incorrect duplicate byte count";
}
if (
  run({
    op: "copyRemote",
    uri: docs,
    destination: destination.uri,
    name: "Other folder"
  }).ok
) {
  throw "Replaced copy";
}
if (
  run({
    op: "copyRemote",
    uri: docs,
    destination: destination.uri,
    name: "Other folder",
    merge: true
  }).ok
) {
  throw "Replaced nested file";
}
if (run({ op: "copyRemote", uri: docs, destination: root, merge: true }).ok) {
  throw "Merged directory into itself";
}
if (run({ op: "copyRemote", uri: docs, destination: docs }).ok) {
  throw "Copied into itself";
}
if (run({ op: "moveRemote", uri: docs, destination: "file:///tmp" }).ok) {
  throw "Accepted local destination";
}
const copyList = run({ op: "browseMounted", uri: destination.uri });
if (!copyList.ok || copyList.locations.length !== 1) {
  throw JSON.stringify(copyList);
}
if (copyList.locations[0].name !== "Other folder") {
  throw "Wrong copy name";
}
const upload = run({
  op: "upload",
  uri: destination.uri,
  source: local,
  name: "other.txt",
  verify: true
});
if (!upload.ok) {
  throw upload.message;
}
const copied = copyList.locations[0].uri;
const copiedFiles = run({ op: "browseMounted", uri: copied });
if (!copiedFiles.ok || copiedFiles.locations[0].size !== 11) {
  throw JSON.stringify(copiedFiles);
}
const addition = duplicate.changes?.[0];
if (
  !addition?.digest ||
  !addition.origin ||
  !addition.originRevision ||
  addition.origin !== source ||
  addition.uri !== copiedFiles.locations[0].uri ||
  duplicate.changes?.length !== 1
) {
  throw JSON.stringify(duplicate);
}
const removedAddition = run({
  op: "removeCreatedRemote",
  uri: addition.uri,
  expected: addition.revision,
  digest: addition.digest
});
if (!removedAddition.ok) {
  throw JSON.stringify(removedAddition);
}
const replayAddition = run({
  op: "copyRemote",
  uri: addition.origin,
  expected: addition.originRevision,
  destination: copied
});
if (!replayAddition.ok) {
  throw JSON.stringify(replayAddition);
}
console.log("WebDAV copy merge removed and recreated only its new child");
const move = run({
  op: "moveRemote",
  uri: copiedFiles.locations[0].uri,
  destination: destination.uri
});
if (!move.ok) {
  throw move.message;
}
const afterMove = run({ op: "browseMounted", uri: copied });
if (!afterMove.ok || afterMove.locations.length !== 0) {
  throw "Move retained original";
}
if (run({ op: "trashRemote", uri: root }).ok) {
  throw "Trashed root";
}
if (run({ op: "deleteRemote", uri: root }).ok) {
  throw "Deleted root";
}
// A merge waits inside the current recursion, without restarting earlier copies.
const uploadedPart = run({
  op: "upload",
  source: directory,
  uri: destination.uri,
  name: "Other folder",
  merge: true
});
const part = uploadedPart.changes?.[0];
if (
  !uploadedPart.ok ||
  !part?.digest ||
  part.local !== local ||
  part.uri !== addition.uri
) {
  throw JSON.stringify(uploadedPart);
}
if (
  !run({
    op: "removeCreatedRemote",
    uri: part.uri,
    expected: part.revision,
    digest: part.digest
  }).ok
) {
  throw "Upload merge could not be undone";
}
const stillEmpty = run({ op: "browseMounted", uri: copied });
if (!stillEmpty.ok || stillEmpty.locations.length) {
  throw JSON.stringify(stillEmpty);
}
console.log("WebDAV upload merge preserved the original directory");

function resolveChild(
  request: NetworkRequest,
  action: "skip" | "keep" | "replace" | "cancel",
  name = "alternate.txt"
) {
  let state = desktopNetwork(request);
  let answered = 0;
  while (state.ok && state.pending) {
    sleep(10);
    const conflict = state.collision;
    if (!conflict) {
      state = desktopNetwork({ op: "pollNetwork" });
      continue;
    }
    if (!conflict.replaceable || !conflict.uri.endsWith("file%20name.txt")) {
      throw JSON.stringify(conflict);
    }
    if (action === "cancel") {
      desktopNetwork({ op: "cancelNetwork" });
      return;
    }
    if (++answered > 1) {
      throw "Replayed a completed choice";
    }
    const id = conflict.id;
    if (
      desktopNetwork({ op: "pollNetwork", decision: { id: id + 1, action: "replace" } })
        .ok
    ) {
      throw "Stale decision accepted";
    }
    if (
      desktopNetwork({
        op: "pollNetwork",
        decision: { id, action: "keep", name: "../escape" }
      }).ok
    ) {
      throw "Invalid basename accepted";
    }
    state = desktopNetwork({
      op: "pollNetwork",
      decision: { id, action, name }
    });
  }
  if (
    !state.ok ||
    !answered ||
    (action === "skip" ? state.skipped !== 1 : state.transferred !== 11)
  ) {
    throw JSON.stringify(state);
  }
}

const receiving = env("HOME") || "";
resolveChild(
  {
    op: "download",
    uri: docs,
    directory: receiving,
    name: "Downloads",
    merge: true,
    interactive: true
  },
  "cancel"
);
resolveChild(
  {
    op: "download",
    uri: docs,
    directory: receiving,
    name: "Downloads",
    merge: true,
    interactive: true,
    verify: true
  },
  "replace"
);
resolveChild(
  {
    op: "moveToLocal",
    uri: docs,
    directory: receiving,
    name: "Downloads",
    merge: true,
    interactive: true
  },
  "skip"
);
resolveChild(
  {
    op: "moveToServer",
    uri: root,
    source: directory,
    name: "Documents",
    merge: true,
    interactive: true
  },
  "skip"
);
resolveChild(
  {
    op: "upload",
    uri: root,
    source: directory,
    name: "Documents",
    merge: true,
    interactive: true,
    verify: true
  },
  "replace"
);
resolveChild(
  {
    op: "copyRemote",
    uri: docs,
    destination: root,
    name: destination.name,
    merge: true,
    interactive: true,
    verify: true
  },
  "keep"
);
const retained = run({ op: "browseMounted", uri: destination.uri });
if (
  !retained.ok ||
  retained.locations.length !== 4 ||
  !retained.locations.some((item) => item.name === "alternate.txt" && item.size === 11)
) {
  throw "Missing alternate file";
}
if (!run({ op: "createRemoteFolder", uri: root, name: "Inbound" }).ok) {
  throw "Missing inbound folder";
}
const inbound = root + (root.endsWith("/") ? "" : "/") + "Inbound/";
for (const name of ["file name.txt", "unrelated.txt"]) {
  if (!run({ op: "copyRemote", uri: source, destination: inbound, name }).ok) {
    throw "Missing inbound child";
  }
}
const movingFolder: NetworkRequest = {
  op: "moveRemote",
  uri: inbound,
  destination: root,
  name: destination.name
};
const moveOffer = run(movingFolder);
if (moveOffer.ok || !moveOffer.mergeable || moveOffer.error !== "exists") {
  throw "Missing move merge offer";
}
const mergingMove: NetworkRequest = { ...movingFolder, merge: true, interactive: true };
resolveChild(mergingMove, "skip");
const preserved = run({ op: "browseMounted", uri: inbound });
if (
  !preserved.ok ||
  preserved.locations.length !== 1 ||
  preserved.locations[0].name !== "file name.txt"
) {
  throw "Skipped source lost or unrelated child retained";
}
resolveChild(mergingMove, "keep", "received.txt");
const mergedMove = run({ op: "browseMounted", uri: destination.uri });
if (
  !mergedMove.ok ||
  mergedMove.locations.length !== 6 ||
  !mergedMove.locations.some(
    (item) => item.name === "received.txt" && item.size === 11
  ) ||
  !mergedMove.locations.some(
    (item) => item.name === "unrelated.txt" && item.size === 11
  ) ||
  run({ op: "browseMounted", uri: inbound }).ok
) {
  throw "Incomplete merged move";
}
const remove = run({ op: "deleteRemote", uri: destination.uri });
if (!remove.ok) {
  throw remove.message;
}
if (run({ op: "moveToLocal", uri: root, directory }).ok) {
  throw "Moved mount root";
}
if (run({ op: "moveToLocal", uri: source, directory }).ok) {
  throw "Replaced local file";
}
if (run({ op: "moveToServer", uri: docs, source: local }).ok) {
  throw "Replaced server file";
}
const receive = run({ op: "moveToLocal", uri: docs, directory });
if (!receive.ok) {
  throw receive.message;
}
const afterDownload = run({ op: "browseMounted", uri: root });
if (!afterDownload.ok || afterDownload.locations.length !== 1) {
  throw "Retained server folder";
}
const arrived = receive.changes?.[0];
if (!arrived?.digest || !arrived.local || arrived.local !== directory + "/Documents") {
  throw JSON.stringify(receive);
}
const moveBack: NetworkRequest = {
  op: "moveToServer",
  uri: root,
  source: arrived.local,
  digest: arrived.digest
};
if (run({ ...moveBack, digest: stale }).ok || run({ ...moveBack, merge: true }).ok) {
  throw "Unchecked local move";
}
const send = run(moveBack);
if (!send.ok) {
  throw send.message;
}
const sent = send.changes?.[0];
if (!sent?.digest) {
  throw JSON.stringify(send);
}
const moveAgain: NetworkRequest = {
  op: "moveToLocal",
  uri: sent.uri,
  expected: sent.revision,
  digest: sent.digest,
  directory
};
if (
  run({ ...moveAgain, digest: stale }).ok ||
  run({ ...moveAgain, replace: true }).ok
) {
  throw "Unchecked server move";
}
const moved = run(moveAgain);
if (!moved.ok || !moved.changes?.[0].digest) {
  throw JSON.stringify(moved);
}
const returned = run({ ...moveBack, digest: moved.changes[0].digest });
if (!returned.ok) {
  throw JSON.stringify(returned);
}
console.log("Guarded download and local/server move round trips passed");
const final = run({ op: "browseMounted", uri: root });
if (!final.ok || final.locations.length !== 2) {
  throw JSON.stringify(final);
}
const blank = run({ op: "createRemoteFile", uri: root, name: "Blank file" });
if (!blank.ok) {
  throw blank.message;
}
if (run({ op: "createRemoteFile", uri: root, name: "../outside" }).ok) {
  throw "Invalid name accepted";
}
if (run({ op: "createRemoteFile", uri: root, name: "uploaded.txt" }).ok) {
  throw "Overwrote file";
}
const listing = run({ op: "browseMounted", uri: root });
if (!listing.ok) {
  throw listing.message;
}
const entry = listing.locations.find((item) => item.name === "Blank file");
if (!entry || !entry.file || entry.size !== 0) {
  throw "Expected empty file";
}
if (!run({ op: "deleteRemote", uri: entry.uri, expected: entry.revision }).ok) {
  throw "Cannot remove empty file";
}
console.log("WebDAV transfer, move, recursive deletion and conflict checks passed");

const copyTree = run({
  op: "copyRemote",
  uri: docs,
  destination: root,
  name: "Undo copy"
});
const savedTree = copyTree.changes?.[0];
if (!copyTree.ok || !savedTree?.digest) {
  throw JSON.stringify(copyTree);
}
const inverse: NetworkRequest = {
  op: "removeCreatedRemote",
  uri: savedTree.uri,
  expected: savedTree.revision,
  digest: savedTree.digest
};
if (
  !run({ op: "createRemoteFile", uri: savedTree.uri, name: "unrelated.txt" }).ok ||
  run(inverse).ok
) {
  throw "Removed a modified folder";
}
const protectedItems = run({ op: "browseMounted", uri: savedTree.uri });
if (!protectedItems.ok || protectedItems.locations.length !== 2) {
  throw JSON.stringify(protectedItems);
}
const fresh = run({ op: "browseMounted", uri: root });
if (!fresh.ok) {
  throw fresh.message;
}
const revision = fresh.locations.find((item) => item.name === "Undo copy")?.revision;
if (!revision || run({ ...inverse, expected: revision }).ok) {
  throw "Ignored unrelated file";
}
if (!run({ op: "deleteRemote", uri: savedTree.uri, expected: revision }).ok) {
  throw "Could not clean fixture";
}
const retryCopy = run({
  op: "copyRemote",
  uri: docs,
  destination: root,
  name: "Second copy"
});
const retry = retryCopy.changes?.[0];
if (!retry?.digest) {
  throw JSON.stringify(retryCopy);
}
const removed = run({
  op: "removeCreatedRemote",
  uri: retry.uri,
  expected: retry.revision,
  digest: retry.digest
});
if (!removed.ok || run({ op: "browseMounted", uri: retry.uri }).ok) {
  throw JSON.stringify(removed);
}
console.log("WebDAV guarded copy undo and unrelated content protection passed");
