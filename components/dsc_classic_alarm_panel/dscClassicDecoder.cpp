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

#include "dscClassicDecoder.h"

#include <initializer_list>

namespace
{
constexpr uint32_t BLINK_ON_TIME = 600;   // a light that is on for longer isn't blinking
constexpr uint32_t BLINK_OFF_TIME = 1200; // a light that is off for longer isn't blinking
constexpr uint32_t MEMORY_BLINK_OFF_TIME = 600;
constexpr uint32_t AWAY_DELAY = 2000;             // no bypass light or beeps for this long: stay has become away
constexpr uint32_t MENU_CLOSE_TIME = 1000;        // time for the panel to react to a key
constexpr uint32_t MENU_TIMEOUT = 120000;         // in case the end of the menu was missed
constexpr uint8_t ALARM_ZONES_MASK = 0xFC;        // PC16-OUT has zones 1-6
constexpr uint8_t PC3000_ALARM_ZONES_MASK = 0xF0; // zones 1-4, the others are in groups
} // namespace

bool DscClassicState::operator==(const DscClassicState &o) const
{
  return ready == o.ready && armed == o.armed && armedStay == o.armedStay && noEntryDelay == o.noEntryDelay &&
         exitDelay == o.exitDelay && alarm == o.alarm && trouble == o.trouble && fire == o.fire &&
         keypadFire == o.keypadFire && keypadAux == o.keypadAux && keypadPanic == o.keypadPanic &&
         memoryLight == o.memoryLight && bypassLight == o.bypassLight && beep == o.beep && openZones == o.openZones &&
         alarmZones == o.alarmZones && alarm5to8 == o.alarm5to8 && alarm9to16 == o.alarm9to16 &&
         zoneLights == o.zoneLights && menu == o.menu;
}

uint8_t DscClassicDecoder::reverseBits(uint8_t value)
{
  uint8_t result = 0;
  for (uint8_t bit = 0; bit < 8; bit++)
  {
    if (value & (1 << bit))
      result |= 0x80 >> bit;
  }
  return result;
}

void DscClassicDecoder::Light::update(bool nowOn, uint32_t now, uint32_t offTime)
{
  if (nowOn)
  {
    if (!on && now - lastOn < offTime)
      blinking = true;
    lastOn = now;
    maybeBlinking = now - lastOff < BLINK_ON_TIME;
  }
  else
  {
    lastOff = now;
    if (now - lastOn > offTime)
      maybeBlinking = false;
  }
  if (!maybeBlinking)
    blinking = false;
  on = nowOn;
}

void DscClassicDecoder::onKey(char key, uint32_t now)
{
  if (key == '*')
  {
    starPressed_ = true;
    menuClosing_ = false;
  }
  else if (key == '#')
    menuClosing_ = true;
  menuKeyTime_ = now;
}

bool DscClassicDecoder::menuOpen(uint32_t now)
{
  if (!starPressed_)
    return false;
  const uint32_t elapsed = now - menuKeyTime_;
  if (elapsed > MENU_TIMEOUT || (elapsed > MENU_CLOSE_TIME && (menuClosing_ || state_.ready || state_.armed)))
    starPressed_ = false;
  return starPressed_;
}

bool DscClassicDecoder::process(const DscClassicFrame &frame, uint32_t now)
{
  const DscClassicState previous = state_;

  if (!started_)
  {
    // Lights that are on at the start aren't blinking, as far as we know
    started_ = true;
    for (Light *light : {&armed_, &memory_, &bypass_, &trouble_})
      light->lastOn = light->lastOff = now - 10 * BLINK_OFF_TIME;
    lastBeep_ = lastBypass_ = now - 10 * AWAY_DELAY;
  }

  armed_.update(frame.lights & CLASSIC_LIGHT_ARMED, now, BLINK_OFF_TIME);
  memory_.update(frame.lights & CLASSIC_LIGHT_MEMORY, now, MEMORY_BLINK_OFF_TIME);
  bypass_.update(frame.lights & CLASSIC_LIGHT_BYPASS, now, BLINK_OFF_TIME);
  trouble_.update(frame.lights & CLASSIC_LIGHT_TROUBLE, now, BLINK_OFF_TIME);

  state_.beep = frame.lights & CLASSIC_BEEP;
  if (state_.beep)
    lastBeep_ = now;
  state_.memoryLight = memory_.on || memory_.blinking;
  state_.bypassLight = bypass_.on || bypass_.blinking;
  state_.trouble = frame.pc16Status & CLASSIC_PC16_TROUBLE;
  state_.fire = frame.pc16Zones & CLASSIC_PC16_FIRE_ZONE;
  state_.keypadFire = frame.pc16Status & CLASSIC_PC16_KEY_FIRE;
  state_.keypadAux = frame.pc16Status & CLASSIC_PC16_KEY_AUX;
  state_.keypadPanic = frame.pc16Status & CLASSIC_PC16_KEY_PANIC;
  state_.zoneLights = reverseBits(frame.zones) | (reverseBits(frame.zones2) << 8);

  updateArmed(frame, now);
  updateExitDelay(frame, now);
  updateZones(frame, now);
  updateAlarm(frame);

  if (state_.armed || state_.exitDelay || state_.alarm)
    state_.menu = DscClassicMenu::NONE;
  else if (memory_.blinking && bypass_.blinking && trouble_.blinking)
    state_.menu = DscClassicMenu::PROGRAM;
  else if (bypass_.blinking)
    state_.menu = DscClassicMenu::BYPASS;
  else if (trouble_.blinking)
    state_.menu = DscClassicMenu::TROUBLE;
  else if (memory_.blinking)
    state_.menu = DscClassicMenu::MEMORY;
  else
    state_.menu = menuOpen(now) ? DscClassicMenu::OTHER : DscClassicMenu::NONE;

  return !(state_ == previous);
}

