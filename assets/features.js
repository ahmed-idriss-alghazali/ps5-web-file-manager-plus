/*
 * Part of PS5 Web File Manager v1.17 (Enhanced Edition), based on
 * PS5 Web File Manager by owendswang - https://github.com/owendswang/ps5-web-file-manager
 * Added in 2026 by Ahmed Alghazali. License: GPLv3 or later (see LICENSE).
 */

/* PS5 Web File Manager feature extensions, loaded after main.js:
   search, grid view with covers, keyboard shortcuts, folder size, checksums,
   compress, task queue, completion notifications, shared clipboard, media
   preview, two-pane mode and the language picker.
   main.js calls into the functions marked "hook" below. */

const VIEW_KEY = "ps5-web-file-mgr:view";
const TWO_PANE_KEY = "ps5-web-file-mgr:two-pane";
const SIDE_PATH_KEY = "ps5-web-file-mgr:side-path";
const QUEUE_MODE_KEY = "ps5-web-file-mgr:queue-mode";
const CLIPBOARD_SEEN_KEY = "ps5-web-file-mgr:clipboard-seen";
const VIDEO_RE = /\.(mp4|m4v|webm|mkv|mov)$/i;
const AUDIO_RE = /\.(mp3|m4a|aac|ogg|opus|wav|flac)$/i;
const THUMB_MAX_BYTES = 12 * 1024 * 1024;
const THUMB_LIMIT = 240;
const PKG_ICON_LIMIT = 48;
const LONG_TASK_SECONDS = 10;
const CLIPBOARD_POLL_MS = 2000;
const TOAST_MS = 7000;

let lastSpaces = [];
let lastTasks = [];
let queueRunning = false;
let queueMode = readFlag(QUEUE_MODE_KEY);
let viewMode = readSetting(VIEW_KEY) === "grid" ? "grid" : "list";
let twoPane = readFlag(TWO_PANE_KEY);
let searchState = null;
let sideCwd = readSetting(SIDE_PATH_KEY) || "/";
let sideEntries = [];
let sideLoading = false;
let sideLoaded = false;
let clipboardVersionSeen = Number(readSetting(CLIPBOARD_SEEN_KEY) || 0);
let clipboardServerVersion = 0;
let clipboardLoadedVersion = -1;
let clipboardDirty = false;
let clipboardPollTimer = 0;
let thumbBudget = 0;
let pkgIconBudget = 0;
let checksumState = null;
let audioContext = null;
let baseTitle = "";
let notificationAsked = false;
const seenActiveTasks = new Map();

const sharedClipboardBtn = document.getElementById("sharedClipboardBtn");
const sharedClipboardOverlayEl = document.getElementById("sharedClipboardOverlay");
const sharedClipboardTextEl = document.getElementById("sharedClipboardText");
const sharedClipboardStatusEl = document.getElementById("sharedClipboardStatus");
const sharedClipboardOpenBtn = document.getElementById("sharedClipboardOpenBtn");
const sharedClipboardReloadBtn = document.getElementById("sharedClipboardReloadBtn");
const searchBtn = document.getElementById("searchBtn");
const searchBannerEl = document.getElementById("searchBanner");
const searchBannerTextEl = document.getElementById("searchBannerText");
const queueBtn = document.getElementById("queueBtn");
const queueCountEl = document.getElementById("queueCount");
const queueOverlayEl = document.getElementById("queueOverlay");
const queueListEl = document.getElementById("queueList");
const queueModeInputEl = document.getElementById("queueModeInput");
const queueStartBtn = document.getElementById("queueStartBtn");
const queueClearBtn = document.getElementById("queueClearBtn");
const toolsMenuEl = document.getElementById("toolsMenu");
const listViewBtn = document.getElementById("listViewBtn");
const gridViewBtn = document.getElementById("gridViewBtn");
const twoPaneBtn = document.getElementById("twoPaneBtn");
const searchFormEl = document.getElementById("searchForm");
const searchInputEl = document.getElementById("searchInput");
const breadcrumbEl = document.getElementById("breadcrumb");
const selectionCountEl = document.getElementById("selectionCount");
const selectionClearBtn = document.getElementById("selectionClearBtn");
const progressMemory = new Map();
const sidePaneEl = document.getElementById("sidePane");
const sidePathEl = document.getElementById("sidePath");
const sideListEl = document.getElementById("sideList");
const sideSpaceSelectEl = document.getElementById("sideSpaceSelect");
const sideParentBtn = document.getElementById("sideParentBtn");
const sideCopyBtn = document.getElementById("sideCopyBtn");
const sideMoveBtn = document.getElementById("sideMoveBtn");
const sideSwapBtn = document.getElementById("sideSwapBtn");
const mediaOverlayEl = document.getElementById("mediaOverlay");
const mediaNameEl = document.getElementById("mediaName");
const mediaStageEl = document.getElementById("mediaStage");
const mediaStatusEl = document.getElementById("mediaStatus");
const mediaCloseBtn = document.getElementById("mediaCloseBtn");
const infoOverlayEl = document.getElementById("infoOverlay");
const infoTitleEl = document.getElementById("infoTitle");
const infoContentEl = document.getElementById("infoContent");
const infoCloseBtn = document.getElementById("infoCloseBtn");
const checksumOverlayEl = document.getElementById("checksumOverlay");
const checksumTitleEl = document.getElementById("checksumTitle");
const checksumTextEl = document.getElementById("checksumText");
const checksumCompareInputEl = document.getElementById("checksumCompareInput");
const checksumCompareResultEl = document.getElementById("checksumCompareResult");
const toastAreaEl = document.getElementById("toastArea");
const langSelectEl = document.getElementById("langSelect");
const toolActionButtons = ["sizeBtn", "md5Btn", "sha256Btn", "zipBtn", "tarBtn"]
  .map(id => document.getElementById(id));

function readSetting(key) {
  try {
    return localStorage.getItem(key) || "";
  } catch (err) {
    return "";
  }
}

function writeSetting(key, value) {
  try {
    if (value === null) localStorage.removeItem(key);
    else localStorage.setItem(key, value);
  } catch (err) {
  }
}

function readFlag(key) {
  return readSetting(key) === "1";
}

function featureOverlays() {
  return [mediaOverlayEl, infoOverlayEl, checksumOverlayEl, sharedClipboardOverlayEl, queueOverlayEl];
}

/* hook: historyBlocked() */
function featureOverlayOpen() {
  return featureOverlays().some(el => !el.hidden);
}

/* hook: Escape handler. Returns true when it closed something. */
function closeFeatureOverlay() {
  if (!mediaOverlayEl.hidden) closeMediaPreview();
  else if (!infoOverlayEl.hidden) closeInfo();
  else if (!checksumOverlayEl.hidden) closeChecksumResult();
  else if (!sharedClipboardOverlayEl.hidden) closeSharedClipboard();
  else if (!queueOverlayEl.hidden) closeQueuePanel();
  else return false;
  return true;
}

function anyOverlayOpen() {
  return featureOverlayOpen() || !aboutOverlayEl.hidden ||
    !smbManagerOverlayEl.hidden || !textEditorOverlayEl.hidden ||
    !imagePreviewOverlayEl.hidden || !pkgInfoOverlayEl.hidden ||
    !permissionOverlayEl.hidden || !extractOverlayEl.hidden;
}

function closeMenus() {
  toolsMenuEl.classList.remove("open");
  uploadMenuEl.classList.remove("open");
}

