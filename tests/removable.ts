// Run through udisks.py, which offers a USB stick and a disc.
import { sleep } from "../../process/process";
import { desktopDevice, desktopDevices } from "../desktop";
import type { DesktopDevice } from "../desktop";

function find(name: string): DesktopDevice | undefined {
  const list = desktopDevices({ op: "devices" });
  if (!list.ok) {
    throw JSON.stringify(list);
  }
  return list.devices.find((item) => item.name === name);
}

function until(name: string, ready: (item?: DesktopDevice) => boolean) {
  for (let i = 0; i < 100; i++) {
    const item = find(name);
    if (ready(item)) {
      return item;
    }
    sleep(50);
  }
  throw (
    "Timed out waiting for " +
    name +
    " " +
    JSON.stringify(desktopDevices({ op: "devices" }))
  );
}

function eject(device: number): void {
  let state = desktopDevice({ op: "eject", device });
  while (state.ok && state.pending) {
    sleep(10);
    state = desktopDevice({ op: "pollDevice" });
  }
  if (!state.ok) {
    throw JSON.stringify(state);
  }
}

const stops: Record<string, string | undefined> = { STICK: "remove", DISC: undefined };
for (const name of ["STICK", "DISC"]) {
  const item = until(name, (found) => !!found);
  if (!item || item.stop !== stops[name] || !item.canEject || !item.shouldAutomount) {
    throw "Wrong actions " + JSON.stringify(item);
  }
  eject(item.id);
  until(name, (found) => !found);
}
console.log("Removable stick stopped and disc ejected");
