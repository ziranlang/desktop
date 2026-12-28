import { print } from "ziran";
import { env } from "../../process/command";
import {
  desktopCapabilities,
  desktopExtensions,
  desktopRequest,
  activateExtension
} from "../desktop";

const dir = env("ZX_EXTENSION_DIR");
if (!dir || !desktopCapabilities().extensions) {
  throw "Needs Thunarx 3, a display and a test folder";
}
const path = dir + "/some picture.png";
const archive = desktopExtensions({ op: "fileActions", paths: [dir + "/archive.zip"] });
if (!archive.ok) {
  throw archive.message;
}
print("archive " + JSON.stringify(archive.items));
if (!archive.items.length) {
  throw "No archive provider";
}
const settings = desktopExtensions({ op: "extensionSettings", paths: [] });
if (!settings.ok || !settings.items.length) {
  throw "No preferences extension";
}
print("settings " + JSON.stringify(settings.items));
const stale = desktopRequest({ op: "activateExtension", id: archive.items[0].id });
if (stale.ok || stale.error !== "missing") {
  throw "Stale action accepted";
}
const folder = desktopExtensions({ op: "folderActions", paths: [dir] });
if (!folder.ok) {
  throw folder.message;
}
print("folder " + JSON.stringify(folder.items));
const pages = desktopExtensions({ op: "propertyPages", paths: [path] });
if (!pages.ok || !pages.items.length) {
  throw "No image properties provider";
}
print("pages " + JSON.stringify(pages.items));
const shown = desktopRequest({ op: "activateExtension", id: pages.items[0].id });
if (!shown.ok) {
  throw shown.message;
}
const actions = desktopExtensions({ op: "fileActions", paths: [path] });
if (!actions.ok) {
  throw actions.message;
}
for (let i = 0; i < actions.items.length; i++) {
  if (actions.items[i].name === "ZX copy") {
    const run = desktopRequest({ op: "activateExtension", id: actions.items[i].id });
    if (!run.ok) {
      throw run.message;
    }
  }
}
const renamers = desktopExtensions({
  op: "renamers",
  paths: [dir + "/SOME Picture.PNG"]
});
if (!renamers.ok || !renamers.items.length) {
  throw "No renamer extension";
}
print("renamers " + JSON.stringify(renamers.items));
for (let i = 0; i < renamers.items.length; i++) {
  const item = renamers.items[i];
  if (item.name === "Uppercase / Lowercase") {
    const reply = activateExtension({ op: "activateExtension", id: item.id });
    if (
      !reply.ok ||
      !reply.names ||
      reply.names.length !== 1 ||
      reply.names[0] !== "some picture.png"
    ) {
      throw "Expected lower case name";
    }
  }
}
const recipients = desktopExtensions({ op: "sendTo", paths: [path] });
if (!recipients.ok) {
  throw recipients.message;
}
for (let i = 0; i < recipients.items.length; i++) {
  if (recipients.items[i].name === "ZX test recipient") {
    const sent = desktopRequest({
      op: "activateExtension",
      id: recipients.items[i].id
    });
    if (!sent.ok) {
      throw sent.message;
    }
    print("PASS recipient");
  }
}
desktopRequest({ op: "dismissExtensions" });
