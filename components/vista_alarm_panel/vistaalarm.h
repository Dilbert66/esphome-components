#pragma once

// ESPHome component for Honeywell/Ademco Vista alarm panels.
//
// vistaECPHome sits between the low level ECP bus driver (class Vista, see vista.h) and ESPHome.
// It decodes the messages the driver receives, tracks zone and partition state, publishes that state
// to the configured sensors, and sends keypresses and commands back to the panel.
//
// For documentation see the project at https://github.com/Dilbert66/esphome-vistaecp
//
// Build switches used in this file:
//   ARDUINO_MQTT             standalone Arduino/MQTT build, without ESPHome
//   USE_ESP_IDF              ESPHome on the ESP-IDF framework
//   USE_API / USE_MQTT       set by ESPHome when the api: or mqtt: component is configured
//   ESP32/ESP8266/USE_RP2040 target chip

#if !defined(ARDUINO_MQTT)
#include "esphome/core/defines.h"
#include "esphome/core/component.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/time/real_time_clock.h"

#if defined(USE_ESP_IDF)
#include <cstring>
#include <esp_attr.h>
#include <stdio.h>
#include <cstdlib>
#include <string>

// The Arduino flash string helpers do not exist under ESP-IDF, so map them to plain strings.
typedef char __FlashStringHelper;
// Other components (e.g. telegram_bot, web_keypad) define these too. Keep the spacing the same as theirs,
// or the compiler warns that they are redefined.
#define PSTR(s) ((const char *)(s))
#define FPSTR(pstr_pointer) (reinterpret_cast<const __FlashStringHelper *>(pstr_pointer))
#define F(string_literal) (FPSTR(PSTR(string_literal)))
#endif

#if defined(USE_MQTT)
#define ESPHOME_MQTT
#include "esphome/components/mqtt/mqtt_client.h"
#endif

#if defined(USE_API) || defined(USE_API_SERVICES)
#include "esphome/components/api/custom_api_device.h"
#endif
#endif  // !ARDUINO_MQTT

#include "vista.h"
#include <functional>
#include <deque>
#include <queue>
#include <string>
#include <vector>
#include "paneltext.h"
#include "Regexp.h"

#if defined(USE_RP2040) && !defined(ESP)
#define ESP rp2040
#endif

// ---------------------------------------------------------------------------------------------------
// Defaults, only used when the value is not set in the yaml
// ---------------------------------------------------------------------------------------------------

#define KP_ADDR 17
#define MAX_ZONES 48
#define MAX_PARTITIONS 3
#define DEFAULTPARTITION 1

// ---------------------------------------------------------------------------------------------------
// Sensor id codes. Partition sensors have "_<partition>" appended (e.g. "rdy_1"), zone and relay
// sensors have their number appended (e.g. "z5").
// ---------------------------------------------------------------------------------------------------

// Partition and system status lights (binary sensors)
#define SFIRE "fire"
#define SALARM "alm"
#define STROUBLE "trbl"
#define SARMEDSTAY "arms"
#define SARMEDAWAY "arma"
#define SINSTANT "armi"
#define SREADY "rdy"
#define SAC "ac"
#define SBYPASS "byp"
#define SCHIME "chm"
#define SBAT "bat"
#define SARMEDNIGHT "armn"
#define SARMED "arm"

// Text sensors
#define SSYSTEMSTATE "ss"
#define SLRR "lrr"
#define SRF "rf"
#define SLINE1 "ln1"
#define SLINE2 "ln2"
#define SBEEP "bp"
#define SZONESTATUS "zs"

// Zones and relays
#define SZONE "z"
#define SRELAY "r"

// Zone device types, as passed to createSensorFromObj()
#define WIRED_TYPE 0
#define RF_TYPE 1
#define LOOP_TYPE 2

// Core that runs the panel task on multicore ESP32 chips
#define ASYNC_CORE 1

// ---------------------------------------------------------------------------------------------------
// Default pins for serial comms to the panel.
// These are only examples that have proven to work fine. You can choose any other gpio pin that is
// available and not needed for boot.
// MONITOR_PIN monitors the green TX line (3.3 level dropped from 12 volts).
// ---------------------------------------------------------------------------------------------------

#ifdef ESP32
// esp32 use gpio pins 4,13,16-39
#define RX_PIN 22
#define TX_PIN 21
#define MONITOR_PIN 18
#endif
#ifdef ESP8266
#define RX_PIN 5
#define TX_PIN 4
#define MONITOR_PIN 14
#endif
#ifdef USE_RP2040
#define RX_PIN 21
#define TX_PIN 20
#define MONITOR_PIN 18
#endif

