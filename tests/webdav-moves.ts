import { env } from "../../process/command";
import { sleep } from "../../process/process";
import { desktopDevice, desktopNetwork } from "../desktop";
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
const root = serverRoot;
const receiving = env("HOME") || "";
const docs = root + (root.endsWith("/") ? "" : "/") + "Documents/";
const source = docs + "file%20name.txt";

function run(request: NetworkRequest) {
  let result = desktopNetwork(request);
  let polls = 0;
  while (result.ok && result.pending) {
    if (result.collision || ++polls > 550) {
      throw JSON.stringify({ request, result });
    }
    sleep(10);
    result = desktopNetwork({ op: "pollNetwork" });
  }
  return result;
}

function moveRequest(state: ReturnType<typeof run>): NetworkRequest {
  const change = state.changes?.[0];
  if (!change?.token || state.historyIncomplete || state.changes?.length !== 1) {
    throw "Missing move history " + JSON.stringify(state);
  }
  return { op: "restoreMove", uri: change.uri, token: change.token };
}

function replayMove(state: ReturnType<typeof run>) {
  const request = moveRequest(state);
  const result = run(request);
  if (!result.ok || !result.changes?.[0]?.token || run(request).ok) {
    throw "Move replay failed " + JSON.stringify(result);
  }
  return result;
}

function resolveChild(
  request: NetworkRequest,
  action: "skip" | "keep" | "replace",
  name = "alternate.txt"
) {
  let state = desktopNetwork(request);
  let answered = false;
  while (state.ok && state.pending) {
    sleep(10);
    if (!state.collision) {
      state = desktopNetwork({ op: "pollNetwork" });
    } else {
      if (
        answered ||
        !state.collision.replaceable ||
        !state.collision.uri.endsWith("file%20name.txt")
      ) {
        throw JSON.stringify(state);
      }
      answered = true;
      state = desktopNetwork({
        op: "pollNetwork",
        decision: { id: state.collision.id, action, name }
      });
    }
  }
  if (!state.ok || !answered) {
    throw JSON.stringify(state);
  }
  return state;
}

