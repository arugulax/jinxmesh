// The JinxMesh web flasher: writes the firmware to a ThinkNode M9 over Web Serial, and copies map files to
// its SD card, either straight onto a card in this computer or slowly over the USB cable.
// Nothing leaves the browser: the firmware and the maps are downloaded, the device is on a local port.
import { ESPLoader, Transport } from "./esptool.js";

const $ = (id) => document.getElementById(id);
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const FLASH_BAUD = 230400;

let port = null; // the serial port the visitor picked
let busy = false;
let firmware = null; // latest.json of the chosen firmware line
// flasher.json beside this page lists the firmware lines and the map list; without it there is one line, as below
let config = { lines: [{ id: "default", dir: "../firmware/" }], maps: "../maps/index.json" };
let line = config.lines[0]; // the chosen line
let catalog = []; // maps/index.json, its maps
const picked = new Set(); // "<map name>/<piece file>"

// ---------------------------------------------------------------- small things

function log(text, cls = "") {
  const box = $("log");
  const line = document.createElement("div");
  if (cls) line.className = cls;
  line.textContent = text;
  box.append(line);
  while (box.childElementCount > 400) box.firstElementChild.remove();
  box.scrollTop = box.scrollHeight;
}

function size(bytes) {
  if (bytes >= 1e9) return (bytes / 1e9).toFixed(1) + " GB";
  if (bytes >= 1e6) return (bytes / 1e6).toFixed(bytes >= 1e7 ? 0 : 1) + " MB";
  return Math.max(1, Math.round(bytes / 1e3)) + " kB";
}

function duration(seconds) {
  if (seconds < 90) return Math.max(1, Math.round(seconds)) + " s";
  if (seconds < 5400) return Math.round(seconds / 60) + " min";
  return (seconds / 3600).toFixed(1) + " h";
}

function progress(id, done, of, note = "") {
  const bar = $(id);
  bar.hidden = false;
  bar.querySelector("progress").value = of ? (100 * done) / of : 0;
  bar.querySelector("span").textContent = note;
}

function setBusy(now) {
  busy = now;
  refresh();
}

function refresh() {
  const serial = "serial" in navigator;
  $("connect").disabled = busy || !serial;
  $("connect").textContent = port ? "Choose another port" : "Connect the M9";
  for (const id of ["flash-update", "flash-full", "reset"]) $(id).disabled = busy || !port || !firmware;
  $("port").textContent = port ? "Connected. Ready to flash." : serial ? "Not connected." : "";
  const count = picked.size;
  $("to-card").disabled = busy || !count || !("showDirectoryPicker" in window);
  $("to-cable").disabled = busy || !count || !port;
  $("as-links").disabled = !count;
  // the card and the tunes need the M9 on the cable
  $("sendfile").disabled = busy || !port || !$("file").files.length;
  for (const id of ["cardshow", "cardup", "tunedevice", "tunesave", "tunerefresh"]) $(id).disabled = busy || !port;
}

// ---------------------------------------------------------------- the port

async function connect() {
  try {
    // the M9's USB bridge is a CH340; the second entry is Espressif's own USB, for other boards on the bench
    port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x1a86 }, { usbVendorId: 0x303a }] });
    log("Port chosen.");
  } catch (e) {
    if (e.name !== "NotFoundError") log("Could not open the list of ports: " + e.message, "err");
  }
  refresh();
}

async function reset() {
  setBusy(true);
  try {
    await port.open({ baudRate: 115200 });
    await port.setSignals({ dataTerminalReady: false, requestToSend: true });
    await sleep(120);
    await port.setSignals({ dataTerminalReady: false, requestToSend: false });
    await port.close();
    log("Reset sent. The M9 restarts.");
  } catch (e) {
    log("Reset failed: " + e.message, "err");
    await port.close().catch(() => {});
  }
  setBusy(false);
}

// ---------------------------------------------------------------- flashing

const loaderTerminal = {
  clean() {},
  writeLine(text) {
    if (!/^Writing at /.test(text)) log(text, "dim");
  },
  write() {},
};

// What the device runs now, read from the head of its app image (ESP-IDF's app description): { version, project },
// or null when it cannot be read. Only used to tell the visitor, and to stop an update across firmware lines.
async function installed(loader) {
  try {
    const head = await loader.readFlash(0x10020, 256);
    if (head[0] !== 0x32 || head[1] !== 0x54 || head[2] !== 0xcd || head[3] !== 0xab) return null;
    const text = (from) => new TextDecoder().decode(head.subarray(from, from + 32)).split("\0")[0];
    return { version: text(16), project: text(48) };
  } catch {
    return null;
  }
}

