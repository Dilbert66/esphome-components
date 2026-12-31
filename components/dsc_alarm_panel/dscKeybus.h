/*
    DSC Keybus Interface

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

//#define DISABLE_EXPANDER  //disable zone virtual zone expander functionality

//#define SERIALDEBUGCOMMANDS  //enable to use verbose debug cmd decoding  to serial port
#ifndef dscKeybus_h
#define dscKeybus_h

#if defined(USE_ESP_IDF) || defined(ESP32)
#ifndef ESP32
#define ESP32
#endif
#include <cstring>
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include <esp_attr.h>
#include <stdio.h>
#include <cstdlib>
#include <string>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#endif

#if defined(USE_ESP_IDF)
typedef uint8_t byte;
typedef char __FlashStringHelper;

#define HIGH 1
#define LOW 0

#define bitRead(value, bit) (((value) >> (bit)) & 0x01)
#define bitSet(value, bit) ((value) |= (1UL << (bit)))
#define bitClear(value, bit) ((value) &= ~(1UL << (bit)))
#define bitToggle(value, bit) ((value) ^= (1UL << (bit)))
#define bitWrite(value, bit, bitvalue) ((bitvalue) ? bitSet(value, bit) : bitClear(value, bit))

#define printf_P(fmt, ...) printf(fmt, ##__VA_ARGS__)
#define strcat_P(fmt, ...) strcat(fmt, ##__VA_ARGS__)

#define PSTR(s) ((const char *)(s))
#define FPSTR(pstr_pointer) (reinterpret_cast<const __FlashStringHelper *>(pstr_pointer))
#define F(string_literal) (FPSTR(PSTR(string_literal)))
#endif

#if !defined(ARDUINO_MQTT)
#include "esphome/core/defines.h"
#endif

#if defined(ESP8266)
#define INPUT_OUTPUT_OPEN_DRAIN 99
#endif

#if defined(ESP32)
const byte dscPartitions = 8;
const byte dscZones = 8;
const byte dscBufferSize = 50;
const byte dscReadSize = 16;
#else
const byte dscPartitions = 4;
const byte dscZones = 8;
const byte dscBufferSize = 50;
const byte dscReadSize = 16;
#endif

#if defined(ESP32)
const byte maxModules = 4;
const byte writeQueueSize = 64; //zone pending update queue
#else
const byte maxModules = 4;
const byte writeQueueSize = 64; //zone pending update queue
#endif

#if !defined(DRAM_ATTR)
#define DRAM_ATTR
#endif
const DRAM_ATTR byte partitionToBits[] = {0, 9, 17, 57, 65, 9, 17, 57, 65}; // in RAM: used by the interrupts

const byte moduleQueueSize = 16;               // zone changes per emulated expander, holds one less
const byte moduleRequestMax = 10;              // stop asking the panel to fetch a zone change after this many times
const unsigned long moduleRequestTime = 1000;  // ms before asking again

struct zoneMaskType
{
  byte idx;
  byte mask;
};

struct moduleType
{
  byte address;
  byte fields[4];
  byte faultBuffer[5];
  byte zoneStatusMask;
  byte zoneStatusByte;
  // Zone changes that the panel did not fetch yet, in the format of faultBuffer. setZoneFault() adds at changeIn,
  // the interrupt sends from changeOut.
  byte changes[moduleQueueSize][5];
  byte changeChannels[moduleQueueSize]; // the first byte of its channels: 0 or 2, or 0xFF for all channels
  volatile byte changeIn, changeOut;
  volatile byte requests;              // times that we asked the panel to fetch the next change
  volatile unsigned long requestTime;
};

struct pgmBufferType
{
  char data[32];
  byte len;
  byte idx;
  int partition;
  bool dataPending;
  bool sendhash;
};

//start new command handling
struct writeQueueType
{
  char data[6];
  byte len;
  bool alarm;
  byte writeBit;
  byte partition;
};

// Circular buffer: write() adds at inIdx, the interrupt sends from outIdx
struct writeQueueBuffer
{
  writeQueueType items[writeQueueSize];
  volatile byte outIdx, inIdx;
};

// Partitions 5-8 have their own queue. They are only sent with a command that not every panel has, and would
// otherwise hold up the keys of the other partitions.
const byte writeQueueCount = dscPartitions > 4 ? 2 : 1;

//end command handling

// Exit delay target states
#define DSC_EXIT_STAY 1
#define DSC_EXIT_AWAY 2
#define DSC_EXIT_NO_ENTRY_DELAY 3

// Panel commands, in panelData[0]
constexpr byte DSC_CMD_STATUS = 0x05;             // Panel status, partitions 1-4
constexpr byte DSC_CMD_STATUS_PROG_P1 = 0x0A;     // Status in programming, partition 1
constexpr byte DSC_CMD_STATUS_PROG_P2 = 0x0F;     // Status in programming, partition 2
constexpr byte DSC_CMD_MODULE_SUPERVISION = 0x11; // Module supervision query
constexpr byte DSC_CMD_PANEL_CONFIG = 0x16;       // Panel configuration
constexpr byte DSC_CMD_STATUS_P5_8 = 0x1B;        // Panel status, partitions 5-8
constexpr byte DSC_CMD_ZONES_1_8 = 0x27;          // Status and zones 1-8
constexpr byte DSC_CMD_EXPANDER_1_QUERY = 0x28;   // Zone expander 1 query (address 9)
constexpr byte DSC_CMD_ZONES_9_16 = 0x2D;         // Status and zones 9-16
constexpr byte DSC_CMD_EXPANDER_2_QUERY = 0x33;   // Zone expander 2 query (address 10)
constexpr byte DSC_CMD_ZONES_17_24 = 0x34;        // Status and zones 17-24
constexpr byte DSC_CMD_EXPANDER_3_QUERY = 0x39;   // Zone expander 3 query (address 11)
constexpr byte DSC_CMD_ZONES_25_32 = 0x3E;        // Status and zones 25-32
constexpr byte DSC_CMD_LCD_DISPLAY = 0x6E;        // LCD keypad display, used to read a program field
constexpr byte DSC_CMD_LCD_DATA_QUERY = 0x70;     // LCD keypad data query
constexpr byte DSC_CMD_PGM_OUTPUTS = 0x87;        // PGM outputs
constexpr byte DSC_CMD_EVENT_P1_2 = 0xA5;         // Date, time and system events, partitions 1-2
constexpr byte DSC_CMD_DATE_TIME_QUERY = 0xD0;    // The panel is ready for a new date and time
constexpr byte DSC_CMD_KEYPAD_ZONE_QUERY = 0xD5;  // Keypad zone query
constexpr byte DSC_CMD_EXTENDED = 0xE6;           // Extended status, the subcommand is in byte 2
constexpr byte DSC_CMD_EVENT_P1_8 = 0xEB;         // Date, time and system events, partitions 1-8

// Subcommands of DSC_CMD_EXTENDED, in panelData[2]
constexpr byte DSC_SUB_STATUS_P5_8 = 0x03;      // Status in alarm/programming, partitions 5-8
constexpr byte DSC_SUB_EXPANDER_4_QUERY = 0x08; // Zone expander 4 query (address 12)
constexpr byte DSC_SUB_ZONES_33_40 = 0x09;
constexpr byte DSC_SUB_EXPANDER_5_QUERY = 0x0A; // Zone expander 5 query (address 13)
constexpr byte DSC_SUB_ZONES_41_48 = 0x0B;
constexpr byte DSC_SUB_EXPANDER_6_QUERY = 0x0C; // Zone expander 6 query (address 14)
constexpr byte DSC_SUB_ZONES_49_56 = 0x0D;
constexpr byte DSC_SUB_EXPANDER_7_QUERY = 0x0E; // Zone expander 7 query (address 16)
constexpr byte DSC_SUB_ZONES_57_64 = 0x0F;
constexpr byte DSC_SUB_PANEL_STATUS = 0x1A;   // Panel status, with the AC power trouble
constexpr byte DSC_SUB_STATUS_PROG_P1 = 0x20; // Status in programming, partition 1, zone lights 33-64
constexpr byte DSC_SUB_STATUS_PROG_P2 = 0x21; // Status in programming, partition 2

// Partition status messages, in status[]
constexpr byte DSC_MSG_READY = 0x01;                // Partition ready
constexpr byte DSC_MSG_STAY_AWAY_ZONES_OPEN = 0x02; // Stay/away zones open
constexpr byte DSC_MSG_ZONES_OPEN = 0x03;           // Zones open
constexpr byte DSC_MSG_ARMED_STAY = 0x04;
constexpr byte DSC_MSG_ARMED_AWAY = 0x05;
constexpr byte DSC_MSG_ARMED_STAY_NO_ENTRY_DELAY = 0x06;
constexpr byte DSC_MSG_EXIT_DELAY = 0x08;            // Exit delay in progress
constexpr byte DSC_MSG_ARMING_NO_ENTRY_DELAY = 0x09; // Arming with no entry delay
constexpr byte DSC_MSG_ENTRY_DELAY = 0x0C;           // Entry delay in progress
constexpr byte DSC_MSG_ALARM = 0x11;                 // Partition in alarm
constexpr byte DSC_MSG_FIRST_INTERMITTENT = 0x12;    // The fire light is only valid below this one
constexpr byte DSC_MSG_ARMING_BYPASSED_ZONES = 0x15; // Arming with bypassed zones
constexpr byte DSC_MSG_ARMED_AWAY_NO_ENTRY_DELAY = 0x16;
constexpr byte DSC_MSG_DISARMED_ALARM_MEMORY = 0x3D; // Disarmed, with an alarm in memory
constexpr byte DSC_MSG_DISARMED = 0x3E;              // Partition disarmed
constexpr byte DSC_MSG_INVALID_ACCESS_CODE = 0x8F;
constexpr byte DSC_MSG_FUNCTION_MENU = 0x9E; // Enter * function code
constexpr byte DSC_MSG_ENTER_ACCESS_CODE = 0x9F;
constexpr byte DSC_MSG_FUNCTION_MENU_ARMED = 0xB8; // Enter * function code, while armed
constexpr byte DSC_MSG_PARTITION_DISABLED = 0xC7;

// Key codes that a keypad sends to the panel
constexpr byte DSC_KEY_0 = 0x00;
constexpr byte DSC_KEY_1 = 0x05;
constexpr byte DSC_KEY_2 = 0x0A;
constexpr byte DSC_KEY_3 = 0x0F;
constexpr byte DSC_KEY_4 = 0x11;
constexpr byte DSC_KEY_5 = 0x16;
constexpr byte DSC_KEY_6 = 0x1B;
constexpr byte DSC_KEY_7 = 0x1C;
constexpr byte DSC_KEY_8 = 0x22;
constexpr byte DSC_KEY_9 = 0x27;
constexpr byte DSC_KEY_STAR = 0x28;
constexpr byte DSC_KEY_POUND = 0x2D;
constexpr byte DSC_KEY_OUTPUT_3 = 0x70;       // Command output 3
constexpr byte DSC_KEY_EVENT_BUFFER = 0x82;   // Enter event buffer
constexpr byte DSC_KEY_RIGHT = 0x87;          // Event buffer right arrow
constexpr byte DSC_KEY_LEFT = 0x88;           // Event buffer left arrow
constexpr byte DSC_KEY_LCD_DATA = 0xA5;       // LCD keypad data request
constexpr byte DSC_KEY_LCD_SEND = 0xAA;       // LCD keypad data to send
constexpr byte DSC_KEY_STAY = 0xAF;           // Arm stay
constexpr byte DSC_KEY_AWAY = 0xB1;           // Arm away
constexpr byte DSC_KEY_NO_ENTRY_DELAY = 0xB6; // Arm with no entry delay (night arm)
constexpr byte DSC_KEY_CHIME = 0xBB;          // Door chime
constexpr byte DSC_KEY_FIRE = 0xBB;           // Keypad fire alarm, sent as an alarm key
constexpr byte DSC_KEY_OUTPUT_1 = 0xD5;       // Command output 1
constexpr byte DSC_KEY_RESET = 0xDA;          // Reset
constexpr byte DSC_KEY_OUTPUT_2 = 0xDA;       // Command output 2
constexpr byte DSC_KEY_AUX = 0xDD;            // Keypad auxiliary alarm, sent as an alarm key
constexpr byte DSC_KEY_EXIT = 0xE1;           // Exit
constexpr byte DSC_KEY_OUTPUT_4 = 0xEC;       // Command output 4
constexpr byte DSC_KEY_PANIC = 0xEE;          // Keypad panic alarm, sent as an alarm key
constexpr byte DSC_KEY_PLACEHOLDER = 0xF7;    // Placeholder character during text editing

// Events in status group 0
constexpr byte DSC_EVT0_ZONE_ALARM_FIRST = 0x09; // Zone alarm, zones 1-32
constexpr byte DSC_EVT0_ZONE_ALARM_LAST = 0x28;
constexpr byte DSC_EVT0_ZONE_RESTORED_FIRST = 0x29; // Zone alarm restored, zones 1-32
constexpr byte DSC_EVT0_ZONE_RESTORED_LAST = 0x48;
constexpr byte DSC_EVT0_DISARMED_ALARM_MEMORY = 0x4A; // Disarmed after an alarm in memory
constexpr byte DSC_EVT0_RECENT_CLOSING_ALARM = 0x4B;
constexpr byte DSC_EVT0_KEYPAD_FIRE = 0x4E;
constexpr byte DSC_EVT0_KEYPAD_AUX = 0x4F;
constexpr byte DSC_EVT0_KEYPAD_PANIC = 0x50;
constexpr byte DSC_EVT0_DISARMED_CODE_FIRST = 0xC0; // Disarmed by access codes 1-34, 40-42
constexpr byte DSC_EVT0_DISARMED_CODE_LAST = 0xE4;
constexpr byte DSC_EVT0_DISARMED_SPECIAL = 0xE6; // Disarmed by keyswitch, wireless key or DLS
constexpr byte DSC_EVT0_BATTERY_TROUBLE = 0xE7;
constexpr byte DSC_EVT0_POWER_FAILURE = 0xE8;
constexpr byte DSC_EVT0_BATTERY_RESTORED = 0xEF;
constexpr byte DSC_EVT0_POWER_RESTORED = 0xF0;

// Events in status group 1
constexpr byte DSC_EVT1_NO_ENTRY_DELAY_OFF = 0xD2;

// Events in status group 2
constexpr byte DSC_EVT2_ACTIVATE_STAY_AWAY_ZONES = 0x99;
constexpr byte DSC_EVT2_ARMED_STAY = 0x9A;
constexpr byte DSC_EVT2_ARMED_AWAY = 0x9B;
constexpr byte DSC_EVT2_ARMED_NO_ENTRY_DELAY = 0x9C;

class dscKeybusInterface
{

public:
#if defined(USE_ESP_IDF) || defined(ESP32)
  // The interrupts use these. Arduino's own versions are in flash, so they can't run while the flash is being written.
  unsigned long IRAM_ATTR millis() { return esp_timer_get_time() / 1000; }

  unsigned long IRAM_ATTR micros() { return esp_timer_get_time(); }

#endif
  // Initializes writes as disabled by default
  dscKeybusInterface(byte setClockPin, byte setReadPin, byte setWritePin = 255, bool setInvertWrite = true);

  // Interface control
  void begin(byte setClockPin = 0, byte setReadPin = 0, byte setWritePin = 255,
             bool setInvertWrite = true); // Initializes the stream output to Serial by default
  bool loop();                            // Returns true if valid panel data is available
  void stop();                            // Disables the clock hardware interrupt and data timer interrupt
  void resetStatus(); // Resets the state of all status components as changed for sketches to get the current status

  // Writes a single key to queue
  void write(const char receivedKey, int partition = -1);

  // Writes multiple keys from a char array to the queue

  void write(const char *receivedKeys, int partition = -1);

  // Write control
  byte currentDefaultPartition; // Set to a partition number for virtual keypad
  bool writeReady;              // True if the library is ready to write a key

  // Prints output to the stream interface set in begin()
  void printPanelBinary(bool printSpaces = true);  // Includes spaces between bytes by default
  void printPanelCommand();                        // Prints the panel command as hex
  void printPanelMessage();                        // Prints the decoded panel message
  void printModuleBinary(bool printSpaces = true); // Includes spaces between bytes by default
  void printModuleMessage();                       // Prints the decoded keypad or module message

  // These can be configured in the sketch setup() before begin()
  bool hideKeypadDigits;  // Controls if keypad digits are hidden for publicly posted logs (default: false)
  bool processModuleData; // Controls if keypad and module data is processed and displayed (default: false)
  bool
      displayTrailingBits; // Controls if bits read as the clock is reset are displayed, appears to be spurious data (default: false)

  // Panel time
  bool timestampChanged; // True after the panel sends a timestamped message
  byte hour, minute, day, month;
  int year;

  // Sets panel time, the year can be sent as either 2 or 4 digits, returns true if the panel is ready to set the time
  bool setTime(unsigned int year, byte month, byte day, byte hour, byte minute, const char *accessCode,
               byte timePartition = 1);

  // Status tracking
  bool statusChanged; // True after any status change
  bool pauseStatus;   // Prevent status from showing as changed, set in sketch to control when to update status
  bool keybusConnected, keybusChanged; // True if data is detected on the Keybus
  byte accessCode[dscPartitions];
  bool accessCodeChanged[dscPartitions];
  bool accessCodePrompt; // True if the panel is requesting an access code
  bool decimalInput;     // True if the panel is requesting 3 digit input (for 0x6E readout)
  bool trouble, troubleChanged;
  bool powerTrouble, powerChanged;
  bool batteryTrouble, batteryChanged;
  bool keypadFireAlarm, keypadAuxAlarm, keypadPanicAlarm;
  bool ready[dscPartitions], readyChanged[dscPartitions];
  bool disabled[dscPartitions], disabledChanged[dscPartitions];
  bool armed[dscPartitions], armedAway[dscPartitions], armedStay[dscPartitions];
  bool noEntryDelay[dscPartitions], armedChanged[dscPartitions];
  bool alarm[dscPartitions], alarmChanged[dscPartitions];
  bool exitDelay[dscPartitions], exitDelayChanged[dscPartitions];
  byte exitState[dscPartitions], exitStateChanged[dscPartitions];
  bool entryDelay[dscPartitions], entryDelayChanged[dscPartitions];
  bool fire[dscPartitions], fireChanged[dscPartitions];
  bool openZonesStatusChanged;
  byte openZones[dscZones],
      openZonesChanged[dscZones]; // Zone status is stored in an array using 1 bit per zone, up to 64 zones
  bool alarmZonesStatusChanged;
  byte alarmZones[dscZones],
      alarmZonesChanged[dscZones]; // Zone alarm status is stored in an array using 1 bit per zone, up to 64 zones
  bool pgmOutputsStatusChanged;
  byte pgmOutputs[2], pgmOutputsChanged[2];
  byte panelVersion;
  bool writeAccessCode[dscPartitions];

  /* panelData[] and moduleData[] store panel and keypad/module data in an array: command [0], stop bit by itself [1],
     * followed by the remaining data.  These can be accessed directly in the sketch to get data that is not already
     * tracked in the library.  See dscKeybusPrintData.cpp for the currently known DSC commands and data.
     *
     * panelData[] example:
     *   Byte 0     Byte 2   Byte 3   Byte 4   Byte 5
     *   00000101 0 10000001 00000001 10010001 11000111 [0x05] Partition 1: Ready Backlight - Partition ready | Partition 2: disabled
     *            ^ Byte 1 (stop bit)
     */
  byte panelData[dscReadSize];
  volatile byte moduleData[dscReadSize];

  // status[] and lights[] store the current status message and LED state for each partition.  These can be accessed
  // directly in the sketch to get data that is not already tracked in the library.  See printPanelMessages() and
  // printPanelLights() in dscKeybusPrintData.cpp to see how this data translates to the status message and LED status.
  byte status[dscPartitions];
  byte lights[dscPartitions];

  // Process keypad and module data, returns true if data is available
  bool handleModule();

  // True if dscBufferSize needs to be increased
  volatile bool bufferOverflow;

  // Deprecated
  bool processRedundantData; // Controls if repeated periodic commands are processed and displayed (default: false)
  volatile byte moduleCmd, moduleSubCmd;

  //start expander
  void setZoneFault(byte zone, bool fault);
  void setDateTime(unsigned int year, byte month, byte day, byte hour, byte minute);
  void setLCDReceive(byte len, byte partition = 0);
  void setLCDSend(byte partition = 0, bool sendhash = false);
  void addModule(byte address); //add zone expanders
  void updateModules();
  void addRelayModule();
  void clearZoneRanges();
  bool enableModuleSupervision;
  byte maxZones;
  //end expander
  volatile pgmBufferType pgmBuffer;
  bool keybusVersion1;
  bool validCRC();
  byte panelBitCount, panelByteCount;

  void dscClockInterrupt();

  // Timer interrupt function to capture data - declared as public for use by AVR Timer1
  void dscDataInterrupt();

  bool firstrun;
  bool running;
  bool pendingD0, pending70, pending6E;