// Armed and ready
void DscClassicDecoder::updateArmed(const DscClassicFrame &frame, uint32_t now)
{
  state_.armed = frame.pc16Status & CLASSIC_PC16_ARMED;
  if (!state_.armed)
  {
    state_.armedStay = false;
    if (frame.lights & CLASSIC_LIGHT_READY)
    {
      state_.ready = true;
      afterAlarm_ = false;
      triggeredZones_ = 0;
      if (!armed_.maybeBlinking)
        state_.noEntryDelay = false;
    }
    // Without the ready light the panel can also be in a menu. It isn't ready if zones are open.
    else if (state_.zoneLights || wasArmed_)
      state_.ready = false;
    if (wasArmed_)
      state_.noEntryDelay = false;
    wasArmed_ = false;
    return;
  }

  wasArmed_ = true;
  state_.ready = false;
  if ((frame.lights & CLASSIC_LIGHT_BYPASS) || (frame.pc16Status & CLASSIC_PC16_BYPASS))
  {
    state_.armedStay = true;
    lastBypass_ = now;
  }
  // The bypass light can go off for a moment during the entry delay and an alarm
  else if (state_.armedStay && !(frame.pc16Status & CLASSIC_PC16_ALARM) && now - lastBeep_ > AWAY_DELAY &&
           now - lastBypass_ > AWAY_DELAY)
    state_.armedStay = false;

  // The light also blinks if only one side of a PC2550 is armed
  const bool bothSides = frame.pc16Status & CLASSIC_PC16_ARMED_B;
  if (armed_.blinking && bothSides)
    state_.noEntryDelay = true;
}

// During the exit delay the armed light is on, but the PC16-OUT armed bit is still off
void DscClassicDecoder::updateExitDelay(const DscClassicFrame &frame, uint32_t now)
{
  if (state_.armed)
    state_.exitDelay = false;
  else if ((frame.lights & CLASSIC_LIGHT_READY) && armed_.on)
    state_.exitDelay = true;
  else if (!armed_.on && now - armed_.lastOn > BLINK_OFF_TIME)
    state_.exitDelay = false;
}

void DscClassicDecoder::updateZones(const DscClassicFrame &frame, uint32_t now)
{
  const bool alarmBit = frame.pc16Status & CLASSIC_PC16_ALARM;

  // The zone lights show something else in menus and after an alarm. During an alarm they stay on for the zones that
  // were triggered.
  if (!afterAlarm_ && !memory_.maybeBlinking && !bypass_.maybeBlinking && !trouble_.maybeBlinking && !menuOpen(now))
  {
    const uint16_t lights = state_.zoneLights;
    if (state_.exitDelay)
      state_.openZones = lights;
    else if (!alarmBit)
      state_.openZones = (state_.openZones & triggeredZones_) | (lights & ~triggeredZones_);
  }

  const uint16_t alarmZones =
      reverseBits(frame.pc16Zones & (frame.extended ? PC3000_ALARM_ZONES_MASK : ALARM_ZONES_MASK));
  const uint16_t changed = alarmZones ^ state_.alarmZones;
  triggeredZones_ |= alarmZones;
  state_.alarmZones = alarmZones;
  if (alarmBit) // these are the only zones known to open and close during an alarm
    state_.openZones = (state_.openZones & ~changed) | (alarmZones & changed);

  updateAlarmGroup(frame.extended && (frame.pc16Zones & 0x08), state_.alarm5to8, 0x00F0, alarmBit);
  updateAlarmGroup(frame.extended && (frame.pc16Zones & 0x04), state_.alarm9to16, 0xFF00, alarmBit);
}

// The PC3000 only tells that one of these zones is in alarm. The zone lights show which one.
void DscClassicDecoder::updateAlarmGroup(bool alarm, bool &state, uint16_t zones, bool alarmBit)
{
  if (alarm)
    triggeredZones_ |= zones;
  if (alarm != state && alarmBit)
    state_.openZones = (state_.openZones & ~zones) | (alarm ? state_.zoneLights & zones : 0);
  state = alarm;
}

// Needs the PGM output option 08 (strobe) in section 24
void DscClassicDecoder::updateAlarm(const DscClassicFrame &frame)
{
  const bool alarmBit = frame.pc16Status & CLASSIC_PC16_ALARM;
  const bool wasAlarm = state_.alarm;

  if (!alarmBit)
    state_.alarm = false;
  else if (memory_.maybeBlinking)
  {
    if (!state_.armed)
      state_.alarm = false;
  }
  else if (frame.lights & ~CLASSIC_BEEP)
    state_.alarm = true;

  if (state_.alarm)
    state_.ready = false;
  else if (wasAlarm)
    afterAlarm_ = true;
}
