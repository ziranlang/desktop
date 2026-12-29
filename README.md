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
| `themeIcon` | `desktopArtwork` takes a theme `name` (ASCII letters, digits, hyphens and underscores) and `size` from 1 to 512. Release the image handle after use. |
| `icon`, `thumbnail` | `desktopArtwork` takes `path` and an integer `size` of 1–512 layout pixels. On a scaled display the picture has more pixels, so give its `<img>` a width and height. System icons come from the display theme. Thumbnails use installed image decoders with a 32 MiB input and 32 megapixel limit. Linux returns the original `sourceWidth` and `sourceHeight` in pixels before scaling and orientation. |
| `release` | Pass the returned `image` to `desktopRequest` when it leaves the view or cache. Each runtime owns up to 4096 live PNG handles and 64 MiB of encoded data. Closing the runtime disposes of remaining artwork. |
| `terminal` | Launch the installed `terminal` executable with `--working-directory` and a separate UTF-8 directory argument. |
| `fileManager` | On a full Linux root, `pollFileManager` receives FileManager1 requests. Local file URIs become absolute paths. Supported server URIs retain their escaping and cannot contain passwords, queries or fragments. |
| `pollVolumeManager` | On a full Linux root, the first `desktopRequest({op: "pollVolumeManager"})` starts watching udev. Later calls run `thunar-volman --device-added` for each new block, input or USB device and each inserted disc, one at a time. Call it about once a second while your application manages devices. It returns `unavailable` without udev and reports a missing `thunar-volman` when a device appears. |
| `windowGroup` | Standalone Linux windows can opt into session notifications with `pollWindows`. `closeWindows` asks other instances of the same executable on the same display and namespace root to close. Each window decides whether to act. `pollTabs` opts into receiving local paths via `pollFileManager`. Before subscribing, a new instance can send `openTabs` or `selectTabs` to one listening window. Only a successful reply indicates acceptance. |
| `newWindow` | A standalone native GUI can reopen its own executable with `--location` and the virtual directory. With full filesystem access it also accepts a password-free server `uri` or a Network, Recent, Computer or Trash root. The application handles the argument. Embedded and generic runners lack this capability. |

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

## Desktop devices and actions

Linux with `ZX_NAMESPACE_ROOT=/` exposes `devices` and `actions`. A restricted
root keeps its rooted `volumes` list and cannot issue host-wide requests.

```ts
import { desktopDevices, desktopDevice, desktopCapabilities } from "ziran/desktop/desktop";

if (desktopCapabilities().devices) {
  const result = desktopDevices({ op: "devices" });
  if (result.ok && result.devices.length > 0 && result.devices[0].canMount) {
    desktopDevice({ op: "mount", device: result.devices[0].id });
  }
}
```

`shouldAutomount` reports GIO’s recommendation for an unmounted, mountable volume on a removable drive or removable medium. Listing devices never mounts them. The optional `volumeId` identifies the underlying live volume across mount and unmount changes.

When GIO supplies a volume UUID, the device carries that `uuid` both before and after mounting. Use it to remember display preferences across sessions. Only `id` identifies a live target for a device action.

Items with `canEject` may include `stop`, which says what ejecting does to the drive: `remove` powers it off, `disconnect`, `stop` and `lock` match GIO's drive types, and a missing value means a plain eject. GIO offers this for drives connected after its monitor started. `tests/removable.sh` checks both kinds with a private disk service, without touching a real disk.

Call `desktopDevice` with `mount`, `unmount` or `eject` and a current device ID.
IDs belong to live monitor objects. Enumerate again after a change. `connect`
takes a network `uri` using SMB, SFTP, FTP, FTPS, DAV, DAVS, AFP or NFS.
Use the system authentication prompt. Embedded passwords are refused. The
installed GVfs backends determine protocol support. Network access requires
a GVfs FUSE path for ordinary namespace operations.

Each runtime supports one device operation at a time. While `pending` is true,
call `pollDevice` once per frame, including after `cancelDevice`. Completion
returns a local path or, for connections without FUSE, a mounted `uri`. A device with
an empty path can still be unmounted if `canUnmount` is set.
Device listings retain the supported server URI even when GVfs also provides a local FUSE path. Use the URI to distinguish remote storage when scheduling transfers.