async function flash(full) {
  const part = full ? firmware.full : firmware.update;
  if (!part) return log("This build has no " + (full ? "first-install" : "update") + " file.", "err");
  const several = config.lines.length > 1;
  if (full && !confirm(`A full install erases everything on the M9: settings, channels, keys and chats.${several ? `\n\nIt installs ${line.title}.` : ""}${line.warning ? "\n\n" + line.warning : ""}\n\nGo on?`)) return;
  if (!full && several && !confirm(`An update is only right when the M9 already runs ${line.title}. Coming from another firmware, use the first install.\n\nUpdate?`)) return;
  setBusy(true);
  let transport = null;
  try {
    progress("flash-progress", 0, 1, "Downloading " + part.file);
    const response = await fetch(line.dir + part.file, { cache: "no-cache" });
    if (!response.ok) throw new Error(`the firmware file could not be downloaded (${response.status})`);
    const image = new Uint8Array(await response.arrayBuffer());
    if (image.length !== part.bytes || SparkMD5.ArrayBuffer.hash(image.buffer) !== part.md5) throw new Error("the downloaded firmware file is damaged; reload the page and try again");

    progress("flash-progress", 0, 1, "Connecting to the M9");
    transport = new Transport(port, false);
    const loader = new ESPLoader({ transport, baudrate: FLASH_BAUD, romBaudrate: 115200, terminal: loaderTerminal });
    await loader.main();
    const chip = firmware.chip || "ESP32-S3";
    if (!loader.chip.CHIP_NAME.includes(chip)) throw new Error(`this is a ${loader.chip.CHIP_NAME}, not the ${chip} of a ${firmware.board || "ThinkNode M9"}. Nothing was written.`);
    const before = await installed(loader);
    if (before) log(`The M9 was running ${before.version || "an unnamed build"}.`, "dim");
    if (!full && before && firmware.project && before.project && before.project !== firmware.project)
      throw new Error(`the M9 runs other firmware (${before.project}), so an update would not keep anything useful. Use the first install. Nothing was written.`);
    const started = performance.now();
    await loader.writeFlash({
      fileArray: [{ data: image, address: parseInt(part.offset, 16) }],
      flashMode: "keep",
      flashFreq: "keep",
      flashSize: "keep",
      eraseAll: full,
      compress: true,
      reportProgress(_file, written, total) {
        progress("flash-progress", written, total, `Writing ${Math.round((100 * written) / Math.max(total, 1))}%`);
      },
      // esptool-js compares this with the MD5 the chip computes over what it wrote
      calculateMD5Hash: (data) => SparkMD5.ArrayBuffer.hash(data.slice().buffer),
    });
    await loader.after("hard_reset");
    progress("flash-progress", 1, 1, "Done");
    log(`Wrote and verified ${size(image.length)} in ${duration((performance.now() - started) / 1000)}. The M9 restarts.`, "ok");
    log(full ? line.afterFull || "Next: set your region under Settings, Radio, Region." : line.afterUpdate || "Your settings, channels and chats were kept.", "ok");
    log('If the screen stays dark, press "Restart the M9".');
  } catch (e) {
    progress("flash-progress", 0, 1, "Failed");
    log("Flashing failed: " + e.message, "err");
    if (/connect|stream stopped|timeout/i.test(e.message)) log("Unplug the cable, plug it in again and try right away. Use a port on the computer itself, not a hub.", "err");
    if (/already open/i.test(e.message)) log("Another program or tab holds the port. Close it and try again.", "err");
  } finally {
    await transport?.disconnect().catch(() => {});
    setBusy(false);
  }
}

// ---------------------------------------------------------------- the maps list

function key(map, piece) {
  return map.name + "/" + piece.file;
}

function chosen() {
  const out = [];
  for (const map of catalog) for (const piece of map.pieces) if (picked.has(key(map, piece))) out.push({ map, piece });
  return out;
}

function totals() {
  const list = chosen();
  const bytes = list.reduce((sum, c) => sum + c.piece.bytes, 0);
  $("total").textContent = list.length
    ? `${list.length} file${list.length > 1 ? "s" : ""}, ${size(bytes)}. Over the cable that takes about ${duration(bytes / 58000)}.`
    : "Nothing chosen yet.";
  refresh();
}

// the pieces of a map as boxes, north up; a click on a box takes the piece in or out
function pieceMap(map, onChange) {
  const svgNs = "http://www.w3.org/2000/svg";
  const west = Math.min(...map.pieces.map((p) => p.west)), east = Math.max(...map.pieces.map((p) => p.east));
  const south = Math.min(...map.pieces.map((p) => p.south)), north = Math.max(...map.pieces.map((p) => p.north));
  const squeeze = Math.cos((((south + north) / 2) * Math.PI) / 180); // a degree of longitude is shorter up north
  const w = (east - west) * squeeze, h = north - south;
  const scale = Math.min(420 / w, 300 / h);
  const svg = document.createElementNS(svgNs, "svg");
  svg.setAttribute("viewBox", `0 0 ${w * scale + 2} ${h * scale + 2}`);
  svg.setAttribute("class", "pieces");
  svg.setAttribute("role", "group");
  svg.setAttribute("aria-label", `The pieces of ${map.title}; north is up`);
  map.pieces.forEach((piece, i) => {
    const g = document.createElementNS(svgNs, "g");
    const rect = document.createElementNS(svgNs, "rect");
    const x = (piece.west - west) * squeeze * scale + 1, y = (north - piece.north) * scale + 1;
    const pw = (piece.east - piece.west) * squeeze * scale, ph = (piece.north - piece.south) * scale;
    rect.setAttribute("x", x), rect.setAttribute("y", y), rect.setAttribute("width", pw), rect.setAttribute("height", ph);
    const label = document.createElementNS(svgNs, "text");
    label.setAttribute("x", x + pw / 2), label.setAttribute("y", y + ph / 2 + 4);
    label.textContent = map.pieces.length > 1 ? i + 1 : "";
    const title = document.createElementNS(svgNs, "title");
    title.textContent = `${piece.file}, ${size(piece.bytes)}`;
    g.append(rect, label, title);
    g.setAttribute("tabindex", "0");
    g.setAttribute("role", "checkbox");
    const paint = () => {
      g.classList.toggle("on", picked.has(key(map, piece)));
      g.setAttribute("aria-checked", picked.has(key(map, piece)));
    };
    const toggle = () => {
      const k = key(map, piece);
      picked.has(k) ? picked.delete(k) : picked.add(k);
      onChange();
    };
    g.addEventListener("click", toggle);
    g.addEventListener("keydown", (e) => {
      if (e.key === " " || e.key === "Enter") e.preventDefault(), toggle();
    });
    g.paint = paint;
    paint();
    svg.append(g);
  });
  svg.repaint = () => svg.querySelectorAll("g").forEach((g) => g.paint());
  return svg;
}

