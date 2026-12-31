// DSC PowerSeries/Classic alarm panel component for ESPHome.
// For project documentation visit https://github.com/Dilbert66/esphome-dsckeybus
//
// The dscKeybusInterface library reads and writes the Keybus. This file sits on top of it and:
//   - publishes panel, partition and zone state to the ESPHome sensors
//   - emulates an LCD keypad (two text lines plus the '<' '>' '*' '#' navigation keys)
//   - offers arm/disarm/keypress services through the ESPHome API and MQTT
//   - decodes the panel's event log into text
//
// Layout of this file:
//    1. Status codes and local helpers
//    2. Sensor publishing
//    3. Construction and configuration
//    4. Zone/sensor records
//    5. Setup and Keybus start
//    6. Commands from the user (services, MQTT, key presses)
//    7. Keypad menus: handling of key presses
//    8. Keypad menus: finding the next/previous item
//    9. Main loop
//   10. Keypad display
//   11. Panel command processing
//   12. Event log decoding
//   13. Status descriptions
//
// Partition numbering: "partition" is 1-based in the public functions, the publish functions and the
// menu/zone helpers. It is 0-based in setStatus(), the functions that build the display, and wherever it
// indexes an array directly. Functions that take the 0-based form say so.

#include "dscAlarm.h"
#include "esphome/components/network/util.h"

#if defined(ESP32)
#include <esp_chip_info.h>
#include <esp_task_wdt.h>
#endif

#include <cstdarg>

static const char *const TAG = "dscalarm";

dscKeybusInterface dsc(dscClockPinDefault, dscReadPinDefault, dscWritePinDefault);

bool forceDisconnect;

void disconnectKeybus()
{
  dsc.stop();
  dsc.keybusConnected = false;
  dsc.statusChanged = false;
  forceDisconnect = true;
}

namespace esphome
{
namespace alarm_panel
{

// The ESP8266 has to copy flash (PROGMEM) strings to RAM before use. The ESP32 can read them in place.
//   FC(s)  - s is a pointer to a string that is already in flash
//   FCS(s) - s is a string literal, which this macro places in flash
// On the ESP8266 the result is a temporary: use it within the same statement or copy it to a std::string.
#if defined(ESP8266)
#define FC(s) (String(FPSTR(s)).c_str())
#define FCS(s) (String(PSTR(s)).c_str())
#else
#define FC(s) ((const char *)(s))
#define FCS(s) ((const char *)(s))
#endif

// ---------------------------------------------------------------------------------------------------
// 1. Status codes and local helpers
// ---------------------------------------------------------------------------------------------------

namespace
{

// Partition status codes (dsc.status[]) that this file acts on. They tell what the keypad is showing.
// Every known code and its text is listed in describeStatus() and statusText().
constexpr byte KP_FIRST_ARMED = 0x04; // codes below this one are the ready / zones open states
constexpr byte KP_ALARM = 0x11;
constexpr byte KP_DISARMED = 0x3E;
constexpr byte KP_QUICK_EXIT = 0x8B; // codes above this one are menus, prompts and programming
constexpr byte KP_MAIN_MENU = 0x9E;
constexpr byte KP_ENTER_ACCESS_CODE = 0x9F;
constexpr byte KP_BYPASS_MENU = 0xA0;
constexpr byte KP_TROUBLE_MENU = 0xA1;
constexpr byte KP_ALARM_MEMORY = 0xA2;
constexpr byte KP_ACCESS_CODE_MENU = 0xA6;
constexpr byte KP_USER_MENU = 0xA9;
constexpr byte KP_ENTER_DATE_TIME = 0xAA;
constexpr byte KP_ENTER_AUTO_ARM_TIME = 0xAB;
constexpr byte KP_OUTPUT_MENU = 0xB2;
constexpr byte KP_TAMPERED_ZONES = 0xB9;
constexpr byte KP_LOW_BATTERY_ZONES = 0xBA;
constexpr byte KP_FAULTED_ZONES = 0xC6;
constexpr byte KP_SERVICE_MENU = 0xC8;
constexpr byte KP_LOW_BATTERY_KEYPADS = 0xD0;
constexpr byte KP_LOW_BATTERY_KEYFOBS = 0xD1;
constexpr byte KP_ZONE_OPTIONS = 0xEE;

// partitionType::responseStatus value: '#' was sent, so ignore the first menu response that follows
constexpr byte RESPONSE_SKIP_NEXT = 0xFF;
// partitionType::currentSelection value: '#' was pressed, nothing is selected
constexpr byte SELECTION_NONE = 0xFF;

// Keypad lights (dsc.lights[])
constexpr byte LIGHT_BYPASS = 0x08;
constexpr byte LIGHT_TROUBLE = 0x10;

// Pages of the status menu, shown while disarmed. These index statusMenu[].
constexpr byte PAGE_READY = 1;
constexpr byte PAGE_TROUBLE = 2;
constexpr byte PAGE_BYPASS = 3;
constexpr byte PAGE_ALARMS = 4;
constexpr byte PAGE_OPEN_ZONES = 5;

constexpr byte EVENT_VIEWER_ITEM = 6; // "Event Buffer" in userMenu[]
constexpr byte MAX_USER_CODE = 95;

// Timeouts, in milliseconds
constexpr unsigned long BEEP_TIMEOUT = 2000;         // reset the beep sensors to 0
constexpr unsigned long KEYPAD_IN_USE_TIME = 3000;   // a menu that opens later than this after our last key isn't ours
constexpr unsigned long MENU_TIMEOUT = 10000;        // return to the default status page
constexpr unsigned long CONNECT_TIMEOUT = 15000;     // report the panel as offline
constexpr unsigned long FIRST_REFRESH_DELAY = 10000; // after start: publish everything
constexpr unsigned long FIRST_TROUBLE_FETCH_DELAY = 20000; // after start: ask the panel for its troubles
constexpr unsigned long TROUBLE_FETCH_INTERVAL = 20000;    // minimum time between fetches when the light changes
constexpr unsigned long TROUBLE_DETAIL_INTERVAL = 900000;  // refresh the zone/keyfob lists while troubles 5-7 are on
constexpr unsigned long KEYPRESS_CLEAR_TIME = 2000;        // reset the keypress sensor to ""
constexpr unsigned long KEYPRESS_DEBOUNCE = 1500;          // the same key repeated within this time is ignored

// Trouble menu (*2) bits in system0
constexpr byte TROUBLE_ZONE_FAULT = 0x10;
constexpr byte TROUBLE_ZONE_TAMPER = 0x20;
constexpr byte TROUBLE_LOW_BATTERY = 0x40;

// Lets other tasks run, so that long processing doesn't trip the watchdog.
void yieldToSystem()
{
#if defined(USE_ESP_IDF)
  taskYIELD();
#elif defined(ESP8266) || defined(ESP32)
  yield();
#endif
}

// printf-style formatting for one LCD line. Longer text is cut at 49 characters.
std::string formatLine(const char *format, ...)
{
  char line[50];
  va_list args;
  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  return line;
}

// Previous/next index in a fixed list of menu items, wrapping around at the ends.
byte previousItem(byte current, byte count)
{
  if (current == 0 || current >= count)
    return count - 1;
  return current - 1;
}

byte nextItem(byte current, byte count) { return current >= count - 1 ? 0 : current + 1; }

// Positions that take a digit ('X') in the data entry fields that have gaps between the digits.
// Fields shorter than the template only use the start of it.
const char *dataEntryTemplate(byte status)
{
  switch (status)
  {
  case KP_ENTER_DATE_TIME: return "XXXX    XXXXXX  XXXXXXXXXXXXXXXX";
  case KP_ENTER_AUTO_ARM_TIME: return "XXXX                            ";
  default: return "XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX";
  }
}

// Index in dsc.pgmBuffer.data of a hex digit. There are 2 digits per byte, and every 5th byte is
// skipped because it is a checksum.
byte dataEntryByte(byte digit) { return (digit / 2) + (digit / 8); }

// The event log numbers access codes without gaps, but the panel doesn't use all numbers.
// Event groups 0x00-0x02 cover codes 1-34 and 40-42.
byte shortListAccessCode(byte index) { return index >= 35 ? index + 5 : index; }

// Event groups 0x05, 0x17 and 0x18 cover codes 1-39 and 43-95.
byte longListAccessCode(byte index) { return index >= 40 ? index + 3 : index; }

bool isAccessCode(const std::string &code)
{
  return (code.length() == 4 || code.length() == 6) && code.find_first_not_of("0123456789") == std::string::npos;
}

#ifdef USE_JSON_EVENT
// Returns text as a JSON string, with the quotes around it.
std::string jsonString(const std::string &text)
{
  std::string json = "\"";
  for (const char c : text)
  {
    if (c == '"' || c == '\\')
      json.append(1, '\\').append(1, c);
    else if (static_cast<unsigned char>(c) < 0x20) // control characters aren't allowed
      json.append(1, ' ');
    else
      json.append(1, c);
  }
  return json.append(1, '"');
}
#endif

bool inRange(byte value, byte first, byte last) { return value >= first && value <= last; }

} // namespace

DSCkeybushome *alarmPanelPtr;
#if defined(ESPHOME_MQTT)
std::function<void(const std::string &, JsonObject)> mqtt_callback;
#endif

// ---------------------------------------------------------------------------------------------------
// 2. Sensor publishing
// ---------------------------------------------------------------------------------------------------

// Sensors are found by their type id, for example "ac", "rdy_1" or "ln1_2". num is the partition number
// that becomes the suffix, or 0 for sensors without one.

void DSCkeybushome::publishBinaryState(const std::string &idstr, uint8_t num, bool open)
{
  std::string id = idstr;
  if (num)
    id += "_" + std::to_string(num);

  sensorObjType *s = getSensorObj(id.c_str());
  if (s != nullptr && s->entity != nullptr && s->is_binary)
    static_cast<binary_sensor::BinarySensor *>(s->entity)->publish_state(open);
}

void DSCkeybushome::publishTextState(const std::string &idstr, uint8_t num, std::string *text, bool onlyChanges)
{
  std::string id = idstr;
  if (num)
    id += "_" + std::to_string(num);

  sensorObjType *s = getSensorObj(id.c_str());
  if (s == nullptr || s->entity == nullptr || s->is_binary)
    return;

  // ESPHome sends every publish to its clients, even if the text is the same
  auto *ts = static_cast<text_sensor::TextSensor *>(s->entity);
  if (!onlyChanges || forceRefresh || ts->get_raw_state() != *text)
    ts->publish_state(*text);
}

// ---------------------------------------------------------------------------------------------------
// 3. Construction and configuration
// ---------------------------------------------------------------------------------------------------

DSCkeybushome::DSCkeybushome(byte dscClockPin, byte dscReadPin, byte dscWritePin, bool invertWrite)
    : dscClockPin(dscClockPin), dscReadPin(dscReadPin), dscWritePin(dscWritePin), invertWrite(invertWrite)
{
  alarmPanelPtr = this;
#if defined(USE_MQTT)
  mqtt_callback = on_json_message_callback;
#endif
}

void DSCkeybushome::stop() { disconnectKeybus(); }

void DSCkeybushome::set_accessCode(const char *ac) { accessCode = ac; }
void DSCkeybushome::set_maxZones(int mz) { maxZones = mz; }
void DSCkeybushome::set_userCodes(const char *uc) { userCodes = uc; }
void DSCkeybushome::set_debug(uint8_t db) { debug = db; }
void DSCkeybushome::set_trouble_fetch(bool fetch) { troubleFetch = fetch; }
void DSCkeybushome::set_trouble_fetch_cmd(const char *cmd) { fetchCmd = cmd; }

// Values that aren't a partition are ignored, because the default partition is used as an array index.
void DSCkeybushome::set_defaultPartition(uint8_t dp)
{
  if (dp >= 1 && dp <= dscPartitions)
    defaultPartition = dp;
}

void DSCkeybushome::set_expanderAddr(uint8_t addr)
{
#if !defined(DISABLE_EXPANDER)
  dsc.addModule(addr);
#endif
}

// Sets the time between full refreshes, in seconds. The minimum is 60. 0 turns the trouble fetch off.
void DSCkeybushome::set_refresh_time(uint32_t rt)
{
  constexpr uint32_t maxSeconds = UINT32_MAX / 1000;
  if (rt == 0)
    troubleFetch = false;
  else if (rt < 60)
    refreshTimeSetting = 60 * 1000;
  else
    refreshTimeSetting = (rt < maxSeconds ? rt : maxSeconds) * 1000;
}

void DSCkeybushome::set_default_partition(int32_t partition)
{
  if (partition > 0 && partition <= dscPartitions)
  {
    defaultPartition = partition;
    dsc.currentDefaultPartition = partition;
  }
}

// ---------------------------------------------------------------------------------------------------
// 4. Zone/sensor records
//
// zoneStatus holds one record per configured sensor and one per zone the panel reports as enabled.
// Records with zone == 0 are sensors that don't belong to a zone.
// ---------------------------------------------------------------------------------------------------

// Returns the record of a zone. z is 0-based (0 to maxZones-1).
// An unknown zone is added if create is set. Otherwise the result is a blank scratch record, so callers can
// always use the pointer. Pointers become invalid when a record is added.
DSCkeybushome::sensorObjType *DSCkeybushome::getZone(byte z, bool create)
{
  auto it = std::find_if(zoneStatus.begin(), zoneStatus.end(), [z](const sensorObjType &f) { return f.zone == z + 1; });
  if (it != zoneStatus.end())
    return &(*it);

  sensorObjType_NULL = sensorObjType_INIT;
  return create ? createZone(z + 1) : &sensorObjType_NULL;
}

// Returns the record of a sensor by its type id, or nullptr.
DSCkeybushome::sensorObjType *DSCkeybushome::getSensorObj(const char *id_type)
{
  auto it = std::find_if(zoneStatus.begin(), zoneStatus.end(),
                         [id_type](const sensorObjType &f) { return strcmp(f.id_type, id_type) == 0; });
  return it != zoneStatus.end() ? &(*it) : nullptr;
}

// Returns the type id of this sensor, or "" if it is not one of ours.
const char *DSCkeybushome::getIdType(const EntityBase *entity)
{
  if (entity == nullptr)
    return "";
  auto it = std::find_if(zoneStatus.begin(), zoneStatus.end(),
                         [entity](const sensorObjType &f) { return f.entity == entity; });
  return it != zoneStatus.end() ? it->id_type : "";
}

const char *get_id_type(const EntityBase *entity)
{
  return alarmPanelPtr != nullptr ? alarmPanelPtr->getIdType(entity) : "";
}

// Adds a record for a zone that has no sensor. z is 1-based.
DSCkeybushome::sensorObjType *DSCkeybushome::createZone(uint16_t z, uint8_t p)
{
  sensorObjType n = sensorObjType_INIT;
  n.zone = z;
  n.enabled = true;
  n.partition = p;

  zoneStatus.push_back(n);
  return &zoneStatus.back();
}

// Registers an ESPHome sensor. entity is a BinarySensor or TextSensor, as told by is_binary. The type id says
// what to publish to it: "z<number>" is a zone, see the defines in dscAlarm.h for the others.
void DSCkeybushome::createSensorFromObj(EntityBase *entity, uint8_t p, const char *id_type, bool is_binary)
{
  if (strcmp(id_type, "") == 0)
    return;

  int z = 0;
  MatchState ms;
  ms.Target((char *)id_type);
  if (ms.Match("^[zZ](%d+)$") == REGEXP_MATCHED && is_binary)
  {
    char buf[20];
    ms.GetCapture(buf, 0);
    z = toInt(buf, 10);
  }

  sensorObjType s = sensorObjType_INIT;
  s.zone = z;
  s.entity = entity;
  s.enabled = true;
  s.partition = p;
  s.is_binary = is_binary;
  s.id_type = id_type;

  if (z)
  {
    sensorObjType *n = getZone(z - 1);
    if (n->zone == z) // the zone has a record already
    {
      if (n->entity == nullptr)
      {
        n->is_binary = s.is_binary;
        n->id_type = s.id_type;
        n->entity = s.entity;
      }
      if (!n->partition)
        n->partition = p;
      return;
    }
  }

  zoneStatus.push_back(s);
  ESP_LOGD(TAG, "CreateSensorFromOjb: added zone %d with id_code: %s", zoneStatus.back().zone, s.id_type);
}

// Returns the name of the sensor of a zone (1-based), or "" if there is none.
// With append, the zone number is added: "Front door (1)".
std::string DSCkeybushome::getZoneName(int zone, bool append)
{
  if (zone < 1 || zone > maxZones)
    return "";

  auto it =
      std::find_if(zoneStatus.begin(), zoneStatus.end(), [zone](const sensorObjType &f) { return f.zone == zone; });
  if (it == zoneStatus.end() || it->entity == nullptr)
    return "";

  std::string name;
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 11, 0)
  char name_buf[ENTITY_NAME_BUF_SIZE];
  name = it->entity->get_name_to(name_buf).c_str();
#else
  name = it->entity->get_name().c_str();
#endif