`desktopRequest({op: "action", path: "/tmp", argv: ["ls", "-l"]})` launches a
user-configured command in an existing directory. Supply 1–512 separate words,
including the executable. PATH lookup is enabled. No shell parses the arguments.

These operations extend the existing C99 desktop protocol. Linux reuses system
GIO 2.84.4 and GTK 3.24.49 (LGPL-2.1-or-later) for volume monitoring, asynchronous
mounts, authentication and process launch. The process module's spawn API lacks
a per-launch working directory. No upstream sources or new dependencies were added.
Pass `startupName` to request desktop startup feedback for a graphical program. On supporting displays the provider passes a launch ID to the child and cancels the notification if spawning fails. The argument vector stays unchanged.

`tests/devices.ts` covers full and restricted roots. Set `GIO_USE_VFS=local` and
`ZX_TEST_LOCAL_GIO=1` to exercise an unavailable backend without network access.

## File manager extensions

Linux with full filesystem access discovers installed Thunarx 3 providers when
`desktopCapabilities().extensions` is true. The desktop service dynamically
loads the system library. `desktopExtensions({op: "fileActions", paths: ["/tmp/example.zip"]})`
returns menu labels, sensitivity and IDs for this selection. `folderActions`
takes one directory, `dropActions` takes the destination followed by source
paths, `propertyPages` and `renamers` take selected paths and `extensionSettings`
takes an empty list. `sendTo` reads the XDG `Thunar/sendto` desktop entries
through GIO independently of Thunarx. The maximum selection is 512 paths.

Use `activateExtension({op: "activateExtension", id})` on a chosen item.
Renamers return proposed `names` in selection order. The caller previews,
validates and commits them. Native property pages and configuration widgets
belong to the installed plugin. A new query, activation or `dismissExtensions`
expires the previous menu. Call `pumpExtensions` while plugin windows are active.

The provider uses the public Thunarx 3 interface (4.20.2, LGPL-2.0-or-later),
GModule, GTK and GIO. Only Linux requires the host adapter. No plugin sources
or libraries are bundled. The portable C99 client validates selections,
results and identifiers. From Projects run `sh ziran/ziran/modules/desktop/tests/extensions.sh`
with Thunarx, the archive, renamer, custom-action and image plugins, ImageMagick
and xdotool installed. The test uses an isolated XDG configuration and display.

Successful opens of local regular files with full filesystem access update GTK history when enabled, preserving private entries.

`recentFiles({op: "recent"})` returns up to 512 non-private local paths from
GTK desktop history in descending history modification order. `forgetRecent` removes a path
from history without changing the file. Both require a full Linux namespace
and a GTK display. Clients must handle paths that have since disappeared.

## Browse Network

Check `desktopCapabilities().network` for full Linux desktop access. Start
`desktopNetwork({op: "browseNetwork", uri: "network:///"})` and call
`desktopNetwork({op: "pollNetwork"})` once per frame while `pending` is true.
The completed snapshot has up to 512 `locations`. Display each `name`. Pass its
`uri` back to `browseNetwork` when `browse` is true, otherwise pass it to
`desktopDevice({op: "connect", uri})`. Refresh by starting a new request.
`cancelNetwork` returns the `cancelled` error immediately and frees the single
browse slot. Device operations have a separate slot.

The portable C99 client validates requests and results. The Linux provider
reuses system GIO (LGPL-2.1-or-later) and its installed GVfs backends for
virtual network locations outside the local filesystem namespace. It enumerates
on a cancellable worker, exposes supported SMB and local DNS-SD roots even on
an empty network and uses GIO shortcut targets for servers and shares. Browsing
an SMB server may mount its browser without prompting. Connect handles share
authentication and DNS-SD WebDAV addresses.

Run `sh tests/network.sh` with GVfs SMB and DNS-SD, Avahi and Python D-Bus
installed. Private session buses isolate GVfs. Temporary Avahi records use only
the loopback interface. The test opens no server connections.