const target = run({ op: "copyRemote", uri: docs, destination: root, name: "Target" });
const created = target.changes?.[0];
if (!target.ok || !created) {
  throw JSON.stringify(target);
}
const destination = { uri: created.uri, name: "Target" };
if (!run({ op: "download", uri: source, directory }).ok) {
  throw "Missing download";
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
// Cancel at a second question, after the worker has already written a copy.
if (
  !run({
    op: "copyRemote",
    uri: source,
    destination: destination.uri,
    name: "unrelated.txt"
  }).ok
) {
  throw "Missing collision";
}
let interrupted = desktopNetwork(mergingMove);
let questions = 0;
while (interrupted.ok && interrupted.pending) {
  sleep(10);
  if (!interrupted.collision) {
    interrupted = desktopNetwork({ op: "pollNetwork" });
  } else if (++questions === 1) {
    interrupted = desktopNetwork({
      op: "pollNetwork",
      decision: { id: interrupted.collision.id, action: "keep", name: "partial.txt" }
    });
  } else {
    interrupted = run({ op: "cancelNetwork" });
  }
}
if (interrupted.ok || questions !== 2) {
  throw JSON.stringify(interrupted);
}
const beforeCancelUndo = run({ op: "browseMounted", uri: destination.uri });
if (
  !beforeCancelUndo.ok ||
  beforeCancelUndo.locations.length !== 3 ||
  !beforeCancelUndo.locations.some((item) => item.name === "partial.txt")
) {
  throw "Wrong partial move";
}
replayMove(replayMove(replayMove(interrupted)));
const retainedSources = run({ op: "browseMounted", uri: inbound });
const afterCancelUndo = run({ op: "browseMounted", uri: destination.uri });
if (
  !retainedSources.ok ||
  retainedSources.locations.length !== 2 ||
  !afterCancelUndo.ok ||
  afterCancelUndo.locations.length !== 2 ||
  afterCancelUndo.locations.some((item) => item.name === "partial.txt")
) {
  throw "Cancellation lost a file";
}
const extraCollision = afterCancelUndo.locations.find(
  (item) => item.name === "unrelated.txt"
);
if (!extraCollision || !run({ op: "deleteRemote", uri: extraCollision.uri }).ok) {
  throw "Missing original collision";
}
console.log(
  "WebDAV cancelled merge retained both originals and undid only the completed copy"
);
const skippedMove = resolveChild(mergingMove, "skip");
const preserved = run({ op: "browseMounted", uri: inbound });
if (
  !preserved.ok ||
  preserved.locations.length !== 1 ||
  preserved.locations[0].name !== "file name.txt"
) {
  throw "Skipped source lost or unrelated child retained";
}
const undoSkip = replayMove(skippedMove);
const beforeSkip = run({ op: "browseMounted", uri: inbound });
if (!beforeSkip.ok || beforeSkip.locations.length !== 2) {
  throw "Undo failed to return the moved child";
}
replayMove(undoSkip);
const keptMove = resolveChild(mergingMove, "keep", "received.txt");
const mergedMove = run({ op: "browseMounted", uri: destination.uri });
if (
  !mergedMove.ok ||
  mergedMove.locations.length !== 3 ||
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
const restoreKept = moveRequest(keptMove);
if (
  restoreKept.op !== "restoreMove" ||
  run({ ...restoreKept, uri: source }).ok ||
  run({ ...restoreKept, op: "restoreReplacement" }).ok ||
  !run({ op: "createRemoteFolder", uri: root, name: "Inbound" }).ok ||
  run(restoreKept).ok
) {
  throw "Accepted unrelated or obstructed move history";
}
const untouched = run({ op: "browseMounted", uri: destination.uri });
if (
  !untouched.ok ||
  untouched.locations.length !== 3 ||
  !run({ op: "deleteRemote", uri: inbound }).ok
) {
  throw "Conflict changed destination";
}
const undoKeep = replayMove(keptMove);
const originals = run({ op: "browseMounted", uri: inbound });
const afterKeep = run({ op: "browseMounted", uri: destination.uri });
if (
  !originals.ok ||
  originals.locations.length !== 1 ||
  originals.locations[0].name !== "file name.txt" ||
  !afterKeep.ok ||
  afterKeep.locations.length !== 2 ||
  afterKeep.locations.some((item) => item.name === "received.txt")
) {
  throw "Keep Both undo changed unrelated children";
}
replayMove(undoKeep);
const replacing = run({
  op: "upload",
  uri: root,
  source: receiving + "/replacement-content"
});
const uploaded = replacing.changes?.[0];
if (!replacing.ok || !uploaded) {
  throw JSON.stringify(replacing);
}
const swapMove = run({
  op: "moveRemote",
  uri: uploaded.uri,
  destination: destination.uri,
  name: "received.txt",
  replace: true
});
const undoSwap = replayMove(swapMove);
const swappedBack = run({ op: "browseMounted", uri: destination.uri });
if (
  !swappedBack.ok ||
  !swappedBack.locations.some(
    (item) => item.name === "received.txt" && item.size === 11
  )
) {
  throw "Missing original after move undo";
}
replayMove(undoSwap);
const swappedAgain = run({ op: "browseMounted", uri: destination.uri });
if (
  !swappedAgain.ok ||
  !swappedAgain.locations.some(
    (item) => item.name === "received.txt" && item.size === 8
  )
) {
  throw "Move redo lost replacement";
}
console.log(
  "WebDAV move skip, Keep Both, blocked retry and replacement round trips passed"
);
for (const request of [
  {
    op: "moveToLocal",
    uri: docs,
    directory: receiving,
    name: "Downloads",
    merge: true,
    interactive: true
  },
  {
    op: "moveToServer",
    uri: root,
    source: directory,
    name: "Documents",
    merge: true,
    interactive: true
  }
] as NetworkRequest[]) {
  const replaced = resolveChild(request, "replace");
  replayMove(replayMove(replayMove(replaced)));
}
console.log("WebDAV local and server replacement merge round trips passed");
