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
if (!connected.ok || (!connected.uri && !connected.path))
  throw JSON.stringify(connected);
function run(request: NetworkRequest) {
  let result = desktopNetwork(request);
  while (result.ok && result.pending) {
    sleep(10);
    result = desktopNetwork({ op: "pollNetwork" });
  }
  return result;
}
const top = run({ op: "browseMounted", uri: connected.uri || uri });
if (
  !top.ok ||
  top.locations.length !== 1 ||
  !top.locations[0].browse ||
  top.locations[0].name !== "Documents"
)
  throw JSON.stringify(top);
const nested = run({ op: "browseMounted", uri: top.locations[0].uri });
if (
  !nested.ok ||
  nested.locations.length !== 1 ||
  !nested.locations[0].file ||
  nested.locations[0].size !== 11
)
  throw JSON.stringify(nested);
const source = nested.locations[0].uri;
const copy = run({ op: "download", uri: source, directory });
if (!copy.ok) throw copy.message;
if (run({ op: "download", uri: source, directory }).ok) throw "Destination replaced";
if (run({ op: "download", uri: "file:///etc/hosts", directory }).ok)
  throw "Not a mounted server";
const root = connected.uri || uri;
const create = run({ op: "createRemoteFolder", uri: root, name: "New folder" });
if (!create.ok) throw create.message;
if (run({ op: "createRemoteFolder", uri: root, name: "../outside" }).ok)
  throw "Invalid name accepted";
const local = directory + "/file name.txt";
const put = run({ op: "upload", uri: root, source: local });
if (!put.ok) throw put.message;
if (run({ op: "upload", uri: root, source: local }).ok) throw "Upload replaced file";
const check = run({ op: "browseMounted", uri: root });
if (!check.ok || check.locations.length !== 3) throw JSON.stringify(check);
for (const entry of check.locations) {
  if (!entry.file) continue;
  if (run({ op: "renameRemote", uri: entry.uri, name: "Documents" }).ok)
    throw "Replaced folder";
  const rename = run({ op: "renameRemote", uri: entry.uri, name: "uploaded.txt" });
  if (!rename.ok) throw rename.message;
}
console.log(
  "WebDAV mount, nested enumeration, download and duplicate protection passed"
);