On a full Linux root, `inspectLauncher` returns the GIO command and a content version for a regular `.desktop` application or link file up to 256 KiB. A link also returns its address in `url`. Optional `name` and theme `icon` describe eligible executable or system launchers. `trusted` is true for launchers in the XDG application folders and for executable launchers whose current contents the user approved in this provider or in an Xfce application. Other users must not be able to write to the file. Show the command and ask the user before sending `runLauncher` with that version for any other launcher. GIO launches from the checked snapshot. Add `trust: true` after the user agrees to approve these contents. This makes the file executable for everyone who can read it and records the checksum in `metadata::xfce-exe-checksum`. Any later edit withdraws the approval. Without `trust` the provider leaves the file unchanged. `editLauncher` opens the Xfce editor when `launcherEditor` is available.

### Mounted network folders

With full desktop access, use `desktopNetwork({op: "browseMounted", uri})`
for an already mounted GVfs server. A directory has `browse` set. A regular
file has `file` and its byte `size`. Both expose `modified`, `accessed`, `created` and `changed` in Unix seconds when available. Set `pageSize` from 1 to 16,384 to stream a directory. Collect `locations` from every response, including pending responses, and call `pollNetwork` until `pending` is false. Without `pageSize` the provider lists up to 16,384 items
and reports an error for larger folders. A symbolic link has `link` and, when provided, `linkTarget`. It is neither browsable nor a regular file. Deleting it removes the link itself. `resolveRemote` takes a selected link’s `uri` and `expected` revision and returns a single file or folder in `locations`. Only explicit opens should resolve links. The GIO worker resolves server path components within the mount and stops after 40 links. `linkRemote` takes a source `uri`, `expected`, a destination folder `destination` and a single unused `name`. It creates a relative link on that mount. `copyRemote` preserves link text, including dangling links, even inside a folder. Verification compares the link text without reading its target. Link creation reuses GIO’s native symbolic link support and requires a supporting backend.
`chooseHandler` opens the GTK application chooser. **Use a custom command** saves a command as an application of the user, which the context menu of the list can remove again. With `offerDefault: true` the dialog also offers to make the choice the default application.

`desktopHandlers` and `chooseHandler` accept server URIs with a full namespace root. Suggestions use the filename without contacting the server. `setDefault` accepts a server URI for a known filename type and a URI-capable handler. The resulting desktop association also applies to local files of that type. `desktopNetwork({op: "openRemote", uri, handler})` checks the actual document and opens it with the selected URI-capable desktop application. Omit `handler` for the default application. It skips links and desktop launchers and never downloads a local copy itself.

`previewText` reads a mounted regular file up to 64 KiB into `text` when it is UTF-8. `previewImage` reads up to 32 MiB and returns an `image` handle scaled to 512 pixels, plus `sourceWidth` and `sourceHeight`. Both take `uri` and use the network poll and cancellation API. Release the image like other desktop artwork.

`desktopNetwork({op: "download", uri, directory})` saves a regular file or folder tree
under its existing name in an absolute local directory. The worker holds
that directory open and stages the complete file before publication. Use `upload` with a destination folder `uri` and absolute local `source` to upload a file or folder tree. The provider stages the upload in the selected folder before moving it into place. `createRemoteFile` and `createRemoteFolder` accept the parent `uri` and a single `name`. `renameRemote` takes the item `uri` and a new `name` in the same folder. Staged uploads and renames require native server moves for publication. Renames always require an unused name. All requests share the network poll and cancellation API.

`browseMounted` supplies a `revision` per item. Send it as `expected` when renaming, deleting, trashing, copying, moving or downloading a selection. The Linux worker uses the existing GIO 2.84.4 no-follow metadata queries and GLib checksums (LGPL-2.1-or-later) to recheck the source URI, type, link target, size and available file ID, modification time and ETag before acting. This checks the selected item only. Changes after that check or changes invisible to the backend’s metadata can still go undetected.

Set `space: true` with `browseMounted` to receive `space` with the server's total `size` and `free` bytes on the last page, when the server reports them. Check the `serverSpace` capability first.

Mounted listings expose `size` for files and symbolic links and `allocatedSize` for disk usage when GIO reports them. The existing no-follow query requests `standard::allocated-size` alongside `standard::size`. Missing values are omitted. Zero is a valid byte count.

