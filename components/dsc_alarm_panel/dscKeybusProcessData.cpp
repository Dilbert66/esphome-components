/*
    DSC Keybus Interface

    Functions used by all sketches to track the security system status.  These
    are the most commonly used status data by the example sketches.

    Sketches can be extended to support all Keybus data (as seen in
    dscKeybusPrintData.cpp) by checking panelData[] - see the Unlocker
    sketch for an example of this.

    If there is a status that is not currently being tracked and would
    be useful in most applications, post an issue/PR:

    https://github.com/taligentx/dscKeybusInterface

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

#include "dscKeybus.h"

// Resets the state of all status components as changed for sketches to get the current status
void dscKeybusInterface::resetStatus()
{
  statusChanged = true;
  keybusChanged = true;
  troubleChanged = true;
  powerChanged = true;
  batteryChanged = true;
  for (byte partition = 0; partition < dscPartitions; partition++)
  {
    readyChanged[partition] = true;
    armedChanged[partition] = true;
    alarmChanged[partition] = true;
    fireChanged[partition] = true;
    disabledChanged[partition] = true;
  }
  openZonesStatusChanged = true;
  alarmZonesStatusChanged = true;
  for (byte zoneGroup = 0; zoneGroup < dscZones; zoneGroup++)
  {
    openZonesChanged[zoneGroup] = 0xFF;
    alarmZonesChanged[zoneGroup] = 0xFF;
  }
  pgmOutputsChanged[0] = 0xFF;
  pgmOutputsChanged[1] = 0x3F;
}

// Sets the panel time
bool dscKeybusInterface::setTime(unsigned int year, byte month, byte day, byte hour, byte minute,
                                 const char *accessCode, byte timePartition)
{

  // Loops if a previous write is in progress

  if (!ready[0])
    return false; // Skips if partition 1 is not ready

  if (hour > 23 || minute > 59 || month > 12 || day > 31 || year > 2099 || (year > 99 && year < 1900))
    return false; // Skips if input date/time is invalid
  static char timeEntry[21];
  strcpy(timeEntry, "*6");
  strcat(timeEntry, accessCode);
  strcat(timeEntry, "1");

  char timeChar[3];
  if (hour < 10)
    strcat(timeEntry, "0");
  itoa(hour, timeChar, 10);
  strcat(timeEntry, timeChar);

  if (minute < 10)
    strcat(timeEntry, "0");
  itoa(minute, timeChar, 10);
  strcat(timeEntry, timeChar);

  if (month < 10)
    strcat(timeEntry, "0");
  itoa(month, timeChar, 10);
  strcat(timeEntry, timeChar);

  if (day < 10)
    strcat(timeEntry, "0");
  itoa(day, timeChar, 10);
  strcat(timeEntry, timeChar);

  if (year >= 2000)
    year -= 2000;
  else if (year >= 1900)
    year -= 1900;
  if (year < 10)
    strcat(timeEntry, "0");
  itoa(year, timeChar, 10);
  strcat(timeEntry, timeChar);

  strcat(timeEntry, "#");
  write(timeEntry, timePartition);
  return true;
}

// Processes status commands: 0x05 (Partitions 1-4) and 0x1B (Partitions 5-8)
// Each partition has 2 bytes: its status lights, followed by its status message.
void dscKeybusInterface::processPanelStatus()
{
  processTroubleStatus();

  // Sets partition counts based on the status command and generation of panel
  byte partitionStart = 0;
  byte partitionCount = 0;
  if (panelData[0] == DSC_CMD_STATUS)
    partitionCount = keybusVersion1 ? 2 : 4; // Handles earlier panels that support up to 2 partitions
  else if (dscPartitions > 4 && panelData[0] == DSC_CMD_STATUS_P5_8)
  {
    partitionStart = 4;
    partitionCount = 8;
  }
  if (dscPartitions < partitionCount)
    partitionCount = dscPartitions;

  for (byte partitionIndex = partitionStart; partitionIndex < partitionCount; partitionIndex++)
  {
    const byte statusByte = (partitionIndex - partitionStart) * 2 + 2;
    processPartitionStatus(partitionIndex, panelData[statusByte], panelData[statusByte + 1]);
  }
}

// Trouble light, read from partition 1. Ignored if its backlight bit isn't on.
void dscKeybusInterface::processTroubleStatus()
{
  if (panelData[3] > DSC_MSG_ZONES_OPEN)
    return;

  trouble = bitRead(panelData[2], 4);
  if (trouble != previousTrouble)
  {
    previousTrouble = trouble;
    troubleChanged = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

// Stores the lights and the message of one partition, and updates its state
void dscKeybusInterface::processPartitionStatus(byte partitionIndex, byte statusLights, byte message)
{
  processDisabledStatus(partitionIndex, message == DSC_MSG_PARTITION_DISABLED);

  lights[partitionIndex] = statusLights;
  if (lights[partitionIndex] != previousLights[partitionIndex])
  {
    previousLights[partitionIndex] = lights[partitionIndex];
    if (!pauseStatus)
      statusChanged = true;
  }

  status[partitionIndex] = message;
  if (status[partitionIndex] != previousStatus[partitionIndex])
  {
    previousStatus[partitionIndex] = status[partitionIndex];
    if (!pauseStatus)
      statusChanged = true;
  }

  if (message < DSC_MSG_FIRST_INTERMITTENT) // Ignores fire light status in intermittent states
    processFireStatus(partitionIndex, bitRead(statusLights, 6));

  processPartitionMessage(partitionIndex, message);
}

void dscKeybusInterface::processDisabledStatus(byte partitionIndex, bool status)
{
  if (status)
    processReadyStatus(partitionIndex, false);

  disabled[partitionIndex] = status;
  if (disabled[partitionIndex] != previousDisabled[partitionIndex])
  {
    previousDisabled[partitionIndex] = disabled[partitionIndex];
    disabledChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processFireStatus(byte partitionIndex, bool status)
{
  fire[partitionIndex] = status;
  if (fire[partitionIndex] != previousFire[partitionIndex])
  {
    previousFire[partitionIndex] = fire[partitionIndex];
    fireChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

// Updates the state of a partition from its status message
void dscKeybusInterface::processPartitionMessage(byte partitionIndex, byte message)
{
  switch (message)
  {
  case DSC_MSG_READY:
  case DSC_MSG_STAY_AWAY_ZONES_OPEN: processMessageReady(partitionIndex); break;

  case DSC_MSG_ZONES_OPEN: processMessageZonesOpen(partitionIndex); break;

  case DSC_MSG_ARMED_STAY:
  case DSC_MSG_ARMED_AWAY: processMessageArmed(partitionIndex, message == DSC_MSG_ARMED_STAY); break;

  case DSC_MSG_ARMED_STAY_NO_ENTRY_DELAY:
  case DSC_MSG_ARMED_AWAY_NO_ENTRY_DELAY:
    processMessageArmedNoEntryDelay(partitionIndex, message == DSC_MSG_ARMED_STAY_NO_ENTRY_DELAY);
    break;

  case DSC_MSG_EXIT_DELAY: processMessageExitDelay(partitionIndex); break;

  case DSC_MSG_ARMING_NO_ENTRY_DELAY:
    processReadyStatus(partitionIndex, true);
    exitState[partitionIndex] = DSC_EXIT_NO_ENTRY_DELAY;
    break;

  case DSC_MSG_ARMING_BYPASSED_ZONES: processReadyStatus(partitionIndex, true); break;

  case DSC_MSG_ENTRY_DELAY:
    processReadyStatus(partitionIndex, false);
    processEntryDelayStatus(partitionIndex, true);
    break;

  case DSC_MSG_ALARM:
    processReadyStatus(partitionIndex, false);
    processEntryDelayStatus(partitionIndex, false);
    processAlarmStatus(partitionIndex, true);
    break;

  case DSC_MSG_DISARMED_ALARM_MEMORY:
  case DSC_MSG_DISARMED: processMessageDisarmed(partitionIndex, message == DSC_MSG_DISARMED); break;

  case DSC_MSG_INVALID_ACCESS_CODE:
    if (!armed[partitionIndex])
      processReadyStatus(partitionIndex, true);
    break;

  case DSC_MSG_ENTER_ACCESS_CODE: processMessageEnterAccessCode(partitionIndex); break;

  default: processReadyStatus(partitionIndex, false); break; // Menus, prompts and programming
  }
}

void dscKeybusInterface::processMessageReady(byte partitionIndex)
{
  processReadyStatus(partitionIndex, true);
  processEntryDelayStatus(partitionIndex, false);
  processExitDelayStatus(partitionIndex, false);
  processNoEntryDelayStatus(partitionIndex, false);

  armedStay[partitionIndex] = false;
  armedAway[partitionIndex] = false;
  armed[partitionIndex] = false;
  if (armed[partitionIndex] != previousArmed[partitionIndex])
  {
    previousArmed[partitionIndex] = armed[partitionIndex];
    armedChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }

  processAlarmStatus(partitionIndex, false);
}

// The panel can go from armed to this message without a disarmed message, so this also reports the disarm
void dscKeybusInterface::processMessageZonesOpen(byte partitionIndex)
{
  processArmed(partitionIndex, false);
  processNoEntryDelayStatus(partitionIndex, false);
  processAlarmStatus(partitionIndex, false);
  processExitDelayStatus(partitionIndex, false);
  processReadyStatus(partitionIndex, false);
  processEntryDelayStatus(partitionIndex, false);
}

void dscKeybusInterface::processMessageArmed(byte partitionIndex, bool stay)
{
  writeAccessCode[partitionIndex] = false;

  armedStay[partitionIndex] = stay;
  armedAway[partitionIndex] = !stay;
  armed[partitionIndex] = true;
  if (armed[partitionIndex] != previousArmed[partitionIndex] ||
      armedStay[partitionIndex] != previousArmedStay[partitionIndex])
  {
    previousArmed[partitionIndex] = armed[partitionIndex];
    previousArmedStay[partitionIndex] = armedStay[partitionIndex];
    armedChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }

  processReadyStatus(partitionIndex, false);
  processExitDelayStatus(partitionIndex, false);
  exitState[partitionIndex] = 0;
  processEntryDelayStatus(partitionIndex, false);
}

void dscKeybusInterface::processMessageArmedNoEntryDelay(byte partitionIndex, bool stay)
{
  armed[partitionIndex] = true;

  // Sets an armed mode if not already set, used if interface is initialized while the panel is armed
  if (!armedStay[partitionIndex] && !armedAway[partitionIndex])
  {
    if (stay)
    {
      armedStay[partitionIndex] = true;
      previousArmedStay[partitionIndex] = armedStay[partitionIndex];
    }
    else
      armedAway[partitionIndex] = true;
  }

  if (armed[partitionIndex] != previousArmed[partitionIndex])
  {
    previousArmed[partitionIndex] = armed[partitionIndex];
    armedChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }

  processNoEntryDelayStatus(partitionIndex, true);
  processExitDelayStatus(partitionIndex, false);
  exitState[partitionIndex] = 0;
  processReadyStatus(partitionIndex, false);
}

void dscKeybusInterface::processMessageExitDelay(byte partitionIndex)
{
  writeAccessCode[partitionIndex] = false;

  processExitDelayStatus(partitionIndex, true);

  // The stay light tells the arming mode, unless the no entry delay message came first
  if (exitState[partitionIndex] != DSC_EXIT_NO_ENTRY_DELAY)
  {
    exitState[partitionIndex] = bitRead(lights[partitionIndex], 3) ? DSC_EXIT_STAY : DSC_EXIT_AWAY;
    if (exitState[partitionIndex] != previousExitState[partitionIndex])
    {
      previousExitState[partitionIndex] = exitState[partitionIndex];
      exitDelayChanged[partitionIndex] = true;
      exitStateChanged[partitionIndex] = true;
      if (!pauseStatus)
        statusChanged = true;
    }
  }

  processReadyStatus(partitionIndex, true);
}

void dscKeybusInterface::processMessageDisarmed(byte partitionIndex, bool isReady)
{
  if (isReady)
    processReadyStatus(partitionIndex, true);

  processExitDelayStatus(partitionIndex, false);
  exitState[partitionIndex] = 0;
  processEntryDelayStatus(partitionIndex, false);
  processArmed(partitionIndex, false);
  // Not every disarm event clears this: the ones for access codes 35-39 and 43-95 don't, for example
  processNoEntryDelayStatus(partitionIndex, false);
  processAlarmStatus(partitionIndex, false);
}

void dscKeybusInterface::processMessageEnterAccessCode(byte partitionIndex)
{
  // Ensures access codes are only sent when an arm or command output key is sent through this interface
  if (writeAccessCode[partitionIndex])
  {
    writeAccessCode[partitionIndex] = false;
    accessCodePrompt = true;
    if (!pauseStatus)
      statusChanged = true;
  }

  processReadyStatus(partitionIndex, false);
}

void dscKeybusInterface::processPanel_0x16()
{
  if (!validCRC())
    return;

  // Panel version
  panelVersion = ((panelData[3] >> 4) * 10) + (panelData[3] & 0x0F);
}

// Panel status and zones 1-8 status
void dscKeybusInterface::processPanel_0x27()
{
  if (!validCRC())
    return;

  // Messages
  for (byte partitionIndex = 0; partitionIndex < 2; partitionIndex++)
  {
    byte messageByte = (partitionIndex * 2) + 3;

    // Armed
    if (panelData[messageByte] == DSC_MSG_ARMED_STAY || panelData[messageByte] == DSC_MSG_ARMED_AWAY)
    {

      processReadyStatus(partitionIndex, false);

      if (panelData[messageByte] == DSC_MSG_ARMED_STAY)
      {
        armedStay[partitionIndex] = true;
        armedAway[partitionIndex] = false;
      }
      else if (panelData[messageByte] == DSC_MSG_ARMED_AWAY)
      {
        armedStay[partitionIndex] = false;
        armedAway[partitionIndex] = true;
      }

      armed[partitionIndex] = true;

      processExitDelayStatus(partitionIndex, false);
      exitState[partitionIndex] = 0;
    }

    // Armed with no entry delay
    else if (panelData[messageByte] == DSC_MSG_ARMED_STAY_NO_ENTRY_DELAY ||
             panelData[messageByte] == DSC_MSG_ARMED_AWAY_NO_ENTRY_DELAY)
    {
      processNoEntryDelayStatus(partitionIndex, true);

      // Sets an armed mode if not already set, used if interface is initialized while the panel is armed
      if (!armedStay[partitionIndex] && !armedAway[partitionIndex])
        armedStay[partitionIndex] = true;

      armed[partitionIndex] = true;

      processExitDelayStatus(partitionIndex, false);
      exitState[partitionIndex] = 0;
      processReadyStatus(partitionIndex, false);
    }
  }

  // Zones 1-8 status is stored in openZones[0] and openZonesChanged[0]: Bit 0 = Zone 1 ... Bit 7 = Zone 8
  processZoneStatus(0, 6);
}

// Zones 9-16 status is stored in openZones[1] and openZonesChanged[1]: Bit 0 = Zone 9 ... Bit 7 = Zone 16
void dscKeybusInterface::processPanel_0x2D()
{
  if (!validCRC())
    return;
  if (dscZones < 2)
    return;
  processZoneStatus(1, 6);
}

// Zones 17-24 status is stored in openZones[2] and openZonesChanged[2]: Bit 0 = Zone 17 ... Bit 7 = Zone 24
void dscKeybusInterface::processPanel_0x34()
{
  if (!validCRC())
    return;
  if (dscZones < 3)
    return;
  processZoneStatus(2, 6);
}

// Zones 25-32 status is stored in openZones[3] and openZonesChanged[3]: Bit 0 = Zone 25 ... Bit 7 = Zone 32
void dscKeybusInterface::processPanel_0x3E()
{
  if (!validCRC())
    return;
  if (dscZones < 4)
    return;
  processZoneStatus(3, 6);
}

void dscKeybusInterface::processPanel_0x6E()
{
  if (!pending6E || !validCRC())
    return;
  pending6E = false;
  if (pgmBuffer.idx + 5 > pgmBuffer.len)
    return;
  for (byte x = 0; x < 5; x++)
  {
    pgmBuffer.data[pgmBuffer.idx + x] = panelData[2 + x];
  }
  pgmBuffer.idx += 5;
  byte key = 0;
  if (pgmBuffer.idx < pgmBuffer.len)
  {
    pending6E = true;
    key = DSC_KEY_LCD_DATA; //more data available so set up also for next group send request
    writeCharsToQueue(&key, pgmBuffer.partition);
  }
  else
    pgmBuffer.dataPending = true;
}

/*
 *  PGM outputs 1-14 status is stored in pgmOutputs[]
 *
 *  pgmOutputs[0], Bit 0 = PGM 1 ... Bit 7 = PGM 8
 *  pgmOutputs[1], Bit 0 = PGM 9 ... Bit 5 = PGM 14
 */
