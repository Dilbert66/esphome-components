// for project documentation visit https://github.com/Dilbert66/esphome-dsckeybus

#pragma once

#include "esphome/core/defines.h"
#include "esphome/core/component.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/version.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include <string.h>

#if defined(USE_MQTT)
#include "esphome/components/mqtt/mqtt_client.h"
#endif

#if defined(USE_API) || defined(USE_API_CUSTOM_SERVICES)
#include "esphome/components/api/custom_api_device.h"
#endif

#if defined(USE_TIME)
#include "esphome/components/time/real_time_clock.h"
#endif

#if defined(USE_MQTT)
#define ESPHOME_MQTT
#endif

#ifdef ESP32
#define dscClockPinDefault 22 // esp32: GPIO22
#define dscReadPinDefault 21  // esp32: GPIO21
#define dscWritePinDefault 18 // esp32: GPIO18

#else

#define dscClockPinDefault 5  // esp8266: GPIO5
#define dscReadPinDefault 4   // esp8266: GPIO4
#define dscWritePinDefault 15 // esp8266: GPIO15

#endif

#define maxZonesDefault 32 // set to 64 if your system supports it
#define maxRelays 8
#include "dscKeybusInterface.h"
#include "Regexp.h"
#include <cstring> //esp-idf

extern dscKeybusInterface dsc;
extern bool forceDisconnect;
extern void disconnectKeybus();

