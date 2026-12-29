import { print } from "ziran";
import { desktopArtwork, desktopRequest } from "../desktop";

for (const name of ["folder-documents", "../folder", "folder-music"]) {
  const result = desktopArtwork({ op: "themeIcon", name, size: 20 });
  if (result.ok) {
    const release = desktopRequest({ op: "release", image: result.image });
    if (release.ok) print(name + " released");
  } else print(name + " " + result.error);
}
