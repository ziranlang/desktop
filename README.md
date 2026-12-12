# Desktop integration

Import `ziran/desktop/desktop`. The portable C99 entry validates requests and
responses in ZX. The Linux provider uses GIO, GTK 3 and GdkPixbuf. Call
`desktopCapabilities()` before enabling commands. The browser reports every
capability as false and returns `unsupported` for valid desktop requests.

Use the absolute virtual path from the namespace entry as `path`. Pass its
reversible spelling through unchanged, including doubled backslashes and
`\xHH` byte escapes. The host resolves `/` against `ZX_NAMESPACE_ROOT` and
checks each path component without following symbolic links. Only directories
and regular files are accepted. External applications receive a host path at
launch time and own any subsequent access.

```ts
import { desktopHandlers, desktopRequest, chooseHandler } from "ziran/desktop/desktop";

const path = "/work/report.txt";
const available = desktopHandlers({ op: "handlers", path });
if (available.ok) {
  const choice = chooseHandler({ op: "choose", path });
  if (choice.ok) {
    desktopRequest({ op: "open", path, handler: choice.handler.id });
  }
}
```

| Operation | Contract |
| --- | --- |
| `handlers` | `desktopHandlers` returns `mime`, up to 512 `{id, name}` handlers and `defaultHandler`, an empty string when unset. |
| `choose` | `chooseHandler` presents a modal system dialog and returns a handler or `cancelled`. Opening and changing the default are separate requests. |
| `open`, `setDefault` | Pass a desktop ID as `handler`. Omit it for `open` to launch the default. These operations and handler lookup accept either `path` or an HTTP, HTTPS or mailto `uri` up to 8192 bytes. |
| `volumes` | `desktopVolumes({op: "volumes"})` returns the rooted filesystem and visible local mounts below it, up to 256 entries. `size` and `free` are bytes available on the filesystem and to the caller respectively. Poll `revision` for mount changes. |
| `icon`, `thumbnail` | `desktopArtwork` takes `path` and an integer `size` of 1–512 pixels. System icons come from the display theme. Thumbnails use installed image decoders with a 32 MiB input and 32 megapixel limit. |
| `release` | Pass the returned `image` to `desktopRequest` when it leaves the view or cache. Each runtime owns up to 4096 live PNG handles and 64 MiB of encoded data. Closing the runtime disposes of remaining artwork. |
| `terminal` | Launch the installed `terminal` executable with `--working-directory` and a separate UTF-8 directory argument. |
| `newWindow` | A standalone native GUI can reopen its own executable with `--location` and the virtual directory. The application handles the argument. Embedded and generic runners lack this capability. |

`desktopRequest` accepts every operation. Narrow signatures above share the
same implementation. Requests are synchronous. Launch success means the OS
accepted the request. Errors have `{ok: false, error, message}`. Use `error`
for program logic. A missing provider returns `unsupported`, and a missing
root or display can return `unavailable`. The version 1 service carries
`[version, operation, location, isUri, option]`. Native handles stay in the
provider and the UI consumes `ImageHandle` values directly.
