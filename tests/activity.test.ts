import { print } from "ziran";
import { env } from "../../process/command";
import { sleep } from "../../process/process";
import { desktopActivity, desktopCapabilities } from "../desktop";

const mode = env("ZX_ACTIVITY_TEST_MODE");
if (mode === "live") {
  if (!desktopCapabilities().activity) {
    throw "X11 activity capability missing";
  }
  const before = desktopActivity();
  if (!before.ok) {
    throw "First activity sample failed";
  }
  print("ACTIVITY " + JSON.stringify(before));
  sleep(1200);
  const idle = desktopActivity();
  if (
    !idle.ok ||
    idle.elapsedMs - before.elapsedMs < 1000 ||
    idle.awakeMs - before.awakeMs < 1000 ||
    Math.abs(idle.elapsedMs - before.elapsedMs - (idle.awakeMs - before.awakeMs)) >
      100 ||
    idle.idleMs - before.idleMs < 1000
  ) {
    throw "Real idle/elapsed time did not advance";
  }
  print("ACTIVITY " + JSON.stringify(idle));
  sleep(1200);
  const input = desktopActivity();
  if (!input.ok || input.elapsedMs <= idle.elapsedMs || input.idleMs >= idle.idleMs) {
    throw "Input from another X11 client did not reset idle";
  }
  print("PASS desktop activity elapsed/idle and other-client input reset");
} else {
  if (desktopCapabilities().activity) {
    throw "Unsupported host advertised activity";
  }
  const sample = desktopActivity();
  if (
    sample.ok ||
    sample.error !== (mode === "wayland" ? "unsupported" : "unavailable")
  ) {
    throw "Activity must preserve its explicit unsupported/unavailable state";
  }
  print("PASS desktop activity " + mode);
}