Mounted items may include Unix `mode` (the low 12 bits), `uid` and `gid`. The Linux worker reuses GIO 2.84.4 (LGPL-2.1-or-later) to check writable attributes. Items with `canChmod` accept `chmodRemote` with `uri`, `expected` revision and `mode` from 0 through 0o777. The worker rejects links and mount roots, keeps the existing special bits, and reads the result back. For a folder, supply `fileMode` to apply that mode to enclosed regular files and `mode` to every directory. Hidden entries are included. Links are skipped. The worker plans at most 16,384 items to a depth of 128 folders, then changes children before parents. The optional `changes` array includes each verified change in execution order with `uri`, resulting `revision` and `previousMode`, including completed changes before a worker error. Reverse the list and submit individual `chmodRemote` requests without `fileMode` to restore permissions.

New files, folders, links, uploads and same-server copies can return `changes` with a `digest` of the names, types, link text and file bytes actually written. To undo a creation use `removeCreatedRemote` with its `uri`, `revision` as `expected`, and `digest`. It checks the complete tree before removal, rechecks each entry and checks for empty directories before deleting them. Renames and native moves return a destination revision for the inverse rename or move to an unused name. Do not infer an inverse from a listing or issue a recursive delete for undo. In a copy merge, each new child of an existing folder gets its own receipt covering its full subtree. An upload includes the original `local` path, a server copy includes `origin` and `originRevision`, and a download identifies the exact source and local output. Redo those children individually, without merging. Existing folders, skipped items, replacements and move merges have no removal receipt. These GIO checks cannot provide transactional isolation from simultaneous writes.

When copying over a regular file, including inside a merge, the Linux provider can return a single-use `token` in place of a removal digest. Send `restoreReplacement` with the returned `uri` and `token` to swap versions. The provider binds the destination internally, verifies its revision and SHA-256 content digest and returns a new token for Redo when verifiable. A download swap works offline. A server swap requires a mounted destination and a native replacement move. The session retains at most 128 versions in memory, reserving the larger of the two sizes per pair, up to 32 MiB per file and 64 MiB total. Oldest versions expire first. Missing size, unreadable contents, special permission bits, other local owners or limits can prevent a receipt. This restores file contents and ordinary permissions when available. It does not restore arbitrary metadata or hard-link relationships.

For a move merge or replacement, submit `restoreMove` with the returned `uri` and `token`. The Linux worker records each destination write and each verified source removal separately. It checks both trees before replay, recreates missing source folders and files, restores displaced versions and removes only its own additions. It refuses changed files, occupied names, symbolic link parents and unexpected children. A failed or cancelled move can return a token for the completed changes. Keep polling when `cancelNetwork` returns `pending`. If a replay stops partway, retry the original token for the remaining steps and use the returned token to reverse the completed part. A fully consumed token expires. History shares the session version limits above and retains at most 32,768 move steps. When a safe inverse cannot be retained, the reply includes `historyIncomplete` and omits the move token.

`download` and `moveToLocal` return the resulting `local` path and a `digest` covering the parent and entry identities, names, metadata and bytes written. `removeDownload` takes the original server `uri`, the returned path as `source` and `digest`. It checks the complete local tree before unlinking anything, without contacting the server. Use the original revision for a new download. To reverse a move, send its digest on the opposite move to an unused destination. Use the `moveToServer` receipt’s `uri` and `revision` as the source and `expected` for `moveToLocal`. Both directions check the source tree before transferring and again before the ordinary byte comparison and source removal. An interrupted move can leave copies on both sides.

On backends advertising `canTrash`, `trashRemote` returns a receipt only if GIO exposes a new, unique Trash entry with the same original path and a verifiable file and filesystem ID on the same mount. `restoreTrashedRemote` takes the original `uri`, the returned `revision` as `expected` and the tree `digest`. It rechecks identity and contents and requires a native move to the unused original location. A successful restore supplies a fresh revision for `trashRemote`. Without this evidence the client must leave recovery to the backend.

From the Projects root, run the SFTP test with OpenSSH, GVfs, iproute2, util-linux, a private D-Bus session and unprivileged network namespaces available. The fixture creates temporary identities and a loopback-only SFTP server.