function renderMaps() {
  const list = $("maps");
  list.textContent = "";
  const filter = $("filter").value.trim().toLowerCase();
  let country = "";
  for (const map of catalog) {
    if (filter && !map.title.toLowerCase().includes(filter)) continue;
    if (map.country !== country) {
      country = map.country;
      const head = document.createElement("h3");
      head.textContent = country;
      list.append(head);
    }
    const row = document.createElement("details");
    row.className = "map";
    const summary = document.createElement("summary");
    const box = document.createElement("input");
    box.type = "checkbox";
    box.setAttribute("aria-label", "All of " + map.title);
    const name = document.createElement("span");
    name.className = "name";
    name.textContent = map.title;
    const info = document.createElement("span");
    info.className = "info";
    summary.append(box, name, info);
    row.append(summary);

    let svg = null;
    const paint = () => {
      const on = map.pieces.filter((p) => picked.has(key(map, p)));
      box.checked = on.length === map.pieces.length;
      box.indeterminate = on.length > 0 && on.length < map.pieces.length;
      const bytes = on.reduce((sum, p) => sum + p.bytes, 0);
      info.textContent = on.length && on.length < map.pieces.length
        ? `${on.length} of ${map.pieces.length} pieces, ${size(bytes)}`
        : `${map.pieces.length} piece${map.pieces.length > 1 ? "s" : ""}, ${size(map.bytes)}`;
      svg?.repaint();
      totals();
    };
    box.addEventListener("click", (e) => e.stopPropagation());
    box.addEventListener("change", () => {
      for (const p of map.pieces) box.checked ? picked.add(key(map, p)) : picked.delete(key(map, p));
      paint();
    });
    row.addEventListener("toggle", () => {
      if (!row.open || svg) return;
      const hint = document.createElement("p");
      hint.className = "hint";
      hint.textContent = map.pieces.length > 1
        ? "North is up. Click the pieces that cover where you will be; you do not need the whole map."
        : "This map is a single file.";
      svg = pieceMap(map, paint);
      row.append(hint, svg);
    });
    paint();
    list.append(row);
  }
  if (!list.childElementCount) list.textContent = filter ? "No map by that name." : "The list of maps could not be loaded.";
}

// ---------------------------------------------------------------- maps onto a card in this computer

async function fetchPiece(map, piece, onBytes) {
  const response = await fetch(map.base + piece.file);
  if (!response.ok) throw new Error(`${piece.file} could not be downloaded (${response.status})`);
  const reader = response.body.getReader();
  const chunks = [];
  let got = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    chunks.push(value);
    got += value.length;
    onBytes(got);
  }
  const blob = new Blob(chunks);
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", await blob.arrayBuffer()));
  const hex = [...digest].map((b) => b.toString(16).padStart(2, "0")).join("");
  if (blob.size !== piece.bytes || hex !== piece.sha256) throw new Error(`${piece.file} arrived damaged; try again`);
  return blob;
}

async function toCard() {
  let root;
  try {
    root = await window.showDirectoryPicker({ id: "jinxmesh-card", mode: "readwrite" });
  } catch (e) {
    if (e.name !== "AbortError") log("The folder could not be opened: " + e.message, "err");
    return;
  }
  const list = chosen();
  const all = list.reduce((sum, c) => sum + c.piece.bytes, 0);
  setBusy(true);
  let before = 0, skipped = 0;
  try {
    const maps = await root.getDirectoryHandle("maps", { create: true });
    for (const { map, piece } of list) {
      const folder = await maps.getDirectoryHandle(map.folder, { create: true });
      const there = await folder.getFileHandle(piece.file).then((h) => h.getFile(), () => null);
      if (there && there.size === piece.bytes) {
        skipped++;
      } else {
        const blob = await fetchPiece(map, piece, (got) => progress("map-progress", before + got, all, `${piece.file}: ${size(got)} of ${size(piece.bytes)}`));
        progress("map-progress", before + piece.bytes, all, `Writing ${piece.file} to the card`);
        const file = await (await folder.getFileHandle(piece.file, { create: true })).createWritable();
        await file.write(blob);
        await file.close();
      }
      before += piece.bytes;
      progress("map-progress", before, all, "");
    }
    progress("map-progress", 1, 1, "Done");
    log(`${list.length - skipped} map file${list.length - skipped === 1 ? "" : "s"} written to the card${skipped ? `, ${skipped} already there` : ""}. Eject the card before you pull it.`, "ok");
    log("On the M9: Map, hold OK, Map style, then pick state or province.");
  } catch (e) {
    progress("map-progress", before, all, "Stopped");
    log("Copying stopped: " + e.message, "err");
    if (e.name === "NotAllowedError") log("The browser was not allowed to write there. Pick the card itself, not a system folder.", "err");
  }
  setBusy(false);
}

function asLinks() {
  const box = $("links");
  box.textContent = "";
  box.hidden = false;
  const note = document.createElement("p");
  note.textContent = "Save these files, then copy each to the folder named beside it on the SD card:";
  box.append(note);
  for (const { map, piece } of chosen()) {
    const row = document.createElement("div");
    const a = document.createElement("a");
    a.href = map.base + piece.file;
    a.textContent = piece.file;
    a.download = piece.file;
    row.append(a, ` (${size(piece.bytes)}) goes to /maps/${map.folder}/`);
    box.append(row);
  }
}

// ---------------------------------------------------------------- maps over the cable
// The page's side of the file transfer in the firmware (src/jinx/JinxFiles.cpp on the firmware branch, where
// the protocol is described): frames of 0xA5 0x4A, type, sequence, length, payload, CRC-32 on the console.

const FILES = { BEGIN: 1, DATA: 2, END: 3, STAT: 4, DELETE: 5, BAUD: 6, EXIT: 7, LIST: 8, CRC: 9, TONE: 10, READ: 11, ACK: 0x80, ERROR: 0x81, OFFSET: 0x82 };
const FILE_CHUNK = 7680; // two of them fit into the receive buffer of the device's console
const FILE_WINDOW = 2; // Data frames on their way before an answer is in
const FILE_BAUD = 921600;

const crcTable = new Uint32Array(256).map((_, i) => {
  let c = i;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});

function crc32(bytes, crc = 0) {
  crc = ~crc >>> 0;
  for (let i = 0; i < bytes.length; i++) crc = crcTable[(crc ^ bytes[i]) & 0xff] ^ (crc >>> 8);
  return ~crc >>> 0;
}

