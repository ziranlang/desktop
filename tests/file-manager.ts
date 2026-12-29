import { desktopCapabilities, pollFileManager } from "../desktop";
import { sleep } from "../../process/process";
import { env } from "../../process/command";

if (env("ZX_NAMESPACE_ROOT") !== "/") {
  if (
    desktopCapabilities().fileManager ||
    pollFileManager({ op: "pollFileManager" }).ok
  ) {
    throw "Restricted session accepted requests";
  }
} else {
  const expected = ["ShowFolders", "ShowItems", "ShowItemProperties"];
  let count = 0;
  for (let i = 0; i < 1200 && count < 3; i++) {
    const result = pollFileManager({ op: "pollFileManager" });
    if (!result.ok) {
      throw result.message;
    }
    if (result.method) {
      if (
        !result.active ||
        result.method !== expected[count] ||
        result.paths.length !== 3 ||
        result.paths[2] !== "dav://localhost/dir/a%20b" ||
        result.paths[0] !== "/tmp/a b" ||
        result.paths[1] !== "/tmp/c"
      ) {
        throw JSON.stringify(result);
      }
      count++;
    }
    sleep(10);
  }
  if (count !== 3) {
    throw "Missing file manager requests";
  }
  console.log("FileManager1 passed");
}