namespace esphome
{
namespace alarm_panel
{

#if defined(ESPHOME_MQTT)
extern std::function<void(const std::string &, JsonObject)> mqtt_callback;
const char setalarmcommandtopic[] PROGMEM = "/alarm/set";
#endif

struct cmdCountType
{
  byte lbcount = 0;
  byte bcount = 0;
  byte ccount = 0;
  byte ecount = 0;
};

// ---- Texts of the emulated LCD keypad ----

// * menu. Item 8 is empty and gets skipped, item 10 is sent to the panel as 0.
const char mm0[] PROGMEM = "Press # to exit";
const char mm1[] PROGMEM = "Zone Bypass";
const char mm2[] PROGMEM = "System Troubles";
const char mm3[] PROGMEM = "Alarm Memory";
const char mm4[] PROGMEM = "Door Chime";
const char mm5[] PROGMEM = "Access Codes";
const char mm6[] PROGMEM = "User Functions";
const char mm7[] PROGMEM = "Output Contact";
const char mm8[] PROGMEM = " ";
const char mm9[] PROGMEM = "No-Entry Arm";
const char mm10[] PROGMEM = "Quick Arming";

// *7 command output menu
const char om0[] PROGMEM = "Press # to exit";
const char om1[] PROGMEM = "O/P 1";
const char om2[] PROGMEM = "O/P 2";

// *2 trouble menu, with the key that opens each item. The items marked with * have a submenu.
const char tm0[] PROGMEM = "Press # to exit";
const char tm1[] PROGMEM = "1 Service Req *";
const char tm2[] PROGMEM = "2 AC Failure";
const char tm3[] PROGMEM = "3 Tel Line Trbl";
const char tm4[] PROGMEM = "4 Comm Failure";
const char tm5[] PROGMEM = "5 Zone Fault *";
const char tm6[] PROGMEM = "6 Zone Tamper *";
const char tm7[] PROGMEM = "7 Low Battery *";
const char tm8[] PROGMEM = "8 System Time";

// *2 1 service required menu
const char sm0[] PROGMEM = "Press # to exit";
const char sm1[] PROGMEM = "Low Battery";
const char sm2[] PROGMEM = "Bell Circuit";
const char sm3[] PROGMEM = "System Trouble";
const char sm4[] PROGMEM = "System Tamper";
const char sm5[] PROGMEM = "Mod Supervision";
const char sm6[] PROGMEM = "RF Jam detected";
const char sm7[] PROGMEM = "PC5204 Low Battery";
const char sm8[] PROGMEM = "PC5204 AC Fail";

// *6 user menu
const char um0[] PROGMEM = "Press # to exit";
const char um1[] PROGMEM = "Time and Date";
const char um2[] PROGMEM = "Auto Arm/Disarm";
const char um3[] PROGMEM = "Auto Arm Time";
const char um4[] PROGMEM = "System Test";
const char um5[] PROGMEM = "System Serv/DLS";
const char um6[] PROGMEM = "Event Buffer";

// Pages of the status menu. A colon separates the two lines.
const char am0[] PROGMEM = " ";
const char am1[] PROGMEM = " ";
const char am2[] PROGMEM = "System Trouble:(*2) to view";
const char am3[] PROGMEM = "Bypass Active:(*1) to view";
const char am4[] PROGMEM = "Alarm Memory:(*3) to view";
const char am5[] PROGMEM = "Open Zones:Scroll to view <>";

// Default status page: ready, not ready
const char ml0[] PROGMEM = "System is Ready:Ready to Arm <>";
const char ml1[] PROGMEM = "Secure System:Before Arming <>";

// ---- Partition states, in the terms of the Home Assistant alarm panel ----
const char STATUS_EXIT[] PROGMEM = "arming";
const char STATUS_ENTRY[] PROGMEM = "pending";
const char STATUS_ARM[] PROGMEM = "armed_away";
const char STATUS_STAY[] PROGMEM = "armed_home";
const char STATUS_NIGHT[] PROGMEM = "armed_night";
const char STATUS_ONLINE[] PROGMEM = "online";
const char STATUS_OFFLINE[] PROGMEM = "offline";
const char STATUS_TRIGGERED[] PROGMEM = "triggered";
const char STATUS_READY[] PROGMEM = "ready";
const char STATUS_DISARMED[] PROGMEM = "disarmed";
const char STATUS_NOT_READY[] PROGMEM =
    "not_ready"; // ha alarm panel likes to see "unavailable" instead of not_ready when the system can't be armed

// ---- Menus: the texts above in the order of their item numbers ----
const char *const mainMenu[] PROGMEM = {mm0, mm1, mm2, mm3, mm4, mm5, mm6, mm7, mm8, mm9, mm10};
#define mmsize 11

const char *const outputMenu[] PROGMEM = {om0, om1, om2};
#define omsize 3

const char *const troubleMenu[] PROGMEM = {tm0, tm1, tm2, tm3, tm4, tm5, tm6, tm7, tm8};
#define tmsize 9
const char *const serviceMenu[] PROGMEM = {sm0, sm1, sm2, sm3, sm4, sm5, sm6, sm7, sm8};
#define smsize 9

const char *const userMenu[] PROGMEM = {um0, um1, um2, um3, um4, um5, um6};
#define umsize 7

const char *const statusMenu[] PROGMEM = {am0, am1, am2, am3, am4, am5};
#define amsize 6

const char *const statusMenuLabels[] PROGMEM = {ml0, ml1};

#define mlsize 2

// Sensor type ids. They have to match the ids given to the sensors in the yaml.
//
// Binary sensors. ac and bat have no suffix. The others have the partition number as a suffix, like "rdy_1",
// and tr exists both with and without it.
#define TRSTATUS "tr"
#define BATSTATUS "bat"
#define ACSTATUS "ac"
#define RDYSTATUS "rdy"
#define ARMSTATUS "arm"
#define ALARMSTATUS "al"
#define FIRE "fa"
#define CHIMESTATUS "chm"

// Text sensors without a suffix
#define SYSTEMSTATUS "ss"
#define ZONESTATUS "zs"
#define TROUBLE "tr_msg"
#define EVENT "evt"

// Text sensors with the partition number as a suffix, like "ln1_1"
#define PARTITIONSTATUS "ps"
#define PARTITIONMSG "msg"
#define LINE1 "ln1"
#define LINE2 "ln2"
#define BEEP "bp"
#define ZONEALARM "za"
#define USER "user"

// Binary sensors followed directly by a number, like "z1"
#define RELAY "r"
#define ZONE "z"

// Partition state that turns the alarm sensor (ALARMSTATUS) on. Same text as STATUS_TRIGGERED.
#define TRIGGERED "triggered"

// The base class depends on which ESPHome components are in use.
#if !defined(USE_API)

#if defined(USE_TIME)
class DSCkeybushome : public time::RealTimeClock
{
#else
class DSCkeybushome : public PollingComponent
{
#endif

#else

#if defined(USE_TIME)
class DSCkeybushome : public api::CustomAPIDevice, public time::RealTimeClock
{
#else
class DSCkeybushome : public api::CustomAPIDevice, public PollingComponent
{
#endif

#endif

public:
  DSCkeybushome(byte dscClockPin, byte dscReadPin, byte dscWritePin, bool setInvertWrite = true);

// ESP-IDF has no millis() and micros()
#if defined(USE_ESP_IDF)
  unsigned long millis() { return esp_timer_get_time() / 1000; }

