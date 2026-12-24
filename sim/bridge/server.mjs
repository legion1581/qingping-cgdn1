// CGDN1 simulator bridge.
//
//   QEMU (firmware) --board socket (JSON lines)--> bridge --WebSocket--> browser
//                   --UART0 socket (raw text)---->
//
// The bridge listens on two local TCP ports that QEMU connects to at start-up, serves the
// page in ../web, and models what the board's power circuit does: on battery, the firmware
// dropping the power latch (GPIO23) switches the unit off (QEMU is stopped); the back
// button or plugging USB in switches it on again (a fresh QEMU: a cold boot, flash kept).
import { spawn, execFileSync } from "node:child_process";
import { createServer } from "node:http";
import { copyFileSync, existsSync, readdirSync, statSync } from "node:fs";
import { readFile } from "node:fs/promises";
import net from "node:net";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";
import { WebSocketServer } from "ws";

const here = path.dirname(fileURLToPath(import.meta.url));
const { values: opt } = parseArgs({
  options: {
    cache: { type: "string" },
    image: { type: "string", default: "cgdn1-qemu-builder" },
    "lcd-id": { type: "string", default: "1" },
    port: { type: "string", default: "8080" },
    host: { type: "string", default: "127.0.0.1" },
    "board-port": { type: "string", default: "7801" },
    "uart-port": { type: "string", default: "7802" },
    "uart1-port": { type: "string", default: "7803" },
    flash: { type: "string", default: "flash.bin" },
    "wifi-ssid": { type: "string", default: "CGDN1-Sim" },
    // Bluetooth: btvirt's server socket (tools/btvirt.sh start). Used when it exists.
    "bt-socket": { type: "string", default: "/tmp/bt-server-bredrle" },
  },
});
if (!opt.cache) {
  console.error("usage: server.mjs --cache DIR [--port 8080]");
  process.exit(1);
}

const PIN = { latch: 23, railA: 13, railB: 18, dc: 2, rst: 22, touchInt: 32, button: 36, usb: 34, charge: 35 };
const CONTAINER = "cgdn1-sim";

// ------------------------------------------------------------------------- state

const state = {
  power: "off",          // "on" | "off" | "starting"
  usb: true,
  charging: false,
  latched: false,        // the firmware has raised the latch since power-on
  levels: 0n,
  lastFrame: null,
  lastLed: null,
  lastGpio: null,
  env: { co2: 650, temp: 22.5, rh: 45, pm1: 3, pm25: 6, pm10: 8, heat_sht: 6.0, heat_scd: 5.4,
         vbat_mv: 4050 },
};
let uartBacklog = [];     // recent {s, src} chunks for clients that connect later
let board = null;        // socket from QEMU's board chardev
let qemu = null;
let afterExit = null;    // what to do once QEMU has stopped (switch firmware, restore flash)

// ------------------------------------------------------------------- firmware
// Images the simulator can boot, all in the cache. Each image's flash persists across
// power cycles (settings, NVS, OTA slots) like a real unit; a pristine copy is kept next
// to it (FILE.pristine, taken the first time it is booted after being built/prepared) so
// "Restore flash" can put it back.
const FIRMWARES = [
  { id: "custom", label: "Custom firmware (tools/dev.sh fw + image)", file: "flash.bin" },
  { id: "stock", label: "Stock 4.8.5, sim-patched (tools/dev.sh stock)", file: "stock-flash.bin" },
];
function firmwareList() {
  const list = FIRMWARES.filter((f) => existsSync(path.join(opt.cache, f.file)));
  const dir = path.join(opt.cache, "images");
  if (existsSync(dir)) {
    for (const name of readdirSync(dir).sort()) {
      const file = path.join("images", name);
      if (name.endsWith(".bin") && statSync(path.join(opt.cache, file)).size === 4 * 1024 * 1024) {
        list.push({ id: `image:${name}`, label: `${name} (images/)`, file });
      }
    }
  }
  return list;
}
function currentFirmware() {
  return firmwareList().find((f) => f.file === opt.flash) || { id: "?", label: opt.flash, file: opt.flash };
}
function ensurePristine(file) {
  const src = path.join(opt.cache, file);
  if (existsSync(src) && !existsSync(src + ".pristine")) copyFileSync(src, src + ".pristine");
}

