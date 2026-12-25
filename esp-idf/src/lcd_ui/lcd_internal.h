/**
 * lcd_internal.h — cross-file glue for the lcd component (private to src/lcd_ui).
 *
 * Public API is lcd.h; the input HAL is lcd_input.h. This header wires the
 * internal modules: core task (lcd.cpp), panel bring-up (lcd_panel.cpp), LVGL
 * bring-up (lcd_lvgl.cpp), icon cache + loader (lcd_icons.cpp), and the shell
 * (shell/, glued by shell_internal.h). Everything here runs on the lcd task
 * unless noted.
 */
#pragma once

#include "lvgl.h"
#include "lcd.h"
#include "lcd_input.h"
#include "esp_lcd_types.h"
#include "esp_lcd_panel_dev.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Opaque status bar height in device px, reserved at the top of the screen —
 * the active sheet's, so it follows the display and the zoom. Program layers
 * and the launcher live below it. */
int         lcdStatusBarH(void);

/* ---- lcd.cpp ---- */
/** The lcd task handle (for aux sends from other tasks / the loader). */
extern TaskHandle_t lcdTaskHandle;
/** Registered input HAL (lcdSetInput), or nullptr if none. */
const lcd_input_t* lcdInput(void);
/** Whether a consumer reported a hardware text keyboard (lcdSetHasKeyboard).
 *  Settings text fields edit in place when true, else use the on-screen kb. */
bool lcdHasKeyboard(void);

/** The turn the picture is held at: `s.lcd.rotation`, one of 0/90/180/270,
 *  seeded from CONFIG_LCD_ROTATION. It is read once, by the panel module at
 *  bring-up, because rotation decides the display's size and every length the
 *  shell has laid out against it — so changing it restarts the device, exactly
 *  as changing the UI zoom does. */
int         lcdRotationSetting(void);

/* ---- lcd_panel.cpp: generic Kconfig-driven panel + backlight ---- */
/** Bring up the SPI bus + panel-io + controller from CONFIG_LCD_*; returns the
 *  panel handle and, via the out params, the panel-IO handle and the final
 *  (post-rotation) display size. Installs the shared GPIO ISR service. nullptr
 *  on failure. */
esp_lcd_panel_handle_t lcdPanelInit(esp_lcd_panel_io_handle_t* ioOut, int* wOut, int* hOut);
/** lcd_panel_nv3031b.cpp: the NV3031B quad-SPI controller behind the esp_lcd
 *  panel ops, on an io lcdPanelInit created in quad mode. */
esp_err_t   lcdNewPanelNv3031b(esp_lcd_panel_io_handle_t io,
                               const esp_lcd_panel_dev_config_t* cfg,
                               esp_lcd_panel_handle_t* out);
/** Backlight 0..255 (0 = off) via CONFIG_LCD_BL_PIN (LEDC). No-op if no BL pin. */
void        lcdPanelBacklight(uint8_t level);
/** Panel display on/off for the inactivity standby (GRAM retained → instant wake). */
void        lcdPanelDisplayPower(bool on);
/** Map a raw native touch point to display coordinates using CONFIG_LCD_ROTATION
 *  + mirror (the same transform applied to the pixels); out params are clamped. */
void        lcdPanelOrientTouch(int rawX, int rawY, int* outX, int* outY);
/** Framebuffer transports (RGB, DSI) only: one rendered strip into the
 *  scanned-out framebuffer, turned on the way if the display is held at an
 *  angle (such a glass has no rotation of its own in the picture's path, so the
 *  copy is where it happens). `area` is in display coordinates. The SPI
 *  transport has no equivalent — its turn is the controller's, and its flush is
 *  a bus transfer lcd_lvgl.cpp drives itself. */
void        lcdPanelBlit(const lv_area_t* area, const void* px);
/** The draw strip a framebuffer transport renders in, in lines of the display. */
#if CONFIG_LCD_BUS_RGB
#define LCD_FB_DRAW_LINES CONFIG_LCD_RGB_DRAW_LINES
#elif CONFIG_LCD_BUS_DSI
#define LCD_FB_DRAW_LINES CONFIG_LCD_DSI_DRAW_LINES
#endif
/** Whether one of the `panel` test patterns currently owns the glass. It is
 *  drawn under LVGL rather than in it — what those patterns test is the path
 *  LVGL's own pixels take — so while it is up every flush is dropped and the UI
 *  carries on unseen. Always false on the SPI transport, which has no such
 *  patterns. */
bool        lcdPanelPatternUp(void);
/** Put the UI back and repaint it whole. The first press does this, wherever
 *  input comes from, so a pattern needs no way out of its own. */
void        lcdPanelPatternClear(void);