  unsigned long micros() { return esp_timer_get_time(); }

#endif

  // A configured sensor, or a zone that the panel reported
  struct sensorObjType
  {
    // BinarySensor if is_binary, else TextSensor. NULL for a zone without a sensor. Use static_cast to get the
    // sensor back, never reinterpret_cast: the EntityBase part of a BinarySensor is not at its start.
    EntityBase *entity;
    byte partition;  // 1-based, 0 = unknown
    byte zone;       // 1-based, 0 = not a zone
    byte tamper : 1;
    byte battery_low : 1;
    byte fault : 1;
    byte open : 1;
    byte alarm : 1;
    byte enabled : 1;
    byte bypassed : 1;
    byte is_binary : 1;
    const char *id_type; // see the defines above
  };

  // ---- Publishing. Partitions are 1-based, 0 = the whole system. ----

  void publishZoneStatus(sensorObjType *zt)
  {
    if (zt == NULL)
      return;
    if (zt->entity != nullptr && zt->is_binary)
    {
      binary_sensor::BinarySensor *bs = static_cast<binary_sensor::BinarySensor *>(zt->entity);
      bs->publish_state(zt->open);
    }
  }

  void publishPanelStatus(const char *sensor, bool open, uint8_t partition)
  {
    publishBinaryState(sensor, partition, open);
  }

  void publishSystemStatus(std::string statuscode) { publishTextState(SYSTEMSTATUS, 0, &statuscode); }
  void publishPartitionStatus(std::string statuscode, uint8_t partition)
  {
    publishTextState(PARTITIONSTATUS, partition, &statuscode, true);
    publishBinaryState(ALARMSTATUS, partition, (statuscode.compare(TRIGGERED) == 0));
  }
  void publishPartitionMsg(std::string msg, uint8_t partition) { publishTextState(PARTITIONMSG, partition, &msg); }

  void publishLine1(std::string msg, uint8_t partition) { publishTextState(LINE1, partition, &msg, true); }
  void publishLine2(std::string msg, uint8_t partition) { publishTextState(LINE2, partition, &msg, true); }

  void publishBeeps(std::string beeps, uint8_t partition) { publishTextState(BEEP, partition, &beeps); }
  void publishZoneAlarm(std::string zone, uint8_t partition) { publishTextState(ZONEALARM, partition, &zone); }
  void publishUserArmingDisarming(std::string user, uint8_t partition) { publishTextState(USER, partition, &user); }

  void publishZoneMsgStatus(std::string msg) { publishTextState(ZONESTATUS, 0, &msg); }
  void publishTroubleMsgStatus(std::string msg) { publishTextState(TROUBLE, 0, &msg); }
  void publishEventInfo(std::string msg) { publishTextState(EVENT, 0, &msg); }