/* hook: applyStaticText(), after the language file has loaded. */
function featuresApplyStaticText() {
  langSelectEl.options[0].textContent = t("languageAuto");
  const saved = readSetting(LANG_KEY);
  langSelectEl.value = saved === "en" || saved === "zh" || saved === "ar" ? saved : "auto";
  sideParentBtn.title = t("parent");
  searchInputEl.placeholder = t("searchPlaceholder");
  // Icon-only buttons get their tooltip from their hidden label.
  for (const button of document.querySelectorAll("button.icon-only")) {
    const label = button.querySelector(".sr-only");
    if (label && label.textContent) {
      button.title = label.textContent;
      button.setAttribute("aria-label", label.textContent);
    }
  }
  renderViewMenu();
  renderQueueButton();
  renderSearchBanner();
  renderBreadcrumb();
}

/* ---------- Breadcrumbs, list motion and progress ---------- */

/* hook: renderAddressPath() */
function renderBreadcrumb() {
  if (!breadcrumbEl) return;
  const chain = pathHistoryChain(cwd);
  breadcrumbEl.innerHTML = "";
  chain.forEach((path, index) => {
    if (index) {
      const sep = document.createElementNS("http://www.w3.org/2000/svg", "svg");
      sep.setAttribute("class", "crumb-sep");
      sep.setAttribute("aria-hidden", "true");
      const use = document.createElementNS("http://www.w3.org/2000/svg", "use");
      use.setAttribute("href", "#i-chevron-right");
      sep.appendChild(use);
      breadcrumbEl.appendChild(sep);
    }
    const crumb = document.createElement("button");
    crumb.type = "button";
    crumb.className = "crumb" + (index === chain.length - 1 ? " current" : "");
    const label = index === 0 && path === "/" ? "/" :
      index === 0 ? displayPath(path).replace(/^[a-z]+:\/\//i, "") : pathName(path);
    const text = document.createElement("span");
    text.textContent = label;
    crumb.appendChild(text);
    crumb.title = displayPath(path);
    if (index === chain.length - 1) crumb.setAttribute("aria-current", "page");
    crumb.addEventListener("click", () => {
      if (path === cwd && !searchState) return;
      if (backgroundInteractionLocked()) return;
      load(path, undefined, false, true, "push");
    });
    breadcrumbEl.appendChild(crumb);
  });
  breadcrumbEl.scrollLeft = breadcrumbEl.scrollWidth;
}

/* hook: load(), after a folder's rows are rendered */
function animateListEnter() {
  if (quietReload) return;
  filesEl.classList.remove("enter");
  void filesEl.offsetWidth;
  filesEl.classList.add("enter");
  clearTimeout(animateListEnter.timer);
  animateListEnter.timer = setTimeout(() => filesEl.classList.remove("enter"), 700);
}

/* hook: renderTasks(). The overlay is rebuilt every poll, so start each new
   bar at the last width and let the CSS transition glide to the new one. */
function smoothBar(bar, taskId, pct) {
  const previous = progressMemory.has(taskId) ? progressMemory.get(taskId) : 0;
  progressMemory.set(taskId, pct);
  if (progressMemory.size > 20) progressMemory.delete(progressMemory.keys().next().value);
  bar.style.width = previous + "%";
  if (previous === pct) return;
  requestAnimationFrame(() => requestAnimationFrame(() => {
    bar.style.width = pct + "%";
  }));
}

/* ---------- File kinds ---------- */

const FILE_KINDS = [
  ["code", /\.(js|mjs|ts|css|html?|c|h|cpp|hpp|py|lua|sh|json|xml|ya?ml|ini|cfg|conf|toml|shn)$/i, "codeFile"],
  ["pdf", /\.pdf$/i, "pdfFile"],
  ["sheet", /\.(csv|xlsx?|ods|tsv)$/i, "sheetFile"],
  ["doc", /\.(docx?|odt|rtf|epub)$/i, "docFile"],
  ["disk", /\.(iso|img|vhdx?|exfat|ffpkg|ffpfs|dmg)$/i, "diskImage"],
  ["font", /\.(ttf|otf|woff2?)$/i, "fontFile"]
];

function fileKind(item) {
  if (item.type !== "-") return "";
  for (const [kind, pattern] of FILE_KINDS) {
    if (pattern.test(item.name)) return kind;
  }
  return "";
}

/* hook: itemTypeLabel() for kinds main.js does not know */
function fileKindLabel(item) {
  const kind = fileKind(item);
  const entry = FILE_KINDS.find(([name]) => name === kind);
  return entry ? t(entry[2]) : "";
}

/* ---------- Folder sizes in the Size column ---------- */

const AUTO_SIZE_LIMIT = 300;
const folderSizeCache = new Map();
let sizeGeneration = 0;

function autoSizeAllowed(path) {
  // Remote shares are slow to walk and "/" holds system folders: sizes there
  // are calculated on request with the button in the Size column.
  return !isRemotePath(path) && path !== "/";
}

function sizeText(item) {
  if (item.dirSize === undefined) return "";
  const text = formatBytes(item.dirSize, true);
  return item.dirSizePartial ? "≥ " + text : text;
}

/* hook: render(), builds the Size cell */
function sizeCell(item) {
  const td = document.createElement("td");
  td.className = "size-col";
  td.dataset.sizeFor = item.path;
  fillSizeCell(td, item);
  return td;
}

function fillSizeCell(td, item) {
  td.textContent = "";
  td.classList.remove("size-pending");
  if (item.type !== "d") {
    td.textContent = formatSize(item.size, item.type);
    td.title = td.textContent;
    return;
  }
  if (item.dirSize !== undefined) {
    td.textContent = sizeText(item);
    td.title = item.dirSizePartial ? t("sizePartial", { size: formatBytes(item.dirSize, true) }) :
      t("sizeCounts", { files: item.dirFiles || 0, dirs: item.dirDirs || 0 });
    if (item.dirSizePartial) td.appendChild(sizeButton(item, "↻"));
    return;
  }
  if (item.sizePending) {
    td.classList.add("size-pending");
    const dot = document.createElement("span");
    dot.className = "size-spinner";
    td.appendChild(dot);
    td.title = t("calculatingSize");
    return;
  }
  td.appendChild(sizeButton(item, t("calculate")));
  td.title = "";
}

function sizeButton(item, label) {
  const button = document.createElement("button");
  button.type = "button";
  button.className = "size-calc";
  button.textContent = label;
  button.title = t("folderSize");
  button.addEventListener("click", event => {
    event.preventDefault();
    event.stopPropagation();
    calculateFolderSize(item, false);
  });
  return button;
}

function updateSizeCell(item) {
  const td = filesEl.querySelector("td[data-size-for=\"" + cssEscape(item.path) + "\"]");
  if (td) fillSizeCell(td, item);
}

function applySizeResult(item, result) {
  item.dirSize = Number(result.bytes || 0);
  item.dirFiles = Number(result.files || 0);
  item.dirDirs = Number(result.dirs || 0);
  item.dirSizePartial = Boolean(result.partial);
  folderSizeCache.set(item.path, {
    bytes: item.dirSize, files: item.dirFiles, dirs: item.dirDirs, partial: item.dirSizePartial
  });
}

async function calculateFolderSize(item, quick) {
  if (busy || loadingPath || item.sizePending) return false;
  item.sizePending = true;
  updateSizeCell(item);
  try {
    const data = await apiForm("/api/size", { paths: item.path, quick: quick ? "1" : "0" });
    const result = (data.items || [])[0];
    if (result && result.ok) applySizeResult(item, result);
    return true;
  } catch (err) {
    return false;
  } finally {
    item.sizePending = false;
    updateSizeCell(item);
  }
}

/* hook: load(), after a folder is listed */
async function startFolderSizes() {
  const generation = ++sizeGeneration;
  const listing = entries;
  for (const item of listing) {
    const cached = item.type === "d" && folderSizeCache.get(item.path);
    if (cached) applySizeResult(item, cached);
  }
  if (searchState || !autoSizeAllowed(cwd)) return;
  // load() calls this before it finishes; start once the listing has settled.
  while (loadingPath && generation === sizeGeneration) await delay(50);
  const folders = listing.filter(item => item.type === "d" && item.dirSize === undefined)
    .slice(0, AUTO_SIZE_LIMIT);
  for (const item of folders) {
    // Stop when the user opens another folder or a task takes over.
    if (generation !== sizeGeneration || entries !== listing || busy) return;
    if (!await calculateFolderSize(item, true)) return;
  }
  if (generation === sizeGeneration && sortKey === "size" && sortDir !== "none" && !busy) {
    entries.sort(compareEntries);
    render();
  }
}

/* Folder contents change after tasks and on Refresh. */
function forgetFolderSizes() {
  folderSizeCache.clear();
}

/* ---------- Media preview ---------- */

function isVideoFile(item) {
  return item.type === "-" && VIDEO_RE.test(item.name);
}

function isAudioFile(item) {
  return item.type === "-" && AUDIO_RE.test(item.name);
}

function isPlayableMedia(item) {
  return isVideoFile(item) || isAudioFile(item);
}

function openMediaPreview(item) {
  if (busy) return;
  setModalBackgroundLocked(true);
  mediaNameEl.textContent = displayName(item);
  mediaNameEl.title = displayPath(item.path);
  const player = document.createElement(isVideoFile(item) ? "video" : "audio");
  player.className = "media-player";
  player.controls = true;
  player.autoplay = true;
  player.preload = "metadata";
  player.addEventListener("error", () => {
    mediaStatusEl.textContent = t("mediaUnsupported");
  });
  player.src = "/fs?path=" + encodeURIComponent(item.path);
  mediaStageEl.innerHTML = "";
  mediaStageEl.appendChild(player);
  mediaStatusEl.textContent = "";
  mediaOverlayEl.hidden = false;
  mediaCloseBtn.focus();
}

function closeMediaPreview() {
  const player = mediaStageEl.firstChild;
  if (player && player.pause) {
    player.pause();
    player.removeAttribute("src");
    player.load();
  }
  mediaStageEl.innerHTML = "";
  mediaOverlayEl.hidden = true;
  setModalBackgroundLocked(false);
}

/* ---------- Icons, thumbnails and covers (grid view) ---------- */

/* hook: start of render() */
function beginIconPass() {
  thumbBudget = THUMB_LIMIT;
  pkgIconBudget = PKG_ICON_LIMIT;
}

function defaultIconSrc(item) {
  return item.type === "d" ? "/icon-folder.svg" :
    isPkgPackage(item) ? "/icon-pkg.svg" :
    isElfFile(item) ? "/icon-elf.svg" :
    isSupportedArchive(item) ? "/icon-archive.svg" :
    isPreviewableImage(item) ? "/icon-image.svg" :
    isVideoFile(item) ? "/icon-video.svg" :
    isAudioFile(item) ? "/icon-audio.svg" :
    fileKind(item) ? "/icon-" + fileKind(item) + ".svg" :
    isEditableText(item) ? "/icon-file.svg" : "/icon-generic.svg";
}

function thumbnailSrc(item) {
  if (viewMode !== "grid") return "";
  if (item.type === "d" && item.icon && thumbBudget > 0) {
    thumbBudget--;
    return "/fs?path=" + encodeURIComponent(item.path.replace(/\/+$/, "") + "/sce_sys/icon0.png");
  }
  if (isPreviewableImage(item) && Number(item.size || 0) <= THUMB_MAX_BYTES && thumbBudget > 0) {
    thumbBudget--;
    return "/fs?path=" + encodeURIComponent(item.path);
  }
  if (isPkgPackage(item) && !isVirtualStoragePath(item.path) && pkgIconBudget > 0) {
    pkgIconBudget--;
    return "/api/pkg-icon?path=" + encodeURIComponent(item.path) +
      "&mtime=" + encodeURIComponent(item.mtime || 0);
  }
  return "";
}

/* hook: render() */
function decorateIcon(img, item) {
  const fallback = defaultIconSrc(item);
  const thumb = thumbnailSrc(item);
  if (!thumb) {
    img.src = fallback;
    return;
  }
  img.classList.add("thumb");
  img.loading = "lazy";
  img.addEventListener("error", () => {
    img.classList.remove("thumb");
    if (img.getAttribute("src") !== fallback) img.src = fallback;
  });
  img.src = thumb;
}

function renderViewMenu() {
  listViewBtn.setAttribute("aria-pressed", String(viewMode !== "grid"));
  gridViewBtn.setAttribute("aria-pressed", String(viewMode === "grid"));
  twoPaneBtn.setAttribute("aria-pressed", String(twoPane));
  const label = t(twoPane ? "onePane" : "twoPanes");
  twoPaneBtn.title = label;
  twoPaneBtn.setAttribute("aria-label", label);
}

function applyViewMode() {
  contentEl.classList.toggle("grid-view", viewMode === "grid");
  renderViewMenu();
}

function setViewMode(mode) {
  if (mode !== viewMode) toggleViewMode();
}

function toggleViewMode() {
  closeMenus();
  if (backgroundInteractionLocked()) return;
  viewMode = viewMode === "grid" ? "list" : "grid";
  writeSetting(VIEW_KEY, viewMode);
  applyViewMode();
  // Folder covers come from the listing; plain re-render keeps search results.
  if (searchState) render();
  else load(cwd, false, false, false);
}

/* ---------- Search ---------- */

/* hook: load() and applyStaticText() */
function renderSearchBanner() {
  searchBannerEl.hidden = !searchState;
  if (!searchState) return;
  let text = t("searchResults", {
    query: searchState.query,
    path: displayPath(searchState.root),
    count: searchState.count
  });
  if (searchState.truncated) text += " " + t("searchTruncated");
  searchBannerTextEl.textContent = text;
  searchBannerTextEl.title = text;
}

/* hook: render() while showing search results */
function appendSearchLocation(nameBtn, nameText, item) {
  const stack = document.createElement("span");
  stack.className = "name-stack";
  const location = document.createElement("span");
  location.className = "name-location";
  location.textContent = displayPath(parentPath(item.path));
  nameBtn.removeChild(nameText);
  appendChildren(stack, nameText, location);
  nameBtn.appendChild(stack);
}

function focusSearch() {
  if (backgroundInteractionLocked()) return;
  searchInputEl.focus();
  searchInputEl.select();
}

async function actionSearch() {
  closeMenus();
  if (backgroundInteractionLocked()) return;
  const query = searchInputEl.value.trim();
  if (!query) {
    focusSearch();
    return;
  }
  searchInputEl.blur();
  const root = searchState ? searchState.root : cwd;
  loadingPath = root;
  showContentLoading(t("searching"));
  try {
    const data = await api("/api/search", { path: root, q: query }, { method: "GET" });
    if (nameFilter) {
      nameFilter = "";
      updateNameFilterButton();
    }
    entries = data.entries || [];
    for (const item of entries) item.displayName = decodeFsText(item.name);
    entries.sort(compareEntries);
    selected.clear();
    focusedPath = null;
    searchState = { root, query, truncated: Boolean(data.truncated), count: entries.length };
    render();
    resetScrollTop();
    renderSearchBanner();
    setStatus(t("searchFound", { count: entries.length }));
  } catch (err) {
    showActionFailed(t("search"), err.message);
  } finally {
    loadingPath = null;
    hideContentLoading();
  }
}

function closeSearch() {
  if (!searchState || backgroundInteractionLocked()) return;
  searchInputEl.value = "";
  load(searchState.root, false, true, true);
}

/* ---------- Task queue ---------- */

function queueFields() {
  return queueMode ? { queue: "1" } : {};
}

function heldTasks() {
  return lastTasks.filter(task => task.held)
    .sort((a, b) => Number(a.queue_seq) - Number(b.queue_seq));
}

/* hook: every task request; true when the server queued it instead. */
function queuedResult(data, label) {
  if (data && data.waiting) {
    // It starts by itself: after the task using the same files, or when a
    // task slot frees up.
    showToast(data.wait_reason === "conflict" ?
      t("taskWaitingConflict", { label, path: displayPath(data.busy_path || "") }) :
      t("taskWaiting", { label }), "info");
  }
  if (!data || !data.queued) return false;
  const message = t("addedToQueue", { label, count: heldTasks().length + 1 });
  setStatus(message);
  showToast(message, "info");
  pollTasks();
  return true;
}

function renderQueueButton() {
  const count = heldTasks().length;
  queueCountEl.textContent = String(count);
  queueCountEl.hidden = !count;
  queueBtn.classList.toggle("active", queueMode);
  queueBtn.title = queueMode ? t("queueModeOn") : t("queueTitle");
}

/* hook: renderTasks(), under the running task */
function appendQueueStatus(container) {
  const waiting = heldTasks().length;
  if (!waiting && !queueRunning) return;
  const row = document.createElement("div");
  row.className = "task-queue-status";
  const text = document.createElement("span");
  text.textContent = queueRunning ? t("queueWaiting", { count: waiting }) :
    t("queuePaused", { count: waiting });
  row.appendChild(text);
  if (queueRunning) {
    const stop = document.createElement("button");
    stop.type = "button";
    stop.className = "secondary";
    stop.textContent = t("queueStopAfter");
    bindPress(stop, () => queueCommand("stop"));
    row.appendChild(stop);
  }
  container.appendChild(row);
}

function describeTask(task) {
  const subject = taskSubject(task);
  // A single copy/move stores the full target path; show the folder it goes to.
  const single = (task.op === "copy" || task.op === "move") && Number(task.src_count) === 1;
  const target = task.dst ? pathName(single ? parentPath(task.dst) : task.dst) : "";
  return opLabel(task.op) + ": " + subject + (target && task.op !== "delete" ? " → " + target : "");
}

function renderQueuePanel() {
  const tasks = heldTasks();
  queueModeInputEl.checked = queueMode;
  queueListEl.innerHTML = "";
  if (!tasks.length) {
    const empty = document.createElement("div");
    empty.className = "smb-connections-empty";
    empty.textContent = t("queueEmpty");
    queueListEl.appendChild(empty);
  }
  tasks.forEach((task, index) => {
    const row = document.createElement("div");
    row.className = "queue-row";
    const label = document.createElement("span");
    label.className = "queue-label";
    label.textContent = (index + 1) + ". " + describeTask(task);
    label.title = displayPath(task.src) + (task.dst ? " → " + displayPath(task.dst) : "");
    row.appendChild(label);
    for (const [text, action, params, disabled] of [
      ["▲", "move", { id: task.id, dir: "up" }, index === 0],
      ["▼", "move", { id: task.id, dir: "down" }, index === tasks.length - 1],
      ["✕", "remove", { id: task.id }, false]
    ]) {
      const button = document.createElement("button");
      button.type = "button";
      button.className = "queue-row-button" + (action === "remove" ? " danger" : "");
      button.textContent = text;
      button.title = action === "remove" ? t("queueRemove") : t(params.dir === "up" ? "queueUp" : "queueDown");
      button.disabled = disabled;
      button.addEventListener("click", () => queueCommand(action, params));
      row.appendChild(button);
    }
    queueListEl.appendChild(row);
  });
  queueStartBtn.disabled = !tasks.length || queueRunning;
  queueClearBtn.disabled = !tasks.length;
}

function openQueuePanel() {
  closeMenus();
  if (backgroundInteractionLocked()) return;
  setModalBackgroundLocked(true);
  queueOverlayEl.hidden = false;
  renderQueuePanel();
  queueModeInputEl.focus();
  pollTasks();
}

function closeQueuePanel() {
  queueOverlayEl.hidden = true;
  setModalBackgroundLocked(false);
  queueBtn.focus();
}

async function queueCommand(action, params) {
  try {
    await api("/api/queue/" + action, params || {});
    await pollTasks();
    if (!queueOverlayEl.hidden) renderQueuePanel();
  } catch (err) {
    showActionFailed(t("queueTitle"), err.message);
  }
}

async function startQueue() {
  if (!heldTasks().length) return;
  taskRefreshPath = cwd;
  closeQueuePanel();
  askNotificationPermission();
  await queueCommand("start");
}

function setQueueMode(value) {
  queueMode = Boolean(value);
  writeSetting(QUEUE_MODE_KEY, queueMode ? "1" : "0");
  renderQueueButton();
  setStatus(t(queueMode ? "queueModeOn" : "queueModeOff"));
}

/* ---------- Transfers panel ---------- */

const DOCK_KEY = "ps5-web-file-mgr:dock-minimized";
const taskDockHeadEl = document.getElementById("taskDockHead");
const taskDockTitleEl = document.getElementById("taskDockTitle");
const taskDockSummaryEl = document.getElementById("taskDockSummary");
const taskDockBarEl = document.getElementById("taskDockBar");
let quietReload = false;

function setDockMinimized(value) {
  overlayEl.classList.toggle("minimized", value);
  taskDockHeadEl.setAttribute("aria-expanded", String(!value));
  writeSetting(DOCK_KEY, value ? "1" : "0");
}

/* hook: renderTasks(), with the running and waiting tasks */
function renderDockHeader(active) {
  const count = active.length + (pendingOverlayText ? 1 : 0);
  let done = 0;
  let total = 0;
  for (const task of active) {
    if (task.waiting || task.op === "delete" || !Number(task.total || 0)) continue;
    done += Math.min(Number(task.done || 0), Number(task.total || 0));
    total += Number(task.total || 0);
  }
  const pct = total ? Math.min(99, Math.floor(done * 100 / total)) : 0;
  const waiting = active.filter(task => task.waiting).length;
  taskDockTitleEl.textContent = t("transfersTitle", { count });
  taskDockSummaryEl.textContent = (total ? pct + "%" : "") +
    (waiting ? (total ? " · " : "") + t("waitingCount", { count: waiting }) : "");
  taskDockBarEl.style.width = pct + "%";
  taskDockHeadEl.title = t("transfersToggle");
}

/* hook: pollTasksOnce() after tasks finish. Reloads the folder on screen
   without moving the view, the selection or the scroll position. */
async function refreshAfterTask() {
  if (searchState || loadingPath) return;
  const keep = new Set(selected);
  const focus = focusedPath;
  const scroll = contentEl.scrollTop;
  quietReload = true;
  try {
    if (!await load(cwd, false, true)) await refreshSpaces();
  } finally {
    quietReload = false;
  }
  let restored = false;
  for (const item of entries) {
    if (keep.has(item.path)) {
      selected.add(item.path);
      restored = true;
    }
  }
  if (restored) render();
  if (focus) focusPath(focus);
  contentEl.scrollTop = scroll;
}

/* ---------- Completion notifications ---------- */

/* hook: every /api/tasks poll */
function observeTasks(data, tasks) {
  lastTasks = tasks;
  queueRunning = Boolean(data.queue_running);
  clipboardServerVersion = Number(data.clipboard_version || 0);
  renderClipboardBadge();
  renderQueueButton();
  if (!queueOverlayEl.hidden) renderQueuePanel();
  for (const task of tasks) {
    if (task.op === "pkg_install" || task.held) continue;
    if (!isTerminalTask(task)) {
      seenActiveTasks.set(task.id, true);
      continue;
    }
    if (seenActiveTasks.has(task.id)) {
      seenActiveTasks.delete(task.id);
      forgetFolderSizes();
      announceTask(task);
    }
  }
}

function announceTask(task) {
  const key = task.state === "done" ? "notifyDone" :
    task.state === "failed" ? "notifyFailed" : "notifyCanceled";
  const text = t(key, { label: opLabel(task.op), name: taskSubject(task) });
  const onClick = task.op === "checksum" && task.state === "done" && task.has_result ?
    () => showChecksumResult(task) : null;
  showToast(text + (onClick ? " — " + t("viewResult") : ""), task.state, onClick);
  if (document.hidden || Number(task.total_elapsed || 0) >= LONG_TASK_SECONDS) {
    chime(task.state === "done");
    if (navigator.vibrate) navigator.vibrate(task.state === "done" ? [120, 80, 120] : [400]);
    flashTitle(text);
    systemNotify(text);
  }
}

function showToast(text, kind, onClick) {
  const toast = document.createElement(onClick ? "button" : "div");
  toast.className = "toast toast-" + (kind || "info");
  toast.textContent = text;
  if (onClick) {
    toast.type = "button";
    toast.addEventListener("click", () => {
      toast.remove();
      onClick();
    });
  }
  toastAreaEl.appendChild(toast);
  while (toastAreaEl.children.length > 4) toastAreaEl.removeChild(toastAreaEl.firstChild);
  setTimeout(() => toast.remove(), TOAST_MS);
}

/* Short two-tone chime; WebAudio also works on plain-HTTP LAN pages. */
function chime(success) {
  try {
    if (!audioContext) {
      const Context = window.AudioContext || window.webkitAudioContext;
      if (!Context) return;
      audioContext = new Context();
    }
    const now = audioContext.currentTime;
    const tones = success ? [880, 1320] : [440, 330];
    tones.forEach((frequency, index) => {
      const oscillator = audioContext.createOscillator();
      const gain = audioContext.createGain();
      oscillator.frequency.value = frequency;
      gain.gain.setValueAtTime(0.0001, now + index * 0.18);
      gain.gain.exponentialRampToValueAtTime(0.2, now + index * 0.18 + 0.02);
      gain.gain.exponentialRampToValueAtTime(0.0001, now + index * 0.18 + 0.16);
      oscillator.connect(gain).connect(audioContext.destination);
      oscillator.start(now + index * 0.18);
      oscillator.stop(now + index * 0.18 + 0.17);
    });
  } catch (err) {
  }
}

function flashTitle(text) {
  if (!document.hidden) return;
  if (!baseTitle) baseTitle = document.title;
  document.title = "● " + text;
}

/* The Notification API needs HTTPS or localhost; on a LAN address the
   toast, chime, vibration and tab title carry the alert instead. */
function systemNotify(text) {
  if (!("Notification" in window) || !window.isSecureContext ||
      Notification.permission !== "granted") return;
  try {
    new Notification(t("appTitle"), { body: text, icon: "/icon0.png" });
  } catch (err) {
  }
}

function askNotificationPermission() {
  if (notificationAsked || isPlayStationBrowser() || !("Notification" in window) ||
      !window.isSecureContext || Notification.permission !== "default") return;
  notificationAsked = true;
  try {
    Notification.requestPermission();
  } catch (err) {
  }
}

/* ---------- Folder size ---------- */

function showInfo(title, rows) {
  infoTitleEl.textContent = title;
  infoContentEl.innerHTML = "";
  for (const [name, value, strong] of rows) {
    const row = document.createElement("div");
    row.className = "info-row" + (strong ? " info-total" : "");
    const key = document.createElement("span");
    key.className = "info-key";
    key.textContent = name;
    key.title = name;
    const text = document.createElement("span");
    text.className = "info-value";
    text.textContent = value;
    appendChildren(row, key, text);
    infoContentEl.appendChild(row);
  }
  setModalBackgroundLocked(true);
  infoOverlayEl.hidden = false;
  infoCloseBtn.focus();
}

function closeInfo() {
  infoOverlayEl.hidden = true;
  setModalBackgroundLocked(false);
}

function sizeSummary(bytes, files, dirs) {
  return formatBytes(bytes, true) + " · " + t("sizeCounts", { files, dirs });
}

async function actionFolderSize() {
  closeMenus();
  const items = selectedEntries();
  if (!items.length || backgroundInteractionLocked()) return;
  setBusy(true);
  showContentLoading(t("calculatingSize"));
  try {
    const data = await apiForm("/api/size", { paths: items.map(item => item.path).join("\n") });
    const rows = [];
    for (const result of data.items || []) {
      const entry = entries.find(item => item.path === result.path);
      if (entry && entry.type === "d" && result.ok) applySizeResult(entry, result);
      rows.push([entry ? displayName(entry) : pathName(result.path),
        result.ok ? sizeSummary(result.bytes, result.files, result.dirs) : t("failed")]);
    }
    if (rows.length > 1) rows.push([t("sizeTotal"), sizeSummary(data.bytes, data.files, data.dirs), true]);
    render();
    showInfo(t("folderSize"), rows);
  } catch (err) {
    showActionFailed(t("folderSize"), err.message);
  } finally {
    hideContentLoading();
    setBusy(false);
  }
}

/* ---------- Checksums ---------- */

async function actionChecksum(algo) {
  closeMenus();
  const items = selectedEntries();
  if (!items.length || backgroundInteractionLocked()) return;
  const label = t("checksum");
  try {
    setBusy(true);
    taskRefreshPath = cwd;
    const data = await apiForm("/api/checksum", Object.assign({
      paths: items.map(item => item.path).join("\n"),
      algo
    }, queueFields()));
    if (queuedResult(data, label)) {
      setBusy(false);
      clearSelection();
      return;
    }
    askNotificationPermission();
    trackTask(data.task_id, "checksum", false);
    clearSelection(false);
    setStatus(t("taskCreated", { label }));
    await pollTasks();
  } catch (err) {
    setBusy(false);
    showActionFailed(label, err.message);
  }
}

/* hook: handleTerminalTask() for a finished checksum task */
async function showChecksumResult(task) {
  try {
    const response = await request("/api/task-result", { id: task.id }, { method: "GET" });
    const text = await response.text();
    const firstHash = (/^([0-9a-f]+)\s/m.exec(text) || [])[1] || "";
    const algo = firstHash.length === 32 ? "md5" : "sha256";
    const source = String(task.src || "").replace(/ \.\.\.$/, "");
    const lines = text.split("\n").filter(line => /^[0-9a-f]+\s/.test(line));
    checksumState = {
      text,
      algo,
      dir: parentPath(source),
      name: lines.length === 1 && Number(task.src_count || 1) === 1 ?
        pathName(source) + "." + algo : "checksums." + algo
    };
    checksumTitleEl.textContent = t("checksumTitle", { algo: algo === "md5" ? "MD5" : "SHA-256", count: lines.length });
    checksumTextEl.value = text;
    checksumCompareInputEl.value = "";
    checksumCompareResultEl.textContent = "";
    checksumCompareResultEl.className = "text-editor-status";
    setModalBackgroundLocked(true);
    checksumOverlayEl.hidden = false;
    document.getElementById("checksumCloseBtn").focus();
  } catch (err) {
    showActionFailed(t("checksum"), err.message);
  }
}

function closeChecksumResult() {
  checksumOverlayEl.hidden = true;
  checksumState = null;
  checksumTextEl.value = "";
  setModalBackgroundLocked(false);
}

function compareChecksum() {
  const wanted = checksumCompareInputEl.value.trim().toLowerCase().split(/\s+/)[0] || "";
  checksumCompareResultEl.className = "text-editor-status";
  if (!wanted || !checksumState) {
    checksumCompareResultEl.textContent = "";
    return;
  }
  const line = checksumState.text.split("\n").find(entry => entry.toLowerCase().indexOf(wanted + "  ") === 0);
  if (line) {
    checksumCompareResultEl.textContent = t("checksumMatch", { name: line.slice(wanted.length + 2) });
    checksumCompareResultEl.classList.add("checksum-match");
  } else {
    checksumCompareResultEl.textContent = t("checksumNoMatch");
    checksumCompareResultEl.classList.add("checksum-mismatch");
  }
}

async function saveChecksumFile() {
  if (!checksumState) return;
  const name = (prompt(t("checksumSavePrompt", { path: displayPath(checksumState.dir) }), checksumState.name) || "").trim();
  if (!name) return;
  const state = checksumState;
  try {
    const created = await api("/api/text/create", { path: state.dir, name });
    await api("/api/text/save", { path: pathJoin(state.dir, name), version: created.version }, {
      body: state.text,
      headers: { "Content-Type": "text/plain; charset=utf-8" }
    });
    setStatus(t("checksumSaved", { name }));
    showToast(t("checksumSaved", { name }), "done");
    closeChecksumResult();
    if (state.dir === cwd && !searchState) await load(cwd, false, true);
  } catch (err) {
    showActionFailed(t("saveAsFile"), err.message);
  }
}

async function copyText(text) {
  try {
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(text);
      return true;
    }
  } catch (err) {
  }
  const area = document.createElement("textarea");
  area.value = text;
  area.setAttribute("readonly", "");
  area.style.position = "fixed";
  area.style.opacity = "0";
  document.body.appendChild(area);
  area.select();
  let ok = false;
  try {
    ok = document.execCommand("copy");
  } catch (err) {
  }
  document.body.removeChild(area);
  return ok;
}