function le(value, bytes) {
  const out = new Uint8Array(bytes);
  let v = BigInt(value);
  for (let i = 0; i < bytes; i++, v >>= 8n) out[i] = Number(v & 0xffn);
  return out;
}

function fromLe(bytes) {
  let v = 0n;
  for (let i = bytes.length - 1; i >= 0; i--) v = (v << 8n) | BigInt(bytes[i]);
  return Number(v);
}

function joined(...parts) {
  const out = new Uint8Array(parts.reduce((sum, p) => sum + p.length, 0));
  let at = 0;
  for (const p of parts) out.set(p, at), (at += p.length);
  return out;
}

// The open port with a reader that never stops, so that nothing the device says is lost between requests.
class Line {
  constructor() {
    this.buffer = new Uint8Array(0);
    this.sequence = 0;
    this.wake = null;
    this.open = false;
  }

  async start(baud) {
    await port.open({ baudRate: baud, bufferSize: 65536 });
    this.open = true;
    this.writer = port.writable.getWriter();
    this.done = (async () => {
      while (this.open && port.readable) {
        this.reader = port.readable.getReader();
        try {
          for (;;) {
            const { value, done } = await this.reader.read();
            if (done) break;
            this.buffer = joined(this.buffer, value);
            this.wake?.();
          }
        } catch {
          // framing and overrun errors are recoverable: the loop takes a new reader
        } finally {
          this.reader.releaseLock();
        }
      }
    })();
  }

  async stop() {
    if (!this.open) return;
    this.open = false;
    await this.reader?.cancel().catch(() => {});
    await this.done;
    this.writer.releaseLock();
    await port.close().catch(() => {});
    this.buffer = new Uint8Array(0);
  }

  async speed(baud) {
    await this.stop();
    await this.start(baud);
  }

  // the next good frame in what came so far, or null; what the console logs in between is skipped
  take() {
    for (;;) {
      const b = this.buffer;
      let start = -1;
      for (let i = 0; i + 1 < b.length; i++) {
        if (b[i] === 0xa5 && b[i + 1] === 0x4a) {
          start = i;
          break;
        }
      }
      if (start < 0) {
        this.buffer = b.slice(Math.max(b.length - 1, 0));
        return null;
      }
      const f = b.subarray(start);
      if (f.length < 6) {
        this.buffer = f.slice();
        return null;
      }
      const length = f[4] | (f[5] << 8);
      if (length > 4096) {
        this.buffer = f.slice(2);
        continue;
      }
      if (f.length < 10 + length) {
        this.buffer = f.slice();
        return null;
      }
      const body = f.subarray(2, 6 + length);
      if (crc32(body) !== fromLe(f.subarray(6 + length, 10 + length))) {
        this.buffer = f.slice(2);
        continue;
      }
      const frame = { type: body[0], sequence: body[1], payload: body.slice(4) };
      this.buffer = f.slice(10 + length);
      return frame;
    }
  }

  async frame(timeout) {
    const until = performance.now() + timeout;
    for (;;) {
      const got = this.take();
      if (got) return got;
      const left = until - performance.now();
      if (left <= 0) return null;
      await new Promise((resolve) => {
        this.wake = resolve;
        setTimeout(resolve, left);
      });
      this.wake = null;
    }
  }

  async send(kind, payload = new Uint8Array(0)) {
    this.sequence = (this.sequence + 1) & 0xff;
    const body = joined(Uint8Array.of(kind, this.sequence, payload.length & 0xff, payload.length >> 8), payload);
    await this.writer.write(joined(Uint8Array.of(0xa5, 0x4a), body, le(crc32(body), 4)));
    return this.sequence;
  }

  // sends a request until its answer comes
  async ask(kind, payload, timeout = 3000, tries = 6) {
    for (let i = 0; i < tries; i++) {
      const sequence = await this.send(kind, payload);
      const until = performance.now() + timeout;
      for (let left = timeout; left > 0; left = until - performance.now()) {
        const got = await this.frame(left);
        if (got && got.sequence === sequence) {
          if (got.type === FILES.ERROR) throw new Error("the M9 says: " + new TextDecoder().decode(got.payload));
          return got;
        }
      }
    }
    throw new Error("the M9 does not answer");
  }

  async hello() {
    const text = new TextEncoder();
    for (let i = 0; i < 4; i++) {
      await this.writer.write(text.encode("\nJXFILES1\n"));
      const got = await this.frame(2000);
      if (got?.type === FILES.ACK && new TextDecoder().decode(got.payload.subarray(0, 8)) === "JXFILES1") return true;
    }
    // it may still be in a transfer from before
    return this.ask(FILES.STAT, text.encode("/"), 3000, 2).then(() => true, () => false);
  }
}

// Copies one file to the card in the device and compares it there. A broken transfer goes on where it stopped.
async function sendFile(line, blob, path, onProgress) {
  const text = new TextEncoder();
  const begun = await line.ask(FILES.BEGIN, joined(le(blob.size, 8), Uint8Array.of(1), text.encode(path)), 10000);
  let offset = fromLe(begun.payload);
  const started = performance.now(), from = offset;
  const pending = []; // sequence numbers of the Data frames without an answer yet, oldest first
  let sent = offset, silent = 0; // sent: where the next frame starts; offset: what the device has confirmed
  while (offset < blob.size) {
    while (pending.length < FILE_WINDOW && sent < blob.size) {
      const data = new Uint8Array(await blob.slice(sent, sent + FILE_CHUNK).arrayBuffer());
      pending.push(await line.send(FILES.DATA, joined(le(sent, 8), data)));
      sent += data.length;
    }
    const got = await line.frame(5000);
    if (!got) {
      if (++silent >= 8) throw new Error("the M9 does not answer");
      pending.length = 0; // again from what is confirmed
      sent = offset;
      continue;
    }
    if (!pending.length || got.sequence !== pending[0]) continue; // the answer to a frame that was given up
    silent = 0;
    if (got.type === FILES.ERROR) throw new Error("the M9 says: " + new TextDecoder().decode(got.payload));
    offset = fromLe(got.payload);
    if (got.type === FILES.OFFSET) {
      pending.length = 0; // a frame got lost: the device says where it is
      sent = offset;
    } else {
      pending.shift();
    }
    onProgress(offset, ((offset - from) * 1000) / Math.max(performance.now() - started, 1));
  }
  await line.ask(FILES.END, undefined, 20000);
  const there = await line.ask(FILES.CRC, text.encode(path), 900000, 1);
  let crc = 0;
  for (let at = 0; at < blob.size; at += 1 << 20) crc = crc32(new Uint8Array(await blob.slice(at, at + (1 << 20)).arrayBuffer()), crc);
  if (fromLe(there.payload.subarray(0, 4)) !== crc) throw new Error(`${path} on the card differs from the file; send it again`);
}

