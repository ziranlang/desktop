# Changelog

## Unreleased

- Keep WebDAV mounts answering after many moves by avoiding a GVfs request that never releases its connection.
- Report the total and free space of a mounted server.
- Stop drives that support it when ejecting, so they power off, disconnect or lock.
- Run the Xfce volume manager for new devices and inserted discs while an application polls for them.
- Report disk usage and symbolic link lengths when supplied by a mounted server.
- Check selected server items for changes before renames, removal and transfers.
- Change permissions recursively and verify undo of created files, copies and other changes on mounted servers.
- Identify and restore unchanged server Trash entries when GIO provides a verifiable original location.
- Check changes before undoing merged copies and moves, restore displaced files and retry interrupted move history.
- Allow direct transfers of new files to, from and between mounted servers.
- Receive supported server addresses in desktop file manager requests and identify server mounts with local FUSE paths.
- Set the default desktop application for a known file type from a server document.
- Open, create and copy symbolic links on mounted servers and remove links without following them.
- Request desktop startup feedback when launching a graphical action.
- Pause, resume and report bytes written while copying files and folders to, from or between mounted servers.
- Preview text and images on mounted servers without saving local copies.
- Merge mounted folders during copies and moves and resolve nested conflicts with Skip, Keep both or Replace.
- Report per-item Trash support and move mounted items to Trash only when the server permits it.
- Choose a URI-capable application for documents on mounted servers.
- Add a custom command in the application chooser, remove it again or make the choice the default application.

- Create empty files on mounted servers without replacing existing items.
- Report available volume UUIDs and automatic mount recommendations for removable media.
- Look up Linux theme icons and report names and icons for executable or system launchers.
- Return the original pixel dimensions with Linux thumbnails.
- Stream mounted directories in cancellable pages without a total entry limit.
- Report available timestamps for files and folders on mounted servers.
- Verify mounted downloads, uploads and server copies on request, and always verify moves across local and mounted storage.
- Let standalone Linux applications request that their other windows close or open local paths as tabs.
- Open mounted server documents with Linux applications that support URIs.
- Record opened local files in Recent when Linux desktop privacy settings allow it.
- Reopen server addresses and desktop locations in separate standalone windows on Linux.
- Copy, move and permanently delete items within mounted servers, including folders.
- Browse mounted folders, create folders, rename items and transfer files and folder trees on Linux without requiring GVfs FUSE.
- Inspect and launch reviewed Linux application and link shortcuts, share approved launchers with Xfce, or edit them with the Xfce launcher editor.
- Browse network locations, SMB servers and DNS-SD services asynchronously on Linux.
