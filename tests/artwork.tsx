// The file's icon and its thumbnail, each 48 by 48 in the layout, for artwork.py.
import { print } from "ziran";
import type { ImageHandle } from "ziran";
import { desktopArtwork } from "../desktop";

function picture(op: "icon" | "thumbnail"): ImageHandle | undefined {
  const reply = desktopArtwork({ op, path: "/stripes.png", size: 48 });
  if (!reply.ok) {
    print(op + ": " + reply.message);
    return undefined;
  }
  return reply.image;
}

export default (
  <window title="Artwork" w={96} h={48}>
    <main style="display: flex; background: #ffffff">
      <img src={picture("icon")} width={48} height={48} />
      <img src={picture("thumbnail")} width={48} height={48} />
    </main>
  </window>
);
