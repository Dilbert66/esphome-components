# Custom components for ESPHome

Components to connect an alarm panel to [ESPHome](https://esphome.io), control it from Telegram, and use it from a web page, with or without Home Assistant.

| Component | What it does | ESPHome version | Chips |
|---|---|---|---|
| [`vista_alarm_panel`](#vista-alarm-panel) | Connects to Ademco/Honeywell Vista panels | | ESP32, ESP8266, RP2040 |
| [`dsc_alarm_panel`](#dsc-alarm-panel) | Connects to DSC PowerSeries panels | | ESP32 recommended, ESP8266 and RP2040 also work |
| [`telegram_bot`](#telegram-bot) | Sends messages and receives commands through Telegram | 2026.3.0 or newer | ESP32, or RP2040 with ESPHome 2026.11 or newer |
| [`web_keypad`](#web-keypad) | Web page with a virtual keypad and all your sensors | 2026.8.0 or newer | ESP32 recommended, ESP8266 and RP2040 with fewer open pages |
| `mg_lib` | Network library that `telegram_bot` and `web_keypad` need | | |

**Contents:** [Installation](#installation) · [Upgrading](#upgrading-from-an-earlier-version) · [GPIO sensors](#gpio-sensors-on-the-esp32) · [Vista](#vista-alarm-panel) · [DSC](#dsc-alarm-panel) · [Telegram bot](#telegram-bot) · [Web keypad](#web-keypad) · [License](#license)

## Installation

Start with a working ESPHome configuration, then add the components you want. ESPHome downloads them when you compile:

```yaml
external_components:
  - source: github://Dilbert66/esphome-components@main
    components: [vista_alarm_panel, telegram_bot, web_keypad, mg_lib]  # only the ones you use
    refresh: 10min  # how often to check for a new version
```

To use your own copy instead, put the component folders in a directory such as `my_components` in your ESPHome directory, and set `source: my_components`.

**Always load `mg_lib` together with `telegram_bot` or `web_keypad`, from the same version.** If you copy files by hand, replace all of these folders at the same time.

If a new version doesn't seem to be used, set `refresh: 0s` and run **Clean Build Files** once.

Complete sample configurations: [VistaAlarm.yaml](https://github.com/Dilbert66/esphome-components/blob/main/VistaAlarm.yaml) and [DscAlarm.yaml](https://github.com/Dilbert66/esphome-components/blob/main/DscAlarm.yaml).

### Versions

The DSC and Vista components show their version in the log when you connect to the device:

```
[C][dscalarm]: DSC alarm panel, version 2027.1.0
```

Please include that line when you report a problem. The number is the year, the month and a counter. It isn't related to the ESPHome version. A number that ends in `-dev` is work that has not been released yet.

With `@main` you always get the newest code. To stay on one version, use its number instead, for example `@2027.1.0`. The [list of tags](https://github.com/Dilbert66/esphome-components/tags) shows which versions there are.

## Upgrading from an earlier version

These changes can affect a configuration that already works. See [CHANGES.md](CHANGES.md) for what is new.

**Telegram bot**
- Remove `skip_first: true`, and remove `!x.is_first_cmd` from your `/reboot` command. Both make the bot ignore the first command after a boot, and they are no longer needed to prevent a reboot loop.
- `keep_connection` is now on by default. Set it to `false` if you are short of memory.
- `stack_size` does nothing and gives a warning. Remove it.
- `resize_keyboard`, `one_time_keyboard` and `show_alert` now work, so your keyboards and button replies may look different.

**Web keypad**
- The default page is now `version: 3`. Set `version: 2` to keep the older page, which also takes less space on the device.
- The version 3 page now groups and sorts the alarm sensors by itself. Groups and weights that you set are kept. Set `auto_sort: false` for the page as it was. See [Sorting groups](#sorting-groups).
- Commands sent by URL must use POST. A GET request gets error 405. Reading a state with GET still works.
- Requests that come from another website are refused with error 403. If you use a proxy, see [`allowed_origins`](#web-keypad-options).
- With `encryption: true`, only the page itself can send commands. Scripts and Home Assistant REST calls to the URLs no longer work.
- The username is now checked too, not only the password.
- The password needs at least 8 characters. Shorter ones stop the build, and passwords that are easy to guess give a warning.
- With `encryption: true`, everyone has to log in once more, and logging in takes a few seconds. If you use `js_local`, download the new page too. See [Login and encryption](#login-and-encryption).

**Vista**
- Disarming without a code is refused. Send the code, or set [`require_disarm_code: false`](#vista-alarm-panel).
- The access code must have 4 digits, and needs quotes if it starts with 0: `"0123"`.
- `rxpin`, `txpin` and `monitorpin` are required, and addresses and partition numbers outside the valid range stop the build.
- In the `lrr` messages, new events with codes of 500 and above no longer end in "is Restored". Check automations that look for that text.

**DSC**
- Trouble menu texts now start with the item number, such as "2 AC Failure". Check automations that compare the whole text.
- `debounce`, `autopopulate`, `clean_build`, `stack_size` and `use_esp_idf_timer` do nothing and give a warning. Remove them.
- The ESP32 now always uses the timer that `use_esp_idf_timer: true` selected. The other one could read the panel data too early with the Arduino framework, which gave wrong states and garbled messages.

## GPIO sensors on the ESP32

If you connect your own sensors to the same ESP32 as the panel, add `use_interrupt: false` to each `gpio` binary sensor:

```yaml
binary_sensor:
  - platform: gpio
    name: "Window"
    pin: GPIO05
    use_interrupt: false
```

Both panel components keep reading the panel while the ESP32 writes to its flash, for example when it saves a setting. A `gpio` sensor that uses an interrupt prevents this. Everything still works, but a panel message can then be missed or garbled during a write. With `use_interrupt: false`, ESPHome checks the pin regularly instead, which is fast enough for doors, windows and motion sensors.

The ESP8266 and RP2040 don't need this.

## Vista alarm panel

For the Vista 20SE and 25IT, use [esphome-vista20SE](https://github.com/Dilbert66/esphome-vista20SE) instead. The `vista20se` component in this repository is the old version.

The full documentation, with wiring and panel programming, is in the main project: **https://github.com/Dilbert66/esphome-vistaECP**

Recently added or changed:

| Option | Default | Description |
|---|---|---|
| `require_disarm_code` | `true` | Refuse a disarm without a code. This applies to Home Assistant, automations and MQTT. With `false`, the stored `accesscode` is used when no code is given. |
| `accesscode` | none | 4 digits, in quotes. Used for arming when `quickarm` is off. |
| `auiaddr` | `0` (off) | `0`, `1`, `2`, `5` or `6` |

- Arming without a code still works. A code that isn't 4 digits is refused.
- Keys sent directly, for example with `alarm_keypress_partition`, go to the panel as they are. `require_disarm_code` doesn't apply to them.
- The config check warns about partitions without a keypad address, because these don't work.
- If keys or panel messages are dropped, you now see a warning in the log.
- Of the custom text options, only `hitstar_text` has an effect at the moment.

## DSC alarm panel

For the older DSC Classic panels (PC1500, PC1550, PC2550 and PC3000), use [esphome-dscClassic](https://github.com/Dilbert66/esphome-dscClassic) instead.

The full documentation, with wiring and all sensors, is in the main project: **https://github.com/Dilbert66/esphome-dsckeybus**

There are two new text sensors, contributed by **canallaman**, who also contributed the trouble menu improvements:

```yaml
text_sensor:
  - platform: dsc_alarm_panel
    id: kp_1
    name: "Last key partition 1"
  - platform: dsc_alarm_panel
    id: kb
    name: "Wireless keys with low battery"
```

- **`kp_1`** shows the arm, disarm and alarm keys pressed on keypads and wireless keys, and is cleared shortly after. It also shows an attempt to arm that the panel refuses, which nothing else reports. The values are `stay`, `away`, `night`, `global_stay`, `global_away`, `wireless_disarm`, `global_disarm`, `fire`, `aux` and `panic`. It covers partition 1 only, and `global_disarm` can also mean the help key for voice prompts.
- **`kb`** lists the numbers of the wireless keys with a low battery, such as `2,5`.

| Option | Default | Allowed values |
|---|---|---|
| `maxzones` | `32` | 1 to 64 |
| `defaultpartition` | `1` | 1 to 8 on the ESP32, 1 to 4 on other chips |
| `dscdebuglevel` | `0` | 0 to 4 |

> **Note:** keys sent while the panel is offline are refused and logged, not sent later. This includes panic and fire.

## Telegram bot

This component is a Telegram bot that runs on the device itself. You can send commands to your ESPHome device and receive its status messages from anywhere, over a secure connection, without a home automation system or any other server. I use it as part of a standalone alarm system: one ESP32 is enough to control a legacy panel remotely.

The bot keeps a connection to Telegram open and waits for messages, so commands arrive right away and nothing has to be opened on your router. This doesn't block your other components, except for the encrypted handshake when a connection is opened (about 0.7 seconds on an ESP32-C6).

The ESP8266 isn't supported, because it has too little memory for secure connections.

![telegram](https://github.com/Dilbert66/esphome-components/assets/7193213/e890cceb-b76f-42df-83b9-b78a5f160bb7)

### 1. Create the bot

1. Start a conversation with [@BotFather](https://telegram.me/botfather) and send `/newbot`.
2. Copy the bot token. This is your `bot_id`. Keep it secret: anyone who has it controls the bot.
3. Open a conversation with your new bot and press **Start**. A bot can't write to you before that.

### 2. Find your chat id

1. Start a conversation with [@myidbot](https://telegram.me/myidbot) and send `/getid`.
2. Copy the number it shows. This is your `chat_id`, and also your user id for `allowed_user_ids`.

To use a **group**, create one and add your bot and the people who may use it. Then add @getidsbot to the group and copy the `id` shown under "This Chat". Group ids start with a minus sign.

You can also find both ids without another bot: when a message is refused, the ESPHome log shows the chat id or user id it came from.

### 3. Add it to your configuration

This is all you need for a bot that receives commands and sends messages:

```yaml
external_components:
  - source: github://Dilbert66/esphome-components@main
    components: [telegram_bot, mg_lib]
    refresh: 10min

telegram_bot:
  id: webnotify
  bot_id: !secret telegram_bot_token
  chat_id: "123455222"   # default chat to send to, may also send commands
  bot_enable: true       # receive commands
  on_message:
    - command: "/hello"
      then:
        - telegram.publish:
            to: !lambda return x.chat_id;
            message: !lambda return "Hello " + x.sender;
```

### Telegram options

| Option | Default | Description |
|---|---|---|
| `bot_id` | required | Bot token from BotFather. Text or lambda. |
| `chat_id` | required | Default chat or group to send to, in quotes. It may also send commands. Text or lambda. |
| `bot_enable` | `false` | Receive commands. With `false` you can only send messages. |
| `send_enable` | `true` | Send messages. With `false` only messages with `force: true` go out. |
| `allowed_chat_ids` | | More chats or groups that may send commands, in quotes. `"*"` allows every chat. |
| `allowed_user_ids` | | Only these users may send commands, in any chat, including private ones. Numeric user ids, so include your own. |
| `on_message` | | What to do with received messages, see [below](#receiving-commands). |
| `keep_connection` | `true` | Keep a second connection open for sending. Messages go out faster and without blocking the main loop, but it uses more memory. |
| `tls_dynamic_buffer` | `true` | ESP32 only: use the secure connection buffers only while data is sent or received. Saves about 21 KB of memory per open connection. |
| `verify_ssl` | `true` | Check that the server really is Telegram. `false` saves about 22 KB of flash on the ESP32, but anyone controlling the network can then read your bot token and send fake commands. |
| `bot_name` | automatic | Username of the bot. It is read from Telegram, so you normally don't need it. |
| `skip_first` | `false` | Ignore the first command after a boot. No longer needed. |

**Who can send commands.** Everyone in an allowed chat can, unless you set `allowed_user_ids`. For an alarm system, set it if you use a group. With `allowed_chat_ids: "*"` and no `allowed_user_ids`, anyone who finds your bot can control it.

**Memory.** With `keep_connection: true` the bot has two secure connections open, otherwise one. If you run out of memory, set `keep_connection: false` first. To see how much is free on your device, add the [debug sensor](https://esphome.io/components/debug/) with `free` and `block`.
<!-- Alain: put your own "Heap Free" readings here, for example with and without keep_connection. The old figures (46K, plus 27K for keep_connection) were from before tls_dynamic_buffer. -->

**`tls_dynamic_buffer` applies to the whole device**, so also to other secure connections such as `http_request`. A value for `CONFIG_MBEDTLS_DYNAMIC_BUFFER` in your own `sdkconfig_options` takes priority. It stays off when it can't be combined with other settings, for example with OpenThread.

### Receiving commands

Each entry under `on_message` reacts to one kind of message:

| Trigger | Reacts to |
|---|---|
| `command: "/arm,/a"` | Messages that start with `/`. Text after the first space goes into `x.args`. |
| `text: "hello"` | Other messages with exactly this text |
| `callback: "arm_stay"` | A press on an inline button with this `callback_data` |

Separate alternatives with commas, and use `"*"` to accept everything of that kind. Capitals matter. Use one trigger per entry.

The message is available in lambdas as `x`:

| Field | Content |
|---|---|
| `x.cmd` | The command, such as `/keys` |
| `x.args` | The text after the command |
| `x.text` | The message text, or the `callback_data` of a button. If a command has arguments, only the arguments. |
| `x.chat_id` | Chat or group it came from. Use it to reply. |
| `x.sender` | Telegram username of the sender (`null` if they don't have one) |
| `x.sender_id` | Numeric user id of the sender |
| `x.date` | Time of the message, in seconds since 1970 (Unix time). For a button, the time of the message it belongs to. |
| `x.message_id` | Id of the message, for edits and deletes |
| `x.is_callback` | `true` for a button press |
| `x.callback_id` | Id of the button press, for `telegram.answer_callback` |
| `x.is_first_cmd` | `true` for the first message after a boot |

A command runs only after Telegram has confirmed that it won't send it again. A `/reboot` command therefore can't cause a reboot loop.

### Sending messages

```yaml
binary_sensor:
  - platform: gpio
    id: front_door
    name: "Front door"
    pin: GPIO27
    on_state:
      then:
        - telegram.publish:
            message: !lambda |-
              return std::string("The front door is ") + (x ? "open" : "closed");
```

All actions. Those in **bold** are required:

| Action | Options |
|---|---|
| `telegram.publish` | **`message`**, `to` (default: your `chat_id`), `title`, `parse_mode`, `keyboard`, `inline_keyboard`, `reply_markup`, `resize_keyboard`, `one_time_keyboard`, `disable_notification`, `disable_web_page_preview`, `force`, `tag` |
| `telegram.answer_callback` | **`callback_query_id`**, **`message`**, `show_alert` (show a dialog instead of a short notice), `url`, `cache_time` |
| `telegram.edit_message` | **`chat_id`**, **`message`**, **`message_id` or `tag`**, `title`, `parse_mode`, `inline_keyboard`, `disable_web_page_preview` |
| `telegram.edit_reply_markup` | **`message_id` or `tag`**, `chat_id` (default: your `chat_id`), `inline_keyboard` |
| `telegram.delete_message` | **`chat_id`**, **`message_id` or `tag`** |

Every value can be text or a `!lambda`.

In a lambda you can also send with `publish()`:

```cpp
id(webnotify).publish("Sent to the default chat");
id(webnotify).publish(x.chat_id, "Sent to this chat");
id(webnotify).publish(x.chat_id, "Sent even when sending is turned off", true);
```

**Formatting.** `publish()` in a lambda uses HTML formatting, so `<b>text</b>` is bold. The `telegram.publish` action sends plain text unless you set `parse_mode: "html"`. If Telegram can't read the formatting, the message is sent once more as plain text, with any tags visible.

**When something goes wrong.** Up to 20 messages wait in a queue. If it is full, the oldest one is dropped, with a warning in the log. If Telegram says you send too much, the bot waits as long as it asks and then continues. Commands still run meanwhile.

### Keyboards and buttons

There are two kinds:

- **`keyboard`** replaces the phone's keyboard with your own keys. A key sends its text as a normal message, so it can run a `command`. Use `keyboard: "none"` to remove it.
- **`inline_keyboard`** puts buttons under the message. A button doesn't send a message, so it needs its own `callback` entry. Answer each press with `telegram.answer_callback`, otherwise the button keeps showing that it is busy.

```yaml
telegram_bot:
  # ...
  on_message:
    - command: "/keyboard"
      then:
        - telegram.publish:
            to: !lambda return x.chat_id;
            message: "Choose a command"
            keyboard: "[[{'text':'/help'},{'text':'/armstay'}],[{'text':'/status'},{'text':'/notify on'}]]"
            resize_keyboard: true

    - command: "/removekeyboard"
      then:
        - telegram.publish:
            to: !lambda return x.chat_id;
            message: "Keyboard removed"
            keyboard: "none"

    - command: "/buttons"
      then:
        - telegram.publish:
            to: !lambda return x.chat_id;
            message: "Choose an action"
            inline_keyboard: "[[{'text':'Arm stay','callback_data':'arm_stay'},{'text':'Bypass all','callback_data':'bypass'}]]"

    - callback: "arm_stay"
      then:
        - telegram.answer_callback:
            callback_query_id: !lambda return x.callback_id;
            message: "Arming"
            show_alert: true
        # add your own action here
```

### Changing or deleting a message

Give a message a `tag`, then use that tag to edit or delete it later. It refers to the last message sent with that tag. Tags are lost on a reboot.

```yaml
script:
  - id: visitor_arrived
    then:
      - telegram.publish:
          tag: door
          message: "Someone is at the door"
          inline_keyboard: "[[{'text':'Open','callback_data':'open'}]]"

  - id: visitor_left
    then:
      - telegram.edit_message:
          tag: door
          chat_id: "123455222"
          message: "The visitor has left"  # without inline_keyboard the buttons are removed
```

To delete the message that contained a command, use its id:

```yaml
    - command: "/deletemessage"
      then:
        - telegram.delete_message:
            chat_id: !lambda return x.chat_id;
            message_id: !lambda return x.message_id;
```

### Complete example for an alarm panel

This example is for a Vista 20 panel and uses the names from [VistaAlarm.yaml](https://github.com/Dilbert66/esphome-components/blob/main/VistaAlarm.yaml): `$panelId`, `${accesscode}`, `ss_1` and `restart_switch`. DSC panels use other key sequences, and `ps_1` instead of `ss_1`.

```yaml
telegram_bot:
  id: webnotify
  bot_id: !secret telegram_bot_token
  chat_id: "123455222"
  bot_enable: true
  allowed_chat_ids:
    - "-2255221"          # a group
  allowed_user_ids:       # only these people can send commands
    - "123455222"
    - "12345522"
  on_message:
    - command: "/help,/h"
      then:
        - telegram.publish:
            to: !lambda return x.chat_id;
            message: "Commands:\n/status - system status\n/armstay - arm stay\n/disarm - disarm\n/bypass - bypass open zones\n/keys <keys> - send keys to the panel\n/notify <on|off> - turn messages on or off\n/reboot - restart the device"

    - command: "/status,/s"
      then:
        - lambda: |-
            std::string notify = id(webnotify).get_send_status() ? "on" : "off";
            id(webnotify).publish(x.chat_id, "System state is " + id(ss_1).state + "\nNotify is " + notify, true);

    - command: "/armstay,/a"
      then:
        - lambda: |-
            id($panelId).alarm_keypress_partition("${accesscode}3", 1);

    - command: "/disarm,/d"
      then:
        - lambda: |-
            id($panelId).alarm_keypress_partition("${accesscode}1", 1);

    - command: "/bypass,/b"
      then:
        - lambda: |-
            id($panelId).alarm_keypress_partition("${accesscode}6#", 1);

    - command: "/keys,/k"
      then:
        - lambda: |-
            id($panelId).alarm_keypress_partition(x.args, 1);

    - command: "/notify,/n"
      then:
        - lambda: |-
            bool on = x.args == "on";
            id(webnotify).set_send_enable(on);
            id(webnotify).publish(x.chat_id, on ? "Notify is on" : "Notify is off", true);

    - command: "/reboot,/r"
      then:
        - switch.turn_on: restart_switch
```

### Switches for the bot and for messages

Use these to turn the bot or its messages on and off from Home Assistant or the web keypad:

```yaml
switch:
  - platform: template
    name: "Enable bot"
    restore_mode: RESTORE_DEFAULT_ON
    lambda: return id(webnotify).get_bot_status();
    turn_on_action:
      - lambda: id(webnotify).set_bot_enable(true);
    turn_off_action:
      - lambda: id(webnotify).set_bot_enable(false);

  - platform: template
    name: "Enable notify"
    restore_mode: RESTORE_DEFAULT_ON
    lambda: return id(webnotify).get_send_status();
    turn_on_action:
      - lambda: id(webnotify).set_send_enable(true);
    turn_off_action:
      - lambda: id(webnotify).set_send_enable(false);
```

### Setting the chat id from a web page or Home Assistant

This text field stores the chat id in flash, so you can change it without compiling:

```yaml
text:
  - platform: template
    id: chatidtext
    name: "Telegram chat id"
    mode: text
    initial_value: "123455222"
    restore_value: true
    optimistic: true
    set_action:
      - lambda: id(webnotify).set_chat_id(std::string(x));

telegram_bot:
  id: webnotify
  bot_id: !secret telegram_bot_token
  chat_id: !lambda return id(chatidtext).state;
```

A new chat id may send commands right away. The previous one can also still do so until the next reboot.

## Web keypad

This is a web server with a virtual keypad for each partition of your alarm system, next to all your sensors. You can use it without Home Assistant: remove `api:` and `mqtt:` if you don't need them.

**This keypad is made for your local network.** Don't forward a port to it or open it to the internet in any other way. To use it away from home, connect your phone to your home network with a VPN, such as WireGuard or Tailscale.

- The page is downloaded when you compile and stored on the device, so it works without internet access. Only icons that you choose yourself, for example with `icon: mdi:wifi`, are loaded by the browser from `api.iconify.design`. Without internet access they stay blank.
- You can change all keys, buttons, labels and colors with a layout file.
- It can encrypt the traffic between the browser and the device (AES-256 with HMAC-SHA256) without the memory that HTTPS would need.

It uses the [mongoose](https://mongoose.ws) library instead of ESPAsyncWebServer, because that one often ran out of memory and crashed under heavy traffic.

```yaml
external_components:
  - source: github://Dilbert66/esphome-components@main
    components: [vista_alarm_panel, web_keypad, mg_lib]  # or dsc_alarm_panel
    refresh: 10min

web_keypad:
  port: 80
  partitions: 1       # number of keypads to show
  version: 3
  auth:
    username: !secret web_username
    password: !secret web_password
    encryption: true
  config_url: https://dilbert66.github.io/config_files/config_vista.yml
  js_url: https://dilbert66.github.io/js_files/www_v3.js
```

Your alarm panel configuration goes next to this. The sample files show both together:

| | Vista | DSC |
|---|---|---|
| Sample configuration | [VistaAlarm.yaml](https://github.com/Dilbert66/esphome-components/blob/main/VistaAlarm.yaml) | [DscAlarm.yaml](https://github.com/Dilbert66/esphome-components/blob/main/DscAlarm.yaml) |
| `config_url` | https://dilbert66.github.io/config_files/config_vista.yml | https://dilbert66.github.io/config_files/config_dsc.yml |
| `js_url` | https://dilbert66.github.io/js_files/www_v3.js | https://dilbert66.github.io/js_files/www_v3.js |

The page also works with my separate projects for older panels. Their sample configurations have it as an option:

| | Vista 20SE | DSC Classic |
|---|---|---|
| Sample configuration | [Vista20SE.yaml](https://github.com/Dilbert66/esphome-vista20SE/blob/main/Vista20SE.yaml) | [DscClassicAlarm.yaml](https://github.com/Dilbert66/esphome-dscClassic/blob/main/DscClassicAlarm.yaml) |
| `config_url` | https://dilbert66.github.io/config_files/config_vista20se.yml | https://dilbert66.github.io/config_files/config_dsc_classic.yml |
| `js_url` | https://dilbert66.github.io/js_files/www_v3.js | https://dilbert66.github.io/js_files/www_v3.js |

For DSC PowerSeries there is also a page with its own keypad style. Use these two files together:
- `config_url`: https://dilbert66.github.io/config_files/config_v3_dsc_new.yml
- `js_url`: https://dilbert66.github.io/js_files/www_v3_dsc.js

DSC:

![image](https://github.com/user-attachments/assets/da23c0f6-5d6c-4ce1-aa0c-bcf3e46c1324)

Vista:

![image](https://github.com/user-attachments/assets/2d5066a2-c0e8-4475-8181-ebfc83d4823a)

### Web keypad options

| Option | Default | Description |
|---|---|---|
| `port` | `80` | Port of the web page |
| `version` | `3` | Page style, `3` or the older `2`. Sorting groups need `3`. |
| `partitions` | `1` | Number of keypads to show |
| `show_keypad` | `true` | Show the keypad |
| `auth` | none | `username`, `password` and `encryption`, see [below](#login-and-encryption) |
| `config_url`, `config_local` | none | Keypad layout, from a URL or a file in your ESPHome directory |
| `js_url`, `js_local` | page for `version` | The page itself, from a URL or a file |
| `local` | `true` | Store the page on the device. With `false` the browser loads it from `js_url`, which needs internet access. |
| `css_url`, `css_include` | none | Extra style sheet, from a URL or a file |
| `auto_sort` | `true` | Group and sort the alarm sensors, see [below](#sorting-groups). Always off with `version: 2`. |
| `sorting_groups` | none | Groups for your sensors, see [below](#sorting-groups) |
| `log` | `false` | Show the ESPHome log on the page |
| `ota` | `false` | Allow firmware uploads on the page. Needs an `ota:` section. With `auth`, the browser asks for the login. The file isn't encrypted and contains your passwords, see [Login and encryption](#login-and-encryption). |
| `include_internal` | `false` | Also show internal entities |
| `allowed_origins` | none | Other web addresses that may send requests to the device, such as `https://alarm.example.com` for a proxy. No slash at the end. `"*"` turns this check off. |
| `idle_timeout` | `0s` on the ESP32, `5s` on other chips | Close unused connections after this time, at most `60s`. `0s` means never. |
| `enable_private_network_access` | `true` | Let a page from a public website access the device, if the browser asks for this |
| `service_lambda` | none | Your own code for key presses, for use without the Vista or DSC component. It receives `keys` and `partition`. |

`certificate`, `certificate_key` and `stack_size` are accepted but do nothing.

The number of pages open at the same time is limited to 3 on the ESP8266 and 4 on the RP2040. One more page shows "Too many open pages", and opens by itself once another one is closed. The ESP32 has no fixed limit.

### Login and encryption

Without `auth`, anyone on your network can use the keypad. Use `encryption: true` unless you need to send commands by URL. Without `auth` or encryption, you get a warning while compiling. There are two kinds of login:

| | `encryption: true` | `encryption: false` (default) |
|---|---|---|
| Login | On the page | Login window of the browser (digest authentication) |
| Data | Sensor states, commands and keys are encrypted | Readable by others on the network |
| Commands by URL | Not possible | Possible, see below |

The password itself is never sent, with either kind. But someone on your network can collect enough to try passwords on their own computer until one fits, without the device noticing. Only a good password prevents that:

- **Use a generated password** of about 20 letters and digits, for example from a password manager. The browser remembers the login, so you rarely have to type it.
- If you prefer one you can remember, use at least 4 random words.
- Don't use the password anywhere else.

With `encryption: true`, the version 3 page has a **Stay logged in** checkbox. Uncheck it on a shared phone or computer: the browser then forgets the login when you close the tab. A browser that restores your tabs can bring the login back, so press **Logout** to be sure.

With `encryption: true`, the version 3 page also makes each guess slow (PBKDF2 with 600000 rounds). That is why logging in takes a few seconds, once per browser. Version 2 and older copies of the page can't do this. They still work, and you get a warning while compiling.

The version 3 page also numbers its commands, and the device refuses any command without a number or with one it already received. So nobody can record a command and send it again. **Version 2 doesn't have this protection:** someone on your network can't read a recorded command, but can repeat it, for example to disarm the alarm. Use version 3 if you use encryption.

The login needs a random value that is different for each device. It is stored in `.esphome/web_keypad/` (`/data/web_keypad/` in the Home Assistant app). If that is deleted, or you compile on another computer, everyone has to log in once more.

**Avoid firmware uploads from the page (`ota: true`).** The firmware file is sent unencrypted, also with `encryption: true`. It contains your Wi-Fi password, the login and the encryption keys, so anyone who records one upload has them all, however good the password is. The upload also uses the login window of the browser, which doesn't have the slow guessing.

Leave `ota` off if you can. You get a warning while compiling if it's on. USB is the safest way to install firmware, above all after changing a password. If you think someone may have recorded an upload, change your passwords and install the new firmware by USB.

None of this protects against someone who can change the traffic on your network. To reach the page from outside your home, use a VPN.

### Sending commands by URL

Without encryption, scripts can send commands too. Use POST, for example to send keys to partition 1:

```bash
curl --digest -u username:password -d "" "http://192.168.1.50/alarm_panel/alarm_panel/set?keys=12343&partition=1"
```

### Sorting groups

The version 3 page groups and sorts your alarm sensors by itself. It uses their id codes to make these groups, in this order: **Zones** by zone number, **Partition 1**, **Partition 2** and so on, **Panel** (such as system status, trouble, AC and battery) and **Relays**. Other entities, such as a template button, stay where they are.

To rename or move one of these groups, add it to `sorting_groups` with the id `zones`, `partition1`, `panel` or `relays`. Automatic groups that you don't add come right after the one before them in the list above.

To turn this off, set `auto_sort: false`. The version 2 page has no groups.

You can also set the groups yourself, with or without `auto_sort`. Options that you set on a sensor are always kept:

```yaml
web_keypad:
  # ...
  version: 3
  sorting_groups:
    - id: zones
      name: "Zones"
      sorting_weight: -4
    - id: partition1
      name: "Partition 1"
      sorting_weight: -3

binary_sensor:
  - platform: vista_alarm_panel  # or dsc_alarm_panel
    id: z1
    name: "Front door"
    web_keypad:
      sorting_group_id: zones
      sorting_weight: 1
```

Lower weights come first. This works for the sensors of the Vista and DSC components, including the Vista 20SE and DSC Classic.

## License

This project is licensed under the `Lesser General Public License` version `2.1`, or (at your option) any later version, as per its use of other libraries and code. Please see [`COPYING.LESSER`](COPYING.LESSER) for more information.

If you like this project and wish to supplement my coffee intake, please click the button below to donate! Thank you!

[!["Buy Me A Coffee"](https://www.buymeacoffee.com/assets/img/custom_images/orange_img.png)](https://www.buymeacoffee.com/Dilbert66)