void dscKeybusInterface::processPanel_0x87()
{
  if (!validCRC())
    return;

  // Resets flag to write access code if needed when writing command output keys
  for (byte partitionIndex = 0; partitionIndex < dscPartitions; partitionIndex++)
  {
    writeAccessCode[partitionIndex] = false;
  }

  pgmOutputs[0] = panelData[3] & 0x03;
  pgmOutputs[0] |= panelData[2] << 2;
  pgmOutputs[1] = panelData[2] >> 6;
  pgmOutputs[1] |= (panelData[3] & 0xF0) >> 2;

  for (byte pgmByte = 0; pgmByte < 2; pgmByte++)
  {
    byte pgmChanged = pgmOutputs[pgmByte] ^ previousPgmOutputs[pgmByte];

    if (pgmChanged != 0)
    {
      previousPgmOutputs[pgmByte] = pgmOutputs[pgmByte];
      pgmOutputsStatusChanged = true;
      if (!pauseStatus)
        statusChanged = true;

      for (byte pgmBit = 0; pgmBit < 8; pgmBit++)
      {
        if (bitRead(pgmChanged, pgmBit))
          bitWrite(pgmOutputsChanged[pgmByte], pgmBit, 1);
      }
    }
  }
}

void dscKeybusInterface::processPanel_0xA5()
{
  if (!validCRC())
    return;
  if (panelData[6] == 0 && panelData[7] == 0)
    processTime(2);

  // Timestamp
  if (panelData[6] == 0 && panelData[7] == 0)
  {
    statusChanged = true;
    timestampChanged = true;
    return;
  }

  byte partition = panelData[3] >> 6;
  switch (panelData[5] & 0x03)
  {
  case 0x00: processPanelStatus0(partition, 6); break;
  case 0x01: processPanelStatus1(partition, 6); break;
  case 0x02: processPanelStatus2(partition, 6); break;
  }
}