private:
#ifdef ESP32
  void pinModeEsp32(gpio_num_t pin, gpio_mode_t mode, bool enablePullup = false);
#endif

#if defined(ESP8266)
  void pinMode8266(uint8_t pin, uint8_t mode);
#endif

  void processPanelStatus();
  void processTroubleStatus();
  void processPartitionStatus(byte partitionIndex, byte statusLights, byte message);
  void processDisabledStatus(byte partitionIndex, bool status);
  void processFireStatus(byte partitionIndex, bool status);
  void processPartitionMessage(byte partitionIndex, byte message);
  void processMessageReady(byte partitionIndex);
  void processMessageZonesOpen(byte partitionIndex);
  void processMessageArmed(byte partitionIndex, bool stay);
  void processMessageArmedNoEntryDelay(byte partitionIndex, bool stay);
  void processMessageExitDelay(byte partitionIndex);
  void processMessageDisarmed(byte partitionIndex, bool isReady);
  void processMessageEnterAccessCode(byte partitionIndex);
  void processPanelStatus0(byte partition, byte panelByte);
  void processPanelStatus1(byte partition, byte panelByte);
  void processPanelStatus2(byte partition, byte panelByte);
  void processPanelStatus4(byte partition, byte panelByte);
  void processPanelStatus5(byte partition, byte panelByte);
  void processPanel_0x16();
  void processPanel_0x27();
  void processPanel_0x2D();
  void processPanel_0x34();
  void processPanel_0x3E();
  void processPanel_0x6E();
  void processPanel_0x87();
  void processPanel_0xA5();
  void processPanel_0xE6();
  void processPanel_0xE6_0x09();
  void processPanel_0xE6_0x0B();
  void processPanel_0xE6_0x0D();
  void processPanel_0xE6_0x0F();
  void processPanel_0xE6_0x1A();
  void processPanel_0xEB();
  void processReadyStatus(byte partitionIndex, bool status);
  void processAlarmStatus(byte partitionIndex, bool status);
  void processExitDelayStatus(byte partitionIndex, bool status);
  void processEntryDelayStatus(byte partitionIndex, bool status);
  void processNoEntryDelayStatus(byte partitionIndex, bool status);
  void processZoneStatus(byte zonesByte, byte panelByte);
  void processTime(byte panelByte);
  void processAlarmZones(byte panelByte, byte startByte, byte zoneCountOffset, byte writeValue);
  void processAlarmZonesStatus(byte zonesByte, byte zoneCount, byte writeValue);
  void processArmed(byte partitionIndex, bool armedStatus);
  void processPanelAccessCode(byte partitionIndex, byte dscCode, bool accessCodeIncrease = true);