  if (append)
    name.append(" (").append(std::to_string(zone)).append(")");
  return name;
}

// Looks up an access code number in userCodes, a list like "1:Bob,2:Alice". Names are cut at 24 characters.
// With append, the number is added to the name. If there is no name, the result is the number when returncode
// is set and "" otherwise.
std::string DSCkeybushome::getUserName(int usercode, bool append, bool returncode)
{
  const std::string code = std::to_string(usercode);

  if (userCodes && *userCodes)
  {
    std::string remaining = userCodes;
    remaining.append(",");
    size_t end;
    while ((end = remaining.find(',')) != std::string::npos)
    {
      const std::string entry = remaining.substr(0, end);
      const size_t separator = entry.find(':');
      if (entry.substr(0, separator) == code)
      {
        std::string name = entry.substr(separator + 1).substr(0, 24);
        if (append)
          name.append(" (").append(code).append(")");
        return name;
      }
      remaining.erase(0, end + 1);
    }
  }
  return returncode ? code : "";
}

// Clears the alarm flag of the partition's zones. Zones without a partition could belong to any of them, so those
// are only cleared while no partition is in alarm.
void DSCkeybushome::clearZoneAlarms(byte partition)
{
  const bool anyAlarm = std::any_of(dsc.alarm, dsc.alarm + dscPartitions, [](bool alarm) { return alarm; });
  for (int zone = 0; zone < maxZones; zone++)
  {
    sensorObjType *zt = getZone(zone);
    if (zt->partition == partition || (zt->partition == 0 && !anyAlarm))
      zt->alarm = false;
  }
  publishZoneAlarm(" ", partition);
}

// Clears the bypass flag of the partition's zones, and of zones without a partition.
void DSCkeybushome::clearZoneBypass(byte partition)
{
  for (int zone = 0; zone < maxZones; zone++)
  {
    sensorObjType *zt = getZone(zone);
    if (zt->partition == partition || zt->partition == 0)
      zt->bypassed = false;
  }
}

// ---------------------------------------------------------------------------------------------------
// 5. Setup and Keybus start
// ---------------------------------------------------------------------------------------------------

// Shown in the log after a boot, and each time someone connects to the log
void DSCkeybushome::dump_config()
{
  ESP_LOGCONFIG(TAG, "DSC alarm panel, version " DSC_PANEL_VERSION);
#if defined(USE_TIME)
  time::RealTimeClock::dump_config();
#endif
}

void DSCkeybushome::setup()
{
  eventStatusMsg.reserve(64);
  set_update_interval(8); // set looptime to 8ms

#if defined(ESPHOME_MQTT)
  topic_prefix = mqtt::global_mqtt_client->get_topic_prefix();
  mqtt::MQTTDiscoveryInfo mqttDiscInfo = mqtt::global_mqtt_client->get_discovery_info();
  std::string discovery_prefix = mqttDiscInfo.prefix;
  topic = discovery_prefix + "/alarm_control_panel/" + topic_prefix + "/config";
  mqtt::global_mqtt_client->subscribe_json(topic_prefix + setalarmcommandtopic, mqtt_callback);
#endif

#if defined(USE_API)
#if defined(USE_API_CUSTOM_SERVICES) || defined(USE_API_SERVICES)
  register_service(&DSCkeybushome::set_alarm_state, "set_alarm_state", {"state", "code", "partition"});
  register_service(&DSCkeybushome::alarm_disarm, "alarm_disarm", {"code"});
#if defined(USE_TIME)
  register_service(&DSCkeybushome::set_panel_time, "set_panel_time", {});
#endif
  register_service(&DSCkeybushome::set_panel_time_manual, "set_panel_time_manual",
                   {"year", "month", "day", "hour", "minute"});
  register_service(&DSCkeybushome::alarm_arm_home, "alarm_arm_home");
  register_service(&DSCkeybushome::alarm_arm_night, "alarm_arm_night", {"code"});
  register_service(&DSCkeybushome::alarm_arm_away, "alarm_arm_away");
  register_service(&DSCkeybushome::alarm_trigger_panic, "alarm_trigger_panic");
  register_service(&DSCkeybushome::alarm_trigger_fire, "alarm_trigger_fire");
  register_service(&DSCkeybushome::alarm_keypress, "alarm_keypress", {"keys"});
  register_service(&DSCkeybushome::alarm_keypress_partition, "alarm_keypress_partition", {"keys", "partition"});
  register_service(&DSCkeybushome::set_zone_fault, "set_zone_fault", {"zone", "fault"});
#else
#error "Missing 'custom_services: true' line in the api: section"
#endif
#endif // USE_API

  publishSystemStatus(FC(STATUS_OFFLINE));
  forceDisconnect = false;

#ifdef MODULESUPERVISION
  dsc.enableModuleSupervision = true;
#endif
#if !defined(DISABLE_EXPANDER)
  dsc.addModule(expanderAddr1);
  dsc.addModule(expanderAddr2);
#endif
  dsc.maxZones = maxZones;
  dsc.resetStatus();
  dsc.processModuleData = true;

  // Give every sensor a first value. The Keybus itself is started later, see startKeybus().
  for (int p = 0; p < dscPartitions; p++)
  {
    partitionStatus[p] = {};
    publishBeeps("0", p + 1);
    publishPartitionMsg("No messages", p + 1);
    publishPartitionStatus("No messages", p + 1);
    publishLine1(FC("ESP Module Start"), p + 1);
    publishLine2(" ", p + 1);
    publishUserArmingDisarming(" ", p + 1);
    publishZoneAlarm(" ", p + 1);
  }
  for (byte &group : programZones)
    group = 0;

  system1 = 0;
  system0 = 0;
  publishTroubleMsgStatus("No messages");
  publishEventInfo(FC("ESP module start"));
  publishZoneMsgStatus("No messages");
}

// Starts the Keybus interrupts. Called from the main loop once the network is up.
void DSCkeybushome::startKeybus()
{
#ifdef USE_ESP_IDF
  // The interrupts run on the core that sets them up, so do that from a task on the second core if there is one.
  esp_chip_info_t info;
  esp_chip_info(&info);
  ESP_LOGI(TAG, "Cores: %d", info.cores);
  ESP_LOGI(TAG, "Running on core %d", xPortGetCoreID());
  uint8_t core = info.cores > 1 ? 1 : 0;
  xTaskCreatePinnedToCore(this->setupTask, // function
                          "setupTask",     // name
                          3000,            // stack size
                          (void *)this,    // argument
                          10,              // priority
                          NULL,            // handle, not needed
                          core);           // core to run on
#else
  dsc.begin(dscClockPin, dscReadPin, dscWritePin, invertWrite);
#endif
}

#ifdef USE_ESP_IDF
// Starts the Keybus interrupts on the core this task is pinned to. They keep running when the task ends.
void DSCkeybushome::setupTask(void *args)
{
  DSCkeybushome *_this = (DSCkeybushome *)args;
  dsc.begin(_this->dscClockPin, _this->dscReadPin, _this->dscWritePin, _this->invertWrite);
  vTaskDelete(NULL); // frees the stack
}
#endif

// ---------------------------------------------------------------------------------------------------
// 6. Commands from the user (services, MQTT, key presses)
// ---------------------------------------------------------------------------------------------------

// Sets the panel clock from the ESPHome time source.
void DSCkeybushome::set_panel_time()
{
#if defined(USE_TIME)
  ESPTime rtc = now();
  if (!rtc.is_valid())
    return;
  ESP_LOGI(TAG, "Setting panel time...");
  dsc.setDateTime(rtc.year, rtc.month, rtc.day_of_month, rtc.hour, rtc.minute);
#endif
}

void DSCkeybushome::set_panel_time_manual(int32_t year, int32_t month, int32_t day, int32_t hour, int32_t minute)
{
  ESP_LOGI(TAG, "Setting panel time - manual...");
  dsc.setDateTime(year, month, day, hour, minute);
}

// Opens or closes a zone of the emulated zone expander.
void DSCkeybushome::set_zone_fault(int32_t zone, bool fault)
{
#if !defined(DISABLE_EXPANDER)
  ESP_LOGI(TAG, "Setting Zone Fault: %ld,%d", (long)zone, fault);
  dsc.setZoneFault(zone, fault);
#endif
}

void DSCkeybushome::alarm_disarm(std::string code) { set_alarm_state("D", code, defaultPartition); }
void DSCkeybushome::alarm_arm_home() { set_alarm_state("S", "", defaultPartition); }
void DSCkeybushome::alarm_arm_night(std::string code) { set_alarm_state("N", code, defaultPartition); }
void DSCkeybushome::alarm_arm_away() { set_alarm_state("W", "", defaultPartition); }
void DSCkeybushome::alarm_trigger_fire() { set_alarm_state("F", "", defaultPartition); }
void DSCkeybushome::alarm_trigger_panic() { set_alarm_state("P", "", defaultPartition); }

// Tells if a partition (1-based) exists, and logs it if not. Partitions in service calls and MQTT messages can be
// any number, and they are used as an array index.
bool DSCkeybushome::isValidPartition(int32_t partition)
{
  if (partition >= 1 && partition <= dscPartitions)
    return true;
  ESP_LOGI(TAG, "Ignoring command for invalid partition %ld", (long)partition);
  return false;
}

// Arms, disarms or triggers a partition. partition 0 is the default partition.
//   S = arm stay, A or W = arm away, N = arm night, D = disarm (needs code), F = fire, P = panic
// Arming night needs accessCode to be configured. The code argument is only used to disarm.
// An invalid partition is logged and ignored.
void DSCkeybushome::set_alarm_state(std::string state, std::string code, int32_t partition)
{
  if (!partition)
    partition = defaultPartition;

  ESP_LOGI(TAG, "Setting Alarm state: %s to partition %ld", state.c_str(), (long)partition);
  if (!isValidPartition(partition))
    return;

  partitionType &ps = partitionStatus[partition - 1];
  if (ps.locked)
    return;

  const bool canArm = !dsc.armed[partition - 1] && !dsc.exitDelay[partition - 1];

  if (state == "S" && canArm)
  {
    if (debug > 1)
      ESP_LOGI(TAG, "Arming stay");
    dsc.write('s', partition);
  }
  else if ((state == "A" || state == "W") && canArm)
  {
    if (debug > 1)
      ESP_LOGI(TAG, "Arming away");
    dsc.write('w', partition);
  }
  else if (state == "N" && canArm)
  {
    if (debug > 1)
      ESP_LOGI(TAG, "Arming night");
    dsc.write('n', partition);
  }
  else if (state == "F")
  {
    dsc.write('f', partition);
  }
  else if (state == "P")
  {
    dsc.write('p', partition);
  }
  else if (state == "D" && !canArm)
  {
    if (isAccessCode(code))
    {
      if (debug > 1)
        ESP_LOGI(TAG, "Disarming ... ");
      dsc.write(code.c_str(), partition);
    }
    else
      ESP_LOGE(TAG, "Not disarming: the access code must have 4 or 6 digits");
  }
  ps.keyPressTime = millis();
}

void DSCkeybushome::alarm_keypress(std::string keystring) { alarm_keypress_partition(keystring, defaultPartition); }

// Sends keys to a partition. partition 0 is the default partition. A single key also drives the emulated
// menus, a longer string is sent to the panel as it is. "R" refreshes all sensors instead.
// An invalid partition is logged and ignored.
void DSCkeybushome::alarm_keypress_partition(std::string keystring, int32_t partition)
{
  if (!partition)
    partition = defaultPartition;
  if (keystring == "R")
  {
    forceRefresh = true;
    return;
  }
  if (!isValidPartition(partition))
    return;

  partitionType &ps = partitionStatus[partition - 1];
  // The keys can hold an access code, so they are only logged at the highest debug level.
  if (debug > 3)
    ESP_LOGI(TAG, "Writing keys: %s to partition %ld, partition disabled: %d , partition locked: %d", keystring.c_str(),
             (long)partition, dsc.disabled[partition - 1], ps.locked);
  else if (debug > 0)
    ESP_LOGI(TAG, "Writing keys to partition %ld, partition disabled: %d , partition locked: %d", (long)partition,
             dsc.disabled[partition - 1], ps.locked);

  ps.keyPressTime = millis();
  if (keystring.length() == 1)
  {
    processMenu(keystring[0], partition);
  }
  else
  {
    if (!ps.locked)
      dsc.write(keystring.c_str(), partition);
    setStatus(partition - 1, true);
  }
}

#if defined(ESPHOME_MQTT)
void DSCkeybushome::on_json_message_callback(const std::string &topic, JsonObject payload)
{
  alarmPanelPtr->on_json_message(topic, payload);
}

// Handles a message on <prefix>/alarm/set. It holds one of these, with an optional "partition":
//   {"state": "...", "code": "..."}, {"keys": "..."} or {"zone": 5, "fault": true}
// "fault" can also be the text "ON" or "OFF".
void DSCkeybushome::on_json_message(const std::string &topic, JsonObject payload)
{
  if (topic.find(setalarmcommandtopic) == std::string::npos)
    return;

  int partition = 0;
  if (payload["partition"].is<int>())
    partition = payload["partition"];

  if (payload["state"].is<std::string>())
  {
    const char *code = "";
    if (payload["code"].is<std::string>())
      code = payload["code"];
    std::string state = payload["state"];
    set_alarm_state(state, code, partition);
  }
  else if (payload["keys"].is<std::string>())
  {
    std::string keys = payload["keys"];
    alarm_keypress_partition(keys, partition);
  }
  else if (payload["zone"].is<int>())
  {
    const int zone = payload["zone"];
    if (payload["fault"].is<bool>())
    {
      const bool fault = payload["fault"];
      set_zone_fault(zone, fault);
    }
    else if (payload["fault"].is<std::string>())
    {
      std::string fault = payload["fault"];
      toLower(&fault);
      if (fault == "on" || fault == "true" || fault == "1")
        set_zone_fault(zone, true);
      else if (fault == "off" || fault == "false" || fault == "0")
        set_zone_fault(zone, false);
    }
  }
}
#endif

bool DSCkeybushome::isInt(std::string s, int base)
{
  if (s.empty() || std::isspace(s[0]))
    return false;
  char *end;
  strtol(s.c_str(), &end, base);
  return *end == 0;
}

long int DSCkeybushome::toInt(std::string s, int base)
{
  if (s.empty() || std::isspace(s[0]))
    return 0;
  return strtol(s.c_str(), nullptr, base);
}

// ---------------------------------------------------------------------------------------------------
// 7. Keypad menus: handling of key presses
//
// The panel only sends status codes. The menu texts and the selected item are kept here, in
// partitionStatus[].currentSelection, and '*' sends the number of the selected item to the panel.
// ---------------------------------------------------------------------------------------------------

// Handles one key press on a partition (1-based, 0 is the default partition).
void DSCkeybushome::processMenu(byte key, byte partition)
{
  if (partition < 1)
    partition = defaultPartition;

  partitionType &ps = partitionStatus[partition - 1];
  byte &selection = ps.currentSelection;
  const byte status = dsc.status[partition - 1];

  if (ps.locked) // another keypad is using the menus
  {
    publishLine1(FC("System"), partition);
    publishLine2(FC("not available"), partition);
    return;
  }

  if (ps.digits > 0)
  {
    enterProgramData(key, partition);
    return;
  }

  if (key == '#') // leave the menus
  {
    selection = SELECTION_NONE;
    ps.selectedZone = 0;
    ps.eventViewer = false;
    activePartition = defaultPartition;
    ps.responseStatus = RESPONSE_SKIP_NEXT;
    dsc.write(key, partition);
    return;
  }

  if (status < KP_FIRST_ARMED)
  {
    if (key == '<' || key == '>')
    {
      if (dsc.keybusVersion1)
        return; // older versions don't support top level navigation
      if (key == '<')
        getPreviousMainOption(partition);
      else
        getNextMainOption(partition);
    }
    dsc.write(key, partition);
    setStatus(partition - 1, true);
    return;
  }

  switch (status)
  {
  case KP_MAIN_MENU:
    if (key == '<' || key == '>')
    {
      selection = key == '<' ? previousItem(selection, mmsize) : nextItem(selection, mmsize);
      if (selection == 8) // skip the empty item
        selection += key == '<' ? -1 : 1;
      publishLine2(FC(mainMenu[selection]), partition);
    }
    else if (key == '*' && selection > 0)
    {
      dsc.write(key, partition);
      const byte item = selection % (mmsize - 1); // the last item is number 0
      selection = 0;
      writeNumber("%d", item, partition);
    }
    else
    {
      dsc.write(key, partition);
      selection = 0;
    }
    return;

  case KP_TROUBLE_MENU: processOptionMenu(key, partition, troubleMenu, tmsize); return;

  case KP_SERVICE_MENU: processOptionMenu(key, partition, serviceMenu, smsize); return;

  case KP_USER_MENU:
    if (ps.eventViewer)
      break; // the panel handles the keys while it shows events
    if (key == '<' || key == '>')
    {
      selection = key == '<' ? previousItem(selection, umsize) : nextItem(selection, umsize);
      publishLine2(FC(userMenu[selection]), partition);
    }
    else if (key == '*' && selection == EVENT_VIEWER_ITEM)
    {
      ps.eventViewer = true;
      activePartition = partition;
      dsc.write('b', partition);
    }
    else if (key == '*' && selection > 0)
    {
      const byte item = selection % (umsize - 1);
      selection = 0;
      writeNumber("%d", item, partition);
    }
    else
    {
      dsc.write(key, partition);
      selection = 0;
    }
    return;

  case KP_ALARM_MEMORY:
  case KP_LOW_BATTERY_ZONES:
  case KP_FAULTED_ZONES:
  case KP_TAMPERED_ZONES:
  case KP_LOW_BATTERY_KEYPADS:
  case KP_LOW_BATTERY_KEYFOBS:
    if (key == '>')
      selection = getNextOption(selection);
    else if (key == '<')
      selection = getPreviousOption(selection);
    else
      selection = 0;
    dsc.write(key, partition);
    setStatus(partition - 1, true);
    return;

  case KP_ACCESS_CODE_MENU:
    if (key == '*')
    {
      writeNumber("%02d", selection, partition);
    }
    else
    {
      if (key == '>')
        selection = getNextUserCode(selection);
      else if (key == '<')
        selection = getPreviousUserCode(selection);
      else
        selection = 0;
      dsc.write(key, partition);
    }
    setStatus(partition - 1, true);
    return;

  case KP_ALARM:
    if (key == '>')
      selection = getNextAlarmedZone(selection, partition);
    else if (key == '<')
      selection = getPreviousAlarmedZone(selection, partition);
    else
      selection = 0;
    dsc.write(key, partition);
    setStatus(partition - 1, true);
    return;

  case KP_BYPASS_MENU:
    if (key == '*')
    {
      writeNumber("%02d", selection, partition);
    }
    else
    {
      if (key == '>')
        selection = getNextEnabledZone(selection, partition);
      else if (key == '<')
        selection = getPreviousEnabledZone(selection, partition);
      else
        selection = 0;
      dsc.write(key, partition);
    }
    setStatus(partition - 1, true);
    return;

  case KP_OUTPUT_MENU:
    if (key == '<' || key == '>')
    {
      selection = key == '<' ? previousItem(selection, omsize) : nextItem(selection, omsize);
      publishLine2(FC(outputMenu[selection]), partition);
      dsc.write(key, partition);
    }
    else if (key == '*' && selection > 0)
    {
      const byte item = selection;
      selection = 0;
      writeNumber("%d", item, partition);
    }
    else
    {
      selection = 0;
      dsc.write(key, partition);
    }
    setStatus(partition - 1, true);
    return;
  }

  // No menu of ours: pass the key on
  dsc.write(key, partition);
  setStatus(partition - 1, false);
}

// Handles a key in the trouble and service menus, where the panel tells which items apply.
void DSCkeybushome::processOptionMenu(byte key, byte partition, const char *const *items, byte count)
{
  byte &selection = partitionStatus[partition - 1].currentSelection;

  if (key == '*' && selection > 0)
  {
    const byte item = selection;
    selection = 0;
    writeNumber("%d", item, partition);
  }
  else if (key == '<' || key == '>')
  {
    selection = key == '<' ? getPreviousOption(selection) : getNextOption(selection);
    if (selection < count)
      publishLine2(FC(items[selection]), partition);
  }
  else
  {
    selection = 0;
    dsc.write(key, partition);
  }
}

// Handles a key while a multi digit field is shown. The digits are edited in dsc.pgmBuffer and sent when
// the field is complete:
//   0-9    enter a digit and move on
//   < >    move between the digits
//   *      in hex fields: switch between entry of 0-9 and of A-F, where 1-6 stand for A-F
//   #      send a hex field, or leave the field
void DSCkeybushome::enterProgramData(byte key, byte partition)
{
  partitionType &ps = partitionStatus[partition - 1];
  const char *tpl = dataEntryTemplate(dsc.status[partition - 1]);

  if (key == '#')
  {
    ps.newData = false;
    if (ps.hex && ps.digits > 2)
      dsc.setLCDSend(partition, (ps.digits > 8));
    else
      dsc.write(key, partition);
    return;
  }

  if (key == '>')
  {
    getNextIdx(tpl, partition);
    if (ps.editIdx == 0 && (!ps.hex || ps.digits < 3)) // moved past the last digit
    {
      dsc.setLCDSend(partition);
      ps.newData = false;
      return;
    }
  }
  else if (key == '<')
  {
    getPrevIdx(tpl, partition);
  }
  else if (key == '*')
  {
    if (!ps.hex)
    {
      dsc.write(key, partition);
      return;
    }
    ps.hexMode = !ps.hexMode;
  }
  else
  {
    if (ps.decimalInput)
    {
      int num = 0;
      decimalInputBuffer[ps.editIdx] = key;
      sscanf(decimalInputBuffer, "%d", &num);
      dsc.pgmBuffer.data[0] = num;
    }
    else
    {
      char digit = key - '0';
      if (ps.hexMode) // 1-6 stand for A-F
      {
        if (digit < 1 || digit > 6)
          return;
        digit += 9;
      }

      auto &data = dsc.pgmBuffer.data[dataEntryByte(ps.editIdx)];
      if (ps.editIdx % 2)
        data = (data & 0xF0) | digit;
      else
        data = (data & 0x0F) | (digit << 4);
    }

    getNextIdx(tpl, partition);
    if (ps.editIdx == 0 && ps.digits < 32) // that was the last digit
    {
      dsc.setLCDSend(partition);
      ps.newData = false;
      return;
    }
  }

  dsc.write("$", partition); // place holder character
  setStatus(partition - 1, true);
}

// Moves to the previous digit of a data entry field, skipping the gaps in the template.
void DSCkeybushome::getPrevIdx(const char *tpl, byte partition)
{
  partitionType &ps = partitionStatus[partition - 1];
  int count = 0;
  do
  {
    ps.editIdx = ps.editIdx > 0 ? ps.editIdx - 1 : ps.digits - 1;
    count++;
  } while (tpl[ps.editIdx] != 'X' && count <= ps.digits);
}

// Moves to the next digit of a data entry field, skipping the gaps in the template.
void DSCkeybushome::getNextIdx(const char *tpl, byte partition)
{
  partitionType &ps = partitionStatus[partition - 1];
  int count = 0;
  do
  {
    ps.editIdx = ps.editIdx + 1 < ps.digits ? ps.editIdx + 1 : 0;
    count++;
  } while (tpl[ps.editIdx] != 'X' && count <= ps.digits);
}

// Sends a number as key presses.
void DSCkeybushome::writeNumber(const char *format, byte number, byte partition)
{
  char keys[5];
  snprintf(keys, sizeof(keys), format, number);
  dsc.write(keys, partition);
}

// ---------------------------------------------------------------------------------------------------
// 8. Keypad menus: finding the next/previous item
//
// Zones and options are 1-based here, 0 means "none" or "start from the beginning".
// ---------------------------------------------------------------------------------------------------

// The options are the bits the panel set in its last menu response (programZones). They stand for zones,
// troubles or access codes, depending on the menu.

// Tells if an access code is programmed, while the access code menu is shown.
bool DSCkeybushome::checkUserCode(byte code)
{
  for (byte group = 0; group < dscZones; group++)
  {
    for (byte bit = 0; bit < 8; bit++)
    {
      if (bitRead(programZones[group], bit) && bit + 1 + (group * 8) == code)
        return true;
    }
  }
  return false;
}

// Returns the options that are set as text.
std::string DSCkeybushome::getOptionsString()
{
  std::string options = " ";
  for (byte group = 0; group < dscZones; group++)
  {
    for (byte bit = 0; bit < 8; bit++)
    {
      if (bitRead(programZones[group], bit))
        options.append(std::to_string(bit + 1 + (group * 8)));
    }
  }
  return options;
}

// Next option after start, wrapping around at the end. 0 if there are none.
byte DSCkeybushome::getNextOption(byte start)
{
  const byte after = start >= maxZones ? 0 : start;
  for (byte group = 0; group < dscZones; group++)
  {
    for (byte bit = 0; bit < 8; bit++)
    {
      const byte option = bit + 1 + (group * 8);
      if (bitRead(programZones[group], bit) && option > after)
        return option;
    }
  }
  return start > 0 ? getNextOption(0) : 0;
}

// Previous option before start, wrapping around at the beginning. 0 if there are none.
byte DSCkeybushome::getPreviousOption(byte start)
{
  const int before = start > 0 ? start : maxZones + 1;
  for (int group = dscZones - 1; group >= 0; group--)
  {
    for (int bit = 7; bit >= 0; bit--)
    {
      const byte option = bit + 1 + (group * 8);
      if (bitRead(programZones[group], bit) && option < before)
        return option;
    }
  }
  return start > 0 ? getPreviousOption(0) : 0;
}

byte DSCkeybushome::getNextUserCode(byte start) { return start < MAX_USER_CODE ? start + 1 : 1; }

byte DSCkeybushome::getPreviousUserCode(byte start) { return start > 1 ? start - 1 : MAX_USER_CODE; }

// Next zone after start that matches, without wrapping around: 0 if there is none.
template <typename Match> byte DSCkeybushome::findNextZone(byte start, Match match)
{
  if (start >= maxZones)
    start = 0;
  for (int zone = start; zone < maxZones; zone++)
  {
    if (match(*getZone(zone)))
      return zone + 1;
  }
  return 0;
}

// Previous zone before start that matches, without wrapping around: 0 if there is none.
// Use maxZones + 1 to start with the last zone.
template <typename Match> byte DSCkeybushome::findPreviousZone(int start, Match match)
{
  for (int zone = start - 2; zone >= 0; zone--)
  {
    if (match(*getZone(zone)))
      return zone + 1;
  }
  return 0;
}

byte DSCkeybushome::getNextOpenZone(byte start, byte partition)
{
  return findNextZone(start,
                      [partition](const sensorObjType &z) { return z.enabled && z.partition == partition && z.open; });
}

byte DSCkeybushome::getPreviousOpenZone(byte start, byte partition)
{
  const int before = start == 0 || start > maxZones ? maxZones + 1 : start;
  return findPreviousZone(before, [partition](const sensorObjType &z)
                          { return z.enabled && z.partition == partition && z.open; });
}

byte DSCkeybushome::getNextEnabledZone(byte start, byte partition)
{
  return findNextZone(start, [partition](const sensorObjType &z) { return z.partition == partition && z.enabled; });
}

// Wraps around at the first zone.
byte DSCkeybushome::getPreviousEnabledZone(byte start, byte partition)
{
  auto match = [partition](const sensorObjType &z) { return z.partition == partition && z.enabled; };
  const int before = start < 2 || start > maxZones ? maxZones + 1 : start;
  const byte zone = findPreviousZone(before, match);
  return zone ? zone : findPreviousZone(maxZones + 1, match);
}

byte DSCkeybushome::getNextAlarmedZone(byte start, byte partition)
{
  return findNextZone(start, [partition](const sensorObjType &z) { return z.partition == partition && z.alarm; });
}

// Wraps around at the first zone.
byte DSCkeybushome::getPreviousAlarmedZone(byte start, byte partition)
{
  auto match = [partition](const sensorObjType &z) { return z.partition == partition && z.alarm; };
  const int before = start < 2 || start > maxZones ? maxZones + 1 : start;
  const byte zone = findPreviousZone(before, match);
  return zone ? zone : findPreviousZone(maxZones + 1, match);
}

// Status menu, '>' key. Moves to the next page that has something to show:
// ready -> troubles -> bypassed zones -> alarms -> open zones (one at a time) -> ready
void DSCkeybushome::getNextMainOption(byte partition)
{
  partitionType &ps = partitionStatus[partition - 1];

  if (ps.currentSelection > PAGE_OPEN_ZONES)
  {
    ps.currentSelection = 0;
    return;
  }
  if (ps.currentSelection == PAGE_OPEN_ZONES)
  {
    ps.selectedZone = getNextOpenZone(ps.selectedZone, partition);
    if (ps.selectedZone)
      return;
  }

  const byte lights = dsc.lights[partition - 1];
  byte page = 0;
  if (ps.currentSelection < PAGE_TROUBLE && (lights & LIGHT_TROUBLE))
    page = PAGE_TROUBLE;
  else if (ps.currentSelection < PAGE_BYPASS && (lights & LIGHT_BYPASS))
    page = PAGE_BYPASS;
  else if (ps.currentSelection < PAGE_ALARMS && getNextAlarmedZone(0, partition))
    page = PAGE_ALARMS;
  else if (ps.currentSelection < PAGE_OPEN_ZONES)
    page = PAGE_OPEN_ZONES;

  ps.currentSelection = page;
  ps.selectedZone = 0;
}

// Status menu, '<' key. Goes through the same pages as getNextMainOption() the other way around.
void DSCkeybushome::getPreviousMainOption(byte partition)
{
  partitionType &ps = partitionStatus[partition - 1];

  if (ps.currentSelection > PAGE_OPEN_ZONES)
  {
    ps.currentSelection = 0;
    ps.selectedZone = 0;
    return;
  }
  if (ps.currentSelection == PAGE_OPEN_ZONES)
  {
    ps.selectedZone = getPreviousOpenZone(ps.selectedZone, partition);
    if (ps.selectedZone)
      return;
  }

  const byte lights = dsc.lights[partition - 1];
  byte page = 0;
  if (ps.currentSelection < PAGE_TROUBLE) // from the ready page: wrap around to the last page
    page = PAGE_OPEN_ZONES;
  else if (ps.currentSelection > PAGE_ALARMS && getNextAlarmedZone(0, partition))
    page = PAGE_ALARMS;
  else if (ps.currentSelection > PAGE_BYPASS && (lights & LIGHT_BYPASS))
    page = PAGE_BYPASS;
  else if (ps.currentSelection > PAGE_TROUBLE && (lights & LIGHT_TROUBLE))
    page = PAGE_TROUBLE;

  ps.currentSelection = page;
  ps.selectedZone = 0;
}

// ---------------------------------------------------------------------------------------------------
// 9. Main loop
// ---------------------------------------------------------------------------------------------------

void DSCkeybushome::update()
{
  if (forceDisconnect)
    return;

#if defined(ESPHOME_MQTT)
  static bool firstrunmqtt = true;
  if (firstrunmqtt && mqtt::global_mqtt_client->is_connected())
  {
    mqtt::global_mqtt_client->publish(
        topic, "{\"name\":\"command\", \"cmd_t\":\"" + topic_prefix + setalarmcommandtopic + "\"}", 0, 1);
    firstrunmqtt = false;
  }
#endif

  if (dsc.firstrun && network::is_connected()) // wait until the network is up before starting the interrupts
    startKeybus();

  resetBeepsAfterTimeout();
  clearKeypressAfterTimeout();
  refreshPeriodically();

  if (dsc.loop() || forceRefresh) // a valid Keybus command has been read, or everything has to be published
  {
    if (!processPanelCommand())
      return;
    forceRefresh = false;
  }

  if (!forceDisconnect && dsc.handleModule() && dsc.moduleCmd)
    processModuleCommand();
}

void DSCkeybushome::resetBeepsAfterTimeout()
{
  if ((beeps == 0 && !buzzerActive) || millis() - beepTime <= BEEP_TIMEOUT)
    return;
  beeps = 0;
  buzzerActive = false;
  for (byte partition = 1; partition <= dscPartitions; partition++)
    publishBeeps("0", partition);
  beepTime = millis();
}

// Republishes everything, and fetches the troubles, each time refreshTimeSetting has passed.
void DSCkeybushome::refreshPeriodically()
{
  static unsigned long refreshTime;
  if (!dsc.running || refreshTimeSetting == 0 || millis() - refreshTime <= refreshTimeSetting)
    return;

  refreshTime = millis();
  forceRefresh = true;
  if (dsc.trouble && !dsc.alarm[defaultPartition - 1] && canFetchTroubles())
  {
    static byte lastFetchedSystem0 = 0;
    static unsigned long lastDetailFetch = 0;
    if (system0 != 0 && system0 != lastFetchedSystem0)
    {
      // The trouble list changed while the trouble light was already on, so troubleChanged didn't fetch it
      lastFetchedSystem0 = system0;
      lastDetailFetch = millis();
      ESP_LOGD(TAG, "Trouble list changed (%02X), fetching details...", system0);
      fetchTroubles(fetchCmd);
    }
    else if ((system0 & (TROUBLE_ZONE_FAULT | TROUBLE_ZONE_TAMPER | TROUBLE_LOW_BATTERY)) &&
             millis() - lastDetailFetch > TROUBLE_DETAIL_INTERVAL)
    {
      lastDetailFetch = millis();
      ESP_LOGD(TAG, "Refreshing trouble details...");
      fetchTroubles(fetchCmd);
    }
    else
    {
      ESP_LOGD(TAG, "Periodic trouble flag fetch...");
      fetchTroubles("*2##");
    }
  }
}

// Fetching troubles types keys on the default partition, so the panel must be connected and the partition idle.
bool DSCkeybushome::canFetchTroubles()
{
  const byte p = defaultPartition - 1;
  return troubleFetch && dsc.keybusConnected && !dsc.disabled[p] && !dsc.armed[p] && !partitionStatus[p].locked &&
         !partitionStatus[p].inprogram;
}

// Opens the trouble menus on the default partition. The panel's responses are picked up by processStatus().
void DSCkeybushome::fetchTroubles(const char *keys)
{
  partitionStatus[defaultPartition - 1].keyPressTime = millis();
  dsc.write(keys, defaultPartition);
}

// Processes the panel command that was just read and publishes what changed, or everything if forceRefresh is
// set. Returns false if there is no valid data yet: forceRefresh then stays set.
bool DSCkeybushome::processPanelCommand()
{
  if (dsc.bufferOverflow)
  {
    ESP_LOGE(TAG, "Keybus buffer overflow");
    dsc.bufferOverflow = false;
  }

  if (!publishConnectionStatus())
    return false;
  if (!dsc.panelData[0])
    return false; // not valid data

  refreshAfterStart();
  yieldToSystem();
  logPanelCommand();

  processStatus();
  resetMenusAfterTimeout();

  if (!forceDisconnect && (dsc.statusChanged || forceRefresh) && dsc.panelData[0])
  {
    dsc.statusChanged = false;
    publishPowerAndTrouble();
    for (byte partition = 0; partition < dscPartitions; partition++)
      publishPartition(partition);
    publishOpenZones();
    publishZoneSummary();
    publishTroubleSummary();
  }
  return true;
}

// Publishes if the panel is connected. Returns false when the connection has just timed out.
bool DSCkeybushome::publishConnectionStatus()
{
  static unsigned long errorTime = millis();

  if (!dsc.keybusChanged && !forceRefresh)
    return true;
  dsc.keybusChanged = false;

  if (dsc.keybusConnected)
  {
    ESP_LOGD(TAG, "Panel keybus connected...");
    publishSystemStatus(FC(STATUS_ONLINE));
    errorTime = millis();
  }
  else if (millis() - errorTime > CONNECT_TIMEOUT)
  {
    errorTime = millis();
    ESP_LOGE(TAG, "Panel keybus connect timeout! Is the panel connected?");
    publishSystemStatus(FC(STATUS_OFFLINE));
    return false;
  }
  return true;
}

// Some time after the first data: publishes everything once, and later fetches the troubles once.
void DSCkeybushome::refreshAfterStart()
{
  static uint8_t step = 1;
  static unsigned long startWait = millis();

  if (step == 1 && millis() - startWait > FIRST_REFRESH_DELAY)
  {
    forceRefresh = true;
    step++;
  }
  else if (step == 2 && millis() - startWait > FIRST_TROUBLE_FETCH_DELAY && zonesEnabled && canFetchTroubles())
  {
    fetchTroubles(fetchCmd);
    step++;
  }
}

// Returns to the default status page some time after the last key press.
void DSCkeybushome::resetMenusAfterTimeout()
{
  for (byte partition = 0; partition < dscPartitions; partition++)
  {
    partitionType &ps = partitionStatus[partition];
    if (millis() - ps.keyPressTime > MENU_TIMEOUT && dsc.status[partition] < KP_FIRST_ARMED &&
        ps.currentSelection != PAGE_READY)
    {
      ps.currentSelection = PAGE_READY;
      ps.selectedZone = 0;
      ps.keyPressTime = millis();
      setStatus(partition, true);
    }
  }
}

void DSCkeybushome::publishPowerAndTrouble()
{
  if (dsc.powerChanged || forceRefresh)
  {
    dsc.powerChanged = false;
    publishPanelStatus(FC(ACSTATUS), !dsc.powerTrouble, 0);
  }

  if (dsc.batteryChanged || forceRefresh)
  {
    dsc.batteryChanged = false;
    publishPanelStatus(FC(BATSTATUS), dsc.batteryTrouble, 0);
  }

  if (dsc.troubleChanged || forceRefresh)
  {
    dsc.troubleChanged = false;
    publishPanelStatus(FC(TRSTATUS), dsc.trouble, 0);
    // The library only reads the trouble light while partition 1 is disarmed and in no menu (status 01-03)
    if (!dsc.trouble && dsc.status[0] <= 0x03)
      clearStaleTroubleFlags(0); // no troubles at all

    if (!forceRefresh && !dsc.alarm[defaultPartition - 1] && canFetchTroubles() &&
        millis() - lastTroubleLightTime > TROUBLE_FETCH_INTERVAL)
    {
      ESP_LOGD(TAG, "Fetching troubles..");
      fetchTroubles(fetchCmd);
      lastTroubleLightTime = millis();
    }
  }
}

// Publishes the state of one partition (0-based).
void DSCkeybushome::publishPartition(byte partition)
{
  const byte number = partition + 1;
  const byte status = dsc.status[partition];

  if (lastStatus[partition] != status)
  {
    lastStatus[partition] = status;
    char msg[50];
    sprintf(msg, "%02x %s", status, FC(statusText(status)));
    publishPartitionMsg(msg, number);
  }
  setStatus(partition, forceRefresh || status == KP_ZONE_OPTIONS || status == KP_BYPASS_MENU);

  // Trouble light of this partition. publishPowerAndTrouble() publishes the one of the whole system.
  publishPanelStatus(FC(TRSTATUS), dsc.lights[partition] & LIGHT_TROUBLE, number);

  if (dsc.alarmChanged[partition] || forceRefresh)
  {
    dsc.alarmChanged[partition] = false;
    if (dsc.alarm[partition]) // while triggered, changes of ready and armed don't matter
    {
      dsc.readyChanged[partition] = false;
      dsc.armedChanged[partition] = false;
    }
  }

  if (dsc.armedChanged[partition] || forceRefresh)
  {
    dsc.armedChanged[partition] = false;
    if (dsc.armed[partition] && !dsc.alarm[partition])
    {
      clearZoneAlarms(number);
      publishPanelStatus(FC(ARMSTATUS), true, number);
    }
    else if (!dsc.exitDelay[partition] && !dsc.alarm[partition])
    {
      if (!forceRefresh)
        clearZoneBypass(number);
      publishPanelStatus(FC(ARMSTATUS), false, number);
    }
  }

  // A refresh must not clear the zones in alarm while the alarm is still on
  if (dsc.exitDelayChanged[partition] || (forceRefresh && !dsc.alarm[partition]))
  {
    clearZoneAlarms(number);
    dsc.exitDelayChanged[partition] = false;
  }

  if (dsc.readyChanged[partition] || forceRefresh)
  {
    dsc.readyChanged[partition] = false;
    publishPanelStatus(FC(RDYSTATUS), dsc.ready[partition], number);
  }

  if (dsc.fireChanged[partition] || forceRefresh)
  {
    dsc.fireChanged[partition] = false;
    publishFireStatus(dsc.fire[partition], number);
  }

  if (forceRefresh)
    publishPanelStatus(FC(CHIMESTATUS), partitionStatus[partition].chime, number);

  std::string state;
  publishPartitionStatus(getPartitionStatus(partition, state), number);
}

// Publishes the open/closed state of each zone. The library has one bit per zone, starting at bit 0 of byte 0.
void DSCkeybushome::publishOpenZones()
{
  if (!dsc.openZonesStatusChanged && !forceRefresh)
    return;

  for (byte group = 0; group < dscZones; group++)
  {
    for (byte bit = 0; bit < 8; bit++)
    {
      if (!bitRead(dsc.openZonesChanged[group], bit) && !forceRefresh)
        continue;
      bitWrite(dsc.openZonesChanged[group], bit, 0);

      const byte zone = bit + (group * 8);
      if (zone >= maxZones)
        continue;
      sensorObjType *zt = getZone(zone);
      zt->open = bitRead(dsc.openZones[group], bit);
      publishZoneStatus(zt);
    }
  }
}

// Publishes one text with everything that is up with the zones, like "OP:1,BY:1,AL:4":
// OP = open, AL = alarm, BY = bypassed, TA = tamper, LB = low battery, ZF = zone fault
void DSCkeybushome::publishZoneSummary()
{
  std::string summary;
  auto add = [&summary](const char *tag, byte zone)
  {
    if (!summary.empty())
      summary.append(",");
    summary.append(tag).append(std::to_string(zone));
  };

  for (const auto &z : zoneStatus)
  {
    if (!z.enabled)
      continue;
    if (z.open)
      add("OP:", z.zone);
    if (z.alarm)
      add("AL:", z.zone);
    if (z.bypassed)
      add("BY:", z.zone);
    if (z.tamper)
      add("TA:", z.zone);
    if (z.battery_low)
      add("LB:", z.zone);
    if (z.fault)
      add("ZF:", z.zone);
  }

  if (summary != previousZoneStatusMsg || forceRefresh)
    publishZoneMsgStatus(summary);
  previousZoneStatusMsg = summary;
}

// Publishes one text with the troubles that were last read from the trouble menu (system0) and from the service
// menu (system1).
void DSCkeybushome::publishTroubleSummary()
{
  static const char *const system0Labels[8] = {nullptr, "AC ", "TEL ", "COM ", "ZF ", "ZT ", "DBAT ", "TIME "};
  static const char *const system1Labels[8] = {"BAT ", "BELL ", "SYS ", "TAMP ", "SUP ", "RF ", nullptr, nullptr};

  if (system0Changed || system1Changed || forceRefresh)
  {
    if (system1Changed)
    {
      previousSystem1 = system1;
      dsc.batteryTrouble = bitRead(system1, 0);
      publishPanelStatus(FC(BATSTATUS), dsc.batteryTrouble, 0);
    }
    else
      system1 = previousSystem1;

    if (system0Changed)
      previousSystem0 = system0;
    else
      system0 = previousSystem0;

    std::string summary;
    for (byte bit = 0; bit < 8; bit++)
    {
      if (bitRead(system0, bit) && system0Labels[bit])
        summary.append(system0Labels[bit]);
    }
    for (byte bit = 0; bit < 8; bit++)
    {
      if (bitRead(system1, bit) && system1Labels[bit])
        summary.append(system1Labels[bit]);
    }
    publishTroubleMsgStatus(summary);
  }
  system0Changed = false;
  system1Changed = false;
}

// Processes a message that a module (keypad, expander, wireless receiver) sent to the panel.
void DSCkeybushome::processModuleCommand()
{
  processModuleKeys();

  if (dsc.moduleCmd == 0x41) // battery status of wireless zones 1-32: a 0 bit marks a change
  {
    for (byte group = 0; group < 4; group++)
    {
      for (byte bit = 0; bit < 8; bit++) // the first zone is in the highest bit
      {
        const byte zone = bit + (group * 8);
        if (zone >= maxZones)
          continue;
        if (!bitRead(dsc.moduleData[group + 2], 7 - bit))
          getZone(zone)->battery_low = true;
        else if (!bitRead(dsc.moduleData[group + 6], 7 - bit))
          getZone(zone)->battery_low = false;
      }
    }
  }
  yieldToSystem();

  if (debug > 1)
  {
    // These commands hold the keys that were pressed, so hide them unless debug is 4 or more
    const bool hasKeys = dsc.moduleCmd == 0x05 || dsc.moduleCmd == 0x70 || dsc.moduleCmd == 0x0A;
    printPacket("Module", dsc.moduleCmd, dsc.moduleData, 16, debug < 4 && hasKeys);
  }
}

// Publishes the arm/disarm and alarm keys that keypads and wireless keys send to the panel, to the kp_1 sensor.
// Only partition 1 is covered. The arm and alarm keys that this component sends itself can show up here too.
// The panel sends no event for an arm attempt that it refuses (zone open), so this is the only way to see it.
void DSCkeybushome::processModuleKeys()
{
  const char *name = nullptr;
  byte key = dsc.moduleData[0];
  switch (key) // keypad alarm keys are sent in the first byte
  {
  case 0xBB: name = "fire"; break;
  case 0xDD: name = "aux"; break;
  case 0xEE: name = "panic"; break;
  }

  if (!name && (dsc.moduleCmd == 0x05 || dsc.moduleCmd == 0x0A || dsc.moduleCmd == 0x0F || dsc.moduleCmd == 0x27 ||
                dsc.moduleCmd == 0x2D || dsc.moduleCmd == 0x3E))
  {
    key = dsc.moduleData[2]; // partition 1 key
    switch (key)
    {
    case 0xAF: name = "stay"; break;
    case 0xB1: name = "away"; break;
    case 0xB6: name = "night"; break;
    case 0xDF: name = "global_stay"; break;
    case 0x6E: name = "global_away"; break;
    case 0x46: name = "wireless_disarm"; break;
    case 0xF2: name = "global_disarm"; break;
    }
  }

  if (!name || (key == keypressLastKey && millis() - keypressTime < KEYPRESS_DEBOUNCE))
    return;
  std::string text = name;
  publishTextState("kp", 1, &text);
  ESP_LOGI(TAG, "Keypress detected: %s (%02X)", name, key);
  keypressLastKey = key;
  keypressTime = millis();
  keypressPending = true;
}

// Resets the keypress sensor, so that the same key pressed again is a new state change.
void DSCkeybushome::clearKeypressAfterTimeout()
{
  if (!keypressPending || millis() - keypressTime <= KEYPRESS_CLEAR_TIME)
    return;
  std::string empty;
  publishTextState("kp", 1, &empty);
  keypressPending = false;
  keypressLastKey = 0;
}

void DSCkeybushome::logPanelCommand()
{
  if (debug > 1)
  {
    // Command 0x6E holds programming data, so hide it unless debug is 4 or more
    const bool hide = debug < 4 && dsc.panelData[0] == 0x6E;
    printPacket(hide ? "Panel" : "Panel ", dsc.panelData[0], dsc.panelData, 16, hide);
  }

#ifdef SERIALDEBUGCOMMANDS
  if (debug > 2)
  {
    ESP_LOGD(TAG, " ");
    dsc.printPanelBinary(); // Optionally prints without spaces: printPanelBinary(false);
    Serial.print(" [");
    dsc.printPanelCommand(); // Prints the panel command as hex
    Serial.print("] ");
    dsc.printPanelMessage(); // Prints the decoded message
    Serial.println();
  }
#endif
}

// Logs a Keybus packet in hex. With hideData, everything after the first 2 bytes is shown as XX, except FF.
void DSCkeybushome::printPacket(const char *label, char cmd, volatile byte cbuf[], int len, bool hideData)
{
  std::string data;
  char hex[4];
  for (int c = 0; c < len; c++)
  {
    if (hideData && c >= 2 && cbuf[c] != 0xFF)
      data.append("XX ");
    else
    {
      sprintf(hex, "%02X ", cbuf[c]);
      data.append(hex);
    }
  }

  char timestamp[25] = "";
#if defined(USE_TIME)
  ESPTime rtc = now();
  sprintf(timestamp, "[%02d-%02d-%02d %02d:%02d]", rtc.year, rtc.month, rtc.day_of_month, rtc.hour, rtc.minute);
#endif
  ESP_LOGI(label, "%s %02X: %s(%d)", timestamp, cmd, data.c_str(), dsc.panelBitCount);
}

// ---------------------------------------------------------------------------------------------------
// 10. Keypad display
// ---------------------------------------------------------------------------------------------------

// Works out what an LCD keypad would show on a partition (0-based) and publishes the two lines. Does nothing if
// the status is the same as last time, unless force is set or the panel is beeping.
void DSCkeybushome::setStatus(byte partition, bool force)
{
  if (partition >= dscPartitions)
    return;

  partitionType &ps = partitionStatus[partition];
  const byte status = dsc.status[partition];
  const bool statusChanged = status != ps.lastStatus;
  if (!statusChanged && beeps == 0 && !force)
    return;

  if (debug > 1 && statusChanged)
    ESP_LOGI(TAG, "status %02X, last status %02X,selection %02X,partition=%d,force=%d", status, ps.lastStatus,
             ps.currentSelection, partition + 1, force);

  // Default text and the type of data entry field. The steps below replace the text where needed.
  LcdText lcd;
  ps.digits = 0;
  ps.hex = false;
  ps.decimalInput = false;
  describeStatus(partition, lcd);
  if (ps.editIdx >= ps.digits)
    ps.editIdx = 0; // the panel went from a longer field straight to a shorter one

  if (status != KP_USER_MENU)
    ps.eventViewer = false;
  if (ps.digits == 0)
    ps.newData = false;

  // Only one keypad can use the menus at a time. If a menu opens without a recent key press from us, it was
  // opened on another keypad: lock ours until the partition is back to a normal status.
  if (status > KP_QUICK_EXIT)
  {
    if (millis() - ps.keyPressTime > KEYPAD_IN_USE_TIME)
    {
      if (!ps.inprogram)
      {
        ps.locked = true;
        ps.lastStatus = status;
        return;
      }
      ps.locked = false;
    }
    else if (!ps.locked)
      ps.inprogram = true;
  }
  else if (status < KP_QUICK_EXIT)
  {
    ps.locked = false;
    ps.inprogram = false;
    activePartition = defaultPartition;
  }

  if (ps.digits)
    showDataEntry(partition, statusChanged, lcd);
  if (!showMenuPage(partition, statusChanged, force, lcd))
    return;

  if (!lcd.line1.empty())
    publishLine1(lcd.line1, partition + 1);
  if (!lcd.line2.empty())
    publishLine2(lcd.line2, partition + 1);

  ps.lastStatus = status;
}

// Sets the default text of a partition's (0-based) status. Also sets the number of digits and the type of the
// field if the panel asks for data, and the chime state if it tells that.
void DSCkeybushome::describeStatus(byte partition, LcdText &lcd)
{
  partitionType &ps = partitionStatus[partition];

  switch (dsc.status[partition])
  {
  case 0x01: lcd.set(FCS("Partition ready"), FCS(" ")); break;
  case 0x02: lcd.set(FCS("Stay"), FCS("zones open")); break;
  case 0x03: lcd.set(FCS("Zones open  <>"), FCS(" ")); break;
  case 0x04: lcd.set(FCS("Armed"), FCS("Stay")); break;
  case 0x05: lcd.set(FCS("Armed"), FCS("Away")); break;
  case 0x06: lcd.set(FCS("Armed Stay"), FCS("No entry delay")); break;
  case 0x07: lcd.set(FCS("Failed"), FCS("to arm")); break;
  case 0x08: lcd.set(FCS("Exit delay"), FCS("in progress")); break;
  case 0x09: lcd.set(FCS("Arming"), FCS("No entry delay")); break;
  case 0x0B: lcd.set(FCS("Quick exit"), FCS("in progress")); break;
  case 0x0C: lcd.set(FCS("Entry delay"), FCS("in progress")); break;
  case 0x0D: lcd.set(FCS("Entry delay"), FCS("after alarm")); break;
  case 0x0E: lcd.set(FCS("Not"), FCS("available")); break;
  case 0x10: lcd.set(FCS("Keypad"), FCS("lockout")); break;
  case 0x11: lcd.set(FCS("Partition in alarm"), FCS("  ")); break;
  case 0x12: lcd.set(FCS("Battery check"), FCS("in progress")); break;
  case 0x14: lcd.set(FCS("Auto-arm"), FCS("in progress")); break;
  case 0x15: lcd.set(FCS("Arming with"), FCS("bypass zones")); break;
  case 0x16: lcd.set(FCS("Armed away"), FCS("No entry delay")); break;
  case 0x17: lcd.set(FCS("Keypad blanked"), FCS("Enter access code")); break;
  case 0x19: lcd.set(FCS("Alarm"), FCS("occurred")); break;
  case 0x22: lcd.set(FCS("Alarms occurred"), FCS("Press # to exit")); break;
  case 0x2F: lcd.set(FCS("Keypad LCD"), FCS("test")); break;
  case 0x33: lcd.set(FCS("Command"), FCS("output active")); break;
  case 0x3D: lcd.set(FCS("Alarm"), FCS("occurred")); break;
  case 0x3E: lcd.set(FCS("Disarmed"), FCS(" ")); break;
  case 0x40: lcd.set(FCS("Keypad blanked"), FCS("Enter access code")); break;
  case 0x80: lcd.set(FCS("Invalid entry"), FCS(" ")); break;
  case 0x8A: lcd.set(FCS("Activate"), FCS("stay/away zones ")); break;
  case 0x8B: lcd.set(FCS("Quick exit"), FCS(" ")); break;
  case 0x8E: lcd.set(FCS("Invalid"), FCS("option")); break;
  case 0x8F: lcd.set(FCS("Invalid"), FCS("Access_code")); break;
  case 0x9E: lcd.set(FCS("Press (*) for <>"), FCS(" ")); break;
  case 0x9F: lcd.set(FCS("Enter"), FCS("Access_code")); break;
  case 0xA0: lcd.set(FCS("Zone bypass <>"), FCS(" ")); break;
  case 0xA1: lcd.set(FCS("Trouble menu <>"), FCS(" ")); break;
  case 0xA2: lcd.set(FCS("Alarm memory <>"), FCS(" ")); break;
  case 0xA3:
    lcd.set(FCS("Door"), FCS("chime enabled"));
    ps.chime = true;
    publishPanelStatus(FC(CHIMESTATUS), true, partition + 1);
    break;
  case 0xA4:
    lcd.set(FCS("Door"), FCS("chime disabled  "));
    ps.chime = false;
    publishPanelStatus(FC(CHIMESTATUS), false, partition + 1);
    break;
  case 0xA5: lcd.set(FCS("Enter"), FCS("Master code")); break;
  case 0xA6: lcd.set(FCS("*5:  Access code"), FCS("code? (2 digits)")); break;
  case 0xA7:
    lcd.set(FCS("*5 Enter new"), FCS("4-digit code"));
    ps.digits = 4;
    break;
  case 0xA9: lcd.set(FCS("*6: User functions"), FCS("function?")); break;
  case 0xAA:
    lcd.set(FCS(" HHMM    MMDDYY"), "");
    ps.digits = 16;
    break;
  case 0xAB:
    lcd.set(FCS(" HHMM"), "");
    ps.digits = 4;
    break;
  case 0xAC: lcd.set(FCS("*6"), FCS("Auto-arm on")); break;
  case 0xAD: lcd.set(FCS("*6"), FCS("Auto-arm off")); break;
  case 0xAF: lcd.set(FCS("*6"), FCS("System test")); break;
  case 0xB0: lcd.set(FCS("*6"), FCS("Enable DLS")); break;
  case 0xB1: lcd.set(FCS("*6"), FCS("b1 command")); break;
  case 0xB2:
  case 0xB3: lcd.set(FCS("*7"), FCS("Command output")); break;
  case 0xB7: lcd.set(FCS("Enter"), FCS("installer code")); break;
  case 0xB8: lcd.set(FCS("Enter *"), FCS("function code")); break;
  case 0xB9: lcd.set(FCS("Zone Tamper <>"), FCS(" ")); break;
  case 0xBA: lcd.set(FCS("Zones low battery <>"), FCS(" ")); break;
  case 0xBC:
    lcd.set(FCS("*5 Enter new"), FCS("6-digit code"));
    ps.digits = 6;
    break;
  case 0xBF: lcd.set(FCS("Select day:"), FCS("Sun=1,Tue=2,Sat=7")); break;
  case 0xC6: lcd.set(FCS(" Zone faults  <>"), FCS(" ")); break;
  case 0xC7: lcd.set(FCS("Partition"), FCS("disabled        ")); break;
  case 0xC8: lcd.set(FCS("Service req. <>"), FCS(" ")); break;
  case 0xCD: lcd.set(FCS("Downloading in progress"), FCS(" ")); break;
  case 0xCE: lcd.set(FCS("Active camera"), FCS("monitor select. ")); break;
  case 0xD0: lcd.set(FCS("*2: Keypads"), FCS("low battery")); break;
  case 0xD1: lcd.set(FCS("*2: Keyfobs"), FCS("low battery")); break;
  case 0xD4: lcd.set(FCS("*2: Sensors"), FCS("RF Delinquency")); break;
  case 0xE4: lcd.set(FCS("Section:"), FCS("(3 digits)")); break;
  case 0xE5: lcd.set(FCS("Keypad"), FCS("slot assignmen")); break;
  case 0xE6:
    lcd.set(FCS("Input:"), FCS("(2 digits)"));
    ps.digits = 2;
    break;
  case 0xE7:
    lcd.set(FCS("Input:"), FCS("(3 digits)"));
    ps.digits = 3;
    ps.decimalInput = true;
    break;
  case 0xE8:
    lcd.set(FCS("Input:"), FCS("(4 digits)"));
    ps.digits = 4;
    break;
  case 0xE9:
    lcd.set(FCS("Input:"), FCS("(5 digits)"));
    ps.digits = 5;
    break;
  case 0xEA:
    lcd.set(FCS("Input hex:"), FCS("(2 digits)"));
    ps.digits = 2;
    ps.hex = true;
    break;
  case 0xEB:
    lcd.set(FCS("Input hex:"), FCS("(4 digits)"));
    ps.digits = 4;
    ps.hex = true;
    break;
  case 0xEC:
    lcd.set(FCS("Input hex:"), FCS("(6 digits)"));
    ps.digits = 6;
    ps.hex = true;
    break;
  case 0xED:
    lcd.set(FCS("Input hex:"), FCS("(32 digits)  "));
    ps.digits = 32;
    ps.hex = true;
    break;
  case 0xEE: lcd.set(FCS("options:"), FCS("option per zone ")); break;
  case 0xEF: lcd.set(FCS("Module"), FCS("supervision")); break;
  case 0xF0: lcd.set(FCS("Function"), FCS("key 1")); break;
  case 0xF1: lcd.set(FCS("Function"), FCS("key 2")); break;
  case 0xF2: lcd.set(FCS("Function"), FCS("key 3")); break;
  case 0xF3: lcd.set(FCS("Function"), FCS("key 4")); break;
  case 0xF4: lcd.set(FCS("Function"), FCS("key 5")); break;
  case 0xF5: lcd.set(FCS("Wireless mod."), FCS("placement test")); break;
  case 0xF6: lcd.set(FCS("Activate"), FCS("device for test")); break;
  case 0xF7: lcd.set(FCS("Sub-section:"), FCS("(2 digits)")); break;
  case 0xF8: lcd.set(FCS("Keypad"), FCS("programming")); break;
  case 0xFA:
    lcd.set(FCS("Input:"), FCS("(6 digits) "));
    ps.digits = 6;
    break;
  default: lcd.line2 = std::to_string(dsc.status[partition]);
  }
}

// Shows a data entry field of a partition (0-based) with the edited digit in brackets, like "12[3]4".
// When the field has just opened, this asks the panel for the current value first and shows nothing.
void DSCkeybushome::showDataEntry(byte partition, bool statusChanged, LcdText &lcd)
{
  partitionType &ps = partitionStatus[partition];

  if (statusChanged && !ps.locked && !ps.newData)
  {
    dsc.setLCDReceive(ps.digits, partition + 1);
    ps.editIdx = 0;
    ps.hexMode = false;
    ps.newData = true;
    lcd.set("", "");
    return;
  }
  if (!ps.newData || !dsc.pgmBuffer.dataPending)
  {
    lcd.set("", "");
    return;
  }

  const bool twoLines = ps.digits > 16; // 16 digits per line
  if (twoLines)
    lcd.line1 = " ";
  lcd.line2 = " ";
  if (ps.hexMode)
    lcd.line1 = ps.digits < 16 ? "Input hex *:" : "*";
  if (ps.decimalInput)
    sprintf(decimalInputBuffer, "%03d", dsc.pgmBuffer.data[0]);

  const char *tpl = dataEntryTemplate(dsc.status[partition]);
  for (int x = 0; x < ps.digits; x++)
  {
    char text[8] = " ";
    if (tpl[x] == 'X')
    {
      const byte data = dsc.pgmBuffer.data[dataEntryByte(x)];
      char digit;
      if (ps.decimalInput)
        digit = decimalInputBuffer[x] - '0';
      else
        digit = x % 2 ? data & 0x0F : data >> 4;
      sprintf(text, x == ps.editIdx ? "[%1X]" : "%1X", digit);
    }
    (twoLines && x < 16 ? lcd.line1 : lcd.line2) += text;
  }
}

// Fills in the selected item if a partition (0-based) shows a menu, and resets the selection if the menu has just
// opened. Returns false if there is nothing to publish yet, because the panel hasn't sent the menu's items.
bool DSCkeybushome::showMenuPage(byte partition, bool statusChanged, bool force, LcdText &lcd)
{
  partitionType &ps = partitionStatus[partition];
  byte &selection = ps.currentSelection;
  const byte status = dsc.status[partition];

  if (status < KP_FIRST_ARMED)
  {
    showStatusPage(partition, statusChanged, lcd);
    return true;
  }

  switch (status)
  {
  case KP_BYPASS_MENU: // "05 Front door B", B = bypassed, O = open
    if (selection == SELECTION_NONE || ps.responseStatus != KP_BYPASS_MENU)
      return false;
    if (selection == 0 || statusChanged)
      selection = getNextEnabledZone(0, partition + 1);
    if (selection > 0 && selection <= maxZones)
    {
      lcd.line2 = zoneLabel(selection, "%02d %s", "%02d");
      const sensorObjType *zt = getZone(selection - 1);
      if (zt->bypassed)
        lcd.line2 = zoneLabel(selection, "%02d %s B", "%02d B");
      else if (zt->open)
        lcd.line2 = zoneLabel(selection, "%02d %s O", "%02d O");
    }
    break;

  case KP_ALARM:
    if (selection == 0 || statusChanged)
      selection = getNextAlarmedZone(0, partition + 1);
    if (selection > 0 && selection <= maxZones)
      lcd.line2 = zoneLabel(selection, "%02d %s", "%02d ");
    else
      lcd.line2 = " ";
    break;

  case KP_ALARM_MEMORY:
    if (selection == 0 || statusChanged)
      selection = getNextOption(0);
    if (selection > 0 && selection <= maxZones)
      lcd.line2 = zoneLabel(selection, "%02d (%s)", "%02d");
    else if (!force)
      lcd.set(FCS("No alarms"), FCS("in memory"));
    break;

  case KP_LOW_BATTERY_ZONES:
  case KP_FAULTED_ZONES:
  case KP_TAMPERED_ZONES:
    if (selection == SELECTION_NONE ||
        (ps.responseStatus != KP_LOW_BATTERY_ZONES && ps.responseStatus != KP_FAULTED_ZONES &&
         ps.responseStatus != KP_TAMPERED_ZONES))
      return false;
    if (selection == 0 || statusChanged)
      selection = getNextOption(0);
    if (selection > 0 && selection <= maxZones)
      lcd.line2 = zoneLabel(selection, "%02d (%s)", "%02d");
    else if (status == KP_LOW_BATTERY_ZONES)
      lcd.set(FCS("No low bat zones"), FCS("7=next  #=exit")); // 7 again opens the keypads, then the keyfobs
    else if (status == KP_TAMPERED_ZONES)
      lcd.set(FCS("There are no"), FCS("zone tampers"));
    else
      lcd.set(FCS("There are no"), FCS("zone faults"));
    break;

  case KP_LOW_BATTERY_KEYPADS: // the keypad lights are the device numbers, like the zones in the menus above
  case KP_LOW_BATTERY_KEYFOBS:
  {
    if (selection == SELECTION_NONE || ps.responseStatus != status)
      return false; // wait for the lights of this menu, not the previous one
    const bool fobs = status == KP_LOW_BATTERY_KEYFOBS;
    if (selection == 0 || statusChanged)
      selection = getNextOption(0);
    if (selection > 0 && selection <= 16)
    {
      char s[20];
      snprintf(s, sizeof(s), "%s %02d", fobs ? "Keyfob" : "Keypad", selection);
      lcd.line1 = fobs ? FCS("Keyfobs low bat <>") : FCS("Keypads low bat <>");
      lcd.line2 = s;
    }
    else if (fobs)
      lcd.set(FCS("No low bat fobs"), FCS("# = exit"));
    else
      lcd.set(FCS("No low bat kpads"), FCS("7=next  #=exit"));
    break;
  }

  case KP_MAIN_MENU:
    if (selection == 0 || statusChanged)
      selection = 1;
    if (selection < mmsize)
      lcd.line2 = FC(mainMenu[selection]);
    break;

  case KP_OUTPUT_MENU:
    if (selection == 0 || statusChanged)
      selection = 1;
    if (selection < omsize)
      lcd.line2 = FC(outputMenu[selection]);
    break;

  case KP_USER_MENU:
    if (ps.eventViewer)
      break;
    if (selection == 0 || statusChanged)
      selection = 1;
    if (selection < umsize)
      lcd.line2 = FC(userMenu[selection]);
    break;

  case KP_TROUBLE_MENU:
    selection = getNextOption(0);
    if (selection < tmsize)
      lcd.line2 = FC(troubleMenu[selection]);
    break;

  case KP_SERVICE_MENU:
    selection = getNextOption(0);
    if (selection < smsize)
      lcd.line2 = FC(serviceMenu[selection]);
    break;

  case KP_ACCESS_CODE_MENU: // "05 (Bob)   P", P = programmed
    if (selection == 0)
      selection = getNextUserCode(0);
    if (selection <= MAX_USER_CODE)
    {
      const char programmed = checkUserCode(selection) ? 'P' : ' ';
      const std::string name = getUserName(selection);
      if (!name.empty())
        lcd.line2 = formatLine("%02d (%s)   %c", selection, name.c_str(), programmed);
      else
        lcd.line2 = formatLine("%02d   %c", selection, programmed);
    }
    break;

  case KP_ENTER_ACCESS_CODE: // the panel wants the access code to complete arming
    if (dsc.accessCodePrompt && accessCode != nullptr && isInt(accessCode, 10))
    {
      dsc.accessCodePrompt = false;
      dsc.write(accessCode, partition + 1);
      if (debug > 0)
        ESP_LOGI(TAG, "got Access code prompt for partition %d", partition + 1);
    }
    break;

  case KP_ZONE_OPTIONS: lcd.line2 = getOptionsString(); break;
  }
  return true;
}

// Shows a page of the status menu, for a partition (0-based) that is ready or has open zones.
void DSCkeybushome::showStatusPage(byte partition, bool statusChanged, LcdText &lcd)
{
  partitionType &ps = partitionStatus[partition];
  if (statusChanged)
    ps.currentSelection = 0;

  // These texts hold both lines, separated by a colon
  std::string text;
  if (ps.currentSelection > PAGE_READY && ps.currentSelection < amsize)
    text = FC(statusMenu[ps.currentSelection]);
  else
  {
    text = FC(statusMenuLabels[dsc.ready[partition] ? 0 : 1]);
    ps.currentSelection = PAGE_READY;
  }
  const size_t separator = text.find(':');
  lcd.line1 = text.substr(0, separator);
  lcd.line2 = text.substr(separator + 1);

  if (ps.selectedZone && ps.selectedZone <= maxZones) // scrolling through the open zones
    lcd.line2 = zoneLabel(ps.selectedZone, "%02d %s", "%02d");
}

// Formats a zone (1-based) for the display: withName takes the number and the name, withoutName is used for zones
// that have no name.
std::string DSCkeybushome::zoneLabel(byte zone, const char *withName, const char *withoutName)
{
  const std::string name = getZoneName(zone);
  return name.empty() ? formatLine(withoutName, zone) : formatLine(withName, zone, name.c_str());
}

// ---------------------------------------------------------------------------------------------------
// 11. Panel command processing
// ---------------------------------------------------------------------------------------------------

// Processes status data not natively handled within the library. dsc.panelData[0] is the command.
void DSCkeybushome::processStatus()
{
  switch (dsc.panelData[0])
  {
  case 0x0A: // status and menu items, partition 1
  case 0x0F: // same for partition 2
    processMenuResponse(dsc.panelData[0] == 0x0A ? 1 : 2, dsc.panelData[3], 4, 0);
    if (dsc.panelData[3] == KP_TROUBLE_MENU)
    {
      system0 = dsc.panelData[4];
      system0Changed = true;
      clearStaleTroubleFlags(system0);
    }
    if (dsc.panelData[3] == KP_SERVICE_MENU)
    {
      system1 = dsc.panelData[4];
      system1Changed = true;
    }
    break;

  case 0x5D: // alarm memory zones 1-32, partition 1
  case 0x63: // same for partition 2
    if ((dsc.panelData[2] & 0x04) == 0x04)
      processProgramZones(3, 0);
    break;

  case 0x64: // beeps, partition 1
    processBeeps(2, 0);
    break;
  case 0x69: // beeps, partition 2
    processBeeps(2, 1);
    break;

  case 0x6E: // programming data
    printPanel_0x6E();
    break;

  case 0x7F: // buzzer, partition 1
    processBuzzer(0x01);
    break;
  case 0x82: // buzzer, partition 2
    processBuzzer(0x02);
    break;

  case 0x87: // relay outputs
    processRelayCmd();
    break;

  case 0xA5: // event as it happens
    processEventBufferAA(true);
    break;
  case 0xAA: // event from the event buffer
    processEventBufferAA();
    break;

  case 0xB1: // enabled zones 1-32, partitions 1 and 2
    zonesEnabled = true;
    setEnabledZones(2, 1, 1, "B1");
    setEnabledZones(6, 1, 2, "B1");
    break;

  case 0xE6: // extended commands
    processExtendedStatus();
    break;

  case 0xEB: // event as it happens, panels with an extended buffer
    if (dsc.panelData[7] == 1)
    {
      if (dsc.panelData[8] == 0xAE)
        publishLine2(FC("Walk test end"), activePartition);
      else if (dsc.panelData[8] == 0xAF)
        publishLine2(FC("Walk test begin"), activePartition);
    }
    processEventBufferEC(true);
    break;
  case 0xEC: // event from the extended event buffer
    processEventBufferEC();
    break;
  }
}

// Processes command 0xE6, for panels with more than 2 partitions or 32 zones. dsc.panelData[2] is the subcommand.
void DSCkeybushome::processExtendedStatus()
{
  const byte subcommand = dsc.panelData[2];
  switch (subcommand)
  {
  case 0x01: // status and menu items, partitions 3-8
  case 0x02:
  case 0x03:
  case 0x04:
  case 0x05:
  case 0x06:
  case 0x20: // same for partitions 1 and 2
  case 0x21:
  {
    const byte partition = subcommand >= 0x20 ? subcommand - 0x1F : subcommand + 2;
    // The highest bit of byte 9 tells if the items are 33-64 instead of 1-32
    processMenuResponse(partition, dsc.panelData[4], 5, dsc.panelData[9] & 0x80 ? 4 : 0);
    break;
  }

  case 0x18: // alarm memory zones 33-64
    if ((dsc.panelData[4] & 0x04) == 0x04)
      processProgramZones(5, 4);
    break;

  case 0x19: // beeps, partitions in a bit mask
    processBeeps19(4, 3);
    break;

  case 0x1F: // buzzer, partitions in a bit mask
    processBuzzer(dsc.panelData[3]);
    break;

  case 0x2B: // enabled zones 1-32
    zonesEnabled = true;
    setEnabledZones(4, 1, getPartitionE6(3), "E6");
    break;
  case 0x2C: // enabled zones 33-64
    setEnabledZones(4, 33, getPartitionE6(3), "E6");
    break;
  }
}

// Stores the items of a menu that the panel sent for a partition (1-based). status is the menu's status code,
// startByte the first of the 4 bytes in dsc.panelData and group the first byte to fill in programZones.
void DSCkeybushome::processMenuResponse(byte partition, byte status, byte startByte, byte group)
{
  if (partition > dscPartitions)
    return;
  byte &responseStatus = partitionStatus[partition - 1].responseStatus;
  if (responseStatus == RESPONSE_SKIP_NEXT)
    status = 0;
  responseStatus = status;

  processProgramZones(startByte, group);

  switch (status)
  {
  case KP_BYPASS_MENU: forEachMenuZone(partition, [](sensorObjType &z, bool listed) { z.bypassed = listed; }); break;
  case KP_FAULTED_ZONES: forEachMenuZone(partition, [](sensorObjType &z, bool listed) { z.fault = listed; }); break;
  case KP_LOW_BATTERY_ZONES:
    forEachMenuZone(partition, [](sensorObjType &z, bool listed) { z.battery_low = listed; });
    break;
  case KP_TAMPERED_ZONES: forEachMenuZone(partition, [](sensorObjType &z, bool listed) { z.tamper = listed; }); break;
  case KP_LOW_BATTERY_KEYFOBS: publishLowBatteryKeyfobs(); break;
  }
}

// Publishes the wireless keys (keyfobs 1-16) listed in the low battery keyfobs menu, as "2" or "2,5".
void DSCkeybushome::publishLowBatteryKeyfobs()
{
  std::string list;
  for (byte key = 0; key < 16; key++)
  {
    if (bitRead(programZones[key / 8], key % 8))
    {
      if (!list.empty())
        list += ",";
      list += std::to_string(key + 1);
    }
  }
  if (list == lastKeyfobBattery)
    return;
  lastKeyfobBattery = list;
  publishTextState("kb", 0, &list);
  ESP_LOGI(TAG, "Low battery wireless keys: %s", list.empty() ? "none" : list.c_str());
}

// Clears the zone fault, tamper and low battery flags (and the keyfob list) whose trouble is no longer reported
// in the trouble menu bits. The menus are only read while their trouble is on, so they can't clear the last one.
void DSCkeybushome::clearStaleTroubleFlags(byte troubles)
{
  bool changed = false;
  for (auto &z : zoneStatus)
  {
    if (!(troubles & TROUBLE_ZONE_FAULT) && z.fault)
    {
      z.fault = false;
      changed = true;
    }
    if (!(troubles & TROUBLE_ZONE_TAMPER) && z.tamper)
    {
      z.tamper = false;
      changed = true;
    }
    if (!(troubles & TROUBLE_LOW_BATTERY) && z.battery_low)
    {
      z.battery_low = false;
      changed = true;
    }
  }
  if (!(troubles & TROUBLE_LOW_BATTERY) && !lastKeyfobBattery.empty())
  {
    lastKeyfobBattery.clear();
    publishTextState("kb", 0, &lastKeyfobBattery);
    changed = true;
  }
  if (changed)
  {
    dsc.statusChanged = true;
    ESP_LOGI(TAG, "Cleared resolved trouble flags (troubles=%02X)", troubles);
  }
}

// Copies 4 bytes of menu items to programZones. The first half also clears the second half.
void DSCkeybushome::processProgramZones(byte startByte, byte zoneStart)
{
  for (byte i = 0; i < 4; i++)
    programZones[zoneStart + i] = dsc.panelData[startByte + i];

  if (zoneStart == 0)
  {
    for (int x = 4; x < dscZones; x++)
      programZones[x] = 0;
  }
  dsc.statusChanged = true;
}

// Calls apply(zone record, true if the zone is in programZones) for each zone of a partition (1-based).
template <typename Apply> void DSCkeybushome::forEachMenuZone(byte partition, Apply apply)
{
  for (int zone = 0; zone < maxZones && zone < dscZones * 8; zone++)
  {
    sensorObjType *zt = getZone(zone);
    if (zt->partition == partition)
      apply(*zt, bitRead(programZones[zone / 8], zone % 8));
  }
}

// Returns the first partition (1-based) in a bit mask, or the default partition if there is none.
byte DSCkeybushome::getPartitionE6(byte partitionByte)
{
  for (byte bit = 0; bit <= 7; bit++)
  {
    if (bitRead(dsc.panelData[partitionByte], bit))
      return bit + 1;
  }
  return defaultPartition;
}

// Stores which zones are enabled on a partition (1-based), from the 4 bytes starting at inputByte. startZone is
// the 1-based zone of the first bit. Zones without a record get one. Bytes that are 0 are ignored.
// The zones are logged on one line, because a line per zone holds up the main loop too long on a serial port.
void DSCkeybushome::setEnabledZones(byte inputByte, byte startZone, byte partition, const char *source)
{
  std::string enabled, disabled; // zone numbers for the log
  auto add = [this](std::string &list, byte zone)
  {
    if (debug > 2)
      list.append(list.empty() ? "" : ",").append(std::to_string(zone + 1));
  };

  for (byte group = 0; group < 4; group++)
  {
    const byte zones = dsc.panelData[inputByte + group];
    if (zones == 0)
      continue;

    for (byte bit = 0; bit < 8; bit++)
    {
      const byte zone = startZone - 1 + (group * 8) + bit;
      if (zone >= maxZones)
        continue;

      if (bitRead(zones, bit))
      {
        sensorObjType *zt = getZone(zone, true);
        zt->partition = partition;
        zt->enabled = true;
        add(enabled, zone);
      }
      else if (getZone(zone)->partition == partition)
      {
        getZone(zone)->enabled = false;
        add(disabled, zone);
      }
    }
  }

  if (!enabled.empty())
    ESP_LOGD(TAG, "%s: Partition %d enabled zones: %s", source, partition, enabled.c_str());
  if (!disabled.empty())
    ESP_LOGD(TAG, "%s: Partition %d disabled zones: %s", source, partition, disabled.c_str());
}

// Long beep on the partitions in a bit mask (bit 0 = partition 1). It is published as 6 beeps, and
// resetBeepsAfterTimeout() sets the sensors back to 0.
void DSCkeybushome::processBuzzer(byte partitionMask)
{
  dsc.pending70 = false;
  for (byte partition = 0; partition < dscPartitions; partition++)
  {
    if (bitRead(partitionMask, partition))
      publishBeeps("6", partition + 1);
  }
  buzzerActive = true;
  beepTime = millis();
}

// Beeps on one partition (0-based).
void DSCkeybushome::processBeeps(byte beepByte, byte partition)
{
  dsc.pending70 = false;
  dsc.statusChanged = true;
  beeps = dsc.panelData[beepByte] / 2;
  publishBeepsAndReload(partition);
  beepTime = millis();
}

// Beeps on the partitions in a bit mask.
void DSCkeybushome::processBeeps19(byte beepByte, byte partitionByte)
{
  dsc.pending70 = false;
  dsc.statusChanged = true;
  beeps = dsc.panelData[beepByte] / 2;
  for (byte partition = 0; partition < dscPartitions; partition++)
  {
    if (bitRead(dsc.panelData[partitionByte], partition))
      publishBeepsAndReload(partition);
  }
  beepTime = millis();
}

// Publishes the number of beeps on a partition (0-based). Two beeps in a data entry field mean that the field has
// new data, so ask the panel for it.
void DSCkeybushome::publishBeepsAndReload(byte partition)
{
  publishBeeps(std::to_string(beeps), partition + 1);

  partitionType &ps = partitionStatus[partition];
  if (beeps == 2 && ps.digits)
  {
    dsc.setLCDReceive(ps.digits, partition + 1);
    ps.editIdx = 0;
    ps.hexMode = false;
    ps.newData = true;
  }
}

// Updates the display once the data of a data entry field is complete.
void DSCkeybushome::printPanel_0x6E()
{
  if (dsc.pgmBuffer.partition && dsc.pgmBuffer.partition <= dscPartitions && dsc.pgmBuffer.idx == dsc.pgmBuffer.len)
    setStatus(dsc.pgmBuffer.partition - 1, true);
}

// Publishes the relay outputs that changed.
//   byte 2, bits 0-7: outputs 3-10
//   byte 3, bits 0-1: outputs 1-2, bits 4-7: outputs 11-14, bits 2-3 aren't outputs
void DSCkeybushome::processRelayCmd()
{
  for (byte relayByte = 2; relayByte < 4; relayByte++)
  {
    for (byte bit = 0; bit < 8; bit++)
    {
      byte channel; // 0-based
      if (relayByte == 2)
        channel = bit + 2;
      else if (bit < 2)
        channel = bit;
      else if (bit < 4)
        continue;
      else
        channel = bit + 6;

      relayStatus[channel] = bitRead(dsc.panelData[relayByte], bit);
      if (previousRelayStatus[channel] != relayStatus[channel])
        publishRelayStatus(channel + 1, relayStatus[channel]);
      previousRelayStatus[channel] = relayStatus[channel];
    }
  }
}

// ---------------------------------------------------------------------------------------------------
// 12. Event log decoding
//
// The panel sends an event when it happens (showEvent = true, published to the event sensor), and also when
// the user browses the event buffer (showEvent = false, shown on the two LCD lines).
//
// An event is a group number and a code. Each printPanelStatusXX() function decodes the codes of group 0xXX.
// The panelByte argument is the position of the code in dsc.panelData.
// ---------------------------------------------------------------------------------------------------

// Formats the 4 bytes with the date and time of an event as "YYYY.MM.DD HH:MM".
// Bit layout: YYYYYYYY ..MMMMDD DDDHHHHH MMMMMM.. (the year is 2 BCD digits)
std::string DSCkeybushome::eventTimestamp(byte startByte)
{
  const byte yearTens = dsc.panelData[startByte] >> 4;
  const byte yearOnes = dsc.panelData[startByte] & 0x0F;
  const byte month = (dsc.panelData[startByte + 1] >> 2) & 0x0F;
  const byte day = ((dsc.panelData[startByte + 1] & 0x03) << 3) | (dsc.panelData[startByte + 2] >> 5);
  const byte hour = dsc.panelData[startByte + 2] & 0x1F;
  const byte minute = dsc.panelData[startByte + 3] >> 2;

  char text[24];
  snprintf(text, sizeof(text), "%s%d%d.%02d.%02d %02d:%02d", yearTens >= 7 ? "19" : "20", yearTens, yearOnes, month,
           day, hour, minute);
  return text;
}

// Starts an event: sets eventStatusMsg to the timestamp for a live event, or shows the event number, time and
// partition on line 1 for the event buffer. partitionText is "" if the event has no partition.
void DSCkeybushome::beginEvent(byte timeByte, int eventNumber, const std::string &partitionText, bool showEvent)
{
  const std::string timestamp = eventTimestamp(timeByte);
  if (showEvent)
  {
#ifdef USE_JSON_EVENT
    eventStatusMsg = "{\"time\":" + jsonString(timestamp);
#else
    eventStatusMsg = "[" + timestamp + "] ";
#endif
    return;
  }

  char number[12];
  snprintf(number, sizeof(number), "E:%03d ", eventNumber);
  std::string line = number + timestamp;
  if (!partitionText.empty())
    line += ", p:" + partitionText;
  publishLine1(line, activePartition);
}

// Adds the state of the partition (1-based) to a live event and publishes it.
void DSCkeybushome::publishEvent(byte partition, bool showEvent)
{
  if (!showEvent || eventStatusMsg.empty())
    return;

  std::string state;
  if (partition <= dscPartitions)
    getPartitionStatus(partition - 1, state);
#ifdef USE_JSON_EVENT
  eventStatusMsg.append(",\"status\":").append(jsonString(state));
  eventStatusMsg.append(",\"partition\":").append(std::to_string(partition)).append("}");
#else
  eventStatusMsg.append(FC(", Partition "));
  if (maxPartitions() > 1)
    eventStatusMsg.append(std::to_string(partition)).append(" ");
  eventStatusMsg.append(FC("status is ")).append(state);
#endif
  publishEventInfo(eventStatusMsg);
}

// Commands 0xA5 (live) and 0xAA (event buffer).
void DSCkeybushome::processEventBufferAA(bool showEvent)
{
#ifndef dscClassicSeries
  if (extendedBufferFlag)
    return; // the panel sends the same event as 0xEB/0xEC, which has more data

  eventStatusMsg = "";
  if (dsc.panelData[6] == 0 && dsc.panelData[7] == 0)
    return; // only a timestamp

  byte partition = dsc.panelData[3] >> 6;
  if (!partition)
    partition = activePartition;

  beginEvent(2, dsc.panelData[7], std::to_string(partition), showEvent);
  printPanelStatus(dsc.panelData[5] & 0x03, 6, partition, showEvent);
  publishEvent(partition, showEvent);
#endif
}

// Commands 0xEB (live) and 0xEC (event buffer), sent by panels with an extended event buffer.
void DSCkeybushome::processEventBufferEC(bool showEvent)
{
#ifndef dscClassicSeries
  extendedBufferFlag = true;
  eventStatusMsg = "";

  byte partition = activePartition;
  std::string partitionText;
  if (dsc.panelData[2] != 0)
  {
    partition = getPartitionE6(2);
    partitionText = std::to_string(partition);
  }

  const int eventNumber = dsc.panelData[9] + ((dsc.panelData[4] >> 6) * 256);
  beginEvent(3, eventNumber, partitionText, showEvent);
  printPanelStatus(dsc.panelData[7], 8, partition, showEvent);
  publishEvent(partition, showEvent);
#endif
}

// Decodes an event of any group. Unknown groups are ignored.
void DSCkeybushome::printPanelStatus(byte group, byte panelByte, byte partition, bool showEvent)
{
  switch (group)
  {
  case 0x00: printPanelStatus0(panelByte, partition, showEvent); break;
  case 0x01: printPanelStatus1(panelByte, partition, showEvent); break;
  case 0x02: printPanelStatus2(panelByte, partition, showEvent); break;
  case 0x03: printPanelStatus3(panelByte, partition, showEvent); break;
  case 0x04: printPanelStatus4(panelByte, partition, showEvent); break;
  case 0x05: printPanelStatus5(panelByte, partition, showEvent); break;
  case 0x14: printPanelStatus14(panelByte, partition, showEvent); break;
  case 0x16: printPanelStatus16(panelByte, partition, showEvent); break;
  case 0x17: printPanelStatus17(panelByte, partition, showEvent); break;
  case 0x18: printPanelStatus18(panelByte, partition, showEvent); break;
  case 0x1B: printPanelStatus1B(panelByte, partition, showEvent); break;
  }
}

// Describes an event about an access code, by the name of the user or else the number.
void DSCkeybushome::setUserEvent(EventText &ev, const char *label, byte code)
{
  ev.event = ev.line1 = label;
  ev.user = ev.line2 = getUserName(code, false, true);
}

// Describes an event about a zone (1-based).
void DSCkeybushome::setZoneEvent(EventText &ev, const char *label, byte zone, bool appendNumber)
{
  ev.event = ev.line1 = label;
  ev.zone = ev.line2 = getZoneName(zone, appendNumber);
}

// Describes an event about a numbered device, such as a keypad slot or a zone expander.
void DSCkeybushome::setDeviceEvent(EventText &ev, const char *label, int number)
{
  ev.event = ev.line1 = label;
  ev.zone = ev.line2 = std::to_string(number);
}

// Ends the decoding: adds a live event to eventStatusMsg, or shows an event of the event buffer on line 2.
// unknownText is shown on line 2 if the event wasn't decoded.
void DSCkeybushome::finishEvent(EventText &ev, bool decoded, const char *unknownText, bool showEvent)
{
  if (!showEvent)
  {
    publishLine2(decoded ? ev.line1 + " " + ev.line2 : std::string(unknownText), activePartition);
    return;
  }

  if (!decoded)
    ev.event = FCS("unknown data");
#ifdef USE_JSON_EVENT
  toLower(&ev.event);
  eventStatusMsg.append(",\"event\":").append(jsonString(ev.event));
  eventStatusMsg.append(",\"user\":").append(jsonString(ev.user));
  eventStatusMsg.append(",\"zone\":").append(jsonString(ev.zone));
#else
  eventStatusMsg.append(ev.event);
  if (!ev.user.empty())
    eventStatusMsg.append(" ").append(ev.user);
  if (!ev.zone.empty())
    eventStatusMsg.append(FC(" for ")).append(ev.zone);
#endif
}

// Group 0x00: alarms, tamper, arming and disarming, panel troubles
void DSCkeybushome::printPanelStatus0(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  switch (code)
  {
    // 0x09 - 0x28: Zone alarm, zones 1-32
    // 0x29 - 0x48: Zone alarm restored, zones 1-32
  case 0x49: ev.set(FCS("Duress alarm"), FCS(" ")); break;
  case 0x4A: ev.set(FCS("Disarmed"), FCS("Alarm mem")); break;
  case 0x4B: ev.set(FCS("Recent"), FCS("closing alarm")); break;
  case 0x4C: ev.set(FCS("Zone exp"), FCS("suprvis. alarm")); break;
  case 0x4D: ev.set(FCS("Zone exp"), FCS("suprvis. rest")); break;
  case 0x4E: ev.set(FCS("Keypad Fire"), FCS("alarm")); break;
  case 0x4F: ev.set(FCS("Keypad Aux"), FCS("alarm")); break;
  case 0x50: ev.set(FCS("Keypad Panic"), FCS("alarm")); break;
  case 0x51: ev.set(FCS("Aux input"), FCS("alarm")); break;
  case 0x52: ev.set(FCS("Keypad Fire"), FCS("alarm rest")); break;
  case 0x53: ev.set(FCS("Keypad Aux"), FCS("alarm rest")); break;
  case 0x54: ev.set(FCS("Keypad Panic"), FCS("alarm rest")); break;
  case 0x55: ev.set(FCS("Aux input"), FCS("alarm rest")); break;
  // 0x56 - 0x75: Zone tamper, zones 1-32
  // 0x76 - 0x95: Zone tamper restored, zones 1-32
  case 0x98: ev.set(FCS("Keypad"), FCS("lockout")); break;
  // 0x99 - 0xBD: Armed: Access_codes 1-34, 40-42
  case 0xBE: ev.set(FCS("Armed"), FCS("Partial")); break;
  case 0xBF:
    ev.set(FCS("Armed"), FCS("Special"));
    publishUserArmingDisarming("<quick arm>", partition);
    break;
  // 0xC0 - 0xE4: Disarmed: Access_codes 1-34, 40-42
  case 0xE5: ev.set(FCS("Auto-arm"), FCS("canc")); break;
  case 0xE6: ev.set(FCS("Disarmed"), FCS("Special")); break;
  case 0xE7: ev.set(FCS("Panel bat"), FCS("trble")); break;
  case 0xE8: ev.set(FCS("Panel AC"), FCS("trble")); break;
  case 0xE9: ev.set(FCS("Bell trble"), FCS(" ")); break;
  case 0xEA: ev.set(FCS("Fire zone"), FCS("trble")); break;
  case 0xEB: ev.set(FCS("Panel aux sup"), FCS("trble")); break;
  case 0xEC: ev.set(FCS("Tel line"), FCS("trble")); break;
  case 0xEF: ev.set(FCS("Panel bat"), FCS("rest")); break;
  case 0xF0: ev.set(FCS("Panel AC"), FCS("rest")); break;
  case 0xF1: ev.set(FCS("Bell rest"), FCS(" ")); break;
  case 0xF2: ev.set(FCS("Fire zone"), FCS("trble rest")); break;
  case 0xF3: ev.set(FCS("Panel aux sup"), FCS("rest")); break;
  case 0xF4: ev.set(FCS("Tel line"), FCS("rest")); break;
  case 0xF7: ev.set(FCS("Phone 1 FTC"), FCS(" ")); break;
  case 0xF8: ev.set(FCS("Phone 2 FTC"), FCS(" ")); break;
  case 0xF9: ev.set(FCS("Event buffer"), FCS("threshold")); break;
  case 0xFA: ev.set(FCS("DLS lead-in"), FCS(" ")); break;
  case 0xFB: ev.set(FCS("DLS lead-out"), FCS(" ")); break;
  case 0xFE: ev.set(FCS("Periodic test"), FCS("trans")); break;
  case 0xFF: ev.set(FCS("System test"), FCS(" ")); break;
  default: decoded = false;
  }

  if (inRange(code, 0x09, 0x28))
  {
    const byte zone = code - 0x08;
    if (zone <= maxZones)
      getZone(zone - 1)->alarm = true;
    setZoneEvent(ev, FCS("Zone alarm on"), zone);
    publishZoneAlarm(ev.zone, partition);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x29, 0x48))
  {
    setZoneEvent(ev, FCS("Zone alarm off"), code - 0x28);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x56, 0x75))
  {
    setZoneEvent(ev, FCS("Zone tamper ON"), code - 0x55);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x76, 0x95))
  {
    setZoneEvent(ev, FCS("Zone tamper OFF"), code - 0x75);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x99, 0xBD))
  {
    setUserEvent(ev, FCS("Armed by"), shortListAccessCode(code - 0x98));
    publishUserArmingDisarming(ev.user, partition);
    decoded = true;
  }
  else if (inRange(code, 0xC0, 0xE4))
  {
    setUserEvent(ev, FCS("Disarmed by"), shortListAccessCode(code - 0xBF));
    publishUserArmingDisarming(ev.user, partition);
    decoded = true;
  }

  finishEvent(ev, decoded, FCS("Unknown_data0  "), showEvent);
}

