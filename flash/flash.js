// The JinxMesh web flasher: writes the firmware to a ThinkNode M9 over Web Serial, and copies map files to
// its SD card over the USB cable. Before it installs, it can save what the M9 holds: all of it, or the settings.
// For an M9 that runs JinxMesh it also manages the files on the card and makes tunes (cable), and fetches logs and
// sends routes (Bluetooth).
// Nothing leaves the browser: the firmware and the maps are downloaded, the device is on a local port.
import { ESPLoader, Transport } from "./esptool.js";

const $ = (id) => document.getElementById(id);
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const FLASH_BAUD = 230400;

let port = null; // the serial port the visitor picked
let busy = false;
let firmware = null; // latest.json of the chosen firmware line
// flasher.json beside this page lists the firmware lines and the map list; without it there is one line, as below
// "data" may name a list of data files this site offers for the card: [{ name, file, path, bytes, sha256? }] or { files: [...] }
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

// What uses the port runs one after the other: a job waits for a note that still sounds on the M9.
let chain = Promise.resolve();

async function job(work) {
  if (busy) return;
  setBusy(true);
  try {
    await chain;
    await work();
  } finally {
    setBusy(false);
  }
}

function button(text, onClick) {
  const b = document.createElement("button");
  b.textContent = text;
  b.onclick = () => Promise.resolve(onClick()).catch((e) => log(e.message, "err"));
  return b;
}

function span(cls, text) {
  const s = document.createElement("span");
  s.className = cls;
  s.textContent = text;
  return s;
}

// hands bytes to the browser as a download
function saveHere(name, bytes) {
  const url = URL.createObjectURL(new Blob([bytes], { type: name.endsWith(".csv") ? "text/csv" : "application/octet-stream" }));
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  document.body.append(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 10000);
}

function refresh() {
  const serial = "serial" in navigator;
  $("connect").disabled = busy || !serial;
  $("connect").textContent = port ? "Choose another port" : "Connect the M9";
  for (const id of ["flash-update", "flash-full", "reset"]) $(id).disabled = busy || !port || !firmware;
  $("port").textContent = port ? "Connected. Ready to flash." : serial ? "Not connected." : "";
  const count = picked.size;
  for (const id of ["backup-full", "backup-settings", "restore"]) $(id).disabled = busy || !port;
  $("to-cable").disabled = busy || !count || !port;
  $("as-links").disabled = !count;
  const ready = !busy && !!port;
  for (const id of ["cardshow", "cardup", "cardwardrive", "tunerefresh", "tunedevice", "tunesave"]) $(id).disabled = !ready;
  $("sendfile").disabled = !ready || !$("file").files[0] || !$("filepath").value.startsWith("/");
  $("sendserver").disabled = !ready || !serverFiles.length;
  $("watch").disabled = busy;
}

// ---------------------------------------------------------------- the port

async function connect() {
  let chosen;
  try {
    // the M9's USB bridge is a CH340; the second entry is Espressif's own USB, which other ESP32 boards have
    chosen = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x1a86 }, { usbVendorId: 0x303a }] });
  } catch (e) {
    if (e.name !== "NotFoundError") log("Could not open the list of ports: " + e.message, "err");
    return;
  }
  await job(async () => {
    await link.stop(); // the port from before, when it was in use
    port = chosen;
    log("Port chosen.");
    await watch();
  });
}

function reset() {
  return job(async () => {
    const held = link.open; // the page has the port open already
    try {
      if (!held) await port.open({ baudRate: 115200 });
      await port.setSignals({ dataTerminalReady: false, requestToSend: true });
      await sleep(120);
      await port.setSignals({ dataTerminalReady: false, requestToSend: false });
      if (!held) await port.close();
      log("Reset sent. The M9 restarts. If its screen stays dark, switch it off and on.");
    } catch (e) {
      log("Reset failed: " + e.message, "err");
      if (!held) await port.close().catch(() => {});
    }
  });
}

// With the box under "What happened" ticked, the port stays open and what the M9 prints is shown.
async function watch() {
  try {
    if (!$("watch").checked) await link.stop();
    else if (port) await lineAt(115200);
  } catch (e) {
    $("watch").checked = false;
    log("The port could not be opened: " + e.message, "err");
    if (/already open/i.test(e.message)) log("Another program or tab holds the port. Close it and try again.", "err");
  }
}

// ---------------------------------------------------------------- flashing

const loaderTerminal = {
  clean() {},
  writeLine(text) {
    if (!/^Writing at /.test(text)) log(text, "dim");
  },
  write() {},
};

// When a build was compiled, from an app description's date and time ("Nov 30 2026", "18:40:13"); 0 when unreadable.
function stamp(head) {
  const text = (from) => new TextDecoder().decode(head.subarray(from, from + 16)).split("\0")[0];
  return Date.parse((text(96) + " " + text(80)).replace(/\s+/g, " ")) || 0;
}

const DOWNGRADE = "An update to an older build keeps stored data that the older build may show wrongly: for example, deleted messages can come back as empty messages. A first install avoids that, but erases everything.";

// The build label the line's builds.json gives for an installed image (by its ELF hash); null when that list does not
// know the image, undefined when the line keeps no such list.
async function knownBuild(elf, of = line) {
  try {
    const response = await fetch(of.dir + "builds.json", { cache: "no-cache" });
    if (!response.ok) return undefined;
    const hit = ((await response.json()).builds || []).find((b) => b.elf === elf);
    return hit ? hit.build : null;
  } catch {
    return undefined;
  }
}

// What the device runs now, read from the head of its app image (ESP-IDF's app description): { version, project,
// stamp, elf }, or null when it cannot be read. Used to tell the visitor, to stop an update across firmware lines, and to
// warn before an update to an older build.
async function installed(loader) {
  try {
    const head = await loader.readFlash(0x10020, 256);
    if (head[0] !== 0x32 || head[1] !== 0x54 || head[2] !== 0xcd || head[3] !== 0xab) return null;
    const text = (from) => new TextDecoder().decode(head.subarray(from, from + 32)).split("\0")[0];
    const elf = Array.from(head.subarray(144, 176), (b) => b.toString(16).padStart(2, "0")).join("");
    return { version: text(16), project: text(48), stamp: stamp(head), elf };
  } catch {
    return null;
  }
}

async function flash(full) {
  const part = full ? firmware.full : firmware.update;
  if (!part) return log("This build has no " + (full ? "first-install" : "update") + " file.", "err");
  const several = config.lines.length > 1;
  if (full && !confirm(`${backedUp ? "" : "No backup of this M9 was made on this page. \"Back up the whole M9\" keeps a way back to what it runs now.\n\n"}A full install erases everything on the M9: settings, channels, keys, and chats.${several ? `\n\nIt installs ${line.title}.` : ""}${line.warning ? "\n\n" + line.warning : ""}\n\nGo on?`)) return;
  if (!full && several && !confirm(`An update is only right when the M9 already runs ${line.title}. Coming from another firmware, use the first install.\n\nUpdate?`)) return;
  if (busy) return;
  setBusy(true);
  let transport = null, writing = false;
  try {
    await chain;
    await link.stop(); // esptool takes the port for itself
    progress("flash-progress", 0, 1, "Downloading " + part.file);
    const response = await fetch(line.dir + part.file, { cache: "no-cache" });
    if (!response.ok) throw new Error(`the firmware file could not be downloaded (${response.status})`);
    const image = new Uint8Array(await response.arrayBuffer());
    if (image.length !== part.bytes || SparkMD5.ArrayBuffer.hash(image.buffer) !== part.md5) throw new Error("the downloaded firmware file is damaged; reload the page and try again");
    // the file must fit its place: an image (it starts with 0xE9) for the start of the memory, or for where the app lies
    if (parseInt(part.offset, 16) !== (full ? 0 : 0x10000) || image[0] !== 0xe9) throw new Error("the firmware file is not what this page expects. Nothing was written.");

    progress("flash-progress", 0, 1, "Connecting to the M9");
    transport = new Transport(port, false);
    const loader = new ESPLoader({ transport, baudrate: FLASH_BAUD, romBaudrate: 115200, terminal: loaderTerminal });
    const intoBootloader = bootloaderReset(port, transport);
    loader.resetConstructors.classicReset = () => intoBootloader;
    await loader.main();
    const chip = firmware.chip || "ESP32-S3";
    if (!loader.chip.CHIP_NAME.includes(chip)) throw new Error(`this is a ${loader.chip.CHIP_NAME}, not the ${chip} of a ${firmware.board || "ThinkNode M9"}. Nothing was written.`);
    const before = await installed(loader);
    const was = before ? await knownBuild(before.elf) : undefined;
    if (before) log(`The M9 was running ${was ? "build " + was : before.version || "an unnamed build"}.`, "dim");
    // an update only keeps what the same JinxMesh left: a build that another line's list knows needs the first install
    if (!full && before && !was) {
      for (const other of config.lines) {
        if (other === line) continue;
        const theirs = await knownBuild(before.elf, other);
        if (theirs) throw new Error(`the M9 runs ${other.title || other.id} (build ${theirs}), and an update to ${line.title || line.id} would not keep anything useful. Use the first install. Nothing was written.`);
      }
    }
    if (!full && before && firmware.project && before.project && before.project !== firmware.project)
      throw new Error(`the M9 runs other firmware (${before.project}), so an update would not keep anything useful. Use the first install. Nothing was written.`);
    // an image is a 24-byte header, an 8-byte segment header, then the app description; a factory image holds the app at 0x10000
    const at = full ? 0x10020 : 0x20;
    const offered = stamp(image.subarray(at, at + 256));
    // older than what the M9 runs? Sure when the line's list knows the installed build; otherwise by compile time
    let newer = "";
    if (!full && was && firmware.build && was > firmware.build) newer = `build ${was}, newer than build ${firmware.build} offered here`;
    else if (!full && !was && before && before.stamp && offered && before.stamp > offered) {
      const when = (t) => new Date(t).toLocaleString(undefined, { dateStyle: "medium", timeStyle: "short" });
      newer = `a build compiled ${when(before.stamp)}, newer than the one offered here (compiled ${when(offered)})`;
    }
    if (newer) {
      log(`The M9 runs ${newer}.`, "err");
      if (!confirm(`The M9 runs ${newer}.\n\n${line.downgrade || DOWNGRADE}\n\nInstall the older build anyway?`)) {
        await loader.after("hard_reset");
        throw new Error("stopped at your request. Nothing was written; the M9 restarts with what it had.");
      }
    } else if (!full && before && was === null)
      log("This site's list of builds does not know the build on the M9. If it is newer than the one offered here, this update is a step back.", "dim");
    const started = performance.now();
    writing = true;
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
    writing = false;
    await loader.after("hard_reset");
    progress("flash-progress", 1, 1, "Done");
    log(`Wrote and verified ${size(image.length)} in ${duration((performance.now() - started) / 1000)}. The M9 restarts.`, "ok");
    log(full ? line.afterFull || "Next: set your region under Settings, Radio, Region." : line.afterUpdate || "Your settings, channels, and chats were kept.", "ok");
    log("If the screen stays dark although the M9 runs, switch it off and on: that has been seen after a restart over the cable.");
  } catch (e) {
    progress("flash-progress", 0, 1, "Failed");
    log("Flashing failed: " + e.message, "err");
    // a write that stopped midway leaves no firmware that starts; the chip's own loader is not touched, so the way back is to write again
    if (writing)
      log(full ? "The install did not finish, so the M9 may be erased and hold no firmware that starts. It is not harmed: connect it again and run the first install again."
               : "The update did not finish, so the M9 may not start. It is not harmed and its settings were not touched: connect it again and run the update again.", "err");
    if (/connect|stream stopped|timeout/i.test(e.message)) log('Unplug the cable, plug it in again, press "Choose another port" to pick it anew, and try right away. Use a port on the computer itself, not a hub.', "err");
    if (/already open/i.test(e.message)) log("Another program or tab holds the port. Close it and try again.", "err");
  } finally {
    await transport?.disconnect().catch(() => {});
    await watch(); // the start of the new firmware, when its console is shown
    setBusy(false);
  }
}

