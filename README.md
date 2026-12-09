<p align="center">
  <img src="assets/icon0.png" width="128" alt="PS5 Web File Manager icon">
</p>

<h1 align="center">PS5 Web File Manager · Enhanced Edition</h1>

<p align="center">
  An enhanced version of <a href="https://github.com/owendswang/ps5-web-file-manager"><b>PS5 Web File Manager</b></a> by <a href="https://github.com/owendswang">owendswang</a>,<br>
  with a redesigned interface and a set of new tools for managing files on the PS5.
</p>

<p align="center">
  <b>Version 1.17</b> · based on v1.15b · GPLv3+ ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="../../releases/latest">Download</a> ·
  <a href="#disclaimer">Disclaimer</a>
</p>

> [!NOTE]
> This is **not** a separate project. It builds directly on owendswang's PS5 Web File Manager, and all of the
> original design, payload and features are theirs. The changes here are offered back to the original project.
> Enhancements contributed by **[Ahmed Alghazali](https://github.com/ahmed-idriss-alghazali)**.

## Screenshots of the new interface

<p>
  <a href="docs/screenshots/v1.17-list.jpg"><img src="docs/screenshots/v1.17-list.jpg" width="49%" alt="List view with selection actions and folder sizes"></a>
  <a href="docs/screenshots/v1.17-grid.jpg"><img src="docs/screenshots/v1.17-grid.jpg" width="49%" alt="Grid view with game cover art"></a>
  <a href="docs/screenshots/v1.17-transfers.jpg"><img src="docs/screenshots/v1.17-transfers.jpg" width="49%" alt="Background transfers panel with parallel copies"></a>
  <a href="docs/screenshots/v1.17-twopane.jpg"><img src="docs/screenshots/v1.17-twopane.jpg" width="49%" alt="Two-pane mode: internal storage and USB side by side"></a>
</p>

<sub>List view with folder sizes · Grid view with game covers · Transfers running in the background · Two-pane mode</sub>

## What's new in this edition

### A new, simpler interface

- **Modern design**: a dark, clean layout with a new SVG icon set, colour-coded file types, and smooth transitions when opening folders, menus and dialogs. Motion is reduced when the system asks for it.
- **Simpler toolbar**: one **New** menu (folder, text file, upload), an inline search box, and a clickable breadcrumb path. Copy, Move, Rename, Download, Tools and Delete appear only while something is selected.
- **Work while files transfer**: progress lives in a small panel in the corner instead of a full-screen overlay, and it can be minimized to a slim bar.
- **Built for every screen**: larger controls in the PS5 TV browser, a compact layout on phones, and full right-to-left support.
- **New home-screen icon**, applied automatically to launchers that still use the old default icon.

### New features

| Feature | What it does |
| --- | --- |
| 🔎 **Search** | Find files by name in the current folder and all subfolders, with `*` and `?` wildcards. |
| 🖼️ **Grid view** | Thumbnails for images and PKG files, and cover art for game dump folders. |
| 📏 **Folder sizes** | Shown right in the Size column, and sortable. |
| ⚡ **Parallel transfers** | Up to 3 tasks at once; tasks that touch the same files wait instead of failing. |
| 📋 **Task queue** | Line up copies, moves, deletes and more, reorder them, and run them one by one. |
| 🔐 **Checksums** | MD5 or SHA-256 for files or whole folders, with compare and `.md5`/`.sha256` export. |
| 🗜️ **Compress** | Pack a selection to `.zip` or `.tar` on the PS5 (ZIP64 and PAX for big files). |
| 🎬 **Media preview** | Play video and audio files in the browser, with seeking. |
| 🪟 **Two-pane mode** | Browse two folders side by side and copy or move between them. |
| 📱 **Shared clipboard** | Type a link or path on your phone and use it on the PS5. |
| 🔔 **Finish notifications** | PS5 notifications, browser toasts and a chime when long tasks end. |
| ⌨️ **Keyboard shortcuts** | Arrows, Enter, Ctrl+A/C/X/V, Delete, F2, `/` to search, `?` for the full list. |
| 🌐 **Arabic language** | Arabic UI with right-to-left layout, plus a language picker. |
| ✅ **Self-test tool** | `tools/wfm-selftest.mjs` checks every web API against a running payload. |

<details>
<summary><b>Full details of every new feature</b></summary>

- **Redesigned interface**: a clickable breadcrumb path, one **New** menu (folder, text file, upload files or folder), an inline search box, and selection actions (Copy, Move, Rename, Download, Tools, Delete) that appear only while items are selected, next to an "N selected" chip. Icons are a new SVG set: colour-coded file types and matching line icons. Folders slide in when opened, dialogs and menus animate, and progress bars glide between updates. The layout scales up for the PS5 TV browser and condenses on phones. Motion is reduced when the system asks for it.

- **Search** the current folder and all subfolders by name (`*` and `?` wildcards). Results show their folder and work with copy, move, delete, download and the tools below. Searches stop after 500 results or 25 seconds.
- **Grid view** (View menu) with thumbnails for images, PKG icons, and cover art for game dump folders read from `sce_sys/icon0.png`.
- **Keyboard shortcuts** in desktop and phone browsers: arrows, Enter, Space, Ctrl+A, Ctrl+C/X/V, Delete, F2, Backspace, `/` or Ctrl+F to search, `G` for grid view, `Q` for the queue, `?` for the full list. Arrow, Enter, Space and Backspace keys are left to the controller in the PS5 browser.
- **Folder sizes in the Size column**: folders on local and USB storage are measured automatically after each listing, one at a time. Each quick count stops after 3 seconds and then shows a lower bound such as `≥ 41.2 GB`; click ↻ to count everything. On `/` and remote shares, click **Calculate** in the Size column. Sorting by size includes folders.
- **Folder size** (Tools menu): exact total size, file count and folder count of the selection.
- **File-type icons** for folders, text, code, PDF, spreadsheets, documents, images, video, audio, archives, disk images, fonts, PKG and ELF files.
- **Checksums** (Tools menu): MD5 or SHA-256 of selected files or whole folders as a background task with progress. The result window can compare against a pasted hash and save an `md5sum`/`sha256sum`-compatible `.md5`/`.sha256` file next to the selection.
- **Compress** (Tools menu) the selection to `.zip` or `.tar` on the PS5. Entries are stored without compression so large game data packs at disk speed. ZIP64 and PAX headers are used automatically for files over 4 GiB/8 GiB and long names.
- **Background transfers**: progress appears in a panel in the corner instead of covering the page. Click its header to shrink it to a slim progress bar. Keep browsing and working while tasks run; up to 3 run at once, and the folder on screen refreshes when they finish.
- **Task queue**: turn on queue mode in the Queue window, then copy, move, delete, extract, change permissions, checksum or compress as usual. Each task is added to the queue instead of starting. Reorder or remove entries and start the queue. Queued copies and moves check their targets again when they start. "Stop queue after this task" appears under the running task.
- **Finish notifications**: the PS5 shows a system notification when a task started from another device ends, when any task runs longer than a minute, when an upload ends, and when the queue finishes. Browsers show a toast, play a short chime and flash the tab title. Desktop notifications are used when the page is served over HTTPS or localhost.
- **Shared clipboard** (top bar): a text box shared by every browser connected to the PS5. Type a URL, password or path on your phone and use it on the PS5, or open it as a folder. It is kept in memory only (64 KiB maximum) and a dot marks new text.
- **Video and audio preview** for `.mp4`, `.m4v`, `.webm`, `.mkv`, `.mov`, `.mp3`, `.m4a`, `.aac`, `.ogg`, `.opus`, `.wav` and `.flac`, with seeking. Format support depends on the browser.
- **Two-pane mode** (View menu, screens wider than 800px): a second folder list beside the main one with "Copy selected here", "Move selected here" and "Swap panes", for example USB on one side and internal storage on the other.
- **New home-screen icon**: a modern gold folder with transfer arrows. A launcher that still shows the previous default icon is updated on the next start; an icon you replaced yourself is kept.
- **Arabic UI** with right-to-left layout, and a language picker in the status bar (Auto, English, 中文, العربية).

</details>

## About

PS5 web file manager payload. It runs an HTTP UI starting at port `8888`, registers a home screen launcher in the Media category on startup, and provides file operations from the PS5 browser or another browser on the same network. If `8888` is already in use, the payload tries the next port until one is available; the startup notification and home screen launcher use the actual listen port.

## Original features

These come from the original [PS5 Web File Manager](https://github.com/owendswang/ps5-web-file-manager) and are all kept in this edition.

- List files and folders.
- Sort the list by name, type, size, modified time, or permissions. The selected sort mode is saved in browser local storage.
- Change read/write/execute permissions from the permissions column, using checkboxes or a validated four-digit octal mode.
- Copy, move, delete, rename, create files, and create folders.
- Edit UTF-8 text files up to 1 MiB using the built-in plain text editor.
- Multi-select operations.
- Browse SMB, FTP and WebDAV servers through **Manage Paths**, alongside local folder shortcuts.
- Read/write USB NTFS partitions through WFM.
- Copy/move by choosing sources first, then pasting or moving them into the current folder.
- Conflict prompts for overwriting files and merging folders.
- Extract archive files ending with `.7z`, `.001`, `.zip`, `.zipx`, `.rar`, `.part01.rar`, `.arj`, `.bz2`, `.bzip2`, `.tbz`, `.tbz2`, `.cab`, `.gz`, `.gzip`, `.tgz`, `.tpz`, `.lzh`, `.lha`, `.tar`, `.xz`, `.txz`, `.z`, `.taz`, `.zst`, `.tzst`, `.xar`, `.xip`, `.cpio`, `.lzma`, `.pmd`. Extraction requires the separately distributed [`wfm-7zip-helper.elf` helper](https://github.com/owendswang/wfm-7zip-helper) at `/data/wfm/wfm-7zip-helper.elf`.
- Upload single files, multiple files, or folders from a remote browser using the file picker or full-page drag and drop. Upload is hidden in the PS5 browser because it is intended for another device on the network.
- Download selected items individually: files download directly, and each folder downloads as its own `.tar` archive. Download is hidden in the PS5 browser.
- Full-screen task overlay with delayed display, progress, speed, ETA, cancel support, and task recovery after reopening the browser while the payload process is still running.
- Copied/moved files and folders on local storage are set to `0777` where the filesystem supports Unix permissions. FAT/exFAT-style filesystems may ignore chmod.
- Uploaded files are written through temporary files and are renamed into place after the upload completes.
- Chinese and English UI. The browser language is read from `navigator.languages` / `navigator.language`; Chinese uses `zh`, everything else uses English.
- Responsive layout for narrow mobile browsers, including wrapped toolbars and horizontally scrollable file lists.
- Startup notification showing the app name, version, and listen port.
- Home screen launcher icon and browser favicon use the same embedded `icon0.png` data in the PS5 build to avoid storing the icon twice in the ELF.
- Create/edit text files ending with `.txt`, `.json`, `.xml`, `.ini`, `.cfg`, `.conf`, `.md`, `.log`, `.lua`, `.js`, `.css`, `.html`, `.htm`, `.c`, `.h`, `.cpp`, `.hpp`, `.sh`, `.csv`, `.yaml`, `.yml`, `.shn`.
- Preview image files ending with `.png`, `.jpg`, `.jpeg`, `.gif`, `.bmp`, `.webp`.
- Install/Preview PKG files ends with `.pkg`.
- Launch payload files ending with `.elf` by sending them to the ELF loader at `localhost:9021` after confirmation.
- Toggle the PS5 browser between fullscreen and its ordinary layout from the top-right button. The browser reopens the current folder.

<details>
<summary>Screenshots of the original v1.15b interface</summary>

<p>
  <a href="docs/screenshots/20260617_231827.376.jpg" target="_blank"><img src="docs/screenshots/20260617_231827.376.jpg" width="31%" alt="PS5 Web File Manager screenshot 1"></a>
  <a href="docs/screenshots/20260617_232348.855.jpg" target="_blank"><img src="docs/screenshots/20260617_232348.855.jpg" width="31%" alt="PS5 Web File Manager screenshot 2"></a>
  <a href="docs/screenshots/20261110_211425.621.jpg" target="_blank"><img src="docs/screenshots/20261110_211425.621.jpg" width="31%" alt="PS5 Web File Manager screenshot 3"></a>
  <a href="docs/screenshots/20261110_211721.406.jpg" target="_blank"><img src="docs/screenshots/20261110_211721.406.jpg" width="31%" alt="PS5 Web File Manager screenshot 4"></a>
  <a href="docs/screenshots/20260619_131535.239.jpg" target="_blank"><img src="docs/screenshots/20260619_131535.239.jpg" width="31%" alt="PS5 Web File Manager screenshot 5"></a>
  <a href="docs/screenshots/20261110_211551.538.jpg" target="_blank"><img src="docs/screenshots/20261110_211551.538.jpg" width="31%" alt="PS5 Web File Manager screenshot 6"></a>
</p>

</details>

## Build

It depends on PS5 payload SDK first: [ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk#quick-start)

```sh
export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
```

Initialize the pinned dependencies with `git submodule update --init --recursive`.

Building the NTFS library also requires Autoconf, Automake, Libtool and pkg-config on the build host. FUSE, NTFS utilities and crypto tools are not included.

`make` checks for `libmicrohttpd` before building and runs the installer script automatically if it is missing:

```sh
make
```

If the build host has no network access, download the libmicrohttpd source tarball yourself and run the dependency installer once:

```sh
LIBMICROHTTPD_TARBALL=/path/to/libmicrohttpd-1.0.1.tar.gz \
  ./install-libmicrohttpd.sh
```

Then build again:

```sh
make
```

The output is:

```text
web-file-mgr.elf
```

For local browser/UI testing on Linux:

```sh
make linux
./web-file-mgr-linux
```

The Linux build does not include the PS5 home screen installer.

## Usage

Start an ELF loader on the PS5. The common listener port is `9021`.

Send the built payload with netcat or NetCat GUI:

```sh
export PS5_HOST=ps5_ip_address
nc -q0 "$PS5_HOST" 9021 < web-file-mgr.elf
```

After the payload starts, the PS5 notification shows the app name, version, and actual listen port. Open the shown URL in the PS5 browser, for example:

```text
http://${PS5_IP_ADDRESS}:8888/
```

On startup the payload registers a `PS5 Web File Manager` web shortcut in the Media category. Missing launcher files are written; existing icons and names are preserved. Only the loopback URL in `param.json` is updated to the actual listen port, including fallback ports such as `8889`.

### Remote paths

In **Manage Paths → Add Path**, enter a directory URL:

| Protocol | Without credentials | With credentials |
| --- | --- | --- |
| SMB | `smb://server/share/folder` | `smb://user:password@server/share/folder` |
| FTP | `ftp://server/folder` | `ftp://user:password@server/folder` |
| WebDAV | `webdav://server:8080/folder` | `webdav://user:password@server:8080/folder` |

- Replace `server` with an IP address or hostname. Use `/` separators and specify `:port` when needed.
- WebDAV also accepts `http://` and `dav://`. FTPS and HTTPS/TLS are not supported.
- Without credentials requires guest/anonymous access. Use `user@server` to enter the password separately.
- Paths and accounts are saved on the PS5; passwords are saved only in the browser's local storage and removed when the corresponding path is removed from that browser.
- SMB paths include a share name; `smb://server/` can list shares if the server allows it.
- Percent-encode special characters in usernames/passwords: `@` → `%40`, `:` → `%3A`, `%` → `%25`.

### Self-test on a PS5

`tools/wfm-selftest.mjs` exercises every web API against a running payload from a PC on the same network (Node.js 18 or newer, no packages). It works only inside a new folder, `<base>/wfm-selftest-<time>`, and deletes it at the end.

```sh
node tools/wfm-selftest.mjs 192.168.1.50                      # internal storage (/data)
node tools/wfm-selftest.mjs 192.168.1.50 --base /mnt/usb0     # a USB drive
node tools/wfm-selftest.mjs 192.168.1.50 --big-mb 512 --keep  # longer tasks; keep the folder
```

It checks:

- the web page, icons and translations;
- uploads, including Unicode names, path escapes and overwrites;
- byte ranges and the text editor's version checks;
- rename, copy, move, permissions and delete;
- search, folder sizes and MD5/SHA-256 results;
- ZIP and TAR archives, unpacked and compared byte for byte;
- downloads and the shared clipboard;
- parallel tasks, waiting on shared files, cancel, and the queue order;
- error handling.

It prints PASS, FAIL or WARN for each check; WARN means a timing check was inconclusive, so raise `--big-mb`. It ends with a checklist of what needs a person: PKG install, ELF launch, extraction, network shares, NTFS, notifications and the PS5 browser UI. Close the file manager in other browsers while it runs.

## Notes

- Copy, move, delete, extract, permission changes, checksum and compress run as background tasks. Up to 3 tasks started directly run at the same time; more wait for a free slot and start by themselves. Queue mode runs its tasks one after another, which is usually fastest when everything is on the same drive, while parallel tasks help when the source and target drives differ. A task cannot start, and rename, new folder, text saves and uploads are refused, while another running task reads or writes the same files or folders. Browsing, previews, search and downloads stay available during tasks. One upload and one download batch run at a time.
- Delete is recursive and permanent. There is no recycle bin.
- Copy/move tasks can be canceled. A partially copied single file is removed, but partially copied folders are left in place to avoid deleting existing files when merging into an existing target folder.
- Upload tasks can be canceled. A partially uploaded temporary file is removed when possible.
- Selected files download individually, and each selected folder produces its own tar stream. The tar archives are generated by the payload and are not written to PS5 storage first.
- The UI can recover the active task display if the browser is closed and reopened while the payload process is still running.
- Text editing is limited to common text-file extensions. Non-UTF-8 and oversized files are rejected.
- File names are transmitted as UTF-8 through the web API. The payload also attempts to preserve legacy byte-oriented names returned by mounted filesystems so mixed USB filename encodings can still be displayed and operated on.

## FAQ
- The optional fullscreen button patches browser layout in RAM; it does not replace system files.
- If you are using P2JB and this payload causes a kernel panic, avoid using it with that setup. Stability matters more than convenience when each retry takes a long time.
- The preparing stage may calculate folder size and check available space. It can be slow when a folder contains many files, but it helps prevent starting a copy, move, upload, or download operation that cannot be completed safely.

## Disclaimer

- This is an unofficial, fan-made homebrew tool. It is not affiliated with, endorsed by or sponsored by Sony Interactive Entertainment. "PlayStation" and "PS5" are trademarks of Sony Interactive Entertainment Inc. and are used here only to describe what the tool works with.
- This project does not include, host or link to games, game dumps, PKG files, firmware, encryption keys or exploits. Use it only with software and data you own or have the right to use, and follow the laws of your country.
- The software is provided "as is", without warranty of any kind, as stated in the GPL. You use it at your own risk; the authors are not responsible for data loss or damage to your console.

## Credits

- **[owendswang/ps5-web-file-manager](https://github.com/owendswang/ps5-web-file-manager):** the original PS5 Web File Manager this edition is built on. License: GPLv3+.
- **[Ahmed Alghazali](https://github.com/ahmed-idriss-alghazali):** v1.17 enhancements (new interface, icons and the features listed under "What's new").

The original project was built with reference to these projects:

This project was built with reference to these projects:

- **[ps5-payload-dev/websrv](https://github.com/ps5-payload-dev/websrv):** HTTP server structure, static asset embedding ideas, PS5 browser/websrv behavior and PKG install function. SMB connection/authentication and SMB PKG installation reference. License: GPLv3+.
- **[itsPLK/ps5-pkg-manager](https://github.com/itsPLK/ps5-pkg-manager):** HTTP PKG streaming, byte-range handling and installation metadata/icon URL reference. License: GPLv3.
- **[ps5-payload-dev/ftpsrv](https://github.com/ps5-payload-dev/ftpsrv):** PS5 payload conventions, home screen launcher/install flow reference, process handling style and startup installation reference. License: GPLv3+.
- **[seregonwar/zftpd](https://github.com/seregonwar/zftpd):** PS5 TCP socket buffer tuning and high-throughput transfer behavior reference. License: MIT.
- **[itsPLK/ps5-payload-manager](https://github.com/itsPLK/ps5-payload-manager):** Payload building behavior and native browser launch reference. License: GPLv3.
- **[owendswang/ps5-web-browser-fullscreen](https://github.com/owendswang/ps5-web-browser-fullscreen):** Browser fullscreen/restore implementation. License: GPLv3+.
- **[Hermes](https://github.com/facebook/hermes):** Generated bytecode opcode metadata used by the fullscreen dependency. Copyright Meta Platforms, Inc. and affiliates. License: MIT.
- **[libmicrohttpd](https://ftp.gnu.org/gnu/libmicrohttpd/):** Used as the embedded HTTP server library. It is licensed by GNU under the LGPL; this payload links it as the SDK-provided static library.
- **[libsmb2](https://github.com/sahlberg/libsmb2):** SMB2/3 client library. License: LGPLv2.1 or later.
- **[NTFS-3G / libntfs-3g](https://github.com/tuxera/ntfs-3g):** USB NTFS access, by Tuxera and the NTFS-3G contributors. License: GPLv2 or later; used under GPLv3 or later in this project. Original notices are retained in `vendor/ntfs-3g`; build adaptations are in `patches/ntfs-3g-library.patch`.
- **[curl / libcurl](https://github.com/curl/curl):** FTP and HTTP WebDAV transport, including FTP directory parsing. License: curl license; see `vendor/curl/COPYING`.
- **[yxml](https://dev.yorhel.nl/yxml):** Small streaming XML parser used for WebDAV responses. License: MIT; see `vendor/yxml/COPYING`.
- **[ps5-payload-dev/sdk](https://github.com/ps5-payload-dev/sdk):** Payload building foundation. License: GPLv3+.
- **[etaHEN](https://github.com/etaHEN/etaHEN):** ShellUI URI navigation used to return to the PS5 home screen before exit. License: GPLv3.
- **[ezremote](https://github.com/cy33hc/ps5-ezremote-client):** Preview PKG info. License: GPLv2.

## License

The project is distributed under GPLv3 or later, matching the GPLv3+ projects used as implementation references. See `LICENSE`.

Third-party projects retain their own licenses. Do not copy assets or source from the credited projects into another distribution without preserving the corresponding license notices.

The curl, yxml and Hermes-derived metadata retain their original copyright and license notices, also reproduced below for binary distributions.

If distributing binaries, comply with the LGPL terms for libmicrohttpd and libsmb2 in addition to this project's GPL license.

<details>
<summary>curl, yxml and Hermes copyright and permission notices</summary>

### curl / libcurl

COPYRIGHT AND PERMISSION NOTICE

Copyright (c) 1996 - 2026, Daniel Stenberg, &lt;daniel@haxx.se&gt;, and many
contributors, see the THANKS file.

All rights reserved.

Permission to use, copy, modify, and distribute this software for any purpose
with or without fee is hereby granted, provided that the above copyright
notice and this permission notice appear in all copies.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF THIRD PARTY RIGHTS. IN
NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
OR OTHER DEALINGS IN THE SOFTWARE.

Except as contained in this notice, the name of a copyright holder shall not
be used in advertising or otherwise to promote the sale, use or other dealings
in this Software without prior written authorization of the copyright holder.

### yxml

Copyright (c) 2013-2014 Yoran Heling

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be included
in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

### Hermes opcode metadata

MIT License

Copyright (c) Meta Platforms, Inc. and affiliates.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

</details>