// Group 0x01: zone batteries, faults and bypasses, installer access, walk test
void DSCkeybushome::printPanelStatus1(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  switch (code)
  {
  case 0x03: ev.set(FCS("Cross zone"), FCS("alarm")); break;
  case 0x04: ev.set(FCS("Delinquency"), FCS("alarm")); break;
  case 0x05: ev.set(FCS("Late to close"), FCS(" ")); break;
  // 0x24 - 0x28: Access codes 33-34, 40-42
  case 0x29: ev.set(FCS("Download"), FCS("forced ans")); break;
  case 0x2B: ev.set(FCS("Armed"), FCS("Auto-arm")); break;
  // 0x2C - 0x4B: Zone battery restored, zones 1-32
  // 0x4C - 0x6B: Zone battery low, zones 1-32
  // 0x6C - 0x8B: Zone fault restored, zones 1-32
  // 0x8C - 0xAB: Zone fault, zones 1-32
  case 0xAC: ev.set(FCS("Exit inst"), FCS("prog")); break;
  case 0xAD: ev.set(FCS("Enter inst"), FCS("prog")); break;
  case 0xAE: ev.set(FCS("Walk test"), FCS("end")); break;
  case 0xAF: ev.set(FCS("Walk test"), FCS("begin")); break;
  // 0xB0 - 0xCF: Zones bypassed, zones 1-32
  case 0xD0: ev.set(FCS("Command"), FCS("output 4")); break;
  case 0xD1: ev.set(FCS("Exit fault"), FCS("pre-alert")); break;
  case 0xD2: ev.set(FCS("Armed"), FCS("Entry delay")); break;
  case 0xD3: ev.set(FCS("Downlook rem"), FCS("trig")); break;
  default: decoded = false;
  }

  if (inRange(code, 0x24, 0x28))
  {
    setUserEvent(ev, FCS("User "), shortListAccessCode(code - 0x03));
    decoded = true;
  }
  else if (inRange(code, 0x2C, 0x4B))
  {
    const byte zone = code - 0x2B;
    getZone(zone - 1)->battery_low = false;
    setZoneEvent(ev, FCS("Zone bat OK"), zone);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x4C, 0x6B))
  {
    const byte zone = code - 0x4B;
    getZone(zone - 1)->battery_low = true;
    setZoneEvent(ev, FCS("Zone bat LOW"), zone);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x6C, 0x8B))
  {
    const byte zone = code - 0x6B;
    getZone(zone - 1)->fault = false;
    setZoneEvent(ev, FCS("Zone fault OFF"), zone);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x8C, 0xAB))
  {
    const byte zone = code - 0x8B;
    getZone(zone - 1)->fault = true;
    setZoneEvent(ev, FCS("Zone fault ON"), zone);
    decoded = true;
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0xB0, 0xCF))
  {
    const byte zone = code - 0xAF;
    getZone(zone - 1)->bypassed = true;
    setZoneEvent(ev, FCS("Zone bypass ON"), zone);
    decoded = true;
    dsc.statusChanged = true;
  }

  finishEvent(ev, decoded, FCS("Unknown data1  "), showEvent);
}

