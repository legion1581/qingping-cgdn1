# Stock 4.8.5: temperature/humidity compensation and battery

Static analysis of stock's app (`miio_fw1`, flash 0x10000, from the 2026-12-18 backup). Our
port: `firmware/components/sensors/tcomp.c` (model) and `sensors.c` (humidity, battery). The C
port was checked against an independent Python re-implementation of the disassembly: identical
output, to 1e-5 °C, over warm and cold starts, battery, charging, charged and display-off runs.

**Confidence tags:**
- **[V]**: verified instruction by instruction in the disassembly.
- **[I]**: inferred, for example a name or meaning, or behaviour that relies on IDF defaults.

**ROM helpers.** Doubles are computed with the ROM libgcc routines `__adddf3`, `__subdf3`, `__muldf3`, `__divdf3`, `__floatsidf`, `__extendsfdf2`, `__truncdfsf2`, `__fixdfsi`, `__ltdf2` and `__gtdf2`. Floats use the FPU. `f_40096884` is `__divsf3`.

**Tick rate.** `delay_ms(x)` (`f_400eda9c`) calls `vTaskDelay(x/10)`, so the tick is 100 Hz and `vTaskDelay(100)` is 1 s. **[V]**

---

## 0. Data structures (all **[V]** for offsets; names come from the strings in `debugData` at `f_400d62d8`)

**`SysParam *G` (0x3ffc5ddc)**
- Protected by a mutex. `f_400e95e8(30)` takes it and returns `G`; `f_400e960c` gives it back.
- Fields:

| Offset | Type | Meaning |
|---|---|---|
| +0 | float | battery mV |
| +4 | u8 | battery % computed from voltage ("G4") |
| +5 | u8 | displayed / smoothed battery % ("G5") |
| +8 | u32 | charge state: 0 = on battery, 1 = charging, 2 = full on USB |
| +84 | s16 | SHT4x temperature ×100 (`g_iCurTemper`) |
| +86 | s16 | SHT4x RH ×100 |
| +116 | | device_status |
| +120 | | display_status (0 = display on) |
| +152 | float | final temperature |
| +156 | float | final RH |

**`Sensor *S` (0x3ffc39d8, from `f_400d520c`)**

| Offset | Meaning | JSON key |
|---|---|---|
| +0 u8 | battery % (= G5) | "battery" |
| +2 u16 | battery mV | |
| +6 u8 | charge status (0/1/2) | |
| +26 u16 | raw RH×100 | sensor_humidity |
| +40 s16 | raw T×100 | sensor_temperature |
| +42 u8 | sensor status | |
| +56 float | | `fixed_temperature` |
| +60 float | | `fixed_humidity` |
| +84 u8 | data-ready flag | |

**`CompState st` (0x3ffc5d88; its pointer is kept at 0x3ffc5dbc)**

| Offset | Value | Meaning |
|---|---|---|
| +0 s16 `on` | | turn-on / preheat time in s |
| +2 s16 `chg` | | "charging heat" time |
| +4 s16 | 13000 | max for the chargingdone curve |
| +6 s16 `dis` | | discharging time |
| +8 | 8000 | `on` max |
| +10 | 7000 | `chg` max |
| +12 | 3600 | `dis` max |
| +14 s16 `br` | | brightness accumulator, 0..2000 |
| +16 u8 `mode` | | 0 = on battery, 1 = charging, 2 = full |
| +17 s8 `bs` | | "batteryStart" |
| +20, +24, +28 | | its own copies of the preheating, charging and chargingdone models |

**`Sample T` (0x3ffc5d70)**
- Fields: +0 LCDBrightness, +2 turnOnDuration, +4 chargingDuration, +6 dischargingDuration, +8 WiFiStatus (**always written as 1**), +9 status, +12 float tempRaw, +16 float tempLast, +20 u8 batteryStart.

**Model manager (0x3ffc5d5c)**: holds pointers to 5 heap objects, built by `f_400e844c`.

**Config store (TLV) [V]**
- Kept in RAM at 0x3ffc4ed2 (2 KB) and loaded by `f_400ddea8` / `f_400ddd78` from the **`test` partition**.
- Two A/B pages, at 0x3D0000 and 0x3D1000. Magic 0x55AA/0xAA55 is checked, u32 length is at +4, records start at +8.
- Record format: `u32 id, u32 len, data[len]`.
- Read: `f_400de344(id, buf, len)`. It leaves `buf` untouched if the id is missing, so the caller's default stays.
- Write: `f_400de04c(id, buf, len)`.
- This unit's page at 0x3D0000 is valid; the one at 0x3D1000 is erased.

