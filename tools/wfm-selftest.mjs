#!/usr/bin/env node
/*
 * Part of PS5 Web File Manager v1.17 (Enhanced Edition), based on
 * PS5 Web File Manager by owendswang - https://github.com/owendswang/ps5-web-file-manager
 * Added in 2026 by Ahmed Alghazali. License: GPLv3 or later (see LICENSE).
 */
/* PS5 Web File Manager self-test.

   Runs every web API the payload offers against a live PS5 (or the Linux
   build) and checks the results byte for byte. All writes go to a new folder,
   <base>/wfm-selftest-<time>, which is deleted at the end.

   Usage:
     node tools/wfm-selftest.mjs <ps5-address[:port]> [--base /data] [--big-mb 64] [--keep]

   --base     Writable folder to test in. /data is internal storage; use a USB
              path such as /mnt/usb0 to test that filesystem too.
   --big-mb   Size of the large test file used to observe running tasks.
   --keep     Leave the test folder in place for inspection.

   Close other browser tabs of the file manager while it runs: they collect
   finished-task results and can make some checks inconclusive.
   Needs Node.js 18 or newer. */

import crypto from "node:crypto";
import zlib from "node:zlib";

const args = process.argv.slice(2);
if (!args.length || args.includes("--help")) {
  console.log("Usage: node tools/wfm-selftest.mjs <ps5-address[:port]> [--base /data] [--big-mb 64] [--keep]");
  process.exit(args.length ? 0 : 2);
}
const option = (name, fallback) => {
  const index = args.indexOf(name);
  return index >= 0 && args[index + 1] ? args[index + 1] : fallback;
};
const hostArg = args[0];
const ORIGIN = "http://" + (hostArg.includes(":") ? hostArg : hostArg + ":8888");
const BASE = option("--base", "/data").replace(/\/+$/, "") || "/";
const BIG_MB = Math.max(4, Number(option("--big-mb", "64")) || 64);
const KEEP = args.includes("--keep");
if (BASE === "/" || !BASE.startsWith("/")) {
  console.error("--base must be an absolute folder other than /");
  process.exit(2);
}
const ON_NTFS = /^\/mnt\/ntfs\d+p\d+(\/|$)/.test(BASE);
const ROOT = `${BASE}/wfm-selftest-${new Date().toISOString().replace(/[-:T]/g, "").slice(0, 14)}`;

/* ---------- Reporting ---------- */

const results = [];
let currentGroup = "";
const colour = (code, text) => process.stdout.isTTY ? `\x1b[${code}m${text}\x1b[0m` : text;

function group(name) {
  currentGroup = name;
  console.log("\n" + colour("1", name));
}

function record(status, name, detail) {
  results.push({ group: currentGroup, status, name, detail });
  const tag = { PASS: colour("32", "PASS"), FAIL: colour("31", "FAIL"), WARN: colour("33", "WARN"),
    SKIP: colour("90", "SKIP"), INFO: colour("36", "INFO") }[status];
  console.log(`  ${tag}  ${name}${detail ? colour("90", "  — " + detail) : ""}`);
}

class Inconclusive extends Error {}
class Skip extends Error {}

async function check(name, fn) {
  const started = Date.now();
  try {
    const detail = await fn();
    record("PASS", name, [detail, `${Date.now() - started} ms`].filter(Boolean).join(", "));
  } catch (err) {
    if (err instanceof Inconclusive) record("WARN", name, err.message);
    else if (err instanceof Skip) record("SKIP", name, err.message);
    else record("FAIL", name, err.message);
  }
}

function assert(condition, message) {
  if (!condition) throw new Error(message);
}

function equalBytes(a, b, what) {
  assert(a.length === b.length, `${what}: ${a.length} bytes, expected ${b.length}`);
  assert(Buffer.compare(a, b) === 0, `${what}: content differs`);
}

/* ---------- HTTP ---------- */

const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

async function call(path, { query, form, body, method = "POST", headers = {}, timeout = 120000 } = {}) {
  const qs = query ? "?" + new URLSearchParams(query).toString() : "";
  const init = { method, headers: { ...headers }, signal: AbortSignal.timeout(timeout) };
  if (form) {
    init.body = new URLSearchParams(form).toString();
    init.headers["Content-Type"] = "application/x-www-form-urlencoded";
  } else if (body !== undefined) {
    init.body = body;
  }
  const response = await fetch(ORIGIN + path + qs, init);
  const buf = Buffer.from(await response.arrayBuffer());
  let json = null;
  if ((response.headers.get("content-type") || "").includes("json")) {
    try { json = JSON.parse(buf.toString("utf8")); } catch (err) { json = null; }
  }
  return { status: response.status, headers: response.headers, buf, json };
}

async function api(path, options) {
  const r = await call(path, options);
  if (r.status >= 300 || !r.json || r.json.ok === false) {
    const code = r.json ? r.json.error_code + ": " + r.json.error : r.buf.toString("utf8").slice(0, 120);
    throw new Error(`${path} → HTTP ${r.status} ${code}`);
  }
  return r.json;
}

async function apiError(path, options, expectedCode) {
  const r = await call(path, options);
  assert(r.status >= 400 || (r.json && r.json.ok === false),
    `${path} succeeded but should have failed${expectedCode ? " with " + expectedCode : ""}`);
  if (expectedCode) {
    const codes = Array.isArray(expectedCode) ? expectedCode : [expectedCode];
    assert(r.json && codes.includes(r.json.error_code),
      `${path} failed with ${r.json ? r.json.error_code : "HTTP " + r.status}, expected ${codes.join(" or ")}`);
  }
  return r;
}

const join = (dir, name) => dir.replace(/\/+$/, "") + "/" + name;

/* The server sends each byte >= 0x80 of names and text as its own \u00XX
   character so legacy, non-UTF-8 USB names survive; the web page turns
   them back into bytes and decodes UTF-8. Do the same here. */
function fsText(text) {
  if (typeof text !== "string" || !/[\u0080-\u00ff]/.test(text) || /[^\u0000-\u00ff]/.test(text)) return text;
  const bytes = Buffer.from(text, "latin1");
  const decoded = bytes.toString("utf8");
  return decoded.includes("\ufffd") ? text : decoded;
}