async function toCable() {
  const list = chosen();
  const all = list.reduce((sum, c) => sum + c.piece.bytes, 0);
  if (!confirm(`The cable moves about 3.5 MB a minute, so ${size(all)} takes about ${duration(all / 58000)}.\nKeep this tab open and the M9 plugged in.\n\nStart?`)) return;
  setBusy(true);
  const line = new Line();
  let before = 0, fast = false;
  try {
    await line.start(115200);
    if (!(await line.hello())) throw new Error("the M9 does not answer the file transfer. It needs JinxMesh, an SD card, and no other program on the port.");
    await line.ask(FILES.BAUD, le(FILE_BAUD, 4));
    fast = true;
    await sleep(200);
    await line.speed(FILE_BAUD);
    await line.ask(FILES.STAT, new TextEncoder().encode("/"));
    for (const { map, piece } of list) {
      const blob = await fetchPiece(map, piece, (got) => progress("map-progress", before, all, `Downloading ${piece.file}: ${size(got)} of ${size(piece.bytes)}`));
      await sendFile(line, blob, `/maps/${map.folder}/${piece.file}`, (done, rate) =>
        progress("map-progress", before + done, all, `${piece.file}: ${size(done)} of ${size(piece.bytes)}, about ${duration((all - before - done) / Math.max(rate, 1))} left`));
      before += piece.bytes;
      log(`${piece.file} is on the card and was compared.`, "ok");
    }
    progress("map-progress", 1, 1, "Done");
    log("On the M9: Map, hold OK, Map style, then pick state or province.");
  } catch (e) {
    progress("map-progress", before, all, "Stopped");
    log("The transfer stopped: " + e.message, "err");
    log("Start it again to go on where it stopped.", "err");
  } finally {
    await line.ask(FILES.EXIT, undefined, 2000, 2).catch(() => {}); // the device also goes back by itself after 30 s of silence
    if (fast) await sleep(300);
    await line.stop();
    setBusy(false);
  }
}

// ---------------------------------------------------------------- files and the card
// Any file to the card, a look at what is on it, and tunes for the buzzer: all over the same file transfer.

// One job on the device's file transfer. Small things go at the console's own speed; a file to send is worth
// the change to the fast one.
async function onCard(what, work, fast = false) {
  if (busy || !port) return undefined;
  setBusy(true);
  const line = new Line();
  let speedy = false;
  try {
    await line.start(115200);
    if (!(await line.hello())) throw new Error("the M9 does not answer the file transfer. It needs JinxMesh, an SD card, and no other program on the port.");
    if (fast) {
      await line.ask(FILES.BAUD, le(FILE_BAUD, 4));
      speedy = true;
      await sleep(200);
      await line.speed(FILE_BAUD);
      await line.ask(FILES.STAT, new TextEncoder().encode("/"));
    }
    return await work(line);
  } catch (e) {
    log(`${what} did not work: ${e.message}`, "err");
    return undefined;
  } finally {
    await line.ask(FILES.EXIT, undefined, 2000, 2).catch(() => {}); // the device also goes back by itself after 30 s of silence
    if (speedy) await sleep(300);
    await line.stop();
    setBusy(false);
  }
}

// where a file belongs on the card, going by its name
function pathFor(name) {
  const clean = name.replace(/[^A-Za-z0-9._-]/g, "_");
  if (/\.lua$/i.test(clean)) return "/plugins/" + clean.toLowerCase();
  if (/\.rtttl$/i.test(clean)) return "/tones/" + clean;
  if (/\.pmtiles$/i.test(clean)) return `/maps/${clean.replace(/\.pmtiles$/i, "")}/${clean}`;
  if (/\.jmv$/i.test(clean)) return "/maps/state/" + clean;
  if (/^roads.*\.bin$/i.test(clean)) return "/geo/roads.bin";
  if (/^towns.*\.bin$/i.test(clean)) return "/geo/towns.bin";
  return "/" + clean;
}

async function sendPicked() {
  const file = $("file").files[0];
  const path = $("filepath").value.trim();
  if (!file || !/^\/[^\\]*[^/\\]$/.test(path)) return log("Give the file a place on the card: a path that starts with / and ends with a name.", "err");
  if (file.size > 2e6 && !confirm(`The cable moves about 3.5 MB a minute, so ${size(file.size)} takes about ${duration(file.size / 58000)}.\nKeep this tab open and the M9 plugged in.\n\nStart?`)) return undefined;
  const sent = await onCard(`Sending ${file.name}`, async (line) => {
    await sendFile(line, file, path, (done, rate) =>
      progress("file-progress", done, file.size, `${size(done)} of ${size(file.size)}, about ${duration((file.size - done) / Math.max(rate, 1))} left`));
    progress("file-progress", 1, 1, "Done");
    return true;
  }, file.size > 100000);
  if (sent) log(`${file.name} is on the card as ${path} and was compared.`, "ok");
  else log("Send it again to go on where it stopped.", "err");
  return sent;
}