---

## 1. Temperature and humidity compensation

### 1.1 Tasks and rates [V]
- **`Sensor_Temp_Humi_Task` (`f_400e9320`)**
  - Every 500 ms (`vTaskDelay(50)`) it reads the SHT4x: I²C address 0x44, command 0xFD (high precision), both CRCs checked (`f_400f0d44`).
  - Conversion uses integer maths that truncates toward 0:
    - `T100 = (((raw_t*21875)>>13) - 45000)/10`
    - `RH100 = (((raw_h*15625)>>13) - 6000)/10`
    - RH is not clamped here.
  - Stores into G+84/G+86, S+40/S+26, and 0x3ffc5dce/0x3ffc5dcc.
  - After the **first** successful read it creates `Sensor_Temp_Humi_Temp_Fix_Task` once (`f_400e92f0`). So `g_iCurTemper` is valid at init.
- **`Sensor_Temp_Humi_Temp_Fix_Task` (`f_400e8d9c`)**
  - Runs the init once, then loops every **1 s** (`vTaskDelay(100)`).
  - All time counters in the model are therefore seconds (1 count per loop).

### 1.2 Persistent inputs (config-store ids) [V]

| id | name / meaning | default if absent | this unit |
|---|---|---|---|
| 22 | saved `st.on` (preheat seconds) | 3600 | 4672 |
| 23 | saved LCDBrightness (`st.br/20`) | 100 | 100 |
| 24 | **iPowerOffTemper** = `g_iCurTemper` (raw SHT T×100) at save time | 0 | 2676 (26.76 °C) |
| 26 | **charging_weight** = `mode==1 ? chg : (chg==0 ? -1 : -chg)` (`f_40226018`) | 0 | -1 |
| 67/68 | temperature_offset / temperature_zoom (s16) | 0 | 0/0 |
| 69/70 | humidity_offset / humidity_zoom (s16) | 0 | 0/0 |

- **Where iPowerOffTemper lives.** It is **not** in NVS or RTC memory. It is config-store record 24 in the `test` partition at 0x3D0000/0x3D1000.
- **Who writes it.** All four records (22/23/26/24) are written by `f_400e9224`, which logs "save_time: %d,%d,%d". It is called from:
  - the shutdown / power-off path (`data_handle`, "当前处于关机状态", meaning "currently in power-off state")
  - the reboot callback
  - factory-reset+shutdown
  - OTA install
  - `qp_system_reboot`

  That is 5 direct call sites plus 2 function-pointer references. [V for writes; I for the exact trigger names]
- **Offsets and zooms.** Ids 67-70 are re-read every loop, so app changes take effect within 1 s.

### 1.3 Heat-source models [V]

Each model is a piecewise polynomial in t (seconds), with the result divided by 10000 and given in °C.

**Model3** (preheating, charging, chargingdone; `f_400f22f8` → `f_400f2234`):
```
k = (t <= t1) ? 0 : 1                       // t2 is NOT checked in eval (state clamps t)
f(t) = (A[k] + B[3k]*t + B[3k+1]*t^2 + B[3k+2]*t^3) / 10000
```

**Model2** (discharging, bright; `f_400f2214` → `f_400f2164`):
```
t = min(t, tmax)
f(t) = (K + c0*t + c1*t^2 + c2*t^3) / 10000
```

Constants. The tables are at 0x3f4070e8 to 0x3f4071d8, duplicated at 0x3f4071d8 to 0x3f407290; all values are IEEE doubles exactly as stored:

| model | t1, t2 / tmax | A[0], A[1] (or K) | B[0..2] (seg0) | B[3..5] (seg1) |
|---|---|---|---|---|
| preheating | 1200, 8000 | 10.288467313132514, -24778.832215649065 | -63.89875545624044, 0.038722865402681175, -9.578169525070734e-06 | -14.76911061946425, 0.002048246327797731, -9.423988878154432e-08 |
| charging | 2000, 7000 | -5.895304541018959, -50136.197864496324 | -111.93648927230642, 0.09037562449514912, -2.8655718423920007e-05 | -6.100628223515754, 0.0006464288432308507, 0.0 |
| chargingdone | 6000, 13000 | -60292.9664820073, -302448.55028207874 | 6.841134842508077, -0.0016753264405149615, 2.2600454574472906e-07 | 84.8684530552672, -0.007906957677746823, 2.438464861143075e-07 |
| discharging | tmax 3600 | K = 16.32204328517696 | c = 8.456100837633594, -0.004002620029362993, 5.993886915689473e-07 | |
| bright | tmax 100 | K = 0 | c = -100.0, 0, 0 (so f = -0.01·LCD%) | |