  void publishFireStatus(bool open, uint8_t partition) { publishBinaryState(FIRE, partition, open); }
  void publishRelayStatus(int channel, bool open)
  {
    std::string sensor = RELAY + std::to_string(channel);
    publishBinaryState(sensor, 0, open);
  }

  void publishBinaryState(const std::string &cstr, uint8_t partition, bool open);
  // With onlyChanges, a text that the sensor has already is only published again if forceRefresh is set
  void publishTextState(const std::string &cstr, uint8_t partition, std::string *text, bool onlyChanges = false);

  // ---- Configuration, set before setup() ----

  void set_accessCode(const char *ac);
  void set_maxZones(int mz);
  void set_userCodes(const char *uc);
  void set_defaultPartition(uint8_t dp);
  void set_debug(uint8_t db);
  void set_expanderAddr(uint8_t addr);
  void set_refresh_time(uint32_t rt);
  void set_trouble_fetch(bool fetch);
  void set_trouble_fetch_cmd(const char *cmd);
  sensorObjType *createZone(uint16_t z, uint8_t p = 0);
  void createSensorFromObj(EntityBase *entity, uint8_t p = 0, const char *id_type = "", bool is_binary = true);
  const char *getIdType(const EntityBase *entity);

  // ---- Commands, also available as services ----

  void stop();
  void set_panel_time();
  void set_panel_time_manual(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute);
  void set_default_partition(int32_t partition);
  void set_zone_fault(int32_t zone, bool fault);
  void set_alarm_state(std::string state, std::string code = "", int32_t partition = 0);
  void alarm_disarm(std::string code);
  void alarm_arm_home();
  void alarm_arm_night(std::string code);
  void alarm_arm_away();
  void alarm_trigger_fire();
  void alarm_trigger_panic();
  void alarm_keypress(std::string keystring);
  void alarm_keypress_partition(std::string keystring, int32_t partition);

private:
  void setup() override;
  void update() override;
  void dump_config() override;

  // ---- Types ----

  // Keypad state of a partition
  struct partitionType
  {
    unsigned long keyPressTime; // last key press from us
    byte lastStatus;            // status code that is on the display
    byte status;                // not used
    byte responseStatus;        // menu that the items in programZones belong to
    byte digits;                // size of the data entry field, 0 = none
    byte editIdx;               // digit being edited
    byte currentSelection;      // selected menu item, zone or access code
    byte selectedZone;          // open zone shown in the status menu, 0 = none
    byte locked : 1;            // the menus are in use by another keypad
    byte inprogram : 1;         // the menus are in use by us
    byte decimalInput : 1;      // field type: decimal number
    byte hex : 1;               // field type: hex digits
    byte eventViewer : 1;       // browsing the event buffer
    byte submitted : 1;         // not used
    byte newData : 1;           // the panel was asked for the data of the field
    byte hexMode : 1;           // the keys 1-6 enter A-F
    byte chime : 1;             // door chime is enabled
  };

  // The two lines of the keypad display. Empty lines aren't published.
  struct LcdText
  {
    std::string line1, line2;
    void set(const char *first, const char *second)
    {
      line1 = first;
      line2 = second;
    }
  };

  // A decoded event: how to show it on the display, and the parts of the event message
  struct EventText
  {
    std::string line1, line2;
    std::string event, user, zone;
    void set(const char *first, const char *second)
    {
      line1 = first;
      line2 = second;
      event = line1 + " " + line2;
    }
  };

  // ---- Configuration ----

  byte dscClockPin, dscReadPin, dscWritePin;
  bool invertWrite;
  byte debug = 0; // 0 = off, 4 = also log keys
  byte maxZones = maxZonesDefault;
  int defaultPartition = 1;
  const char *accessCode = nullptr;             // sent when the panel asks for it to complete arming
  const char *userCodes = nullptr;              // names of the access codes, "1:Bob,2:Alice"
  uint32_t refreshTimeSetting = 10 * 60 * 1000; // milliseconds - 10 minutes
  bool troubleFetch = false;                    // read the trouble menus when the trouble light changes
  const char *fetchCmd = "*21#7#5#6#777###";    // keys that do that; 777 = low battery zones, keypads, keyfobs
  uint8_t expanderAddr1 = 0;
  uint8_t expanderAddr2 = 0;

