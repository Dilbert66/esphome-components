# Changes

Newest first. For everything that can affect a configuration that already works, see [Upgrading from an earlier version](README.md#upgrading-from-an-earlier-version) in the README.

## 2027.1.0 (not released yet)

- Releases now have a version number. `dsc_alarm_panel` and `vista_alarm_panel` show it in the log when you connect to the device. You can also stay on one version, see [Versions](README.md#versions). You don't have to change anything.
- `vista_alarm_panel` now also compiles if your configuration has no `time:` section. Before, that stopped with an error like `real_time_clock.h: No such file or directory`. You still need that section to set the time of the panel.
- `vista_alarm_panel` no longer contains the code for the old Arduino MQTT sketches (`ARDUINO_MQTT`). Those sketches are retired. Nothing changes for ESPHome, also not if you use MQTT there.

## 2026-12-30: Telegram bot on the ESP32

- Connecting to Telegram now holds up the rest of the device for shorter times. Setting up the encrypted connection takes several steps, and the device now does its other work between them. One long step can still give a `took a long time` warning in the log. You don't have to change anything.

## 2026-12-30: Smaller fixes

- `dsc_alarm_panel` and `vista_alarm_panel` now also compile if your configuration has no text sensors or no binary sensors. Before, that stopped with an error like `'text_sensor' does not name a type`.
- `web_keypad` uses less memory for sorting the sensors: about 590 bytes less on an ESP8266 with 43 sensors. The page looks the same.

## 2026-12-30: DSC PowerSeries status

- Fixed a partition that could keep showing an old status, for example armed after it was disarmed, until its status changed again. This could happen on every board if the device was too busy for a few seconds to process the panel's messages. The log then showed `Keybus buffer overflow`.
- That line no longer appears when no message was lost.

## 2026-12-30: DSC and Vista on the ESP8266

- Fixed a possible crash while the flash is being written, for example when settings are saved or during an update. The code that reads the Keybus of a DSC panel, and the code that sends to a Vista panel, used two functions that are in flash. The ESP32 and RP2040 are not affected.

## 2026-12-30: Web keypad

- The version 3 page now groups and sorts the alarm sensors by itself, without options on each sensor. Groups and weights that you set are kept. Set `auto_sort: false` for the page as it was. See [Sorting groups](README.md#sorting-groups).
- The page now also works with the [DSC Classic](https://github.com/Dilbert66/esphome-dscClassic) and [Vista 20SE](https://github.com/Dilbert66/esphome-vista20SE) projects. Each has its own keypad layout, see [Web keypad](README.md#web-keypad). This was tested with simulated panel data, not with a real panel.

## 2026-12-30: DSC Classic panels

- There is a new project for DSC Classic panels: [esphome-dscClassic](https://github.com/Dilbert66/esphome-dscClassic), for the PC1500, PC1550, PC2550 and PC3000. It is experimental, because it hasn't been tested with a real panel yet.
- For a few hours, its component `dsc_classic_alarm_panel` was in this repository. If you load it from here, change the `source:` to `github://Dilbert66/esphome-dscClassic@main`.
- `dsc_alarm_panel`, for PowerSeries panels, has not changed.

## 2026-12-29: Web keypad

- With `encryption: true` and the version 3 page, the device now refuses commands that aren't numbered, so that a recorded command can't be sent again. All version 3 pages since February 2025 number their commands, so you don't have to change anything.
- The version 2 page doesn't number its commands. It still works, but someone on your network can record a command and send it again. You get a warning while compiling. We recommend version 3 if you use encryption.
- Commands that arrive in a different order than they were sent are no longer refused.
- The login form of the version 3 page has a **Stay logged in** checkbox. Uncheck it on a shared phone or computer, and the browser forgets the login when you close the tab. Compile and upload to get the new page, or download it first if you use `js_local`.
- The version 3 page now contains its own icons and those of the standard keypad layouts, so they also show without internet access. Before, the browser loaded all icons from `api.iconify.design`. It still does that for other icons that you choose yourself.
- Compiling gives a warning with `ota: true`. Firmware uploaded on the page isn't encrypted and contains your passwords. See [Login and encryption](README.md#login-and-encryption).

## 2026-12-28: Web keypad

### Before you compile

- The login password now needs at least 8 characters. A shorter one stops the build, and one that's easy to guess gives a warning. A generated password is best.
- The default page is now version 3. Set `version: 2` to keep the older, smaller one.
- If you use `js_local`, download the new page first: [`www_v3.js`](https://dilbert66.github.io/js_files/www_v3.js) for Vista or [`www_v3_dsc.js`](https://dilbert66.github.io/js_files/www_v3_dsc.js) for DSC. The old one still works, but with the weaker login.

### After you upload

- If you use `encryption: true`, log in once more. It takes a few seconds.
- Press **Config > Reset** once in each browser, so that layout changes on your device show up. If you edited the layout in the browser, copy it first, because Reset removes it.

### What's new

- Guessing the login password is now much harder with `encryption: true` and the version 3 page. See [Login and encryption](README.md#login-and-encryption).
- Compiling gives a warning if there's no login or no encryption. We recommend `encryption: true`.
- The version 3 page is about half the size.
- The DSC page can show a chime light if you set `sensor_chime` in the keypad layout.

### Fixed in the version 3 page

- The keypad stayed blank in new browsers when encryption was off.
- Keys could arrive out of order when typed quickly.
- Changes to the keypad layout on the device didn't show up in the browser.
- The date, time, text and light colour controls didn't work properly.
- With `button_left: true`, button H used the `button_disabled_E` setting.