**Sample values** (°C):
- pre: 0 at 0 s, -2.65 at 600, -3.75/-3.97 at 1200/1201, -5.58 at 3600, -5.87 at 4672, -6.01 at 8000.
- chg: -5.02 at 1000, **-9.16 at 2000 / -5.98 at 2001**, -6.12 at 7000.
- done: -6.03 at 0, -3.07/-2.52 at 6000/6001, +0.03 at 13000.
- dis: +0.38 at 600, +0.65 at 3600.
- bright: -1.0 at 100 %.

The segments are not continuous at t1; the charging model jumps by 3.2 °C. That is how stock behaves.

### 1.4 Init (`f_400e8d9c` start → `f_400e8330`) [V]
```c
cfg22=3600, cfg23=100, cfg24=0, cfg26=0;  cfg_read(26,&cfg26); cfg_read(22,&cfg22); cfg_read(23,&cfg23); cfg_read(24,&cfg24);
g_iCurTemper = G->T100;                  // first SHT reading
log("tempe_compensation_init g_iCurTemper:%d iPowerOffTemper:%d", g_iCurTemper, cfg24);
float diff = (float)((g_iCurTemper - cfg24) / 100.0);
build models; st = {on=0,chg=0,S4=13000,dis=0,S8=8000,S10=7000,S12=3600,br=0,mode=2,bs=0}; tempLast=-100.0f;
// f_400e8960: equivalent preheat time
if (diff >= 0) r = cfg22;                                   // board not cooler than at power-off
else { float f1 = (float)pre(cfg22) - diff;
       if (f1 >= 0) r = 0;                                  // cooled by >= |pre(cfg22)|: full cold start
       else { r = cfg22; for (i=0; i<cfg22; i+=60) if (pre(i) < f1) { r=i; break; } } }
st.on = min(r, 8000);
// f_400e8c6c: brightness accumulator
a = cfg23*20; if (st.on < cfg22) a = (int)((1.0 - (double)(cfg22-st.on)/8000) * a);  st.br = min(a, 2000);
// f_4022603c: charging weight
w = cfg26; st.mode = 1; if (w < 0) { w = -w; st.mode = 2; }
if (st.on < cfg22) w = st.on - cfg22 + w;   st.chg = clamp(w, 0, 7000);
```

### 1.5 Every second (`f_400e8380`, `f_400e8adc`, `f_400e8d10`, `f_400e85dc`) [V]

**Inputs read under the G mutex:**
- `Traw = G->T100/100.0`
- `state = G->charge_state` (0/1/2)
- `batt = G->batt_pct` (G4)
- `bright_target = (G->display_status==0) ? 100 : 0`

**Not inputs:** Wi-Fi, CPU state, time since boot (other than through `on`), and the battery voltage.