async function copyWithFeedback(text) {
  const ok = await copyText(text);
  showToast(t(ok ? "copiedToDevice" : "copyFailed"), ok ? "done" : "failed");
}

/* ---------- Compress ---------- */

async function actionCompress(format) {
  closeMenus();
  const items = selectedEntries();
  if (!items.length || backgroundInteractionLocked()) return;
  const folder = pathName(cwd);
  const base = items.length === 1 ? displayName(items[0]) :
    folder && folder !== "/" ? folder : "archive";
  const name = (prompt(t("compressPrompt", { path: displayPath(cwd) }), base + "." + format) || "").trim();
  if (!name) return;
  if (/[\/]/.test(name)) {
    alert(t("err_invalid_path"));
    return;
  }
  if (!searchState && entries.some(item => displayName(item) === name)) {
    alert(t("err_destination_exists"));
    return;
  }
  const label = t("compress");
  try {
    setBusy(true);
    taskRefreshPath = cwd;
    const data = await apiForm("/api/compress", Object.assign({
      paths: items.map(item => item.path).join("\n"),
      dst: cwd,
      name,
      format
    }, queueFields()));
    if (queuedResult(data, label)) {
      setBusy(false);
      clearSelection();
      return;
    }
    askNotificationPermission();
    trackTask(data.task_id, "compress", false);
    clearSelection(false);
    setStatus(t("taskCreated", { label }));
    await pollTasks();
  } catch (err) {
    setBusy(false);
    showActionFailed(label, err.message);
  }
}