/*
 *  0xE6: Extended status, partitions 1-8
 *  Panels: PC5020, PC1616, PC1832, PC1864
 *
 *  0xE6 commands are split into multiple subcommands to handle up to 8 partitions/64 zones.
 */
void dscKeybusInterface::processPanel_0xE6()
{
  if (!validCRC())
    return;

  switch (panelData[2])
  {
  case DSC_SUB_ZONES_33_40: processPanel_0xE6_0x09(); return;  // Zones 33-40 status
  case DSC_SUB_ZONES_41_48: processPanel_0xE6_0x0B(); return;  // Zones 41-48 status
  case DSC_SUB_ZONES_49_56: processPanel_0xE6_0x0D(); return;  // Zones 49-56 status
  case DSC_SUB_ZONES_57_64: processPanel_0xE6_0x0F(); return;  // Zones 57-64 status
  case DSC_SUB_PANEL_STATUS: processPanel_0xE6_0x1A(); return; // Panel status
  }
}

// Zones 33-40 status is stored in openZones[4] and openZonesChanged[4]: Bit 0 = Zone 33 ... Bit 7 = Zone 40
void dscKeybusInterface::processPanel_0xE6_0x09()
{
  if (dscZones > 4)
    processZoneStatus(4, 3);
}

// Zones 41-48 status is stored in openZones[5] and openZonesChanged[5]: Bit 0 = Zone 41 ... Bit 7 = Zone 48
void dscKeybusInterface::processPanel_0xE6_0x0B()
{
  if (dscZones > 5)
    processZoneStatus(5, 3);
}