const clients = new Set();
function broadcast(obj) {
  const s = typeof obj === "string" ? obj : JSON.stringify(obj);
  for (const c of clients) {
    if (c.readyState === 1) c.send(s);
  }
}
function statusMsg() {
  return { t: "status", power: state.power, usb: state.usb, charging: state.charging,
           latched: state.latched, env: state.env,
           firmware: currentFirmware().id,
           firmwares: firmwareList().map(({ id, label }) => ({ id, label })) };
}
function status() {
  broadcast(statusMsg());
}
function sys(msg) {
  console.log(`[bridge] ${msg}`);
  broadcast({ t: "sys", s: msg });
}
function toBoard(obj) {
  if (board && !board.destroyed) board.write(JSON.stringify(obj) + "\n");
}
const bit = (levels, pin) => Number((levels >> BigInt(pin)) & 1n);

// ------------------------------------------------------------------------ QEMU

function startQemu(reason) {
  if (qemu) return;
  state.power = "starting";
  state.latched = false;
  status();
  ensurePristine(opt.flash);
  sys(`power on (${reason}), firmware: ${currentFirmware().label}`);
  try { execFileSync("docker", ["rm", "-f", CONTAINER], { stdio: "ignore" }); } catch {}
  const uid = process.getuid(), gid = process.getgid();
  const bt = existsSync(opt["bt-socket"]);
  const args = [
    "run", "--rm", "--name", CONTAINER, "--network", "host", "-u", `${uid}:${gid}`,
    "-v", `${opt.cache}:/cache`,
    ...(bt ? ["-v", `${opt["bt-socket"]}:/tmp/bt.sock`] : []),
    ...(process.env.CGDN1_BT_TRACE ? ["-e", "CGDN1_BT_TRACE=1"] : []),
    ...(process.env.CGDN1_OLED_TRACE ? ["-e", `CGDN1_OLED_TRACE=${process.env.CGDN1_OLED_TRACE}`] : []),
    opt.image,
    "/cache/qemu-install/bin/qemu-system-xtensa", "-M", "esp32", "-m", "4M",
    "-display", "none", "-monitor", "none",
    "-drive", `file=/cache/${opt.flash},if=mtd,format=raw`,
    "-drive", "file=/cache/efuse.bin,if=none,format=raw,id=efuse",
    "-global", "driver=nvram.esp32.efuse,property=drive,value=efuse",
    "-global", "driver=timer.esp32.timg,property=wdt_disable,value=true",
    "-global", `driver=cgdn1.board,property=lcd-id,value=${opt["lcd-id"]}`,
    "-chardev", `socket,id=cgdn1,host=127.0.0.1,port=${opt["board-port"]}`,
    "-serial", `tcp:127.0.0.1:${opt["uart-port"]}`,
    // UART1: the stock firmware logs here (its UART0 stays quiet).
    "-serial", `tcp:127.0.0.1:${opt["uart1-port"]}`,
    // Emulated Wi-Fi (lcgamboa/qemu): one open access point named --wifi-ssid; the
    // network behind it is QEMU user networking (DHCP, NAT; the host is 10.0.2.2).
    // Host ports into the guest: our firmware's config page (80 -> 18080) and HomeKit server (5556).
    // CGDN1_HOSTFWD overrides (QEMU hostfwd list, e.g. "tcp:0.0.0.0:5556-:5556"), "" for none.
    // CGDN1_NIC_OPTS adds user-network options, e.g. "net=10.0.5.0/24,host=10.0.5.2"
    // to put the guest on a real unit's subnet with the host at its broker's address.
    "-nic", "user,model=esp32_wifi" + (process.env.CGDN1_NIC_OPTS ? "," + process.env.CGDN1_NIC_OPTS : "") +
      (process.env.CGDN1_HOSTFWD ?? "tcp:127.0.0.1:18080-:80,tcp:127.0.0.1:5556-:5556")
      .split(",").filter(Boolean).map((f) => `,hostfwd=${f}`).join(""),
    "-global", `driver=esp32_wifi,property=ssid,value=${opt["wifi-ssid"]}`,
    // Bluetooth through the paravirtual HCI device to btvirt (sim/qemu/.../cgdn1_pvhci.c).
    ...(bt ? ["-chardev", "socket,id=bt,path=/tmp/bt.sock"] : []),
    // Debugging: extra QEMU arguments, e.g. CGDN1_QEMU_ARGS="-gdb tcp::1234" (host network).
    ...(process.env.CGDN1_QEMU_ARGS ? process.env.CGDN1_QEMU_ARGS.split(/\s+/).filter(Boolean) : []),
  ];
  sys(bt ? `Bluetooth: btvirt at ${opt["bt-socket"]}` : "Bluetooth: off (tools/btvirt.sh start)");
  qemu = spawn("docker", args, { stdio: ["ignore", "pipe", "pipe"] });
  const relay = (d) => d.toString().split("\n").filter(Boolean).forEach((l) => sys(`qemu: ${l}`));
  qemu.stdout.on("data", relay);
  qemu.stderr.on("data", relay);
  qemu.on("exit", (code) => {
    qemu = null;
    board = null;
    state.power = "off";
    state.lastFrame = null;
    state.lastGpio = null;
    state.lastLed = { r: 0, g: 0, b: 0 };
    broadcast({ t: "led", r: 0, g: 0, b: 0 });
    broadcast({ t: "fb", on: false });
    status();
    sys(`power off (qemu exited ${code})`);
    if (afterExit) {
      const next = afterExit;
      afterExit = null;
      next();
    }
  });
}