/* ---------- Shared clipboard ---------- */

function renderClipboardBadge() {
  const unseen = clipboardServerVersion > clipboardVersionSeen && sharedClipboardOverlayEl.hidden;
  sharedClipboardBtn.classList.toggle("has-update", unseen);
  sharedClipboardBtn.title = unseen ? t("sharedClipboardNew") : t("sharedClipboard");
}

function clipboardLooksLikePath(text) {
  const value = text.trim();
  return value.indexOf("\n") < 0 && (/^\/[^\0]*$/.test(value) || isRemotePath(value));
}

function renderClipboardOpenButton() {
  sharedClipboardOpenBtn.hidden = !clipboardLooksLikePath(sharedClipboardTextEl.value);
}

function setClipboardSeen(version) {
  clipboardVersionSeen = version;
  writeSetting(CLIPBOARD_SEEN_KEY, String(version));
  renderClipboardBadge();
}

async function loadSharedClipboard(force) {
  try {
    const data = await api("/api/clipboard", null, { method: "GET" });
    const version = Number(data.version || 0);
    if (force || !clipboardDirty) {
      // The server sends non-ASCII text byte by byte, like file names.
      sharedClipboardTextEl.value = decodeFsText(data.text || "");
      clipboardDirty = false;
      clipboardLoadedVersion = version;
      sharedClipboardReloadBtn.hidden = true;
      sharedClipboardStatusEl.textContent = data.updated_at ?
        t("sharedClipboardUpdated", { time: formatTime(data.updated_at) }) : t("sharedClipboardEmpty");
    } else if (version !== clipboardLoadedVersion) {
      sharedClipboardReloadBtn.hidden = false;
      sharedClipboardStatusEl.textContent = t("sharedClipboardChanged");
    }
    setClipboardSeen(version);
    renderClipboardOpenButton();
  } catch (err) {
    sharedClipboardStatusEl.textContent = err.message;
  }
}

