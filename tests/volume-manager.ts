import { desktopRequest } from "../desktop";
import { print } from "ziran";
import { env } from "../../process/command";
import { sleep } from "../../process/process";

// The first call subscribes. Later calls start the manager for each new device.
const seconds = Number(env("WATCH_SECONDS") || "0");
for (let i = 0; i <= seconds * 10; i++) {
  const reply = desktopRequest({ op: "pollVolumeManager" });
  if (!reply.ok) {
    print(reply.error);
    break;
  }
  if (!i) {
    print("watching");
  }
  if (seconds) {
    sleep(100);
  }
}