// Stop QEMU (if running), then run `then` (which normally starts it again).
function restartWith(reason, then) {
  if (qemu) {
    afterExit = then;
    stopQemu(reason);
  } else {
    then();
  }
}

function stopQemu(reason) {
  if (!qemu) return;
  sys(`switching off: ${reason}`);
  try { execFileSync("docker", ["kill", CONTAINER], { stdio: "ignore" }); } catch {}
}

// The power circuit: latch high OR USB present keeps the rail up; while the button is
// held the rail is up too (the press itself powers the board).
function checkPower() {
  if (state.power !== "on") return;
  const latch = bit(state.levels, PIN.latch);
  if (latch) state.latched = true;
  const buttonHeld = bit(state.levels, PIN.button) === 0;
  if (state.latched && !latch && !state.usb && !buttonHeld) {
    stopQemu("latch released on battery");
  }
}

// --------------------------------------------------------------- QEMU sockets

net.createServer((sock) => {
  board = sock;
  state.power = "on";
  sys("board connected");
  // Restore what the user has set: USB, environment.
  toBoard({ t: "usb", on: state.usb, charging: state.charging });
  toBoard({ t: "env", ...state.env });
  status();
  let buf = "";
  sock.on("data", (d) => {
    buf += d.toString();
    let i;
    while ((i = buf.indexOf("\n")) >= 0) {
      const line = buf.slice(0, i);
      buf = buf.slice(i + 1);
      if (!line) continue;
      let m;
      try { m = JSON.parse(line); } catch { continue; }
      if (m.t === "fb") state.lastFrame = line;
      if (m.t === "led") state.lastLed = m;
      if (m.t === "gpio") {
        state.lastGpio = line;
        state.levels = BigInt("0x" + m.level);
        checkPower();
      }
      broadcast(line);
    }
  });
  sock.on("close", () => { if (board === sock) board = null; });
  sock.on("error", () => {});
}).listen(Number(opt["board-port"]), "127.0.0.1");

// UART text: our firmware logs UTF-8, the stock firmware GBK (its Chinese messages). Each
// line is decoded on its own, UTF-8 when valid, else GBK, and only whole lines are sent,
// so neither a multi-byte character nor an ANSI colour sequence is split between two
// messages. A partial line (a prompt) is flushed after 150 ms of silence.
const utf8 = new TextDecoder("utf-8", { fatal: true });
const gbk = new TextDecoder("gbk");
function decodeLine(buf) {
  try {
    return utf8.decode(buf);
  } catch {
    return gbk.decode(buf);
  }
}
function emitUart(s, src) {
  uartBacklog.push({ s, src });
  if (uartBacklog.length > 2000) uartBacklog.splice(0, uartBacklog.length - 2000);
  broadcast({ t: "uart", s, src });
  process.stdout.write(s);
}
function uartServer(port, src) {
  net.createServer((sock) => {
    let pending = Buffer.alloc(0);
    let timer = null;
    sock.on("data", (d) => {
      pending = Buffer.concat([pending, d]);
      // One line at a time: stock mixes UTF-8 lines (battery task) and GBK lines.
      let text = "";
      let nl;
      while ((nl = pending.indexOf(0x0a)) >= 0) {
        text += decodeLine(pending.subarray(0, nl + 1));
        pending = pending.subarray(nl + 1);
      }
      if (text) {
        emitUart(text, src);
      }
      clearTimeout(timer);
      if (pending.length) {
        timer = setTimeout(() => {
          emitUart(decodeLine(pending), src);
          pending = Buffer.alloc(0);
        }, 150);
      }
    });
    sock.on("error", () => {});
  }).listen(Number(port), "127.0.0.1");
}
uartServer(opt["uart-port"], "u0");    // our firmware logs here
uartServer(opt["uart1-port"], "u1");   // the stock firmware logs here