function openSharedClipboard() {
  if (backgroundInteractionLocked()) return;
  setModalBackgroundLocked(true);
  sharedClipboardOverlayEl.hidden = false;
  clipboardDirty = false;
  sharedClipboardStatusEl.textContent = t("loadingText");
  loadSharedClipboard(true);
  clearInterval(clipboardPollTimer);
  clipboardPollTimer = setInterval(() => loadSharedClipboard(false), CLIPBOARD_POLL_MS);
  // Focusing the text area would pop up the PS5 on-screen keyboard at once.
  if (isPlayStationBrowser()) document.getElementById("sharedClipboardCloseBtn").focus();
  else sharedClipboardTextEl.focus();
}

function closeSharedClipboard() {
  clearInterval(clipboardPollTimer);
  clipboardPollTimer = 0;
  sharedClipboardOverlayEl.hidden = true;
  setModalBackgroundLocked(false);
  renderClipboardBadge();
}

async function saveSharedClipboard(text) {
  try {
    const data = await api("/api/clipboard", null, {
      method: "POST",
      body: text,
      headers: { "Content-Type": "text/plain; charset=utf-8" }
    });
    clipboardDirty = false;
    clipboardLoadedVersion = Number(data.version || 0);
    setClipboardSeen(clipboardLoadedVersion);
    sharedClipboardReloadBtn.hidden = true;
    sharedClipboardStatusEl.textContent = text ? t("sharedClipboardSent") : t("sharedClipboardEmpty");
  } catch (err) {
    sharedClipboardStatusEl.textContent = err.message;
  }
}