async function listFolder(line, path) {
  const answer = await line.ask(FILES.LIST, new TextEncoder().encode(path), 20000, 2);
  const entries = [];
  for (const row of new TextDecoder().decode(answer.payload).split("\n")) {
    if (row.startsWith("d ")) entries.push({ name: row.slice(2), folder: true });
    else if (row.startsWith("f ")) {
      const space = row.indexOf(" ", 2);
      entries.push({ name: row.slice(space + 1), size: parseInt(row.slice(2, space), 10) });
    } else if (row === "...") entries.push({ more: true });
  }
  return entries;
}

// A file of the card, read block by block; for the small ones: a tune, a log.
async function readFile(line, path, limit = 8 << 20) {
  const parts = [];
  let length = 0;
  for (;;) {
    const answer = await line.ask(FILES.READ, joined(le(length, 8), new TextEncoder().encode(path)), 10000, 3);
    if (!answer.payload.length) return joined(...parts);
    parts.push(answer.payload);
    length += answer.payload.length;
    if (length > limit) throw new Error("that file is too large to bring here over the cable");
  }
}

function saveHere(name, bytes) {
  const url = URL.createObjectURL(new Blob([bytes], { type: "application/octet-stream" }));
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  document.body.append(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 10000);
}

function el(tag, cls, text) {
  const node = document.createElement(tag);
  if (cls) node.className = cls;
  if (text !== undefined) node.textContent = text;
  return node;
}

function action(text, onClick) {
  const node = el("button", "", text);
  node.addEventListener("click", onClick);
  return node;
}

let cardPath = "/";