const decodeEntry = entry => ({ ...entry, name: fsText(entry.name), path: fsText(entry.path) });
const basename = path => path.replace(/\/+$/, "").split("/").pop();

async function list(path, extra) {
  return (await api("/api/list", { query: { path, ...(extra || {}) } })).entries.map(decodeEntry);
}

async function existsIn(dir, name) {
  return (await list(dir)).some(entry => entry.name === name);
}

async function search(path, q, limit) {
  const data = await api("/api/search", { query: { path, q, ...(limit ? { limit } : {}) } });
  data.entries = data.entries.map(decodeEntry);
  return data;
}

async function readFile(path) {
  const r = await call("/fs", { method: "GET", query: { path } });
  assert(r.status === 200, `/fs ${path} → HTTP ${r.status}`);
  return r.buf;
}

/* ---------- Tasks ---------- */

async function tasks() {
  return api("/api/tasks");
}

/* Polls until the task ends. Returns the final task, or null when another
   client collected its result first. Records the states it passed through. */
async function waitTask(id, { timeout = 300000, onPoll } = {}) {
  const deadline = Date.now() + timeout;
  let seen = false;
  const states = [];
  while (Date.now() < deadline) {
    const data = await tasks();
    if (onPoll) onPoll(data);
    const task = (data.tasks || []).find(entry => entry.id === id);
    if (task) {
      seen = true;
      const state = task.waiting ? "waiting" : task.held ? "held" : task.state;
      if (states[states.length - 1] !== state) states.push(state);
      if (["done", "failed", "canceled"].includes(task.state)) {
        task.history = states;
        return task;
      }
    } else if (seen || Date.now() > deadline - timeout + 3000) {
      return null;
    }
    await sleep(120);
  }
  throw new Error(`task ${id} did not finish in ${timeout / 1000}s`);
}

async function runTask(path, form, expectState = "done") {
  const created = await api(path, { form });
  const task = await waitTask(created.task_id);
  if (!task) throw new Inconclusive(`task ${created.task_id} result was collected by another client`);
  assert(task.state === expectState,
    `task ended ${task.state}${task.error ? " (" + (task.error_code || "") + " " + task.error + ")" : ""}`);
  return { created, task };
}

/* ---------- Uploads ---------- */

async function upload(dir, files, overwrite = false) {
  const rels = files.map(file => file.rel);
  const prep = await api("/api/upload/prepare", { form: {
    path: dir, src: rels[0], total: String(files.reduce((sum, file) => sum + file.data.length, 0)),
    count: String(files.length), rels: rels.join("\n"),
    sizes: files.map(file => String(file.data.length)).join("\n"), overwrite: overwrite ? "1" : "0"
  } });
  for (const file of files) {
    const r = await call("/api/upload-file", {
      body: file.data,
      headers: {
        "Content-Type": "application/octet-stream",
        "X-WFM-Task-ID": String(prep.task_id),
        "X-WFM-Path": encodeURIComponent(dir),
        "X-WFM-Rel": encodeURIComponent(file.rel),
        "X-WFM-Size": String(file.data.length),
        "X-WFM-Overwrite": overwrite ? "1" : "0"
      },
      timeout: 600000
    });
    if (r.status >= 300) {
      await call("/api/cancel", { query: { id: prep.task_id } }).catch(() => {});
      await call("/api/upload/finish", { query: { task_id: prep.task_id } }).catch(() => {});
      throw new Error(`upload ${file.rel} → HTTP ${r.status} ${r.json ? r.json.error_code : ""}`);
    }
  }
  await api("/api/upload/finish", { query: { task_id: prep.task_id } });
  return prep.task_id;
}

/* ---------- Archives ---------- */

const CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[i] = c >>> 0;
  }
  return table;
})();

function crc32(buf) {
  let crc = 0xffffffff;
  for (const byte of buf) crc = CRC_TABLE[(crc ^ byte) & 0xff] ^ (crc >>> 8);
  return (crc ^ 0xffffffff) >>> 0;
}

function readU64(buf, offset) {
  return Number(buf.readBigUInt64LE(offset));
}

/* Reads every entry of a ZIP (stored or deflated, with ZIP64). */
function parseZip(buf) {
  let eocd = -1;
  for (let i = buf.length - 22; i >= Math.max(0, buf.length - 70000); i--) {
    if (buf.readUInt32LE(i) === 0x06054b50) { eocd = i; break; }
  }
  assert(eocd >= 0, "ZIP end record not found");
  let count = buf.readUInt16LE(eocd + 10);
  let cdSize = buf.readUInt32LE(eocd + 12);
  let cdOffset = buf.readUInt32LE(eocd + 16);
  if (count === 0xffff || cdOffset === 0xffffffff || cdSize === 0xffffffff) {
    const locator = eocd - 20;
    assert(buf.readUInt32LE(locator) === 0x07064b50, "ZIP64 locator missing");
    const record = readU64(buf, locator + 8);
    assert(buf.readUInt32LE(record) === 0x06064b50, "ZIP64 end record missing");
    count = readU64(buf, record + 32);
    cdSize = readU64(buf, record + 40);
    cdOffset = readU64(buf, record + 48);
  }
  const entries = new Map();
  let p = cdOffset;
  for (let n = 0; n < count; n++) {
    assert(buf.readUInt32LE(p) === 0x02014b50, `bad central record ${n}`);
    const method = buf.readUInt16LE(p + 10);
    const crc = buf.readUInt32LE(p + 16);
    let csize = buf.readUInt32LE(p + 20);
    let usize = buf.readUInt32LE(p + 24);
    const nameLen = buf.readUInt16LE(p + 28);
    const extraLen = buf.readUInt16LE(p + 30);
    const commentLen = buf.readUInt16LE(p + 32);
    let local = buf.readUInt32LE(p + 42);
    const name = buf.slice(p + 46, p + 46 + nameLen).toString("utf8");
    let e = p + 46 + nameLen;
    const extraEnd = e + extraLen;
    while (e + 4 <= extraEnd) {
      const id = buf.readUInt16LE(e);
      const size = buf.readUInt16LE(e + 2);
      if (id === 1) {
        let q = e + 4;
        if (usize === 0xffffffff) { usize = readU64(buf, q); q += 8; }
        if (csize === 0xffffffff) { csize = readU64(buf, q); q += 8; }
        if (local === 0xffffffff) { local = readU64(buf, q); q += 8; }
      }
      e += 4 + size;
    }
    assert(buf.readUInt32LE(local) === 0x04034b50, `bad local header for ${name}`);
    const dataStart = local + 30 + buf.readUInt16LE(local + 26) + buf.readUInt16LE(local + 28);
    const raw = buf.slice(dataStart, dataStart + csize);
    const data = method === 0 ? raw : method === 8 ? zlib.inflateRawSync(raw) : null;
    assert(data, `${name}: unsupported method ${method}`);
    assert(data.length === usize, `${name}: size ${data.length}, header says ${usize}`);
    assert(crc32(data) === crc, `${name}: CRC mismatch`);
    entries.set(name, data);
    p = extraEnd + commentLen;
  }
  return entries;
}

