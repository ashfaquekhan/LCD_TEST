# RY35002A LCD + GT911 Touch — ESP32-S3 (ESP-IDF)

Bring-up firmware for the **RY35002A** 3.5" 320×480 TFT (ST7796 / ILI9488 / ILI9486)
with a **GT911** capacitive touch panel, driven from an **ESP32-S3-WROOM-1**.
Wiring is taken directly from `SCH_Schematic2_1`.

The demo: cycles the screen Red/Green/Blue, draws color bars, then logs every
touch and paints a dot where you press.

---

## Which interface mode am I using?

The panel's interface is selected by the hardware strap pins **IM2/IM1/IM0** on
the FPC. On your schematic:

| Pin | Net  | Tied to        | Value |
|-----|------|----------------|-------|
| IM0 | 5    | GND            | 0     |
| IM1 | 6    | 3V3 via R30 10k| 1     |
| IM2 | 7    | GND            | 0     |

From the datasheet **NOTE1** table, `IM2,IM1,IM0 = 0,1,0` →
**MIPI-DBI Type B 16-bit bus**, i.e. the **Intel 8080 (i80) 16-bit parallel MCU
interface** over `DB0…DB15`.

Confirming evidence on the schematic:
- `DB16`, `DB17` and the RGB sync pins `VSYNC/HSYNC/PCLK/DEN` are tied to **GND**
  → the RGB-DPI interface is **not** used.
- `/RD` is pulled to 3V3 via R31 → read-back not wired (write-only).
- Control lines `WR`, `RS(D/C)`, `CS`, `RESET` are wired to the ESP32-S3.

**So: you are using — and this firmware uses — the i8080 16-bit parallel mode.**

### Modes you *could* use with this exact wiring
Because the interface is fixed by the IM straps and the DB0–DB15 wiring, your
practical choices are:

| Mode | Usable on this board? | Notes |
|------|-----------------------|-------|
| **i8080 16-bit** | ✅ **Yes (current)** | Matches IM straps + full DB0–DB15 wiring. Fastest option here. |
| i8080 8-bit | ⚠️ Only by re-strapping IM to `0,1,1` and using DB0–DB7 | You'd waste the DB8–DB15 lines already routed. No reason to. |
| 3-/4-wire SPI | ⚠️ Only by re-strapping IM and rewiring to SDA/SCL | Much slower; the parallel data bus would go unused. |
| RGB (DPI) | ❌ No | VSYNC/HSYNC/PCLK/DEN are grounded on this board. |

Bottom line: **stay on i8080 16-bit** — it's what the board is built for.

The **touch** panel is a **GT911** on **I²C** (SCL/SDA + INT + RST). That's its
only interface.

---

## Pin map (from the schematic)

**LCD (FPC1) — i80 16-bit**

| Signal | GPIO | | Signal | GPIO |
|--------|------|-|--------|------|
| DB0 | 1  | | DB8  | 18 |
| DB1 | 2  | | DB9  | 43 ⚠️ |
| DB2 | 12 | | DB10 | 44 ⚠️ |
| DB3 | 13 | | DB11 | 21 |
| DB4 | 14 | | DB12 | 38 |
| DB5 | 15 | | DB13 | 39 |
| DB6 | 16 | | DB14 | 45 |
| DB7 | 17 | | DB15 | 46 |
| WR  | 10 | | RS (D/C) | 11 |
| CS  | 3  | | RESET | 47 |
| BL (backlight) | 6 | | RD | 3V3 (not wired) |

**Touch (FPC2) — GT911 I²C:** SCL=9, SDA=8, INT=42, RST=7.

⚠️ **GPIO43/44 caveat:** these are the default UART0 console pins (U0TXD/U0RXD)
but are used here as LCD data. The console is therefore moved to the built-in
**USB-Serial-JTAG** (`sdkconfig.defaults` → `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`).
Flash and monitor over the **USB port**, not a UART adapter.

The board avoids GPIO33–37, so an **octal-PSRAM** WROOM (…R8) does not conflict —
enable PSRAM in `sdkconfig.defaults` if your module has it.

---

## Build, flash, monitor

Open the **ESP-IDF PowerShell** (or run the export script), then:

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p COMx flash monitor
```

Managed components (`esp_lcd_st7796`, `esp_lcd_touch_gt911`) are downloaded
automatically on first build.

---

## Confirmed ICs

- **LCD driver: ST7796S** (RY35002A **-V3**).
- **Touch: GT911** (Goodix, I²C @ address 0x5D).

## Tuning knobs (`bsp_config.h` / `main.c`)

- **Colors inverted?** toggle `esp_lcd_panel_invert_color(..., true/false)`.
- **Wrong R/B?** switch `rgb_ele_order` between `_BGR` and `_RGB`.
- **Touch axis reversed?** toggle `mirror_x` / `mirror_y` in the GT911 `tp_cfg`
  (X is already mirrored so touch tracks the finger in portrait).
- **Landscape 480×320?** enable `swap_xy`/`mirror` in `lcd_init` and mirror the
  same flags into the GT911 config so touch stays aligned.
- **Faster refresh?** raise `LCD_PCLK_HZ` (10 MHz → 20 MHz) once stable.

## Touch note

The GT911 I²C address is latched from the INT pin on the rising edge of RST.
The firmware performs this handshake itself in `gt911_hw_reset()` (selecting
0x5D) because the driver component skips it — without that the GT911 never
ACKs. The driver is then told `rst/int = NC` so it only reads over I²C.

---

## Files

| File | Purpose |
|------|---------|
| `main/bsp_config.h` | All pin numbers, driver select, timings |
| `main/main.c` | i80 bus + panel init, GT911 init, self-test loop |
| `main/idf_component.yml` | Managed component dependencies |
| `sdkconfig.defaults` | Target, USB-JTAG console, flash/PSRAM options |