// Group 0x02: ways of arming, menu access, command outputs, keypads and zone expanders
void DSCkeybushome::printPanelStatus2(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  switch (code)
  {
    // 0x67 - 0x69: Command outputs 1-3
  case 0x2A: ev.set(FCS("Quick exit"), FCS(" ")); break;
  case 0x63: ev.set(FCS("Keybus fault"), FCS("rest")); break;
  case 0x64: ev.set(FCS("Keybus fault"), FCS(" ")); break;
  case 0x66: ev.set(FCS("Zone bypass"), FCS("program")); break;
  case 0x8C: ev.set(FCS("Cold start"), FCS(" ")); break;
  case 0x8D: ev.set(FCS("Warm start"), FCS(" ")); break;
  case 0x8E: ev.set(FCS("Panel factory"), FCS("default")); break;
  case 0x91: ev.set(FCS("Swinger shutdown"), FCS(" ")); break;
  case 0x93: ev.set(FCS("Disarmed"), FCS("Keyswitch")); break;
  case 0x96: ev.set(FCS("Armed"), FCS("Keyswitch")); break;
  case 0x97: ev.set(FCS("Armed"), FCS("Keypad away")); break;
  case 0x98: ev.set(FCS("Armed"), FCS("Quick-arm")); break;
  case 0x99: ev.set(FCS("Activate"), FCS("stay/away zones")); break;
  case 0x9A: ev.set(FCS("Armed"), FCS("Stay")); break;
  case 0x9B: ev.set(FCS("Armed"), FCS("Away")); break;
  case 0x9C: ev.set(FCS("Armed"), FCS("No ent del")); break;
  // 0x9E - 0xC2: *1: Access_codes 1-34, 40-42
  // 0xC3 - 0xC5: *5: Access_codes 40-42
  // 0xC6 - 0xE5: Access_codes 1-34, 40-42
  // 0xE6 - 0xE8: *6: Access_codes 40-42
  // 0xE9 - 0xF0: Keypad restored: Slots 1-8
  // 0xF1 - 0xF8: Keypad trouble: Slots 1-8
  // 0xF9 - 0xFE: Zone expander restored: 1-6
  case 0xFF: ev.set(FCS("Zone exp"), FCS("trble:1")); break;
  default: decoded = false;
  }

  if (inRange(code, 0x67, 0x69))
  {
    setDeviceEvent(ev, FCS("Cmd O/P"), code - 0x66);
    decoded = true;
  }
  else if (inRange(code, 0x9E, 0xC2))
  {
    setUserEvent(ev, FCS("[*1] by"), shortListAccessCode(code - 0x9D));
    decoded = true;
  }
  else if (inRange(code, 0xC3, 0xC5))
  {
    setUserEvent(ev, FCS("[*5] by"), shortListAccessCode(code - 0xA0));
    decoded = true;
  }
  else if (inRange(code, 0xC6, 0xE5))
  {
    setUserEvent(ev, FCS("User"), shortListAccessCode(code - 0xC5));
    decoded = true;
  }
  else if (inRange(code, 0xE6, 0xE8))
  {
    setUserEvent(ev, FCS("[*6] by"), shortListAccessCode(code - 0xC3));
    decoded = true;
  }
  else if (inRange(code, 0xE9, 0xF0))
  {
    setDeviceEvent(ev, FCS("Keypad slot ok"), code - 0xE8);
    decoded = true;
  }
  else if (inRange(code, 0xF1, 0xF8))
  {
    setDeviceEvent(ev, FCS("Keypad slot trbl"), code - 0xF0);
    decoded = true;
  }
  else if (inRange(code, 0xF9, 0xFE))
  {
    setDeviceEvent(ev, FCS("Zone exp ok"), code - 0xF8);
    decoded = true;
  }

  finishEvent(ev, decoded, FCS("Unknown data2  "), showEvent);
}

