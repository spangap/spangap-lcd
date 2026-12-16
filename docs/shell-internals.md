# Shell — internals

Maintainer reference for the phone shell (`src/lcd_ui/shell/`) and the display /
task foundation it sits on (`src/lcd_ui/`). The [operator guide](shell.md) is the
chrome view; this file is for changing it without breaking it. Everything here
runs on the lcd task unless noted.

## 1. What the shell adds

The shell is `src/lcd_ui/shell/`, glued by `shell_internal.h`, on top of the
display/LVGL/task foundation in `src/lcd_ui/`:

- **manager.cpp** — the foreground/back/home state machine, the home-bar drag
  chrome, and the retained free-function surface (`lcdShowProgram`, `lcdGoHome`/
  `lcdGoHomeInternal`, `lcdShowRecents`/`lcdShowRecentsInternal`,
  `lcdProgramFullscreen`, `lcdProgramScrollHandler`, `lcdScroll`) — the C API a
  straddle's `lcd/` slice calls from outside an `LcdApp` method.
- **launcher.cpp** — the scrolling icon grid (one vertical flex-wrap container
  with a hairline scrollbar), `shellLauncherAddTile`, drag-to-reorder over
  `s.lcd.launcher_order` above the build's `CONFIG_LCD_LAUNCHER_ORDER`, the
  edit-mode wiggle, and the icon-loaded hook.
- **statusbar.cpp** — the opaque top bar renderer (clock/wifi/upstream/battery),
  all event-driven off storage subscriptions. `lcdStatusbarAddIndicator()` hands
  a straddle a bare, content-width flex slot in the right-hand cluster, inserted
  just left of the battery via `lv_obj_move_to_index(slot, index_of(s_batt))`.
  The shell keeps no reference to the slot's contents and never interprets them —
  the caller owns the children and their updates — so the bar stays agnostic to
  consumer concepts (e.g. the reticulous gw signal bars). Contrast the older,
  still-unrendered per-app `LcdApp::setStatusIcon` stub.
- **nav.cpp** — the ESC→Back producer. LVGL has no group-wide key hook, so it
  tracks the focused object via the group's focus callback and keeps an
  `LV_KEY_ESC` handler on whatever holds focus. ESC is passed *through* (not
  consumed as Back) when the foreground app owns raw keys — a terminal/arrow-mode
  app (`_arrows()`) or a focused textarea — so the gesture only means Back where
  it would otherwise be inert.
- **recents.cpp** — the app switcher (cards over the running set).
- **stylesheet.{h,cpp}** + **stylesheet_320x240.cpp** / **stylesheet_640x480.cpp**
  — theme/geometry as data.
- **lcd_app.cpp** — the `LcdApp` install registry and service methods (covered in
  [apps-internals.md](apps-internals.md)).

Nothing on screen is special-cased chrome: even Settings is just another installed
`LcdApp`. `lcd_settings.cpp`'s `lcdSettingsInit()` wraps the existing settings
page-stack in a thin `SettingsApp` host and `lcdInstall`s it (gear icon), so it
lifts, backgrounds, and appears in recents like any app.
The built-in Log and CLI terminals are likewise `LcdApp` subclasses under
`src/lcd_ui/apps/`. The shell is the single UI — including the free functions in
the manager bullet above, which are part of it rather than a layer over it.

## 2. The lcd task & threading (foundation)

`lcd.cpp` spawns the **lcd task** ("lcd", prio 5, core 1 — core 0 hosts Wi-Fi —
32 KB **PSRAM** stack), above the prio-1 application actors (storage, log, cli,
fs), so a long UI computation holds them off until it yields; a board task that
must keep cadence through a redraw runs above it. PSRAM stack is safe because the task **never does flash
I/O**: it runs the canonical `itsPoll` loop whose notification accounting must
stay intact, so a blocking FS round-trip would desync it. Icon bytes are read by
a separate loader task (§7) and handed over with `lcdRun()`.