/* ---- lcd_touch.cpp: component-owned touch controller (CONFIG_LCD_TOUCH_*) ---- */
/** Most fingers a touch read reports (multipoint mode). */
#define LCD_TOUCH_MAXPTS 5
/** Whether a CONFIG_LCD_TOUCH_CONTROLLER is selected (compile-time). Decides
 *  the touch indev's existence alongside the board HAL's touch_read. */
bool        lcdTouchCtlConfigured(void);
/** Bring up the controller + the component-level touch keys (lcd.multi_touch,
 *  sys.standby gating). lcd task, after the panel and the board input init. */
void        lcdTouchCtlInit(void);
/** touchReadCb's first source: true = this module owns touch (sample written;
 *  count 0 when no finger / standby / controller absent), false = no controller
 *  selected — consult the board HAL's touch_read instead. */
bool        lcdTouchCtlRead(lcd_raw_pt_t* pts, int max, int* count);
/** Whether the controller has a press/release edge still queued. touchReadCb
 *  forces another read while it is true, so a burst of taps that landed during
 *  one render is delivered as a burst of clicks. */
bool        lcdTouchCtlPending(void);

/* ---- lcd_lvgl.cpp: display + input bring-up ---- */
/** lcdPanelInit + lv_init + display/flush/tick + (optional) touch/pointer/button
 *  indevs. Returns false on failure. */
bool        lcdLvglInit(void);
int         lcdScreenW(void);
int         lcdScreenH(void);
/** Read every event-mode indev once (touch / button / keyboard / pointer).
 *  Called from the lcd loop when an input ISR has flagged a pending edge.
 *  Returns true if a read callback wants an immediate follow-up read (mid-click
 *  / keystroke drain), so the caller re-polls before sleeping. */
bool        lcdInputPoll(void);
/** Pause any released indev's LVGL read timer (LVGL resumes it on press for its
 *  own timing and can miss the release-pause, leaving it auto-reading at ~30 Hz).
 *  Called each lcd-loop pass; keeps the task idle when nothing is held. */
void        lcdPauseIdleInputTimers(void);

/* ---- inactivity timeout / standby / backlight (lcd_lvgl.cpp; lcd task only) ----
 * lcdScreenSleep/lcdScreenWake are the standby primitives — declared in lcd.h, as
 * the board (not the lcd component) drives them off the sys.standby key. */
/** Set the inactivity timeout (seconds; <=0 = never) and (re)arm the timer. On
 *  expiry the backlight drops right down and a 10 s grace timer starts; only that one sets
 *  the ephemeral sys.standby key, which the board acts on. Any input in between
 *  undims and restarts the countdown. Driven by the s.lcd.inactivity_timeout
 *  subscription. */
void        lcdInactivitySetTimeout(int seconds);
/** Register user input: re-arms the inactivity timer. Always returns false (waking
 *  from standby is the board's job, via sys.standby); kept bool for callers. */
bool        lcdActivity(void);
/** Deliver the held-key edges each subscriber is owed (lcd_held_keys.cpp).
 *  Called every lcd-loop pass; a cheap no-op unless a key was reported,
 *  claimed or subscribed since the last pass. */
void        lcdKeysService(void);
/** Reconcile the applied mirror-hold to the desired state set by lcdMirrorKeepAwake.
 *  Called every lcd-loop pass so a dropped keepAwake poke (lcdRun is best-effort)
 *  cannot leave the panel held awake with the blank timer suspended. Cheap no-op
 *  when already settled. */
void        lcdMirrorApplyHold(void);
/** True while the screen is in standby (lcdScreenSleep). The lcd loop skips
 *  rendering and sleeps until input while this holds. */
bool        lcdScreenIsOff(void);
/** Set the backlight target (s.lcd.backlight). Applied at once while awake and once
 *  the panel is lit (the boot splash); otherwise remembered for the next fade-in. */
void        lcdBacklightSetTarget(uint8_t level);
/** Nudge the one-shot boot reveal: the boot splash (splash.cpp) holds the screen
 *  until the boot walk is done AND launcher icon loads go quiet — or a hard cap
 *  fires. Called as icons land. */
void        lcdBootSettleKick(void);
/** The boot walk finished (sys.boot_complete): every straddle has had its chance
 *  to install a tile, so the reveal may now happen once the icons go quiet. */
void        lcdBootWalkDone(void);
/** The boot splash is built: paint it and bring the backlight up on it. Called by
 *  lcdSplashShow, which is the only caller that should. */
void        lcdBootSplashLit(void);

/** The boot splash — the firmware's name and release over "Loading...", covering the shell
 *  while it assembles (splash.cpp). Shown before the shell is built; dismissed by
 *  the boot reveal, which is what decides the launcher is worth looking at. */
