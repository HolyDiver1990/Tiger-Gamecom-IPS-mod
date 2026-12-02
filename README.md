# Tiger game.com IPS screen mod — touch screen kept

A 3.92" IPS screen for the Tiger game.com, driven by a Raspberry Pi Pico 2.
The original touch screen keeps working, the stock case window is not cut,
and no custom PCBs are used.

![Finished console](photos/5-finished.jpg)

> **This is a hobby project.** I did not try to make it perfect. The goal was
> simply to fit an IPS screen using the parts and tools I had at hand:
> point-to-point wiring, hot glue, tape. It works on my console. Treat this as
> notes from one build, not as a polished kit.

## How it works

The game.com sends its picture to the stock LCD over a simple serial bus
(4 data lines, a pixel clock and a frame sync). The Pico 2 listens to those
lines, rebuilds the 200×160 image and redraws it, scaled up, on an IPS panel.

- **Capture** is taken from [zwenergy/game.video](https://github.com/zwenergy/game.video)
  (PIO + DMA, 4-frame blending for the grey levels), moved to other GPIOs.
- **Panel output** is the same 8-bit parallel ST7796S setup as in my
  [Watara Supervision IPS mod](https://github.com/HolyDiver1990/Watara-Supervision-IPS-no-cut).
- **Calibration**: after the panel is glued in, the image position, size and
  rotation are set from a web page over USB and saved in the Pico's flash.
  No recompiling.

## Parts

| Part | Notes |
|---|---|
| Raspberry Pi Pico 2 (RP2350) | no headers, soldered directly |
| ER-TFT3.92-1 panel, no touch | 3.92", 320×320, ST7796S, 8080 8-bit parallel |
| FPC 40P 0.5 mm breakout | for the panel ribbon |
| MT3608 boost module | backlight |
| 1N5819 Schottky diode | Pico power (1N5817 also fine) |
| Resistors 2.2 kΩ ×6, 3.3 kΩ ×6 | input dividers, game.com → Pico |
| Thin insulated wire | I used MGTF 0.12 |
| Thin double-sided tape | to glue the touch glass to the panel |
| Hot glue, electrical tape / kapton | fixing and insulating everything inside |
| Small slide switch (optional) | see [Power switch](#power-switch-optional) |

## Wiring

All wiring is point to point. Pico pin numbers are **physical pins (1–40)**.

### Pico 2

![Pico 2 connections](wiring/pico2_connections.png)

### Panel (ER-TFT3.92-1, 40-pin breakout)

![Panel connections](wiring/panel_connections.png)

- Panel pins 4, 5, 13, 14 all go to Pico **3V3(OUT)** (pin 36) — four thin
  wires on one pin.
- IM0 = 1, IM1 = 1, IM2 = 0 selects 8080 8-bit mode. Without it the panel
  stays dark.
- GP16–GP21 must stay free for the game.com side.

### game.com display header

![game.com connector](wiring/gamecom_connector.png)

- The pad order is the one used by zwenergy/game.video. The two end pads are
  **5V** and **GND**; check with a multimeter which end is which before
  soldering.
- The game.com signals are 5 V logic. Each of the six lines goes through a
  **2.2 kΩ / 3.3 kΩ divider** placed at the Pico (≈3 V at the GPIO).
- DAT0–DAT3 must land on four **consecutive** GPIOs (GP16–GP19), the capture
  reads them as one 4-bit group.

### Power

- **Pico**: from the 5V pad of the display header, through a **1N5819**
  (anode to the pad, cathode to VSYS, pin 39). On my console this pad reads
  about 4.5 V. The diode stops the Pico's USB 5 V from back-feeding the
  console when you connect USB for calibration or flashing.
- **Backlight**: the MT3608 input is taken from the pads where the battery
  wires land on the board. The panel datasheet gives 15–16 V and 40 mA for the
  backlight. I run mine at **14 V** — first tested on a bench supply, then set
  the MT3608 to the same 14 V — and it is bright enough for me. Set the MT3608
  with **no load** first, and only then connect the panel.

## Firmware

Prebuilt `.uf2` for the Pico 2 is in [`release/`](release/). Hold BOOTSEL,
plug in USB, copy the file to the `RP2350` drive.

Source is in [`firmware/`](firmware/) (Pico SDK 2.2.0, board `pico2`).
Build it like any Pico SDK project (e.g. VS Code + Raspberry Pi Pico
extension → Compile).

What the firmware does:

- captures the game.com picture on GP16–GP21 (game.video PIO programs);
- blends the last 2–4 frames into grey levels (selectable);
- scales 200×160 to any size up to 320×320 (default 300×240, centred);
- the on-board LED blinks while frames arrive and stays solid with no signal.

## Calibration

[`tools/calibrate.html`](tools/calibrate.html) is a local page that talks to
the Pico over USB (Web Serial). Open it in **Chrome or Edge**, press
**Connect**, pick the Pico's port.

You can:

- move the image (arrows, steps of 1/5/10 px, keyboard arrows work too);
- change width / height, separately or together;
- rotate 0/90/180/270° (my panel sits ribbon-up, so mine is at 180°);
- show a red outline around the image, or a test grid that works without the
  console;
- choose how many frames are blended (2/3/4);
- **Save** to the Pico's flash;
- reboot the Pico into BOOTSEL to flash new firmware without reaching the
  button.

**Align to the touch screen, not just the window.** The touch screen knows
where the stock LCD pixels were. With the panel in place, tap the edges of the
menu icons with the stylus and move/scale the image until the taps land where
the icons are drawn.

## Mechanical notes

- **Touch glass.** The touch glass is held to its plastic frame with
  double-sided tape. I warmed it with a hot-air gun and peeled it off — it was
  easy. Then I glued the glass straight onto the new panel with thin
  double-sided tape. The old frame is not used.
- **Space for the Pico.** On the left there is a plastic base that held the
  stock LCD. I cut part of it away to fit the Pico. With shorter wires it
  might not have been necessary, but the base isn't needed anymore and the
  extra space helps.
- **Fitting the panel is the hardest part.** The panel is bigger than the
  stock LCD and overlaps the battery compartment. Nothing holds it in place —
  it just lies there. I assembled everything except the top shell, held the
  shell on, positioned the screen by hand in the window, and tacked it with hot
  glue. Even so it shifted slightly. With more patience it can be set
  perfectly; I didn't bother.
- Insulate the bottom of the Pico and the MT3608 (tape on the modules, not on
  the console board) and leave slack in the wires.
- Avoid pressing on the back of the IPS panel: point pressure shows up as
  bright spots.

## Power switch (optional)

The game.com power button is a soft membrane button: it only puts the
console to sleep, it never cuts the circuit. The board stays powered from the
AA cells all the time and slowly drains them even when "off". After the mod,
the Pico and the backlight would also stay powered.

I added a small slide switch (taken from a wireless mouse) in the AA **plus**
line, glued into the edge of the case. It turns everything off for real.
The calendar, clock and phone book are kept by the CR2032 backup cell on the
board. This is optional — install it where it's convenient for you, or skip
it and just remove the batteries.

## What to expect

Strangely enough, the IPS screen shows the game.com from its worst side. The
stock LCD smeared every movement and hid how slow the console is. The IPS
panel switches instantly, so the slowdowns and choppy animation are now very
easy to see. That is the console itself, not the mod.

## Photos

| | |
|---|---|
| ![](photos/1-test-on-the-desk.jpg) Capture working on the desk | ![](photos/2-first-capture.jpg) First picture from the console |
| ![](photos/3-panel-on-touch-glass.jpg) Panel glued to the touch glass, MT3608 outside | ![](photos/4-wiring-in-case.jpg) Everything laid out before closing |
| ![](photos/5-finished.jpg) Finished | |

## Credits and license

Big thanks to **zwenergy** for his game.com projects:

- [game.video](https://github.com/zwenergy/game.video) — the LCD capture this
  mod is built on;
- [game.flash](https://github.com/zwenergy/game.flash) — the flash
  cartridges I use with this console.

The firmware contains code from game.video, which is licensed under
**GPL-3.0**, so this project is GPL-3.0 as well — see [LICENSE](LICENSE).
