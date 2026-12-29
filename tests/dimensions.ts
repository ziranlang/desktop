import { print } from "ziran";
import { desktopArtwork, desktopRequest } from "../desktop";

for (const size of [16, 128]) {
  const reply = desktopArtwork({ op: "thumbnail", path: "/landscape.png", size });
  if (reply.ok) {
    print(size + " " + reply.sourceWidth + "x" + reply.sourceHeight);
    desktopRequest({ op: "release", image: reply.image });
  } else print(reply.message);
}
