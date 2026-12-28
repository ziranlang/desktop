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
console.log(
  "WebDAV mount, nested enumeration, download and duplicate protection passed"
);