```c
st.on = min(st.on+1, 8000);
c = ceff();          // f_400e8920: mode==1 ? st.chg : (s16)trunc(13000 - (float)st.chg*13000/7000)
switch (state) {
case 0:  if (c > 0.8*13000) st.bs = 0;
         if (st.mode==1) st.chg = min(to_done(c), 7000);
         st.dis = min(st.dis+1, 3600);  st.chg = max(st.chg-1, 0);  break;
case 1:  if (st.mode != 1) { if (st.mode==0 && c > 0.7*13000) st.bs = batt;
                             st.chg = min(to_chg(c), 7000); }
         st.chg = min((int)(1*200.0/(200-st.bs) + st.chg), 7000);   // fixdfsi each step: +1/s unless bs>=100 (+2)
         st.dis = max(st.dis-2, 0);  break;
case 2:  if (c > 0.8*13000) st.bs = 0;
         if (st.mode==1) st.chg = min(to_done(c), 7000);
         st.chg = max(st.chg-1, 0);  st.dis = max(st.dis-1, 0);  break;
}
st.mode = state;                                   // (any other value: only mode stored)
// to_done(c) [f_400e89e4]: if c>=7000 return 7000; v=(float)chg(c); for(i=0;i<13000;i+=10) if(done(i)>v) return (s16)trunc((float)((13000-i)*7000)/13000); return c;
// to_chg(c)  [f_400e8a74]: if c>=13000 return 0;   v=(float)done(c); for(i=0;i<7000;i+=10) if(chg(i)<v) return i; return c;
// brightness slew [f_400e8d10]: if (st.br/20 < tgt) st.br++; if (tgt < st.br/20) st.br--; st.br = clamp(st.br,0,2000);
LCD = st.br/20;  bs = clamp(st.bs,0,100);  T.tempLast = tempLast;  T.WiFiStatus = 1;
p = pre(st.on);  cc = (st.mode==1) ? chg(st.chg) : done(ceff());  d = dis(st.dis);  b = bright(LCD);
float x = (float)((float)((float)(Traw + p) + d) + b);          // without charging term
float y = (float)(cc * (300 - bs) / 300.0 + x);                 // displayed temperature
if (-100.0f < tempLast) {                                      // first sample: no limit
   if (y < tempLast && tempLast - y > 3.0f) y = (float)(tempLast - 0.3);
   else if (tempLast < y && y - tempLast > 3.0f) y = (float)(tempLast + 0.3);
}
tempLast = y;
```

**Caller (`f_400e8d9c`) after the model:**
```c
Tc = y;                                            // stored 0x3ffc5db4
double Tr = g_iCurTemper/100.0;
float RH = (float)(RH100/100.0 * exp((Tr - x)*4283.78 / (x + 220.12) / (Tr + 220.12)));   // uses x, not y!
if (RH100 > 5500) RH = (float)(RH * 0.9);          // raw RH > 55.00 %
if (RH > 99.9f) RH = 99.9f;
if (Tc < 0) Tc = 0;  else if (Tc > (state ? 40.0f : 50.0f)) Tc = state ? 40.0f : 50.0f;   // 40 while on USB (state!=0)
// user calibration (ids 67..70), signed s16:
T = tzoom ? Tc + ((float)tzoom*Tc/100.0f + 5.0f)/10.0f : (float)(Tc + toff/100.0);
H = hzoom ? RH + ((float)hzoom*RH/100.0f + 5.0f)/10.0f : (float)(RH + hoff/10.0);
if (T < 0) T = 0;   H = (H < 0) ? 0 : (H > 99.9f ? 99.9f : H);
G->T_final = S->fixed_temperature = T;  G->H_final = S->fixed_humidity = H;  S->T100 = raw; S->RH100 = raw; S->ready = 1;
```

**Exact constant bit patterns:**

| Value | Bits |
|---|---|
| 4283.78 | `0x40B0BBC7AE147AE1` |
| 220.12 | `0x406B83D70A3D70A4` |
| 0.9 | `0x3FECCCCCCCCCCCCD` |
| 0.8 | `0x3FE999999999999A` |
| 0.7 | `0x3FE6666666666666` |
| 0.3 | `0x3FD3333333333333` |
| 300.0 | `0x4072C000…` |
| 200.0 | `0x40690000…` |
| 10000.0 | `0x40C38800…` |
| 3.0f | `0x40400000` |
| -100.0f | `0xC2C80000` |
| 99.9f | `0x42C7CCCD` |
| 50.0f | `0x42480000` |
| 40.0f | `0x42200000` |
| 5500 | `0x157C` |

**Notes on the humidity correction:**
- It is a Magnus-type saturation-vapour-pressure ratio. Its numerator is 17.62·243.12, but the denominators use **220.12, not 243.12**; that is what the firmware does. [V]
- The ×0.9 factor above 55 %RH (raw) is applied unconditionally. [V]

### 1.6 Emulator check
A Python re-implementation of the algorithm above gives:

- **This dump's config, warm branch.** Config is 22=4672, 24=2676, 26=-1, the sensor reads 27.5 °C (so diff ≥ 0), display on:
  - USB full: 20.66 °C at 1 s.
  - USB charging: falls to about 12.9 °C at 1800 s, then 14.4 °C at 7200 s.
- **Cold branch.** If the board reads ≥ 5.87 °C below the saved iPowerOffTemper at init, then `on=0`, `br=832` (LCD 41 %):
  - output is 27.12 at 1 s, 26.91 at 30 s, **26.78 at 50 s**, 26.72 at 60 s;
  - it then converges to about 20.5 after 2 h.