  // ---- Zones and sensors ----

  sensorObjType sensorObjType_INIT = {
      //used to init
      .entity = nullptr,  .partition = 0, .zone = 0,      .tamper = false,  .battery_low = false,
      .fault = false,     .open = false,  .alarm = false, .enabled = false, .bypassed = false,
      .is_binary = false, .id_type = "",
  };
  sensorObjType sensorObjType_NULL = sensorObjType_INIT; // what getZone() returns for unknown zones
  std::vector<sensorObjType> zoneStatus{};
  bool zonesEnabled = false; // the panel has told which zones are enabled
  std::string previousZoneStatusMsg;

  // ---- Partitions and keypad ----

  partitionType partitionStatus[dscPartitions] = {};
  byte lastStatus[dscPartitions] = {}; // status codes that were last published
  int activePartition = 1;             // partition whose display shows the event buffer
  byte programZones[dscZones] = {};    // items of the current menu, 1 bit each
  char decimalInputBuffer[6] = "";
  byte beeps = 0;
  bool buzzerActive = false; // a long beep was published and has to be reset
  unsigned long beepTime = 0;

  // ---- System state ----

  bool forceRefresh = false;     // publish everything in the next loop
  byte system0 = 0, system1 = 0; // trouble bits: trouble menu, service menu
  byte previousSystem0 = 0, previousSystem1 = 0;
  bool system0Changed = false, system1Changed = false;
  unsigned long lastTroubleLightTime = 0;
  std::string lastKeyfobBattery = "-"; // last published low battery keyfob list ("-" = never published)
  unsigned long keypressTime = 0;      // when the last key was published to kp_1
  byte keypressLastKey = 0;            // for the debounce
  bool keypressPending = false;        // kp_1 holds a key that has to be reset
  bool relayStatus[16] = {}, previousRelayStatus[16] = {};
  bool extendedBufferFlag = false; // the panel sends extended (0xEB/0xEC) events
  std::string eventStatusMsg;      // event message being built
#if defined(ESPHOME_MQTT)
  std::string topic, topic_prefix;
#endif

  // ---- Zones and sensors ----

  sensorObjType *getZone(byte z, bool create = false);
  sensorObjType *getSensorObj(const char *id_type);
  std::string getZoneName(int zone, bool append = false);
  std::string getUserName(int usercode, bool append = false, bool returncode = false);
  void clearZoneAlarms(byte partition);
  void clearZoneBypass(byte partition);

  // ---- Setup and commands ----

  void startKeybus();
#ifdef USE_ESP_IDF
  static void setupTask(void *args);
#endif
#if defined(ESPHOME_MQTT)
  static void on_json_message_callback(const std::string &topic, JsonObject payload);
  void on_json_message(const std::string &topic, JsonObject payload);
#endif
  bool isValidPartition(int32_t partition);
  bool isInt(std::string s, int base);
  long int toInt(std::string s, int base);

  // ---- Keypad menus ----

  void processMenu(byte key, byte partition);
  void processOptionMenu(byte key, byte partition, const char *const *items, byte count);
  void enterProgramData(byte key, byte partition);
  void getPrevIdx(const char *tpl, byte partition);
  void getNextIdx(const char *tpl, byte partition);
  void writeNumber(const char *format, byte number, byte partition);

