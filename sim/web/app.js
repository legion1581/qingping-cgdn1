// Browser side of the CGDN1 simulator: draws what the emulated panel shows and turns
// pointer / keyboard input into touch-strip, button and environment messages.

const $ = (id) => document.getElementById(id);
const screen = $("screen");
const ctx = screen.getContext("2d");
const image = ctx.createImageData(160, 128);

// Touch strip position range seen on hardware: about 0x09 at the right end to 0xE1 at the
// left end (position increases toward the LEFT: nemethhh's notes on stock 4.8.5).
const POS_LOW = 0x09;
const POS_HIGH = 0xe1;

let ws;
let lastLevels = 0n;

// ------------------------------------------------------------------- socket

function connect() {
  ws = new WebSocket(`ws://${location.host}/ws`);
  ws.onopen = () => setChip($("conn"), "connected", "on");
  ws.onclose = () => {
    setChip($("conn"), "bridge offline", "off");
    setTimeout(connect, 1000);
  };
  ws.onmessage = (ev) => {
    const m = JSON.parse(ev.data);
    switch (m.t) {
      case "fb": drawFrame(m); break;
      case "led": drawLed(m); break;
      case "gpio": drawPins(BigInt("0x" + m.level)); break;
      case "uart": appendUart(m.s, m.src || "u0"); break;
      case "sys": appendSys(m.s); break;
      case "clear": uart.textContent = ""; break;
      case "status": applyStatus(m); break;
    }
  };
}

function send(obj) {
  if (ws && ws.readyState === 1) ws.send(JSON.stringify(obj));
}

function setChip(el, text, cls) {
  el.textContent = text;
  el.className = "chip " + (cls || "");
}

// ------------------------------------------------------------------- screen

function drawFrame(m) {
  const px = image.data;
  if (!m.on || !m.data) {
    px.fill(0);
    for (let i = 3; i < px.length; i += 4) px[i] = 255;
    ctx.putImageData(image, 0, 0);
    return;
  }
  const raw = atob(m.data);
  // Contrast scales the panel's brightness (0x80 after reset, 0xD0 in the stock init).
  const gain = 0.35 + 0.65 * (m.contrast / 255);
  for (let y = 0; y < 128; y++) {
    for (let x = 0; x < 160; x++) {
      const b = raw.charCodeAt(y * 80 + (x >> 1));
      const lvl = (x & 1) ? b >> 4 : b & 15;
      const v = Math.pow(lvl / 15, 0.85) * gain;
      const o = (y * 160 + x) * 4;
      px[o] = 225 * v;
      px[o + 1] = 238 * v;
      px[o + 2] = 255 * v;
      px[o + 3] = 255;
    }
  }
  ctx.putImageData(image, 0, 0);
}

// The LED is a light bar behind the glass: dark when off; when lit, the hue of the channel
// mix at full saturation (it looks that way on the device even at low duty), with a glow.
function drawLed({ r, g, b }) {
  const led = $("led");
  if (!r && !g && !b) {
    led.style.background = "#101012";
    led.style.boxShadow = "none";
    led.style.opacity = "1";
    return;
  }
  // Hue from the channel ratios, glow from the strongest channel's duty (0..100 %).
  const peak = Math.max(r, g, b);
  const c = `rgb(${Math.round((255 * r) / peak)}, ${Math.round((255 * g) / peak)}, ${Math.round((255 * b) / peak)})`;
  led.style.background = c;
  led.style.boxShadow = `0 0 ${8 + peak / 3}px ${1 + peak / 25}px ${c}, 0 0 3px ${c}`;
  led.style.opacity = String(0.7 + Math.min(peak, 50) / 170);
}

// --------------------------------------------------------------------- pins