Your observation (27.5 shown as 26.8 shortly after boot) therefore matches **only the cold branch, about 40-55 s after boot**. That would happen if:
- the emulator's config store held a higher iPowerOffTemper (it is rewritten on every emulated shutdown or reboot), or
- the first emulated SHT reading was at least 5.9 °C lower than the saved value.

I could not check this without the emulator's live config store. [I]

### 1.7 Function addresses

| Address | Role |
|---|---|
| `f_400e8d9c` | Fix-task loop |
| `f_400e8330` | init |
| `f_400e844c` / `f_400e8764` | model and state constructors |
| `f_40226270` / `f_40226240` | Model3 / Model2 constructors |
| `f_400e8960` | equivalent preheat time |
| `f_400e8c6c` | brightness init |
| `f_4022603c` | charging-weight init |
| `f_400e8380` | per-second update |
| `f_400e8adc` | state machine |
| `f_400e8920` | `ceff` |
| `f_400e89e4` / `f_400e8a74` | curve-transfer searches |
| `f_400e88a4` | charging increment |
| `f_400e8d10` | brightness slew |
| `f_400e85dc` | combine and rate limit |
| `f_400f22f8` / `f_400f2234` | Model3 eval |
| `f_400f2214` / `f_400f2164` | Model2 eval |
| `f_401aa7b4` | `exp` |
| `f_400e9224` | save |
| `f_40225f40` .. `f_40226084` | small getters and setters |
| `f_400e9320` / `f_400f0d44` | SHT4x task / conversion |
| `f_400d62d8` | debugData JSON |
| `f_400dee00` | settings JSON (shows the 62-73 id map) |

---

## 2. Battery

### 2.1 ADC → mV (`f_400f19c4` init, `f_400f1b94` read) [V]

**Init:**
- `adc1_config_width(ADC_WIDTH_BIT_12=3)`
- `adc1_config_channel_atten(ADC1_CHANNEL_3, ADC_ATTEN_DB_11=3)`
- `esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_11, ADC_WIDTH_BIT_12, default_vref=1100, chars)`
- The return value picks the log line: 0 = EFUSE_VREF, 1 = EFUSE_TP, 2 = DEFAULT_VREF.

**Calibration library:**
- `esp_adc_cal` is unmodified IDF. The LUT tables `lut_adc1_low/high` (2240, 2297, … / 2657, …) and the Vref/TP coefficient tables are present at 0x3f40bdb0..0x3f40bf60.
- So the conversion is the IDF 4.0 algorithm, linear plus LUT correction for 11 dB.
- Priority is decided inside IDF: Two Point first, then eFuse Vref, then 1100 mV. Which one this unit uses depends on its eFuse, which is not in the flash dump. [I]

**Read:**
- 5 samples of `esp_adc_cal_raw_to_voltage(adc1_get_raw(3))`, with `vTaskDelay(1)` (10 ms) between them.
- `avg = sum/5`, integer.

**IIR filter (effectively dead code):**
```
if (prev > 3000) { if (fabs(prev-avg) < 70.0) avg = (prev+avg)>>1; }   prev = avg;   return avg*2;
```
`prev` holds the pin voltage (before ×2), which can never exceed 3000 mV on a Li-ion cell behind a 1:2 divider. So the result is simply `battery_mV = 2 × avg5`.

**Scaling:** there is no extra scale or offset; the divider factor is exactly ×2. [V]

**Second ADC channel (aside):**
- ADC1_CHANNEL_7 (GPIO35) is also characterized, at 2.5 dB.
- It is read only after `f_400f19a4` drives GPIO18 high, and gives `S+4 = mV/2`.
- It is not used for battery percent. Its purpose was not determined.

### 2.2 mV → percent (`f_400f1acc` on battery, `f_400f1b34` on USB) [V]

**Table** at 0x3f409826: 101 u16 values, index k = 0..100.
```
4200,4150,4140,4102,4080,4062,4050,4042,4034,4028,4023,4018,4014,4009,4004,3998,3991,3982,3973,3963,
3951,3940,3929,3916,3914,3907,3892,3882,3872,3861,3852,3844,3834,3826,3817,3808,3799,3790,3780,3771,
3761,3751,3741,3731,3721,3710,3700,3689,3679,3669,3659,3649,3639,3630,3622,3613,3605,3598,3590,3583,
3577,3570,3565,3566,3556,3550,3544,3537,3531,3526,3519,3513,3508,3502,3495,3489,3482,3475,3468,3460,
3452,3444,3434,3425,3415,3403,3392,3380,3366,3353,3342,3330,3319,3308,3295,3281,3266,3243,3213,3100,2900
```