function openClipboardPath() {
  const path = browsePath(sharedClipboardTextEl.value.trim());
  if (!path) return;
  closeSharedClipboard();
  load(path, undefined, false, true, "push");
}

/* ---------- Two-pane mode ---------- */

function sideSortedEntries(list) {
  return list.slice().sort((a, b) => {
    if ((a.type === "d") !== (b.type === "d")) return a.type === "d" ? -1 : 1;
    return compareText(displayName(a), displayName(b));
  });
}

function applyTwoPane() {
  sidePaneEl.hidden = !twoPane;
  document.querySelector(".shell").classList.toggle("two-pane", twoPane);
  renderViewMenu();
  // Listings are refused while a task runs; the task's refresh loads it later.
  if (twoPane && !sideLoaded && !busy) loadSide(sideCwd);
  updateButtons();
}

function toggleTwoPane() {
  closeMenus();
  if (backgroundInteractionLocked()) return;
  twoPane = !twoPane;
  writeSetting(TWO_PANE_KEY, twoPane ? "1" : "0");
  applyTwoPane();
}

async function loadSide(path) {
  if (sideLoading) return false;
  sideLoading = true;
  sideListEl.classList.add("loading");
  try {
    const data = await api("/api/list", { path });
    sideCwd = data.path;
    writeSetting(SIDE_PATH_KEY, sideCwd);
    sideEntries = data.entries || [];
    for (const item of sideEntries) item.displayName = decodeFsText(item.name);
    sideLoaded = true;
    renderSide();
    return true;
  } catch (err) {
    if (!sideLoaded && path !== "/") {
      sideLoading = false;
      return loadSide("/");
    }
    setStatus(err.message);
    return false;
  } finally {
    sideLoading = false;
    sideListEl.classList.remove("loading");
    updateButtons();
  }
}