const PINS = [
  [23, "latch"], [13, "rail A"], [18, "rail B (fan stop)"],
  [2, "OLED DC"], [22, "OLED RST"], [15, "OLED CS"],
  [32, "touch INT"], [36, "button"], [34, "USB (low)"],
  [35, "charge (low)"], [25, "LED R"], [21, "LED G"], [19, "LED B"],
];
function drawPins(levels) {
  lastLevels = levels;
  $("pins").innerHTML = PINS.map(([n, name]) => {
    const hi = (levels >> BigInt(n)) & 1n;
    return `<div class="pin ${hi ? "hi" : ""}"><i></i><b>${n}</b> ${name}</div>`;
  }).join("");
}

// --------------------------------------------------------------------- UART

const uart = $("uart");
const ANSI = /\x1b\[(?:0;)?(\d+)m/g;
// One block per message, tagged with its source (u0 / u1 / sim) for the margin colour and
// the filters. The bridge sends whole lines, so colour codes are never split.
function appendUart(s, src) {
  const atBottom = uart.scrollTop + uart.clientHeight >= uart.scrollHeight - 30;
  const esc = s.replace(/\r/g, "").replace(/\n$/, "")
    .replace(/[&<>]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;" })[c]);
  const html = esc.replace(ANSI, (_, code) => (code === "0" ? "</span>" : `<span class="c${code}">`));
  const block = document.createElement("span");
  block.className = `src-${src}`;
  block.innerHTML = html;
  uart.appendChild(block);
  while (uart.childNodes.length > 3000) uart.removeChild(uart.firstChild);
  if (atBottom) uart.scrollTop = uart.scrollHeight;
}
function appendSys(s) {
  appendUart(s, "sim");
}
for (const box of document.querySelectorAll(".filters input")) {
  box.onchange = () => uart.classList.toggle(`hide-${box.dataset.src}`, !box.checked);
}
$("btnClear").onclick = () => (uart.textContent = "");

// ------------------------------------------------------------------ status

function applyStatus(m) {
  const p = m.power;
  setChip($("power"), p === "on" ? "on" : p === "starting" ? "booting" : "off",
          p === "on" ? "on" : p === "starting" ? "wait" : "off");
  $("offLabel").style.display = p === "off" ? "flex" : "none";
  $("btnPower").textContent = p === "off" ? "Power on" : "Power off";
  $("usb").checked = m.usb;
  const sel = $("firmware");
  const opts = (m.firmwares || []).map((f) => `<option value="${f.id}">${f.label}</option>`).join("");
  if (sel.dataset.opts !== opts) {
    sel.innerHTML = opts;
    sel.dataset.opts = opts;
  }
  sel.value = m.firmware;
  $("charging").checked = m.charging;
  if (!envBuilt) buildEnv(m.env);
}

$("usb").onchange = () => send({ t: "usb", on: $("usb").checked, charging: $("charging").checked });
$("charging").onchange = () => send({ t: "usb", on: $("usb").checked, charging: $("charging").checked });
$("btnReset").onclick = () => send({ t: "reset" });
$("firmware").onchange = () => send({ t: "firmware", id: $("firmware").value });
$("btnRestore").onclick = () => {
  if (confirm("Restore this image's flash to how it was built? Its settings are lost.")) {
    send({ t: "restore_flash" });
  }
};
$("btnPower").onclick = () => send({ t: "power", on: $("btnPower").textContent === "Power on" });

// --------------------------------------------------------------- environment

const ENV = [
  ["co2", "CO2", 400, 5000, 10, "ppm"],
  ["temp", "Temperature", -10, 45, 0.1, "°C"],
  ["rh", "Humidity", 0, 100, 1, "%"],
  ["pm25", "PM2.5", 0, 500, 1, "µg/m³"],
  ["pm10", "PM10", 0, 600, 1, "µg/m³"],
  ["pm1", "PM1.0", 0, 400, 1, "µg/m³"],
  ["vbat_mv", "Battery", 3000, 4250, 10, "mV"],
  ["heat_sht", "SHT4x self-heat", 0, 12, 0.1, "°C"],
  ["heat_scd", "SCD40 self-heat", 0, 12, 0.1, "°C"],
];
let envBuilt = false;
let envTimer;
function buildEnv(env) {
  envBuilt = true;
  $("env").innerHTML = ENV.map(([k, label, min, max, step, unit]) =>
    `<div class="slider"><label for="e_${k}">${label}</label>
     <input type="range" id="e_${k}" min="${min}" max="${max}" step="${step}" value="${env[k]}">
     <output id="o_${k}">${env[k]} ${unit}</output></div>`).join("");
  for (const [k, , , , , unit] of ENV) {
    $(`e_${k}`).oninput = () => {
      $(`o_${k}`).textContent = `${$(`e_${k}`).value} ${unit}`;
      clearTimeout(envTimer);
      envTimer = setTimeout(() => {
        const e = {};
        for (const [kk] of ENV) e[kk] = Number($(`e_${kk}`).value);
        send({ t: "env", env: e });
      }, 60);
    };
  }
}

// --------------------------------------------------------------- touch strip

const strip = $("strip");
const finger = $("finger");
let touching = false;
let lastPos = 0x8c;
let lastSent = 0;

function posFromEvent(ev) {
  const r = strip.getBoundingClientRect();
  const f = Math.min(1, Math.max(0, (ev.clientX - r.left) / r.width));
  finger.style.left = `${f * 100}%`;
  return Math.round(POS_HIGH - f * (POS_HIGH - POS_LOW));   // left end = high position
}

function touch(down, pos) {
  const dir = !down || pos === lastPos ? 0 : pos > lastPos ? 0x08 : 0x04;
  lastPos = pos;
  send({ t: "touch", down, pos, dir });
}

strip.addEventListener("pointerdown", (ev) => {
  strip.setPointerCapture(ev.pointerId);
  touching = true;
  finger.style.display = "block";
  touch(true, posFromEvent(ev));
});
strip.addEventListener("pointermove", (ev) => {
  if (!touching) return;
  const now = performance.now();
  if (now - lastSent < 12) return;
  lastSent = now;
  touch(true, posFromEvent(ev));
});
function release(ev) {
  if (!touching) return;
  touching = false;
  finger.style.display = "none";
  touch(false, posFromEvent(ev));
}
strip.addEventListener("pointerup", release);
strip.addEventListener("pointercancel", release);

// A scripted gesture: finger down at `from`, moved to `to` over `ms`, then lifted.
async function gesture(from, to, ms, holdMs = 0) {
  const steps = Math.max(1, Math.round(ms / 15));
  touch(true, from);
  for (let i = 1; i <= steps; i++) {
    await new Promise((r) => setTimeout(r, ms / steps));
    touch(true, Math.round(from + ((to - from) * i) / steps));
  }
  if (holdMs) await new Promise((r) => setTimeout(r, holdMs));
  touch(false, to);
}

// ------------------------------------------------------------------- button

const back = $("btnBack");
function button(down) {
  back.classList.toggle("held", down);
  send({ t: "button", down });
}
back.addEventListener("pointerdown", () => button(true));
back.addEventListener("pointerup", () => button(false));
back.addEventListener("pointerleave", () => back.classList.contains("held") && button(false));

// ----------------------------------------------------------------- keyboard

let spaceDown = false;
let lDown = false;
document.addEventListener("keydown", (ev) => {
  if (ev.target.tagName === "INPUT") return;
  if (ev.key === "ArrowLeft") gesture(0x40, 0xb0, 140);         // finger toward the left end
  else if (ev.key === "ArrowRight") gesture(0xb0, 0x40, 140);   // finger toward the right end
  else if ((ev.key === "l" || ev.key === "L") && !lDown) {
    lDown = true;                                              // hold the left end
    touch(true, 0xd8);
  }
  else if (ev.key === " " && !spaceDown) {
    spaceDown = true;
    button(true);
  } else return;
  ev.preventDefault();
});
document.addEventListener("keyup", (ev) => {
  if ((ev.key === "l" || ev.key === "L") && lDown) {
    lDown = false;
    touch(false, 0xd8);
  }
  if (ev.key === " " && spaceDown) {
    spaceDown = false;
    button(false);
  }
});

drawPins(0n);
connect();