#ifdef SERIALDEBUGCOMMANDS
  void printPanelPartitionStatus(byte startPartition, byte startByte, byte endByte);
  void printPanelStatus0(byte panelByte);
  void printPanelStatus1(byte panelByte);
  void printPanelStatus2(byte panelByte);
  void printPanelStatus3(byte panelByte);
  void printPanelStatus4(byte panelByte);
  void printPanelStatus5(byte panelByte);
  void printPanelStatus14(byte panelByte);
  void printPanelStatus16(byte panelByte);
  void printPanelStatus17(byte panelByte);
  void printPanelStatus18(byte panelByte);
  void printPanelStatus1B(byte panelByte);

  void printPanelMessages(byte panelByte);
  void printPanelLights(byte panelByte, bool printMessage = true);
  void printPanelTime(byte panelByte);
  void printPanelBeeps(byte panelByte);
  void printPanelTone(byte panelByte);
  void printPanelBuzzer(byte panelByte);
  bool printPanelZones(byte inputByte, byte startZone);
  void printPanelAccessCode(byte dscCode, bool accessCodeIncrease = true);
  void printPanelBitNumbers(byte panelByte, byte startNumber, byte startBit = 0, byte stopBit = 7,
                            bool printNone = true);
  void printNumberSpace(byte number);
  void printNumberOffset(byte panelByte, int numberOffset);
  void printUnknownData();
  void printPartition();
  void printStatusLights();
  void printStatusLightsFlashing();
  void printZoneLights(bool lowerRange = true);
  void printPanel_0x05();
  void printPanel_0x0A_0F();
  void printPanel_0x11();
  void printPanel_0x16();
  void printPanel_0x1B();
  void printPanel_0x1C();
  void printPanel_0x22_28_33_39();
  void printPanel_0x27();
  void printPanel_0x2D();
  void printPanel_0x34();
  void printPanel_0x3E();
  void printPanel_0x41();
  void printPanel_0x4C();
  void printPanel_0x57();
  void printPanel_0x58();
  void printPanel_0x5D_63();
  void printPanel_0x64();
  void printPanel_0x69();
  void printPanel_0x6E();
  void printPanel_0x70();
  void printPanel_0x75();
  void printPanel_0x7A();
  void printPanel_0x7F();
  void printPanel_0x82();
  void printPanel_0x87();
  void printPanel_0x8D();
  void printPanel_0x94();
  void printPanel_0x9E();
  void printPanel_0xA5();
  void printPanel_0xAA();
  void printPanel_0xB1();
  void printPanel_0xBB();
  void printPanel_0xC3();
  void printPanel_0xCE();
  void printPanel_0xD5();
  void printPanel_0xE6();
  void printPanel_0xE6_0x01_06_20_21();
  void printPanel_0xE6_0x08_0A_0C_0E();
  void printPanel_0xE6_0x09();
  void printPanel_0xE6_0x0B();
  void printPanel_0xE6_0x0D();
  void printPanel_0xE6_0x0F();
  void printPanel_0xE6_0x17();
  void printPanel_0xE6_0x18();
  void printPanel_0xE6_0x19();
  void printPanel_0xE6_0x1A();
  void printPanel_0xE6_0x1D();
  void printPanel_0xE6_0x1F();
  void printPanel_0xE6_0x2B();
  void printPanel_0xE6_0x2C();
  void printPanel_0xE6_0x41();
  void printPanel_0xEB();
  void printPanel_0xEC();

  void printModule_0xBB();
  void printModule_0xDD();
  void printModule_0xEE();
  void printModule_Status();
  void printModule_0x11();
  void printModule_0x41();
  void printModule_0x4C();
  void printModule_0x57();
  void printModule_0x58();
  void printModule_0x70();
  void printModule_0x94();
  void printModule_0xD5();
  bool printModule_Keys();
  void printModule_KeyCodes(byte keyByte);
  void printModule_Expander();
  bool printModuleSlots(byte startCount, byte startByte, byte endByte, byte startMask, byte endMask, byte bitShift,
                        byte matchValue, bool reverse = false);
