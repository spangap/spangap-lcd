# spangap-lcd — the on-device LVGL UI

**spangap-lcd** is the on-device user interface for the [spangap](../spangap)
platform: a phone-style shell (status bar, scrolling launcher, navigation, recents
switcher) on top of a per-app object model, with built-in Settings, Log and CLI
apps, drawn with [LVGL](https://lvgl.io) v9 on the panel — SPI or RGB parallel —
the board wired. It is the screen
counterpart to the browser SPA in [spangap-web](../spangap-web) — a separate UI
surface for devices that ship with a panel, not built on top of the web side.

The straddle owns the display, the input devices, and the one LVGL context. Any
straddle that wants a screen presence installs an app or a settings pane through
the public API; it never touches `lv_*` directly.

## Origins

The shell is a clean reimplementation of the phone system UI from
[ESP-Brookesia](https://github.com/espressif/esp-brookesia) — used as a
behavioural reference, not a dependency. No Brookesia type, macro, or name
survives; the app object model, the chrome, and the stylesheet-as-data approach
are reimplemented in spangap conventions (the `info/warn/err` log surface, the
lcd-task threading model, storage, `fs_*`, PSRAM-aware allocation, Kconfig).
The phone UI was deleted from Brookesia master in its v0.7 rewrite — only tags
≤ v0.4.2 carry it (Apache-2.0) — so there is no live upstream seam to track.

The on-device terminal is backed by **libvterm** (the neovim mirror, MIT),
vendored under [`esp-idf/libvterm/`](esp-idf/libvterm); launcher icons are
rasterized on the device by **nanosvg** (zlib license, two headers), vendored
under [`esp-idf/third_party/nanosvg/`](esp-idf/third_party/nanosvg). LVGL is
pinned by this straddle's own `idf_component.yml`, so consumers don't choose its
version.

The **on-screen keyboard is a fork of LVGL's** (`lcd_keygrid.c` from
`lv_buttonmatrix`, `lcd_keys.c` from `lv_keyboard`, both MIT), taken in rather
than wrapped because what it needs — the alternates printed small in a key's
corners, the flick and the long-press chooser that reach them, hit margins that
suit a 320x240 panel — is not reachable from the outside. It starts as the
upstream widgets renamed, so the first build after the fork should feel
identical; each file lists how it has diverged since. What it is like to type on
is [docs/keyboard.md](docs/keyboard.md).

## The functions, and where they're documented

| Function | Operator guide | Maintainer reference |
|---|---|---|
| **Shell** — launcher, status bar, navigation, recents switcher, the foreground/back/home state machine | [docs/shell.md](docs/shell.md) | [docs/shell-internals.md](docs/shell-internals.md) |
| **Apps** — the `LcdApp` lifecycle, `lcdInstall`, input groups, per-app keypad focus | [docs/apps.md](docs/apps.md) | [docs/apps-internals.md](docs/apps-internals.md) |
| **Settings** — the one settings tree: `lcdSettingsContribute`, the `lcdSetting*` row builders, and the descriptor runtime behind actions/forms/collections | [docs/settings.md](docs/settings.md) | [docs/settings-internals.md](docs/settings-internals.md) |
| **Terminal** — the virtualized text view and the libvterm-backed VT100 terminal | [docs/terminal.md](docs/terminal.md) | [docs/terminal-internals.md](docs/terminal-internals.md) |
| **Keyboard** — the on-screen keyboard: the layouts, the three modifiers, the flick and the long-press chooser | [docs/keyboard.md](docs/keyboard.md) | `src/lcd_ui/lcd_keys.h`, `lcd_keyboard.cpp` |
| **Held keys** — named keys (push-to-talk, Space) a board reports down and up, fanned out to subscribing tasks as ITS aux messages | [Held keys](#the-input-hal), under the input HAL below | `include/lcd_keys.h`, `src/lcd_ui/lcd_held_keys.cpp`, [docs/shell-internals.md §2](docs/shell-internals.md) |

The shared foundation that every function sits on — the display bring-up, the
input HAL, auto-init, icons, fonts, and the display-power keys — is described
below; its maintainer detail is in
[docs/shell-internals.md](docs/shell-internals.md).

## How it starts, and how others plug in

When `spangap-lcd` is in the build, `lcdInit()` runs automatically: it registers
last in the platform band (core → net → web → lcd) of the generated boot
registration, so its `onInit` — bringing up the lcd task and the display — runs
before any other straddle's `onInit`. There is no hand-written init call. A
straddle that paints a tile or a settings pane is therefore guaranteed the lcd
task already exists.

**A safe-mode boot gets the screen too.** spangap-lcd is in the platform's SAFE
band, so a boot that is backing the state store up, restoring one, or erasing it
brings the panel up and covers the shell with what it is doing:
`WIPING FLASH` in the largest type the panel takes, over a progress bar fed by
the ephemeral `sys.wipe.percent` spangap-core publishes as it erases, with
`Do not power off`; `BACKING UP` / `RESTORING` for the other two, which have no
percentage to show. The layer is opaque and clickable on `lv_layer_top`, so the
shell behind it is never reachable, and it reads one key and draws — it touches
no store, which is what makes it safe in the one boot whose whole purpose is that
nothing else touches the store. The bar advances in steps rather than smoothly:
an SPI-flash erase stops every task running from flash for the length of each
erase op. See
[spangap-core's safe-mode.md](../spangap-core/docs/safe-mode.md).

Presence of the straddle is the on/off switch. A consumer lists
`spangap/spangap-lcd` under `additional_installs:` in its `straddle.yaml` (so a
`spangap build --no-lcd` can leave it out); when it is staged, `spangap-inside`
emits the presence symbol `CONFIG_SPANGAP_LCD`, and the consumer guards its UI
code on it:

```cpp
#if CONFIG_SPANGAP_LCD
    static const lcd_seg_t kAt[] = {
        { .id = "net",     .label = "WiFi & Network", .shortName = "Network", .order = 10, .has_order = true },
        { .id = "wifi",    .label = "WiFi",           .shortName = "WiFi",    .order = 1,  .has_order = true },
    };
    lcdInstall(new MyApp());                    // a launcher app (lcd_app.h)
    lcdSettingsContribute(kAt, 2, buildPane);   // settings rows at a path (lcd.h)
#endif
```

That second call is the fallback, not the path: describe the rows in the
straddle's `settings:` block and the build emits them, along with the browser's
half and the storage defaults, from one source.

Both calls run from the consumer's own init hook. `lcdInstall` and
`lcdSettingsContribute` must run on the lcd task — register from an init that the
build already routes there, or hop on with `lcdRun()`/`ON_LCD`. See
[docs/apps.md](docs/apps.md) and [docs/settings.md](docs/settings.md).

## The display

The display is the component's own concern: a panel (bus, controller,
backlight, orientation) configured entirely through Kconfig (`CONFIG_LCD_*`) and
brought up by `lcd_panel.cpp`, `lcd_panel_rgb.cpp` or `lcd_panel_dsi.cpp`. A
board with a standard panel contributes no display code — it sets the pins in
its `straddle.yaml` `kconfig:` block and supplies only the input HAL (below).

**Three transports, `CONFIG_LCD_BUS_SPI` (default), `CONFIG_LCD_BUS_RGB` or
`CONFIG_LCD_BUS_DSI`.** An SPI panel is a controller with its own memory,
written a strip at a time over a bus it may share. An RGB panel has no memory:
the SoC's LCD_CAM peripheral refreshes the glass continuously out of a
framebuffer in PSRAM, and what the Kconfig describes is a timing generator —
porches, pulse widths, a pixel clock — rather than a bus. A DSI panel (ESP32-P4
only) is the same kind of framebuffer panel on the MIPI-DSI link, in video mode:
the DPI engine scans the framebuffer out over the data lanes. Exactly one of the
three files compiles; everything above `lcdPanelInit` is shared, and the two
framebuffer transports share the flush (`lcdPanelBlit`).

**A DSI panel's controller registers are sent by this component, from the
board's table.** The controller is configured over the same link, in command
mode, before the video starts, and the configuration is a vendor table for the
specific glass. The component owns the link and the board owns the glass, so the
board registers the table with `lcdPanelSetInitSequence()` (`lcd_panel.h`) from
a Service `onStart`, and `lcd_panel_dsi.cpp` sends it after the panel's reset.
The DPI driver has no mirror, so every turn of the picture — 180 included — is
done in the copy, and `LCD_MIRROR_X/Y` are not applied.

**An RGB panel's controller registers are the board's job.** An ST7701S and its
kin still want their gamma, power and mode registers written once before the
timing starts, over a side channel — typically a 3-wire SPI whose chip-select
sits on an IO expander and whose data and clock lines are the SD card's. Nothing
generic can be said about that channel, so the board writes that sequence in its
own `onStart`, before `spangapInit()` hands those pins to anyone else. By the
time this component runs, the glass is configured and waiting for pixels — which
is also why there is no RGB entry in the controller choice.

| Kconfig | Default | Meaning |
|---|---|---|
| `LCD_BUS_SPI` / `LCD_BUS_RGB` / `LCD_BUS_DSI` | SPI | Panel transport; picks which pin block below applies. DSI exists only on a chip with MIPI-DSI (the ESP32-P4). |
| `LCD_SPI_HOST` | `2` | SPI peripheral (1=SPI1, 2=SPI2/FSPI, 3=SPI3); shares the bus with SD/LoRa via `spi_helper`. |
| `LCD_SCK_PIN` / `LCD_MOSI_PIN` / `LCD_MISO_PIN` | `-1` | Shared-bus pins (MISO `-1` if unused). |
| `LCD_CS_PIN` / `LCD_DC_PIN` / `LCD_RST_PIN` | `-1` | Panel chip-select / data-command / reset (`-1` if reset rides the power rail). |
| `LCD_BL_PIN` | `-1` | Backlight pin, driven as LEDC PWM (`-1` if not host-controlled). |
| `LCD_BL_ACTIVE_LOW` | `n` | The backlight dims as the PWM's duty rises — a PWM fed into the LED driver's feedback node. Inverted in the LEDC, so level 255 is still the brightest. |
| `LCD_BL_EN_PIN` | `-1` | The LED driver's own enable line: high while the backlight level is above zero, low at zero. |
| `LCD_PCLK_MHZ` | `40` SPI / `16` RGB | Pixel clock. On SPI the GPIO matrix caps the ESP32-S3 near 40 MHz; on RGB it is the refresh rate in disguise (`pclk / (htotal × vtotal)`) and the PSRAM bandwidth the panel takes from everything else. |
| `LCD_SPI_QUAD` / `LCD_QSPI_D2_PIN` / `LCD_QSPI_D3_PIN` | `n` / `-1` | Quad SPI: MOSI and MISO become D0/D1, these two D2/D3, and there is no D/C line — the 32-bit command word carries the controller's opcode. |
| `LCD_CONTROLLER_ST7789` / `_ILI9341` / `_NV3031B` | ST7789 | Panel controller (SPI only). ST7789 is built into `esp_lcd`; ILI9341 pulls in `esp_lcd_ili9341`; NV3031B (quad SPI only) is this component's own `lcd_panel_nv3031b.cpp`. |
| `LCD_RGB_HSYNC_PIN` / `_VSYNC_PIN` / `_DE_PIN` / `_PCLK_PIN` | `-1` | RGB sync signals. |
| `LCD_RGB_B0..B4` / `G0..G5` / `R0..R4_PIN` | `-1` | The sixteen RGB565 data lines, named as the panel names them. |
| `LCD_RGB_HSYNC_PULSE` / `_BACK` / `_FRONT` | `8` / `50` / `10` | Horizontal blanking, in pixel clocks — from the panel's data sheet. |
| `LCD_RGB_VSYNC_PULSE` / `_BACK` / `_FRONT` | `8` / `20` / `10` | Vertical blanking, in lines. |
| `LCD_RGB_PCLK_ACTIVE_NEG` | `n` | Which PCLK edge the glass latches on; wrong, the image is smeared rather than absent. |
| `LCD_RGB_DRAW_LINES` | `80` | Height of the PSRAM strip LVGL renders per flush. One framebuffer, so a repaint large enough to race the scan-out can be seen arriving. |
| `LCD_RGB_BOUNCE_LINES` | `0` | Two internal-RAM buffers between PSRAM and the panel, in lines (0 = DMA straight from PSRAM). **A panel of any size wants these.** Straight from PSRAM the DMA queues behind every cache miss the CPU takes, and esp_lcd — with no bounce buffer to sync instead — writes back the whole framebuffer's worth of cache lines on *every* flush; a starved RGB panel does not glitch and recover, its frame starts in the wrong place and stays there. Bouncing removes both: the DMA reads internal RAM, which nothing contends for, and the refill reads the framebuffer through the cache, so coherency is free and the sync is skipped. The cost is that refill — a CPU copy in an interrupt, at the rate the glass consumes it (23 MB/s on a 480x640 panel at 37 Hz) — plus two buffers of internal RAM. Must divide the framebuffer evenly. |
| `LCD_DSI_LANES` / `LCD_DSI_LANE_MBPS` | `2` / `500` | DSI data lanes and the bit rate on each — the panel's numbers; a rate its receiver does not lock to shows nothing. |
| `LCD_DSI_RST_PIN` | `-1` | The DSI panel's reset line, pulsed before its init table is sent. |
| `LCD_DSI_PHY_LDO_CHAN` / `LCD_DSI_PHY_LDO_MV` | `3` / `2500` | The on-chip LDO feeding the D-PHY's supply pin (`-1` if the board powers it); without it the bus never comes up. |
| `LCD_DSI_HSYNC_PULSE` / `_BACK` / `_FRONT` | `12` / `42` / `42` | DSI horizontal blanking, in pixel clocks (`LCD_PCLK_MHZ` is the DPI pixel clock). |
| `LCD_DSI_VSYNC_PULSE` / `_BACK` / `_FRONT` | `8` / `2` / `60` | DSI vertical blanking, in lines. |
| `LCD_DSI_DRAW_LINES` | `80` | Height of the PSRAM strip LVGL renders per flush, as `LCD_RGB_DRAW_LINES`. |
| `LCD_NATIVE_WIDTH` / `LCD_NATIVE_HEIGHT` | `240` / `320` | Native pixels, pre-rotation. A panel cannot report its own glass size on either transport, so it is stated. |
| `LCD_ROTATION` | `90` | The shipped value of `s.lcd.rotation` (below), which is what the panel actually reads: how the picture is held (0/90/180/270), with the same transform applied to raw touch. On an SPI panel it is the controller's swap_xy+mirror. An RGB panel scans the framebuffer out in the glass's own order, so 0 and 180 are free there and a quarter turn is transposed into the framebuffer strip by strip — one extra pass per repainted pixel and one draw buffer of PSRAM. |
| `LCD_MIRROR_X` / `LCD_MIRROR_Y` | `n` | Correct a mirrored image when the panel's scan direction differs. |
| `LCD_INVERT_COLOR` | `y` | Most ST7789 IPS panels need inversion. |
| `LCD_TOUCH_CONTROLLER_*` | NONE | Component-owned touch: `FT5X06` or `GT911`, driven through `esp_lcd_touch` (`lcd_touch.cpp`), sampled on its own task above the lcd task — a tap that lands mid-render still lands (see below). NONE = no touch, or the board HAL's `touch_read` below. |
| `LCD_TOUCH_I2C_PORT` / `LCD_TOUCH_I2C_SDA` / `LCD_TOUCH_I2C_SCL` / `LCD_TOUCH_I2C_KHZ` | `0` / `-1` / `-1` / `100` | The touch I2C bus. The component creates the port itself, so touch must be its only creator — unless the board created it first and says so below. |
| `LCD_TOUCH_I2C_ADOPT` | `n` | The board already brought that port up for the other chips on those wires (an IO expander, an RTC, an IMU); add the controller to it instead of creating a second master. |
| `LCD_TOUCH_INT_PIN` / `LCD_TOUCH_RST_PIN` | `-1` | Touch INT (wired to `lcdInputISR`; the only thing that fires a read, and the only thing that can wake a board whose glass is its whole input) and reset (`-1` if it rides the power rail). |
| `LCD_TOUCH_POLL_MS` | `0` | Ask the controller every N ms as well, for glass whose INT cannot carry it alone — no line brought out, or a line that stays silent. `0` sleeps on the INT and costs nothing; `50` is the value for a board that needs it. Both paths stay live where there is an INT too. |
| `LCD_TOUCH_SWAP_XY` / `LCD_TOUCH_MIRROR_X` / `LCD_TOUCH_MIRROR_Y` | `n` | How the glass is laminated onto the panel, corrected on the raw point before the panel's rotation (swap first, then the mirrors). `LCD_MIRROR_X/Y` move pixels and points together and so can't straighten touch alone. |
| `LCD_UI_SCALE_DEFAULT` | `100` | The shipped value of `s.lcd.scale`. One number scales the whole shell — every length through `lcdPx()`, every font token through the stylesheet — so it is a statement about the GLASS, not the pixel count: a panel of the same physical size at twice the density wants ~200 to feel identical, and less to trade size for content. |
| `LCD_DRAW_STRIP_KB` | `8` | KB of internal DMA RAM rendered and sent per SPI transfer — the size of a repaint step, and so how visible a repaint is. Bounded by internal DMA RAM, which the SPI driver also allocates from at awkward moments; bring-up halves this until a reserve is still left standing. Never above the bus ceiling `SPANGAP_SPI_MAX_TRANSFER`. |
| `LCD_WAKE_ON_TOUCH_DEFAULT` | `n` | The shipped value of `s.lcd.wake_on_touch` (below). A property of the case, so the board states it: `n` for a deck carried in a pocket, `y` for a handheld whose button is round the back. |
| `LCD_LAUNCHER_ORDER` | `""` | The order the launcher's tiles sit in on a device nobody has rearranged, as a comma-separated list of app names (`"LXMF,Nomad,Maps"`). Not written by hand: it is what the build lowers the buildable's straddle.yaml `app_order:` to, the same list the browser's dock reads — which apps ship together is a property of the image, not of any one app. Empty means the order the apps install in. It is the floor under `s.lcd.launcher_order` rather than its seed, so an app added by a later build lands where this says even on a device whose icons have been dragged. An entry matches an app by its name or its icon basename, either case (see [docs/shell.md](docs/shell.md)). |
| `LCD_SETTINGS_MARQUEE` | `y` | In Settings, a long read-only value scrolls horizontally on keypad focus instead of wrapping (see [docs/settings.md](docs/settings.md)). |

**Taps are events, not a state that gets sampled.** The controller is read by a
small task of the component's own (priority above the lcd task, woken by the
INT, re-reading every 10 ms while a finger is down), and every press and release
it sees goes onto a queue that the lcd task drains one edge per read — each one
becoming a real LVGL press or release however far behind it got. That is what
makes a keyboard typable: every key after the first lands while the lcd task is
still drawing the one before it, and a reader that asked "is a finger down?"
from the lcd task could only answer between renders, so a tap that began and
ended inside one render never happened at all. The live points are latched
alongside and reported whenever the queue is empty, which is what carries a drag
(and the second finger of a pinch). A board HAL doing its own sampling wants the
same shape — see the T-Deck's poll task and its replayed tap.

When a touch controller is selected, the component publishes the probe result
as the `lcd.touch` ephemeral (for a board's Hardware pane), gates its reads
while `sys.standby` is truthy (or wakes the device on one, where
`s.lcd.wake_on_touch` says so), discards whatever is on the glass at each wake
until it has lifted, offers the FT5x06's detect threshold as a
Display slider (`s.lcd.touch_sens`, below — the GT911 keeps its thresholds in a
checksummed config table and gets no row), and serves the `lcd.multi_touch`
request key — an ephemeral a consumer (e.g. maps) sets truthy while it wants
multi-finger reads + gestures, on any board (the subscription drives
`lcdTouchSetMultipoint` whether touch comes from the component or a board HAL).

It also registers **`touch`**, the CLI command for a board being brought up on a
pin map nobody has proved yet. Glass that does nothing fails in three places and
they look identical from the outside, so the command reports all three, off
counters rather than a log — the question is always asked after the touch, not
during it:

```
GT911 @ 0x14 on i2c0 (sda 15, scl 7)
int pin 16: now 1, 0 edges since boot      ← the line never moved: wrong pin
polling every 50 ms
reads 41233, failed 0, with a finger 0     ← the part answers, sees nothing
id '911' fw 1060, config version 65
config version 65, status 0x00 (idle, 0 points)
```

`touch watch [s]` then follows the live sample for a few seconds — raw point and
where it lands on the display — which is what says whether the glass is
laminated the way `LCD_TOUCH_SWAP_XY` / `_MIRROR_*` claim. `touch reg <addr>
[n]` and `touch poke <addr> <byte>` read and write the part's own registers,
which is how a controller that answers the bus but reports nothing is
questioned — its thresholds, its configured resolution, its command register.

The RGB transport registers **`panel`** for the same reason: an unsteady picture
has several possible causes and none of them can be reasoned out from a
schematic, so every one of them is a switch you turn while looking at the
screen. Nothing it changes is stored — a reboot is back to what the board's
straddle.yaml says, which is where an answer goes once it is known.

| Command | What it moves |
|---|---|
| `panel` | The current state: glass and display size, the turn, clock, edge, porches, strip and bounce sizes, drive strength, whether the CPU is pinned. |
| `panel pclk <MHz>` | The pixel clock, from the next vsync — and it restarts the transmission behind the change, because the frame a clock change lands in is malformed and that is exactly the frame a panel stops following. |
| `panel fps <n>` | The frame rate, by stretching the blanking rather than slowing the clock. The clock has a floor the panel sets; blanking is free. Bounded by a 10-bit vertical and 12-bit horizontal total. |
| `panel edge <0\|1>` | Which clock edge the glass latches on, by inverting PCLK in the GPIO matrix (the peripheral's own flag is fixed at create). The knob for **ghosting** — a pixel wearing a trace of the one before it. |
| `panel drive <0-3>` | Drive strength on all twenty pins. Try both directions: twenty pins switching at once can bounce the ground, so softer sometimes beats stronger. |
| `panel cpu <0\|1>` | Hold the CPU at maximum while the screen is on (off by default — see below). |
| `panel restart` | Begin a frame cleanly. |
| `panel test` / `fill <hex>` / `bits` / `restore` | The test card and its narrower instruments. |

**`panel test`** is the card those knobs are turned against, and it is written
into the framebuffer rather than drawn with LVGL — what it tests is the path
LVGL's own pixels take, so it cannot be made of them. Eight colour bars, a ramp
per channel, a grey ramp (grey is the only thing that shows a channel imbalance
as a tint), one-pixel columns and one-pixel rows — the columns are the pixel
clock's worst case, the rows are the same test where the clock cannot be the
answer — and the sixteen data-line stripes. `panel fill <hex>` and `panel bits`
are the narrower instruments behind it.

**An RGB panel wants bounce buffers, and then wants nothing else done to it.**
`LCD_RGB_BOUNCE_LINES` takes the panel's DMA out of the race for PSRAM, which it
loses, and takes esp_lcd's whole-framebuffer cache writeback out of every flush
with it. That is the one thing to get right; the rest of the advice on the
subject is about the deadline bouncing introduces, and this is where it lands:
the refill is a CPU copy in an interrupt, so a processor free to scale down to
80 MHz has a third of the speed to make it in. Measured on a 480x640 panel at
37 Hz it makes it comfortably, so this component does **not** pin the clock —
`panel cpu 1` takes a `PM_CPU_FREQ_MAX` lock for a board or a build where the
measurement comes out the other way, and standby hands it back either way.
(ESP-IDF's own driver takes that lock unconditionally on the P4, and takes only
a no-light-sleep lock here.)

**Nothing should touch the panel per frame.** `LCD_RGB_RESTART_IN_VSYNC` resets
the DMA at every vertical blank so that a starved frame costs only itself, and
it is the right trade while the DMA starves — but the reset runs in an interrupt
and the frame then begins however late that interrupt was. The picture sits a
few pixels over, and moves by however much that latency varies. It is off here:
feed the DMA properly instead, and use `panel restart` for the once in a while
that something slips anyway.

**And nothing with a deadline survives a long critical section**, wherever it
comes from. The fault that cost the most to find on this panel was not in this
component at all: an Activity monitor open meant `uxTaskGetSystemState` ran once
a second, which holds the FreeRTOS kernel lock across every task list with
interrupts disabled, and the refill simply was not allowed to run. It presented
as a display fault and answered to none of the display's knobs. If a picture
loses sync on a beat that matches something else on the device, suspect that
something else first (see spangap-core's power-management notes).

**`panel restart`** begins a frame cleanly, and it is the first thing to try
before believing a timing value is bad. An RGB panel that stops following the
sync does not start again by itself — the SoC goes on clocking out a perfectly
good frame and the glass goes on drawing it unsteadily, or in the wrong place,
for as long as it is left alone. A clock change is one of the things that can
knock it out of lock, since the frame the change lands in is malformed, so
`panel pclk` restarts the transmission behind every change; without that, a
sweep leaves the glass unlocked at some step and every step after it reads as
bad too.

A pattern **owns the glass while it is up**: every LVGL flush is dropped, so the
UI carries on underneath and none of it is seen. The first press anywhere — a
touch, a board's button — spends itself putting the UI back and repainting it
whole, so a pattern needs no way out of its own. `panel restore` does the same
from the CLI.

## The input HAL

What stays board-specific is the rest of input. A board fills an `lcd_input_t`
([lcd_input.h](esp-idf/include/lcd_input.h)) and registers it with
`lcdSetInput()` **before** `spangapInit()`. Every member is optional — a board
may register nothing and the UI still comes up, navigable by a keypad/keyboard
indev the board joins to `lcdInputGroup()`.

- `init` — one-time setup on the lcd task (wire INT lines, create touch handles).
- `touch_read(pts, max, *count)` — raw native touch points (re-polled ~10 ms
  while a finger is down); the component applies the panel's rotation/mirror.
  Consulted only when no `LCD_TOUCH_CONTROLLER` is selected — it is for touch
  the component can't own, e.g. a controller sampled on a board task to share
  its I2C bus with other board peripherals (the T-Deck).
- `pointer_read(*x, *y)` — an absolute cursor device (trackball / mouse); the
  board owns the position (integrates motion, clamps to `lcdDisplaySize()`), the
  component draws an auto-hiding cursor.
- `click_read()` — the centre/Home button; the board owns all timing and calls
  `lcdGoHome()` itself on a long-press.

The board attaches the component's exported `lcdInputISR` to its input INT lines
(`gpio_isr_handler_add`); it only flags and wakes the lcd task, which reads its
event-mode indevs on demand (no input polling). A hardware text keyboard is not
part of the HAL: a board with one creates its own keypad indev on
`lcdInputGroup()` and calls `lcdSetHasKeyboard(true)`. For the LilyGo T-Deck
Plus, [hw-lilygo-tdeck](../hw-lilygo-tdeck) provides the input HAL (GT911 touch, trackball,
centre button) and sets the panel pins.

**Where there are no keys.** A board that never calls `lcdSetHasKeyboard(true)`
types off the panel, and every decision that follows from that asks the same
negative predicate, `lcdKeyboardOnScreen()` — so a keyboard that arrives later
(a board's own, a BLE one) turns it off and no call site changes. Two decisions
read it:

- **Whether to pop the keyboard.** `lcdKeyboardOpen(ta)` raises the keys across
  the bottom of the screen and types **straight into** any `lv_textarea`, one
  character per press, exactly as a keyboard with keys would — nothing is copied
  and nothing is written back. The screen lifts so the field stays just above the
  keys and drops when they go. Enter in a **one-line** field fires its
  `LV_EVENT_READY` and puts the keyboard away, because a one-line field is the
  kind answered with Enter (a URL bar navigates, a search runs); in a multi-line
  field it is a newline. `lcdKeyboardOpenKeys(sink, anchor)` raises the same keys
  as a plain key source — every press arrives as `LV_EVENT_KEY`, which is what a
  terminal takes. `lcdKeyboardAttach(ta)` wires a tap to it, which is what a bare
  textarea needs to be answerable at all; `lcdInputBoxCreate()` does it for its
  own field.
- **Whether to rest focus on a field.** Focus on a text field means "start
  typing", which is worth having where there are keys and worth nothing where
  the answer is a tap — so a program opening a screen focuses its field only
  when `!lcdKeyboardOnScreen()`. Opening with the keyboard already up is not the
  alternative: it would cover the content the operator just opened, question and
  all. The one thing that does travel is a CHAIN the operator is already typing:
  Enter on the first of two password fields hands the keyboard to the second
  (`lcdKeyboardOpen` on the next field), because they are mid-answer and being
  made to tap again is the surprise there.

**Held keys.** A typed key is an event; a held key matters for how long it is
down — a push-to-talk key keys a transmitter for exactly that long. A board whose
keyboard can see key-up reports such keys by name, and the tasks that act on
them receive every down/up edge as an ITS aux message
([lcd_keys.h](esp-idf/include/lcd_keys.h); not to be confused with
`src/lcd_ui/lcd_keys.h`, the on-screen keyboard widget):

```
board     lcdKeyDeclare(LCD_KEY_PTT)          once per key, at keyboard bring-up
board     lcdKeyReport(LCD_KEY_PTT, down)     every edge, any task, never waits
              ▼  wakes the lcd task, which fans the edge out
consumer  itsOnAux(port, cb); lcdKeySubscribe(port); lcdKeyClaim(key, true)
consumer  cb(sender, lcd_key_edge_t{key, down})   one aux per edge
```

The named keys are `LCD_KEY_PTT` (a dedicated talk key) and `LCD_KEY_SPACE` (the
space bar, held). The board owns the keyboard and the consumers own the meaning;
this layer only names the keys and fans the edges out. A board with no key-up
declares nothing, and a consumer that finds `!lcdKeyDeclared(key)` offers an
on-screen hold button instead; a board whose keyboard falls back to a mode
without key-up for a key calls `lcdKeyUndeclare(key)` (after reporting a held
press up). `lcdKeyDown(key)` answers "held now" from any task, and
`lcdKeyClaimed(key)` whether some consumer has the key claimed — a board that
holds a key down for the user (a latching toggle) releases it once that is
false.

**Edges flow only while a key is claimed.** A named key can also be an ordinary
typing key (Space is), so a consumer takes it with `lcdKeyClaim(key, true)` and
hands it back with `lcdKeyClaim(key, false)`; claims count, so independent
claimants nest, and this holds for every named key. On a down `lcdKeyReport`
returns true when the key is claimed, and the board swallows that press instead
of typing it; on the up it returns whether that press was claimed. A press
belongs to the claim it began under: one that began unclaimed was typed and stays
the board's for as long as it is held, even if a claim arrives meanwhile, and it
never reaches a subscriber. Releasing the last claim on a key whose claimed press
is still held delivers its up at once, so no subscriber is left keyed.

**Subscribers.** `lcdKeySubscribe(port)` subscribes the calling task (one
subscription per task, eight in all); subscribing again moves it to the new port
and keeps its delivery state, so a key it holds down still gets its up there.
It returns false when the table is full or the lcd task is not running.
`lcdKeyUnsubscribe()` stops delivery. The subscriber list lives in the lcd task,
which delivers on its own loop (`lcdKeysService`, see
[shell-internals §2](docs/shell-internals.md)): edges are not queued but worked
out from per-key state, so a press that came and went before the lcd task looked
still arrives as a down and an up, and a subscriber that joins mid-press gets
nothing until the next press. A send that fails because the subscriber's inbox
is full is owed and retried every 20 ms; a subscriber that has refused edges
for a second with no fully delivered pass in between is dropped with a warning
(`key subscriber on aux port N not taking edges; dropped`) and gets nothing more
— not even the up for a down it already has — until it subscribes again. Each
first sighting of a claimed press counts as user activity for the inactivity
timer.

A board that reads its own keys (the built-in touch/button/trackball indevs
report their own activity) tells the inactivity tracker about them with
`lcdNotifyActivity()` — it resets the blank timer, wakes the screen if it is in
standby, and returns `true` iff that call did the waking, so an on-lcd-task
caller can swallow the waking keystroke. Every input path converges there, so
`lcdIdleMs()` — milliseconds since the last of them, or since the press that
woke the screen; `UINT32_MAX` before any — tells an app whether somebody has
been at the device lately. Two more board-facing knobs round out the cursor:

- `lcdPointerSetVisibleMs(ms)` — how long the cursor stays drawn after pointer
  activity (`<0` = always visible). The component owns the cursor; the board
  that owns the pointing device sets the policy (e.g. from its own config key).
- `lcdScrollwheelArrowsActive()` — true while the foreground app has requested
  trackball arrow-mode (an app's `setScrollwheelArrows()`; see
  [docs/apps.md](docs/apps.md)). A trackball board's `pointer_read` consults it
  and feeds arrow keys into `lcdInputGroup()` instead of moving the pointer, so a
  terminal / vim can navigate.
- `lcdCaretActive(*x, *y, *atTop)` / `lcdCaretRelease()` — a finer, app-agnostic
  arrow-mode trigger for **text entry**. A box made with `lcdInputBoxCreate()` (a
  thin `lv_textarea` wrapper in [lcd_input_box.h](esp-idf/include/lcd_input_box.h)
  — auto-grow between N lines, double-space → `". "`, trailing-trim, starts
  capitalised) lights its caret on a click/keystroke; while it blinks
  `lcdCaretActive()` returns true and the caret's screen position (and whether it
  is on the first line). A trackball board drives the caret with arrow keys while
  it holds, and on a walk-out gesture (e.g. 3 quick UPs at the top line) calls
  `lcdCaretRelease()` and parks its cursor on the caret. **No timeout — the blink
  IS the state.** Independent of the whole-program `lcdScrollwheelArrowsActive()`
  latch; a board treats either as "drive arrows". `lcdPointerHide()` takes the
  cursor off screen at once when a caret grabs it (rather than on the dwell timer).

**Multi-touch / gestures.** Single-touch is the default (the cheapest path). A
board that wants raw multi-finger input (e.g. pinch-zoom) enables multipoint
reads with `lcdTouchSetMultipoint(true)` and registers a handler with
`lcdTouchAddGestureHandler(cb)` (a fixed small set, called once at init). The
handler runs on the lcd task with the current `lcd_touch_pt_t` points (display
coordinates) and finger `count` whenever touch is sampled; the high-rate finger
data never goes through storage. Point 0 still drives the normal single-pointer
indev, but with ≥2 fingers down the pointer is suppressed so the gesture owner
has the interaction. No-op on a board whose `touch_read` reports a single point.

**Edge-pan on a cursor-only board.** A touchless trackball deck can't reach
offscreen content by moving the pointer once it's clamped at an edge, so the
board's `pointer_read` calls `lcdScroll(dir, amount)` with the step the clamp
would otherwise swallow; the shell pans whatever is shown (a scroll-container
app or the launcher). Touchscreen boards never need it. App authors with
non-scroll content register their own pan handler — see [docs/apps.md](docs/apps.md).

## Display power: backlight, inactivity, standby

`lcdSetBacklight(level)` (0..255) writes `s.lcd.backlight`; a subscription
applies it on the lcd task, so writing the key directly (browser, CLI) has the
identical effect.

**The boot splash.** The panel comes up on the firmware's name
(`CONFIG_SPANGAP_FW_NAME`) over its release (`stable 20260814130700`: catalogue
and stamp, left out for an image from outside a catalogue run) and "Loading...",
centred on an opaque layer, and
holds it until the device is assembled: the screen lights on the splash, not on a
launcher that is still filling in. Two things have to happen before it goes — the
boot walk must be complete (`sys.boot_complete`, so every straddle has had its
chance to install a tile) and the launcher's icon loads must have gone quiet —
after which it fades out in 250 ms onto a finished launcher. A 20 s cap dismisses
it regardless, so a straddle that never finishes its init leaves an operator with
a device rather than a word. It lives on the system layer (above the status bar,
the keyboard preload and the safe-mode screen alike) and swallows touches, since
there is nothing behind it yet to touch.

The timeout runs in **two stages**. After `s.lcd.inactivity_timeout` seconds with
no input the backlight drops to 20/255 (or half the configured level, if that is
already dimmer) — the screen is still on and still usable,
and it is asking whether anyone is there. Only if nothing happens for the ten
seconds after that does the component set the ephemeral `sys.standby` key. Any
input in that window undims and restarts the countdown, so keeping the screen
awake costs a touch instead of a wake-up. The ten seconds are a constant, not a
setting: it is how long it takes to notice the screen dim and reach for it.

Even at stage two the component does **not** blank itself — it only sets the
key. **Standby is the board's policy:** the board subscribes to `sys.standby`
and calls `lcdScreenSleep()` / `lcdScreenWake()` (backlight off + panel display
off, GRAM retained for an instant fade-in wake) and powers its own input
down/up. The board's button sets/clears the same key, so timeout and button
share one path.

**A backlight that is not a pin is the board's.** An LED driver on I2C (the
L2 Pro's LP5814) has no LEDC duty to set, so the board hands spangap-lcd a
setter with `lcdPanelSetBacklightDriver()` (`lcd_panel.h`) from a Service
`onStart`: every level the screen goes to, 0..255, then reaches it on the lcd
task in place of the LEDC write, and `LCD_BL_PIN` stays `-1`.

**A second lamp can ride along.** `lcdBacklightOnChange(cb)` hands a board every
duty the panel backlight takes — boot reveal, wake fade, dim step, fade to dark —
and calls back once as it is registered, so a follower coming up late starts in
step. `lcdBacklightTarget()` is the configured on-level to divide by: the ratio is
the part worth following, since the screen's own brightness setting belongs to the
screen. One follower; registering again replaces it. Both are lcd task. This is
for a board whose hardware carries a light of its own — a lit keyboard, a lit
bezel — that should read as part of the same screen, not for anything that merely
wants to know the screen is awake (`sys.standby` says that, and says it to
everyone).

`lcdScreenWake()` also reports `humanDetected("screen")` to core: a screen only
leaves standby because a touch, button, or key asked it to, which makes it the
one place every input path on the device converges. Holds elsewhere that exist
only to protect an unattended node end there (see core's `sys.human_detected`).

When the panel powers off, the render loop stops (`itsPoll(portMAX_DELAY)` until
the next input/ITS wake) **and the LVGL tick is stopped** — the 2 ms `lv_tick_inc`
`esp_timer` is a ~500 Hz wake that otherwise defeats automatic light sleep the
whole time the screen is blanked. It is restarted on wake, before the fade-in
animation needs it; LVGL time is relative, so freezing the tick across sleep is
harmless (a timer that came due mid-sleep just fires once on resume).

## Storage variables

All keys are owned by this component. `s.*` settings sync to the browser.

| Key | Default | Meaning |
|---|---|---|
| `s.lcd.backlight` | `200` | Backlight 0..255 (0 = off); applied live. |
| `s.lcd.scale` | board (`LCD_UI_SCALE_DEFAULT`) | UI zoom in percent, clamped 50–250; read when the shell is built, so a change restarts the device (see [docs/shell.md](docs/shell.md#ui-zoom)). |
| `s.lcd.rotation` | board (`LCD_ROTATION`) | Which way up the picture is held: 0, 90, 180 or 270. Read by the panel before there is a UI at all — it decides which way round the display's own width and height are — so a change restarts the device. Anything else in the key is refused back to the board's value with a log line. |
| `s.lcd.inactivity_timeout` | `30` | Seconds of no input before the backlight drops right down; `sys.standby` follows 10 s later. `0` = never. |
| `s.lcd.date_format` | `"%d %b %Y, %H:%M"` | `strftime` format for the status-bar clock (live). |
| `s.lcd.launcher_order` | `""` | The launcher's tile order, a comma-separated list of app names — written by dragging an icon in the grid's edit mode, editable by hand, re-sorts live. An app it doesn't name takes its place from the build's `LCD_LAUNCHER_ORDER`, and only then from install order. |
| `s.lcd.wake_on_touch` | board (`LCD_WAKE_ON_TOUCH_DEFAULT`) | Whether the glass wakes the device from standby, as the board's button does. Seeded only where there is touch to wake with (this controller's or a board HAL's); read fresh at each standby, which is when the INT is armed as a light-sleep wake source. The waking finger is swallowed — it wakes and does nothing else — and with the key off, a touch made in standby is discarded when something else wakes the device. |
| `s.lcd.touch_sens` | `50` | How light a touch registers, 0..100 (higher = lighter), applied live. FT5x06 only — it is that part's `ID_G_THGROUP` threshold, mapped `120 - sens`, so 50 is the value its driver writes at init. Seeded and offered only where that controller is selected. |
| `sys.standby` | — | Ephemeral. Set by the component on inactivity, set/cleared by the board's button; the board acts on it. |

The status bar also *reads* keys owned by other straddles to render its glyphs:
`wifi.sta.state` / `wifi.sta.rssi` / `wifi.sta.up` (net), `battery.percent`
(board), `sys.time.valid` (core). The Log app reads `s.log.file.paste` (core
logging) to size its scrollback. None of these are owned here.

## Icons

Launcher icons ship as their SVG **sources**, read-only under
`/fixed/icons/<name>.svg`, and are rasterized on the device by the vendored
nanosvg at exactly the pixel size a tile (or the recents switcher, or the
runtime zoom) asks for — there is no build-time raster pipeline and no fixed
size buckets, so any tile size is just arithmetic. Rasters are cached in PSRAM
per (basename, size). Drop `*.svg` sources outside `data/` and stage them with
the `spangap_lcd_icons()` CMake helper
([project_include.cmake](esp-idf/project_include.cmake)):

```cmake
spangap_lcd_icons(SRC_DIR "${CMAKE_SOURCE_DIR}/assets/lcd-icons")
```

It always also stages this straddle's own [`assets/lcd-icons/`](esp-idf/assets/lcd-icons)
(`gear`, `log`, `cli` — the built-in apps' icons), merged by basename with the
consumer winning on a collision, so `SRC_DIR` is optional. Only `.svg` is
accepted — nanosvg has no raster-image path, so a PNG source needs re-authoring
as SVG (the staging script warns and skips it). nanosvg covers paths, basic
shapes, solid fills, strokes, and gradients; an icon that needs more (text,
filters, masks) is too fancy for a launcher tile — the constraint is a feature.

**The house style is one line drawing per tile**, and a new icon that follows it
lands in a dock of others without being redrawn:

```svg
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" fill="none"
     stroke="#eef3f8" stroke-width="4" stroke-linecap="round" stroke-linejoin="round">
```

- **64-unit box, and fill it.** The tile is drawn at whatever size the launcher
  and the zoom ask for, so the only scale that exists is this box: an icon
  drawn at 40 units across is permanently smaller than its neighbours. Leave a
  couple of units of margin, no more.
- **Stroke, not fill.** One weight (`4`), the light `#eef3f8` the dark dock is
  designed around, round caps and joins. A glyph alone in a tile — a question
  mark, a letter — reads lighter than an icon that fills it and may go a shade
  heavier; nothing else should.
- **Transparent everywhere else.** No plate, no rounded background tile: the
  dock provides the ground, and a filled backdrop makes one icon a sticker
  among drawings.
- **Three or four strokes.** Detail that closes up at tile size is worse than
  no detail — a globe is an outline, one meridian and the equator, and a second
  meridian is one too many.

## Sizes: one contract

**Every length in the shell is a reference pixel put through the UI zoom, and
the active stylesheet is already in device pixels.** Those are two halves of one
rule and getting either half wrong is invisible until someone runs a screen at a
different size:

- A number written in code — a padding, a gap, a font size, a hit area — goes
  through `lcdPx()` at the point of use. A literal that skips it is a length
  that shrinks as the display grows, because the type around it grew and it
  did not.
- A number that comes from `lcdStyle()` has **already** been through it.
  `lcdStyleBegin` resolves every length in the sheet once, so the sheets state
  reference pixels and the rest of the shell reads device pixels. Applying
  `lcdPx()` to a sheet field doubles the zoom.
- LVGL's own metrics — scrollbar widths, dropdown and button paddings, knobs,
  corner radii — come from the display's **DPI**, not from our zoom, so the zoom
  is written there too (`lv_display_set_dpi`) before the theme is built.
- Fonts are inherited, and the shell strips theme styles wherever it draws its
  own chrome (`lv_obj_remove_style_all`, in fifty places). A label under one of
  those finds no font in its parents and lands on LVGL's compiled-in default —
  fixed size, ignores the zoom. The scaled face is therefore set on the screen
  and on all three LVGL layers, at the root of every inheritance chain.

And a length that merely *scales* is not thereby *right*. A tile grid or a graph
band written for a 320x240 deck stays proportionally identical on a 640x480
panel, which is not the same as filling it. Anything that should use the space
it is given — the app graphs, the launcher rows — takes a share of the viewport
rather than a reference pixel count (see the Activity monitor's bands).

## Fonts

Text renders from vector faces — TTFs shipped read-only under `/fixed/fonts/` —
rasterized on the device at any pixel size. The one API, declared in
[lcd.h](esp-idf/include/lcd.h) and usable from any straddle's `lcd/` slice (lcd
task only):

```cpp
const lv_font_t* f = lcdFont(LcdFace::UI, 16);   // created + cached per (face, px)
lv_obj_set_style_text_font(lbl, f, 0);
```

`LcdFace` names a logical face: `UI` / `UI_BOLD` / `UI_ITALIC` (proportional),
`MONO` / `MONO_BOLD` / `MONO_ITALIC` (fixed-width, full box-drawing + block
elements for terminal/Micron art), and `SYMBOLS` (the `LV_SYMBOL_*` set). Four
files back the seven faces — **Lato** (UI), **Lato SemiBold** (UI_BOLD, a real
file; synthetic bold is muddy at title sizes), **DejaVu Sans Mono** (MONO), and
a **FontAwesome 5 subset** (SYMBOLS) — the italic and mono-bold/italic variants
are synthesized by FreeType from the base files. Every UI/MONO font gets the
SYMBOLS face chained as its `.fallback` at the same size, so `LV_SYMBOL_*`
renders everywhere and scales with the text it sits in. Put the base size
through `lcdPx()` when resolving, so your text follows the platform zoom —
`lcdFont(LcdFace::UI, 16)` is a 16-pixel font on every screen ever built, which
is a bug with a plausible-looking call site.

For anything terminal-shaped — a log, a console, a monitor's figures — take
**`lcdFontMono()`** instead of naming a size. It is the stylesheet's own mono
face at the current zoom, so every such surface on the device matches and
follows the zoom together.

The engine behind `lcdFont()` is a Kconfig choice, `LCD_FONT_ENGINE`:

| Choice | What it is |
|---|---|
| `LCD_FONT_FREETYPE` (default) | Hinted, CJK-capable rendering via `espressif/freetype` (~400 KB code). Synthesizes the italic/bold variants. |
| `LCD_FONT_TINY_TTF` | LVGL's tiny_ttf (~25 KB code): no hinting (soft below ~14 px), no synthesis — the synthetic faces resolve to their base face. The small-image option. |
| `LCD_FONT_BITMAP` | No engine; `lcdFont()` maps every request to the nearest compiled-in bitmap font. Smallest flash. |

`LCD_FONT_MIN_VECTOR_PX` (default `0` = off) adds a whole-image bitmap floor: a
request below it returns a hand-tuned pixel font instead of a soft vector glyph.
Independent of that knob, `MONO` requests at 5–8 px always map to the bitmap
fonts (Tom Thumb / Spleen — crisper than antialiased vector at those sizes) and
`UI` requests clamp to a 14 px minimum.

The faces are subset at build time by the `spangap_lcd_fonts()` CMake helper
(no arguments needed; `SRC_DIR` swaps in different faces of the same names),
which runs [`scripts/lcd-fonts.py`](esp-idf/scripts/lcd-fonts.py) over the
checked-in sources in [`fonts/`](esp-idf/fonts). The subsets — Latin +
punctuation + the math signs `− √ π ⁻ ʸ ˣ ₂` for UI, Latin +
box-drawing/block-elements/TUI shapes for MONO —
total ≈150 KB in `/fixed` (ui 47 KB, ui-semibold 52 KB, mono 39 KB, symbols
10 KB).

Beyond the vector faces, the straddle still compiles in the bitmap fonts
declared in [lcd.h](esp-idf/include/lcd.h) — `lv_font_montserrat_12_latin` /
`lv_font_montserrat_16_latin` (accented chrome fonts), `lv_font_spleen_5x8`,
`lv_font_tomthumb_4x6`, and `lv_font_micro_2x3` (the fixed-cell terminal
ladder, complete box-drawing + block-element coverage). They are the `BITMAP`
engine's targets, the small-`MONO` band, and remain directly usable for
fixed-cell content. Regenerate any of them with the matching `scripts/gen-*.py`
and commit the `.c`. Maintainer detail (engine internals, subset ranges, bitmap
generation, licensing) is in
[docs/shell-internals.md](docs/shell-internals.md) and
[docs/terminal-internals.md](docs/terminal-internals.md).

## LVGL gotchas

Behaviours that cost real debugging here — check these before fighting the layout
engine (several bit in [lcd_input_box.cpp](esp-idf/src/lcd_ui/lcd_input_box.cpp)):

- **Intercepting a key means `LV_EVENT_PREPROCESS`.** A plain `lv_obj_add_event_cb`
  runs *after* the widget's own class handler, so zeroing/altering the key there is
  too late — the textarea has already inserted/deleted. Register the filter as
  `filter | LV_EVENT_PREPROCESS` to run first (that's how the caps-mode backspace is
  eaten).
- **`lv_textarea_set_insert_replace(ta, txt)` keeps the pointer, not a copy**, and
  reads it after the callback returns. `txt` must outlive the event — never a stack
  buffer (a stack `char[]` gave "every first char becomes garbage").
- **A hidden object won't lay out or scroll.** `lv_obj_scroll_to_y()` and height
  reads on an object under `LV_OBJ_FLAG_HIDDEN` are no-ops; unhide first, *then*
  render / measure / scroll (else a freshly-shown page lands scrolled to the top).
- **Content size lags one frame inside `LV_EVENT_VALUE_CHANGED`** — the label hasn't
  re-wrapped yet, so a height read there is the *old* height. Force
  `lv_obj_update_layout()` before measuring, and reset the internal scroll or a
  grown box shows a phantom scrollbar with the caret hidden below the fold.
- **Flex `flex_grow` fills the main axis; per-item cross alignment doesn't exist.**
  To top-align one child and bottom-align another in the same row, size a sub-column
  to the row and justify within it (that's how the compose Send bottom-aligns).
- **A `flex_grow` item's margins are spent but not budgeted.** `find_track()` only
  measures non-grow items (`lv_obj_get_width_with_margin`), while `children_repos()`
  advances the cursor past every item's margins — so a margin on a grow item pushes
  its siblings that far past the container's edge, silently. Express the space as
  the container's padding and column gap instead, which the track does count.
  (A slider's knob overhangs its box by half a knob; that is why.)

## Dependencies

- [spangap-core](../spangap-core) — base runtime (ITS, storage, log, CLI, fs, mem).
- `lvgl`, `esp_lcd` (+ `esp_lcd_ili9341` when selected) — linked by this straddle,
  not pushed onto consumers (except `lvgl`, which `lcd.h` includes).
- `espressif/freetype` — backs the default `LCD_FONT_FREETYPE` engine. Declared
  unconditionally (the component manager can't gate a dependency on Kconfig) but
  dead-stripped from images that select another engine.

## What it does NOT own

- The touch/cursor/button/keyboard hardware reads — the consuming board's input
  HAL and its own keypad indev. The component names held keys; the board decides
  which physical key each one is.
- The browser SPA — [spangap-web](../spangap-web).
- Per-app UI content — each app/pane is owned by the straddle that installs it.