/* hook: after a task finished */
function refreshSidePane() {
  if (twoPane) loadSide(sideCwd);
}

function renderSide() {
  const path = displayPath(sideCwd);
  sidePathEl.title = path;
  renderEndOfPath(sidePathEl, path);
  sideListEl.innerHTML = "";
  const list = sideSortedEntries(sideEntries);
  if (!list.length) {
    const empty = document.createElement("div");
    empty.className = "side-empty";
    empty.textContent = t("empty");
    sideListEl.appendChild(empty);
  }
  for (const item of list) {
    const row = document.createElement("button");
    row.type = "button";
    row.className = "side-row" + (item.type === "d" ? "" : " side-file");
    row.title = displayPath(item.path);
    const icon = document.createElement("img");
    icon.className = "icon";
    icon.alt = "";
    icon.src = defaultIconSrc(item);
    const name = document.createElement("span");
    name.className = "side-name";
    name.textContent = displayName(item);
    const size = document.createElement("span");
    size.className = "side-size";
    size.textContent = formatSize(item.size, item.type);
    appendChildren(row, icon, name, size);
    if (item.type === "d") row.addEventListener("click", () => {
      if (!backgroundInteractionLocked()) loadSide(item.path);
    });
    else row.tabIndex = -1;
    sideListEl.appendChild(row);
  }
  sideListEl.scrollTop = 0;
  renderSideSpaces();
}

/* hook: refreshSpaces() */
function renderSideSpaces() {
  if (!sideSpaceSelectEl) return;
  sideSpaceSelectEl.innerHTML = "";
  let current = -1;
  for (const item of lastSpaces) {
    if (!item.path || item.available === false) continue;
    const option = document.createElement("option");
    option.value = item.path;
    const remote = isRemotePath(item.path);
    option.textContent = remote ? remoteProtocol(item.path) + " " + displayPath(item.path).split("/").pop() :
      item.label_key ? t(item.label_key, { name: item.label || "" }) : displayPath(item.path);
    if (sideCwd === item.path || sideCwd.indexOf(item.path.replace(/\/+$/, "") + "/") === 0) {
      if (current < 0 || item.path.length > sideSpaceSelectEl.options[current].value.length) {
        current = sideSpaceSelectEl.options.length;
      }
    }
    sideSpaceSelectEl.appendChild(option);
  }
  sideSpaceSelectEl.selectedIndex = current;
}

async function sideTransfer(op) {
  const items = selectedEntries().map(item => ({ path: item.path, name: item.name, type: item.type }));
  if (!items.length || backgroundInteractionLocked() || sideLoading) return;
  taskRefreshPath = cwd;
  askNotificationPermission();
  await startTransfer(op, items, sideCwd, sideEntries, false);
}

async function swapPanes() {
  if (backgroundInteractionLocked() || sideLoading) return;
  const left = cwd;
  const right = sideCwd;
  if (await load(right, true, false, true, "push")) await loadSide(left);
}

/* ---------- Keyboard shortcuts (desktop and phone browsers) ---------- */

function typingTarget(target) {
  if (!target) return false;
  const tag = target.tagName;
  return tag === "TEXTAREA" || tag === "SELECT" || target.isContentEditable ||
    (tag === "INPUT" && target.type !== "checkbox" && target.type !== "radio");
}

function visibleRows() {
  return Array.from(filesEl.rows);
}

function gridColumns(rows) {
  if (viewMode !== "grid" || rows.length < 2) return 1;
  const top = rows[0].offsetTop;
  let count = 0;
  while (count < rows.length && rows[count].offsetTop === top) count++;
  return Math.max(1, count);
}

function moveFocus(delta, extend) {
  const rows = visibleRows();
  if (!rows.length) return;
  let index = rows.findIndex(row => row.dataset.path === focusedPath);
  index = index < 0 ? (delta > 0 ? 0 : rows.length - 1) :
    Math.max(0, Math.min(rows.length - 1, index + delta));
  const row = rows[index];
  focusPath(row.dataset.path);
  if (extend) togglePath(row.dataset.path, true);
  if (row.scrollIntoView) row.scrollIntoView({ block: "nearest" });
}

function focusedRow() {
  return focusedPath ? filesEl.querySelector("tr[data-path=\"" + cssEscape(focusedPath) + "\"]") : null;
}

function selectionOrFocused() {
  if (!selected.size && focusedPath && entries.some(item => item.path === focusedPath)) {
    togglePath(focusedPath, true);
  }
  return selected.size > 0;
}

function selectAllVisible() {
  selected.clear();
  for (const item of visibleEntries()) selected.add(item.path);
  render();
}

function showShortcuts() {
  closeMenus();
  if (backgroundInteractionLocked()) return;
  showInfo(t("shortcuts"), [
    ["↑ ↓ ← →", t("keyMove")],
    ["Enter", t("keyOpen")],
    ["Space", t("keySelect")],
    ["Ctrl+A", t("keySelectAll")],
    ["Backspace / Alt+↑", t("parent")],
    ["Ctrl+C / Ctrl+X", t("copy") + " / " + t("move")],
    ["Ctrl+V", t("paste")],
    ["Delete", t("delete")],
    ["F2", t("rename")],
    ["Ctrl+F  /", t("search")],
    ["G", t("gridView") + " / " + t("listView")],
    ["Q", t("queueTitle")],
    ["Esc", t("keyEscape")]
  ]);
}

function handleShortcut(event) {
  if (event.defaultPrevented || typingTarget(event.target) || anyOverlayOpen() ||
      backgroundInteractionLocked()) return;
  const key = event.key;
  const mod = event.ctrlKey || event.metaKey;
  const rtl = document.documentElement.dir === "rtl";
  let handled = true;

  if (mod && !event.altKey) {
    const lower = String(key).toLowerCase();
    if (lower === "a") selectAllVisible();
    else if (lower === "c" && selectionOrFocused()) actionCopy();
    else if (lower === "x" && selectionOrFocused()) actionMove();
    else if (lower === "v") actionPaste();
    else if (lower === "f") focusSearch();
    else handled = false;
  } else if (event.altKey) {
    if (key === "ArrowUp") actionParentDirectory();
    else handled = false;
  } else if (key === "Delete") {
    if (selectionOrFocused()) actionDelete();
  } else if (key === "F2") {
    if (!selected.size && focusedPath) togglePath(focusedPath, true);
    actionRename();
  } else if (key === "/") {
    focusSearch();
  } else if (key === "?") {
    showShortcuts();
  } else if (key === "g" || key === "G") {
    toggleViewMode();
  } else if (key === "q" || key === "Q") {
    openQueuePanel();
  } else if (key === "Escape") {
    closeMenus();
    if (searchState) closeSearch();
    else if (selected.size) clearSelection();
    else handled = false;
  } else if (isPlayStationBrowser()) {
    // The controller drives the PS5 cursor with these keys; leave them alone.
    handled = false;
  } else if (key === "ArrowDown") {
    moveFocus(gridColumns(visibleRows()), event.shiftKey);
  } else if (key === "ArrowUp") {
    moveFocus(-gridColumns(visibleRows()), event.shiftKey);
  } else if (key === "ArrowRight" && viewMode === "grid") {
    moveFocus(rtl ? -1 : 1, event.shiftKey);
  } else if (key === "ArrowLeft" && viewMode === "grid") {
    moveFocus(rtl ? 1 : -1, event.shiftKey);
  } else if (key === "Home") {
    moveFocus(-visibleRows().length, false);
  } else if (key === "End") {
    moveFocus(visibleRows().length, false);
  } else if (key === "Enter") {
    const row = focusedRow();
    const action = row && row.querySelector(".row-action");
    if (action) action.click();
    else handled = false;
  } else if (key === " " || key === "Spacebar") {
    if (focusedPath) togglePath(focusedPath, !selected.has(focusedPath));
    else handled = false;
  } else if (key === "Backspace") {
    if (searchState) closeSearch();
    else actionParentDirectory();
  } else {
    handled = false;
  }
  if (handled) event.preventDefault();
}