// Converts a flash string (see F()) to a const char *. Same spacing as in web_keypad, see PSTR.
#if defined(ESP8266)
#define FC(s) (String(FPSTR(s)).c_str())
#else
#define FC(s) ((const char*)(s))
#endif

#if !defined(ARDUINO_MQTT)
namespace esphome
{
namespace alarm_panel
{

extern Vista vista;

#if defined(ESPHOME_MQTT)
extern std::function<void(const std::string &, JsonObject)> mqtt_callback;
extern const char *setalarmcommandtopic;
#endif
#endif  // !ARDUINO_MQTT

// Overall state of a partition, published on the "ss" sensor
enum sysState
{
  sarmedaway,
  sarmedstay,
  sarmednight,
  sdisarmed,
  striggered,
  sunavailable,
};

// Type of AUI (graphic keypad) request that is in progress
enum reqStates
{
  rsidle,
  rsopenzones,
  rsbypasszones,
  rszonecount,
  rspartitionlist,
  rspartitionid,
  rszoneinfo,
  rsicode,
  rsdate,
};

#if defined(ARDUINO_MQTT)
class vistaECPHome
#elif defined(USE_API)
class vistaECPHome : public api::CustomAPIDevice, public time::RealTimeClock
#else
class vistaECPHome : public time::RealTimeClock
#endif
{
 public:
  vistaECPHome(char kpaddr = KP_ADDR, int receivePin = RX_PIN, int transmitPin = TX_PIN,
               int monitorTxPin = MONITOR_PIN, int maxzones = MAX_ZONES, int maxpartitions = MAX_PARTITIONS,
               bool invertrx = true, bool inverttx = true, bool invertmon = true, uint8_t inputrx = INPUT,
               uint8_t inputmon = INPUT);
  ~vistaECPHome();

  // --- Configuration, called by the generated code with the values from the yaml ---

  void set_accessCode(const char *ac) { _accessCode = ac; }
  // Comma separated list of "serial:loop:zone" entries
  void set_rfSerialLookup(const char *rf) { _rfSerialLookup = rf; }
  // Refuse to disarm without a code (the default), instead of using the access code from the yaml
  void set_requireDisarmCode(bool rc) { _requireDisarmCode = rc; }
  void set_quickArm(bool qa) { _quickArm = qa; }
  void set_lrrSupervisor(bool ls) { _lrrSupervisor = ls; }
  // AUI keypad address to use. Only 1, 2, 5 and 6 are valid, anything else turns AUI support off.
  void set_auiaddr(uint8_t addr);
  void set_expanderAddr(uint8_t addr)
  {
    if (addr)
      vista.addModule(addr);
  }
  void set_rf_emulation(bool emulate) { vista.set_rf_emulation(emulate); }
  void set_rf_addr(uint8_t addr)
  {
    vista.set_rf_addr(addr);
    vista.addModule(addr);
  }
  void set_maxZones(int mz) { _maxZones = mz; }
  // Keypad address to use for partition idx (1 to maxpartitions)
  // Ignored for partitions above maxpartitions
  void set_partitionKeypad(uint8_t idx, uint8_t addr)
  {
    if (idx && idx <= _maxPartitions)
      _partitionKeypads[idx] = addr;
  }
  void set_defaultPartition(uint8_t dp) { _defaultPartition = dp; }
  // Debug level: 0 = off, 1 = commands, 3 = also raw bytes, 4 = also keys and F6 content (can show codes)
  void set_debug(uint8_t db) { _debug = db; }
  // Time in ms before a zone or alarm status that the panel no longer reports is cleared
  void set_ttl(uint32_t t) { TTL = t; }
  // Overrides one of the panel language texts (see paneltext.h)
  void set_text(uint8_t text_idx, const char *text);

  // --- Lifecycle ---

#if defined(ARDUINO_MQTT)
  void begin();
  void loop();
#else
  void setup() override;
  void update() override;
  void dump_config() override;
#endif
  void stop();
  void disconnectVista() { vista.stop(); }
  bool connected()
  {
    vista.keybusConnected = vista.connected;
    return vista.connected;
  }

  // --- Panel commands, also registered as Home Assistant actions ---

  void set_panel_time();
  void alarm_disarm(std::string code, int32_t partition);
  void alarm_arm_home(int32_t partition);
  void alarm_arm_night(int32_t partition);
  void alarm_arm_away(int32_t partition);
  void alarm_trigger_fire(std::string code, int32_t partition);
  void alarm_trigger_panic(std::string code, int32_t partition);
  void set_zone_fault(int32_t zone, bool fault);
  void alarm_keypress(std::string keystring);
  void alarm_keypress_partition(std::string keystring, int32_t partition);
  // Sends raw bytes, given as a hex string, to a keypad address
  void send_cmd_bytes(int32_t addr, std::string hexbytes, bool auiFlag = false);

  // See the definition for the list of state letters
  void set_alarm_state(std::string const &state, std::string code = "", int partition = DEFAULTPARTITION);

  void setDefaultKpAddr(uint8_t p);
  void set_keypad_address(int32_t addr) {}  // disabled for now
  void setExpFault(int zone, bool fault) { vista.setExpFault(zone, fault); }

  // --- Sensors ---

  void publishBinaryState(const std::string &cstr, uint8_t partition, bool open);
  // With onlyChanges, nothing is published if the sensor has this text already
  void publishTextState(const std::string &cstr, uint8_t partition, std::string *text, bool onlyChanges = false);

#if !defined(ARDUINO_MQTT)
  // Links an ESPHome sensor to the panel status or zone named by id_type
  void createSensorFromObj(EntityBase *entity, uint8_t p, uint32_t serial, uint8_t loop, uint8_t type, bool emulated,
                           const char *id_type, bool is_binary);
  // Returns the id code of the given sensor, or "" if it is not one of ours
  const char *getIdType(const EntityBase *entity);
#endif

  // Set to republish all statuses, or all zones, on the next panel message
  bool forceRefreshGlobal = false, forceRefreshZones = false;

 private:
  // -------------------------------------------------------------------------------------------------
  // Types
  // -------------------------------------------------------------------------------------------------

  // One configured sensor. Zones also keep their state here. Other sensors have zone set to 0.
  struct sensorObjType
  {
#if !defined(ARDUINO_MQTT)
    // Use static_cast to get the sensor back from these, never reinterpret_cast: the EntityBase part of a
    // BinarySensor is not at its start.
    EntityBase *entity;       // BinarySensor or TextSensor, depending on is_binary
    EntityBase *otherEntity;  // for a zone with both a binary and a text sensor: the one that is not in entity
#endif
    uint16_t zone;
    unsigned long time;  // when the panel last reported this zone
    uint8_t partition : 7;
    uint8_t open : 1;
    uint8_t bypass : 1;
    uint8_t alarm : 1;
    uint8_t check : 1;
    uint8_t fire : 1;
    uint8_t panic : 1;
    uint8_t trouble : 1;
    uint8_t lowbat : 1;
    uint8_t active : 1;
    bool rflowbat;
    bool external;       // opened by an RF or expander message, which will also send the close
    bool auiOpen;        // in the last AUI list of open zones. A new list is sent when it closes
    uint32_t serial;     // RF or loop device serial number, 0 if none
    uint8_t loopmask;    // bit(s) of the RF status byte that signal an open zone
    uint8_t type;        // WIRED_TYPE, RF_TYPE or LOOP_TYPE
    bool emulated;       // RF device that we emulate
    bool is_binary;
    const char *id_type;  // id code, e.g. "z5" or "rdy_1"
  };

  // AUI request, either in progress (auiCmd) or waiting (auiQueue)
  struct auiCmdType
  {
    reqStates state = rsidle;
    unsigned long time = 0;
    uint8_t partition = 0;  // as an ascii digit
    uint8_t records = 0;
    uint8_t record = 0;
    bool pending = false;  // sent, waiting for the response
  };

  // Last fire or panic. The state is cleared after TTL ms without a new report.
  struct alarmStatusType
  {
    unsigned long time;
    bool state;
    uint16_t zone;
    char prompt[17];
  };

  // Keypad status lights
  struct lightStates
  {
    uint8_t away : 1;
    uint8_t stay : 1;
    uint8_t night : 1;
    uint8_t instant : 1;
    uint8_t bypass : 1;
    uint8_t ready : 1;
    uint8_t ac : 1;
    uint8_t chime : 1;
    uint8_t bat : 1;
    uint8_t alarm : 1;
    uint8_t check : 1;
    uint8_t fire : 1;
    uint8_t canceled : 1;
    uint8_t trouble : 1;
    uint8_t armed : 1;
  };

  // What was last published for a partition
  struct partitionStateType
  {
    sysState previousSystemState;
    lightStates previousLightState;
    int lastbeeps;
    bool refreshStatus;
    bool refreshLights;
    bool refreshLines;
    bool active;
    bool alarm;               // cleared after TTL ms without a new report
    unsigned long alarmTime;  // when the panel last reported the alarm
  };

  // Initial values. Members that are not listed start at 0.
  // sensorObjType_INIT is also what the zone lookups return when there is no match (its zone is 0).
  sensorObjType sensorObjType_INIT = {.loopmask = 0x80, .id_type = ""};
  partitionStateType partitionStates_INIT = {.previousSystemState = sunavailable};

  // -------------------------------------------------------------------------------------------------
  // Publishing
  // -------------------------------------------------------------------------------------------------

#if defined(ARDUINO_MQTT)
  std::function<void(const std::string &, uint8_t, std::string *)> textSensorCallback;
  std::function<void(const std::string &, uint8_t, bool)> binarySensorCallback;
  void setBinarySensorCallback(std::function<void(const std::string &cstr, uint8_t partition, bool open)> callback)
  {
    binarySensorCallback = callback;
  }
  void setTextSensorCallback(
      std::function<void(const std::string &cstr, uint8_t partition, std::string *text)> callback)
  {
    textSensorCallback = callback;
  }
#endif

  // A zone sensor is either text or binary. Each overload only updates zones of its own kind.
  void publishZoneStatus(sensorObjType *zt, const char *open);
  void publishZoneStatus(sensorObjType *zt, bool open);

  void publishStatus(const char *sensor, bool open, uint8_t partition = 0)
  {
    publishBinaryState(sensor, partition, open);
  }
  // These three only publish changes, unless force is set
  void publishSystemStatus(std::string statusCode, uint8_t partition, bool force = false)
  {
    publishTextState(SSYSTEMSTATE, partition, &statusCode, !force);
  }
  void publishLine1(std::string msg, uint8_t partition, bool force = false)
  {
    publishTextState(SLINE1, partition, &msg, !force);
  }
  void publishLine2(std::string msg, uint8_t partition, bool force = false)
  {
    publishTextState(SLINE2, partition, &msg, !force);
  }
  void publishLrrMsg(std::string msg) { publishTextState(SLRR, 0, &msg); }
  void publishRfMsg(std::string msg) { publishTextState(SRF, 0, &msg); }
  void publishBeeps(uint8_t beep, uint8_t partition)
  {
    std::string beeps = std::to_string(beep);
    publishTextState(SBEEP, partition, &beeps);
  }
  void publishZoneExtendedStatus(std::string msg) { publishTextState(SZONESTATUS, 0, &msg); }
  void publishRelayStatus(uint8_t addr, int channel, bool state)
  {
    std::string sensor = SRELAY + std::to_string(addr) + std::to_string(channel);
    publishBinaryState(sensor, 0, state);
  }

  // -------------------------------------------------------------------------------------------------
  // Zones and sensors
  // -------------------------------------------------------------------------------------------------

  // These return &sensorObjType_INIT when there is no match, never nullptr
  sensorObjType *getZone(uint16_t z);
  sensorObjType *getZoneFromSerial(uint32_t serialCode);

  // Returns nullptr when there is no match
  sensorObjType *getSensorObj(const char *id_type);

#if defined(ARDUINO_MQTT)
  void createZone(uint16_t z, uint8_t p = 0);
#endif
  uint8_t getLoopMask(uint8_t loop, uint8_t type);
  void getRFSerial(sensorObjType *zt);
  std::string getZoneName(uint16_t zone);
  int getZoneFromChannel(uint8_t deviceAddress, uint8_t channel);
  void zoneStatusUpdate(sensorObjType *zt);
  void assignPartitionToZone(sensorObjType *zt);

  // -------------------------------------------------------------------------------------------------
  // Panel message processing, see update()
  // -------------------------------------------------------------------------------------------------

#if !defined(ESP32)
  bool handlePanelData();
  void servicePanel();
#endif
  bool processPanelMessage();
  void logPanelMessage();

  // Device messages (zone expanders, relays, RF and loop devices)
  void processDeviceMessage();
  void processExpanderMessage();
  void processRfMessage();
  void processLoopMessage();

  // Long range radio (event report) messages
  void publishLrrStatus();
  const __FlashStringHelper *statusText(int statusCode);

  // Keypad display (F7) messages
  void processDisplayMessage();
  void getPartitionsFromMask();
  void updateDisplayLines(uint8_t partition);
  int getZoneFromPrompt(char *p1);
  sensorObjType *getDisplayedZone();
  void processZoneFlags();
  void updateLightStates();
  void setPartitionAlarm(uint8_t partition);
  void setTargetsAlarm();
  bool isTargetInAlarm();
  void expireAlarmStatuses();
  bool isExpired(alarmStatusType *status, unsigned long now);
  void publishSystemStates(bool statusChanged);
  void publishLightStates(bool statusChanged);
  void refreshZones();

  // -------------------------------------------------------------------------------------------------
  // Commands to the panel
  // -------------------------------------------------------------------------------------------------

  // These log a warning when the command can't be sent
  uint8_t getKeypadAddress(int partition);  // returns 0 if the partition has none
  bool sendKeys(const std::string &keys, uint8_t addr);
  bool sendBytes(const char *bytes, size_t len, uint8_t addr, bool isAui);

  // -------------------------------------------------------------------------------------------------
  // AUI (graphic keypad) requests
  // -------------------------------------------------------------------------------------------------

  void processAuiQueue();
  void processAuiMessage();
  char *parseAUIMessage(char *cmd, reqStates state);
  void processZoneList(char *list);
  void updateZoneState(sensorObjType *zt, int p, bool state, unsigned long t);
  void sendZoneRequest();
  bool sendAuiTime();
  uint8_t nextAuiHeader();

  // -------------------------------------------------------------------------------------------------
  // Helpers
  // -------------------------------------------------------------------------------------------------

  bool isInt(std::string s, int base);
  long int toInt(std::string s, int base);
  void writeHexBytes(const std::string &hex, uint8_t addr, bool isAui = false);
  void printPacket(const char *label, char cbuf[], int len);
  void printF6Packet(const char *label, char cbuf[]);
  void logPacket(const char *label, const std::string &hex, bool isError);
  void logLostData();

#if defined(ESPHOME_MQTT)
  void on_json_message(const std::string &topic, JsonObject payload);
  static void on_json_message_callback(const std::string &topic, JsonObject payload);
#endif

#ifdef ESP32
  static void cmdQueueTask(void *args);
#endif

#if defined(USE_ESP_IDF)
  static unsigned long millis() { return esp_timer_get_time() / 1000; }
#endif

  // -------------------------------------------------------------------------------------------------
  // Configuration
  // -------------------------------------------------------------------------------------------------

  int TTL = 30000;
  uint8_t _debug = 0;
  char _keypadAddr1 = 0;
  int _rxPin = 0;
  int _txPin = 0;
  int _monitorPin = 0;
  int _maxZones = 0;
  int _maxPartitions = 0;
  bool _invertRx;
  bool _invertTx;
  bool _invertMon;
  uint8_t _inputRx = 0;
  uint8_t _inputMon = 0;
  uint8_t _auiAddr = 0;      // 0 = AUI support is off
  uint8_t _auiAddrMask = 0;  // bit for _auiAddr in the address byte of AUI messages
  const char *_accessCode = "";
  const char *_rfSerialLookup = nullptr;
  bool _requireDisarmCode = true;
  bool _quickArm = false;
  bool _lrrSupervisor = false;
  int _defaultPartition = DEFAULTPARTITION;
  char *_partitionKeypads;  // keypad address by partition number, entry 0 is not used

#if defined(ESPHOME_MQTT)
  std::string _topicPrefix, _topic;
#endif

  // -------------------------------------------------------------------------------------------------
  // Runtime state
  // -------------------------------------------------------------------------------------------------

  struct cmdQueueItem *vistaCmd = nullptr;  // message being processed, nullptr until the first one
  bool _firstRun = false;                   // network just came up, so publish everything
  std::vector<sensorObjType> extZones{};    // all configured sensors, not only zones

  // Partitions that the current F7 message is for. The arrays are indexed by partition number - 1.
  uint8_t *_partitions;
  uint8_t _partitionTargets = 0;  // number of partitions set in _partitions
  partitionStateType *partitionStates;

  sysState _currentSystemState = sunavailable;
  lightStates currentLightState = {}, previousLightState = {};
  bool _publishedBat = false, _publishedAc = false;  // last published battery and ac status
  unsigned long _lowBatteryTime = 0;
  std::string _previousZoneStatusMsg;

  // Totals that were already logged, see logLostData()
  uint32_t _loggedKeys = 0, _loggedMessages = 0, _loggedFaults = 0, _loggedParityErrors = 0;
  unsigned long _lostDataLogTime = 0;

  alarmStatusType *fireStatus;
  alarmStatusType *panicStatus;

  auiCmdType auiCmd;
  std::deque<auiCmdType> auiQueue{};
  char _auiSeq = 8;  // sequence number of the last AUI message sent, cycles from 8 to 15

#ifdef ESP32
  TaskHandle_t xHandle{NULL};
#else
  unsigned long _lastDataTime = 0;  // when the panel last sent data
#endif
};

extern vistaECPHome *alarmPanelPtr;

#if !defined(ARDUINO_MQTT)
// For web_keypad: the id code of the given sensor, or "" if it is not one of ours or there is no panel yet
const char *get_id_type(const EntityBase *entity);

}  // namespace alarm_panel
}  // namespace esphome
#endif
