# Changelog

## v1.17 (Enhanced Edition)

Based on [PS5 Web File Manager](https://github.com/owendswang/ps5-web-file-manager) v1.15b by owendswang.
Enhancements contributed by [Ahmed Alghazali](https://github.com/ahmed-idriss-alghazali).

### Interface

- Redesigned interface: dark theme, design tokens, new SVG icon set with colour-coded file types.
- Clickable breadcrumb path, one **New** menu, inline search, and selection actions that appear only when needed.
- Smooth transitions for folders, menus, dialogs and progress bars; reduced motion is respected.
- Transfers run in a minimizable corner panel instead of a blocking full-screen overlay.
- Layout scales up for the PS5 TV browser and condenses on phones.
- New home-screen icon; launchers still using the old default icon are updated on start.
- Arabic translation with right-to-left layout, and a language picker (Auto, English, 中文, العربية).

### Features

- Recursive search with `*` / `?` wildcards.
- Grid view with image and PKG thumbnails and game cover art.
- Folder sizes in the Size column, plus an exact Folder size tool.
- MD5 / SHA-256 checksums for files and folders, with compare and `.md5` / `.sha256` export.
- Compress the selection to `.zip` or `.tar` (stored, ZIP64 and PAX for large files).
- Video and audio preview.
- Two-pane mode with copy / move between panes.
- Shared clipboard between all connected browsers.
- Task queue (reorder, remove, stop after current task).
- Up to 3 tasks run in parallel; tasks touching the same files wait instead of failing.
- Finish notifications on the PS5 and in the browser.
- Keyboard shortcuts.

### Fixes

- Downloading a file from a PC browser failed with "Unknown API".
- Game cover art was never found in `sce_sys/icon0.png`.
- Copy failed with "A running task is using this item" when the copy only read that folder.
- Non-ASCII text in the shared clipboard was garbled.

### Testing

- `tools/wfm-selftest.mjs`: about 70 checks across every web API, runnable against a PS5 from any PC.
- CI builds the PS5 ELF and runs the self-test on Linux, on an NTFS volume, and on FreeBSD.

## v1.15b

Original release by owendswang. See the [original repository](https://github.com/owendswang/ps5-web-file-manager).