**Lookup** (`lookup(mV)`):
```
p=?; for k in 0..99: if (tab[k] >= mV && mV >= tab[k+1]) p = 100-k;   // last match wins
```
Entries 62/63 (3565, 3566) are not monotonic, so 38 % is never produced and 3566 mV gives 37 %.

**On battery (`f_400f1acc`):**
- `p` is 100 if mV > 4199, otherwise `lookup` if mV > 2900, otherwise 0 if mV > 2500.
- If mV ≤ 2500, `p` stays 100, so the latch below keeps the previous value.
- Latch `min_pct` (0x3ffbde80): `if (min_pct >= p) min_pct = p; return min_pct;`. The value never rises.
- `min_pct` is reset to 100 on USB unplug.

**On USB (`f_400f1b34`):**
- `p` is 100 if mV > 4199, otherwise 0 if mV ≤ 2900, otherwise `lookup`.
- Latch `max_pct` (0x3ffc7a50): the value never falls. It is reset to 0 on plug-in.

**Battery task (`f_400f1c90`, 1 s loop)**
- Every second:
  - `G4 = p`
  - `G->mV = (float)mV`
  - `S->mV = mV`
  - The charge state is updated:

    | Condition | State |
    |---|---|
    | GPIO34 high | 0, on battery |
    | GPIO34 low (USB present) and (mV > 4050 or GPIO35 high) | 2, full |
    | GPIO35 low and mV ≤ 4050, coming from 0 | 1, charging (after a 300 ms recheck) |
    | GPIO35 low and mV ≤ 3949, coming from 2 | 1, charging |

    `S->status` mirrors the state.
- **Displayed % (G5 = S->battery, smoothing):**
  - Counter `cnt` (0x3ffbde82, starts at -1) counts seconds since the last USB plug or unplug.
  - If `|G5-G4| > 50` or `≤ 2`, or `cnt ≥ 1200`, or `cnt` is negative: `G5 = G4` immediately.
  - Otherwise, if `cnt > 20` and `cnt % 30 == 0`: G5 moves one step toward G4.
    - G5++ only while on USB, G5-- only while on battery.
- **Low-battery power-off** (`f_400e9b10`, logs "normal power off"):
  - Happens on battery when `G4 < 5`, or when `G4 < 7 && G5 ≤ 19`.
  - Only if device_status is 4, 5 or 13.
  - Unplugging while device_status == 2 (power-off charging) also powers the device off.
- **Boot restore:**
  - If config ids 53 (G4) and 54 (G5) are present and not 0 or 255, they seed G4, G5 and S->battery.
  - While charging, they win over the voltage estimate if that differs from saved id 53 by more than 20.
  - **No code in this build writes ids 53 or 54.** All 133 `f_400de04c` calls use constant ids and none is 53 or 54. This unit has neither record, so the restore is effectively inactive. [V]
- **Relation to the temperature code:**
  - "charging_weight", "sample_batteryStart" and "percentage"/"percent" are not part of the battery-% maths.
  - The first two belong to the temperature model; "percentage" and "percent" are HomeKit and miio property names.
  - The only way battery % affects temperature is `st.bs`, through the weight (300−bs)/300 on the charging term. [V]

### 2.3 Per-unit battery calibration storage
- **Config store (`test` partition 0x3D0000):** none. All 46 records on this unit are listed by id; the only battery-related ids the code knows (53/54) are saved percentages, not calibration, and are absent. [V]
- **Strings and NVS:** the app has no battery, Vref or ADC NVS keys. The "store calibration data/mac/version" strings are the PHY RF calibration. [V]
- **Hard-coded thresholds:** 4199, 4050, 3949, 2900 and 2500 mV are all fixed constants. [V]

**Conclusion:** the only per-unit ADC calibration is the eFuse (TP or Vref), used through stock `esp_adc_cal`.

---

## Not determined / open
- Which eFuse calibration this unit has. That needs an eFuse read; the flash dump cannot show it.
- Whether the emulator hit the cold-start branch. That needs its live config store, ids 22/24.
- The meaning of device_status values 2/4/5/13, and of GPIO35 as charger STAT. The levels are verified; the semantic names are inferred.
- The purpose of ADC1_CH7 / GPIO18.