// ---------------------------------------------------------------- backup and restore
// What the M9 holds, saved to a file on this computer before anything is installed, and written back later.
// "The whole M9" is its entire flash memory: firmware, settings, keys, and chats, whatever firmware it runs, so
// it brings the device back exactly. "The settings" are the data partitions alone (the partition table says
// where they are): smaller and quicker, and right for the same firmware with the same layout.
// A backup holds the device's keys. It is made in the browser and goes nowhere but the file.

const BACKUP_BAUD = 921600;
const BACKUP_BLOCK = 1 << 18; // read this much at a time, so that a slip costs little and the progress moves
const SETTINGS_MARK = "JXBK1\n";
let restoreWriting = false; // the restore reached the point of writing to the M9
let backedUp = false; // a backup of the M9 was saved since the page was opened

// Into the bootloader of the chip. RTS holds the chip in reset, DTR pulls the pin that asks for the bootloader, and
// asserting both does neither: letting go of the one and pulling the other must come close together. How close they
// get depends on the computer, so it is done over and over, in the ways that differ, until the chip says it waits.
function bootloaderReset(port, transport) {
  const both = (dtr, rts) => port.setSignals({ dataTerminalReady: dtr, requestToSend: rts });
  const ways = [
    () => both(true, false),
    async () => { const first = port.setSignals({ requestToSend: false }); await port.setSignals({ dataTerminalReady: true }); await first; },
    async () => { const first = port.setSignals({ dataTerminalReady: true }); await port.setSignals({ requestToSend: false }); await first; },
  ];
  let asked = 0; // the library asks again when it got no answer: a long try the first time, short ones after it
  return {
    async reset() {
      for (let n = 0, most = asked++ ? 3 : 15; n < most; n++) {
        transport.flushInput();
        await both(false, true);
        await sleep(n % 2 ? 250 : 100);
        await ways[n % ways.length]();
        await sleep(n < 9 ? 120 : 500);
        await both(false, false);
        await sleep(80);
        const said = String.fromCharCode(...transport.peek());
        if (said.includes("waiting for download")) {
          return;
        }
      }
    },
  };
}

// One job with the chip's boot loader at the given speed; the M9 restarts afterwards.
async function withLoader(baud, bar, what, work) {
  if (busy || !port) return undefined;
  setBusy(true);
  let transport = null, loader = null;
  restoreWriting = false;
  try {
    await chain;
    await link.stop(); // esptool takes the port for itself
    progress(bar, 0, 1, "Connecting to the M9");
    transport = new Transport(port, false);
    loader = new ESPLoader({ transport, baudrate: baud, romBaudrate: 115200, terminal: loaderTerminal });
    const intoBootloader = bootloaderReset(port, transport);
    loader.resetConstructors.classicReset = () => intoBootloader;
    await loader.main();
    const chip = firmware?.chip || "ESP32-S3";
    if (!loader.chip.CHIP_NAME.includes(chip)) throw new Error(`this is a ${loader.chip.CHIP_NAME}, not the ${chip} of a ThinkNode M9. Nothing was done.`);
    return await work(loader);
  } catch (e) {
    progress(bar, 0, 1, "Failed");
    log(`${what} failed: ${e.message}`, "err");
    // a write that stopped midway can leave the M9 without firmware or settings that start; writing the same backup again is safe
    if (restoreWriting)
      log("The restore did not finish, so the M9 may not start, or may hold part of the old and part of the restored data. It is not harmed, and the chip's own loader is not touched: connect it again and run the restore again with the same file.", "err");
    if (/connect|stream stopped|timeout/i.test(e.message)) log('Unplug the cable, plug it in again, press "Choose another port" to pick it anew, and try right away.', "err");
    if (/already open/i.test(e.message)) log("Another program or tab holds the port. Close it and try again.", "err");
    return undefined;
  } finally {
    await loader?.after("hard_reset").catch(() => {});
    await transport?.disconnect().catch(() => {});
    await watch();
    setBusy(false);
  }
}

// how large the flash chip is, from its id: the third byte is the size as a power of two
async function flashBytes(loader) {
  const id = await loader.readFlashId();
  const power = (id >> 16) & 0xff;
  if (power < 20 || power > 28) throw new Error("the size of the M9's memory could not be read");
  return 2 ** power;
}

// Reads a stretch of the flash in blocks and checks it against the checksum the chip computes itself.
async function readRegion(loader, from, bytes, onBytes) {
  const blocks = [];
  const sum = new SparkMD5.ArrayBuffer();
  for (let at = 0; at < bytes; at += BACKUP_BLOCK) {
    const length = Math.min(BACKUP_BLOCK, bytes - at);
    const block = await loader.readFlash(from + at, length, (_packet, got) => onBytes(at + got));
    if (block.length !== length) throw new Error("the M9 sent less than was asked for");
    blocks.push(block);
    sum.append(block.slice().buffer);
  }
  if ((await loader.flashMd5sum(from, bytes)) !== sum.end()) throw new Error("what was read differs from what the M9 holds; try again");
  return blocks;
}

// the data partitions of the device: its settings in the wide sense (NVS, and the file system with the configuration)
async function settingsParts(loader) {
  const table = await loader.readFlash(0x8000, 0xc00);
  const flash = await flashBytes(loader);
  const parts = [];
  for (let at = 0; at + 32 <= table.length && table[at] === 0xaa && table[at + 1] === 0x50; at += 32) {
    const view = new DataView(table.buffer, table.byteOffset + at, 32);
    const type = table[at + 2], subtype = table[at + 3];
    const label = new TextDecoder().decode(table.subarray(at + 12, at + 28)).split("\0")[0];
    // data partitions: NVS (2), and the file systems FAT (0x81), SPIFFS (0x82) and LittleFS (0x83)
    if (type === 1 && [0x02, 0x81, 0x82, 0x83].includes(subtype)) parts.push({ label, offset: view.getUint32(4, true), size: view.getUint32(8, true) });
  }
  if (!parts.length) throw new Error("no partition with settings was found on the M9");
  // a damaged table can name a partition far beyond the memory; reading that would never end
  if (parts.some((p) => p.offset + p.size > flash)) throw new Error("the M9's partition table names a partition beyond the end of its memory; it is damaged");
  return parts;
}

function saveBlob(name, parts) {
  const url = URL.createObjectURL(new Blob(parts, { type: "application/octet-stream" }));
  const a = document.createElement("a");
  a.href = url;
  a.download = name;
  document.body.append(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 60000);
}

async function backup(settingsOnly) {
  const started = performance.now();
  const saved = await withLoader(BACKUP_BAUD, "backup-progress", "The backup", async (loader) => {
    const mac = (await loader.chip.readMac(loader)).replace(/[^0-9a-f]/gi, "").toLowerCase();
    const day = new Date().toISOString().slice(0, 10);
    const regions = settingsOnly ? await settingsParts(loader) : [{ label: "all", offset: 0, size: await flashBytes(loader) }];
    const all = regions.reduce((sum, r) => sum + r.size, 0);
    const out = [];
    let before = 0;
    for (const region of regions) {
      const blocks = await readRegion(loader, region.offset, region.size, (got) => {
        const rate = ((before + got) * 1000) / Math.max(performance.now() - started, 1);
        progress("backup-progress", before + got, all, `Reading ${size(before + got)} of ${size(all)}, about ${duration((all - before - got) / Math.max(rate, 1))} left`);
      });
      out.push(...blocks);
      before += region.size;
    }
    if (settingsOnly) {
      const head = JSON.stringify({ made: day, device: mac, parts: regions });
      out.unshift(new TextEncoder().encode(SETTINGS_MARK + head + "\n"));
    }
    const name = `m9-${settingsOnly ? "settings" : "backup"}-${mac.slice(-6)}-${day}.bin`;
    saveBlob(name, out);
    progress("backup-progress", 1, 1, "Done");
    return name;
  });
  if (!saved) return;
  backedUp = true;
  log(`Saved ${saved} to this computer's downloads in ${duration((performance.now() - started) / 1000)}, checked against the M9. The M9 restarts.`, "ok");
  log(settingsOnly ? "It holds the M9's settings, keys, and chats. Restore it onto the same firmware it was made with."
                   : "It holds everything on the M9, keys included, and brings the M9 back to exactly this state. Keep the file to yourself.", "ok");
}