// ------------------------------------------------------------------ web server

const MIME = { ".html": "text/html", ".js": "text/javascript", ".mjs": "text/javascript",
               ".css": "text/css", ".svg": "image/svg+xml", ".png": "image/png" };
const webRoot = path.resolve(here, "../web");
const http = createServer(async (req, res) => {
  const url = new URL(req.url, "http://x");
  let p = path.normalize(decodeURIComponent(url.pathname)).replace(/^(\.\.[/\\])+/, "");
  if (p === "/" || p === "\\") p = "/index.html";
  const file = path.join(webRoot, p);
  if (!file.startsWith(webRoot)) { res.writeHead(403).end(); return; }
  try {
    const body = await readFile(file);
    res.writeHead(200, { "content-type": MIME[path.extname(file)] || "application/octet-stream",
                         "cache-control": "no-store" });
    res.end(body);
  } catch {
    res.writeHead(404).end("not found");
  }
});

const wss = new WebSocketServer({ server: http, path: "/ws" });
wss.on("connection", (ws) => {
  clients.add(ws);
  ws.send(JSON.stringify(statusMsg()));
  for (const u of uartBacklog) ws.send(JSON.stringify({ t: "uart", ...u }));
  if (state.lastFrame) ws.send(state.lastFrame);
  if (state.lastLed) ws.send(JSON.stringify(state.lastLed));
  if (state.lastGpio) ws.send(state.lastGpio);
  ws.on("close", () => clients.delete(ws));
  ws.on("message", (data) => {
    let m;
    try { m = JSON.parse(data.toString()); } catch { return; }
    switch (m.t) {
      case "touch":
        toBoard(m);
        break;
      case "button":
        if (m.down && state.power === "off") startQemu("back button");
        toBoard(m);
        break;
      case "usb":
        state.usb = !!m.on;
        state.charging = !!m.charging && state.usb;
        toBoard({ t: "usb", on: state.usb, charging: state.charging });
        if (state.usb && state.power === "off") startQemu("USB plugged in");
        checkPower();
        status();
        break;
      case "env":
        Object.assign(state.env, m.env || {});
        toBoard({ t: "env", ...state.env });
        status();
        break;
      case "reset":
        if (state.power === "off") startQemu("reset");
        else toBoard({ t: "reset" });
        break;
      case "firmware": {
        const fw = firmwareList().find((f) => f.id === m.id);
        if (!fw || fw.file === opt.flash) break;
        restartWith(`switching to ${fw.label}`, () => {
          opt.flash = fw.file;
          uartBacklog = [];
          broadcast({ t: "clear" });
          startQemu("firmware switched");
        });
        break;
      }
      case "restore_flash": {
        const file = path.join(opt.cache, opt.flash);
        if (!existsSync(file + ".pristine")) break;
        restartWith("restoring the flash image", () => {
          copyFileSync(file + ".pristine", file);
          sys(`flash restored from ${opt.flash}.pristine`);
          startQemu("flash restored");
        });
        break;
      }
      case "power":
        if (m.on) startQemu("power button in the page");
        else stopQemu("power button in the page");
        break;
    }
  });
});

http.listen(Number(opt.port), opt.host, () => {
  console.log(`[bridge] open http://${opt.host === "0.0.0.0" ? "localhost" : opt.host}:${opt.port}`);
  startQemu("bridge start");
});

for (const sig of ["SIGINT", "SIGTERM"]) {
  process.on(sig, () => {
    try { execFileSync("docker", ["rm", "-f", CONTAINER], { stdio: "ignore" }); } catch {}
    process.exit(0);
  });
}