// Group 0x03: troubles and tampers of modules and keypads
void DSCkeybushome::printPanelStatus3(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  switch (code)
  {
    // 0x00 - 0x04: Zone expander trouble, expanders 2-6
  case 0x05: ev.set(FCS("PC/RF5132:"), FCS("Suprvis. rest")); break;
  case 0x06: ev.set(FCS("PC/RF5132:"), FCS("Suprvis. trble")); break;
  case 0x09: ev.set(FCS("PC5204:"), FCS("Suprvis. rest")); break;
  case 0x0A: ev.set(FCS("PC5204:"), FCS("Suprvis. trble")); break;
  case 0x17: ev.set(FCS("Zone exp 7"), FCS("rest")); break;
  case 0x18: ev.set(FCS("Zone exp 7"), FCS("trble")); break;
  // 0x25 - 0x2C: Keypad tamper restored, slots 1-8
  // 0x2D - 0x34: Keypad tamper, slots 1-8
  // 0x35 - 0x3A: Module tamper restored, slots 9-14
  // 0x3B - 0x40: Module tamper, slots 9-14
  case 0x41: ev.set(FCS("PC/RF5132:"), FCS("Tamper rest")); break;
  case 0x42: ev.set(FCS("PC/RF5132: Tamper"), FCS(" ")); break;
  case 0x43: ev.set(FCS("PC5208: Tamper"), FCS("rest")); break;
  case 0x44: ev.set(FCS("PC5208: Tamper"), FCS(" ")); break;
  case 0x45: ev.set(FCS("PC5204: Tamper"), FCS("rest")); break;
  case 0x46: ev.set(FCS("PC5204: Tamper"), FCS(" ")); break;
  case 0x51: ev.set(FCS("Zone exp 7"), FCS("tamper rest")); break;
  case 0x52: ev.set(FCS("Zone exp 7"), FCS("tamper")); break;
  case 0xB3: ev.set(FCS("PC5204:"), FCS("Bat rest")); break;
  case 0xB4: ev.set(FCS("PC5204:"), FCS("Bat trble")); break;
  case 0xB5: ev.set(FCS("PC5204: Aux"), FCS("sup rest")); break;
  case 0xB6: ev.set(FCS("PC5204: Aux"), FCS("sup trble")); break;
  case 0xB7: ev.set(FCS("PC5204: Out 1"), FCS("rest")); break;
  case 0xB8: ev.set(FCS("PC5204: Out 1"), FCS("trble")); break;
  case 0xFF: ev.set(FCS("Ext status"), FCS(" ")); break;
  default: decoded = false;
  }

  if (code <= 0x04)
  {
    setDeviceEvent(ev, FCS("Zone exp trouble"), code + 2);
    decoded = true;
  }
  else if (inRange(code, 0x25, 0x2C))
  {
    setDeviceEvent(ev, FCS("keypad tamper off"), code - 0x24);
    decoded = true;
  }
  else if (inRange(code, 0x2D, 0x34))
  {
    setDeviceEvent(ev, FCS("keypad tamper on"), code - 0x2C);
    decoded = true;
  }
  else if (inRange(code, 0x35, 0x3A))
  {
    setDeviceEvent(ev, FCS("Zone exp tamper off"), code - 0x34);
    decoded = true;
  }
  else if (inRange(code, 0x3B, 0x40))
  {
    setDeviceEvent(ev, FCS("Zone exp tamper on"), code - 0x3A);
    decoded = true;
  }

  finishEvent(ev, decoded, FCS("Unknown data3  "), showEvent);
}

