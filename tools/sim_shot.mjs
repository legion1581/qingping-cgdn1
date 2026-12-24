#!/usr/bin/env node
// Drive the simulator over the bridge WebSocket and save screenshots of the OLED.
//
//   node tools/sim_shot.mjs [--url ws://127.0.0.1:8080/ws] [--out DIR] [--scale 3] STEP...
//
// Steps run in order:
//   wait:MS            sleep
//   shot:NAME          save the current frame as DIR/NAME.png
//   next / prev        swipe one page (finger toward the left end = next, as stock)
//   tap:POS            short touch at strip position POS (0x09 right end .. 0xE1 left end)
//   hold:POS:MS        touch and hold at POS for MS
//   button:MS          press the back button for MS
//   uart:TEXT          wait (up to 60 s) until a UART line contains TEXT
//   env:K=V,K=V        set the simulated environment (co2, temp, rh, pm1, pm25, pm10, vbat_mv, ...)
//   usb:0 / usb:1 / usb:1:1   battery only / on USB / on USB and charging
// Each shot also writes NAME.fb (the raw 4-bit panel buffer) and prints the LED colour.
//
// Needs Node 22+ (global WebSocket, zlib.crc32). Writes RGB PNGs coloured like the page.
import { mkdirSync, writeFileSync } from "node:fs";
import path from "node:path";
import zlib from "node:zlib";

const args = process.argv.slice(2);
let url = "ws://127.0.0.1:8080/ws";
let out = ".";
let scale = 3;
const steps = [];
for (let i = 0; i < args.length; i++) {
  if (args[i] === "--url") url = args[++i];
  else if (args[i] === "--out") out = args[++i];
  else if (args[i] === "--scale") scale = Number(args[++i]);
  else steps.push(args[i]);
}
mkdirSync(out, { recursive: true });

let frame = null;
let led = null;
let uartLines = [];
const ws = new WebSocket(url);
const send = (m) => ws.send(JSON.stringify(m));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

ws.addEventListener("message", (ev) => {
  let m;
  try { m = JSON.parse(ev.data); } catch { return; }
  if (m.t === "fb") frame = m;
  if (m.t === "led") led = m;
  if (m.t === "uart") uartLines.push(...m.s.split("\n"));
  if (uartLines.length > 5000) uartLines = uartLines.slice(-2000);
});

function png(m) {
  const W = 160 * scale, H = 128 * scale;
  const raw = Buffer.alloc((W * 3 + 1) * H);
  const data = m && m.on && m.data ? Buffer.from(m.data, "base64") : null;
  const gain = data ? 0.35 + 0.65 * ((m.contrast ?? 208) / 255) : 0;
  for (let Y = 0; Y < H; Y++) {
    raw[Y * (W * 3 + 1)] = 0;
    const y = Math.floor(Y / scale);
    for (let X = 0; X < W; X++) {
      const x = Math.floor(X / scale);
      let v = 0;
      if (data) {
        const b = data[y * 80 + (x >> 1)];
        v = Math.pow(((x & 1) ? b >> 4 : b & 15) / 15, 0.85) * gain;
      }
      const o = Y * (W * 3 + 1) + 1 + X * 3;
      raw[o] = 225 * v; raw[o + 1] = 238 * v; raw[o + 2] = 255 * v;
    }
  }
  const chunk = (type, body) => {
    const len = Buffer.alloc(4); len.writeUInt32BE(body.length);
    const tb = Buffer.concat([Buffer.from(type), body]);
    const crc = Buffer.alloc(4); crc.writeUInt32BE(zlib.crc32(tb) >>> 0);
    return Buffer.concat([len, tb, crc]);
  };
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(W, 0); ihdr.writeUInt32BE(H, 4);
  ihdr[8] = 8; ihdr[9] = 2; // 8-bit RGB
  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    chunk("IHDR", ihdr), chunk("IDAT", zlib.deflateSync(raw)), chunk("IEND", Buffer.alloc(0)),
  ]);
}

let lastPos = 0;
function touch(down, pos) {
  const dir = !down || pos === lastPos ? 0 : pos > lastPos ? 0x08 : 0x04;
  lastPos = pos;
  send({ t: "touch", down, pos, dir });
}
async function gesture(from, to, ms, holdMs = 0) {
  const n = Math.max(1, Math.round(ms / 15));
  touch(true, from);
  for (let i = 1; i <= n; i++) {
    await sleep(ms / n);
    touch(true, Math.round(from + ((to - from) * i) / n));
  }
  if (holdMs) await sleep(holdMs);
  touch(false, to);
}

ws.addEventListener("open", async () => {
  for (const s of steps) {
    const [cmd, a, b] = s.split(":");
    if (cmd === "wait") await sleep(Number(a));
    else if (cmd === "shot") {
      const f = path.join(out, `${a}.png`);
      writeFileSync(f, png(frame));
      // The raw panel buffer too (160 x 128, 4-bit, low nibble = even x), for glyph work.
      if (frame && frame.on && frame.data) writeFileSync(path.join(out, `${a}.fb`), Buffer.from(frame.data, "base64"));
      const l = led ? ` led ${led.r},${led.g},${led.b}` : "";
      console.log(`shot ${f}${frame && frame.on ? "" : " (display off)"}${l}`);
    } else if (cmd === "usb") {
      // usb:0 battery only, usb:1 on USB, usb:1:1 on USB and charging
      send({ t: "usb", on: a === "1", charging: b === "1" });
    } else if (cmd === "env") {
      // env:co2=1234,pm25=56 -> the simulated environment
      const e = {};
      for (const kv of a.split(",")) { const [k, v] = kv.split("="); e[k] = Number(v); }
      send({ t: "env", env: e });
    } else if (cmd === "next") await gesture(0x40, 0xb0, 140);  // as the page's arrow keys
    else if (cmd === "prev") await gesture(0xb0, 0x40, 140);
    else if (cmd === "tap") await gesture(Number(a), Number(a), 60);
    else if (cmd === "hold") await gesture(Number(a), Number(a), 30, Number(b));
    else if (cmd === "button") { send({ t: "button", down: true }); await sleep(Number(a)); send({ t: "button", down: false }); }
    else if (cmd === "uart") {
      const t0 = Date.now();
      uartLines = [];
      while (!uartLines.some((l) => l.includes(a)) && Date.now() - t0 < 60000) await sleep(200);
      console.log(uartLines.some((l) => l.includes(a)) ? `uart: saw "${a}"` : `uart: timeout waiting for "${a}"`);
    } else console.log(`unknown step ${s}`);
  }
  ws.close();
  process.exit(0);
});
ws.addEventListener("error", (e) => { console.error(`websocket: ${e.message || e}`); process.exit(1); });