#endif

  bool redundantPanelData(byte previousCmd[], volatile byte currentCmd[], byte checkedBytes = dscReadSize);
#if defined(ESP32)
  gptimer_handle_t gptimer;
  portMUX_TYPE timer1Mux;
#endif

  bool queryResponse;
  bool previousTrouble;
  bool previousKeybus;
  bool previousPower;
  bool previousDisabled[dscPartitions];
  byte previousAccessCode[dscPartitions];
  byte previousLights[dscPartitions], previousStatus[dscPartitions];
  bool previousReady[dscPartitions];
  bool previousExitDelay[dscPartitions], previousEntryDelay[dscPartitions];
  byte previousExitState[dscPartitions];
  bool previousArmed[dscPartitions], previousArmedStay[dscPartitions], previousNoEntryDelay[dscPartitions];
  bool previousAlarm[dscPartitions];
  bool previousFire[dscPartitions];
  byte previousOpenZones[dscZones];
  byte previousPgmOutputs[2];

  byte dscClockPin;
  byte dscReadPin;
  byte dscWritePin;
  bool invertWrite;
  bool virtualKeypad;
  char writeKey;

  volatile bool writeAlarm;
  volatile bool moduleDataDetected, moduleDataCaptured;
  volatile unsigned long keybusTime;
  volatile byte panelBufferLength;
  volatile byte panelBuffer[dscBufferSize][dscReadSize];
  volatile byte panelBufferBitCount[dscBufferSize], panelBufferByteCount[dscBufferSize];
  volatile byte moduleBitCount, moduleByteCount;

  volatile byte isrPanelData[dscReadSize], isrPanelBitTotal, isrPanelBitCount, isrPanelByteCount;
  volatile byte isrModuleData[dscReadSize];

  //start expander

  const byte zoneOpen = 3;   //fault
  const byte zoneClosed = 2; // Normal
  byte moduleIdx;
  void prepareModuleResponse(byte cmd, int bit);
  void addModuleChange(moduleType &module, const byte *change, byte channels);
  bool requestModuleUpdate();
  bool moduleRequestSent; // the last write on a status command was a request of requestModuleUpdate()
  byte moduleRequest[6];
  void removeModule(byte address);
  void setSupervisorySlot(byte slot, bool set);
  zoneMaskType getUpdateMask(byte address);
  byte maxFields05;
  byte maxFields11;
  moduleType modules[maxModules];
  byte moduleSlots[6];

  void processCmd70();
  unsigned int dec2bcd(unsigned int);
  //end expander

  //start new command handling
  volatile byte writePartition;
  byte *writeBuffer;
  byte cmdD0buffer[6];

  void processPendingResponses(byte cmd);
  void processPendingResponses_0xE6(byte cmd);
  void processPendingQueue(byte cmd);
  void updateWriteBuffer(byte *src, int bit = 9, byte partition = -1, int len = 1, bool alarm = false);
  byte writeDataBit;
  volatile byte writeBufferLength, writeBufferIdx;
  volatile bool writeDataPending;
  volatile bool writeStart;                      // True while the bits of writeBuffer are being sent
  writeQueueBuffer writeQueues[writeQueueCount]; // [0]: partitions 1-4, [1]: partitions 5-8
  bool writeCharsToQueue(byte *keys, byte partition = 1, byte len = 1, bool alarm = false); // for the interrupts
  bool queueWrite(byte *keys, byte partition = 1, byte len = 1, bool alarm = false);        // for all other code
  void lockInterrupts();
  void unlockInterrupts();
  bool queueHasRoom(size_t keys, int partition);
  bool canSendKeys();
  void clearPendingKeys();
  //end new command handling
};
#endif // dscKeybus_h