void        lcdSplashShow(void);
bool        lcdSplashActive(void);
void        lcdSplashDismiss(void);
/** Focus group for non-pointer indevs (encoder/keypad). Launcher icons join
 *  it so a trackball-only board navigates the same UI. */
lv_group_t* lcdInputGroup(void);

/** Set trackball→arrows mode (the manager calls this as the foreground app
 *  changes; see LcdApp::setScrollwheelArrows). Hides the pointer while on. */
void        lcdScrollwheelArrowsApply(bool on);

/** Hide the ball cursor immediately (no dwell fade). The input box calls this the
 *  moment a caret goes live, so switching to trackball-arrow mode takes the
 *  pointer off screen at once instead of on its dwell timer. */
void        lcdPointerHide(void);

/** lcdModalCloseAll() without the deferral — for a teardown that must leave no
 *  dialog standing when it returns (an app closing takes the state its dialogs
 *  were built over with it). Never call it from an input or event callback:
 *  that is what the public, deferred one is for. */
void        lcdModalCloseAllNow(void);

/* ---- lcd_icons.cpp: runtime SVG rasterizer + RAM cache + loader ----
 * The consumer-facing loader/query trio (lcdIconRequest / lcdIconReady /
 * lcdIconDsc) is declared in the public lcd.h; on completion the lcd task also
 * calls lcdLauncherIconLoaded(base, px). */
/** Start the icon loader task. Call after lv_init(). */
void        lcdIconsInit(void);

/* ---- shell/launcher.cpp ---- */
/** An icon just landed in the cache — set the real image on matching tiles. */
void        lcdLauncherIconLoaded(const char* basename, int px);

/* ---- shell/manager.cpp ---- */
/** Hide the current program layer and reveal the launcher. */
void        lcdGoHomeInternal(void);
/** Raise the running-app switcher over whatever is on screen. */
void        lcdShowRecentsInternal(void);

/* ---- shell/statusbar.cpp ---- */
void        lcdStatusbarInit(void);
/** Show/hide the opaque top status bar (e.g. for an immersive program screen).
 *  The shell coordinates this with the foreground app's geometry — programs
 *  should call lcdProgramFullscreen(), not this, to reclaim the bar's space. */
void        lcdStatusbarSetVisible(bool visible);

/** Hold the home bar off the screen while something else owns the bottom of it
 *  — the on-screen keyboard, whose keys stand exactly where the drag strip is.
 *  Releasing it puts the bar back if the shell wanted it there anyway. */
void        lcdShellHomebarSuppress(bool on);

/* ---- lcd_keyboard.cpp ---- */
/** Build the on-screen keyboard and draw it once, while the boot reveal still
 *  holds the backlight down, so the first field tapped gets it instantly
 *  instead of waiting for a screen's worth of glyphs to be rasterized. No-op on
 *  a board with real keys. Call on the lcd task, after the fonts and the shell. */
void        lcdKeyboardPreload(void);

/** The field (or key sink) the on-screen keyboard is typing into, or null when
 *  it is down. What a field asks to find out whether the keys, and not the
 *  field itself, are the ones deciding what an operator's press produces. */
lv_obj_t*   lcdKeyboardTarget(void);

/** How much screen height `o` has to grow into: from the top of the layer it
 *  belongs to down to the top edge of the keys, less the clearance the lift
 *  leaves. Answered with the keys DOWN as well as up — on a board that types
 *  over the panel they are always about to be up — and it is the whole layer on
 *  a board with real keys. What an auto-growing field caps itself to. */
int         lcdKeyboardRoomFor(lv_obj_t* o);

/* ---- safe_screen.cpp ---- */
/** Cover the shell with what this boot is doing, when it is a safe-mode boot
 *  (backup / restore / factory reset) — and do nothing on an ordinary one.
 *  Call on the lcd task, after shellInit. */
void        lcdSafeScreenInit(void);

/* ---- lcd_settings.cpp ---- */
/** Install the built-in Settings (gear) program (an LcdApp hosting the existing
 *  page-stack). Call on the lcd task (from shellInit). */
void        lcdSettingsInit(void);

/* ---- lcd_fonts.cpp: the (face, px) → lv_font_t engine ---- */
#include "lcd_fonts.h"

/* ---- fonts (generated, in src/lcd_ui/) ---- */
/** Spleen 5x8 monospace bitmap font (generated lv_font_spleen_5x8.c). */
extern const lv_font_t lv_font_spleen_5x8;
/** Tom Thumb 4x6 monospace bitmap font (generated lv_font_tomthumb_4x6.c). */
extern const lv_font_t lv_font_tomthumb_4x6;
/** Micro 2x3 thumbnail font (generated lv_font_micro_2x3.c). */
extern const lv_font_t lv_font_micro_2x3;