// reads the first bytes of a file to say what kind of backup it is
async function backupKind(file) {
  const head = new Uint8Array(await file.slice(0, 4096).arrayBuffer());
  const text = new TextDecoder().decode(head);
  if (text.startsWith(SETTINGS_MARK)) {
    const end = text.indexOf("\n", SETTINGS_MARK.length);
    if (end < 0) throw new Error("the settings backup is damaged");
    const info = JSON.parse(text.slice(SETTINGS_MARK.length, end));
    return { settings: true, info, start: new TextEncoder().encode(text.slice(0, end + 1)).length };
  }
  if (head[0] === 0xe9 && file.size >= 1 << 20 && (file.size & (file.size - 1)) === 0) return { settings: false };
  throw new Error("this file is not a backup made on this page");
}

async function restore(file) {
  let kind;
  try {
    kind = await backupKind(file);
  } catch (e) {
    return log("Restore: " + e.message, "err");
  }
  const question = kind.settings
    ? `Restore the settings backup of ${kind.info.made}?\n\nThe settings, keys, and chats on the M9 are replaced by those of the backup. The firmware stays. Do this only on the firmware the backup was made with.`
    : `Restore the whole M9 from ${file.name}?\n\nEverything on the M9 is replaced: firmware, settings, keys, and chats.`;
  if (!confirm(question)) return undefined;
  const started = performance.now();
  const done = await withLoader(FLASH_BAUD, "backup-progress", "The restore", async (loader) => {
    const data = new Uint8Array(await file.arrayBuffer());
    let files;
    if (kind.settings) {
      // every part must lie where the M9 has a partition of that name and size, or the backup is from another layout
      const there = await settingsParts(loader);
      let at = kind.start;
      files = kind.info.parts.map((part) => {
        if (!there.some((t) => t.label === part.label && t.offset === part.offset && t.size === part.size))
          throw new Error(`the M9's memory is laid out differently from when the backup was made (${part.label}). Nothing was written. A backup of the whole M9 is the way back from another firmware.`);
        const piece = data.subarray(at, at + part.size);
        at += part.size;
        if (piece.length !== part.size) throw new Error("the settings backup is cut short. Nothing was written.");
        return { data: piece, address: part.offset };
      });
    } else {
      if (data.length !== (await flashBytes(loader))) throw new Error("the backup is not the size of this M9's memory. Nothing was written.");
      files = [{ data, address: 0 }];
    }
    const total = files.reduce((sum, f) => sum + f.data.length, 0);
    let before = 0, last = -1;
    restoreWriting = true;
    await loader.writeFlash({
      fileArray: files,
      flashMode: "keep",
      flashFreq: "keep",
      flashSize: "keep",
      eraseAll: false,
      compress: true,
      reportProgress(index, written, of) {
        if (index !== last) (before += last >= 0 ? files[last].data.length : 0), (last = index);
        const here = before + (files[index].data.length * written) / Math.max(of, 1);
        progress("backup-progress", here, total, `Writing ${Math.round((100 * here) / total)}%`);
      },
      calculateMD5Hash: (bytes) => SparkMD5.ArrayBuffer.hash(bytes.slice().buffer),
    });
    progress("backup-progress", 1, 1, "Done");
    return true;
  });
  if (done) {
    log(`Restored ${file.name} in ${duration((performance.now() - started) / 1000)}, verified by the M9. The M9 restarts.`, "ok");
    log("If the screen stays dark although the M9 runs, switch it off and on.");
  }
  return done;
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

// ---------------------------------------------------------------- the pieces of a map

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
    if (got > piece.bytes) {
      // more than the list says: not this file, and it is not kept
      await reader.cancel().catch(() => {});
      throw new Error(`${piece.file} arrived damaged; try again`);
    }
    onBytes(got);
  }
  const blob = new Blob(chunks);
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", await blob.arrayBuffer()));
  const hex = [...digest].map((b) => b.toString(16).padStart(2, "0")).join("");
  if (blob.size !== piece.bytes || hex !== piece.sha256) throw new Error(`${piece.file} arrived damaged; try again`);
  return blob;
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
// During a file job (frames set) what comes is kept for take(); otherwise it is text of the console, for print().
class Line {
  constructor() {
    this.buffer = new Uint8Array(0);
    this.sequence = 0;
    this.wake = null;
    this.open = false;
    this.baud = 0;
    this.frames = false;
    this.print = null;
  }

  async start(baud) {
    const mine = port;
    await mine.open({ baudRate: baud, bufferSize: 65536 });
    this.port = mine;
    this.open = true;
    this.baud = baud;
    this.writer = mine.writable.getWriter();
    this.done = (async () => {
      while (this.open && mine.readable) {
        this.reader = mine.readable.getReader();
        try {
          for (;;) {
            const { value, done } = await this.reader.read();
            if (done) break;
            if (this.frames) {
              this.buffer = joined(this.buffer, value);
              this.wake?.();
            } else this.print?.(value);
          }
        } catch {
          // framing and overrun errors are recoverable: the loop takes a new reader
        } finally {
          this.reader.releaseLock();
        }
      }
      if (this.open) {
        // the port went away under the reader: unplugged
        this.open = false;
        try {
          this.writer.releaseLock();
          await mine.close();
        } catch {
          // already gone
        }
      }
    })();
  }