function showCard(path, entries) {
  cardPath = path;
  $("cardpath").textContent = path;
  const list = $("cardlist");
  list.replaceChildren();
  const sorted = entries.filter((e) => !e.more).sort((a, b) => (b.folder ? 1 : 0) - (a.folder ? 1 : 0) || a.name.localeCompare(b.name));
  for (const entry of sorted) {
    const name = entry.name.replace(/^.*\//, "");
    const full = (path === "/" ? "" : path) + "/" + name;
    const row = el("div", "row");
    row.append(el("span", "name", entry.folder ? name + "/" : name), el("span", "info", entry.folder ? "folder" : size(entry.size)), el("span", "grow"));
    if (entry.folder) {
      row.append(action("Open", () => openCard(full)));
    } else {
      row.append(
        action("Save here", () => onCard(`Reading ${name}`, async (line) => saveHere(name, await readFile(line, full)))),
        action("Delete", async () => {
          if (!confirm(`Delete ${full} from the card?`)) return;
          await onCard(`Deleting ${name}`, async (line) => {
            await line.ask(FILES.DELETE, new TextEncoder().encode(full), 20000, 2);
            showCard(path, await listFolder(line, path));
          });
        }),
      );
    }
    list.append(row);
  }
  if (!sorted.length) list.append(el("span", "muted", "Nothing in this folder."));
  if (entries.some((e) => e.more)) list.append(el("span", "muted", "There is more than fits one answer."));
}

function openCard(path) {
  return onCard("Looking at the card", async (line) => showCard(path, await listFolder(line, path)));
}

// ---------------------------------------------------------------- tunes

const TUNE_NOTES = ["c", "c#", "d", "d#", "e", "f", "f#", "g", "g#", "a", "a#", "b"];

// "name:d=4,o=5,b=120:8c6,p,2a#." as { name, notes: [{ hz (0: pause), ms }] }; throws with what is wrong
function parseTune(text) {
  const parts = text.replace(/\s+/g, "").split(":");
  if (parts.length !== 3) throw new Error("a tune has three parts: name, settings, notes, with a colon between");
  let length = 4, octave = 6, tempo = 63;
  for (const setting of parts[1].toLowerCase().split(",").filter(Boolean)) {
    const [name, value] = setting.split("=");
    const number = parseInt(value, 10);
    if (!(number > 0)) throw new Error(`setting ${setting} has no number`);
    if (name === "d") length = number;
    else if (name === "o") octave = number;
    else if (name === "b") tempo = number;
    else throw new Error(`unknown setting ${setting}`);
  }
  const whole = (60000 / tempo) * 4;
  const notes = [];
  for (const token of parts[2].toLowerCase().split(",").filter(Boolean)) {
    const m = /^(\d*)([a-hp])(#?)(\.?)(\d?)(\.?)$/.exec(token);
    if (!m) throw new Error(`"${token}" is no note`);
    let ms = whole / (m[1] ? parseInt(m[1], 10) : length);
    if (m[4] || m[6]) ms *= 1.5;
    let hz = 0;
    if (m[2] !== "p") {
      const index = TUNE_NOTES.indexOf((m[2] === "h" ? "b" : m[2]) + m[3]);
      if (index < 0) throw new Error(`"${token}" is no note`);
      hz = 440 * 2 ** ((index - 9) / 12 + ((m[5] ? parseInt(m[5], 10) : octave) - 4)); // a4 is 440 Hz
    }
    notes.push({ hz, ms });
  }
  if (!notes.length) throw new Error("no notes yet");
  return { name: parts[0], notes };
}

// One audio context for the page: a browser allows only a few of them.
let tuneAudio = null;
let tuneVoice = null; // the oscillator that plays now

function stopTune() {
  try {
    tuneVoice?.stop();
  } catch {
    // has ended already
  }
  tuneVoice?.disconnect();
  tuneVoice = null;
}

// Plays a tune here; minMs makes every note at least that long, for hearing one short note
function playTuneHere(text, minMs = 0) {
  const { notes } = parseTune(text);
  stopTune();
  tuneAudio ??= new AudioContext();
  const audio = tuneAudio;
  if (audio.state === "suspended") audio.resume();
  const gain = audio.createGain();
  gain.gain.value = 0;
  gain.connect(audio.destination);
  const oscillator = audio.createOscillator();
  oscillator.type = "square"; // what a buzzer driven by a pin gives
  oscillator.connect(gain);
  let at = audio.currentTime + 0.03;
  for (const note of notes) {
    const seconds = Math.max(note.ms, minMs) / 1000;
    if (note.hz) {
      oscillator.frequency.setValueAtTime(note.hz, at);
      gain.gain.setValueAtTime(0.15, at);
      gain.gain.setValueAtTime(0, at + seconds * 0.9); // a short gap, so that equal notes in a row stay apart
    }
    at += seconds;
  }
  oscillator.start();
  oscillator.stop(at + 0.02);
  oscillator.onended = () => {
    gain.disconnect();
    if (tuneVoice === oscillator) tuneVoice = null;
  };
  tuneVoice = oscillator;
}

function tuneHeader() {
  const name = $("tunename").value.replace(/[^A-Za-z0-9_-]/g, "") || "tune";
  const tempo = Math.min(Math.max(parseInt($("tunetempo").value, 10) || 160, 25), 900);
  return `${name}:d=${$("tunelength").value},o=5,b=${tempo}:`;
}

function tuneNotes() {
  const text = $("tunetext").value.replace(/\s+/g, "");
  const colon = text.lastIndexOf(":");
  return colon < 0 ? text : text.slice(colon + 1);
}

function tuneChanged() {
  const text = $("tunetext").value.replace(/\s+/g, "");
  let state = "";
  try {
    const { notes } = parseTune(text);
    state = `${notes.length} notes · ${(notes.reduce((sum, n) => sum + n.ms, 0) / 1000).toFixed(1)} s · ${text.length} characters`;
    if (text.length > 399) state += " · too long, 399 at most";
    else if (text.length > 230) state += ' · too long for "Notification tone" (230), fine for the others';
  } catch (e) {
    state = e.message;
  }
  $("tunestate").textContent = state;
}

function setTune(notes) {
  $("tunetext").value = tuneHeader() + notes;
  tuneChanged();
}

// every note is written out with its length and octave, so that the text reads the same whatever its settings say
function addNote(note, octave) {
  const token = `${$("tunelength").value}${note}${$("tunedotted").checked ? "." : ""}${note === "p" ? "" : octave}`;
  const notes = tuneNotes();
  setTune(notes ? `${notes},${token}` : token);
  try {
    playTuneHere(`n:d=4,o=5,b=${parseInt($("tunetempo").value, 10) || 160}:${token}`, 180); // long enough to hear
  } catch {
    // no sound, the note is still added
  }
}

function loadTune(text) {
  const clean = text.replace(/\s+/g, "");
  const parts = clean.split(":");
  if (parts.length === 3) {
    $("tunename").value = parts[0].replace(/[^A-Za-z0-9_-]/g, "").slice(0, 20) || "tune";
    const tempo = /b=(\d+)/i.exec(parts[1]);
    if (tempo) $("tunetempo").value = tempo[1];
  }
  $("tunetext").value = clean; // as it is: its own settings stay
  tuneChanged();
}

function showTunes(entries) {
  const list = $("tunelist");
  list.replaceChildren();
  const tunes = entries.filter((e) => !e.folder && !e.more && /\.rtttl$/i.test(e.name)).sort((a, b) => a.name.localeCompare(b.name));
  for (const entry of tunes) {
    const name = entry.name.replace(/^.*\//, "");
    const path = `/tones/${name}`;
    const row = el("div", "row");
    row.append(
      el("span", "name", name.replace(/\.rtttl$/i, "")),
      el("span", "grow"),
      action("Load", () => onCard("Reading the tune", async (line) => loadTune(new TextDecoder().decode(await readFile(line, path))))),
      action("Delete", async () => {
        if (!confirm(`Delete the tune ${name} from the M9?`)) return;
        await onCard("Deleting the tune", async (line) => {
          await line.ask(FILES.DELETE, new TextEncoder().encode(path), 20000, 2);
          showTunes(await listFolder(line, "/tones"));
        });
      }),
    );
    list.append(row);
  }
  if (!tunes.length) list.append(el("span", "muted", "No tunes of your own on the M9 yet."));
}

// the tune as it stands, checked; undefined, with the reason said, when it cannot go to the device
function tuneToSend() {
  const text = $("tunetext").value.replace(/\s+/g, "");
  try {
    parseTune(text);
    if (text.length > 399) throw new Error("the tune is too long, 399 characters at most");
    return text;
  } catch (e) {
    $("tunestate").textContent = e.message;
    return undefined;
  }
}

function startTunes() {
  const scale = $("scale");
  scale.append(el("span", "octave", ""));
  for (const note of TUNE_NOTES) scale.append(el("span", "head", note.toUpperCase()));
  for (let octave = 4; octave <= 7; octave++) {
    scale.append(el("span", "octave", `Octave ${octave}`));
    for (const note of TUNE_NOTES) {
      const key = action(`${note.toUpperCase()}${octave}`, () => addNote(note, octave));
      if (note.endsWith("#")) key.className = "sharp";
      scale.append(key);
    }
  }
  $("tunepause").addEventListener("click", () => addNote("p", 0));
  $("tuneundo").addEventListener("click", () => setTune(tuneNotes().split(",").slice(0, -1).join(",")));
  $("tuneclear").addEventListener("click", () => setTune(""));
  $("tunelength").addEventListener("change", () => setTune(tuneNotes()));
  // the name and the tempo are part of the text: changing them rewrites its first two parts
  $("tunename").addEventListener("input", () => setTune(tuneNotes()));
  $("tunetempo").addEventListener("input", () => setTune(tuneNotes()));
  $("tunetext").addEventListener("input", tuneChanged);
  $("tuneplay").addEventListener("click", () => {
    try {
      playTuneHere($("tunetext").value);
    } catch (e) {
      $("tunestate").textContent = e.message;
    }
  });
  $("tunestop").addEventListener("click", stopTune);
  $("tunedevice").addEventListener("click", async () => {
    const text = tuneToSend();
    if (!text) return;
    const answer = await onCard("Playing on the M9", (line) => line.ask(FILES.TONE, new TextEncoder().encode(text), 3000, 2));
    if (answer) $("tunestate").textContent = answer.payload[0] ? "The M9 plays it." : "No sound: sound is switched off on the M9 (Settings, Sounds).";
  });
  $("tunesave").addEventListener("click", async () => {
    const text = tuneToSend();
    if (!text) return;
    const name = text.slice(0, text.indexOf(":")).replace(/[^A-Za-z0-9_-]/g, "") || "tune";
    const path = `/tones/${name}.rtttl`;
    const saved = await onCard("Saving the tune", async (line) => {
      const data = new TextEncoder().encode(text);
      await line.ask(FILES.BEGIN, joined(le(data.length, 8), Uint8Array.of(0), new TextEncoder().encode(path)), 10000);
      await line.ask(FILES.DATA, joined(le(0, 8), data), 5000);
      await line.ask(FILES.END, undefined, 20000);
      showTunes(await listFolder(line, "/tones").catch(() => []));
      return true;
    });
    if (saved) {
      log(`Saved ${path} on the M9.`, "ok");
      $("tunestate").textContent = `Saved as ${path}. Pick it on the M9 in Settings, Sounds.`;
    }
  });
  $("tunerefresh").addEventListener("click", () => onCard("Reading the tunes", async (line) => showTunes(await listFolder(line, "/tones").catch(() => []))));
  $("tunebuiltin").addEventListener("change", () => {
    if ($("tunebuiltin").value) loadTune($("tunebuiltin").value);
    $("tunebuiltin").selectedIndex = 0;
  });
  fetch("ringtones.json")
    .then((r) => r.json())
    .then((tones) => {
      for (const tone of tones) {
        const option = el("option", "", tone.name);
        option.value = tone.rtttl;
        $("tunebuiltin").append(option);
      }
    })
    .catch(() => {});
  setTune("8c6,8e6,8g6,4c7");
}

// ---------------------------------------------------------------- start

async function start() {
  if (!("serial" in navigator)) $("no-serial").hidden = false;
  if (!("showDirectoryPicker" in window)) $("no-folders").hidden = false;
  if (!window.isSecureContext) $("no-https").hidden = false;

  $("connect").addEventListener("click", connect);
  $("reset").addEventListener("click", reset);
  $("flash-update").addEventListener("click", () => flash(false));
  $("flash-full").addEventListener("click", () => flash(true));
  $("to-card").addEventListener("click", toCard);
  $("to-cable").addEventListener("click", toCable);
  $("as-links").addEventListener("click", asLinks);
  $("filter").addEventListener("input", renderMaps);
  $("file").addEventListener("change", () => {
    const file = $("file").files[0];
    if (file) $("filepath").value = pathFor(file.name);
    refresh();
  });
  $("sendfile").addEventListener("click", sendPicked);
  $("cardshow").addEventListener("click", () => openCard(cardPath));
  $("cardup").addEventListener("click", () => openCard(cardPath.replace(/\/[^/]*$/, "") || "/"));
  startTunes();
  navigator.serial?.addEventListener("disconnect", (e) => {
    if (e.target === port && !busy) (port = null), log("The M9 was unplugged."), refresh();
  });

  try {
    const read = await (await fetch("flasher.json", { cache: "no-cache" })).json();
    if (Array.isArray(read.lines) && read.lines.length && read.lines.every((l) => l.id && l.dir)) config = { ...config, ...read };
  } catch {
    // no flasher.json: one firmware line in ../firmware/
  }
  const plainHint = $("flash-hint").textContent;
  const loadFirmware = async () => {
    firmware = null;
    refresh();
    $("line-note").hidden = !line.warning;
    $("line-note").textContent = line.warning || "";
    $("flash-hint").textContent = line.hint || plainHint;
    try {
      firmware = await (await fetch(line.dir + "latest.json", { cache: "no-cache" })).json();
      const bytes = (firmware.update || firmware.full).bytes;
      $("version").textContent = `${line.title ? line.title + ": build" : "Build"} ${firmware.build.slice(0, 10)} (${firmware.version}), ${size(bytes)}`;
      $("flash-update").hidden = !firmware.update;
    } catch {
      $("version").textContent = "The firmware list could not be loaded. Reload the page.";
    }
    refresh();
  };
  const wanted = new URLSearchParams(location.search).get("line") || localStorage.getItem("jinxmesh-flasher-line");
  line = config.lines.find((l) => l.id === wanted) || config.lines[0];
  if (config.lines.length > 1) {
    const box = $("lines");
    box.hidden = false;
    for (const l of config.lines) {
      const label = document.createElement("label");
      const radio = document.createElement("input");
      radio.type = "radio", radio.name = "line", radio.value = l.id, radio.checked = l === line;
      const title = document.createElement("strong");
      title.textContent = l.title || l.id;
      label.append(radio, title);
      if (l.experimental) {
        const tag = document.createElement("span");
        tag.className = "tag", tag.textContent = "experimental";
        label.append(tag);
      }
      if (l.summary) {
        const what = document.createElement("span");
        what.className = "what", what.textContent = l.summary;
        label.append(what);
      }
      label.classList.toggle("on", l === line);
      radio.addEventListener("change", () => {
        if (busy) return void (radio.checked = false), (box.querySelector(`input[value="${line.id}"]`).checked = true);
        line = l;
        localStorage.setItem("jinxmesh-flasher-line", l.id);
        for (const other of box.children) other.classList.toggle("on", other === label);
        loadFirmware();
      });
      box.append(label);
    }
  }
  await loadFirmware();
  try {
    const index = await (await fetch(config.maps || "../maps/index.json", { cache: "no-cache" })).json();
    catalog = index.maps.sort((a, b) => (a.country === b.country ? a.title.localeCompare(b.title) : a.country === "United States" ? -1 : 1));
  } catch {
    catalog = [];
  }
  renderMaps();
  totals();
}

start();