/* ---------- Toolbar state ---------- */

/* hook: end of updateButtons() */
function featuresUpdateButtons(items, locked) {
  const shell = document.querySelector(".shell");
  shell.classList.toggle("has-selection", items.length > 0);
  selectionCountEl.textContent = t("selectedCount", { count: items.length });
  selectionClearBtn.disabled = locked;
  searchBtn.disabled = locked;
  searchInputEl.disabled = locked;
  queueBtn.disabled = locked;
  document.getElementById("toolsBtn").disabled = locked;
  for (const button of [listViewBtn, gridViewBtn, twoPaneBtn]) button.disabled = locked;
  for (const button of toolActionButtons) setActionAvailability(button, locked, items.length === 0);
  sharedClipboardBtn.disabled = locked;
  langSelectEl.disabled = locked;
  document.getElementById("searchCloseBtn").disabled = locked;
  if (searchState) {
    // Results come from many folders; these act on the folder being searched.
    setActionAvailability(pasteBtn, true, true);
    for (const button of [uploadBtn, uploadMenuBtn, uploadFolderBtn,
      newTextBtn, document.getElementById("mkdirBtn")]) button.disabled = true;
  }
  const sideBusy = locked || sideLoading;
  setActionAvailability(sideCopyBtn, sideBusy, items.length === 0);
  setActionAvailability(sideMoveBtn, sideBusy, items.length === 0);
  sideSwapBtn.disabled = sideBusy;
  sideParentBtn.disabled = sideBusy || parentPath(sideCwd) === sideCwd;
  sideSpaceSelectEl.disabled = sideBusy;
  for (const row of sideListEl.querySelectorAll(".side-row")) row.disabled = sideBusy;
}

/* ---------- Events ---------- */

function setupFeatureEvents() {
  sharedClipboardBtn.addEventListener("click", openSharedClipboard);
  document.getElementById("sharedClipboardCloseBtn").addEventListener("click", closeSharedClipboard);
  document.getElementById("sharedClipboardSaveBtn").addEventListener("click", () =>
    saveSharedClipboard(sharedClipboardTextEl.value));
  document.getElementById("sharedClipboardCopyBtn").addEventListener("click", () =>
    copyWithFeedback(sharedClipboardTextEl.value));
  document.getElementById("sharedClipboardClearBtn").addEventListener("click", () => {
    sharedClipboardTextEl.value = "";
    renderClipboardOpenButton();
    saveSharedClipboard("");
  });
  sharedClipboardReloadBtn.addEventListener("click", () => loadSharedClipboard(true));
  sharedClipboardOpenBtn.addEventListener("click", openClipboardPath);
  sharedClipboardTextEl.addEventListener("input", () => {
    clipboardDirty = true;
    renderClipboardOpenButton();
  });

  searchFormEl.addEventListener("submit", event => {
    event.preventDefault();
    actionSearch();
  });
  searchInputEl.addEventListener("keydown", event => {
    if (event.key === "Escape") {
      searchInputEl.value = "";
      searchInputEl.blur();
    }
  });
  selectionClearBtn.addEventListener("click", () => {
    if (!backgroundInteractionLocked()) clearSelection();
  });
  document.getElementById("searchCloseBtn").addEventListener("click", closeSearch);

  queueBtn.addEventListener("click", openQueuePanel);
  document.getElementById("queueCloseBtn").addEventListener("click", closeQueuePanel);
  queueStartBtn.addEventListener("click", startQueue);
  queueClearBtn.addEventListener("click", () => {
    if (confirm(t("queueClearConfirm"))) queueCommand("clear");
  });
  queueModeInputEl.addEventListener("change", () => setQueueMode(queueModeInputEl.checked));

  document.getElementById("toolsBtn").addEventListener("click", () => {
    if (backgroundInteractionLocked()) return;
    const open = !toolsMenuEl.classList.contains("open");
    closeMenus();
    toolsMenuEl.classList.toggle("open", open);
  });
  // main.js toggles the New menu; opening it closes the Tools menu.
  document.getElementById("uploadMenuBtn").addEventListener("click", () => {
    toolsMenuEl.classList.remove("open");
  });
  document.addEventListener("click", event => {
    if (!toolsMenuEl.contains(event.target)) toolsMenuEl.classList.remove("open");
    // A menu item was chosen: close after its own handler ran.
    if (event.target.closest && event.target.closest(".menu-panel button")) setTimeout(closeMenus, 0);
  });
  document.getElementById("sizeBtn").addEventListener("click", actionFolderSize);
  document.getElementById("md5Btn").addEventListener("click", () => actionChecksum("md5"));
  document.getElementById("sha256Btn").addEventListener("click", () => actionChecksum("sha256"));
  document.getElementById("zipBtn").addEventListener("click", () => actionCompress("zip"));
  document.getElementById("tarBtn").addEventListener("click", () => actionCompress("tar"));
  listViewBtn.addEventListener("click", () => setViewMode("list"));
  gridViewBtn.addEventListener("click", () => setViewMode("grid"));
  twoPaneBtn.addEventListener("click", toggleTwoPane);
  document.getElementById("shortcutsBtn").addEventListener("click", showShortcuts);

  sideParentBtn.addEventListener("click", () => {
    if (!backgroundInteractionLocked()) loadSide(parentPath(sideCwd));
  });
  sideSpaceSelectEl.addEventListener("change", () => {
    if (sideSpaceSelectEl.value && !backgroundInteractionLocked()) loadSide(sideSpaceSelectEl.value);
  });
  sideCopyBtn.addEventListener("click", () => sideTransfer("copy"));
  sideMoveBtn.addEventListener("click", () => sideTransfer("move"));
  sideSwapBtn.addEventListener("click", swapPanes);

  mediaCloseBtn.addEventListener("click", closeMediaPreview);
  infoCloseBtn.addEventListener("click", closeInfo);
  document.getElementById("checksumCloseBtn").addEventListener("click", closeChecksumResult);
  document.getElementById("checksumCopyBtn").addEventListener("click", () => {
    if (checksumState) copyWithFeedback(checksumState.text);
  });
  document.getElementById("checksumSaveBtn").addEventListener("click", saveChecksumFile);
  checksumCompareInputEl.addEventListener("input", compareChecksum);

  for (const [overlay, close] of [
    [mediaOverlayEl, closeMediaPreview],
    [infoOverlayEl, closeInfo],
    [checksumOverlayEl, closeChecksumResult],
    [sharedClipboardOverlayEl, closeSharedClipboard],
    [queueOverlayEl, closeQueuePanel]
  ]) {
    overlay.addEventListener("click", event => {
      if (event.target === overlay) close();
    });
  }

  langSelectEl.addEventListener("change", () => {
    writeSetting(LANG_KEY, langSelectEl.value === "auto" ? null : langSelectEl.value);
    window.location.reload();
  });

  document.addEventListener("keydown", handleShortcut);
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden && baseTitle) {
      document.title = baseTitle;
      baseTitle = "";
    }
  });
  window.addEventListener("resize", () => {
    if (twoPane && sideLoaded) renderEndOfPath(sidePathEl, displayPath(sideCwd));
  });
}

setupFeatureEvents();
applyViewMode();
setDockMinimized(readFlag(DOCK_KEY));
taskDockHeadEl.addEventListener("click", () => setDockMinimized(!overlayEl.classList.contains("minimized")));
init().then(applyTwoPane);
setInterval(pollTasks, 1000);