/* Reads a ustar/PAX archive. Directories map to null. */
function parseTar(buf) {
  const entries = new Map();
  let p = 0;
  let pax = {};
  while (p + 512 <= buf.length) {
    const header = buf.slice(p, p + 512);
    if (header.every(byte => byte === 0)) break;
    const field = (start, len) => header.slice(start, start + len).toString("utf8").replace(/\0.*$/s, "");
    let sum = 0;
    for (let i = 0; i < 512; i++) sum += i >= 148 && i < 156 ? 32 : header[i];
    assert(sum === parseInt(field(148, 8).trim(), 8), `tar checksum mismatch at ${p}`);
    const type = String.fromCharCode(header[156] || 48);
    let size = parseInt(field(124, 12).trim() || "0", 8);
    const prefix = field(345, 155);
    let name = (prefix ? prefix + "/" : "") + field(0, 100);
    if (pax.size !== undefined) size = Number(pax.size);
    if (pax.path) name = pax.path;
    const dataStart = p + 512;
    const data = buf.slice(dataStart, dataStart + size);
    p = dataStart + Math.ceil(size / 512) * 512;
    if (type === "x") {
      pax = {};
      const text = data.toString("utf8");
      let q = 0;
      while (q < text.length) {
        const space = text.indexOf(" ", q);
        const length = parseInt(text.slice(q, space), 10);
        const record = text.slice(space + 1, q + length - 1);
        const eq = record.indexOf("=");
        pax[record.slice(0, eq)] = record.slice(eq + 1);
        q += length;
      }
      continue;
    }
    pax = {};
    if (type === "5") entries.set(name.replace(/\/$/, ""), null);
    else entries.set(name, data);
  }
  return entries;
}

/* ---------- Test data ---------- */

function bytes(seed, length) {
  const out = Buffer.alloc(length);
  let state = crypto.createHash("sha256").update(String(seed)).digest();
  for (let offset = 0; offset < length; offset += state.length) {
    state.copy(out, offset, 0, Math.min(state.length, length - offset));
    state = crypto.createHash("sha256").update(state).digest();
  }
  return out;
}

const UNICODE_NAME = "ملف 测试 ü — copy.txt";
const FILES = [
  { rel: "files/small.txt", data: Buffer.from("Hello PS5\nLine two\n", "utf8") },
  { rel: "files/data.bin", data: bytes("data", 1024 * 1024 + 17) },
  { rel: "files/empty.dat", data: Buffer.alloc(0) },
  { rel: `files/${UNICODE_NAME}`, data: Buffer.from("unicode ✓ name", "utf8") },
  { rel: "files/sub/deep/nested.bin", data: bytes("nested", 70000) },
  { rel: "files/sub/notes.md", data: Buffer.from("# notes\n", "utf8") },
  { rel: "game/sce_sys/icon0.png", data: bytes("icon", 4096) },
  { rel: "game/eboot.bin", data: bytes("eboot", 300000) }
];
const fileData = rel => FILES.find(file => file.rel === rel).data;
const sha256 = buf => crypto.createHash("sha256").update(buf).digest("hex");
const md5 = buf => crypto.createHash("md5").update(buf).digest("hex");

/* Recursively lists a folder: relative path → size (folders: -1). */
async function tree(path, prefix = "") {
  const out = new Map();
  for (const entry of await list(path)) {
    const rel = prefix + entry.name;
    if (entry.type === "d") {
      out.set(rel, -1);
      for (const [k, v] of await tree(entry.path, rel + "/")) out.set(k, v);
    } else {
      out.set(rel, Number(entry.size));
    }
  }
  return out;
}

function sameTree(a, b, what) {
  const keys = [...new Set([...a.keys(), ...b.keys()])].sort();
  for (const key of keys) {
    assert(a.get(key) === b.get(key), `${what}: ${key} is ${a.get(key)} vs ${b.get(key)}`);
  }
  return keys.length;
}

/* ---------- Tests ---------- */

const P = rel => join(ROOT, rel);

