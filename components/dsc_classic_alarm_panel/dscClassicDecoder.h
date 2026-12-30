/*
    DSC Classic series Keybus interface

    Based on dscClassic from https://github.com/taligentx/dscKeybusInterface

    This library is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#pragma once

// Works out the panel state from the Keybus frames. This part has no hardware or ESPHome dependencies.

#include <cstdint>

// The panel sends one frame over and over: 8 zone lights and 8 keypad lights. The PC3000 sends the lights of zones 9-16
// before that. The PGM terminal, set to PC16-OUT, sends as many bits at the same time. The PC3000 format comes from
// https://github.com/sfossen/dscKeybusInterface (branch DSC_PC3000). The first bit received is bit 7.
struct DscClassicFrame
{
  bool extended = false;  // from a PC3000
  uint8_t zones2 = 0;     // zone lights: bit 7 = zone 9 ... bit 0 = zone 16. Only from a PC3000.
  uint8_t zones = 0;      // zone lights: bit 7 = zone 1 ... bit 0 = zone 8
  uint8_t lights = 0;     // keypad lights, see CLASSIC_LIGHT_*
  uint8_t pc16Zones = 0;  // zones in alarm: bit 7 = zone 1 ... bit 2 = zone 6, bit 0 = fire
                          // PC3000: bit 7 = zone 1 ... bit 4 = zone 4, bit 3 = zones 5-8, bit 2 = zones 9-16
  uint8_t pc16Status = 0; // see CLASSIC_PC16_*

  // The PGM line is high all the time if the PGM isn't set to PC16-OUT
  bool hasPC16() const { return pc16Zones != 0xFF || pc16Status != 0xFF; }
};

constexpr uint8_t CLASSIC_LIGHT_READY = 0x80;
constexpr uint8_t CLASSIC_LIGHT_ARMED = 0x40;
constexpr uint8_t CLASSIC_LIGHT_MEMORY = 0x20;
constexpr uint8_t CLASSIC_LIGHT_BYPASS = 0x10;
constexpr uint8_t CLASSIC_LIGHT_TROUBLE = 0x08;
constexpr uint8_t CLASSIC_LIGHT_PROGRAM = 0x04;
constexpr uint8_t CLASSIC_LIGHT_FIRE = 0x02;
constexpr uint8_t CLASSIC_BEEP = 0x01;

constexpr uint8_t CLASSIC_PC16_FIRE_ZONE = 0x01; // in pc16Zones
constexpr uint8_t CLASSIC_PC16_TROUBLE = 0x80;
constexpr uint8_t CLASSIC_PC16_BYPASS = 0x40;
constexpr uint8_t CLASSIC_PC16_ARMED = 0x20;   // side A
constexpr uint8_t CLASSIC_PC16_ARMED_B = 0x10; // side B
constexpr uint8_t CLASSIC_PC16_KEY_PANIC = 0x08;
constexpr uint8_t CLASSIC_PC16_KEY_AUX = 0x04;
constexpr uint8_t CLASSIC_PC16_KEY_FIRE = 0x02;
constexpr uint8_t CLASSIC_PC16_ALARM = 0x01;

// What the zone lights are showing
enum class DscClassicMenu : uint8_t
{
  NONE,    // open zones
  OTHER,   // * was pressed
  BYPASS,  // *1 bypassed zones
  TROUBLE, // *2 troubles
  MEMORY,  // *3 alarm memory
  PROGRAM, // *8 installer programming
};

struct DscClassicState
{
  bool ready = false;
  bool armed = false;
  bool armedStay = false;    // armed with zones bypassed. Armed without this is armed away.
  bool noEntryDelay = false; // armed with *9
  bool exitDelay = false;
  bool alarm = false;
  bool trouble = false;
  bool fire = false;
  bool keypadFire = false, keypadAux = false, keypadPanic = false;
  bool memoryLight = false, bypassLight = false;
  bool beep = false;
  uint16_t openZones = 0;  // bit 0 = zone 1
  uint16_t alarmZones = 0; // bit 0 = zone 1. Zones 1-6, or 1-4 on a PC3000.
  bool alarm5to8 = false;  // PC3000: one of these zones is in alarm
  bool alarm9to16 = false;
  uint16_t zoneLights = 0; // bit 0 = light 1. The meaning depends on menu.
  DscClassicMenu menu = DscClassicMenu::NONE;

  bool operator==(const DscClassicState &o) const;
};

class DscClassicDecoder
{
public:
  // Call this for each new frame, and also regularly with the last one: blinking lights are told from steady ones by
  // time. now is in milliseconds. Returns true if the state changed.
  bool process(const DscClassicFrame &frame, uint32_t now);

  // Call this for each key that a keypad sent. * opens a menu, in which the zone lights don't show the open zones.
  void onKey(char key, uint32_t now);

  const DscClassicState &state() const { return state_; }

  // The order of the zones and lights on the Keybus is the reverse of ours
  static uint8_t reverseBits(uint8_t value);

private:
  struct Light
  {
    bool on = false;
    bool maybeBlinking = false; // also true for a moment after the light turns on
    bool blinking = false;      // it was on, off and on again
    uint32_t lastOn = 0, lastOff = 0;
    void update(bool nowOn, uint32_t now, uint32_t offTime);
  };

  bool menuOpen(uint32_t now);
  void updateArmed(const DscClassicFrame &frame, uint32_t now);
  void updateExitDelay(const DscClassicFrame &frame, uint32_t now);
  void updateZones(const DscClassicFrame &frame, uint32_t now);
  void updateAlarmGroup(bool alarm, bool &state, uint16_t zones, bool alarmBit);
  void updateAlarm(const DscClassicFrame &frame);

  DscClassicState state_;
  Light armed_, memory_, bypass_, trouble_;
  bool started_ = false;
  bool wasArmed_ = false;
  bool afterAlarm_ = false;     // the zone lights show the alarm until the panel is ready again
  uint16_t triggeredZones_ = 0; // zones that were in alarm, bit 0 = zone 1
  uint32_t lastBeep_ = 0, lastBypass_ = 0;
  bool starPressed_ = false;
  bool menuClosing_ = false;
  uint32_t menuKeyTime_ = 0;
};