// Group 0x04: alarms and tamper of zones 33-64
void DSCkeybushome::printPanelStatus4(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  if (code <= 0x1F)
  {
    const byte zone = code + 33;
    if (zone <= maxZones)
      getZone(zone - 1)->alarm = true;
    setZoneEvent(ev, FCS("Zone alarm on"), zone);
    publishZoneAlarm(ev.zone, partition);
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x20, 0x3F))
  {
    setZoneEvent(ev, FCS("Zone alarm off"), code + 1);
  }
  else if (inRange(code, 0x40, 0x5F))
  {
    setZoneEvent(ev, FCS("Zone tamper on"), code - 31);
    dsc.statusChanged = true;
  }
  else if (inRange(code, 0x60, 0x7F))
  {
    setZoneEvent(ev, FCS("Tamper zone off"), code - 63);
    dsc.statusChanged = true;
  }
  else
  {
    switch (code)
    {
    case 0x86: ev.set(FCS("Period test"), FCS("trble")); break;
    case 0x87: ev.set(FCS("Exit fault"), FCS(" ")); break;
    case 0x89: ev.set(FCS("Alarm cancel"), FCS(" ")); break;
    default: decoded = false;
    }
  }

  finishEvent(ev, decoded, FCS("Unknown data4  "), showEvent);
}