  async stop() {
    if (!this.open) return;
    this.open = false;
    await this.reader?.cancel().catch(() => {});
    await this.done;
    try {
      this.writer.releaseLock();
    } catch {
      // released already
    }
    await this.port.close().catch(() => {});
    this.buffer = new Uint8Array(0);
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

// One link for the page. It stays open after a job, as the firmware's console is used to: flashing closes it.
const link = new Line();
{
  // the console as lines of text, without its colour codes
  const decoder = new TextDecoder();
  let rest = "";
  link.print = (bytes) => {
    if (!$("watch").checked) return;
    const lines = (rest + decoder.decode(bytes, { stream: true })).split("\n");
    rest = lines.pop().slice(-2000);
    for (const text of lines) {
      const clean = text.replace(/\x1b\[[0-9;]*[A-Za-z]/g, "").replace(/[\x00-\x08\x0b-\x1f\x7f]/g, "").trimEnd();
      if (clean) log(clean, "dev");
    }
  };
}

async function lineAt(baud) {
  if (link.open && link.baud !== baud) await link.stop();
  if (!link.open) await link.start(baud);
}

// One job on the file transfer of the firmware: work(link). fast: at the higher speed, for a whole file.
async function withFiles(work, fast = false) {
  if (!port) throw new Error("connect the M9 first, in step 1");
  await lineAt(115200);
  link.buffer = new Uint8Array(0);
  link.frames = true;
  let fastNow = false;
  try {
    if (!(await link.hello())) throw new Error("the M9 does not answer the file transfer. It needs to be running JinxMesh, with no other program on the port.");
    if (fast) {
      await link.ask(FILES.BAUD, le(FILE_BAUD, 4));
      fastNow = true;
      await sleep(200);
      await lineAt(FILE_BAUD);
      link.frames = true;
      await link.ask(FILES.STAT, new TextEncoder().encode("/"));
    }
    return await work(link);
  } finally {
    if (link.open) await link.ask(FILES.EXIT, undefined, 2000, 2).catch(() => {}); // the device also goes back by itself after 30 s of silence
    link.frames = false;
    if (fastNow) {
      await sleep(300);
      await lineAt(115200).catch((e) => log(e.message, "err"));
    }
  }
}

// Copies one file to the card in the device and compares it there. A broken transfer goes on where it stopped,
// unless `resume` is false: a file made anew each time (the list of regions, a map part) must not be joined to
// the start of an earlier, different one.
async function sendFile(line, blob, path, onProgress, resume = true) {
  const text = new TextEncoder();
  const begun = await line.ask(FILES.BEGIN, joined(le(blob.size, 8), Uint8Array.of(resume ? 1 : 0), text.encode(path)), 10000);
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
  await job(async () => {
    let before = 0;
    try {
      await withFiles(async (line) => {
        for (const { map, piece } of list) {
          const blob = await fetchPiece(map, piece, (got) => progress("map-progress", before, all, `Downloading ${piece.file}: ${size(got)} of ${size(piece.bytes)}`));
          await sendFile(line, blob, `/maps/${map.folder}/${piece.file}`, (done, rate) =>
            progress("map-progress", before + done, all, `${piece.file}: ${size(done)} of ${size(piece.bytes)}, about ${duration((all - before - done) / Math.max(rate, 1))} left`));
          before += piece.bytes;
          log(`${piece.file} is on the card and was compared.`, "ok");
        }
      }, true);
      progress("map-progress", 1, 1, "Done");
      log("On the M9: Map, hold OK, Map style, then pick state or province.");
    } catch (e) {
      progress("map-progress", before, all, "Stopped");
      log("The transfer stopped: " + e.message, "err");
      log("Start it again to go on where it stopped.", "err");
    }
  });
}

// ---------------------------------------------------------------- files on the card, over the cable

function filePathFor(kind, name) {
  if (kind === "roads") return "/geo/roads.bin";
  if (kind === "towns") return "/geo/towns.bin";
  const clean = name.replace(/[^A-Za-z0-9._-]/g, "_");
  if (kind === "map") {
    const style = clean.replace(/\.pmtiles$/i, "");
    return `/maps/${style}/${style}.pmtiles`;
  }
  if (kind === "piece") return "/maps/state/" + clean;
  if (kind === "plugin") return "/plugins/" + clean.toLowerCase();
  if (kind === "tune") return "/tones/" + clean;
  return "/" + clean;
}

function fileKindOf(name) {
  if (/\.lua$/i.test(name)) return "plugin";
  if (/\.rtttl$/i.test(name)) return "tune";
  if (/\.pmtiles$/i.test(name)) return "map";
  if (/\.jmv$/i.test(name)) return "piece";
  if (/road/i.test(name)) return "roads";
  if (/town/i.test(name)) return "towns";
  return "other";
}

// A path the card takes: from the root, no way up out of a folder, nothing unprintable.
function cardPathOk(path) {
  return /^\/[^\x00-\x1f\x7f\\]{1,200}$/.test(path) && !path.split("/").includes("..") && !path.endsWith("/");
}

// Sends a file (or a Blob with a name) to the card, with the bar and the line of text showing how far it is.
function runSend(blob, name, path) {
  if (!cardPathOk(path)) {
    $("filestate").textContent = "That is no path for the card: it starts with / and names a file, like /geo/roads.bin.";
    return Promise.resolve();
  }
  return job(async () => {
    const state = $("filestate");
    log(`Sending ${name} (${size(blob.size)}) to ${path} on the card.`);
    progress("file-progress", 0, 1, "Asking the M9");
    try {
      await withFiles((line) => sendFile(line, blob, path, (done, rate) =>
        progress("file-progress", done, blob.size, `${size(done)} of ${size(blob.size)}, ${Math.round(rate / 1000)} kB/s, about ${duration((blob.size - done) / Math.max(rate, 1))} left. Keep this tab in front.`)), true);
      progress("file-progress", 1, 1, "Done");
      state.textContent = `${name} is on the card as ${path}, and compared: the same.`;
      log(`${path} is on the card and was compared.`, "ok");
    } catch (e) {
      progress("file-progress", 0, 1, "Stopped");
      state.textContent = `Failed: ${e.message}. Send it again to go on where it stopped.`;
      log(`Sending ${name} failed: ${e.message}`, "err");
    }
  });
}

// Data files this site has ready (the list flasher.json names as "data"): fetched here, then sent like any other file.
let serverFiles = [];
let serverBase = "";

async function loadServerFiles() {
  if (!config.data) return;
  try {
    const at = new URL(config.data, location.href);
    const read = await (await fetch(at, { cache: "no-cache" })).json();
    const list = (Array.isArray(read) ? read : read.files || []).filter((e) => e.file && e.bytes > 0 && cardPathOk(String(e.path)));
    if (!list.length) return;
    serverFiles = list;
    serverBase = at;
    for (const [i, entry] of list.entries()) {
      const option = document.createElement("option");
      option.value = i;
      option.textContent = `${entry.name || entry.file} (${size(entry.bytes)}, to ${entry.path}, about ${duration(entry.bytes / 58000)})`;
      $("serverfile").append(option);
    }
    $("data-row").hidden = false;
  } catch {
    // no list: the row stays hidden
  }
  refresh();
}

async function sendServerFile() {
  const entry = serverFiles[$("serverfile").value], state = $("filestate");
  if (!entry || busy) return;
  let blob = null;
  await job(async () => {
    try {
      const response = await fetch(new URL(entry.file, serverBase));
      if (!response.ok) throw new Error(`the site answered ${response.status}`);
      const reader = response.body.getReader();
      const chunks = [];
      for (let got = 0; ; ) {
        const { value, done } = await reader.read();
        if (done) break;
        chunks.push(value);
        got += value.length;
        if (got > entry.bytes) {
          // more than the list says: not this file, and it is not kept
          await reader.cancel().catch(() => {});
          throw new Error(`${entry.file} is larger than the ${entry.bytes} bytes the list gives`);
        }
        progress("file-progress", got, entry.bytes, `Downloading ${entry.file}: ${size(got)} of ${size(entry.bytes)}`);
      }
      const whole = new Blob(chunks);
      if (whole.size !== entry.bytes) throw new Error(`${entry.file} came incomplete (${whole.size} of ${entry.bytes} bytes)`);
      if (entry.sha256) {
        const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", await whole.arrayBuffer()));
        if ([...digest].map((b) => b.toString(16).padStart(2, "0")).join("") !== entry.sha256) throw new Error(`${entry.file} arrived damaged; try again`);
      }
      blob = whole;
    } catch (e) {
      progress("file-progress", 0, 1, "Stopped");
      state.textContent = `Failed: ${e.message}`;
      log(`Fetching ${entry.file} failed: ${e.message}`, "err");
    }
  });
  if (blob) await runSend(blob, entry.file, entry.path);
}

// What is on the card: a folder as a list, folders entered, files saved here or deleted.

let cardPath = "/";

function cardJob(what, work) {
  if (!port || busy) return Promise.resolve();
  return job(() =>
    withFiles(work).catch((e) => {
      log(`${what} failed: ${e.message}`, "err");
      $("cardstate").textContent = `Failed: ${e.message}`;
    }));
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

// A file of the card, read block by block. Tunes are small; a log to keep (limit given) may be up to 64 MB.
async function readFile(line, path, limit = 1 << 20, onProgress = null) {
  const parts = [];
  let length = 0;
  for (;;) {
    const answer = await line.ask(FILES.READ, joined(le(length, 8), new TextEncoder().encode(path)), 10000, 3);
    if (!answer.payload.length) return joined(...parts);
    parts.push(answer.payload);
    length += answer.payload.length;
    if (onProgress) onProgress(length);
    if (length > Math.max(limit, 1 << 20) + 4096 || length > 64 << 20) throw new Error("that file is too large to read here");
  }
}

function showCard(path, entries) {
  cardPath = path;
  $("cardpath").textContent = path;
  $("cardstate").textContent = "";
  const list = $("cardlist");
  list.replaceChildren();
  const join = (name) => (path === "/" ? "" : path) + "/" + name.replace(/^.*\//, "");
  const sorted = entries.filter((e) => !e.more).sort((a, b) => !!b.folder - !!a.folder || a.name.localeCompare(b.name));
  for (const entry of sorted) {
    const row = document.createElement("div");
    row.className = "row";
    const full = join(entry.name), short = entry.name.replace(/^.*\//, "");
    row.append(span("name", short + (entry.folder ? "/" : "")), span("detail", entry.folder ? "folder" : size(entry.size)), span("grow", ""));
    if (entry.folder) row.append(button("Open", () => openCard(full)));
    else
      row.append(button("Save here", () =>
        cardJob("Saving", async (line) => {
          $("cardstate").textContent = `Reading ${full} ...`;
          const bytes = await readFile(line, full, entry.size, (done) => {
            $("cardstate").textContent = `Reading ${full}: ${size(done)} of ${size(entry.size)}`;
          });
          saveHere(short, bytes);
          log(`Saved ${full} from the M9: ${bytes.length.toLocaleString()} bytes.`, "ok");
          $("cardstate").textContent = `Saved ${full} to this computer's downloads.`;
        })));
    row.append(button("Delete", async () => {
      if (!confirm(`Delete ${full} from the card?${entry.folder ? " (a folder has to be empty)" : ""}`)) return;
      await cardJob("Deleting", async (line) => {
        await line.ask(FILES.DELETE, new TextEncoder().encode(full), 20000, 2);
        log(`Deleted ${full} on the M9.`);
        showCard(path, await listFolder(line, path));
      });
    }));
    list.append(row);
  }
  if (!sorted.length) list.append(span("empty", "Nothing in this folder."));
  if (entries.some((e) => e.more)) list.append(span("detail", "There are more files than fit in one answer."));
}

function openCard(path) {
  return cardJob("Reading the card", async (line) => showCard(path, await listFolder(line, path)));
}

// ---------------------------------------------------------------- tunes
// An editor for RTTTL text, a player with the sound of a piezo, and the way to the device.

const TUNE_NOTES = ["c", "c#", "d", "d#", "e", "f", "f#", "g", "g#", "a", "a#", "b"];

// "name:d=4,o=5,b=120:8c6,p,2a#." as { name, notes: [{ hz (0: pause), ms }] }; throws with what is wrong
function parseTune(text) {
  const parts = text.replace(/\s+/g, "").split(":");
  if (parts.length !== 3) throw new Error("a tune has three parts: name, settings, notes, with a colon between");
  let length = 4, octave = 6, tempo = 63;
  for (const setting of parts[1].toLowerCase().split(",").filter(Boolean)) {
    const [key, value] = setting.split("=");
    const number = parseInt(value, 10);
    if (!(number > 0)) throw new Error(`setting ${setting} has no number`);
    if (key === "d") length = number;
    else if (key === "o") octave = number;
    else if (key === "b") tempo = number;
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
      const letter = m[2] === "h" ? "b" : m[2];
      const index = TUNE_NOTES.indexOf(letter + m[3]);
      if (index < 0) throw new Error(`"${token}" is no note`);
      const scale = m[5] ? parseInt(m[5], 10) : octave;
      hz = 440 * 2 ** ((index - 9) / 12 + (scale - 4)); // a4 is 440 Hz
    }
    notes.push({ hz, ms });
  }
  if (!notes.length) throw new Error("no notes yet");
  return { name: parts[0], notes };
}

// One audio context for the page: a browser allows only a few, and one that was just closed still counts
// for a moment, so a new one for every note left some notes silent.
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
  oscillator.type = "square"; // what a piezo driven by a pin gives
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

function setTune(notes) {
  $("tunetext").value = tuneHeader() + notes;
  tuneChanged();
}

// what the text is, under it: how long, or what is wrong
function tuneChanged() {
  const text = $("tunetext").value.replace(/\s+/g, "");
  let note = "";
  try {
    const { notes } = parseTune(text);
    const seconds = notes.reduce((sum, n) => sum + n.ms, 0) / 1000;
    note = `${notes.length} notes · ${seconds.toFixed(1)} s · ${text.length} characters`;
    if (text.length > 399) note += " · too long, 399 at most";
    else if (text.length > 230) note += ' · too long for "Notification tone" (230), fine for the others';
  } catch (e) {
    note = e.message;
  }
  $("tunestate").textContent = note;
}

let liveStopped = false;

// every note is written out with its length and octave, so that the text reads the same whatever its settings say
function addNote(note, octave) {
  const token = `${$("tunelength").value}${note}${$("tunedotted").checked ? "." : ""}${note === "p" ? "" : octave}`;
  const notes = tuneNotes();
  setTune(notes ? `${notes},${token}` : token);
  // hear what was pressed: here, and on the device's own buzzer when that is asked for
  const single = `n:d=4,o=5,b=${parseInt($("tunetempo").value, 10) || 160}:${token}`;
  try {
    playTuneHere(single, 180); // long enough to hear, however short the note is
  } catch {
    // no sound, the note is still added
  }
  if ($("tunelive").checked && note !== "p" && port && !busy) {
    // one after the other: the device's console takes one request at a time
    liveStopped = false;
    chain = chain
      .then(() => (busy || liveStopped || !port ? null : withFiles((line) => line.ask(FILES.TONE, new TextEncoder().encode(single), 2000, 1))))
      .catch((e) => {
        liveStopped = true; // the notes still waiting are dropped
        $("tunelive").checked = false;
        log(`Sounding notes on the M9 stopped: ${e.message}`, "err");
      });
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

function tuneJob(what, work) {
  const text = $("tunetext").value.replace(/\s+/g, "");
  try {
    parseTune(text);
    if (text.length > 399) throw new Error("the tune is too long, 399 characters at most");
  } catch (e) {
    $("tunestate").textContent = `Failed: ${e.message}`;
    return Promise.resolve();
  }
  return job(async () => {
    try {
      $("tunestate").textContent = await withFiles((line) => work(line, text));
    } catch (e) {
      log(`${what} failed: ${e.message}`, "err");
      $("tunestate").textContent = `Failed: ${e.message}`;
    }
  });
}

function showTunes(entries) {
  const list = $("tunelist");
  list.replaceChildren();
  const tunes = entries.filter((e) => !e.folder && !e.more && /\.rtttl$/i.test(e.name)).sort((a, b) => a.name.localeCompare(b.name));
  for (const entry of tunes) {
    const name = entry.name.replace(/^.*\//, "");
    const path = `/tones/${name}`;
    const row = document.createElement("div");
    row.className = "row";
    row.append(
      span("name", name.replace(/\.rtttl$/i, "")),
      span("grow", ""),
      button("Load", () => cardJob("Reading the tune", async (line) => loadTune(new TextDecoder().decode(await readFile(line, path))))),
      button("Delete", async () => {
        if (!confirm(`Delete the tune ${name} from the M9?`)) return;
        await cardJob("Deleting the tune", async (line) => {
          await line.ask(FILES.DELETE, new TextEncoder().encode(path), 20000, 2);
          showTunes(await listFolder(line, "/tones"));
        });
      }),
    );
    list.append(row);
  }
  if (!tunes.length) list.append(span("empty", "No tunes of your own on the M9 yet."));
}

function setupTunes() {
  // The notes as a scale: a row for each octave RTTTL has (4 to 7), the twelve notes from C to B in it.
  const scale = $("scale");
  scale.append(span("octave", ""));
  for (const note of TUNE_NOTES) scale.append(span("head", note.toUpperCase()));
  for (let octave = 4; octave <= 7; octave++) {
    scale.append(span("octave", `Octave ${octave}`));
    for (const note of TUNE_NOTES) {
      const key = document.createElement("button");
      key.textContent = `${note.toUpperCase()}${octave}`;
      if (note.endsWith("#")) key.className = "sharp";
      key.onclick = () => addNote(note, octave);
      scale.append(key);
    }
  }
  $("tunepause").onclick = () => addNote("p", 0);
  $("tuneundo").onclick = () => setTune(tuneNotes().split(",").slice(0, -1).join(","));
  $("tuneclear").onclick = () => setTune("");
  $("tunelength").onchange = () => setTune(tuneNotes());
  // the name and the tempo are part of the text: changing them rewrites its first two parts
  $("tunename").oninput = $("tunetempo").oninput = () => setTune(tuneNotes());
  $("tunetext").oninput = tuneChanged;
  $("tuneplay").onclick = () => {
    try {
      playTuneHere($("tunetext").value);
    } catch (e) {
      $("tunestate").textContent = e.message;
    }
  };
  $("tunestop").onclick = stopTune;
  $("tunedevice").onclick = () =>
    tuneJob("Playing on the M9", async (line, text) => {
      const answer = await line.ask(FILES.TONE, new TextEncoder().encode(text), 3000, 2);
      return answer.payload[0] ? "The M9 plays it." : "No sound: sound is switched off on the M9 (Settings, Sounds).";
    });
  $("tunesave").onclick = () =>
    tuneJob("Saving the tune", async (line, text) => {
      const name = text.slice(0, text.indexOf(":")).replace(/[^A-Za-z0-9_-]/g, "") || "tune";
      const path = `/tones/${name}.rtttl`;
      const data = new TextEncoder().encode(text);
      await line.ask(FILES.BEGIN, joined(le(data.length, 8), Uint8Array.of(0), new TextEncoder().encode(path)), 10000);
      await line.ask(FILES.DATA, joined(le(0, 8), data), 5000);
      await line.ask(FILES.END, undefined, 20000);
      log(`Saved ${path} on the M9.`, "ok");
      showTunes(await listFolder(line, "/tones").catch(() => []));
      return `Saved as ${path}. Pick it on the M9 in Settings, Sounds.`;
    });
  $("tunerefresh").onclick = () => cardJob("Reading the tunes", async (line) => showTunes(await listFolder(line, "/tones").catch(() => [])));
  $("tunebuiltin").onchange = () => {
    if ($("tunebuiltin").value) loadTune($("tunebuiltin").value);
    $("tunebuiltin").selectedIndex = 0;
  };
  // the tunes the firmware comes with, as a start
  fetch("ringtones.json")
    .then((r) => r.json())
    .then((tones) => {
      for (const tone of tones) {
        const option = document.createElement("option");
        option.textContent = tone.name;
        option.value = tone.rtttl;
        $("tunebuiltin").append(option);
      }
    })
    .catch(() => {});
  setTune("8c6,8e6,8g6,4c7");
}

// ---------------------------------------------------------------- logs and routes over Bluetooth
// The read-only file service of the JinxMesh firmware (src/jinx/JinxBle.cpp on the firmware branch): one write
// (where to start, the path) and one read (0, where it starts, the bytes; or 1 and a text) per piece.

const BLE = {
  MESH: "6ba1b218-15a8-461f-9fa8-5dcae273eafd", // what the device advertises
  SERVICE: "9971f534-e514-4da7-81ce-e011c4e47254",
  FILES: "c4f2a44c-dece-403d-851b-8f4ee0c4b4ad",
  OFFER: "9c6efe0e-fe07-414d-9ee1-e7b101e01d9f", // notifies: the path of a file the device wants to send
  INBOX: "5d0b7c7e-2f0a-4c55-9d53-6a0c1f1b7e21", // takes a line of text for the screen: a destination, the stops of a route
};
let bleFiles = null; // the characteristic while connected
let bleInbox = null; // where destinations go; null with firmware that has none
let bleBusy = false;
let blePath = "/apps/wardrive";

async function blePiece(path, offset) {
  for (let tries = 0; ; tries++) {
    try {
      await bleFiles.writeValueWithResponse(joined(le(offset, 4), new TextEncoder().encode(path)));
      const view = await bleFiles.readValue();
      const bytes = new Uint8Array(view.buffer, view.byteOffset, view.byteLength);
      if (!bytes.length) throw new Error("an empty answer");
      if (bytes[0] !== 0) throw Object.assign(new Error(new TextDecoder().decode(bytes.subarray(1))), { final: true });
      if (bytes.length < 5 || new DataView(bytes.buffer, bytes.byteOffset + 1, 4).getUint32(0, true) !== offset) throw new Error("an answer out of step");
      return bytes.slice(5);
    } catch (e) {
      if (e.final || tries >= 3 || !bleFiles || !bleFiles.service.device.gatt.connected) throw e;
      await sleep(200);
    }
  }
}

async function bleRead(path, onProgress = null) {
  const parts = [];
  let length = 0;
  for (;;) {
    const piece = await blePiece(path, length);
    if (!piece.length) return joined(...parts);
    parts.push(piece);
    length += piece.length;
    if (onProgress) onProgress(length);
    if (length > 64 << 20) throw new Error("that file is too large to read here");
  }
}

function bleJob(what, work) {
  if (bleBusy || !bleFiles) return Promise.resolve();
  bleBusy = true;
  return work()
    .catch((e) => {
      log(`Bluetooth: ${what} failed: ${e.message}`, "err");
      $("blestate").textContent = `Failed: ${e.message}`;
    })
    .finally(() => {
      bleBusy = false;
    });
}

function bleOpen(path) {
  return bleJob("reading the folder", async () => {
    $("blestate").textContent = `Reading ${path} ...`;
    const text = new TextDecoder().decode(await bleRead(path + "/"));
    blePath = path;
    $("blepath").textContent = path;
    $("bleup").disabled = path === "/apps";
    const entries = [];
    for (const row of text.split("\n")) {
      if (row.startsWith("d ")) entries.push({ name: row.slice(2).replace(/^.*\//, ""), folder: true });
      else if (row.startsWith("f ")) {
        const space = row.indexOf(" ", 2);
        entries.push({ name: row.slice(space + 1).replace(/^.*\//, ""), size: parseInt(row.slice(2, space), 10) });
      }
    }
    entries.sort((a, b) => !!b.folder - !!a.folder || b.name.localeCompare(a.name)); // the newest log first
    const list = $("blelist");
    list.replaceChildren();
    for (const entry of entries) {
      const full = `${path}/${entry.name}`;
      const row = document.createElement("div");
      row.className = "row";
      row.append(span("name", entry.name + (entry.folder ? "/" : "")), span("detail", entry.folder ? "folder" : size(entry.size)), span("grow", ""));
      row.append(entry.folder ? button("Open", () => bleOpen(full)) : button("Save here", () => bleSave(full, entry.size)));
      list.append(row);
    }
    if (!entries.length) list.append(span("empty", "Nothing in this folder."));
    $("blestate").textContent = "";
  });
}

// A file by its path, to this computer's downloads.
function bleSave(full, bytesThere = 0) {
  return bleJob("saving", async () => {
    const started = performance.now();
    const bytes = await bleRead(full, (done) => {
      $("blestate").textContent = `Reading ${full}: ${size(done)}${bytesThere ? ` of ${size(bytesThere)}` : ""}`;
    });
    saveHere(full.replace(/^.*\//, ""), bytes);
    log(`Bluetooth: saved ${full}: ${bytes.length.toLocaleString()} bytes in ${duration((performance.now() - started) / 1000)}.`, "ok");
    $("blestate").textContent = `Saved ${full} to this computer's downloads.`;
  });
}

// "Send the log by Bluetooth" was chosen on the device: fetch what it names (a folder: show it).
let bleWaiting = Promise.resolve();
function bleOffered(event) {
  const view = event.target.value;
  const path = new TextDecoder().decode(new Uint8Array(view.buffer, view.byteOffset, view.byteLength));
  log(`Bluetooth: the M9 sends ${path}`);
  bleWaiting = bleWaiting.then(async () => {
    while (bleBusy) await sleep(300); // after what is running
    if (!bleFiles) return;
    if (path.endsWith("/")) await bleOpen(path.slice(0, -1));
    else await bleSave(path);
  });
}

function bleGone() {
  bleInbox = null;
  $("gostart").disabled = $("gokeep").disabled = true;
  $("gostate").textContent = "Connect by Bluetooth above first.";
  bleFiles = null;
  $("bleconnect").textContent = "Connect by Bluetooth";
  $("bleup").disabled = true;
  $("blestate").textContent = "Not connected.";
}

async function bleConnect() {
  if (bleFiles) {
    bleFiles.service.device.gatt.disconnect();
    return;
  }
  if (!navigator.bluetooth) {
    $("no-ble").hidden = false;
    return;
  }
  try {
    const device = await navigator.bluetooth.requestDevice({ filters: [{ services: [BLE.MESH] }], optionalServices: [BLE.SERVICE] });
    $("blestate").textContent = `Connecting to ${device.name || "the M9"} ...`;
    device.addEventListener("gattserverdisconnected", bleGone);
    const server = await device.gatt.connect();
    let service;
    try {
      service = await server.getPrimaryService(BLE.SERVICE);
    } catch {
      server.disconnect();
      throw new Error("this device has no file service: it needs newer JinxMesh firmware");
    }
    bleFiles = await service.getCharacteristic(BLE.FILES);
    try {
      const offer = await service.getCharacteristic(BLE.OFFER);
      offer.addEventListener("characteristicvaluechanged", bleOffered);
      await offer.startNotifications();
    } catch {
      log("Bluetooth: this firmware cannot start a send from the M9; fetching from here works.", "dim");
    }
    try {
      bleInbox = await service.getCharacteristic(BLE.INBOX);
      $("gostart").disabled = $("gokeep").disabled = false;
      $("gostate").textContent = "";
    } catch {
      $("gostate").textContent = "This firmware takes no destinations yet: it needs a newer JinxMesh.";
    }
    $("bleconnect").textContent = "Disconnect";
    log(`Bluetooth: connected to ${device.name || "a device"}.`, "ok");
    await bleOpen("/apps/wardrive");
  } catch (e) {
    if (e.name === "NotFoundError") return; // the chooser was closed
    log(`Bluetooth: ${e.message}`, "err");
    $("blestate").textContent = `Failed: ${e.message}`;
  }
}

// Navigate: a destination or a route of several stops for the Navigate app of the device, as lines of text
// (device-ui KeyboardViewAppsRoute.cpp, routeCommand): D lat,lon,c|f,name / R name / S lat,lon,name / G c|f / K.

// "40.7484, -73.9857 Midtown" or "40.7484 -73.9857, Midtown": two numbers, then what the place is called.
function placeOf(text) {
  const m = text.trim().match(/^(-?\d+(?:\.\d+)?)\s*[,;\s]\s*(-?\d+(?:\.\d+)?)\s*[,;]?\s*(.*)$/);
  if (!m) return null;
  const lat = parseFloat(m[1]), lon = parseFloat(m[2]);
  if (!(Math.abs(lat) <= 90 && Math.abs(lon) <= 180) || (lat === 0 && lon === 0)) return null;
  return { lat, lon, name: m[3].replace(/,/g, " ").trim().slice(0, 24) };
}

// The lines for the device from what the visitor wrote: { lines, count } or { error }.
function routeLines(text, mode, routeName, start) {
  const places = [];
  const rows = text.split("\n").filter((row) => row.trim());
  for (const [i, row] of rows.entries()) {
    const place = placeOf(row);
    if (!place) return { error: `Line ${i + 1} is no place: latitude, longitude, name. Like: 40.7484, -73.9857, Empire State Building` };
    places.push(place);
  }
  if (!places.length) return { error: "No place yet: latitude, longitude, name. One line for a destination, several for a route." };
  if (places.length > 1024) return { error: "At most 1024 stops." };
  const fixed = (place) => `${place.lat.toFixed(6)},${place.lon.toFixed(6)}`;
  const name = routeName.replace(/[^A-Za-z0-9 _-]/g, "").trim().slice(0, 28);
  if (places.length === 1 && start && !name) return { lines: [`D ${fixed(places[0])},${mode},${places[0].name}`], count: 1 };
  return { lines: [`R ${name || "From the page"}`, ...places.map((place, i) => `S ${fixed(place)},${place.name || `Stop ${i + 1}`}`), start ? `G ${mode}` : "K"], count: places.length };
}

async function bleLines(lines) {
  for (const row of lines) {
    await bleInbox.writeValueWithResponse(new TextEncoder().encode(row.slice(0, 150)));
    // the screen takes them a few at a time: the next one only when it has room, or it would be dropped
    for (let waited = 0; ; waited += 300) {
      const room = await bleInbox.readValue();
      if (!room.byteLength || room.getUint8(0) >= 2) break;
      if (waited >= 30000) throw new Error("the M9 takes no more lines: is its screen busy? Try again");
      await sleep(300);
    }
  }
}

function goSend(start) {
  const made = routeLines($("gostops").value, $("gomode").value, $("goname").value, start);
  if (made.error) {
    $("gostate").textContent = made.error;
    return Promise.resolve();
  }
  return bleJob("sending the route", async () => {
    await bleLines(made.lines);
    const what = made.count === 1 ? "The destination" : `The route of ${made.count} stops`;
    $("gostate").textContent = `${what} is on the M9${start ? ": Navigate shows the way" : ", under Navigate, A saved route"}.`;
    log(`Bluetooth: sent ${made.count} place${made.count === 1 ? "" : "s"} to the M9.`, "ok");
  });
}

function setupMore() {
  $("file").onchange = () => {
    const file = $("file").files[0];
    if (file) {
      $("filekind").value = fileKindOf(file.name);
      $("filepath").value = filePathFor($("filekind").value, file.name);
    }
    refresh();
  };
  $("filekind").onchange = () => {
    $("filepath").value = filePathFor($("filekind").value, $("file").files[0]?.name ?? "file.bin");
    refresh();
  };
  $("filepath").oninput = refresh;
  $("sendfile").onclick = () => {
    const file = $("file").files[0];
    return runSend(file, file.name, $("filepath").value.trim());
  };
  $("sendserver").onclick = sendServerFile;
  $("cardshow").onclick = () => openCard(cardPath);
  $("cardup").onclick = () => openCard(cardPath.replace(/\/[^/]*$/, "") || "/");
  $("cardwardrive").onclick = () => openCard("/apps/wardrive");
  $("bleconnect").onclick = bleConnect;
  $("bleup").onclick = () => bleOpen(blePath.replace(/\/[^/]*$/, "") || "/apps");
  $("gostart").onclick = () => goSend(true);
  $("gokeep").onclick = () => goSend(false);
  $("watch").onchange = () => job(watch);
  $("clear").onclick = () => $("log").replaceChildren();
  if (!navigator.bluetooth) $("no-ble").hidden = false;
  setupTunes();
}

// ---------------------------------------------------------------- start

async function start() {
  if (!("serial" in navigator)) $("no-serial").hidden = false;
  if (!window.isSecureContext) $("no-https").hidden = false;

  $("connect").addEventListener("click", connect);
  $("reset").addEventListener("click", reset);
  $("flash-update").addEventListener("click", () => flash(false));
  $("flash-full").addEventListener("click", () => flash(true));
  $("backup-full").addEventListener("click", () => backup(false));
  $("backup-settings").addEventListener("click", () => backup(true));
  $("restore").addEventListener("click", () => $("restore-file").click());
  $("restore-file").addEventListener("change", () => {
    const file = $("restore-file").files[0];
    $("restore-file").value = "";
    if (file) restore(file);
  });
  $("to-cable").addEventListener("click", toCable);
  $("as-links").addEventListener("click", asLinks);
  $("filter").addEventListener("input", renderMaps);
  setupMore();
  navigator.serial?.addEventListener("disconnect", (e) => {
    if (e.target !== port) return;
    port = null; // a job that was running fails by itself
    log("The M9 was unplugged.");
    refresh();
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
        tag.className = "tag", tag.textContent = l.tag || "experimental / functional";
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
  loadServerFiles();
  try {
    const index = await (await fetch(config.maps || "../maps/index.json", { cache: "no-cache" })).json();
    catalog = index.maps.sort((a, b) => (a.country === b.country ? a.title.localeCompare(b.title) : a.country === "United States" ? -1 : 1));
  } catch {
    catalog = [];
  }
  renderMaps();
  totals();
  setupRegions();
}

// ---------------------------------------------------------------- Maps by region, straight from their sources, over the USB cable:
//  - Contournado (contournado.com): contour lines and elevation (for the hillshade) of a state or province;
//  - OpenFreeMap (openfreemap.org): the map, in parts within its terms for offline use (at most 3,000 tiles and
//    50 MB a download, at most 4 requests at a time, each part started by the user).
// The M9 keeps the same list as its own Maps and regions screen: /maps/regions.json on the card.
// Contournado's files come from GitHub's release downloads, which a page may not read from another site; where
// flasher.json names a "relay" (the local mirror) they go through it, otherwise the page shows download links.

const REGIONS = {
  catalog: "https://github.com/Contournado/contournado/releases/download/catalog/countries.json",
  tileJson: "https://tiles.openfreemap.org/planet/latest",
  partTiles: 2900,
  partBytes: 49e6,
  minZoom: 6,
  maxZoom: 14,
  parallel: 4,
};
let regionCountries = [];
let regionAreas = [];

function viaRelay(url) {
  return config.relay ? config.relay + encodeURIComponent(url) : url;
}

async function regionJson(url) {
  const response = await fetch(viaRelay(url), { cache: "no-cache" });
  if (!response.ok) throw new Error(`${url} answered ${response.status}`);
  return response.json();
}

// The list comes from elsewhere: a link in it is only followed, or shown to click, when it is an https address.
function httpsUrl(url) {
  try {
    return new URL(url).protocol === "https:";
  } catch {
    return false;
  }
}

// An area of the list is only offered when it is whole: without four bounds the count of its tiles is no number,
// and the download of a map part would never end.
function areaOk(a) {
  return !!a && typeof a.name === "string" && typeof a.code === "string" && Array.isArray(a.files) &&
    Array.isArray(a.bounds) && a.bounds.length === 4 && a.bounds.every(Number.isFinite);
}

function areaMapFiles(area) {
  return area.files.filter((f) => f && /-(contours|elevation)\.pmtiles$/.test(f.name) && httpsUrl(f.url));
}

// ---------------------------------------------------------------- the tiles of an area, as on the M9

function tileRanges(area) {
  const [west, south, east, north] = area.bounds;
  const zooms = [];
  let count = 0;
  for (let z = REGIONS.minZoom; z <= REGIONS.maxZoom; z++) {
    const n = 2 ** z;
    const tx = (lon) => Math.max(0, Math.min(n - 1, Math.floor(((lon + 180) / 360) * n)));
    const ty = (lat) => {
      const r = (lat * Math.PI) / 180;
      return Math.max(0, Math.min(n - 1, Math.floor(((1 - Math.asinh(Math.tan(r)) / Math.PI) / 2) * n)));
    };
    const x0 = tx(west), x1 = tx(east), y0 = ty(north), y1 = ty(south);
    const tiles = (x1 - x0 + 1) * (y1 - y0 + 1);
    zooms.push({ z, x0, y0, w: x1 - x0 + 1, before: count });
    count += tiles;
  }
  return {
    count,
    tile(index) {
      let zi = zooms.length - 1;
      while (zi > 0 && index < zooms[zi].before) zi--;
      const r = zooms[zi], i = index - r.before;
      return { z: r.z, x: r.x0 + (i % r.w), y: r.y0 + Math.floor(i / r.w) };
    },
  };
}

// the PMTiles id of a tile: its place along the Hilbert curve of its zoom, after all tiles of the zooms below
function tileId(z, x, y) {
  let acc = 0n;
  for (let t = 0; t < z; t++) acc += 4n ** BigInt(t);
  const n = 2 ** z;
  let d = 0n;
  for (let s = n / 2; s >= 1; s /= 2) {
    const rx = (x & s) > 0 ? 1 : 0, ry = (y & s) > 0 ? 1 : 0;
    d += BigInt(s) * BigInt(s) * BigInt((3 * rx) ^ ry);
    if (ry === 0) {
      if (rx === 1) (x = s - 1 - x), (y = s - 1 - y);
      [x, y] = [y, x];
    }
  }
  return acc + d;
}

function varint(out, v) {
  v = BigInt(v);
  while (v >= 0x80n) out.push(Number((v & 0x7fn) | 0x80n)), (v >>= 7n);
  out.push(Number(v));
}

// one PMTiles v3 file of tiles {id, bytes}, clustered (tile data in id order), one root directory
function packPmtiles(tiles, area, gzipped) {
  tiles.sort((a, b) => (a.id < b.id ? -1 : a.id > b.id ? 1 : 0));
  const dir = [];
  varint(dir, tiles.length);
  let last = 0n;
  for (const t of tiles) varint(dir, t.id - last), (last = t.id);
  for (const _ of tiles) varint(dir, 1);
  for (const t of tiles) varint(dir, t.bytes.length);
  for (let i = 0; i < tiles.length; i++) varint(dir, i ? 0 : 1); // offset 0 + 1 for the first, then "right after"
  const dataBytes = tiles.reduce((s, t) => s + t.bytes.length, 0);
  const header = new Uint8Array(127);
  const view = new DataView(header.buffer);
  header.set(new TextEncoder().encode("PMTiles"), 0);
  header[7] = 3;
  const u64 = (at, v) => view.setBigUint64(at, BigInt(v), true);
  const i32 = (at, v) => view.setInt32(at, Math.round(v * 1e7), true);
  u64(8, 127);
  u64(16, dir.length);
  u64(24, 127 + dir.length);
  u64(32, 0);
  u64(40, 0);
  u64(48, 0);
  u64(56, 127 + dir.length);
  u64(64, dataBytes);
  u64(72, tiles.length);
  u64(80, tiles.length);
  u64(88, tiles.length);
  header[96] = 1; // clustered
  header[97] = 1; // the directory: not packed
  header[98] = gzipped ? 2 : 1;
  header[99] = 1; // vector tiles
  header[100] = Math.min(...tiles.map((t) => t.z));
  header[101] = Math.max(...tiles.map((t) => t.z));
  const [west, south, east, north] = area.bounds;
  i32(102, west), i32(106, south), i32(110, east), i32(114, north);
  header[118] = header[101];
  i32(119, (west + east) / 2), i32(123, (south + north) / 2);
  return new Blob([header, new Uint8Array(dir), ...tiles.map((t) => t.bytes)]);
}

// The next part of the OpenFreeMap map of an area, from tile `first` on: as many tiles as the terms allow.
async function fetchMapPart(area, first, onTiles) {
  const tj = await (await fetch(REGIONS.tileJson, { cache: "no-cache" })).json();
  const template = tj.tiles[0];
  const version = (template.match(/\/([^/]+)\/\{z\}/) || [])[1] || "";
  const ranges = tileRanges(area);
  const last = Math.min(ranges.count, first + REGIONS.partTiles);
  const tiles = [];
  let bytes = 0, next = first, end = last, gzipped = null, done = 0;
  const worker = async () => {
    for (;;) {
      if (next >= end || bytes >= REGIONS.partBytes) return;
      const index = next++;
      const { z, x, y } = ranges.tile(index);
      const url = template.replace("{z}", z).replace("{x}", x).replace("{y}", y);
      let response;
      for (let attempt = 0; ; attempt++) {
        response = await fetch(url).catch(() => null);
        if (response && (response.ok || response.status === 204 || response.status === 404)) break;
        if (attempt >= 2) {
          end = -1; // the other workers stop too: a failed part must not keep fetching behind the visitor's back
          throw new Error(`tile ${z}/${x}/${y} could not be downloaded`);
        }
        await sleep(1000 * (attempt + 1));
      }
      if (response.ok) {
        const b = new Uint8Array(await response.arrayBuffer());
        if (b.length) {
          const gz = b[0] === 0x1f && b[1] === 0x8b;
          if (gzipped === null) gzipped = gz;
          if (gz !== gzipped) {
            end = -1;
            throw new Error("the tiles came packed in two ways");
          }
          if (bytes + b.length > REGIONS.partBytes) {
            // full: this tile and the rest go into the next part
            end = Math.min(end, index);
            return;
          }
          tiles.push({ id: tileId(z, x, y), z, bytes: b, index });
          bytes += b.length;
        }
      }
      onTiles(++done, last - first, bytes);
    }
  };
  await Promise.all(Array.from({ length: REGIONS.parallel }, worker));
  // a part holds every tile before its end, none after
  const kept = tiles.filter((t) => t.index < end);
  return { blob: packPmtiles(kept, area, gzipped), next: end, total: ranges.count, version };
}

// ---------------------------------------------------------------- the list on the card

// Only a card without the file gives an empty list (or firmware from before the file could be read). Any other
// failure stops the job: the list is written back afterwards, and an empty one would drop the other regions.
async function cardRegions(line) {
  let bytes;
  try {
    bytes = await readFile(line, "/maps/regions.json", 256 * 1024);
  } catch (e) {
    if (/no such file|unknown request/.test(e.message)) return [];
    throw new Error(`the list of regions on the card could not be read (${e.message}). Nothing was sent.`);
  }
  let read;
  try {
    read = JSON.parse(new TextDecoder().decode(bytes));
  } catch {
    throw new Error("the list of regions on the card, /maps/regions.json, is damaged. Nothing was sent. Try again; if it stays so, delete that file under \"Files on the M9's card\", and the list starts anew.");
  }
  return read && Array.isArray(read.regions) ? read.regions.filter((r) => r && typeof r === "object") : [];
}

async function saveCardRegions(line, regions) {
  const text = JSON.stringify({ regions }, null, 1) + "\n";
  await sendFile(line, new Blob([text]), "/maps/regions.json", () => {}, false);
}

function regionEntry(regions, source, area) {
  let r = regions.find((x) => x.source === source && x.area === area.code);
  if (!r) {
    r = { source, area: area.code, paths: [], sha256: [], nextTile: 0, tiles: 0, bytes: 0 };
    regions.push(r);
  }
  if (!Array.isArray(r.paths)) r.paths = []; // a list from the card may lack it
  const [west, south, east, north] = area.bounds;
  Object.assign(r, { name: area.name, west, south, east, north });
  return r;
}

// ---------------------------------------------------------------- the page

function chosenArea() {
  return regionAreas[$("region-area").value];
}

function showRegionArea() {
  const area = chosenArea();
  const info = $("region-info");
  if (!area) {
    info.textContent = "";
    refreshRegions();
    return;
  }
  const files = areaMapFiles(area);
  const bytes = files.reduce((s, f) => s + f.bytes, 0);
  const parts = Math.ceil(tileRanges(area).count / REGIONS.partTiles);
  $("region-contours-size").textContent = size(bytes);
  $("region-parts").textContent = parts === 1 ? "one part" : `about ${parts} parts`;
  info.textContent = `Contours from Contournado, made ${area.made}. Over the cable: about ${duration(bytes / 58000)} for the contours and hillshade, up to ${duration(REGIONS.partBytes / 58000)} a map part.`;
  refreshRegions();
}

function refreshRegions() {
  const area = chosenArea();
  const connected = !!port;
  $("region-contours-send").disabled = busy || !area || !connected || !config.relay;
  $("region-contours-links").disabled = !area;
  $("region-map-send").disabled = busy || !area || !connected;
}

async function loadRegionAreas() {
  const country = regionCountries[$("region-country").value];
  const select = $("region-area");
  select.textContent = "";
  regionAreas = [];
  showRegionArea();
  if (!country) return;
  select.append(new Option("Loading...", ""));
  try {
    const list = await regionJson(country.url);
    regionAreas = (list.areas || []).filter(areaOk).sort((a, b) => a.name.localeCompare(b.name));
    select.textContent = "";
    select.append(new Option(`Choose a ${(list.areas_are || "region").replace(/s and .*|s$/, "")}`, ""));
    regionAreas.forEach((a, i) => {
      const bytes = areaMapFiles(a).reduce((s, f) => s + f.bytes, 0);
      select.append(new Option(`${a.name} (${size(bytes)})`, i));
    });
  } catch (e) {
    select.textContent = "";
    select.append(new Option("Contournado's list could not be loaded", ""));
    log("Contournado's list: " + e.message, "err");
  }
}

async function setupRegions() {
  if (!$("region-country")) return;
  $("region-country").addEventListener("change", loadRegionAreas);
  $("region-area").addEventListener("change", showRegionArea);
  $("region-contours-send").addEventListener("click", sendContours);
  $("region-contours-links").addEventListener("click", contourLinks);
  $("region-map-send").addEventListener("click", sendMapPart);
  $("region-relay-note").hidden = !!config.relay;
  setInterval(refreshRegions, 1000);
  try {
    regionCountries = await regionJson(REGIONS.catalog);
    const select = $("region-country");
    select.textContent = "";
    select.append(new Option("Choose a country", ""));
    regionCountries.forEach((c, i) => select.append(new Option(c.name, i)));
  } catch (e) {
    $("region-country").textContent = "";
    $("region-country").append(new Option(config.relay ? "Contournado's list could not be loaded" : "Contournado's list needs the download links below", ""));
    if (config.relay) log("Contournado's list: " + e.message, "err");
  }
  refreshRegions();
}

function contourLinks() {
  const area = chosenArea();
  if (!area) return;
  const box = $("region-links");
  box.textContent = "";
  box.hidden = false;
  box.append(Object.assign(document.createElement("p"), { textContent: "Save these files, then copy each to the folder named beside it on the SD card:" }));
  for (const f of areaMapFiles(area)) {
    const row = document.createElement("div");
    const a = Object.assign(document.createElement("a"), { href: f.url, textContent: f.name });
    row.append(a, ` (${size(f.bytes)}) goes to /maps/${/-contours/.test(f.name) ? "contours" : "elevation"}/`);
    box.append(row);
  }
}

async function fetchChecked(file, onBytes) {
  const response = await fetch(viaRelay(file.url));
  if (!response.ok) throw new Error(`${file.name} could not be downloaded (${response.status})`);
  const reader = response.body.getReader();
  const chunks = [];
  let got = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    chunks.push(value);
    got += value.length;
    if (got > file.bytes) {
      // more than the list says: not this file, and it is not kept
      await reader.cancel().catch(() => {});
      throw new Error(`${file.name} arrived damaged; try again`);
    }
    onBytes(got);
  }
  const blob = new Blob(chunks);
  const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", await blob.arrayBuffer()));
  const hex = [...digest].map((b) => b.toString(16).padStart(2, "0")).join("");
  if (blob.size !== file.bytes || hex !== file.sha256) throw new Error(`${file.name} arrived damaged; try again`);
  return { blob, hex };
}

async function sendContours() {
  const area = chosenArea();
  if (!area) return;
  const files = areaMapFiles(area);
  const all = files.reduce((s, f) => s + f.bytes, 0);
  if (!confirm(`${area.name}: contour lines and hillshade, ${size(all)}. Over the cable that takes about ${duration(all / 58000)}.\nKeep this tab open and the M9 plugged in.\n\nStart?`)) return;
  await job(async () => {
    let before = 0;
    try {
      await withFiles(async (line) => {
        const regions = await cardRegions(line);
        const entry = regionEntry(regions, "contournado", area);
        entry.paths = [];
        entry.sha256 = [];
        entry.version = area.made;
        for (const f of files) {
          const folder = /-contours/.test(f.name) ? "contours" : "elevation";
          const { blob, hex } = await fetchChecked(f, (got) => progress("region-progress", before, all, `Downloading ${f.name}: ${size(got)} of ${size(f.bytes)}`));
          const path = `/maps/${folder}/${f.name}`;
          await sendFile(line, blob, path, (done, rate) =>
            progress("region-progress", before + done, all, `${f.name}: ${size(done)} of ${size(f.bytes)}, about ${duration((all - before - done) / Math.max(rate, 1))} left`));
          entry.paths.push(path);
          entry.sha256.push(hex);
          before += f.bytes;
          log(`${path} is on the card and was compared.`, "ok");
        }
        entry.bytes = all;
        await saveCardRegions(line, regions);
      }, true);
      progress("region-progress", 1, 1, "Done");
      log(`${area.name}: contour lines and hillshade are on the M9. They show over every map style.`, "ok");
    } catch (e) {
      progress("region-progress", before, all, "Stopped");
      log("The transfer stopped: " + e.message, "err");
    }
  });
}

async function sendMapPart() {
  const area = chosenArea();
  if (!area) return;
  await job(async () => {
    try {
      await withFiles(async (line) => {
        const regions = await cardRegions(line);
        const had = regions.find((r) => r.source === "openfreemap" && r.area === area.code);
        // the count comes from the card: anything but a whole number from 0 up starts the map over
        const first = had && Number.isInteger(had.nextTile) && had.nextTile > 0 ? had.nextTile : 0;
        const total = tileRanges(area).count;
        if (first >= total) {
          log(`${area.name}: the whole OpenFreeMap map is on the M9 already. Its Maps and regions screen updates it.`, "ok");
          return;
        }
        const number = Math.floor(first / REGIONS.partTiles) + 1;
        const part = await fetchMapPart(area, first, (done, of, bytes) =>
          progress("region-progress", done, of, `Map part ${number}: ${done} of ${of} tiles from OpenFreeMap, ${size(bytes)}`));
        const path = `/maps/openfreemap/${area.code}-${String(number).padStart(4, "0")}.pmtiles`;
        await sendFile(line, part.blob, path, (done, rate) =>
          progress("region-progress", done, part.blob.size, `Map part ${number}: ${size(done)} of ${size(part.blob.size)}, about ${duration((part.blob.size - done) / Math.max(rate, 1))} left`), false);
        const entry = regionEntry(regions, "openfreemap", area);
        if (had && had.version && had.version !== part.version && first > 0)
          log("OpenFreeMap has a newer map than the parts already there; the M9's Update map starts it over.", "err");
        entry.version = part.version;
        if (!entry.paths.includes(path)) entry.paths.push(path);
        entry.nextTile = part.next;
        entry.tiles = part.total;
        entry.bytes = (entry.bytes || 0) + part.blob.size;
        await saveCardRegions(line, regions);
        const parts = Math.ceil(part.total / REGIONS.partTiles);
        progress("region-progress", 1, 1, "Done");
        log(part.next >= part.total
          ? `${area.name}: the OpenFreeMap map is complete on the M9.`
          : `${area.name}: map part ${number} of about ${parts} is on the M9. Press again for the next.`, "ok");
      }, true);
    } catch (e) {
      progress("region-progress", 0, 1, "Stopped");
      log("The map part stopped: " + e.message, "err");
    }
  });
}


start();
