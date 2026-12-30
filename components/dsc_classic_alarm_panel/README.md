# DSC Classic series component for ESPHome

For the PC1500, PC1550, PC2550 and PC3000. The PC2500 may work, but there are no reports about it. The PC500, PC510,
PC550 and PC560 have no PC16-OUT and are not supported. For PowerSeries panels use `dsc_alarm_panel`. A device can only
use one of the two.

**Experimental:** the decoding is based on [dscKeybusInterface](https://github.com/taligentx/dscKeybusInterface), with the PC3000
format from [the fork by sfossen](https://github.com/sfossen/dscKeybusInterface/tree/DSC_PC3000). It was tested with
simulated panel data, not with a real panel.

`DscClassicAlarm.yaml` is a complete example.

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

## Limits of the Classic series

- One partition. On a panel that is split in two, only side A is read.
- Only zones 1 to 6 can be told to be in alarm. Zones 7 and 8 only show open and closed. A PC3000 tells zones 1 to 4
  apart, but the others only as a group: 5-8 or 9-16. `za_1` then has the zone if only one of the group is open.
- While armed there is no sign of the entry delay, so the state goes from armed to `triggered` without `pending`.
- No AC or battery status, event log, user names, clock setting or zone expander.
- After an alarm, zone changes are only seen again once the panel is disarmed and ready.
- Arming always needs an access code. Stay sends the code, away sends the code and `*1`, night sends `*9` and the code.