// Group 0x05: arming and disarming with access codes 35-95
void DSCkeybushome::printPanelStatus5(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  if (code <= 0x39)
  {
    setUserEvent(ev, FCS("Armed by"), longListAccessCode(code + 0x23));
    publishUserArmingDisarming(ev.user, partition);
  }
  else if (inRange(code, 0x3A, 0x73))
  {
    setUserEvent(ev, FCS("Disarmed by"), longListAccessCode(code - 0x17));
    publishUserArmingDisarming(ev.user, partition);
  }
  else
    decoded = false;

  finishEvent(ev, decoded, FCS("Unknown data5  "), showEvent);
}

// Group 0x14: faults and bypasses of zones 33-64, TLink troubles
//
// Example: zone fault, zone 64
//   Command   Partition YYY1YYY2   MMMMDD DDDHHHHH MMMMMM             Status             CRC
//   11101011 0 00000000 00100001 00010110 11000000 00100100 00010100 01111111 11111111 10011000 [0xEB]
//   11101100 0 00000000 00100001 00010110 11000000 00100100 00010100 01111111 00001011 10100101 [0xEC] Event: 011
//   Byte 0   1    2        3        4        5        6        7        8        9        10
//
// Example: zone 64 bypassed on partition 1
//   11101011 0 00000001 00100001 00010110 11000000 00011000 00010100 10011111 00000000 10101110 [0xEB]
//   11101100 0 00000001 00100001 00010110 11000000 00011000 00010100 10011111 00010011 11000010 [0xEC] Event: 019
void DSCkeybushome::printPanelStatus14(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  // The zone name includes the zone number in this group
  if (inRange(code, 0x40, 0x5F))
  {
    setZoneEvent(ev, FCS("Zone restored"), code - 31, true);
  }
  else if (inRange(code, 0x60, 0x7F))
  {
    setZoneEvent(ev, FCS("Zone fault on"), code - 63, true);
  }
  else if (inRange(code, 0x80, 0x9F))
  {
    setZoneEvent(ev, FCS("Zone bypass on"), code - 95, true);
  }
  else
  {
    switch (code)
    {
    case 0xC0: ev.set(FCS("TLink"), FCS("com fault")); break;
    case 0xC2: ev.set(FCS("Tlink"), FCS("net fault")); break;
    case 0xC4: ev.set(FCS("TLink rec"), FCS("trouble")); break;
    case 0xC5: ev.set(FCS("TLink receiver"), FCS("restored")); break;
    default: decoded = false;
    }
  }

  finishEvent(ev, decoded, FCS("Unknown data14  "), showEvent);
}