**LVGL is single-threaded; everything that touches `lv_*` runs on the lcd task.**
To run there from any other task, hop on with `lcdRun(fn, arg)` / `ON_LCD` (the
public sugar, mirroring storage's `ON_CHANGE`); it queues the call as an ITS aux
message on `LCD_RUN_PORT` (10) and returns immediately. `lcdGoHome()` is just
`lcdRun([]{ lcdGoHomeInternal(); })`; `lcdSetBacklight()` is just
`storageSet("s.lcd.backlight", …)` and the subscription does the rest.

**`lcdRun` is best-effort, and it returns whether the post landed.** That inbox is
bounded and shared with storage's CHANGED deliveries, and a flash flush stops every
task running from flash for the better part of a second — long enough to outlast the
200 ms send bound (the same congestion shows in the log as
`notify drop: … → [lcd]`). `false` means the callback will **never** run, so a
caller that armed anything the callback was to disarm — a "hop pending" latch, an
allocation the callback would own — undoes it on the spot; a latch that outlives its
failed post is silence for the rest of the boot. Input that must not be lost does
not take this path at all: `lcdInputSignal()` / `lcdInputISR()` set a flag and
notify, which cannot be dropped, which is why `lcdTouchPoll()` is one of them.

The loop is event-driven: indevs are `LV_INDEV_MODE_EVENT`, so `lv_timer_handler`'s
idle return is honest and the task sleeps until the next LVGL timer or a wake (an
input ISR or an ITS message). `lcdInputISR` (IRAM, DRAM-only) only flags
`s_inputPending` + `vTaskNotifyGiveFromISR`s the task; the loop then drains
indevs via `lcdInputPoll()`. Three subtleties are load-bearing:

- **Released-indev timer pause.** LVGL resumes a pointer's read timer on press
  for its own long-press timing and can miss the release-pause, leaving it
  auto-reading at ~30 Hz; `lcdPauseIdleInputTimers()` runs each pass to stop it.
- **Blank skip.** While `lcdScreenIsOff()`, the loop skips rendering and sleeps
  on `portMAX_DELAY` so the chip can light-sleep; keyboard keys arrive as
  `lcdRun` aux and wake it.
- **Anim CPU boost.** Animation frames are timer wakes, not notifies, so the loop
  pins 240 MHz (`pmBoost`) on the rising edge of `lv_anim_count_running() > 0`
  and releases on the falling edge — otherwise inertial flings run at the DFS
  floor.

**Held keys are reconciled, not queued** (`lcd_held_keys.cpp`, API in the README's
input-HAL section). `lcdKeyReport()` runs on the board's task and touches only
atomics — a held bit, a "this press began claimed" (grabbed) bit, a per-key count
of grabbed presses, the claim count — then sets a dirty flag and
`xTaskNotifyGive`s the lcd task, so it never waits and nothing reported can be
dropped. `lcdKeysService()`, first thing each loop pass after `itsPoll`, is a
no-op unless that flag is set; otherwise it snapshots the subscriber table (eight
slots, written by subscribing tasks under a spinlock) and works out per
subscriber what it is owed: a press count it has not seen becomes a down (preceded
by the up it never got, if the previous press is still marked keyed), and a keyed
key that is no longer held, grabbed and claimed becomes an up. Unseen presses of a
key with no claim left are skipped. Each edge goes out with
`itsSendAuxByTaskHandle(…, timeout 0)`. The per-subscriber delivery state (keyed
bits, presses seen, time of the first failed send) belongs to the lcd task alone; it is reset
when a slot changes hands, kept when the same task resubscribes on another port,
and a fresh subscriber starts with the current press counts as seen.

A failed send ends that subscriber's pass; the edge stays owed, the dirty flag is
re-set and a one-shot `esp_timer` ("lcdkeys") kicks the loop again in 20 ms. The
first failed pass records `esp_timer_get_time()` and a fully delivered pass
clears it. The limit is time, not a count of passes, because anything else
that wakes the lcd task services the subscribers too: once 1 s has passed with
no fully delivered pass, the next failed pass drops the subscriber from the
table (only if its slot still holds the same subscription)
with a `warn`, and its owed edges — an up included — are abandoned. Each press
count seen for the first time calls `lcdActivity()`.

**Bring-up handshake.** `lcdInit()` spawns the task and **blocks on a binary
semaphore** until the task signals the panel controller is initialised and the
UI tree built (or a 5 s timeout). The panel shares the SPI bus with peripherals
whose init runs after `lcdInit()` returns (SD, LoRa), so the one-shot controller
sequence must be off the bus first. The task signals **before** the first frame
and lets the loop's `lv_timer_handler()` flush it — an inline `lv_refr_now()`
here would flush off the loop path and desync the `itsPoll` notification
accounting.

## 3. Display & LVGL bring-up (foundation)

`lcd_panel.cpp` brings up the SPI bus, panel-IO, and controller (ST7789 built
into `esp_lcd`, ILI9341 via the managed component, or the quad-SPI NV3031B
through `lcd_panel_nv3031b.cpp`) entirely from `CONFIG_LCD_*`. In quad mode the
panel-IO takes 32-bit commands with no D/C line: the NV3031B driver frames each
command as `02 00 <cmd> 00` and each pixel write as `32 00 2C 00`, and its
mirror bits are taken against the controller's reversed scan so the generic
rotation table lands upright. `lcd_panel_rgb.cpp` is the RGB half of the
`CONFIG_LCD_BUS_SPI`/`_RGB`/`_DSI` choice — a timing generator over a PSRAM
framebuffer, no panel-IO and no controller driver, the glass having been
configured by the board before this runs. `lcd_panel_dsi.cpp` is the DSI half:
the same framebuffer model on the P4's MIPI-DSI link, whose controller is
configured over that link, from the table the board registered with
`lcdPanelSetInitSequence()`, before the video stream starts. Exactly one of the
three files compiles. Resolution can't be probed from a panel on any of them,
so native size + rotation are config; a framebuffer panel scans out in the
glass's own order, so a turn there is the flush's work rather than a
controller's — `lcdPanelBlit` transposes each rendered strip in 16x16 tiles,
which is what keeps a transpose off the cache's worst path. The same
rotation/mirror transform is applied to raw touch
(`lcdPanelOrientTouch`) so touch and pixels always agree. It also exposes the
LEDC backlight (`lcdPanelBacklight`) and panel display on/off for standby
(`lcdPanelDisplayPower`, GRAM retained for instant wake).

`lcd_lvgl.cpp` is LVGL v9 over `esp_lcd`:

- **Draw buffer** — ONE strip in internal DMA-capable RAM (`MALLOC_CAP_DMA`),
  `RENDER_MODE_PARTIAL`, sized by `CONFIG_LCD_DRAW_STRIP_KB` (default 8 KB = 12
  lines of a 320-wide panel) and halved at bring-up until it leaves
  `LCD_DRAW_RESERVE_B` of that heap standing. That reserve is load-bearing: the
  SPI driver allocates a private DMA buffer from the same heap for any
  transaction whose buffer is not DMA-capable — every SD read into a PSRAM
  cache — later than us and under WiFi, and its failure path is unchecked in
  the caller, so it lands as a `LoadProhibited` inside `memcpy` rather than an
  error. A greedy strip does not fail here; it fails there. Not
  two: the flush waits for its own DMA before returning (it must, see below), so
  LVGL can never render into one buffer while the other flies — a second buffer
  would only halve the strip for nothing. **The strip size is the redraw you can
  see**: a repaint costs (area / strip) transfers, each with a bus lock, a DMA
  setup and a completion wait, so at the old 4 KB a keypress repainting its
  keyboard was twenty transfers and the colour visibly travelled down the glass.
  A strip must fit the shared bus's `max_transfer_sz`, which is why every driver
  that may bring that bus up states the same `SPANGAP_SPI_MAX_TRANSFER`
  (spangap-core's `spi_helper.h`) rather than its own modest need —
  first-caller-wins, and what it wins for everyone is the transfer ceiling.
- **Flush** — swaps RGB565 to big-endian (ST7789 wants BE) and **holds the
  shared-bus lock across the whole transfer including the async DMA drain**. This
  is load-bearing: `esp_lcd` releases the SPI driver's own lock the moment the
  colour DMA is *queued*, so without `spiHelperBusLock()` a co-resident polling
  driver (LoRa on the same SPI2 bus) can grab the bus mid-DMA and panic. The
  flush blocks on a binary semaphore given from the `on_color_trans_done` ISR.
- **Indevs** — touch (`LV_INDEV_TYPE_POINTER`, multipoint optional), a keypad
  indev for the board button, and a pointer-with-cursor indev for a trackball.
  A focus group (`lcdInputGroup()`) is created regardless so a button/keyboard-
  only board drives the same UI.

LVGL's heap is routed to spangap's central allocator: `lv_mem_spangap.cpp`
(gated on `CONFIG_LV_USE_CUSTOM_MALLOC`) implements LVGL's full custom-malloc
backend, routing `lv_malloc/realloc/free_core` through `gp_*` (PSRAM on PSRAM
targets). The straddle's `kconfig:` block adds `CONFIG_LV_USE_SNAPSHOT=y`, which
the recents thumbnails need (§6).

## 4. The state machine (manager.cpp)

Stack-free model: the launcher is the root, apps are peers, one app foreground at
a time. The **running set** (recents membership) is exactly the apps whose root
layer currently exists — `onCreate` called, `onClose`/eviction not yet — so the
resident layer *is* the membership, no separate bookkeeping. A program layer's
`user_data` holds its owning `LcdApp*` (non-null distinguishes a program layer
from the launcher grid), so a layer `LV_EVENT_DELETE` can null the app's root and
clear the foreground without any stored back-pointer to dangle.

`shellOpenApp(app)` sets the foreground **before** `onCreate` (so an app's
`setFullscreen`/`setScrollwheelArrows` during build bind to itself), builds the
layer lazily on first open, snapshots and hides the previous app, applies chrome,
restores focus, and hides the launcher behind the new app.

`shellNavigate(NavIntent)` is the single consumer:

- **HOME** — snapshot the foreground for recents, fade the launcher in over
  200 ms, slide the app up off the top (220 ms ease-in), then re-park it hidden
  and fire `onHide()`.
- **BACK** — `onBack()`; if unhandled, recurse to HOME.
- **RECENTS** — fade the foreground app out while `shellRecentsShow()` fades the
  switcher in; the app keeps running underneath, BACK restores it.

When recents is visible, a non-RECENTS intent first dismisses recents back to the
underlying app (restoring its opacity) or the launcher.

**Stop / evict.** `shellStopApp(app)` is the one termination path: `onClose()`,
`_reclaimLedger()`, delete the root layer (whose `LV_EVENT_DELETE` nulls the app's
root and clears the foreground), and — if the app was foreground and recents
isn't up over it — reveal the launcher and re-apply chrome. `LcdApp::stop()` and
the recents swipe-up both reach it; an app also calls `stop()` on itself to leave
the foreground when it can't function. `shellEvictApp` (memory-pressure eviction)
delegates to the same function, so the two are one teardown.

**Chrome.** `applyChrome()` derives status-bar visibility (hidden if the
foreground app is fullscreen or opts out via `Config::statusBar`), the foreground
layer's geometry (`y = statusBar.h`, or 0 fullscreen), and trackball-arrows mode
from the foreground app's flags. Re-run on every open/home and on `shellAppChanged`.

**Edge-pan targeting.** `lcdScroll` hands its deltas to the app's scroll handler
if it registered one, otherwise `findScrollable()` picks the widget to move. Two
rules make that pick the one under the finger. It walks children **last to
first**, because that is LVGL's z-order — a later child draws over its earlier
siblings — so a UI that stacks opaque layers in one parent (Settings' page stack,
where every parent page stays alive and scrollable beneath the page on screen)
pans the page you are looking at. And a candidate must carry
`LV_OBJ_FLAG_SCROLLABLE`: any object whose children overflow reports a non-zero
`lv_obj_get_scroll_*`, so without the flag test a row holding a
slightly-too-tall control passes for a scroll container and swallows the pan a
few pixels at a time.

**Home-bar drag** is manual (LVGL gestures are unreliable on a short strip): a
centre-only clickable patch on `lv_layer_top()` with `PRESS_LOCK`, driving the
lifted-app translate by hand; release computes the lifted fraction and routes to
HOME / RECENTS / spring-back.

## 5. Per-app keypad focus

The launcher tiles, app widgets, and built-in nav all share one focus group
(`lcdInputGroup()`). To stop a backgrounded app from stranding the shared group's
focus on an offscreen widget, the manager **saves and restores focus per app**:
on leaving the foreground, `saveFocus(app)` records the focused object **iff it
belongs to that app's tree**; `restoreFocus(app)` re-focuses it on return (if
still valid). The saved focus is cleared when the app's root is deleted. App
authors add their own focusable widgets to `inputGroup()` and otherwise do
nothing — the save/restore is automatic (this is what `LcdApp::inputGroup()`
fronts). One rule for them: don't focus a widget at build time (`onCreate`)
unless the app should seize the keyboard the instant it opens — focus on tap
instead. Auto-focusing on build hands the shared keypad group to that app the
moment it is installed, which is the same failure the per-app save/restore
guards against from the other side.

## 6. Recents thumbnails (recents.cpp + lcd_app.cpp)

A recents card shows a half-scale PSRAM snapshot of the app's last foreground
frame. The manager calls `app->_captureThumb()` the moment the app leaves the
foreground (HOME slide-up, RECENTS fade, or being hidden by another open) — while
the root is still drawn and opaque. `_captureThumb` (`LcdApp`) uses
`lv_snapshot_take` (RGB565, matching the panel) into a PSRAM buffer, then
downscales to half size through a hidden canvas (`LV_USE_SNAPSHOT` + `LV_USE_CANVAS`),
keeping only the miniature; it falls back to the full snapshot if the canvas/mini
alloc fails. The thumbnail is freed when the app is evicted. Per-card vertical
drag mirrors the home-bar drag; total finger travel (`kTapSlop`) separates a tap
(open) from a horizontal scroll (between cards) from a vertical swipe (terminate).

`LcdApp::setRecentsSubtitle()` stores a per-app subtitle string, but `addCard`
currently renders only the name — the subtitle is not yet shown.

## 7. Icons: runtime SVG raster + cache + loader (lcd_icons.cpp, foundation)

Icons ship as `.svg` sources at `/fixed/icons/<basename>.svg` (staged by
`spangap_lcd_icons()` → `scripts/lcd-icons.py`, consumer dirs merged over the
platform defaults by basename) and are rasterized on the device by the vendored
nanosvg (`third_party/nanosvg/`, bodies compiled once in `nanosvg_impl.c` with
`-w` — C99 upstream code, kept away from our `-Werror` C++ flags). Three-stage
hand-off, no locks, solving "the lcd task can't do flash I/O or heavy CPU":

1. **Loader task** ("lcd_load", prio 1, core 1, 8 KB PSRAM stack) blocks on a
   FreeRTOS request queue (`LCD_ICON_QUEUE_DEPTH` = 16) of `(basename, px)`
   requests. It reads the SVG into a private buffer (`nsvgParse` mutates and
   NUL-terminates its input, so the mmap window can't be parsed in place;
   > `LCD_ICON_MAX_SVG` = 128 KB is rejected), parses, rasterizes into a px×px
   box (aspect preserved, px clamped to `LCD_ICON_MAX_PX` = 256), converts
   RGBA8888 → `LV_COLOR_FORMAT_RGB565A8` (a little-endian RGB565 colour plane
   followed by an alpha plane) in PSRAM, and hands the finished
   `lv_image_dsc_t` back via `lcdRun(onLoaded, …)`. It has no `itsPoll` loop,
   so the fs proxy's pickup-wait can't desync anything.
2. **`onLoaded`** (lcd task) drops the icon into the in-RAM cache
   (`unordered_map`, key `"<basename>@<px>"`) and calls
   `lcdLauncherIconLoaded(basename, px)`. A cache entry is **never replaced**:
   the raster for a `(base, px)` is the same picture whoever asked, so a
   duplicate load frees itself rather than swapping in. That is what makes the
   descriptor pointers below safe to hold — swapping would free a buffer under
   live `lv_image`s, which stays on screen until something repaints that region
   (a cursor crossing it) and then draws from freed memory.
3. The launcher (and recents' no-snapshot fallback) sets the cached descriptor
   directly with `lv_image_set_src(img, lcdIconDsc(base, px))` — no `lv_fs`
   indirection, no decoder, zero flash on the lcd task.

There is no fixed resolution anywhere: a tile requests its icon at the sheet's
`launcher.iconPx × lcdUiScale()` and recents at `recents.iconPx × lcdUiScale()`,
so a boot at a different UI zoom rasterizes everything at the size it will be
drawn — crisp at every factor by construction. The internal API is
`lcdIconRequest(base, px)` / `lcdIconReady(base, px)` / `lcdIconDsc(base, px)`
(`lcd_internal.h`); descriptor pointers are stable for the cache's lifetime, and
the cache lives as long as the boot does. `lcdIconRequest` keeps a set of keys
already queued and drops a repeat, because the natural way to use this API is to
re-request on every cache miss from a refresh loop — without the guard, one
widget polling for one icon fills the 16-deep queue with duplicates of it. The
key is cleared when the load lands, failures included, so a raster that could not
be built can be asked for again.

## 8. Inactivity, standby, boot reveal

The inactivity timer (`lcd_lvgl.cpp`, armed by the `s.lcd.inactivity_timeout`
subscription) expires into `dimEnter()`, which drops the backlight to `dimLevel()`
and starts a second one-shot, `kDimGraceMs` (10 s). Only that second timer sets the ephemeral
`sys.standby` key; the **board** owns what standby means and calls
`lcdScreenSleep()`/`lcdScreenWake()` off it. `lcdActivity()` calls `dimLeave()`
and re-arms on every input edge, so a touch in the grace window restores full
brightness and buys another full timeout — the point of dimming first is that
the screen asks before it goes, and answering costs a touch rather than a wake.

`dimLevel()` is `kDimLevel` (20 of 255), or half `s.lcd.backlight` when that is
dimmer still, floored at 1 while the configured level is non-zero. A fixed low
duty rather than a fraction because half of a bright screen is barely a change,
and a dim nobody notices asks nothing; halving only takes over for a screen
already below it, so the step is always downward. Reaching 0 would read as asleep
and defeat the question outright.
Every path that takes the screen elsewhere — `lcdScreenSleep`, `lcdScreenWake`, a
keep-awake hold — clears the grace timer first, so it can never
fire against a screen that has already moved on. A hold is either a mirror
viewer's (`lcdMirrorApplyHold`) or a program's (`lcdHoldAwake`, one per holder
name — a call in progress, say); while any is held the blank timer is never
armed, and the last one released re-arms it. Only the timeout is suspended: the
operator can still put the screen to sleep by hand. `sys.standby` is the only
lever either direction: taking a hold
also leaves standby by clearing that key rather than calling `lcdScreenWake()`
itself, so the board's view of standby never drifts from the panel's — storage
dedups a write that repeats the current value, so a key left set behind the
board's back would swallow the next timeout expiry outright. The backlight is held dark
from boot and faded up only once launcher icon loads go quiet (`lcdBootSettleKick`,
debounced with a hard cap), so the UI never flashes on half-built.

Every duty goes through one function, `blApply()` — `lcdPanelBacklight` plus the
`s_blCur` store plus the optional follower registered by `lcdBacklightOnChange`.
A board with a lamp of its own (a lit keyboard) registers there and scales what it
gets by `lcdBacklightTarget()`, which is why the follower is fed the live duty and
not the ratio: the ratio is the part it wants, but the division is its own, and
the same hook serves a board that wants the absolute number. Registering calls
back at once, so the order of bring-up between the lcd task's input init and the
first fade doesn't matter.

## 9. Fonts: the (face, px) engine (lcd_fonts.cpp, foundation)

`lcdFont(LcdFace, px)` (public, `lcd.h`) is the one wrapper; everything
downstream consumes the returned `lv_font_t*` identically. Three build variants
behind it (`choice LCD_FONT_ENGINE`, `esp-idf/Kconfig`):

- **`LCD_FONT_FREETYPE`** (default, `select LV_USE_FREETYPE`) —
  `lv_freetype_font_create()` over `/fixed/fonts/<face>.ttf`.
  `LV_FREETYPE_USE_LVGL_PORT` stays off (its default), which keeps FreeType on
  plain stdio streams: `FT_New_Face` → `fopen` → IDF VFS → spanfs
  memcpy-from-mmap, so every read is safe from any task (PSRAM stacks
  included) and never touches the flash driver or LVGL's `lv_fs` drive-letter
  layer. Italic and mono-bold/italic are synthesized from the base file via
  `LV_FREETYPE_FONT_STYLE_ITALIC`/`_BOLD`; `UI_BOLD` is a real SemiBold file.
- **`LCD_FONT_TINY_TTF`** (`select LV_USE_TINY_TTF`) — the file bytes are read
  once into a PSRAM buffer and handed to `lv_tiny_ttf_create_data()` (the
  buffer is kept for the font's lifetime and freed on reset). No hinting, no
  synthesis: the synthetic faces resolve to their base face.
- **`LCD_FONT_BITMAP`** — no engine; every request maps to the nearest
  compiled-in bitmap (`SYMBOLS` → stock `lv_font_montserrat_14`, which has
  FontAwesome merged; UI → the Montserrat latin subsets; MONO → the pixel-font
  ladder).

Four subset TTFs back the seven faces: `ui.ttf` (Lato Regular),
`ui-semibold.ttf` (Lato SemiBold), `mono.ttf` (DejaVu Sans Mono), and
`symbols.ttf` (a FontAwesome 5 subset trimmed to exactly the `LV_SYMBOL_*`
codepoints). Every created UI/MONO font gets its `.fallback` chained to
`lcdFont(SYMBOLS, px)`, so `LV_SYMBOL_*` call sites don't change and symbols
scale with the text they sit in. Fonts are cached per `(face, px)` (key
`(face<<8)|px`); an engine failure (missing file, OOM) falls back to a bitmap
without caching the failure. `lcdFontsReset()` frees every cached font; a caller
that resets must first re-style every widget holding a freed font, so nothing in
the shell calls it — the cache lives as long as the boot does.

Size handling inside `lcdFont()`: px clamps to 4–200; `MONO` at 5–6 px returns
Tom Thumb 4×6 and at 7–8 px Spleen 5×8 (hand-tuned bitmaps beat antialiased
vector at those sizes — LVGL's FreeType is always AA); `UI` clamps up to 14 px
(proportional vector below that is too soft to read); and
`CONFIG_LCD_FONT_MIN_VECTOR_PX` (default 0 = off) is a general whole-image
bitmap floor a board can dial back in (e.g. a high-DPI panel zoomed way out).

Two build-system rules keep this working:

- **FreeType is not linked by LVGL's Kconfig alone.** LVGL's `esp.cmake`
  compiles `lv_freetype.c` when `CONFIG_LV_USE_FREETYPE=y` but its
  `PRIV_REQUIRES` is only `esp_timer log` (+`fatfs`), so nothing provides
  `ft2build.h` or the archive. `CMakeLists.txt` wires it under
  `CONFIG_LCD_FONT_FREETYPE`: `idf_component_get_property` on `lvgl__lvgl` and
  `espressif__freetype`, then `target_link_libraries(lvgl PRIVATE freetype)` —
  the same pattern `esp_lvgl_port` uses. The `espressif/freetype` dependency
  itself is unconditional in `idf_component.yml` (the component manager can't
  gate deps on Kconfig); an unreferenced static lib is dead-stripped.
- **The TTFs must be raw.** `scripts/lcd-fonts.py` (invoked by
  `spangap_lcd_fonts()`) subsets with fonttools' `pyftsubset` — UI faces to
  Latin + punctuation + a few math signs (− √ π ⁻ ʸ ˣ ₂), mono to Latin +
  U+2500–259F box/blocks + TUI
  arrows/shapes, hints kept, no `--flavor` so the output is uncompressed and
  mmaps in place (`symbols.ttf` is already exactly the `LV_SYMBOL_*` set and is
  copied verbatim). Best-effort by design: without importable fontTools it
  copies the source TTF through verbatim, so the firmware still builds — the
  face just isn't shrunk. Subset cost in `/fixed`: ≈150 KB total.

`lcdFontsInit()` is a no-op bring-up seam (`lv_init()` already initialises
FreeType when `LV_USE_FREETYPE=y`; tiny_ttf needs no init).

Icons deliberately do **not** use LVGL's own SVG support: `LV_USE_SVG` hard-
requires `LV_USE_VECTOR_GRAPHIC` — the bundled ThorVG vector-graphics engine,
hundreds of KB — where nanosvg is two vendored headers. Revisit only if vector
*drawing* (not just icons) becomes a platform need.

## 10. The stylesheet, theme, and zoom

`stylesheet.h` is theme + geometry as data: one `LcdStyle` per (name, screen
size), selected at `lcdStyleBegin(w, h)` by the real panel size and calibrated.
The shell reads geometry/colour/font from `lcdStyle()` instead of `#define`d
magic numbers, so a second board is a new sheet, not code. Two ship. The 320×240
dark sheet (`stylesheet_320x240.cpp`) is the default any panel without one of
its own falls back to — status bar 24 px on dark navy, tiles derived from a
72 px `minTilePx` floor with a 36 px base icon, and the recents/nav/gesture
thresholds — and it is written in proportions rather than absolute positions, so
it holds its shape wherever the zoom puts it. `stylesheet_640x480.cpp` is the
sheet for a panel with no keys at all (the Waveshare 2.8B, held landscape): the
same 4:3 grid, asking for the navigation bar that a board with no Back button
needs. `LcdStyle::navBar.defaultHidden` and `LcdApp::Config::navBar` are both
declared and **not read** — there is no bar yet, and that board navigates by
gesture like the rest. `LcdStyle::core.maxResidentApps` (4) is
declared as an eviction cap but is **not currently enforced** — teardown is
only user-driven (a recents swipe-up, or an app stopping itself; see §4).

**Font tokens.** Sheet font fields are `FontSpec { LcdFace face; int basePx; }`
specs at 100% zoom; the resolved `const lv_font_t*` fields next to them are
*outputs*. `calibrate()` resolves `px = round(basePx × uiScale)` through
`lcdFont()`.

**One number scales the shell, and only one.** `uiScale` is the whole of it:
every length the UI states goes through `lcdPx()` and every font size through
the line above, both multiplied by exactly the same factor, so a sheet's
proportions survive any zoom. They do not if type scales on a second,
panel-derived factor while the padding around it does not, so there is no
`displayH` term in this resolution and there must not be one. What a bigger
panel is worth in zoom is a judgement about the *glass* (pixel pitch, how far
away it is held) that no
ratio of pixel counts answers, and `lv_display_get_dpi()` cannot answer it
either — driver DPI is too often bogus. So it is stated:
`CONFIG_LCD_UI_SCALE_DEFAULT` per board, `s.lcd.scale` per operator.

**Theme.** `lcdStyleBegin()` installs a dark
`lv_theme_default` wrap (primary/secondary colours + the resolved UI font), so
labels created by any straddle's `lcd/` slice inherit the platform font with
zero effort — only the clock, titles, and mono content name fonts explicitly
(the status bar's symbol labels, for instance, inherit the theme font and reach
FontAwesome through its symbol fallback).

**Derived launcher grid.** Tile size derives from the viewport, not the sheet
(`launcher.cpp gridFor()`): `cols = floor(usableW / (minTilePx × uiScale))` and
`tileW` fills the row; `tileH` divides the viewport height into `launcher.rows`
rows, floored at the bare icon + label line height so a panel too short to hold
that many rows scrolls instead of clipping the label. `launcher.rows` is
therefore a *fit target* — how many rows must be reachable without scrolling —
not a capacity: the grid is one flex-wrap container and takes any number of
tiles. Tiles are flex-column buttons (icon over label); `cols`/`tileW`/`tileH`
still exist in the sheet but the derived grid is what renders.

**Tile order.** `s.lcd.launcher_order` and `CONFIG_LCD_LAUNCHER_ORDER` are both
comma-separated lists of `Config::name` — the operator's order and the buildable
straddle's. `rankOf()` reads a tile's position out of the first, else out of the
second plus `kBuildTier` (1 << 16, past any position the key could hold), else
`INT_MAX`. `applyOrder()` `std::stable_sort`s a vector of tile records by that
rank — so apps neither list names keep install order, last — and realizes the
permutation with `lv_obj_move_to_index(tile, i)` for ascending `i`. Every tile
add ends in `applyOrder()`, so incremental installation still lands each tile
where the lists want it without a separate insert-position path.

The two lists are read on every sort rather than the build's being seeded into
the key at first boot, which is what lets a build change reach a device that has
already been rearranged: `saveOrder()` writes only the apps installed at the time
of the drag (and only what fits its 256-byte buffer), so an app that arrives with
a later image is unnamed in the key and takes the build's position instead of
falling to the end.

The key is live (`NOW_AND_ON_CHANGE`), which also absorbs the write a drop makes:
`applyOrder()` only moves children, so the change notification for our own
`storageSet` sorts to the order already on screen and stops. `saveOrder()` reads
the order back off the container's children — each tile carries its `LcdApp*` in
`lv_obj_set_user_data`, which is what makes that a one-pass walk.

**Drag to reorder.** `dragBegin()` takes the tile. It follows the
finger through `translate_x/y`, **not** a position or `LV_OBJ_FLAG_FLOATING`:
flex owns the position (a `set_pos` would be overwritten at the next layout), and
taking the tile out of the flow would *close* the gap instead of opening one. The
reserved slot the translate leaves behind is exactly the space that opens up.

`dragFollow()` recomputes the translate as `finger − grabOffset − base`, where
`base = coords − currentTranslate` — so it stays correct after the slot moves
under it. `dragReindex()` moves the tile to the index of whichever sibling's slot
contains its centre, then `lv_obj_update_layout()` + `dragFollow()` again, since
the reindex changed its base. The pad gaps between slots match no sibling, which
is the hysteresis: a tile straddling two stays put until it commits.

`dragTargetIndex()` picks the destination by **counting** the other tiles whose
slot sorts before the dragged tile's centre in reading order, rather than
hit-testing the slot under it. Hit-testing cannot reach the last position: the
space after the final icon belongs to no slot, so there is nothing there to trade
places with (the pad gaps between slots have the same problem). Counting always
yields an index in `[0, n-1]`, and the boundary at each slot's centre is the snap
point.

`LV_OBJ_FLAG_SCROLLABLE` comes off the grid for a drag so the gesture can't be
stolen. The grab threshold (`kDragSlopPx`, 3) is well inside LVGL's
`scroll_limit` (10), so the flag is always off before a scroll could be decided.
The cost is that the grid can't scroll normally mid-drag, which `dragScrollTick()`
covers: a finger held near either edge scrolls it by hand at 6 px per 60 ms, then
re-follows and re-indexes.

`lv_indev_active()` is only live while LVGL is processing an input event — it
reads back null from a plain timer — so `dragScrollTick()` can't ask for the
pointer position. The event handlers leave it in `s_lastPX/s_lastPY`, which is
also what `dragFollow()` reads, so both paths aim at the same point.

**Gesture model.** The 700 ms hold that enters edit mode is timed from
`LV_EVENT_PRESSING` against the press timestamp, not taken from
`LV_EVENT_LONG_PRESSED`: LVGL's long-press threshold belongs to the whole indev,
so raising it for tiles would raise it for every other widget too. LVGL sends
`PRESSING` on every read while a finger is down, moving or not, so the press
timestamp is the whole clock. Out of edit mode a moved press is left alone and
the grid scrolls it; in edit mode a moved press grabs at once. `s_suppressClick`
covers the `CLICKED` LVGL still sends after a drag or an edit-mode entry.

**Wiggle.** One `lv_timer` at 100 ms walks an 8-frame cycle over five stops
(−20°, −10°, 0°, +10°, +20°, out and back, in LVGL's 0.1° units — each end
visited once) and applies it to every tile's `lv_image` via
`lv_image_set_rotation`; the pivot is set to the icon centre at tile build. The
tile in hand is held at 0° instead — the cue that it is lifted. The wiggle IS
edit mode: `editEnter()` starts it, and any `CLICKED` (a tile's, or the grid's
own, so bare grid works too) ends it.

**Zoom flow.** `s.lcd.scale` (percent, default 100, clamped 50–250; the
Settings picker offers 10% steps to 150 and 25% steps above it) is read **once**,
by `calibrate()` at `lcdStyleBegin()`, into `lcdUiScale()`. Everything the shell
builds — sheet fonts, the derived launcher grid, icon raster sizes, every pane a
straddle contributes — is sized from that one read.

`lcd.cpp` subscribes to the key and **restarts the device** on a change:
`lcdSettingsRebootNotice()` covers the screen, then a one-shot `lv_timer` at
400 ms does `storageSave()` + `esp_restart()` (the delay is what puts the notice
on the panel before the chip goes). Reflowing in place instead would mean
rebuilding, at the new scale, everything already laid out at the old one —
including the settings pane the picker is being operated from — and every font
and icon cache entry behind it. A boot does that correctly by construction, and
the picker's caption says it will happen.

## 11. Pitfalls

- **Never do flash I/O on the lcd task** — it breaks the `itsPoll` notification
  accounting. Read elsewhere (the loader) and hand bytes over with `lcdRun`.
- **Hold the shared-bus lock across the whole panel DMA**, not just the queue —
  see §3; dropping it early panics a co-resident SPI driver.
- **Set the foreground before `onCreate`** so an app's chrome flips bind to
  itself, not the previous foreground.
- **`Config::navBar` and `Config::fullscreen` are not consumed** — only
  `statusBar`, `name`, and `iconBasename` are read at install.
  Fullscreen is a runtime flag set via `setFullscreen()`; there is no on-screen
  nav bar renderer yet (navigation is gesture + ESC + board button).
- **`setStatusIcon` / `setRecentsSubtitle` are stubs/unrendered** — don't present
  them as working chrome.
- **PSRAM-stack tasks must not `printf`** — use `info()`/`warn()`/etc. LVGL's
  own diagnostics are covered: `lv_log_register_print_cb` routes them into the
  logger tagged `lvgl` (`lcd_lvgl.cpp`), level-mapped, never printf.
- **A dead image source is named, not just reported.** LVGL refuses an image
  whose source lacks the image magic (`image src 0x… invalid magic`) — a widget
  still pointing at freed memory — and gives only the address. The log callback
  answers that one error by walking the active screen and the three layers for
  every image (canvases included) sourcing that address, and logs each holder:
  image or canvas, shown or hidden, its coordinates, the nearest label beside
  it, and the app whose root it sits under; plus the shell screen, the
  foreground app, and the 16 bytes now at the address. "Held by no image
  widget" means the source was a draw call's own (a snapshot, a canvas layer).
  Once per address, since the refusal repeats every frame.
- **Enabling `LV_USE_FREETYPE` alone does not link FreeType** — LVGL's
  `esp.cmake` never links it; the `target_link_libraries(lvgl PRIVATE
  freetype)` glue in `CMakeLists.txt` is required (§9). Symptom of losing it:
  `lv_freetype.c` can't find `ft2build.h`.
- **Don't call `lcdFontsReset()` while widgets still hold the results** — a
  label styled with a freed `lv_font_t*` crashes on the next redraw. The
  launcher rebuild shows the safe order: delete the widgets first, reset,
  rebuild. Icons have no reset: the cache never drops an entry, so an
  `lcdIconDsc()` pointer is good for the device's uptime.
- **`nsvgParse` mutates its input** — never hand it the spanfs mmap window;
  copy the SVG out first (§7).
- **A stylesheet sheet must be `extern const`** — a namespace-scope `const` has
  internal linkage by default, so `stylesheet.cpp`'s registry can't see a sheet
  defined in another TU (`stylesheet_320x240.cpp`) unless that definition is
  declared `extern const`. A new board's sheet has to do the same or it won't
  link into the registry.
- **The status bar lives on `lv_layer_top()`**, always frontmost; program layers
  and the launcher are screen children below `statusBar.h`. The top layer is kept
  click-through except the small home-bar patch.
