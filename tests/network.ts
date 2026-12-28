import { print } from "ziran";
import { env } from "../../process/command";
import { sleep } from "../../process/process";
import { desktopCapabilities, desktopNetwork } from "../desktop";

function browse(uri: string) {
  let result = desktopNetwork({ op: "browseNetwork", uri });
  for (let i = 0; i < 1000 && result.ok && result.pending; i++) {
    sleep(10);
    result = desktopNetwork({ op: "pollNetwork" });
  }
  if (!result.ok) {
    throw result.message;
  }
  if (result.pending) {
    throw "Network discovery timed out";
  }
  return result.locations;
}

const caps = desktopCapabilities();
const start = desktopNetwork({ op: "browseNetwork", uri: "network:///" });
if (env("ZX_NAMESPACE_ROOT") !== "/") {
  if (caps.network || start.ok || start.error !== "denied") {
    throw "Restricted discovery";
  }
  print("PASS restricted network");
} else {
  if (!caps.network || !start.ok || !start.pending) {
    throw "Expected asynchronous discovery";
  }
  const busy = desktopNetwork({ op: "browseNetwork", uri: "network:///" });
  const cancel = desktopNetwork({ op: "cancelNetwork" });
  const idle = desktopNetwork({ op: "pollNetwork" });
  if (
    busy.ok ||
    busy.error !== "limit" ||
    cancel.ok ||
    cancel.error !== "cancelled" ||
    idle.ok ||
    idle.error !== "missing"
  ) {
    throw "Invalid discovery lifecycle";
  }
  for (const uri of [
    "file:///",
    "network:///other",
    "smb://user:secret@localhost/",
    "smb://localhost/share",
    "dns-sd://local/?query"
  ]) {
    const invalid = desktopNetwork({ op: "browseNetwork", uri });
    if (invalid.ok || invalid.error !== "invalid") {
      throw "Unexpected discovery address";
    }
  }
  const items = browse("network:///");
  let smb = false;
  let dns = "";
  for (const item of items) {
    if (!item.name || !item.uri) {
      throw "Missing network location";
    }
    if (item.browse && item.uri === "smb:///") {
      smb = true;
    }
    if (item.browse && item.uri === "dns-sd://local/") {
      dns = item.uri;
    }
  }
  if (!smb || !dns) {
    throw "Missing GVfs discovery backends";
  }
  for (const uri of [dns, "network:///"]) {
    const entries = uri === dns ? browse(dns) : items;
    let server = false;
    let shares = false;
    let dav = false;
    for (const entry of entries) {
      if (entry.name.indexOf("ZX Loopback") === 0) {
        if (entry.uri.indexOf("sftp://") === 0 && !entry.browse) {
          server = true;
        }
        if (entry.uri.indexOf("smb://") === 0 && entry.browse) {
          shares = true;
        }
        if (entry.uri.indexOf("dav+sd://") === 0 && !entry.browse) {
          dav = true;
        }
      }
    }
    if (!server || !shares || !dav) {
      throw "Missing loopback records in " + uri;
    }
  }
  print("PASS network and DNS-SD discovery of SMB, SFTP and WebDAV");
}