// Group 0x16: trouble acknowledged, wireless delinquency
void DSCkeybushome::printPanelStatus16(byte panelByte, byte partition, bool showEvent)
{
  EventText ev;
  bool decoded = true;

  switch (dsc.panelData[panelByte])
  {
  case 0x80: ev.set(FCS("Trouble"), FCS("ack")); break;
  case 0x81: ev.set(FCS("RF delin"), FCS("trouble")); break;
  case 0x82: ev.set(FCS("RF delin"), FCS("rest")); break;
  default: decoded = false;
  }

  finishEvent(ev, decoded, FCS("Unknown data16 "), showEvent);
}

// Group 0x17: access to the *1, *2 and *3 menus
void DSCkeybushome::printPanelStatus17(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  // The first two ranges cover codes 1-34 and 40-42, the others cover 35-95
  if (code <= 0x24)
    setUserEvent(ev, FCS("[*2] by"), shortListAccessCode(code + 1));
  else if (inRange(code, 0x25, 0x49))
    setUserEvent(ev, FCS("[*3] by"), shortListAccessCode(code - 0x24));
  else if (inRange(code, 0x4A, 0x83))
    setUserEvent(ev, FCS("[*1] by"), longListAccessCode(code - 0x27));
  else if (inRange(code, 0x84, 0xBD))
    setUserEvent(ev, FCS("[*2] by"), longListAccessCode(code - 0x61));
  else if (inRange(code, 0xBE, 0xF7))
    setUserEvent(ev, FCS("[*3] by"), longListAccessCode(code - 0x9B));
  else
    decoded = false;

  finishEvent(ev, decoded, FCS("Unknown data17 "), showEvent);
}

// Group 0x18: access codes, access to the *5 and *6 menus
void DSCkeybushome::printPanelStatus18(byte panelByte, byte partition, bool showEvent)
{
  const byte code = dsc.panelData[panelByte];
  EventText ev;
  bool decoded = true;

  if (code <= 0x39)
    setUserEvent(ev, FCS("User "), longListAccessCode(code + 0x23));
  else if (inRange(code, 0x3A, 0x95))
    setUserEvent(ev, FCS("[*5] by"), longListAccessCode(code - 0x39));
  else if (inRange(code, 0x96, 0xF1))
    setUserEvent(ev, FCS("[*6] by"), longListAccessCode(code - 0x95));
  else
    decoded = false;

  finishEvent(ev, decoded, FCS("Unknown data18 "), showEvent);
}

// Group 0x1B: system reset
void DSCkeybushome::printPanelStatus1B(byte panelByte, byte partition, bool showEvent)
{
  EventText ev;
  const bool decoded = dsc.panelData[panelByte] == 0xF1;
  if (decoded)
    ev.set(FCS("System reset "), FCS("trans"));

  finishEvent(ev, decoded, FCS("Unknown data1b "), showEvent);
}

void DSCkeybushome::toLower(std::string *s)
{
  for (auto &c : *s)
    c = tolower(c);
}

// Returns the number of partitions that are in use.
byte DSCkeybushome::maxPartitions()
{
  byte count = 0;
  for (byte partition = 0; partition < dscPartitions; partition++)
  {
    if (!dsc.disabled[partition])
      count++;
  }
  return count;
}

// ---------------------------------------------------------------------------------------------------
// 13. Status descriptions
// ---------------------------------------------------------------------------------------------------

// Stores the state of a partition (0-based) in status, in the terms of Home Assistant's alarm panel, and returns it.
const char *DSCkeybushome::getPartitionStatus(byte partition, std::string &status)
{
  if (dsc.status[partition] == KP_DISARMED)
    status = FC(STATUS_DISARMED);
  else if (dsc.alarm[partition])
    status = FC(STATUS_TRIGGERED);
  else if (dsc.exitDelay[partition])
    status = FC(STATUS_EXIT);
  else if (dsc.entryDelay[partition])
    status = FC(STATUS_ENTRY);
  else if (dsc.noEntryDelay[partition])
    status = FC(STATUS_NIGHT);
  else if (dsc.armedStay[partition])
    status = FC(STATUS_STAY);
  else if (dsc.armedAway[partition])
    status = FC(STATUS_ARM);
#ifdef DETAILED_PARTITION_STATE
  else if (dsc.ready[partition])
    status = FC(STATUS_READY);
  else if (dsc.status[partition] != KP_ENTER_ACCESS_CODE &&
           !(dsc.status[partition] > 0x03 && dsc.status[partition] < 0x0e))
    status = FC(STATUS_NOT_READY);
#endif
  else
    status = FC(STATUS_DISARMED);
  return status.c_str();
}

// Short text of a partition status code, for the partition message sensor. The LCD texts are in describeStatus().
const __FlashStringHelper *DSCkeybushome::statusText(uint8_t statusCode)
{
  switch (statusCode)
  {
  case 0x01: return F("Ready");
  case 0x02: return F("Stay zones open");
  case 0x03: return F("Zones open");
  case 0x04: return F("Armed stay");
  case 0x05: return F("Armed away");
  case 0x06: return F("No entry delay");
  case 0x07: return F("Failed to arm");
  case 0x08: return F("Exit delay");
  case 0x09: return F("No entry delay");
  case 0x0B: return F("Quick exit");
  case 0x0C: return F("Entry delay");
  case 0x0D: return F("Alarm memory");
  case 0x10: return F("Keypad lockout");
  case 0x11: return F("Alarm");
  case 0x14: return F("Auto-arm");
  case 0x15: return F("Arm with bypass");
  case 0x16: return F("No entry delay");
  case 0x17: return F("Power failure"); //??? not sure
  case 0x22: return F("Alarm memory");
  case 0x33: return F("Busy");
  case 0x3D: return F("Disarmed");
  case 0x3E: return F("Disarmed");
  case 0x40: return F("Keypad blanked");
  case 0x8A: return F("Activate zones");
  case 0x8B: return F("Quick exit");
  case 0x8E: return F("Invalid option");
  case 0x8F: return F("Invalid code");
  case 0x9E: return F("Enter * code");
  case 0x9F: return F("Access_code");
  case 0xA0: return F("Zone bypass");
  case 0xA1: return F("Trouble menu");
  case 0xA2: return F("Alarm memory");
  case 0xA3: return F("Door chime on");
  case 0xA4: return F("Door chime off");
  case 0xA5: return F("Master code");
  case 0xA6: return F("Access codes");
  case 0xA7: return F("Enter new code");
  case 0xA9: return F("User function");
  case 0xAA: return F("Time and Date");
  case 0xAB: return F("Auto-arm time");
  case 0xAC: return F("Auto-arm on");
  case 0xAD: return F("Auto-arm off");
  case 0xAF: return F("System test");
  case 0xB0: return F("Enable DLS");
  case 0xB2: return F("Command output");
  case 0xB7: return F("Installer code");
  case 0xB8: return F("Enter * code");
  case 0xB9: return F("Zone tamper");
  case 0xBA: return F("Zones low batt.");
  case 0xC6: return F("Zone fault menu");
  case 0xC8: return F("Service required");
  case 0xD0: return F("Keypads low batt");
  case 0xD1: return F("Wireless low bat");
  case 0xE4: return F("Installer menu");
  case 0xE5: return F("Keypad slot");
  case 0xE6: return F("Input: 2 digits");
  case 0xE7: return F("Input: 3 digits");
  case 0xE8: return F("Input: 4 digits");
  case 0xEA: return F("Code: 2 digits");
  case 0xEB: return F("Code: 4 digits");
  case 0xEC: return F("Input: 6 digits");
  case 0xED: return F("Input: 32 digits");
  case 0xEE: return F("Input: option");
  case 0xF0: return F("Function key 1");
  case 0xF1: return F("Function key 2");
  case 0xF2: return F("Function key 3");
  case 0xF3: return F("Function key 4");
  case 0xF4: return F("Function key 5");
  case 0xF8: return F("Keypad program");
  case 0xFF: return F("Disabled");
  default: return F("Unknown");
  }
}

} // namespace alarm_panel
} // namespace esphome
