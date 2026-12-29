// GVfs 1.57.2 holds one of 32 connections for every native WebDAV move.
// Make more moves of each kind than that, then check that the mount answers.
import { env } from "../../process/command";
import { sleep } from "../../process/process";
import { desktopDevice, desktopNetwork } from "../desktop";
import type { NetworkRequest } from "../desktop";

const uri = env("ZX_DAV") || "";
let connected = desktopDevice({ op: "connect", uri });
while (connected.ok && connected.pending) {
  sleep(5);
  connected = desktopDevice({ op: "pollDevice" });
}
if (!connected.ok) {
  throw JSON.stringify(connected);
}

function run(request: NetworkRequest) {
  let result = desktopNetwork(request);
  for (let polls = 0; result.ok && result.pending; polls++) {
    if (polls > 1500) {
      throw "Stalled " + JSON.stringify(request);
    }
    sleep(2);
    result = desktopNetwork({ op: "pollNetwork" });
  }
  if (!result.ok) {
    throw JSON.stringify({ request, result });
  }
  return result;
}

function names(folder: string): string {
  const found = run({ op: "browseMounted", uri: folder }).locations.map((i) => i.name);
  return found.sort().join(",");
}

function expect(actual: string, wanted: string): void {
  if (actual !== wanted) {
    throw "Expected " + wanted + " but found " + actual;
  }
}

const docs = uri + "Documents/";
const listing = run({ op: "browseMounted", uri, space: true, pageSize: 512 });
if (!listing.space || !(listing.space.size > 0 && listing.space.free > 0)) {
  throw "Missing server space";
}
if (run({ op: "browseMounted", uri }).space) {
  throw "Unrequested server space";
}
run({ op: "createRemoteFolder", uri, name: "Other" });
run({ op: "createRemoteFolder", uri, name: "Tree" });
run({ op: "copyRemote", uri: docs + "file%20name.txt", destination: uri + "Tree/" });
const other = uri + "Other/";

for (let i = 0; i < 40; i++) {
  const even = i % 2 === 0;
  run({
    op: "renameRemote",
    uri: docs + (even ? "file%20name.txt" : "renamed.txt"),
    name: even ? "renamed.txt" : "file name.txt"
  });
}
expect(names(docs), "file name.txt");
console.log("WebDAV 40 renames passed");

for (let i = 0; i < 40; i++) {
  const even = i % 2 === 0;
  run({
    op: "moveRemote",
    uri: (even ? docs : other) + "file%20name.txt",
    destination: even ? other : docs
  });
}
expect(names(docs), "file name.txt");
expect(names(other), "");
console.log("WebDAV 40 file moves between folders passed");

for (let i = 0; i < 40; i++) {
  const even = i % 2 === 0;
  run({
    op: "moveRemote",
    uri: (even ? uri : other) + "Tree/",
    destination: even ? other : uri
  });
}
expect(names(uri), "Documents,Other,Tree");
expect(names(uri + "Tree/"), "file name.txt");
expect(names(other), "");
console.log("WebDAV 40 folder moves between folders passed");

for (let i = 0; i < 40; i++) {
  run({
    op: "copyRemote",
    uri: docs + "file%20name.txt",
    destination: other,
    name: "copy.txt",
    replace: i > 0
  });
}
expect(names(other), "copy.txt");
const copied = run({ op: "browseMounted", uri: other }).locations[0];
if (copied.size !== 11) {
  throw "Wrong replacement";
}
console.log("WebDAV 40 replacements passed");

run({
  op: "download",
  uri: docs + "file%20name.txt",
  directory: env("HOME") + "/Downloads"
});