async function main() {
  console.log(colour("1", "PS5 Web File Manager self-test"));
  console.log(`Server: ${ORIGIN}\nTest folder: ${ROOT}\nLarge file: ${BIG_MB} MiB${KEEP ? "\nKeeping the test folder afterwards" : ""}`);

  group("1. Server and web page");
  let page = "";
  await check("index.html is served", async () => {
    const r = await call("/", { method: "GET" });
    assert(r.status === 200, `HTTP ${r.status}`);
    page = r.buf.toString("utf8");
    assert(page.includes("<main class=\"shell\">"), "not the file manager page");
  });
  await check("page is this version (features.js, main.css)", async () => {
    assert(page.includes("/features.js") && page.includes("/main.css"),
      "the payload serves an older web UI; rebuild and send the new ELF");
  });
  for (const asset of ["/main.css", "/main.js", "/features.js", "/lang-en.js", "/lang-zh.js", "/lang-ar.js",
    "/icon0.png", "/icon-folder.svg", "/icon-archive.svg", "/icon-pkg.svg", "/icon-code.svg", "/icon-back.svg"]) {
    await check(`asset ${asset}`, async () => {
      const r = await call(asset, { method: "GET" });
      assert(r.status === 200 && r.buf.length > 0, `HTTP ${r.status}`);
      const type = r.headers.get("content-type") || "";
      if (asset.endsWith(".svg")) assert(type.includes("svg"), `content-type ${type}`);
      if (asset.endsWith(".js")) assert(type.includes("javascript"), `content-type ${type}`);
      return `${r.buf.length} bytes`;
    });
  }
  await check("all SVG icons are valid XML", async () => {
    const icons = [...page.matchAll(/\/(icon-[a-z0-9-]+\.svg)/g)].map(m => m[1])
      .concat(["icon-generic.svg", "icon-file.svg", "icon-image.svg", "icon-video.svg", "icon-audio.svg",
        "icon-elf.svg", "icon-pdf.svg", "icon-sheet.svg", "icon-doc.svg", "icon-disk.svg", "icon-font.svg",
        "icon-copy.svg", "icon-move.svg", "icon-rename.svg", "icon-delete.svg", "icon-download.svg", "icon-favorite.svg"]);
    for (const icon of new Set(icons)) {
      const r = await call("/" + icon, { method: "GET" });
      assert(r.status === 200, `${icon}: HTTP ${r.status}`);
      const text = r.buf.toString("utf8");
      const attrs = [...text.matchAll(/<[a-zA-Z]+((?:\s+[a-z-]+="[^"]*")*)\s*\/?>/g)];
      for (const [, list] of attrs) {
        const names = [...list.matchAll(/\s([a-z-]+)=/g)].map(m => m[1]);
        assert(new Set(names).size === names.length, `${icon}: duplicate attribute`);
      }
    }
    return `${new Set(icons).size} icons`;
  });
  await check("/api/space lists storage", async () => {
    const data = await api("/api/space");
    assert(Array.isArray(data.spaces) && data.spaces.length, "no storage entries");
    return data.spaces.map(space => space.path).join(", ");
  });
  await check("/api/tasks reports queue and clipboard state", async () => {
    const data = await tasks();
    assert(Array.isArray(data.tasks), "tasks missing");
    assert("queue_running" in data && "clipboard_version" in data, "queue_running / clipboard_version missing (old payload?)");
    const busy = data.tasks.filter(task => ["queued", "running"].includes(task.state) && !task.held);
    if (busy.length) throw new Inconclusive(`${busy.length} task(s) already running; timing checks may be affected`);
  });
  await check("base folder is listable", async () => {
    const entries = await list(BASE);
    return `${entries.length} entries in ${BASE}`;
  });

  group("2. Folders, uploads and reading files");
  await check("create the test folder", async () => {
    await api("/api/mkdir", { query: { path: BASE, name: basename(ROOT) } });
    assert(await existsIn(BASE, basename(ROOT)), "folder not listed");
  });
  await check("creating it again fails", async () => {
    await apiError("/api/mkdir", { query: { path: BASE, name: basename(ROOT) } });
  });
  await check("upload files, nested folders, empty and Unicode names", async () => {
    await upload(ROOT, FILES);
    const t = await tree(P("files"));
    for (const file of FILES.filter(file => file.rel.startsWith("files/"))) {
      const rel = file.rel.slice("files/".length);
      assert(t.get(rel) === file.data.length, `${rel}: listed size ${t.get(rel)}, expected ${file.data.length}`);
    }
    return `${FILES.length} files`;
  });
  await check("downloaded bytes equal uploaded bytes (/fs)", async () => {
    for (const file of FILES) equalBytes(await readFile(P(file.rel)), file.data, file.rel);
  });
  await check("byte ranges (/fs Range)", async () => {
    const data = fileData("files/data.bin");
    let r = await call("/fs", { method: "GET", query: { path: P("files/data.bin") }, headers: { Range: "bytes=1000-1999" } });
    assert(r.status === 206, `HTTP ${r.status} for bytes=1000-1999`);
    equalBytes(r.buf, data.slice(1000, 2000), "range 1000-1999");
    assert((r.headers.get("content-range") || "").startsWith("bytes 1000-1999/"), "Content-Range header");
    r = await call("/fs", { method: "GET", query: { path: P("files/data.bin") }, headers: { Range: "bytes=-17" } });
    equalBytes(r.buf, data.slice(-17), "suffix range");
    r = await call("/fs", { method: "GET", query: { path: P("files/data.bin") }, headers: { Range: "bytes=99999999-" } });
    assert(r.status === 416, `out-of-range request → HTTP ${r.status}, expected 416`);
  });
  await check("uploading over an existing file without overwrite is refused", async () => {
    try {
      await upload(ROOT, [{ rel: "files/small.txt", data: Buffer.from("replaced") }], false);
    } catch (err) {
      equalBytes(await readFile(P("files/small.txt")), fileData("files/small.txt"), "original kept");
      return "refused";
    }
    const now = await readFile(P("files/small.txt"));
    if (now.toString() === "replaced") throw new Error("file was overwritten without the overwrite flag");
    throw new Inconclusive("upload reported success but kept the original");
  });
  await check("uploading with overwrite replaces the file", async () => {
    await upload(ROOT, [{ rel: "files/small.txt", data: Buffer.from("replaced") }], true);
    equalBytes(await readFile(P("files/small.txt")), Buffer.from("replaced"), "replaced content");
    await upload(ROOT, [{ rel: "files/small.txt", data: fileData("files/small.txt") }], true);
  });
  await check("upload paths cannot escape the target folder", async () => {
    let refused = false;
    try {
      await upload(P("files"), [{ rel: "../../escape.txt", data: Buffer.from("x") }]);
    } catch (err) {
      refused = true;
    }
    assert(!await existsIn(BASE, "escape.txt") && !await existsIn(ROOT, "escape.txt"), "escape.txt was written outside");
    assert(refused, "upload with ../ was accepted");
  });
  await check("game folder cover is reported (list icons=1)", async () => {
    // The server skips this lookup on NTFS and network storage (too slow).
    if (ON_NTFS) throw new Skip("covers are not looked up on NTFS storage");
    const entries = await list(ROOT, { icons: "1" });
    const game = entries.find(entry => entry.name === "game");
    assert(game && game.icon === true, "icon flag missing on game/");
    assert(!entries.find(entry => entry.name === "files").icon, "files/ wrongly reports an icon");
  });

  group("3. Text editor");
  let version = "";
  await check("open a text file", async () => {
    const r = await call("/api/text", { method: "GET", query: { path: P("files/small.txt") } });
    assert(r.status === 200, `HTTP ${r.status}`);
    equalBytes(r.buf, fileData("files/small.txt"), "text");
    version = r.headers.get("x-text-version") || "";
    assert(version, "X-Text-Version header missing");
  });
  await check("save with the current version", async () => {
    await api("/api/text/save", { query: { path: P("files/small.txt"), version }, body: "Edited ✓\n",
      headers: { "Content-Type": "text/plain; charset=utf-8" } });
    equalBytes(await readFile(P("files/small.txt")), Buffer.from("Edited ✓\n"), "saved text");
  });
  await check("save with an old version is refused", async () => {
    await apiError("/api/text/save", { query: { path: P("files/small.txt"), version }, body: "stale",
      headers: { "Content-Type": "text/plain; charset=utf-8" } }, "text_file_changed");
  });
  await check("create a new .md5 text file, refuse a duplicate", async () => {
    const created = await api("/api/text/create", { query: { path: P("files"), name: "new.md5" } });
    assert(created.version !== undefined, "no version returned");
    await apiError("/api/text/create", { query: { path: P("files"), name: "new.md5" } });
  });
  await check("non-text files are refused by the editor", async () => {
    await apiError("/api/text", { method: "GET", query: { path: P("files/data.bin") } }, "text_type_not_editable");
  });

  group("4. Rename, copy, move, permissions, delete");
  await check("rename a file", async () => {
    await api("/api/rename", { query: { path: P("files/new.md5"), name: "renamed.md5" } });
    assert(await existsIn(P("files"), "renamed.md5") && !await existsIn(P("files"), "new.md5"), "rename not visible");
  });
  await check("rename a folder (Unicode name)", async () => {
    await api("/api/mkdir", { query: { path: ROOT, name: "tmp-folder" } });
    await api("/api/rename", { query: { path: P("tmp-folder"), name: "مجلد 文件夹" } });
    assert(await existsIn(ROOT, "مجلد 文件夹"), "renamed folder missing");
  });
  await check("copy one file", async () => {
    await runTask("/api/copy", { paths: P("files/data.bin"), dst: P("files/sub") });
    equalBytes(await readFile(P("files/sub/data.bin")), fileData("files/data.bin"), "copied file");
  });
  await check("copy a folder tree", async () => {
    await api("/api/mkdir", { query: { path: ROOT, name: "copyA" } });
    await runTask("/api/copy", { paths: P("files"), dst: P("copyA") });
    return `${sameTree(await tree(P("files")), await tree(P("copyA/files")), "copied tree")} entries match`;
  });
  await check("copy several items into a folder", async () => {
    await api("/api/mkdir", { query: { path: ROOT, name: "multi" } });
    await runTask("/api/copy", { paths: [P("files/empty.dat"), P(`files/${UNICODE_NAME}`), P("game")].join("\n"), dst: P("multi") });
    const names = (await list(P("multi"))).map(entry => entry.name).sort();
    assert(JSON.stringify(names) === JSON.stringify(["empty.dat", "game", UNICODE_NAME].sort()), `got ${names.join(", ")}`);
    equalBytes(await readFile(P(`multi/${UNICODE_NAME}`)), fileData(`files/${UNICODE_NAME}`), "unicode file");
  });
  await check("copy onto an existing item without overwrite is refused", async () => {
    await apiError("/api/copy", { form: { paths: P("files/data.bin"), dst: P("files/sub") } },
      ["destination_exists", "system_error"]);
  });
  await check("copy with overwrite replaces it", async () => {
    await runTask("/api/copy", { paths: P("game/eboot.bin"), dst: P("files/sub/data.bin"), overwrite: "1" });
    equalBytes(await readFile(P("files/sub/data.bin")), fileData("game/eboot.bin"), "overwritten file");
  });
  await check("copy a folder into itself is refused", async () => {
    await apiError("/api/copy", { form: { paths: P("files"), dst: P("files/sub") } }, "destination_inside_source");
  });
  await check("move a file", async () => {
    await runTask("/api/move", { paths: P("copyA/files/empty.dat"), dst: P("copyA") });
    assert(await existsIn(P("copyA"), "empty.dat") && !await existsIn(P("copyA/files"), "empty.dat"), "move not visible");
  });
  await check("move a folder", async () => {
    await runTask("/api/move", { paths: P("copyA/files/sub"), dst: P("copyA") });
    assert(await existsIn(P("copyA"), "sub") && !await existsIn(P("copyA/files"), "sub"), "folder move not visible");
    equalBytes(await readFile(P("copyA/sub/deep/nested.bin")), fileData("files/sub/deep/nested.bin"), "moved content");
  });
  await check("change permissions recursively", async () => {
    if (ON_NTFS) {
      // NTFS keeps Windows permissions; the server refuses Unix modes there.
      const created = await api("/api/chmod", { form: { paths: P("copyA/sub"), mode: "0750", recursive: "1" } });
      const task = await waitTask(created.task_id);
      assert(!task || task.state === "failed", "chmod on NTFS should be refused");
      return "refused on NTFS, as designed";
    }
    await runTask("/api/chmod", { paths: P("copyA/sub"), mode: "0750", recursive: "1" });
    const modes = (await list(P("copyA/sub"))).map(entry => entry.mode);
    if (modes.some(mode => mode !== 0o750)) throw new Inconclusive(`filesystem kept modes ${modes.map(m => m.toString(8)).join(",")} (exFAT/NTFS ignore Unix modes)`);
  });
  await check("delete a file and a folder", async () => {
    await runTask("/api/delete", { paths: [P("copyA/empty.dat"), P("copyA/sub")].join("\n") });
    const names = (await list(P("copyA"))).map(entry => entry.name);
    assert(!names.includes("empty.dat") && !names.includes("sub"), `still present: ${names.join(", ")}`);
  });
  await check("deleting / is refused", async () => {
    await apiError("/api/delete", { form: { paths: "/" } }, "invalid_path");
  });

  group("5. Search, folder size, checksums");
  await check("search by substring, any letter case", async () => {
    const data = await search(ROOT, "NESTED");
    assert(data.entries.some(entry => entry.path === P("files/sub/deep/nested.bin")), "nested.bin not found");
    return `${data.entries.length} result(s)`;
  });
  await check("search with wildcards and a result limit", async () => {
    const data = await search(ROOT, "*.bin");
    assert(data.entries.every(entry => entry.name.endsWith(".bin")), "non-matching result");
    assert(data.entries.length >= 4, `only ${data.entries.length} .bin files found`);
    const limited = await search(ROOT, "*", "2");
    assert(limited.entries.length === 2 && limited.truncated, "limit not applied");
  });
  await check("search finds Unicode names", async () => {
    const data = await search(ROOT, "测试");
    assert(data.entries.some(entry => entry.name === UNICODE_NAME), "unicode file not found");
  });
  await check("folder size (exact and quick)", async () => {
    const expected = FILES.filter(file => file.rel.startsWith("files/")).reduce((sum, file) => sum + file.data.length, 0);
    const listing = await tree(P("files"));
    const bytesNow = [...listing.values()].filter(v => v >= 0).reduce((a, b) => a + b, 0);
    for (const quick of ["0", "1"]) {
      const data = await api("/api/size", { form: { paths: P("files"), quick } });
      const item = data.items[0];
      assert(item.ok && item.bytes === bytesNow, `quick=${quick}: ${item.bytes} bytes, listing says ${bytesNow}`);
      assert(item.files === [...listing.values()].filter(v => v >= 0).length, `quick=${quick}: file count ${item.files}`);
      assert(item.dirs === [...listing.values()].filter(v => v < 0).length, `quick=${quick}: folder count ${item.dirs}`);
    }
    return `${bytesNow} bytes (uploaded ${expected})`;
  });
  for (const algo of ["md5", "sha256"]) {
    await check(`${algo.toUpperCase()} of files and a folder`, async () => {
      const { task } = await runTask("/api/checksum", { paths: [P("game"), P("files/data.bin")].join("\n"), algo });
      assert(task.has_result, "no result attached");
      const r = await call("/api/task-result", { method: "GET", query: { id: task.id } });
      const lines = r.buf.toString("utf8").trim().split("\n");
      const digest = algo === "md5" ? md5 : sha256;
      const expected = [
        `${digest(fileData("files/data.bin"))}  data.bin`,
        `${digest(fileData("game/eboot.bin"))}  game/eboot.bin`,
        `${digest(fileData("game/sce_sys/icon0.png"))}  game/sce_sys/icon0.png`
      ];
      for (const line of expected) assert(lines.includes(line), `missing line: ${line}`);
      return `${lines.length} lines`;
    });
  }

  group("6. Compress and download");
  for (const format of ["zip", "tar"]) {
    await check(`compress to ${format.toUpperCase()} and verify every file`, async () => {
      await runTask("/api/compress", { paths: [P("files"), P("game")].join("\n"), dst: ROOT, name: `pack.${format}`, format });
      const archive = await readFile(P(`pack.${format}`));
      const entries = format === "zip" ? parseZip(archive) : parseTar(archive);
      const listing = await tree(P("files"));
      let checked = 0;
      for (const [rel, size] of listing) {
        const key = "files/" + rel;
        if (size < 0) {
          assert(entries.has(key + (format === "zip" ? "/" : "")) || entries.has(key), `${key}/ folder entry missing`);
          continue;
        }
        assert(entries.has(key), `${key} missing from archive`);
        equalBytes(entries.get(key), await readFile(P(key)), key);
        checked++;
      }
      equalBytes(entries.get("game/eboot.bin"), fileData("game/eboot.bin"), "game/eboot.bin");
      return `${checked + 1} files verified, ${archive.length} bytes`;
    });
  }
  await check("compress onto an existing name is refused", async () => {
    await apiError("/api/compress", { form: { paths: P("game"), dst: ROOT, name: "pack.zip", format: "zip" } }, "destination_exists");
  });
  await check("download a file (attachment)", async () => {
    const prep = await api("/api/download/prepare", { form: { paths: P("files/data.bin") } });
    const r = await call("/api/download", { method: "GET", query: { id: prep.task_id } });
    assert(r.status === 200, `HTTP ${r.status}`);
    assert((r.headers.get("content-disposition") || "").includes("data.bin"), "filename header missing");
    equalBytes(r.buf, fileData("files/data.bin"), "downloaded file");
    await api("/api/tasks", { query: { download_ack: prep.task_id } });
  });
  await check("download a folder as TAR", async () => {
    const prep = await api("/api/download/prepare", { form: { paths: P("game") } });
    const r = await call("/api/download", { method: "GET", query: { id: prep.task_id } });
    const entries = parseTar(r.buf);
    const name = [...entries.keys()].find(key => key.endsWith("eboot.bin"));
    assert(name, `eboot.bin missing; entries: ${[...entries.keys()].join(", ")}`);
    equalBytes(entries.get(name), fileData("game/eboot.bin"), name);
    await api("/api/tasks", { query: { download_ack: prep.task_id } });
  });

  group("7. Shared clipboard");
  await check("share text and read it back", async () => {
    const before = (await api("/api/clipboard", { method: "GET" })).version;
    const text = "smb://user@192.168.1.10/games ✓ مرحبا 你好";
    const saved = await api("/api/clipboard", { body: text, headers: { "Content-Type": "text/plain; charset=utf-8" } });
    assert(saved.version > before, "version did not increase");
    const now = await api("/api/clipboard", { method: "GET" });
    now.text = fsText(now.text);
    assert(now.text === text, `read back ${JSON.stringify(now.text)}`);
    assert((await tasks()).clipboard_version === now.version, "tasks poll reports a different version");
  });
  await check("text over 64 KiB is refused", async () => {
    await apiError("/api/clipboard", { body: "x".repeat(70000), headers: { "Content-Type": "text/plain" } }, "clipboard_too_large");
  });
  await check("clear the clipboard", async () => {
    await api("/api/clipboard", { body: "", headers: { "Content-Type": "text/plain" } });
    assert((await api("/api/clipboard", { method: "GET" })).text === "", "not empty");
  });

  group("8. Background tasks: parallel, waiting, queue");
  const big = P("big/big.bin");
  await check(`prepare a ${BIG_MB} MiB file`, async () => {
    const chunk = bytes("big", 8 * 1024 * 1024);
    const parts = Math.ceil(BIG_MB / 8);
    await api("/api/mkdir", { query: { path: ROOT, name: "big" } });
    await upload(P("big"), Array.from({ length: parts }, (_, i) => ({ rel: `part${i}.bin`, data: chunk })));
    // Concatenate on the PS5 by packing the parts: a long, uncompressible file.
    await runTask("/api/compress", { paths: Array.from({ length: parts }, (_, i) => P(`big/part${i}.bin`)).join("\n"),
      dst: P("big"), name: "big.bin", format: "tar" });
    const entry = (await list(P("big"))).find(e => e.name === "big.bin");
    return `${(entry.size / 1048576).toFixed(1)} MiB`;
  });
  await check("browsing works while a task runs", async () => {
    const created = await api("/api/checksum", { form: { paths: big, algo: "sha256" } });
    const started = Date.now();
    const answers = await Promise.all(Array.from({ length: 12 }, () => call("/api/list", { query: { path: ROOT } })));
    const elapsed = Date.now() - started;
    const running = (await tasks()).tasks.find(task => task.id === created.task_id);
    await waitTask(created.task_id);
    assert(answers.every(r => r.status === 200), `list returned ${answers.map(r => r.status).join(",")}`);
    if (!running || running.state === "done") throw new Inconclusive("the task finished before the listings; raise --big-mb");
    return `12 listings in ${elapsed} ms during a task`;
  });
  await check("up to 3 tasks run at once; the 4th waits for a slot", async () => {
    const ids = [];
    const answers = [];
    for (let i = 0; i < 4; i++) {
      const created = await api("/api/checksum", { form: { paths: big, algo: "md5" } });
      ids.push(created.task_id);
      answers.push(created);
    }
    let maxRunning = 0;
    const finals = [];
    for (const id of ids) {
      finals.push(await waitTask(id, { onPoll: data => {
        const running = data.tasks.filter(task => ids.includes(task.id) && task.state === "running" && !task.waiting).length;
        maxRunning = Math.max(maxRunning, running);
      } }));
    }
    assert(finals.every(task => !task || task.state === "done"), "a task did not finish");
    assert(maxRunning <= 3, `${maxRunning} ran at once`);
    if (!answers[3].waiting) throw new Inconclusive("the first tasks finished before the 4th was added; raise --big-mb");
    assert(answers[3].wait_reason === "slot", `4th waited for ${answers[3].wait_reason}`);
    const hashes = new Set();
    for (const task of finals.filter(Boolean)) {
      const r = await call("/api/task-result", { method: "GET", query: { id: task.id } });
      hashes.add(r.buf.toString().split(" ")[0]);
    }
    assert(hashes.size === 1, "parallel checksums disagree");
    return `max ${maxRunning} running, 4th waited`;
  });
  await check("a task on the same files waits, then runs in order", async () => {
    const copy = await api("/api/copy", { form: { paths: big, dst: ROOT } });
    const del = await api("/api/delete", { form: { paths: big } });
    const copyDone = await waitTask(copy.task_id);
    const delDone = await waitTask(del.task_id);
    assert(!copyDone || copyDone.state === "done", `copy ended ${copyDone && copyDone.state}`);
    assert(!delDone || delDone.state === "done", `delete ended ${delDone && delDone.state}`);
    const root = await list(ROOT);
    const copied = root.find(entry => entry.name === "big.bin");
    assert(copied, "the copy is missing: the delete ran first");
    assert(!await existsIn(P("big"), "big.bin"), "source not deleted");
    if (!del.waiting) throw new Inconclusive("the copy finished before the delete was added; raise --big-mb");
    assert(del.wait_reason === "conflict", `delete waited for ${del.wait_reason}`);
    return `delete waited for ${del.busy_path || "the copy"}`;
  });
  await check("renaming a file a task is using is refused", async () => {
    const created = await api("/api/checksum", { form: { paths: P("big.bin"), algo: "sha256" } });
    const r = await call("/api/rename", { query: { path: P("big.bin"), name: "renamed-big.bin" } });
    const finished = await waitTask(created.task_id);
    if (r.status === 200) {
      await api("/api/rename", { query: { path: P("renamed-big.bin"), name: "big.bin" } }).catch(() => {});
      if (finished && finished.history && !finished.history.includes("running")) throw new Inconclusive("task finished before the rename");
      throw new Inconclusive("rename was accepted (the task may already have finished)");
    }
    assert(r.json && r.json.error_code === "path_busy", `failed with ${r.json && r.json.error_code}`);
  });
  await check("cancel a running copy; no partial file is left", async () => {
    await api("/api/mkdir", { query: { path: ROOT, name: "cancel" } });
    const created = await api("/api/copy", { form: { paths: P("big.bin"), dst: P("cancel") } });
    await sleep(30);
    await call("/api/cancel", { query: { id: created.task_id } });
    const final = await waitTask(created.task_id);
    const names = (await list(P("cancel"))).map(entry => entry.name);
    if (final && final.state === "done") throw new Inconclusive("the copy finished before it could be canceled");
    assert(!final || final.state === "canceled", `ended ${final && final.state}`);
    assert(!names.some(name => name.startsWith(".wfm-")), `temporary file left: ${names.join(", ")}`);
    assert(!names.includes("big.bin"), "partial big.bin left behind");
  });
  await check("cancel a task that is waiting", async () => {
    const ids = [];
    for (let i = 0; i < 4; i++) ids.push((await api("/api/checksum", { form: { paths: P("big.bin"), algo: "sha256" } })));
    const waiting = ids.find(created => created.waiting);
    if (!waiting) {
      for (const created of ids) await waitTask(created.task_id);
      throw new Inconclusive("no task had to wait; raise --big-mb");
    }
    await api("/api/cancel", { query: { id: waiting.task_id } });
    const final = await waitTask(waiting.task_id);
    for (const created of ids) await waitTask(created.task_id);
    assert(!final || final.state === "canceled", `ended ${final && final.state}`);
  });
  await check("queue: entries wait, can be reordered and removed, then run one at a time", async () => {
    await api("/api/mkdir", { query: { path: ROOT, name: "queue" } });
    const names = ["q1", "q2", "q3"];
    const queued = [];
    for (const name of names) {
      await api("/api/mkdir", { query: { path: P("queue"), name } });
      queued.push(await api("/api/copy", { form: { paths: P("big.bin"), dst: P(`queue/${name}`), queue: "1" } }));
    }
    assert(queued.every(created => created.queued), "not queued");
    let data = await tasks();
    const held = id => data.tasks.find(task => task.id === id);
    assert(queued.every(created => held(created.task_id) && held(created.task_id).held), "queued tasks not listed as held");
    await api("/api/queue/move", { query: { id: queued[2].task_id, dir: "up" } });
    await api("/api/queue/remove", { query: { id: queued[0].task_id } });
    data = await tasks();
    const order = data.tasks.filter(task => task.held).sort((a, b) => a.queue_seq - b.queue_seq).map(task => task.id);
    assert(JSON.stringify(order.filter(id => queued.some(q => q.task_id === id))) ===
      JSON.stringify([queued[2].task_id, queued[1].task_id]), `queue order ${order.join(",")}`);
    await api("/api/queue/start");
    let maxTogether = 0;
    const remaining = [queued[2].task_id, queued[1].task_id];
    const finals = [];
    for (const id of remaining) {
      finals.push(await waitTask(id, { onPoll: poll => {
        const together = poll.tasks.filter(task => remaining.includes(task.id) && task.state === "running").length;
        maxTogether = Math.max(maxTogether, together);
      } }));
    }
    assert(finals.every(task => !task || task.state === "done"), "a queue entry failed");
    assert(maxTogether <= 1, `${maxTogether} queue entries ran together`);
    assert(await existsIn(P("queue/q3"), "big.bin") && await existsIn(P("queue/q2"), "big.bin"), "queue results missing");
    assert(!await existsIn(P("queue/q1"), "big.bin"), "removed entry ran anyway");
    // The queue is marked idle right after its last entry ends.
    let idle = false;
    for (let i = 0; i < 20 && !idle; i++) {
      idle = !(await tasks()).queue_running;
      if (!idle) await sleep(100);
    }
    assert(idle, "queue still marked running after its last entry finished");
  });

  group("9. Errors and robustness");
  await check("unknown API answers 404 unknown_api", async () => {
    await apiError("/api/does-not-exist", {}, "unknown_api");
  });
  await check("listing a missing folder fails cleanly", async () => {
    await apiError("/api/list", { query: { path: P("missing-folder") } });
  });
  await check("a task on a missing source fails cleanly", async () => {
    await apiError("/api/copy", { form: { paths: P("missing.bin"), dst: ROOT } });
  });
  await check("20 parallel requests are all answered", async () => {
    const answers = await Promise.all(Array.from({ length: 20 }, (_, i) =>
      i % 2 ? call("/api/list", { query: { path: ROOT } }) : call("/api/tasks")));
    assert(answers.every(r => r.status === 200), `statuses ${answers.map(r => r.status).join(",")}`);
  });
}

async function cleanup() {
  group("10. Clean-up");
  if (KEEP) {
    record("INFO", `test folder kept: ${ROOT}`);
    return;
  }
  await check("delete the test folder", async () => {
    // Stop anything still waiting in the queue from this run first.
    const data = await tasks().catch(() => ({ tasks: [] }));
    for (const task of data.tasks.filter(t => t.held && String(t.src).startsWith(ROOT))) {
      await call("/api/queue/remove", { query: { id: task.id } });
    }
    const created = await api("/api/delete", { form: { paths: ROOT } });
    await waitTask(created.task_id);
    assert(!await existsIn(BASE, basename(ROOT)), "test folder still present");
  });
}

function summary() {
  const count = status => results.filter(r => r.status === status).length;
  console.log("\n" + colour("1", "Summary"));
  console.log(`  ${count("PASS")} passed, ${count("FAIL")} failed, ${count("WARN")} inconclusive, ${count("SKIP")} skipped`);
  for (const r of results.filter(r => r.status === "FAIL")) console.log(colour("31", `  FAIL ${r.group} › ${r.name}: ${r.detail}`));
  console.log("\n" + colour("1", "Check by hand on the PS5 (not automated)"));
  for (const line of [
    "Install a PKG (Install button and PKG info dialog)",
    "Send an ELF to the loader on port 9021",
    "Extract a .zip/.7z/.rar (needs wfm-7zip-helper.elf in /data/wfm)",
    "Add an SMB, FTP and WebDAV path in Manage Paths; browse, copy to and from them",
    "Plug in an NTFS USB drive; browse, copy, rename and delete on it",
    "PS5 system notifications when a task from a phone finishes and when the queue finishes",
    "PS5 browser: fullscreen button, Exit, controller navigation, text size",
    "Grid view covers, video/audio playback, two-pane mode, Arabic layout",
    "Close the browser during a transfer and reopen it: the transfers panel comes back"
  ]) console.log("  [ ] " + line);
  return count("FAIL");
}

main()
  .catch(err => record("FAIL", "unexpected error", err.stack || err.message))
  .then(cleanup)
  .catch(err => record("FAIL", "clean-up", err.message))
  .then(() => process.exit(summary() ? 1 : 0));
