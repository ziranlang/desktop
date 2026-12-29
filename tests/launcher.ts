import { desktopCapabilities, desktopRequest, inspectLauncher } from "../desktop";
import { env } from "../../process/command";
const path = env("LAUNCHER_TEST") || "";
const review = inspectLauncher({ op: "inspectLauncher", path });
if (env("ZX_NAMESPACE_ROOT") !== "/") {
  if (desktopCapabilities().launchers || review.ok || review.error !== "denied")
    throw "restricted launchers";
} else {
  if (!review.ok) throw review.message;
  if (env("ZX_EXPECT_LABEL") === "1") {
    if (review.name !== "Test" || review.icon !== "org.example.Test")
      throw "Missing display info";
  } else if (review.name || review.icon) throw "Unexpected launcher label";
  if (
    !desktopCapabilities().launchers ||
    review.command.indexOf("/usr/bin/touch ") !== 0
  )
    throw "wrong command";
  if (inspectLauncher({ op: "inspectLauncher", path: path + ".link.desktop" }).ok)
    throw "followed link";
  if (desktopRequest({ op: "runLauncher", path, version: "0".repeat(64) }).ok)
    throw "accepted stale version";
  const result = desktopRequest({ op: "runLauncher", path, version: review.version });
  if (!result.ok) throw result.message;
}