```sh
sh ziran/ziran/modules/desktop/tests/sftp.sh sh -ec '
  gio mount "$ZX_SFTP"
  ziran/ziran/ziran run ziran/ziran/modules/desktop/tests/sftp.ts
  test "$(stat -c %a "$HOME/share/document.txt")" = 600'
```

Run `tests/webdav.py` with system Python, libphodav 3, PyGObject and GVfs,
passing the Ziran runner, `run` and `tests/webdav.ts` from the Projects root. Run `tests/webdav-moves.ts` separately with the same fixture for move history, conflicts, cancellation and replacement tests. `tests/webdav-many-moves.ts` makes more moves than a mount can hold replies for.

GVfs 1.57.2 never releases its reply to a WebDAV move, and the mount stops answering at the 33rd. The provider renames within a folder, and replaces files with a server copy and a removal, because GVfs does release those replies. Moves between folders use the native request 12 times per process. After that, files use a server copy and folders use the checked streaming transfer, and the source is removed only when unchanged. A server may give such copies a new modification time. Native moves made by other applications count towards the same limit in GVfs and cannot be seen here.

Pass `paused: true` with `pollNetwork` to suspend a streaming transfer at its next file or buffer boundary. Use `paused: false` to resume. A plain poll leaves the state unchanged. Cancellation wakes suspended workers. Verification, native server moves and final publication can finish once copying ends.

Set `direct: true` to create new files directly at their destination on uploads,
downloads, server copies and streamed moves. This also applies to nested files.
Replacements still stage. A server can expose unfinished data. If a direct write
fails without a matching server entity tag, the partial file may remain.

During uploads, downloads and server copies, `transferred` reports bytes written so far across the entire item, including nested files. It excludes verification reads and is absent until the first write. Completion still requires a successful final poll.

When `exists` includes `mergeable: true`, retry with `merge: true` to combine directories during a streaming transfer. Only a top-level regular file conflict marked `replaceable: true` permits retry with `replace: true`. Replacement cannot be combined with merging. By default, a nested filename conflict stops the transfer and leaves completed copies in place.

For an interactive merge, also set `interactive: true`. When a pending reply includes `collision`, the worker waits at that child. Show its `uri` and pass its `id` back in `pollNetwork` with `decision: {id, action}`. Use `skip` to leave the source and destination alone, `keep` with a new single `name` inside `decision` to save both, or `replace` only when `collision.replaceable` is true. Continue polling the returned state, including after a decision. An occupied alternative prompts again. On a dismissed prompt send `cancelNetwork` to wake the worker. Completed replies report `skipped` when nonzero. Verification follows renamed children and leaves skipped sources and their containing directories in place on moves.

Pass an optional single-component `name` on a copy or move to choose the destination name. A top-level collision detected before transfer returns `exists`. The default behavior preserves the existing item.

Set `verify: true` on `download`, `upload` or `copyRemote` to compare the published files byte for byte with their sources. A failed check leaves both copies for inspection.

`moveToLocal` and `moveToServer` accept the same arguments as `download` and `upload`. They compare each published file byte for byte and recheck its metadata before removing the source. A cancelled folder move can leave items split between both locations.

Folder transfers include hidden files and empty directories. They merge only on request and stop at special files or 128 levels of directories. Uploads and downloads reject symbolic links. Each completed file remains available on error or cancellation. Run `sh tests/transfer.sh` for a round trip through a temporary WebDAV share, duplicate checks, link rejection and cancellation.

Mounted entries advertise `canTrash` when GIO supports it. `trashRemote` takes the item `uri`, rechecks support and sends a Trash request to the server. It rejects mount roots and never switches to permanent deletion.

Use `copyRemote` or `moveRemote` with the source `uri` and a mounted folder `destination`. Copy uses a staging file by default. Move uses a native server move unless you explicitly merge existing directories. A merge verifies each copied file before removing its source. Both reject a destination inside the source. `deleteRemote` removes a selected `uri` and its children permanently. Confirm with the user before submitting it. A cancelled or failed deletion may have already removed some children. These operations reject mount roots.
