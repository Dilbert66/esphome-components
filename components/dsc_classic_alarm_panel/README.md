# DSC Classic series component for ESPHome

For the PC1500, PC1550, PC2550 and PC3000. The PC2500 may work, but there are no reports about it. The PC500, PC510,
PC550 and PC560 have no PC16-OUT and are not supported. For PowerSeries panels use `dsc_alarm_panel`. A device can only
use one of the two.

**Experimental:** the decoding is based on [dscKeybusInterface](https://github.com/taligentx/dscKeybusInterface), with the PC3000
format from [the fork by sfossen](https://github.com/sfossen/dscKeybusInterface/tree/DSC_PC3000). It was tested with
simulated panel data, not with a real panel.

New to this? Follow [Getting started](#getting-started). [`DscClassicAlarm.yaml`](DscClassicAlarm.yaml) is the complete
example that it uses.

## Getting started

You need an ESP32 or ESP8266 board, the parts under [Wiring](#wiring), and ESPHome: either the ESPHome app in Home
Assistant or the `esphome` command on a computer.

### 1. Set up the panel and the wiring

Do [Panel settings](#panel-settings) and [Wiring](#wiring) first. Leave out the transistor for `dscwritepin` for now.
Without it the device can only read, so it can't do anything to your alarm while you check that it works.

### 2. Create the configuration

Create a new device in ESPHome and replace its whole yaml with the contents of
[`DscClassicAlarm.yaml`](DscClassicAlarm.yaml). With the `esphome` command, save the file in a new folder instead.
ESPHome downloads the component from GitHub by itself.

### 3. Add your passwords

The `!secret` lines in the yaml take their values from a file named `secrets.yaml`. In Home Assistant, open it with
**Secrets** in ESPHome. Otherwise create it next to the yaml. It needs these lines, with your own values:

```yaml
wifi_ssid: "your wifi name"
wifi_password: "your wifi password"   # at least 8 characters
access_code: "1234"                   # the alarm code that is used to arm. Keep the quotes.
ota_password: "choose a password"     # for later updates over wifi
encryption_key: "paste a key here"    # for the connection with Home Assistant
```

Make your own encryption key with `openssl rand -base64 32`, or copy the one that ESPHome made for the new device before
you replace its yaml.

### 4. Change the yaml to suit your system

- **Pins:** set `dscclockpin`, `dscreadpin` and `dscpc16pin` to the GPIO numbers that you used.
- **Reading only:** put a `#` in front of `dscwritepin` for the first test.
- **Board:** change `board` under `esp32:` if you have another one.
- **ESP8266:** put a `#` in front of each line of the `esp32:` section and of the ESP32 pins. Then remove the `#` in front
  of the `esp8266:` section and the ESP8266 pins. Don't use GPIO16 for `dscclockpin`, because it has no interrupts.
- **Zones:** there is one block for each zone under `binary_sensor:`. Copy a block to add a zone, and remove the ones that
  you don't use. The `id` has to be `z` and the zone number. You can choose the `name` and
  [`device_class`](https://www.home-assistant.io/integrations/binary_sensor/#device-class), such as `door`, `window` or
  `motion`:

```yaml
  - platform: dsc_classic_alarm_panel
    id: z4
    name: "Kitchen window"
    device_class: window
```

Leave the other sensors as they are. Their ids tell the component what to show, see [Sensors](#sensors). In yaml the
spaces at the start of a line matter, so keep new blocks lined up with the others.

### 5. Install

Connect the board with USB and choose **Install** in ESPHome, or run `esphome run DscClassicAlarm.yaml`. Later updates
can go over wifi. Don't power the board from USB and the panel at the same time.

### 6. Check the log

Open the log in ESPHome, or run `esphome logs DscClassicAlarm.yaml`. With `dscdebuglevel: 2` you should see
`Panel connected`, and a line like this each time something changes:

```
Panel: 00 40 00  PC16: 00 00
```

The values are the lights of zones 9-16, the lights of zones 1-8 and the keypad lights, then the zones in alarm and the
panel status. Here zone 2 is open. Open and close each zone, and compare the sensors with your keypad.

| Message in the log | What to check |
|---|---|
| `No data from the panel` | Clock and data wiring, and the ground between the panel and the board |
| `The PC16 pin is always high` | The PC16-OUT setting of the panel, and the wiring of the PGM terminal |
| `The panel sends ... bits` | This isn't a Classic panel, or the clock signal is bad |
| `Keys not sent: there is no write pin` | Normal while `dscwritepin` is turned off |

### 7. Add it to Home Assistant

Home Assistant finds the device by itself under **Settings > Devices & services**. It asks for the encryption key from
step 3. The sensors appear on the device page.

### 8. Turn on arming and disarming

Once all the sensors are right, add the transistor, remove the `#` in front of `dscwritepin` and install again. Test it
while you are at home. If a monitoring company watches your alarm, tell them first.

Then you can use the [actions](#actions) in your automations and dashboards.

## Panel settings

The zone and ready lights are on the Keybus, but armed, alarm and trouble come from the PGM terminal. It has to be set to
PC16-OUT with `*8` and the installer code. These settings come from the dscKeybusInterface project and its users:

| | PC1500/PC1550 | PC2500 | PC2550 | PC3000 |
|---|---|---|---|---|
| PC16-OUT: option 4 in section | 13 | 14 | 16 | 19 |
| PGM output follows the alarm (strobe) | section 24, option 08 | ? | section 30 | section 28, second digit 8 |

The PC1500/PC1550 also needs the communicator enabled: section 12, option 1.

Check them in the installation manual of your panel before changing anything.

## Wiring

The Classic Keybus is about 13.75V. These dividers are for an ESP32 or ESP8266:

```
DSC Yellow --- 33k ---+--- dscclockpin
                      +--- 10k --- Ground

DSC Green ---- 33k ---+--- dscreadpin
                      +--- 10k --- Ground

DSC PGM ---+--- 1k --- DSC Aux(+)
           +--- 33k ---+--- dscpc16pin
                       +--- 10k --- Ground

DSC Green --- NPN collector
              NPN base ------ 1k --- dscwritepin   (only to send keys)
              NPN emitter --- Ground

DSC Aux(-) --- Ground
```

Set `invert_write: false` if your write circuit pulls the data line low when the pin is low. A single pin for reading
and writing isn't supported.

## Sensors

| Binary sensor | |
|---|---|
| `z1` to `z8` | zone open. Up to `z16` on a PC3000. |
| `rdy_1`, `arm_1`, `al_1` | ready, armed, in alarm |
| `fa_1` | fire zone or keypad fire key |
| `tr` or `tr_1` | trouble |

| Text sensor | |
|---|---|
| `ss` | `online` or `offline` |
| `ps_1` | state for the Home Assistant alarm panel |
| `msg_1` | description of the state |
| `ln1_1`, `ln2_1` | keypad display. The Classic only has lights, so these texts are made up from them. |
| `zs` | open zones and zones in alarm, like `OP:1,AL:4` |
| `za_1` | zone that triggered the last alarm |
| `bp_1` | `1` while the keypad beeps |
| `kp_1` | `fire`, `aux` or `panic` when that key is pressed on a keypad |

## Actions

With the name `dscclassic` from the example, the actions in Home Assistant start with `esphome.dscclassic_`:

| Action | Data | |
|---|---|---|
| `alarm_arm_away` | | arms with `accesscode` |
| `alarm_arm_home` | | arms stay with `accesscode` |
| `alarm_arm_night` | `code` | arms without entry delay. Uses `accesscode` if the code is empty. |
| `alarm_disarm` | `code` | always needs the code |
| `alarm_keypress` | `keys` | sends keys, like `*2` or `#` |
| `alarm_keypress_partition` | `keys`, `partition` | the same, for the keypad card. The partition is always 1. |
| `alarm_trigger_fire`, `alarm_trigger_panic` | | **sets off a real alarm** |
| `set_alarm_state` | `state`, `code`, `partition` | `S` stay, `A` away, `N` night, `D` disarm, `F` fire, `P` panic |

For example, to arm when you leave:

```yaml
action: esphome.dscclassic_alarm_arm_away
```

With MQTT, send `{"state": "A"}`, `{"state": "D", "code": "1234"}` or `{"keys": "*2"}` to `dscclassic/alarm/set`.

## Limits of the Classic series

- One partition. On a panel that is split in two, only side A is read.
- Only zones 1 to 6 can be told to be in alarm. Zones 7 and 8 only show open and closed. A PC3000 tells zones 1 to 4
  apart, but the others only as a group: 5-8 or 9-16. `za_1` then has the zone if only one of the group is open.
- While armed there is no sign of the entry delay, so the state goes from armed to `triggered` without `pending`.
- No AC or battery status, event log, user names, clock setting or zone expander.
- After an alarm, zone changes are only seen again once the panel is disarmed and ready.
- Arming always needs an access code. Stay sends the code, away sends the code and `*1`, night sends `*9` and the code.