  bool checkUserCode(byte code);
  std::string getOptionsString();
  byte getNextOption(byte start);
  byte getPreviousOption(byte start);
  byte getNextUserCode(byte start);
  byte getPreviousUserCode(byte start);
  template <typename Match> byte findNextZone(byte start, Match match);
  template <typename Match> byte findPreviousZone(int start, Match match);
  byte getNextOpenZone(byte start, byte partition);
  byte getPreviousOpenZone(byte start, byte partition);
  byte getNextEnabledZone(byte start, byte partition);
  byte getPreviousEnabledZone(byte start, byte partition);
  byte getNextAlarmedZone(byte start, byte partition);
  byte getPreviousAlarmedZone(byte start, byte partition);
  void getNextMainOption(byte partition);
  void getPreviousMainOption(byte partition);

  // ---- Main loop ----

  void resetBeepsAfterTimeout();
  void refreshPeriodically();
  void clearKeypressAfterTimeout();
  bool canFetchTroubles();
  void fetchTroubles(const char *keys);
  bool processPanelCommand();
  bool publishConnectionStatus();
  void refreshAfterStart();
  void resetMenusAfterTimeout();
  void publishPowerAndTrouble();
  void publishPartition(byte partition);
  void publishOpenZones();
  void publishZoneSummary();
  void publishTroubleSummary();
  void processModuleCommand();
  void processModuleKeys();
  void publishLowBatteryKeyfobs();
  void clearStaleTroubleFlags(byte troubles);
  void logPanelCommand();
  void printPacket(const char *label, char cmd, volatile byte cbuf[], int len, bool hideData);

  // ---- Keypad display. partition is 0-based in these functions. ----

  void setStatus(byte partition, bool force = false);
  void describeStatus(byte partition, LcdText &lcd);
  void showDataEntry(byte partition, bool statusChanged, LcdText &lcd);
  bool showMenuPage(byte partition, bool statusChanged, bool force, LcdText &lcd);
  void showStatusPage(byte partition, bool statusChanged, LcdText &lcd);
  std::string zoneLabel(byte zone, const char *withName, const char *withoutName);

  // ---- Panel command processing ----

  void processStatus();
  void processExtendedStatus();
  void processMenuResponse(byte partition, byte status, byte startByte, byte group);
  void processProgramZones(byte startByte, byte zoneStart);
  template <typename Apply> void forEachMenuZone(byte partition, Apply apply);
  byte getPartitionE6(byte partitionByte);
  void setEnabledZones(byte inputByte, byte startZone, byte partition, const char *source);
  void processBuzzer(byte partitionMask);
  void processBeeps(byte beepByte, byte partition);
  void processBeeps19(byte beepByte, byte partitionByte);
  void publishBeepsAndReload(byte partition);
  void printPanel_0x6E();
  void processRelayCmd();

  // ---- Event log decoding ----

  void processEventBufferAA(bool showEvent = false);
  void processEventBufferEC(bool showEvent = false);
  std::string eventTimestamp(byte startByte);
  void beginEvent(byte timeByte, int eventNumber, const std::string &partitionText, bool showEvent);
  void publishEvent(byte partition, bool showEvent);
  void setUserEvent(EventText &ev, const char *label, byte code);
  void setZoneEvent(EventText &ev, const char *label, byte zone, bool appendNumber = false);
  void setDeviceEvent(EventText &ev, const char *label, int number);
  void finishEvent(EventText &ev, bool decoded, const char *unknownText, bool showEvent);
  void printPanelStatus(byte group, byte panelByte, byte partition, bool showEvent);
  void printPanelStatus0(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus1(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus2(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus3(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus4(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus5(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus14(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus16(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus17(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus18(byte panelByte, byte partition, bool showEvent);
  void printPanelStatus1B(byte panelByte, byte partition, bool showEvent);
  void toLower(std::string *s);
  byte maxPartitions();

  // ---- Status descriptions ----

  const char *getPartitionStatus(byte partition, std::string &status); // partition is 0-based
  const __FlashStringHelper *statusText(uint8_t statusCode);
};

extern DSCkeybushome *alarmPanelPtr;

// For web_keypad: the type id of this sensor, or "" if it is not one of ours or there is no panel yet
const char *get_id_type(const EntityBase *entity);

} // namespace alarm_panel
} // namespace esphome