// Zones 49-56 status is stored in openZones[6] and openZonesChanged[6]: Bit 0 = Zone 49 ... Bit 7 = Zone 56
void dscKeybusInterface::processPanel_0xE6_0x0D()
{
  if (dscZones > 6)
    processZoneStatus(6, 3);
}

// Zones 57-64 status is stored in openZones[7] and openZonesChanged[7]: Bit 0 = Zone 57 ... Bit 7 = Zone 64
void dscKeybusInterface::processPanel_0xE6_0x0F()
{
  if (dscZones > 7)
    processZoneStatus(7, 3);
}

// Panel status
void dscKeybusInterface::processPanel_0xE6_0x1A()
{

  // Panel AC power trouble
  if (panelData[6] & 0x10)
    powerTrouble = true;
  else
    powerTrouble = false;

  if (powerTrouble != previousPower)
  {
    previousPower = powerTrouble;
    powerChanged = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processPanel_0xEB()
{
  if (!validCRC())
    return;
  if (dscPartitions < 3)
    return;
  processTime(3);

  byte partition;
  switch (panelData[2])
  {
  case 0x01: partition = 1; break;
  case 0x02: partition = 2; break;
  case 0x04: partition = 3; break;
  case 0x08: partition = 4; break;
  case 0x10: partition = 5; break;
  case 0x20: partition = 6; break;
  case 0x40: partition = 7; break;
  case 0x80: partition = 8; break;
  default: partition = 0; break;
  }

  switch (panelData[7])
  {
  case 0x00: processPanelStatus0(partition, 8); break;
  case 0x01: processPanelStatus1(partition, 8); break;
  case 0x02: processPanelStatus2(partition, 8); break;
  case 0x04: processPanelStatus4(partition, 8); break;
  case 0x05: processPanelStatus5(partition, 8); break;
  }
}

void dscKeybusInterface::processPanelStatus0(byte partition, byte panelByte)
{

  // Processes status messages that are not partition-specific
  if (panelData[0] == DSC_CMD_EVENT_P1_2)
  {
    switch (panelData[panelByte])
    {

    // Keypad Fire alarm
    case DSC_EVT0_KEYPAD_FIRE:
    {
      keypadFireAlarm = true;
      if (!pauseStatus)
        statusChanged = true;
      return;
    }

    // Keypad Aux alarm
    case DSC_EVT0_KEYPAD_AUX:
    {
      keypadAuxAlarm = true;
      if (!pauseStatus)
        statusChanged = true;
      return;
    }

    // Keypad Panic alarm
    case DSC_EVT0_KEYPAD_PANIC:
    {
      keypadPanicAlarm = true;
      if (!pauseStatus)
        statusChanged = true;
      return;
    }

    // Panel battery trouble
    case DSC_EVT0_BATTERY_TROUBLE:
    {
      batteryTrouble = true;
      batteryChanged = true;
      if (!pauseStatus)
        statusChanged = true;
      return;
    }

    // Panel AC power failure
    case DSC_EVT0_POWER_FAILURE:
    {
      powerTrouble = true;
      if (powerTrouble != previousPower)
      {
        previousPower = powerTrouble;
        powerChanged = true;
        if (!pauseStatus)
          statusChanged = true;
      }
      return;
    }

    // Panel battery restored
    case DSC_EVT0_BATTERY_RESTORED:
    {
      batteryTrouble = false;
      batteryChanged = true;
      if (!pauseStatus)
        statusChanged = true;
      return;
    }

    // Panel AC power restored
    case DSC_EVT0_POWER_RESTORED:
    {
      powerTrouble = false;
      if (powerTrouble != previousPower)
      {
        previousPower = powerTrouble;
        powerChanged = true;
        if (!pauseStatus)
          statusChanged = true;
      }
      return;
    }

    default:
      if (partition == 0)
        return;
    }
  }

  // Processes partition-specific status
  if (partition == 0 || partition > dscPartitions)
    return; // Ensures that only the configured number of partitions are processed
  byte partitionIndex = partition - 1;

  // Disarmed
  if (panelData[panelByte] == DSC_EVT0_DISARMED_ALARM_MEMORY || // Disarmed after alarm in memory
      panelData[panelByte] == DSC_EVT0_DISARMED_SPECIAL ||      // Disarmed special: keyswitch/wireless key/DLS
      (panelData[panelByte] >= DSC_EVT0_DISARMED_CODE_FIRST && panelData[panelByte] <= DSC_EVT0_DISARMED_CODE_LAST))
  { // Disarmed by access code

    processNoEntryDelayStatus(partitionIndex, false);
    processArmed(partitionIndex, false);
    processAlarmStatus(partitionIndex, false);
    processEntryDelayStatus(partitionIndex, false);

    // Disarmed by access codes 1-34, 40-42
    if (panelData[panelByte] >= DSC_EVT0_DISARMED_CODE_FIRST && panelData[panelByte] <= DSC_EVT0_DISARMED_CODE_LAST)
    {
      byte dscCode = panelData[panelByte] - (DSC_EVT0_DISARMED_CODE_FIRST - 1);
      processPanelAccessCode(partitionIndex, dscCode);
    }

    return;
  }

  // Recent closing alarm
  if (panelData[panelByte] == DSC_EVT0_RECENT_CLOSING_ALARM)
  {
    processAlarmStatus(partitionIndex, true);
    return;
  }

  // Zone alarm, zones 1-32
  // Zone alarm status is stored using 1 bit per zone in alarmZones[] and alarmZonesChanged[]:
  //   alarmZones[0] and alarmZonesChanged[0]: Bit 0 = Zone 1 ... Bit 7 = Zone 8
  //   alarmZones[1] and alarmZonesChanged[1]: Bit 0 = Zone 9 ... Bit 7 = Zone 16
  //   ...
  //   alarmZones[7] and alarmZonesChanged[7]: Bit 0 = Zone 57 ... Bit 7 = Zone 64
  if (panelData[panelByte] >= DSC_EVT0_ZONE_ALARM_FIRST && panelData[panelByte] <= DSC_EVT0_ZONE_ALARM_LAST)
  {
    processAlarmStatus(partitionIndex, true);
    processEntryDelayStatus(partitionIndex, false);
    processAlarmZones(panelByte, 0, DSC_EVT0_ZONE_ALARM_FIRST, 1);
    return;
  }

  // Zone alarm restored, zones 1-32
  // Zone alarm status is stored using 1 bit per zone in alarmZones[] and alarmZonesChanged[]:
  //   alarmZones[0] and alarmZonesChanged[0]: Bit 0 = Zone 1 ... Bit 7 = Zone 8
  //   alarmZones[1] and alarmZonesChanged[1]: Bit 0 = Zone 9 ... Bit 7 = Zone 16
  //   ...
  //   alarmZones[7] and alarmZonesChanged[7]: Bit 0 = Zone 57 ... Bit 7 = Zone 64
  if (panelData[panelByte] >= DSC_EVT0_ZONE_RESTORED_FIRST && panelData[panelByte] <= DSC_EVT0_ZONE_RESTORED_LAST)
  {
    processAlarmZones(panelByte, 0, DSC_EVT0_ZONE_RESTORED_FIRST, 0);
    return;
  }
}

void dscKeybusInterface::processPanelStatus1(byte partition, byte panelByte)
{
  if (partition == 0 || partition > dscPartitions)
    return;
  byte partitionIndex = partition - 1;

  switch (panelData[panelByte])
  {

  // Armed with no entry delay
  case DSC_EVT1_NO_ENTRY_DELAY_OFF:
  {
    processNoEntryDelayStatus(partitionIndex, false);
    return;
  }
  }
}

void dscKeybusInterface::processPanelStatus2(byte partition, byte panelByte)
{
  if (partition == 0 || partition > dscPartitions)
    return;
  byte partitionIndex = partition - 1;

  // Armed: stay and Armed: away
  if (panelData[panelByte] == DSC_EVT2_ARMED_STAY || panelData[panelByte] == DSC_EVT2_ARMED_AWAY)
  {
    if (panelData[panelByte] == DSC_EVT2_ARMED_STAY)
    {
      armedStay[partitionIndex] = true;
      armedAway[partitionIndex] = false;
    }
    else if (panelData[panelByte] == DSC_EVT2_ARMED_AWAY)
    {
      armedStay[partitionIndex] = false;
      armedAway[partitionIndex] = true;
    }

    armed[partitionIndex] = true;
    if (armed[partitionIndex] != previousArmed[partitionIndex] ||
        armedStay[partitionIndex] != previousArmedStay[partitionIndex])
    {
      previousArmed[partitionIndex] = armed[partitionIndex];
      previousArmedStay[partitionIndex] = armedStay[partitionIndex];
      armedChanged[partitionIndex] = true;
      if (!pauseStatus)
        statusChanged = true;
    }

    processExitDelayStatus(partitionIndex, false);
    exitState[partitionIndex] = 0;
    processReadyStatus(partitionIndex, false);
    return;
  }

  if (panelData[0] == DSC_CMD_EVENT_P1_2)
  {
    switch (panelData[panelByte])
    {

    // Activate stay/away zones
    case DSC_EVT2_ACTIVATE_STAY_AWAY_ZONES:
    {
      armed[partitionIndex] = true;
      armedAway[partitionIndex] = true;
      armedStay[partitionIndex] = false;
      armedChanged[partitionIndex] = true;
      if (!pauseStatus)
        statusChanged = true;
      return;
    }

    // Armed with no entry delay
    case DSC_EVT2_ARMED_NO_ENTRY_DELAY:
    {
      processNoEntryDelayStatus(partitionIndex, true);
      processReadyStatus(partitionIndex, false);
      return;
    }
    }
  }
}

void dscKeybusInterface::processPanelStatus4(byte partition, byte panelByte)
{
  if (partition == 0 || partition > dscPartitions)
    return;
  byte partitionIndex = partition - 1;

  // Zone alarm, zones 33-64
  // Zone alarm status is stored using 1 bit per zone in alarmZones[] and alarmZonesChanged[]:
  //   alarmZones[0] and alarmZonesChanged[0]: Bit 0 = Zone 1 ... Bit 7 = Zone 8
  //   alarmZones[1] and alarmZonesChanged[1]: Bit 0 = Zone 9 ... Bit 7 = Zone 16
  //   ...
  //   alarmZones[7] and alarmZonesChanged[7]: Bit 0 = Zone 57 ... Bit 7 = Zone 64
  if (panelData[panelByte] <= 0x1F)
  {
    processAlarmStatus(partitionIndex, true);
    processEntryDelayStatus(partitionIndex, false);
    processAlarmZones(panelByte, 4, 0, 1);
    return;
  }

  // Zone alarm restored, zones 33-64
  // Zone alarm status is stored using 1 bit per zone in alarmZones[] and alarmZonesChanged[]:
  //   alarmZones[0] and alarmZonesChanged[0]: Bit 0 = Zone 1 ... Bit 7 = Zone 8
  //   alarmZones[1] and alarmZonesChanged[1]: Bit 0 = Zone 9 ... Bit 7 = Zone 16
  //   ...
  //   alarmZones[7] and alarmZonesChanged[7]: Bit 0 = Zone 57 ... Bit 7 = Zone 64
  if (panelData[panelByte] >= 0x20 && panelData[panelByte] <= 0x3F)
  {
    processAlarmZones(panelByte, 4, 0x20, 0);
    return;
  }
}

void dscKeybusInterface::processPanelStatus5(byte partition, byte panelByte)
{
  if (partition == 0 || partition > dscPartitions)
    return;
  byte partitionIndex = partition - 1;

  /*
   *  Armed by access codes 35-95
   *  0x00 - 0x04: Access codes 35-39
   *  0x05 - 0x39: Access codes 43-95
   */
  if (panelData[panelByte] <= 0x39)
  {
    byte dscCode = panelData[panelByte] + 0x23;
    processPanelAccessCode(partitionIndex, dscCode, false);
    return;
  }

  /*
   *  Disarmed by access codes 35-95
   *  0x3A - 0x3E: Access codes 35-39
   *  0x3F - 0x73: Access codes 43-95
   */
  if (panelData[panelByte] >= 0x3A && panelData[panelByte] <= 0x73)
  {
    byte dscCode = panelData[panelByte] - 0x17;
    processPanelAccessCode(partitionIndex, dscCode, false);
    return;
  }
}

void dscKeybusInterface::processReadyStatus(byte partitionIndex, bool status)
{
  ready[partitionIndex] = status;
  if (ready[partitionIndex] != previousReady[partitionIndex])
  {
    previousReady[partitionIndex] = ready[partitionIndex];
    readyChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processAlarmStatus(byte partitionIndex, bool status)
{
  alarm[partitionIndex] = status;
  if (alarm[partitionIndex] != previousAlarm[partitionIndex])
  {
    previousAlarm[partitionIndex] = alarm[partitionIndex];
    alarmChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processExitDelayStatus(byte partitionIndex, bool status)
{
  exitDelay[partitionIndex] = status;
  if (exitDelay[partitionIndex] != previousExitDelay[partitionIndex])
  {
    previousExitDelay[partitionIndex] = exitDelay[partitionIndex];
    exitDelayChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processEntryDelayStatus(byte partitionIndex, bool status)
{
  entryDelay[partitionIndex] = status;
  if (entryDelay[partitionIndex] != previousEntryDelay[partitionIndex])
  {
    previousEntryDelay[partitionIndex] = entryDelay[partitionIndex];
    entryDelayChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processNoEntryDelayStatus(byte partitionIndex, bool status)
{
  noEntryDelay[partitionIndex] = status;
  if (noEntryDelay[partitionIndex] != previousNoEntryDelay[partitionIndex])
  {
    previousNoEntryDelay[partitionIndex] = noEntryDelay[partitionIndex];
    armedChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processZoneStatus(byte zonesByte, byte panelByte)
{
  openZones[zonesByte] = panelData[panelByte];
  byte zonesChanged = openZones[zonesByte] ^ previousOpenZones[zonesByte];
  if (zonesChanged != 0)
  {
    previousOpenZones[zonesByte] = openZones[zonesByte];
    openZonesStatusChanged = true;
    if (!pauseStatus)
      statusChanged = true;

    for (byte zoneBit = 0; zoneBit < 8; zoneBit++)
    {
      if (bitRead(zonesChanged, zoneBit))
      {
        bitWrite(openZonesChanged[zonesByte], zoneBit, 1);
        if (bitRead(panelData[panelByte], zoneBit))
          bitWrite(openZones[zonesByte], zoneBit, 1);
        else
          bitWrite(openZones[zonesByte], zoneBit, 0);
      }
    }
  }
}

void dscKeybusInterface::processTime(byte panelByte)
{
  byte dscYear3 = panelData[panelByte] >> 4;
  byte dscYear4 = panelData[panelByte] & 0x0F;
  year = (dscYear3 * 10) + dscYear4;
  if (dscYear3 >= 7)
    year += 1900;
  else
    year += 2000;
  month = panelData[panelByte + 1] << 2;
  month >>= 4;
  byte dscDay1 = panelData[panelByte + 1] << 6;
  dscDay1 >>= 3;
  byte dscDay2 = panelData[panelByte + 2] >> 5;
  day = dscDay1 | dscDay2;
  hour = panelData[panelByte + 2] & 0x1F;
  minute = panelData[panelByte + 3] >> 2;
}

void dscKeybusInterface::processAlarmZones(byte panelByte, byte startByte, byte zoneCountOffset, byte writeValue)
{
  byte maxZones = dscZones * 8;
  if (maxZones > 32)
  {
    if (startByte < 4)
      maxZones = 32;
    else
      maxZones -= 32;
  }
  else if (startByte >= 4)
    return;

  for (byte zoneCount = 0; zoneCount < maxZones; zoneCount++)
  {
    if (panelData[panelByte] == zoneCount + zoneCountOffset)
    {
      for (byte zoneRange = 0; zoneRange <= 3; zoneRange++)
      {
        if (zoneCount >= (zoneRange * 8) && zoneCount < ((zoneRange * 8) + 8))
        {
          processAlarmZonesStatus(startByte + zoneRange, zoneCount, writeValue);
        }
      }
    }
  }
}

void dscKeybusInterface::processAlarmZonesStatus(byte zonesByte, byte zoneCount, byte writeValue)
{
  byte zonesRange = zonesByte;
  if (zonesRange >= 4)
    zonesRange -= 4;

  if (bitRead(alarmZones[zonesByte], (zoneCount - (zonesRange * 8))) != writeValue)
  {
    bitWrite(alarmZones[zonesByte], (zoneCount - (zonesRange * 8)), writeValue);
    bitWrite(alarmZonesChanged[zonesByte], (zoneCount - (zonesRange * 8)), 1);

    alarmZonesStatusChanged = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processArmed(byte partitionIndex, bool armedStatus)
{
  armedStay[partitionIndex] = armedStatus;
  armedAway[partitionIndex] = armedStatus;
  armed[partitionIndex] = armedStatus;

  if (armed[partitionIndex] != previousArmed[partitionIndex])
  {
    previousArmed[partitionIndex] = armed[partitionIndex];
    armedChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}

void dscKeybusInterface::processPanelAccessCode(byte partitionIndex, byte dscCode, bool accessCodeIncrease)
{
  if (accessCodeIncrease)
  {
    if (dscCode >= 35)
      dscCode += 5;
  }
  else
  {
    if (dscCode >= 40)
      dscCode += 3;
  }

  accessCode[partitionIndex] = dscCode;
  if (accessCode[partitionIndex] != previousAccessCode[partitionIndex])
  {
    previousAccessCode[partitionIndex] = accessCode[partitionIndex];
    accessCodeChanged[partitionIndex] = true;
    if (!pauseStatus)
      statusChanged = true;
  }
}
