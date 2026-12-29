# Hardware Documentation & Pinout Maintenance (`docs/`)

This directory contains standalone, commit-friendly hardware reference docs for the **Screenie** project (**Waveshare ESP32-C6-LCD-1.47**).

## Files

- [`esp32-c6-pinout.html`](esp32-c6-pinout.html) — Standalone interactive vector SVG pinout, breadboard wiring visualizer, and bidirectional cross-reference table. Zero external dependencies; opens directly via `file://`.

## When to Update `esp32-c6-pinout.html`

Keep `esp32-c6-pinout.html` in sync whenever pin assignments or external hardware change in:

- `src/hal/board.hpp` — Project-specific peripherals (e.g., `Buzzer`, `Rfid`, `LedStrip`, `Display`, `SpiBus`).
- `src/hal/board.cpp` — Compile-time `static_assert` pin ownership table.
- `main/screenie_hardware.cpp` — Peripheral initialization (I2C addresses, LED strip model/count, driver notes).
- `deps/halpp/src/halpp/config_defaults.hpp` — Default ESP32-C6 onboard pins (`#if CONFIG_IDF_TARGET_ESP32C6`).

## How to Update Pin Assignments

All hardware data lives near the top of the main `<script>` block inside `docs/esp32-c6-pinout.html` (Section `1. HARDWARE MODEL`):

1. **`HEADER_PINS`** — The 18 physical 2.54 mm header pins (`2 × 9`).
   - Do **not** reorder `undersideSide` or `rowIdx` unless migrating to a different PCB revision; they encode the physical Waveshare silkscreen geometry:
     - Underside **left** (`rowIdx` `0..8`, antenna → USB-C): `9, 18, 19, 20, 23, 12, 13, RXD (GPIO17), TXD (GPIO16)`
     - Underside **right** (`rowIdx` `0..8`, antenna → USB-C): `5, 4, 3, 2, 1, 0, 3V3, GND, 5V`
   - To assign or change a peripheral on a header pin, edit its `defaultAssign` object:
     ```js
     defaultAssign: {
       label: "I2C SDA",                  // Short signal name shown on callouts & cards
       group: "PN532 RFID (I2C 0x24)",    // Shared group name merges wires into one Peripheral Card
       wireColor: "#06b6d4",              // Dupont jumper color (use WIRE_PALETTE hex values)
       symbol: "I2CConfig::PIN_SDA",      // Matching C++ symbol from board.hpp / config_defaults.hpp
       note: "400 kHz I2C bus data line", // Extra voltage/pull-up/address context
       active: true                       // true = draws breadboard jumper wire & peripheral card
     }
     ```
   - To mark a GPIO as **Free / Available**, set `label: ""`, `group: ""`, `symbol: ""`, `active: false`, and `wireColor: "#22c55e"`.
   - If a new assignment shares a strapping, USB, or onboard TF-card pin (`GPIO4`, `GPIO5`, `GPIO9`, `GPIO12`, `GPIO13`), update its `caution` string so the warning badge stays accurate.

2. **`INTERNAL_GPIOS`** — Onboard-only pins not broken out to the headers (`GPIO6, 7, 8, 14, 15, 21, 22`). Update if onboard peripheral usage or notes (e.g. SPI clock speed, backlight PWM frequency/default) change.

3. **`ONBOARD_MODULES`** — Clickable PCB components (`mod-antenna`, `mod-mcu`, `mod-xtal`, `mod-mosfet`, `mod-ldo`, `mod-tf`, `mod-rst`, `mod-boot`, `mod-usb`, `mod-lcd`, `mod-rgb`). Update their `details` rows if hardware behavior or conflict notes change.

4. **Bump `STORAGE_KEY` if you want updated defaults to take effect immediately** for users who already saved custom edits in `localStorage`:
   - Current key: `const STORAGE_KEY = "screenie-esp32c6-pinout-v1";` → increment suffix (`-v2`, `-v3`, …) when changing committed Screenie defaults so stale browser-cached assignments don't hide the new defaults.
   - Note: users can also click **Config / C++ → Reset to Screenie Defaults** at any time without bumping the key.

## Physical & SVG Layout Invariants

Preserve these invariants when editing the SVG renderer:

- **Coordinate scale**: `1 mm = 10 SVG units`. Header pitch is `PITCH = 25.4` (2.54 mm). PCB outline is `203.2 × 363.7` centered at `(0, 0)`.
- **Breadboard alignment**: Header columns sit at `x = ±88.9` (`±3.5 × PITCH`), landing on real breadboard columns **C** and **H** (Rows `3..11`), leaving tie-points **A–B** on the left and **I–J** on the right.
- **Horizontal mirroring (Flip)**:
  - **Underside (Photo)** view: antenna up, USB-C down, `RST` bottom-left, `BOOT` bottom-right, TF slot inserts from left.
  - **Top / Screen-Up (Breadboard)** view: horizontally mirrored across `x = 0` (`effectiveSide()` swaps `"left"` ↔ `"right"`), so `BOOT` is bottom-left, `RST` is bottom-right, and the TF slot inserts from the right underneath.
- **Non-overlapping Breadboard lanes**: Keep the four horizontal zones strictly separated so labels and peripheral cards never collide regardless of how many pins are assigned:
  1. Breadboard body: `x = -250 .. +250`
  2. Pin Reference Strip (all 9 rows aligned 1:1): `x = ±262 .. ±354`
  3. Jumper wire routing channel: `x = ±354 .. ±396`
  4. Peripheral Cards: `x = ±396 .. ±594`
- **No external dependencies**: Keep all CSS, SVG, and JS inline so the file works offline over `file://` and stays easy to review in git diffs.

## Verification Checklist

After editing `docs/esp32-c6-pinout.html`:

1. Validate embedded JavaScript syntax:
   ```powershell
   node -e "const fs=require('fs'),h=fs.readFileSync('docs/esp32-c6-pinout.html','utf8');[...h.matchAll(/<script>([\s\S]*?)<\/script>/g)].forEach((m,i)=>{new Function(m[1]);console.log('Script',i,'OK');});"
   ```
2. Open `docs/esp32-c6-pinout.html` in a browser and check:
   - **Underside (Photo)** view: pin order matches physical board; no overlap between pin silkscreen labels and onboard chips/TF slot.
   - **Screen Up (Breadboard)** view: headers mirror correctly; jumper wires connect cleanly to peripheral cards and power rails; Left/Right cross-reference table headers flip to match.
   - **Rotate** (`0° / 90° / 180° / 270°`): callout text stays upright at `180°` and fits within the viewport on `Fit`.
   - **Config / C++** modal: JSON, C++ `board.hpp` snippet, and Markdown table match your edits.
   - Zero browser console errors.
