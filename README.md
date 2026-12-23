# Desktop integration

Import `ziran/desktop/desktop`. The portable C99 entry validates requests and
responses in ZX. The Linux provider uses GIO, GTK 3 and GdkPixbuf. Call
`desktopCapabilities()` before enabling commands. The browser reports every
capability as false and returns `unsupported` for valid desktop requests.
Android does the same, so portable applications build unchanged.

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
| `icon`, `thumbnail` | `desktopArtwork` takes `path` and an integer `size` of 1–512 layout pixels. On a scaled display the picture has more pixels, so give its `<img>` a width and height. System icons come from the display theme. Thumbnails use installed image decoders with a 32 MiB input and 32 megapixel limit. |
| `release` | Pass the returned `image` to `desktopRequest` when it leaves the view or cache. Each runtime owns up to 4096 live PNG handles and 64 MiB of encoded data. Closing the runtime disposes of remaining artwork. |
| `terminal` | Launch the installed `terminal` executable with `--working-directory` and a separate UTF-8 directory argument. |
| `newWindow` | A standalone native GUI can reopen its own executable with `--location` and the virtual directory. The application handles the argument. Embedded and generic runners lack this capability. |

`desktopActivity()` returns aggregate session `idleMs` and suspend-inclusive
monotonic `elapsedMs`, and suspend-exclusive `awakeMs`, all integer milliseconds.
No namespace root is required. `desktopCapabilities().activity` is true only when
the host supplies all three.
Linux X11 reuses libXss's MIT Screen Saver extension (`XScreenSaverQueryInfo`)
and Linux `CLOCK_BOOTTIME` / `CLOCK_MONOTONIC`. Idle includes input in other applications on that
X server, resets on input and wraps after about 49.7 days (the X11 32-bit
counter). Callers must handle a decreasing idle sample as a reset. Uptime
includes suspend; `awakeMs` excludes it. Both are unaffected by civil-clock changes.
The difference between their deltas measures suspend time. Only aggregate
durations are queried; no input events or application identities are recorded.
Wayland/Xwayland and hosts without the provider return explicit `unsupported`;
a missing display or failed query returns `unavailable`. No focus estimate,
alternative clock, service or input subscription is used.

Reuse checked against installed libXss 1.2.3 and libX11 1.8.12 (MIT/X11
licenses), their system headers, and Linux's existing `clock_gettime` API.
The existing desktop service owns the host I/O; its portable C99 client validates
all three durations. No upstream sources are copied.

Run `python3 modules/desktop/tests/activity.py --artifacts /absolute/path/outside/the/repository`
from the SDK for fresh native checks: real idle/elapsed progression and reset by
another client on a private Xvfb server, headless unavailability, and explicit
Wayland rejection. No owner display, input event recording or accounts are used.

`desktopRequest` accepts every operation, including `{op: "activity"}`. Narrow signatures above share the
same implementation. Requests are synchronous. Launch success means the OS
accepted the request. Errors have `{ok: false, error, message}`. Use `error`
for program logic. A missing provider returns `unsupported`, and a missing
root or display can return `unavailable`. The version 1 service carries
`[version, operation, location, isUri, option]`. Native handles stay in the
provider and the UI consumes `ImageHandle` values directly.
