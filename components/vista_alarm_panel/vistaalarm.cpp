// See vistaalarm.h for an overview. For documentation see the project at
// https://github.com/Dilbert66/esphome-vistaecp
//
// This file is organized as follows:
//   1. Setup and shutdown
//   2. Sensors and zones
//   3. Commands to the panel
//   4. AUI (graphic keypad) requests
//   5. Main loop
//   6. Device messages (expanders, relays, RF)
//   7. Keypad display (F7) messages
//   8. Zone refresh and extended zone status
//   9. Long range radio (LRR) messages
//  10. Logging and conversion helpers
//  11. Contact ID event descriptions

#include "vistaalarm.h"

#include <algorithm>

#if !defined(ARDUINO_MQTT)
#include "esphome/components/network/util.h"
#endif

#if defined(ESP32)
#include <esp_chip_info.h>
#include <esp_task_wdt.h>
#endif

// Panel activity goes to the serial port in the standalone build and to the ESPHome log otherwise
#if defined(ARDUINO_MQTT)
#define PANEL_LOGD(format, ...) Serial.printf(format "\n", ##__VA_ARGS__)
#define PANEL_LOGI(format, ...) Serial.printf(format "\n", ##__VA_ARGS__)
#define PANEL_LOGW(format, ...) Serial.printf(format "\n", ##__VA_ARGS__)
#else
#define PANEL_LOGD(format, ...) ESP_LOGD(TAG, format, ##__VA_ARGS__)
#define PANEL_LOGI(format, ...) ESP_LOGI(TAG, format, ##__VA_ARGS__)
#define PANEL_LOGW(format, ...) ESP_LOGW(TAG, format, ##__VA_ARGS__)
#endif

#if !defined(ARDUINO_MQTT)
namespace esphome
{
namespace alarm_panel
{

Vista vista;

static const char *const TAG = "vista_alarm";

vistaECPHome *alarmPanelPtr;

#if defined(ESPHOME_MQTT)
std::function<void(const std::string &, JsonObject)> mqtt_callback;
const char *setalarmcommandtopic = "/alarm/set";
#endif
#endif  // !ARDUINO_MQTT

// First byte of the messages we handle
static constexpr uint8_t MSG_LOOP_DEVICE = 0xF0;  // polling loop device
static constexpr uint8_t MSG_AUI = 0xF2;          // AUI (graphic keypad) message
static constexpr uint8_t MSG_KEYS = 0xF6;         // keypad sending keys
static constexpr uint8_t MSG_DISPLAY = 0xF7;      // keypad display update
static constexpr uint8_t MSG_LRR = 0xF9;          // long range radio (event report)
static constexpr uint8_t MSG_EXPANDER = 0xFA;     // zone expander or relay module
static constexpr uint8_t MSG_RF = 0xFB;           // RF receiver

static constexpr size_t AUI_QUEUE_MAX = 5;
static constexpr unsigned long AUI_RESPONSE_TIMEOUT = 5000;  // ms
static constexpr unsigned long LOST_DATA_LOG_INTERVAL = 10000;  // ms, at most one warning in this time
static constexpr unsigned long REFRESH_INTERVAL = 60000;     // ms between republishing all statuses

// ===================================================================================================
// 1. Setup and shutdown
// ===================================================================================================

vistaECPHome::vistaECPHome(char kpaddr, int receivePin, int transmitPin, int monitorTxPin, int maxzones,
                           int maxpartitions, bool invertrx, bool inverttx, bool invertmon, uint8_t inputrx,
                           uint8_t inputmon)
    : _keypadAddr1(kpaddr),
      _rxPin(receivePin),
      _txPin(transmitPin),
      _monitorPin(monitorTxPin),
      _maxZones(maxzones),
      _maxPartitions(maxpartitions),
      _invertRx(invertrx),
      _invertTx(inverttx),
      _invertMon(invertmon),
      _inputRx(inputrx),
      _inputMon(inputmon)
{
  // The () zero initializes the memory
  _partitionKeypads = new char[_maxPartitions + 1]();
  _partitions = new uint8_t[_maxPartitions]();
  partitionStates = new partitionStateType[_maxPartitions]();
  fireStatus = new alarmStatusType();
  panicStatus = new alarmStatusType();
  alarmPanelPtr = this;
#if defined(ESPHOME_MQTT)
  mqtt_callback = on_json_message_callback;
#endif
}

vistaECPHome::~vistaECPHome()
{
  delete[] _partitionKeypads;
  delete[] _partitions;
  delete[] partitionStates;
  delete fireStatus;
  delete panicStatus;
}

void vistaECPHome::stop()
{
#if defined(ESP32)
  if (xHandle != nullptr)
    vTaskSuspend(xHandle);
#endif
  vista.stop();
}

void vistaECPHome::set_auiaddr(uint8_t addr)
{
  switch (addr)
  {
    case 1:
    case 2:
    case 5:
    case 6:
      _auiAddr = addr;
      _auiAddrMask = 1 << addr;
      break;
    default:
      _auiAddr = 0;
      _auiAddrMask = 0;
  }
}

void vistaECPHome::set_text(uint8_t text_idx, const char *text)
{
  switch (text_idx)
  {
    case 1:
      FAULT = text;
      break;
    case 2:
      BYPAS = text;
      break;
    case 3:
      ALARM = text;
      break;
    case 4:
      FIRE = text;
      break;
    case 5:
      CHECK = text;
      break;
    case 6:
      TRBL = text;
      break;
    case 7:
      HITSTAR = text;
      break;
    default:
      break;
  }
}

// The driver only uses addresses 16 to 23 as its own keypad address
void vistaECPHome::setDefaultKpAddr(uint8_t p)
{
  if (p > _maxPartitions || p < 1)
    return;
  uint8_t addr = _partitionKeypads[p];
  if (addr > 15 && addr < 24)
    vista.setKpAddr(addr);
}

#if !defined(ARDUINO_MQTT)
// Shown in the log after a boot, and each time someone connects to the log
void vistaECPHome::dump_config()
{
  ESP_LOGCONFIG(TAG, "Vista alarm panel, version " VISTA_PANEL_VERSION);
  time::RealTimeClock::dump_config();
}
#endif

#if defined(ARDUINO_MQTT)
void vistaECPHome::begin()
#else
void vistaECPHome::setup()
#endif
{
#ifdef ESP32
  ESP_LOGD(TAG, "Start setup: Free heap: %lu", esp_get_free_heap_size());
#endif

#if !defined(ARDUINO_MQTT)
  // Change the polling interval from the default 16ms to 8ms, so that we do not miss a response window
  // on commands.
  set_update_interval(8);
#endif

#if defined(ESPHOME_MQTT)
  _topicPrefix = mqtt::global_mqtt_client->get_topic_prefix();
  mqtt::MQTTDiscoveryInfo mqttDiscInfo = mqtt::global_mqtt_client->get_discovery_info();
  _topic = mqttDiscInfo.prefix + "/alarm_control_panel/" + _topicPrefix + "/config";
  mqtt::global_mqtt_client->subscribe_json(_topicPrefix + setalarmcommandtopic, mqtt_callback);
#endif

#if defined(USE_API)
#if defined(USE_API_CUSTOM_SERVICES) || defined(USE_API_SERVICES)
  register_service(&vistaECPHome::set_panel_time, "set_panel_time", {});
  register_service(&vistaECPHome::alarm_keypress, "alarm_keypress", {"keys"});
  register_service(&vistaECPHome::send_cmd_bytes, "send_cmd_bytes", {"addr", "hexdata", "isaui"});
  register_service(&vistaECPHome::alarm_keypress_partition, "alarm_keypress_partition", {"keys", "partition"});
  register_service(&vistaECPHome::alarm_disarm, "alarm_disarm", {"code", "partition"});
  register_service(&vistaECPHome::alarm_arm_home, "alarm_arm_home", {"partition"});
  register_service(&vistaECPHome::alarm_arm_night, "alarm_arm_night", {"partition"});
  register_service(&vistaECPHome::alarm_arm_away, "alarm_arm_away", {"partition"});
  register_service(&vistaECPHome::alarm_trigger_panic, "alarm_trigger_panic", {"code", "partition"});
  register_service(&vistaECPHome::alarm_trigger_fire, "alarm_trigger_fire", {"code", "partition"});
  register_service(&vistaECPHome::set_zone_fault, "set_zone_fault", {"zone", "fault"});
#else
#error "Missing 'custom_services: true' line in the api: section"
#endif
#endif

  // Publish the initial states
  publishSystemStatus(STATUS_ONLINE, 1);
  publishStatus(SAC, true, 1);

  vista.lrrSupervisor = _lrrSupervisor;  // if true, we emulate an lrr supervisor. Use when there is no real one
  setDefaultKpAddr(_defaultPartition);

  for (uint8_t p = 0; p < _maxPartitions; p++)
  {
    partitionStates[p] = partitionStates_INIT;
    _partitions[p] = 0;
    publishSystemStatus(STATUS_NOT_READY, p + 1);
    publishBeeps(0, p + 1);
  }
  publishLrrMsg("ESP Restart");
  publishRfMsg(" ");

#if defined(ESP32)
  // The panel gets its own task, on the second core if there is one. This keeps its interrupts off the
  // core that runs the network code.
  esp_chip_info_t info;
  esp_chip_info(&info);
  ESP_LOGD(TAG, "Cores: %d", info.cores);
  ESP_LOGD(TAG, "Running on core %d", xPortGetCoreID());
  uint8_t core = info.cores > 1 ? ASYNC_CORE : 0;
  xTaskCreatePinnedToCore(this->cmdQueueTask,  // function to implement the task
                          "cmdQueueTask",      // name of the task
                          3200,                // stack size
                          (void *) this,       // task input parameter
                          10,                  // priority of the task
                          &xHandle,            // task handle
                          core);               // core where the task should run
  ESP_LOGD(TAG, "Completed setup. Free heap=%lu", esp_get_free_heap_size());
#else
  vista.begin(_rxPin, _txPin, _keypadAddr1, _monitorPin, _invertRx, _invertTx, _invertMon, _inputRx, _inputMon);
#endif
}

// ===================================================================================================
// 2. Sensors and zones
// ===================================================================================================

#if defined(ARDUINO_MQTT)

void vistaECPHome::publishBinaryState(const std::string &idstr, uint8_t num, bool open)
{
  if (binarySensorCallback != NULL)
    binarySensorCallback(idstr, num, open);
}

void vistaECPHome::publishTextState(const std::string &idstr, uint8_t num, std::string *text, bool onlyChanges)
{
  if (textSensorCallback != NULL)
    textSensorCallback(idstr, num, text);
}

void vistaECPHome::publishZoneStatus(sensorObjType *zt, const char *open)
{
  if (zt == NULL || !zt->zone)
    return;
  std::string text = open;
  publishTextState(SZONE, zt->zone, &text);
}

void vistaECPHome::publishZoneStatus(sensorObjType *zt, bool open)
{
  if (zt == NULL || !zt->zone)
    return;
  publishBinaryState(SZONE, zt->zone, open);
}

void vistaECPHome::createZone(uint16_t z, uint8_t p)
{
  sensorObjType *zt = getZone(z);
  if (zt->zone == z)
    return;

  sensorObjType n = sensorObjType_INIT;
  n.zone = z;
  n.active = true;
  n.partition = p;
  getRFSerial(&n);

  extZones.push_back(n);
  PANEL_LOGD("added zone %d", extZones.back().zone);
  publishZoneStatus(&n, "C");
  publishZoneStatus(&n, false);
}

#else

// Builds the id code of a sensor, e.g. "rdy" and 1 give "rdy_1". No number is added for 0.
static std::string sensorId(const std::string &idstr, uint8_t num)
{
  return num ? idstr + "_" + std::to_string(num) : idstr;
}

// The friendly name of an entity. ESPHome replaced get_name() in 2026.11.
static std::string entityName(EntityBase *entity)
{
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 11, 0)
  char name_buf[ENTITY_NAME_BUF_SIZE];
  return entity->get_name_to(name_buf).c_str();
#else
  return entity->get_name().c_str();
#endif
}

void vistaECPHome::publishBinaryState(const std::string &idstr, uint8_t num, bool open)
{
  sensorObjType *s = getSensorObj(sensorId(idstr, num).c_str());
  if (s == nullptr || s->entity == nullptr || !s->is_binary)
    return;

  auto *bs = static_cast<binary_sensor::BinarySensor *>(s->entity);
  if (bs->state != open)
    bs->publish_state(open);
}

void vistaECPHome::publishTextState(const std::string &idstr, uint8_t num, std::string *text, bool onlyChanges)
{
  sensorObjType *s = getSensorObj(sensorId(idstr, num).c_str());
  if (s == nullptr || s->entity == nullptr || s->is_binary)
    return;

  // ESPHome sends every publish to its clients, even if the text is the same
  auto *ts = static_cast<text_sensor::TextSensor *>(s->entity);
  if (!onlyChanges || ts->get_raw_state() != *text)
    ts->publish_state(*text);
}

void vistaECPHome::publishZoneStatus(sensorObjType *zt, const char *open)
{
  if (zt == NULL || !zt->zone)
    return;
  EntityBase *sensor = zt->is_binary ? zt->otherEntity : zt->entity;
  if (sensor != nullptr)
    static_cast<text_sensor::TextSensor *>(sensor)->publish_state(open);
}

void vistaECPHome::publishZoneStatus(sensorObjType *zt, bool open)
{
  if (zt == NULL || !zt->zone)
    return;
  EntityBase *sensor = zt->is_binary ? zt->entity : zt->otherEntity;
  if (sensor != nullptr)
    static_cast<binary_sensor::BinarySensor *>(sensor)->publish_state(open);
}

const char *vistaECPHome::getIdType(const EntityBase *entity)
{
  if (entity == nullptr)
    return "";
  auto it = std::find_if(extZones.begin(), extZones.end(),
                         [entity](sensorObjType &f) { return f.entity == entity || f.otherEntity == entity; });
  return it != extZones.end() ? it->id_type : "";
}

const char *get_id_type(const EntityBase *entity)
{
  return alarmPanelPtr != nullptr ? alarmPanelPtr->getIdType(entity) : "";
}

// Called by the generated code for each binary and text sensor in the yaml. id_type names what the
// sensor shows, e.g. "z5" for zone 5 or "rdy_1" for the ready light of partition 1.
void vistaECPHome::createSensorFromObj(EntityBase *entity, uint8_t p, uint32_t serial, uint8_t loop, uint8_t type,
                                       bool emulated, const char *id_type, bool is_binary)
{
  if (strcmp(id_type, "") == 0)
    return;

  // Get the zone number. It stays 0 for sensors that are not zones.
  int z = 0;
  MatchState ms;
  ms.Target((char *) id_type);
  if (ms.Match("^[zZ](%d+)$") == REGEXP_MATCHED)
  {
    char buf[20];
    ms.GetCapture(buf, 0);
    z = toInt(buf, 10);
  }

  // A zone can have one binary and one text sensor. If the zone already exists, add the second sensor and
  // fill in what the zone does not have yet.
  if (z)
  {
    sensorObjType *n = getZone(z);
    if (n->zone == z)
    {
      if (n->is_binary == is_binary || n->otherEntity != nullptr)
      {
        ESP_LOGE(TAG, "Zone %d already has a %s sensor, ignoring the extra one", z, is_binary ? "binary" : "text");
        return;
      }
      n->otherEntity = entity;
      if (!n->partition)
        n->partition = p;
      if (!n->serial && serial)
      {
        n->serial = serial;
        n->type = type;
        n->loopmask = getLoopMask(loop, type);
      }
      n->emulated = n->emulated || emulated;
      if (!is_binary)
        publishZoneStatus(n, "C");
      return;
    }
  }

  sensorObjType s = sensorObjType_INIT;
  s.zone = z;
  s.active = true;
  s.partition = p;
  s.type = type;
  s.emulated = emulated;
  s.is_binary = is_binary;
  s.id_type = id_type;
  s.entity = entity;

  // The serial number comes from the sensor's own settings, or else from the rfseriallookup list
  if (serial == 0)
    getRFSerial(&s);
  else
  {
    s.serial = serial;
    s.loopmask = getLoopMask(loop, type);
  }

  extZones.push_back(s);
  if (!is_binary && z)
    publishZoneStatus(&s, "C");
  if (z)
    ESP_LOGD(TAG, "added  zone %d, serial=%lu", extZones.back().zone, s.serial);
}

#endif  // !ARDUINO_MQTT

vistaECPHome::sensorObjType *vistaECPHome::getSensorObj(const char *id_type)
{
  auto it = std::find_if(extZones.begin(), extZones.end(),
                         [id_type](sensorObjType &f) { return strcmp(f.id_type, id_type) == 0; });
  return it != extZones.end() ? &(*it) : nullptr;
}

vistaECPHome::sensorObjType *vistaECPHome::getZone(uint16_t z)
{
  auto it = std::find_if(extZones.begin(), extZones.end(), [z](sensorObjType &f) { return f.zone == z; });
  if (it != extZones.end())
    return &(*it);
#if defined(ARDUINO_MQTT)
  return createZone(z);
#else
  return &sensorObjType_INIT;
#endif
}

vistaECPHome::sensorObjType *vistaECPHome::getZoneFromSerial(uint32_t serialCode)
{
  auto it = std::find_if(extZones.begin(), extZones.end(),
                         [serialCode](sensorObjType &f) { return f.serial == serialCode; });
  return it != extZones.end() ? &(*it) : &sensorObjType_INIT;
}

// Returns the zone's friendly name, or its number if it has none
std::string vistaECPHome::getZoneName(uint16_t zone)
{
  if (!zone)
    return "0";  // 0 means no zone. Sensors that are not zones also have number 0.
#if !defined(ARDUINO_MQTT)
  auto it = std::find_if(extZones.begin(), extZones.end(),
                         [zone](sensorObjType &f) { return f.zone == zone; });
  if (it != extZones.end() && it->entity != nullptr)
  {
    return entityName(it->entity);
  }
#endif
  return std::to_string(zone);
}

// Bit of the RF status byte that is set when the given loop is open
uint8_t vistaECPHome::getLoopMask(uint8_t loop, uint8_t type)
{
  if (type != RF_TYPE)
    return type;  // temp for LOOP_TYPE

  switch (loop)
  {
    case 2:
      return 0x20;
    case 3:
      return 0x10;
    case 4:
      return 0x40;
    case 1:
    default:
      return 0x80;
  }
}

// Looks up the RF settings of a zone in the rfseriallookup list ("serial:loop:zone,serial:loop:zone,...")
void vistaECPHome::getRFSerial(sensorObjType *zt)
{
  if (_rfSerialLookup == NULL || !*_rfSerialLookup)
    return;

  std::string s = _rfSerialLookup;
  s.append(",");

  size_t pos;
  while ((pos = s.find(',')) != std::string::npos)
  {
    std::string entry = s.substr(0, pos);
    s.erase(0, pos + 1);

    size_t sep1 = entry.find(':');
    size_t sep2 = entry.find(':', sep1 + 1);
    if (sep1 == std::string::npos || sep2 == std::string::npos)
      continue;

    std::string serialText = entry.substr(0, sep1);
    std::string loopText = entry.substr(sep1 + 1, sep2 - sep1 - 1);
    std::string zoneText = entry.substr(sep2 + 1);
    if (serialText == "" || loopText == "" || zoneText == "")
      continue;

    uint16_t zone = toInt(zoneText, 10);
    uint8_t loop = toInt(loopText, 10);
    uint32_t rfserial = toInt(serialText, 10);
    if (rfserial > 0 && zt->zone == zone)
    {
      zt->loopmask = getLoopMask(loop, RF_TYPE);
      zt->serial = rfserial;
      zt->type = RF_TYPE;
      return;
    }
  }
}

// Zone number for a channel (1 to 8) of a zone expander. Module 7 has zones 9-16, 8 has 17-24, up to
// module 11 with 41-48. Returns 0 for any other address.
int vistaECPHome::getZoneFromChannel(uint8_t deviceAddress, uint8_t channel)
{
  if (deviceAddress < 7 || deviceAddress > 11)
    return 0;
  return channel + (deviceAddress - 6) * 8;
}

// Publishes the state of a zone.
// Text sensors get [B|A](T|O|C)[L]: Bypassed or Alarm, then Trouble, Open or Closed, then Low battery.
// Binary sensors are on when the zone is open or in trouble.
void vistaECPHome::zoneStatusUpdate(sensorObjType *zt)
{
  if (!zt->zone)
    return;

  // Something else closed it, so if a display message opens it again, it must time out again
  if (!zt->open)
    zt->auiOpen = false;

  std::string msg;
  if (zt->bypass)
    msg = "B";
  else if (zt->alarm)
    msg = "A";

  if (zt->check)
    msg += "T";
  else
    msg += zt->open ? "O" : "C";

  if (zt->lowbat || zt->rflowbat)
    msg += "L";

  publishZoneStatus(zt, msg.c_str());

  if (zt->zone <= _maxZones)
    publishZoneStatus(zt, zt->open || zt->check);
  else
    publishZoneStatus(zt, zt->check || zt->open || zt->alarm || zt->trouble);
}

// Sets the zone's partition to the first one that the current display message is for
void vistaECPHome::assignPartitionToZone(sensorObjType *zt)
{
  if (!zt->zone)
    return;
  for (int p = 1; p <= _maxPartitions; p++)
  {
    if (_partitions[p - 1])
    {
      ESP_LOGD(TAG, "Assigning partition %d, to zone %d", p, zt->zone);
      zt->partition = p;
      break;
    }
  }
}

// ===================================================================================================
// 3. Commands to the panel
// ===================================================================================================

void vistaECPHome::alarm_disarm(std::string code, int32_t partition) { set_alarm_state("D", code, partition); }

void vistaECPHome::alarm_arm_home(int32_t partition) { set_alarm_state("S", "", partition); }

void vistaECPHome::alarm_arm_night(int32_t partition) { set_alarm_state("N", "", partition); }

void vistaECPHome::alarm_arm_away(int32_t partition) { set_alarm_state("A", "", partition); }

void vistaECPHome::alarm_trigger_fire(std::string code, int32_t partition) { set_alarm_state("F", code, partition); }

void vistaECPHome::alarm_trigger_panic(std::string code, int32_t partition) { set_alarm_state("P", code, partition); }

// Returns the keypad address of a partition, or 0 if we can't send commands to it
uint8_t vistaECPHome::getKeypadAddress(int partition)
{
  if (partition < 1 || partition > _maxPartitions)
  {
    PANEL_LOGW("Command ignored: partition %d is not between 1 and maxpartitions (%d)", partition, _maxPartitions);
    return 0;
  }
  uint8_t addr = _partitionKeypads[partition];
  if (addr < 1 || addr > 23)
  {
    PANEL_LOGW("Command ignored: partition %d has no keypad address", partition);
    return 0;
  }
  return addr;
}

// Queues all of the keys, or none if they do not fit. Don't log the keys, they can contain a code.
bool vistaECPHome::sendKeys(const std::string &keys, uint8_t addr)
{
  if (vista.write(keys.c_str(), addr))
    return true;
  PANEL_LOGW("Keys for keypad address %d not sent: they do not fit in the key queue", addr);
  return false;
}

bool vistaECPHome::sendBytes(const char *bytes, size_t len, uint8_t addr, bool isAui)
{
  if (vista.writeDirect(bytes, addr, len, isAui))
    return true;
  PANEL_LOGW("%d bytes for address %d not sent: they do not fit in the key queue, or the address is not 1 to 23",
             (int) len, addr);
  return false;
}

// Sends the keys for an action to the panel. Actions that need a code are skipped without a 4 digit code.
//   S = arm stay, A or W = arm away, I = arm instant, N = arm night (ignored when already armed)
//   D = disarm, F = fire, P = panic, B = bypass, Y = code + 600
void vistaECPHome::set_alarm_state(std::string const &state, std::string code, int partition)
{
  if (_requireDisarmCode && state == "D" && code.empty())
  {
    PANEL_LOGW("Disarm refused: no code was given and require_disarm_code is on");
    return;
  }

  // Use the configured access code if we did not get a code. A wrong code is not replaced, so it is refused.
  if (code.empty())
    code = _accessCode;
  const bool hasCode = code.length() == 4 && isInt(code, 10);

  uint8_t addr = getKeypadAddress(partition);
  if (!addr)
    return;

  // Arming is the code, or # for quick arm, followed by the keys for the arm type
  const char *armKeys = nullptr;
  if (state == "S")
    armKeys = "3";
  else if (state == "A" || state == "W")
    armKeys = "2";
  else if (state == "I")
    armKeys = "7";
  else if (state == "N")
    armKeys = "33";

  if (armKeys != nullptr)
  {
    if (partitionStates[partition - 1].previousLightState.armed)
    {
      PANEL_LOGD("Arm command ignored: partition %d is already armed", partition);
      return;
    }
    if (_quickArm)
    {
      sendKeys(std::string("#") + armKeys, addr);
      return;
    }
  }
  else if (state == "F" || state == "P")
  {
    sendKeys(state, addr);
    return;
  }
  else if (state != "B" && state != "Y" && state != "D")
    return;

  // The rest starts with the code. Always send the code and its command in one call, so that the panel can't
  // get one without the other.
  if (!hasCode)
  {
    PANEL_LOGW("Command %s ignored: it needs a 4 digit access code", state.c_str());
    return;
  }
  if (armKeys != nullptr)
    sendKeys(code + armKeys, addr);
  else if (state == "B")
    sendKeys(code + "6#", addr);
  else if (state == "Y")
    sendKeys(code + "600", addr);
  else
  {
    // The disarm sequence is sent twice. If only one fits in the queue, that one is still sent.
    if (sendKeys(code + "1", addr))
      sendKeys(code + "1", addr);
  }
}

void vistaECPHome::alarm_keypress(std::string keystring) { alarm_keypress_partition(keystring, _defaultPartition); }

// Sends keys to the panel. A single letter R, A, W, S, N, I, B or Y is a command and not a key.
void vistaECPHome::alarm_keypress_partition(std::string keystring, int32_t partition)
{
  if (!partition)
    partition = _defaultPartition;

  // The keys can contain the access code, so only show them at the highest debug level
  if (_debug > 3)
  {
    PANEL_LOGD("Writing keys: %s to partition %ld", keystring.c_str(), partition);
  }
  else if (_debug > 0)
  {
    PANEL_LOGD("Writing cmd to partition %ld", partition);
  }

  // Refresh all statuses
  if (keystring == "R")
  {
    forceRefreshGlobal = true;
    return;
  }

  // Commands, see set_alarm_state()
  if (keystring.length() == 1 && std::string("AWSNIBY").find(keystring) != std::string::npos)
  {
    set_alarm_state(keystring, "", partition);
    return;
  }

  uint8_t addr = getKeypadAddress(partition);
  if (addr)
    sendKeys(keystring, addr);
}

void vistaECPHome::send_cmd_bytes(int32_t addr, std::string hexbytes, bool isAui)
{
  if (_debug > 3)
    ESP_LOGD(TAG, "Cmd bytes=%s", hexbytes.c_str());
  hexbytes.erase(std::remove(hexbytes.begin(), hexbytes.end(), ' '), hexbytes.end());
  writeHexBytes(hexbytes, addr, isAui);
}

// Converts pairs of hex digits to bytes and sends them. An odd last digit is ignored.
void vistaECPHome::writeHexBytes(const std::string &hex, uint8_t addr, bool isAui)
{
  std::vector<char> bytes(hex.length() / 2);
  for (size_t i = 0; i < bytes.size(); i++)
    bytes[i] = toInt(hex.substr(i * 2, 2), 16);
  sendBytes(bytes.data(), bytes.size(), addr, isAui);
}

// Opens or closes a zone that we emulate, either as an RF device or as a zone expander
void vistaECPHome::set_zone_fault(int32_t zone, bool fault)
{
  sensorObjType *z = getZone(zone);
  ESP_LOGD(TAG, "Setting fault %d to zone %ld", fault, zone);
  if (z->zone > 0 && z->serial > 0 && z->emulated)
    vista.setRFFault(fault ? z->loopmask : 0, z->serial);
  else
    vista.setExpFault(zone, fault);
}

// Sets the panel clock from the ESPHome time, with an AUI message if we have an AUI address or else by
// typing the #63* program command on the default partition's keypad.
void vistaECPHome::set_panel_time()
{
#if defined(USE_TIME)
  if (_auiAddr)
  {
    if (auiCmd.state == rsidle)
      sendAuiTime();
    else if (auiQueue.size() < AUI_QUEUE_MAX)
    {
      auiCmdType c;
      c.state = rsdate;
      auiQueue.push_back(c);
    }
    return;
  }

  if (vistaCmd == nullptr || vistaCmd->statusFlags.programMode)
    return;
  uint8_t addr = getKeypadAddress(_defaultPartition);
  if (!addr)
    return;
  ESPTime rtc = now();
  if (!rtc.is_valid())
    return;

  int hour = rtc.hour;
  char ampm = hour < 12 ? 2 : 1;  // 1 = PM, 2 = AM
  if (hour > 12)
    hour -= 12;
  else if (hour == 0)
    hour = 12;  // midnight is 12 AM

  char cmd[30];
  int len = snprintf(cmd, sizeof(cmd), "%s#63*|%02d%02d%01d%02d%02d%02d*", _accessCode, hour, rtc.minute, ampm,
                     rtc.year % 100, rtc.month, rtc.day_of_month);
  if (len >= (int) sizeof(cmd))
    return;  // the access code is too long
#if !defined(ARDUINO_MQTT)
  // This contains the access code, so only show it at the highest debug level
  if (_debug > 3)
    ESP_LOGD(TAG, "Send time string: %s", cmd);
#endif
  sendKeys(cmd, addr);
#endif
}

#if defined(ESPHOME_MQTT)
void vistaECPHome::on_json_message_callback(const std::string &topic, JsonObject payload)
{
  alarmPanelPtr->on_json_message(topic, payload);
}

// Handles a command received on the <prefix>/alarm/set topic. Supported messages:
//   {"addr": 17, "keys": "<hex bytes>"}                   send raw bytes to a keypad address
//   {"state": "<letter>", "code": "...", "partition": 1}  see set_alarm_state()
//   {"keys": "<keys>", "partition": 1}                    see alarm_keypress_partition()
//   {"zone": 5, "fault": true}                            see set_zone_fault(). Fault can also be "ON" or
//                                                         "OFF", and the zone number can be in quotes.
void vistaECPHome::on_json_message(const std::string &topic, JsonObject payload)
{
  if (topic.find(setalarmcommandtopic) == std::string::npos)
    return;

  int partition = _defaultPartition;
  if (payload["partition"].is<int>())
    partition = payload["partition"];

  if (payload["addr"].is<int>())
  {
    int addr = payload["addr"];
    std::string hex = payload["keys"];
    writeHexBytes(hex, addr);
  }
  else if (payload["state"].is<std::string>())
  {
    std::string code;
    if (!payload["code"].isNull())
      code = payload["code"].as<std::string>();  // also converts a number, so that a wrong one is refused
    std::string state = payload["state"];
    set_alarm_state(state, code, partition);
  }
  else if (payload["keys"].is<std::string>())
  {
    std::string keys = payload["keys"];
    alarm_keypress_partition(keys, partition);
  }
  else if ((payload["fault"].is<bool>() || payload["fault"].is<std::string>()) &&
           (payload["zone"].is<int>() || payload["zone"].is<std::string>()))
  {
    // A json true converts to the text "true"
    std::string value = payload["fault"];
    bool fault = value == "true" || value == "ON" || value == "on" || value == "1";
    int zone = payload["zone"];
    set_zone_fault(zone, fault);
  }
}
#endif  // ESPHOME_MQTT

// ===================================================================================================
// 4. AUI (graphic keypad) requests
//
// With an AUI address we act as a graphic keypad, which lets us request the open and bypassed zones and
// set the clock. When the panel announces a change in a partition, we request its open zones and then
// its bypassed zones. auiCmd is the request in progress. New ones wait in auiQueue until it is done.
// ===================================================================================================

void vistaECPHome::processAuiQueue()
{
  // Give up on the current request if there is no F2 response in time
  if (auiCmd.state != rsidle && (millis() - auiCmd.time) > AUI_RESPONSE_TIMEOUT)
  {
    ESP_LOGD(TAG, "Setting auicmd state to idle");
    auiCmd.state = rsidle;
    auiCmd.pending = false;
  }

  if (auiQueue.empty() || auiCmd.state != rsidle)
    return;

  auiCmd = auiQueue.front();
  auiQueue.pop_front();
  switch (auiCmd.state)
  {
    case rsdate:
      sendAuiTime();
      break;
    case rsopenzones:
      sendZoneRequest();
      break;
    default:
      break;
  }
}

// Advances the sequence number (8 to 15) and returns the header byte for the next AUI message
uint8_t vistaECPHome::nextAuiHeader()
{
  _auiSeq = _auiSeq == 0xf ? 8 : _auiSeq + 1;
  return 0x60 + _auiSeq;
}

// Requests the open or bypassed zones of a partition, depending on auiCmd.state
void vistaECPHome::sendZoneRequest()
{
  if (!_auiAddr || !(auiCmd.state == rsopenzones || auiCmd.state == rsbypasszones) || auiCmd.pending)
    return;

  char bytes[] = {0x00, 0x68, 0x62, 0x31, 0x45, 0x49, 0xF5, 0x31, 0xFB, 0x45, 0x4A,
                  0xF5, 0x32, 0xFB, 0x45, 0x43, 0xF5, 0x31, 0xFB, 0x43, 0x6C};
  bytes[1] = nextAuiHeader();
  bytes[7] = auiCmd.partition;
  bytes[12] = auiCmd.state == rsopenzones ? 0x32 : 0x35;

  ESP_LOGD(TAG, "Sending zone status request %d, header %02X, _auiAddr %d", auiCmd.state, bytes[1], _auiAddr);
  auiCmd.pending = sendBytes(bytes, sizeof(bytes), _auiAddr, true);
  auiCmd.time = millis();
  if (!auiCmd.pending)
    auiCmd.state = rsidle;  // not sent, so don't wait for a response
}

// Sends the current time. Returns false if it could not be sent.
bool vistaECPHome::sendAuiTime()
{
  // Wait for the first panel message, we can't tell before that if the panel is in program mode
  if (vistaCmd == nullptr)
    return false;
  ESPTime rtc = now();
  if (!rtc.is_valid() || vistaCmd->statusFlags.programMode || !_auiAddr ||
      (auiCmd.state != rsidle && auiCmd.state != rsdate))
    return false;
  ESP_LOGD(TAG, "Setting AUI time...");

  // The time starts at byte 8 as 13 ascii digits: YYMMDDhhmmss and the day of the week (0 = Sunday).
  // The last byte is only there for the terminating 0 and is not sent.
  char bytes[] = {0x00, 0x68, 0x05, 0x02, 0x45, 0x43, 0xF5, 0xEC, 0x32, 0x34, 0x31,
                  0x31, 0x31, 0x35, 0x31, 0x31, 0x34, 0x31, 0x30, 0x35, 0x35, 0};
  bytes[1] = nextAuiHeader();

  int len = snprintf(&bytes[8], 14, "%02d%02d%02d%02d%02d%02d%1d", rtc.year % 100u, rtc.month,
                     rtc.day_of_month % 100u, rtc.hour % 100u, rtc.minute % 100u, rtc.second % 100u,
                     (rtc.day_of_week - 1) % 10u);
  auiCmd.pending = len <= 13 && sendBytes(bytes, sizeof(bytes) - 1, _auiAddr, true);
  auiCmd.time = millis();
  auiCmd.state = auiCmd.pending ? rsdate : rsidle;  // if it was not sent, don't wait for a response
  return auiCmd.pending;
}

// Finds the data in an AUI message. The marker before it depends on the request that it answers,
// or is the one for rsidle if it is an announcement.
// Returns nullptr if there is no marker. This changes the message: zeros in the data become commas.
char *vistaECPHome::parseAUIMessage(char *cmd, reqStates state)
{
  cmd[cmd[1] + 1] = 0;  // terminate the message to use it as a string
  char *data = &cmd[8];  // start of the fe xx bytes
  for (uint8_t x = 0; x < cmd[1] - 7; x++)
  {
    if (!data[x])
      data[x] = ',';
  }

  const char *marker;
  bool skipEC = false;  // the marker can be followed by an EC byte that is not part of the data
  switch (state)
  {
    case rsopenzones:
    case rsbypasszones:
      marker = "\xfe\xfe\xfe\xfe";
      skipEC = true;
      break;
    case rszoneinfo:
      marker = "\xfe\xfe\xfe";
      skipEC = true;
      break;
    case rszonecount:
      marker = "\xfe\xfe";
      break;
    case rsidle:
      marker = "\xf5\xec";
      break;
    case rsdate:
      marker = "\xfe";
      break;
    default:
      marker = "\xfd";  // error
      break;
  }

  char *found = strstr(data, marker);
  if (found == nullptr)
    return nullptr;
  found += strlen(marker);
  if (skipEC && *found == 0xec)
    found++;
  return found;
}

// Handles an F2 message: either an announcement of a partition change or the response to our request
void vistaECPHome::processAuiMessage()
{
  char *cbuf = vistaCmd->cbuf;

  if (auiCmd.state != rsidle)
    ESP_LOGD(TAG, "AUI cmd state: %d, pending: %d", auiCmd.state, auiCmd.pending);

  if (!(cbuf[2] & _auiAddrMask))
    return;  // not for us

  const uint8_t type = cbuf[7] & 0xf0;
  const bool isPartitionUpdate = type == 0x60 && cbuf[8] == 0x63 && cbuf[9] == 0x02;
  const bool isSuccess = type == 0x50 && cbuf[8] == 0xfe && cbuf[10] != 0xfd;
  const bool isFailure = type == 0x50 && (cbuf[8] == 0xfd || cbuf[10] == 0xfd);
  if (!isPartitionUpdate && !isSuccess && !isFailure)
    return;

  // An announcement can also arrive while we wait for a response
  char *data = parseAUIMessage(cbuf, isPartitionUpdate ? rsidle : auiCmd.state);
  if (data == nullptr)
    return;

  if (isPartitionUpdate)
  {
    // Get the zones of this partition, now or when the current request is done.
    // (If data[0] is 2 and there are more than 4 data bytes, data[5] is the exit delay. Not used yet.)
    if (auiCmd.state == rsidle)
    {
      auiCmd.state = rsopenzones;
      auiCmd.partition = cbuf[13];
      auiCmd.pending = false;
      sendZoneRequest();
    }
    else
    {
      // Skip it if this partition is already waiting. If its request is in progress, get the zones again after
      // it, because the list that we get now can be from before this change.
      const uint8_t p = cbuf[13];
      const bool queued = std::any_of(auiQueue.begin(), auiQueue.end(), [p](const auiCmdType &c) {
        return c.state == rsopenzones && c.partition == p;
      });
      if (queued || auiQueue.size() >= AUI_QUEUE_MAX)
        return;
      auiCmdType c;
      c.state = rsopenzones;
      c.partition = p;
      auiQueue.push_back(c);
    }
    return;
  }

  auiCmd.time = millis();
  auiCmd.pending = false;

  if (isSuccess)
  {
    ESP_LOGD(TAG, "success message from %d", auiCmd.state);
    switch (auiCmd.state)
    {
      case rsopenzones:
        // Continue with the bypassed zones
        processZoneList(data);
        auiCmd.state = rsbypasszones;
        sendZoneRequest();
        break;
      case rsbypasszones:
        processZoneList(data);
        auiCmd.state = rsidle;
        break;
      case rsdate:
        auiCmd.state = rsidle;
        break;
      default:
        break;
    }
    return;
  }

  ESP_LOGD(TAG, "failure message from %d", auiCmd.state);
  if (auiCmd.state == rszoneinfo)
  {
    // Skip this record and continue with the next one, if any
    auiCmd.record++;
    if (auiCmd.record > auiCmd.records)
      auiCmd.state = rsidle;
  }
  else
    auiCmd.state = rsidle;
}

// Updates zones from a list of zone numbers and ranges, e.g. "1,4-6,12". The zones in the list are open
// or bypassed (depending on auiCmd.state), the partition's other zones are not.
void vistaECPHome::processZoneList(char *list)
{
  std::string s = list ? list : "";
  s.append(",");
  ESP_LOGD(TAG, "Zones: %s", s.c_str());

  uint8_t p = auiCmd.partition - 0x30;  // ascii digit to number
  unsigned long t = millis();

  size_t pos;
  while ((pos = s.find(',')) != std::string::npos)
  {
    std::string entry = s.substr(0, pos);
    s.erase(0, pos + 1);

    MatchState ms;
    char first[50], last[50];  // the message is at most 50 bytes
    ms.Target((char *) entry.c_str());
    if (ms.Match("(%d+)-(%d+)") == REGEXP_MATCHED)
    {
      ms.GetCapture(first, 0);
      ms.GetCapture(last, 1);
      const int end = std::min(toInt(last, 10), 999L);
      for (int z = toInt(first, 10); z <= end; z++)
        updateZoneState(getZone(z), p, true, t);
    }
    else if (ms.Match("(%d+)") == REGEXP_MATCHED)
    {
      ms.GetCapture(first, 0);
      updateZoneState(getZone(toInt(first, 10)), p, true, t);
    }
  }

  // Clear the zones of this partition that were not in the list
  for (auto &f : extZones)
  {
    if (f.partition == p && f.zone && f.active && f.time != t && (f.open || f.bypass))
      updateZoneState(&f, p, false, millis());
  }

  forceRefreshZones = true;
}

// Sets the open or bypass state of a zone, depending on which list was requested
void vistaECPHome::updateZoneState(sensorObjType *zt, int p, bool state, unsigned long t)
{
  if (!zt->zone)
    return;
  zt->partition = p;
  zt->time = t;
  if (auiCmd.state == rsopenzones)
  {
    zt->open = state;
    zt->auiOpen = state;
    zoneStatusUpdate(zt);
    ESP_LOGD(TAG, "Setting open zone %d to %d,  partition %d", zt->zone, state, p);
  }
  else if (auiCmd.state == rsbypasszones)
  {
    zt->bypass = state;
    ESP_LOGD(TAG, "Setting bypass zone %d to %d, partition %d", zt->zone, state, p);
  }
}

// ===================================================================================================
// 5. Main loop
//
// Data from the panel must be handled quickly, or we miss the window to respond. On the ESP32 a separate
// task does this (cmdQueueTask). The other chips do it from the main loop (servicePanel).
// In both cases the driver queues complete messages, and update() processes them one at a time.
// ===================================================================================================

#if defined(ESP32)

void vistaECPHome::cmdQueueTask(void *args)
{
  vistaECPHome *_this = reinterpret_cast<vistaECPHome *>(args);

  // Start the driver from this task, so that its interrupts run on the task's core
  vista.begin(_this->_rxPin, _this->_txPin, _this->_keypadAddr1, _this->_monitorPin, _this->_invertRx,
              _this->_invertTx, _this->_invertMon, _this->_inputRx, _this->_inputMon);

  unsigned long checkTime = millis();
  unsigned long dataTime = millis();

  for (;;)
  {
    if (vista.handle())
    {
      dataTime = millis();
      vista.connected = true;
      continue;
    }

    vTaskDelay(4 / portTICK_PERIOD_MS);

    if (millis() - checkTime > 60000)
    {
      checkTime = millis();
#if !defined(ARDUINO_MQTT)
      UBaseType_t uxHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
      ESP_LOGD(TAG, "High water stack level: %5d", (uint16_t) uxHighWaterMark);
#endif
    }

    if (millis() - dataTime > 60000)
    {
      dataTime = millis();
      ESP_LOGE(TAG, "Data timeout. Is the panel connected?");
      vista.connected = false;
    }
  }
}

#else

// Lets the driver process incoming data. Returns true if there was any.
bool vistaECPHome::handlePanelData()
{
  if (!vista.handle())
    return false;
  _lastDataTime = millis();
  vista.connected = true;
  return true;
}

void vistaECPHome::servicePanel()
{
  if (!_lastDataTime)
    _lastDataTime = millis();  // first call

  if (!handlePanelData() && millis() - _lastDataTime > 15000)
  {
    _lastDataTime = millis();
    ESP_LOGE(TAG, "Data timeout. Is the panel connected?");
    vista.connected = false;
  }

  // If there is data to be sent, make sure we process it quickly to avoid delays with the F6 cmd,
  // for at most 10ms.
  unsigned long sendWaitTime = millis();
  while (!_firstRun && vista.connected && vista.sendPending() && !vista.cmdAvail())
  {
    handlePanelData();
    if (millis() - sendWaitTime > 10)
      break;
  }
}

#endif  // ESP32

#if defined(ARDUINO_MQTT)
void vistaECPHome::loop()
#else
void vistaECPHome::update()
#endif
{
  arch_feed_wdt();

  // Publish everything again each time the network comes up
  static bool lastConnectState = false;
  bool is_connected = network::is_connected();
  if (is_connected && !lastConnectState)
    _firstRun = true;
  lastConnectState = is_connected;

  processAuiQueue();

#ifdef ESP32
  static unsigned long checkTime = millis();
  if (millis() - checkTime > 60000)
  {
    checkTime = millis();
    UBaseType_t uxHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
    ESP_LOGD(TAG, "Stack high water mark: %5d", (uint16_t) uxHighWaterMark);
  }
#endif

#if defined(ESPHOME_MQTT)
  // Announce the command topic once
  static bool firstRunMqtt = true;
  if (firstRunMqtt && mqtt::global_mqtt_client->is_connected())
  {
    mqtt::global_mqtt_client->publish(
        _topic, "{\"name\":\"command\", \"cmd_t\":\"" + _topicPrefix + setalarmcommandtopic + "\"}", 0, 1);
    firstRunMqtt = false;
  }
#endif

#if !defined(ESP32)
  servicePanel();
#endif

  logLostData();

  if (vista.cmdAvail() && !processPanelMessage())
    return;

#if !defined(ESP32)
  handlePanelData();
#endif
}

// Processes the next message in the driver's queue.
// Returns true for a display (F7) message that was fully processed, which is what completes a refresh.
bool vistaECPHome::processPanelMessage()
{
  vistaCmd = vista.getNextCmd();
  if (vistaCmd == NULL)
    return false;  // should not happen but exit if it does

  static unsigned long refreshTime = millis();
  if (_firstRun || millis() - refreshTime > REFRESH_INTERVAL)
  {
    forceRefreshZones = true;
    forceRefreshGlobal = true;
    refreshTime = millis();
  }

  const char *cbuf = vistaCmd->cbuf;

  logPanelMessage();
  if (vistaCmd->newExtCmd)
    processDeviceMessage();

  if (vistaCmd->newCmd && _auiAddr && cbuf[0] == MSG_AUI)
  {
    processAuiMessage();
    return false;
  }

  const bool isDisplay = vistaCmd->newCmd && cbuf[0] == MSG_DISPLAY;
  if (isDisplay)
    processDisplayMessage();

  // LRR messages of type 58 are the event reports
  if ((vistaCmd->newCmd && cbuf[0] == MSG_LRR && cbuf[3] == 0x58) || _firstRun)
    publishLrrStatus();

  // Only display messages carry the status flags that are used from here on
  if (!isDisplay || cbuf[12] == 0x77)
    return false;

  // Several flags can change the overall state, so publish it when any of these is set
  const statusFlagType &flags = vistaCmd->statusFlags;
  const bool statusChanged = flags.ready || flags.armedAway || flags.armedStay || flags.check;

  // Each partition refreshes on its own next message, as a message is mostly for one partition
  if (forceRefreshGlobal)
  {
    for (int p = 0; p < _maxPartitions; p++)
      partitionStates[p].refreshStatus = partitionStates[p].refreshLights = partitionStates[p].refreshLines = true;
  }

  updateLightStates();
  publishSystemStates(statusChanged);
  publishLightStates(statusChanged);

#if !defined(ESP32)
  handlePanelData();
#endif

  refreshZones();

  _firstRun = false;
  forceRefreshZones = false;
  forceRefreshGlobal = false;
  return true;
}

// ===================================================================================================
// 6. Device messages (expanders, relays, RF)
// ===================================================================================================

void vistaECPHome::processDeviceMessage()
{
  const char *cbuf = vistaCmd->cbuf;
  if (cbuf[0] == MSG_EXPANDER)
    processExpanderMessage();
  else if (cbuf[0] == MSG_RF && cbuf[1] == 4)
    processRfMessage();
  else if (cbuf[0] == MSG_LOOP_DEVICE && cbuf[1] > 0)
    processLoopMessage();
}

// Format: [0xFA] [deviceid] [subcommand] [channel/zone] [on/off] [relaydata]
void vistaECPHome::processExpanderMessage()
{
  const char *cbuf = vistaCmd->cbuf;
  const uint8_t device = cbuf[1];
  const uint8_t subcommand = cbuf[2];
  const int channel = cbuf[3];

  if (subcommand == 0xf1 && channel > 0 && channel <= _maxZones)
  {
    // Status of a single zone (zone expander address range)
    if (_debug > 2)
      ESP_LOGD(TAG, "FA status update to zone %d", channel);
    sensorObjType *zt = getZone(channel);
    if (zt->active)
    {
      zt->time = millis();
      zt->open = cbuf[4];
      zt->external = zt->open;
      zoneStatusUpdate(zt);
    }
  }
  else if (subcommand == 0x00 && channel > 0)
  {
    // Relay on or off, channel 1 to 4
    publishRelayStatus(device, channel, cbuf[4] ? true : false);
    if (_debug > 0)
      PANEL_LOGD("Got relay address %d channel %d = %d", device, channel, cbuf[4]);
  }
  else if (subcommand == 0x0d && channel > 0)
  {
    // Relay pulsing, channel 1 to 4. This is only logged.
    if (_debug > 0)
      PANEL_LOGD("Got relay address %d channel %d = %d. Cmd 0D. Pulsing 1sec on/ 1sec off", device, channel, cbuf[4]);
  }
  else if (subcommand == 0xf7)
  {
    // Status of all 8 zones of an expander module, sent every 30 seconds.
    // The low bit is channel 8 and the high bit is channel 1.
    uint8_t faults = cbuf[4];
    for (int x = 8; x > 0; x--)
    {
      int z = getZoneFromChannel(device, x);
      if (!z)
        continue;
      bool open = faults & 1;
      faults = faults >> 1;
      sensorObjType *zt = getZone(z);
      if (zt->active)
      {
        zt->external = open;  // the next poll will send the close, so don't time it out
        if (zt->open != open)
        {
          zt->open = open;
          zoneStatusUpdate(zt);
        }
      }
      zt->time = millis();
    }
  }
}

// Format: [0xFB] [0x04] [3 byte serial number] [status], e.g. FB 04 09 9A C4 80 is 0629444, loop 1 open
//
// Status bits, from the low bit up:
//   1 - ? (loop flag?)
//   2 - Low battery
//   3 - Supervision required /heartbeat
//   4 - ?
//   5 - Loop 3
//   6 - Loop 2
//   7 - Loop 4
//   8 - Loop 1
void vistaECPHome::processRfMessage()
{
  const char *cbuf = vistaCmd->cbuf;
  const uint8_t status = cbuf[5];
  uint32_t device_serial = (cbuf[2] << 16) + (cbuf[3] << 8) + cbuf[4];
  if (_debug)
    PANEL_LOGI("RFX: %lu,%02x, mask=%02x", device_serial, status, getZoneFromSerial(device_serial)->loopmask);

  // Ignore supervision messages
  if (!(status & 4) && !(status & 1))
  {
    // A transmitter can have more than one zone, each on its own loop
    for (auto &zt : extZones)
    {
      if (!zt.active || !zt.serial || zt.serial != device_serial)
        continue;
      zt.time = millis();
      zt.open = status & zt.loopmask ? true : false;
      zt.external = zt.open;  // if the zone is open we flag it as external so we don't reset it later
      zt.rflowbat = status & 2 ? true : false;
      zoneStatusUpdate(&zt);
    }
  }

  char msg[20];
  sprintf(msg, "%lu,%02x", device_serial, status);
  publishRfMsg(msg);
}

// Format: [0xF0] [xx] [..] [status] [..] [3 byte serial number], e.g. f0 xx C8 87 00 xx xx xx 00 00 A9
// Loop devices are only logged for now, their zones are not updated.
void vistaECPHome::processLoopMessage()
{
  const char *cbuf = vistaCmd->cbuf;
  uint32_t device_serial = (cbuf[5] << 16) + (cbuf[6] << 8) + cbuf[7];
  sensorObjType *zt = getZoneFromSerial(device_serial);
  PANEL_LOGI("LOOP: %lu,%02x, mask=%02x", device_serial, cbuf[3], zt->loopmask);
}

// ===================================================================================================
// 7. Keypad display (F7) messages
//
// A display message is what a keypad shows: two lines of text, the beeps and the status lights. It also
// has flags that tell what the text is about, e.g. a zone that is open, bypassed or in alarm. The panel
// cycles through these zones, one per message. It does not tell when a zone closes, so we clear zones
// that it stopped reporting (see refreshZones). RF, expander and AUI messages do tell, so zones that they
// opened are kept.
// ===================================================================================================

// Publishes the text and the beeps to the partitions that the message is for
void vistaECPHome::processDisplayMessage()
{
  const statusFlagType &flags = vistaCmd->statusFlags;

  getPartitionsFromMask();
  for (uint8_t partition = 1; partition <= _maxPartitions; partition++)
  {
    if (!_partitions[partition - 1])
      continue;
    PANEL_LOGI("Partition: %02X", partition);
    updateDisplayLines(partition);
    publishBeeps(flags.beeps, partition);
    // Answer "Hit * for faults" so that the panel starts to show the zones
    if (flags.systemFlag && strstr(flags.prompt2, HITSTAR))
      alarm_keypress_partition("*", partition);
  }

  PANEL_LOGI("Prompt: %s", flags.prompt1);
  PANEL_LOGI("Prompt: %s", flags.prompt2);
  PANEL_LOGI("Beeps: %d", flags.beeps);
}

// Finds the partitions that the message is for, by checking the message's keypad address bits for the
// address of each partition's keypad. Sets _partitions and _partitionTargets.
void vistaECPHome::getPartitionsFromMask()
{
  _partitionTargets = 0;
  memset(_partitions, 0, _maxPartitions);
  for (uint8_t p = 1; p <= _maxPartitions; p++)
  {
    // keypad[0] has the bits for addresses 0 to 7, keypad[1] for 8 to 15, and so on
    for (int8_t i = 3; i >= 0; i--)
    {
      int8_t shift = _partitionKeypads[p] - (8 * i);
      if (shift >= 0 && (vistaCmd->statusFlags.keypad[i] & (0x01 << shift)))
      {
        _partitionTargets = _partitionTargets + 1;
        if (!partitionStates[p - 1].active)
        {
          forceRefreshGlobal = true;  // new partition so we update its sensors
          partitionStates[p - 1].active = true;
        }
        _partitions[p - 1] = 1;
        break;
      }
    }
  }
}

// Publishes the two display lines, with [] around the character at the cursor position, if there is one.
// Positions 1 to 15 are on the first line and 16 to 31 on the second.
void vistaECPHome::updateDisplayLines(uint8_t partition)
{
  uint8_t pos = vistaCmd->statusFlags.promptPos;
  std::string p1 = vistaCmd->statusFlags.prompt1;
  std::string p2 = vistaCmd->statusFlags.prompt2;

  if (pos > 0 && pos < 32)
  {
    // The text can be shorter than the line if it has a zero byte
    p1.resize(16, ' ');
    p2.resize(16, ' ');
    const bool secondLine = pos > 15;
    std::string &line = secondLine ? p2 : p1;
    const uint8_t col = secondLine ? pos - 16 : pos;

    char cursor[10];
    sprintf(cursor, "[%c]", line[col]);
    std::string rest = col < 15 ? line.substr(col + 1) : "";
    line = line.substr(0, col) + cursor + rest;
  }

  bool &refresh = partitionStates[partition - 1].refreshLines;
  publishLine1(p1.c_str(), partition, refresh);
  publishLine2(p2.c_str(), partition, refresh);
  refresh = false;
}

// Gets the zone number from the first display line, e.g. "FAULT 105 ...", and stores it in the message.
// Returns 0 if there is none.
int vistaECPHome::getZoneFromPrompt(char *p1)
{
  if (vistaCmd->cbuf[0] != MSG_DISPLAY)
    return 0;

  MatchState ms;
  ms.Target(p1);
  if (ms.Match("[%a]+%s+([%d]+)%s*(.*)") != REGEXP_MATCHED)
    return 0;

  char buf[20];  // a display line is 16 characters
  ms.GetCapture(buf, 0);
  int z = toInt(buf, 10);
  vistaCmd->statusFlags.zone = z;
  ESP_LOGD(TAG, "zone match=%d", z);
  return z;
}

// The zone that the display message is about
vistaECPHome::sensorObjType *vistaECPHome::getDisplayedZone()
{
  // The zone byte is two decimal digits. For higher zone numbers, get the number from the text.
  if (vistaCmd->cbuf[5] > 0x90)
    getZoneFromPrompt(vistaCmd->statusFlags.prompt1);
  return getZone(vistaCmd->statusFlags.zone);
}

// Updates the zone that the display message is about
void vistaECPHome::processZoneFlags()
{
  const statusFlagType &flags = vistaCmd->statusFlags;
  const bool isZoneMessage = !flags.systemFlag && !flags.check;
  const bool isArmed = flags.instant || flags.armedAway || flags.armedStay || flags.night;

  auto isValidZone = [](sensorObjType *zt) { return zt->active && zt->zone; };
  // The panel reported this zone, so restart its timeout and make sure that it has a partition
  auto markReported = [&](sensorObjType *zt) {
    if (!zt->partition && isValidZone(zt))
      assignPartitionToZone(zt);
    zt->time = millis();
  };

  // Zone in fire alarm
  if (isZoneMessage && flags.fireZone)
  {
    sensorObjType *zt = getDisplayedZone();
    fireStatus->zone = flags.zone;
    fireStatus->time = millis();
    fireStatus->state = true;
    zt->fire = true;
  }

  // Zone in alarm
  if (isZoneMessage && flags.alarm)
  {
    sensorObjType *zt = getDisplayedZone();
    if (!zt->alarm && isValidZone(zt))
    {
      zt->alarm = true;
      zoneStatusUpdate(zt);
    }
    markReported(zt);
    setTargetsAlarm();
    // The zone can be of another partition than the keypad that shows it
    setPartitionAlarm(zt->partition);
  }

  // Zone in trouble (check)
  if (flags.check)
  {
    sensorObjType *zt = getDisplayedZone();
    if (!zt->check && isValidZone(zt))
    {
      zt->check = true;
      zt->open = false;
      zt->alarm = false;
      currentLightState.trouble = true;
      zoneStatusUpdate(zt);
    }
    markReported(zt);
  }

  // Zone open, or with a low battery
  if (isZoneMessage && !flags.bypass && !flags.alarm && !isArmed)
  {
    sensorObjType *zt = getDisplayedZone();
    if (flags.lowBattery)
    {
      if (!zt->lowbat && isValidZone(zt))
      {
        zt->lowbat = true;
        zoneStatusUpdate(zt);
      }
    }
    else if (!zt->open && isValidZone(zt))
    {
      zt->open = true;
      zt->check = false;
      zt->bypass = false;
      zoneStatusUpdate(zt);
    }
    zt->external = false;
    markReported(zt);
  }

  // Zone bypassed
  if (isZoneMessage && flags.bypass && !flags.alarm && !isArmed)
  {
    sensorObjType *zt = getDisplayedZone();
    if (!zt->bypass && isValidZone(zt))
    {
      zt->bypass = true;
      zoneStatusUpdate(zt);
    }
    markReported(zt);
  }
}

// Sets _currentSystemState and currentLightState from the flags of the display message, and updates the
// zone that the message is about
void vistaECPHome::updateLightStates()
{
  const statusFlagType &flags = vistaCmd->statusFlags;

  // Start with everything off. The battery light is kept, it goes off after a timeout.
  const bool lowBattery = currentLightState.bat;
  currentLightState = {};
  currentLightState.bat = lowBattery;
  _currentSystemState = sunavailable;

  if (flags.ready)
  {
    _currentSystemState = sdisarmed;
    currentLightState.ready = true;
  }

  if (flags.armedAway || flags.armedStay)
  {
    currentLightState.armed = true;
    if (flags.night)
    {
      _currentSystemState = sarmednight;
      currentLightState.night = true;
      currentLightState.stay = true;
    }
    else if (flags.armedAway)
    {
      _currentSystemState = sarmedaway;
      currentLightState.away = true;
    }
    else
    {
      _currentSystemState = sarmedstay;
      currentLightState.stay = true;
    }
  }

  processZoneFlags();

  currentLightState.ac = flags.acPower;
  currentLightState.chime = flags.chime;
  currentLightState.bypass = flags.bypass;
  currentLightState.check = flags.check;
  currentLightState.instant = flags.instant;

  // lowBattery is about the panel's battery if this is a system message, otherwise it is about a zone
  if (flags.lowBattery && (flags.systemFlag || flags.check))
  {
    currentLightState.bat = true;
    _lowBatteryTime = millis();
  }

  if (flags.fire)
  {
    currentLightState.fire = true;
    _currentSystemState = striggered;
  }

  if (flags.inAlarm)
  {
    _currentSystemState = striggered;
    setTargetsAlarm();
  }

  expireAlarmStatuses();

  if (!currentLightState.ac || currentLightState.bat || flags.check)
    currentLightState.trouble = true;
  currentLightState.alarm = isTargetInAlarm();
}

// Partition 0, or one above maxpartitions, is ignored
void vistaECPHome::setPartitionAlarm(uint8_t partition)
{
  if (!partition || partition > _maxPartitions)
    return;
  partitionStates[partition - 1].alarm = true;
  partitionStates[partition - 1].alarmTime = millis();
}

// Sets the alarm of the partitions that the current display message is for
void vistaECPHome::setTargetsAlarm()
{
  for (uint8_t p = 1; p <= _maxPartitions; p++)
  {
    if (_partitions[p - 1])
      setPartitionAlarm(p);
  }
}

bool vistaECPHome::isTargetInAlarm()
{
  for (uint8_t p = 1; p <= _maxPartitions; p++)
  {
    if (_partitions[p - 1] && partitionStates[p - 1].alarm)
      return true;
  }
  return false;
}

// Clears a status that the panel has not reported for TTL ms.
// Returns true if that was done and the status has a valid zone, which then must be cleared too.
bool vistaECPHome::isExpired(alarmStatusType *status, unsigned long now)
{
  if ((now - status->time) <= TTL)
    return false;
  status->state = false;
  return status->zone > 0 && status->zone <= _maxZones;
}

void vistaECPHome::expireAlarmStatuses()
{
  unsigned long now = millis();
  if (isExpired(fireStatus, now))
    getZone(fireStatus->zone)->fire = false;
  // refreshZones() then also clears the alarm of the partition's zones
  for (int p = 0; p < _maxPartitions; p++)
  {
    if (now - partitionStates[p].alarmTime > TTL)
      partitionStates[p].alarm = false;
  }
  if (isExpired(panicStatus, now))
    getZone(panicStatus->zone)->panic = false;
  if ((now - _lowBatteryTime) > TTL)
    currentLightState.bat = false;
}

static const char *systemStateText(sysState state)
{
  switch (state)
  {
    case striggered:
      return STATUS_TRIGGERED;
    case sarmedaway:
      return STATUS_ARMED;
    case sarmednight:
      return STATUS_NIGHT;
    case sarmedstay:
      return STATUS_STAY;
    case sdisarmed:
      return STATUS_OFF;
    case sunavailable:
    default:
      return STATUS_NOT_READY;
  }
}

// Publishes the battery and ac lights, and the overall state of the partition that the message is for.
// Messages for more than one partition do not have a valid partition state, so these are skipped.
void vistaECPHome::publishSystemStates(bool statusChanged)
{
  // These are for the whole system, so don't compare them with the lights of a partition
  if (currentLightState.bat != _publishedBat || forceRefreshGlobal)
    publishStatus(SBAT, currentLightState.bat);
  if (currentLightState.ac != _publishedAc || forceRefreshGlobal)
    publishStatus(SAC, currentLightState.ac);
  _publishedBat = currentLightState.bat;
  _publishedAc = currentLightState.ac;

  if (_partitionTargets != 1 || !(vistaCmd->statusFlags.systemFlag || statusChanged))
    return;

  for (uint8_t partition = 1; partition <= _maxPartitions; partition++)
  {
    if (!_partitions[partition - 1])
      continue;
    partitionStateType &state = partitionStates[partition - 1];
    if (_currentSystemState != state.previousSystemState || state.refreshStatus || statusChanged)
      publishSystemStatus(systemStateText(_currentSystemState), partition, state.refreshStatus);
    state.previousSystemState = _currentSystemState;
    state.refreshStatus = false;
  }
}

// Publishes the status lights of the partition that the message is for.
// Lights are mostly published on change only, to keep the api traffic down.
void vistaECPHome::publishLightStates(bool statusChanged)
{
  if (_partitionTargets != 1)
    return;

  for (uint8_t partition = 1; partition <= _maxPartitions; partition++)
  {
    if (!_partitions[partition - 1])
      continue;

    partitionStateType &state = partitionStates[partition - 1];
    const lightStates &current = currentLightState;
    const lightStates &previous = previousLightState;
    previousLightState = state.previousLightState;

    const bool refresh = state.refreshLights;
    auto publishLight = [&](const char *sensor, bool now, bool before, bool force) {
      if (now != before || force)
        publishStatus(sensor, now, partition);
    };

    publishLight(SFIRE, current.fire, previous.fire, refresh || statusChanged);
    publishLight(SALARM, current.alarm, previous.alarm, refresh || statusChanged);
    publishLight(STROUBLE, current.trouble, previous.trouble, refresh || statusChanged);
    publishLight(SCHIME, current.chime, previous.chime, refresh || statusChanged);

    // Other messages, such as open zones, do not have the armed status
    const bool hasArmedStatus = vistaCmd->statusFlags.systemFlag || statusChanged;
    if (hasArmedStatus)
    {
      publishLight(SARMEDAWAY, current.away, previous.away, refresh);
      publishLight(SARMEDSTAY, current.stay, previous.stay, refresh);
      publishLight(SARMEDNIGHT, current.night, previous.night, refresh);
      publishLight(SINSTANT, current.instant, previous.instant, refresh);
      publishLight(SARMED, current.armed, previous.armed, refresh);
    }

    publishLight(SBYPASS, current.bypass, previous.bypass, refresh || statusChanged);
    publishLight(SREADY, current.ready, previous.ready, refresh || statusChanged);

    // Keep the armed lights that we did not publish above, or we would miss the change when the next
    // system message shows it
    lightStates published = currentLightState;
    if (!hasArmedStatus)
    {
      published.away = previous.away;
      published.stay = previous.stay;
      published.night = previous.night;
      published.instant = previous.instant;
      published.armed = previous.armed;
    }
    state.previousLightState = published;
    if (hasArmedStatus)
      state.refreshLights = false;
  }
}

// ===================================================================================================
// 8. Zone refresh and extended zone status
// ===================================================================================================

// Clears zone states that no longer apply, and publishes the extended status: a list of all zones that
// are not normal, e.g. "OP:5,BY:7".
//   OP = open, AL = alarm, BY = bypassed, CK = check (trouble), LB = low battery
void vistaECPHome::refreshZones()
{
  // Used for zones in a partition above maxpartitions, which we have no lights for
  static const lightStates noLights = {};

  std::string zoneStatusMsg = "";
  auto addStatus = [&zoneStatusMsg](const char *code, uint16_t zone) {
    if (zoneStatusMsg != "")
      zoneStatusMsg.append(",");
    zoneStatusMsg.append(code).append(":").append(std::to_string(zone));
  };

  for (auto &x : extZones)
  {
    if (!x.active || !x.partition || !x.zone)
      continue;

    const lightStates &lights =
        x.partition <= _maxPartitions ? partitionStates[x.partition - 1].previousLightState : noLights;
    auto timedOut = [&]() { return (millis() - x.time) > TTL; };

    bool changed = forceRefreshZones || forceRefreshGlobal;

    // A partition is only ready when all its zones are closed. External zones send their own close.
    if (!x.bypass && x.open && lights.ready && !x.external)
    {
      x.open = false;
      x.check = false;
      x.alarm = false;
      changed = true;
    }

    // No zone can be bypassed if the partition's light is off, or in alarm if the partition is not
    if (x.bypass && !lights.bypass)
    {
      x.bypass = false;
      changed = true;
    }
    if (x.alarm && !(x.partition <= _maxPartitions && partitionStates[x.partition - 1].alarm))
    {
      x.alarm = false;
      changed = true;
    }

    // Clear what the panel stopped reporting
    if (!x.bypass && x.lowbat && timedOut())
    {
      x.lowbat = false;
      changed = true;
    }
    if (!x.bypass && x.open && timedOut() && !x.external && !x.auiOpen)
    {
      x.open = false;
      changed = true;
    }
    if (!x.bypass && x.check && timedOut())
    {
      x.check = false;
      changed = true;
    }

    if (changed)
      zoneStatusUpdate(&x);

    if (x.open)
      addStatus("OP", x.zone);
    if (x.alarm)
      addStatus("AL", x.zone);
    if (x.bypass)
      addStatus("BY", x.zone);
    if (x.check)
      addStatus("CK", x.zone);
    if (x.lowbat || x.rflowbat)
      addStatus("LB", x.zone);
  }

  if (zoneStatusMsg != _previousZoneStatusMsg || forceRefreshZones || forceRefreshGlobal)
    publishZoneExtendedStatus(zoneStatusMsg);
  _previousZoneStatusMsg = zoneStatusMsg;
}

// ===================================================================================================
// 9. Long range radio (LRR) messages
// ===================================================================================================

// Publishes the last event report, e.g. "CID_1131: Perimeter on zone Front door , Partition 1"
void vistaECPHome::publishLrrStatus()
{
  const auto &lrr = vistaCmd->statusFlags.lrr;
  if (!lrr.code)
    return;

  // What the qualifier means depends on the type of event
  std::string qual;
  if (lrr.code < 400 || (lrr.code >= 500 && lrr.code != 570))
    qual = (lrr.qual == 3) ? " is Cleared" : " ";
  else if (lrr.code == 570)
    qual = (lrr.qual == 1) ? " is Active" : " is Cleared";
  else
    qual = (lrr.qual == 1) ? " is Restored" : " ";

  // The first letter of the description tells if the event's data is a Zone or a User
  std::string description = FC(statusText(lrr.code));
  const bool isZone = description[0] == 'Z';
  std::string source = isZone ? getZoneName(lrr.data) : std::to_string(lrr.data);

  char msg[100];
  snprintf(msg, 100, "CID_%d%03d: %s %s %s%s, Partition %d", lrr.qual, lrr.code, &description[1],
           isZone ? "on zone" : "by user", source.c_str(), qual.c_str(), lrr.partition);
  publishLrrMsg(msg);
}

// ===================================================================================================
// 10. Logging and conversion helpers
// ===================================================================================================

// Logs a message, depending on the debug level.
// CMD = panel message, EXT = device message, RAW = device message as received, ACK = acknowledgment,
// CHK = message that the driver did not accept.
void vistaECPHome::logPanelMessage()
{
  if (_debug == 0)
    return;

  char *cbuf = vistaCmd->cbuf;
  if (vistaCmd->newExtCmd)
  {
    // F6 messages contain the keys that were pressed, so only show those at the highest level
    if (_debug < 4 && cbuf[0] == MSG_KEYS)
      printF6Packet("EXT", cbuf);
    else
    {
      printPacket("EXT", cbuf, vistaCmd->size);
      if (_debug > 2)
        printPacket("RAW", vistaCmd->extbuf, vistaCmd->rawsize);
    }
  }
  else if (vistaCmd->newCmd)
    printPacket("CMD", cbuf, vistaCmd->size);
  else if (cbuf[0] == 0x78 && vistaCmd->size == 2)
    printPacket("ACK", &cbuf[1], 1);
  else
    printPacket("CHK", cbuf, vistaCmd->size);
}

static void appendHex(std::string &out, char byte)
{
  char hex[4];
  sprintf(hex, "%02X ", byte);
  out.append(hex);
}

void vistaECPHome::printPacket(const char *label, char cbuf[], int len)
{
  std::string s;
  for (int c = 0; c < len; c++)
    appendHex(s, cbuf[c]);
  logPacket(label, s, strcmp(label, "CHK") == 0 || (len > 12 && cbuf[12] == 0x77));
}

// Same as printPacket, but hides the keys. Shows only the 4 header bytes and the checksum.
void vistaECPHome::printF6Packet(const char *label, char cbuf[])
{
  uint8_t len = cbuf[3];
  std::string s;
  for (int c = 0; c < 4; c++)
    appendHex(s, cbuf[c]);
  for (int c = 4; c < len + 3; c++)
    s.append("XX ");
  appendHex(s, cbuf[len + 3]);
  logPacket(label, s, strcmp(label, "CHK") == 0 || (len > 12 && cbuf[12] == 0x77));
}

void vistaECPHome::logPacket(const char *label, const std::string &hex, bool isError)
{
#if defined(ARDUINO_MQTT)
  Serial.printf("%s: %s\n", label, hex.c_str());
#else
  char timestamp[25];
  ESPTime rtc = now();
  sprintf(timestamp, "[%02d-%02d-%02d %02d:%02d]", rtc.year, rtc.month, rtc.day_of_month, rtc.hour, rtc.minute);
  if (isError)
    ESP_LOGE(label, "%s %s", timestamp, hex.c_str());
  else
    ESP_LOGI(label, "%s %s", timestamp, hex.c_str());
#endif
}

// Logs what the driver had to drop since the last time. The driver only counts it, because it runs in
// another task and in interrupts.
void vistaECPHome::logLostData()
{
  const uint32_t keys = vista.unansweredKeys() - _loggedKeys;
  const uint32_t messages = vista.droppedMessages() - _loggedMessages;
  const uint32_t faults = vista.droppedFaults() - _loggedFaults;
  const uint32_t parityErrors = SoftwareSerial::parityErrors - _loggedParityErrors;
  if ((!keys && !messages && !faults && !parityErrors) || millis() - _lostDataLogTime < LOST_DATA_LOG_INTERVAL)
    return;

  if (keys)
    PANEL_LOGW("Dropped %u keys because the panel did not answer", (unsigned) keys);
  if (messages)
    PANEL_LOGW("Dropped %u panel messages because the message queue was full", (unsigned) messages);
  if (faults)
    PANEL_LOGW("Dropped %u emulated zone changes because the queue was full or the panel did not ask for them",
               (unsigned) faults);
  if (parityErrors)
    PANEL_LOGW("Received %u bytes with a parity error", (unsigned) parityErrors);

  _loggedKeys += keys;
  _loggedMessages += messages;
  _loggedFaults += faults;
  _loggedParityErrors += parityErrors;
  _lostDataLogTime = millis();
}

// True if the whole string is a number
bool vistaECPHome::isInt(std::string s, int base)
{
  if (s.empty() || std::isspace(s[0]))
    return false;
  char *p;
  strtol(s.c_str(), &p, base);
  return (*p == 0);
}

// Returns 0 if the string does not start with a number
long int vistaECPHome::toInt(std::string s, int base)
{
  if (s.empty() || std::isspace(s[0]))
    return 0;
  return strtol(s.c_str(), nullptr, base);
}

// ===================================================================================================
// 11. Contact ID event descriptions
// ===================================================================================================

// Description of a Contact ID event code. The first letter tells what the event's data is:
// Z = zone number, U = user number. It is not part of the text.
const __FlashStringHelper *vistaECPHome::statusText(int statusCode)
{
  switch (statusCode)
  {
    // 100: Alarms
    case 100:
      return F("ZMedical");
    case 101:
      return F("ZPersonal Emergency");
    case 102:
      return F("ZFail to report in");
    case 110:
      return F("ZFire");
    case 111:
      return F("ZSmoke");
    case 112:
      return F("ZCombustion");
    case 113:
      return F("ZWater Flow");
    case 114:
      return F("ZHeat");
    case 115:
      return F("ZPull Station");
    case 116:
      return F("ZDuct");
    case 117:
      return F("ZFlame");
    case 118:
      return F("ZNear Alarm");
    case 120:
      return F("ZPanic");
    case 121:
      return F("UDuress");
    case 122:
      return F("ZSilent");
    case 123:
      return F("ZAudible");
    case 124:
      return F("ZDuress – Access granted");
    case 125:
      return F("ZDuress – Egress granted");
    case 126:
      return F("UHoldup suspicion print");
    case 127:
      return F("URemote Silent Panic");
    case 129:
      return F("ZPanic Verifier");
    case 130:
      return F("ZBurglary");
    case 131:
      return F("ZPerimeter");
    case 132:
      return F("ZInterior");
    case 133:
      return F("Z24 Hour (Safe)");
    case 134:
      return F("ZEntry/Exit");
    case 135:
      return F("ZDay/Night");
    case 136:
      return F("ZOutdoor");
    case 137:
      return F("ZTamper");
    case 138:
      return F("ZNear alarm");
    case 139:
      return F("ZIntrusion Verifier");
    case 140:
      return F("ZGeneral Alarm");
    case 141:
      return F("ZPolling loop open");
    case 142:
      return F("ZPolling loop short");
    case 143:
      return F("ZExpansion module failure");
    case 144:
      return F("ZSensor tamper");
    case 145:
      return F("ZExpansion module tamper");
    case 146:
      return F("ZSilent Burglary");
    case 147:
      return F("ZSensor Supervision Failure");
    case 150:
      return F("Z24 Hour NonBurglary");
    case 151:
      return F("ZGas detected");
    case 152:
      return F("ZRefrigeration");
    case 153:
      return F("ZLoss of heat");
    case 154:
      return F("ZWater Leakage");
    case 155:
      return F("ZFoil Break");
    case 156:
      return F("ZDay Trouble");
    case 157:
      return F("ZLow bottled gas level");
    case 158:
      return F("ZHigh temp");
    case 159:
      return F("ZLow temp");
    case 160:
      return F("ZAwareness Zone Response");
    case 161:
      return F("ZLoss of air flow");
    case 162:
      return F("ZCarbon Monoxide detected");
    case 163:
      return F("ZTank level");
    case 168:
      return F("ZHigh Humidity");
    case 169:
      return F("ZLow Humidity");

    // 200: Supervisory
    case 200:
      return F("ZFire Supervisory");
    case 201:
      return F("ZLow water pressure");
    case 202:
      return F("ZLow CO2");
    case 203:
      return F("ZGate valve sensor");
    case 204:
      return F("ZLow water level");
    case 205:
      return F("ZPump activated");
    case 206:
      return F("ZPump failure");

    // 300: Troubles
    case 300:
      return F("ZSystem Trouble");
    case 301:
      return F("ZAC Loss");
    case 302:
      return F("ZLow system battery");
    case 303:
      return F("ZRAM Checksum bad");
    case 304:
      return F("ZROM checksum bad");
    case 305:
      return F("ZSystem reset");
    case 306:
      return F("ZPanel programming changed");
    case 307:
      return F("ZSelftest failure");
    case 308:
      return F("ZSystem shutdown");
    case 309:
      return F("ZBattery test failure");
    case 310:
      return F("ZGround fault");
    case 311:
      return F("ZBattery Missing/Dead");
    case 312:
      return F("ZPower Supply Overcurrent");
    case 313:
      return F("UEngineer Reset");
    case 314:
      return F("ZPrimary Power Supply Failure");
    case 315:
      return F("ZSystem Trouble");
    case 316:
      return F("ZSystem Tamper");
    case 317:
      return F("ZControl Panel System Tamper");
    case 320:
      return F("ZSounder/Relay");
    case 321:
      return F("ZBell 1");
    case 322:
      return F("ZBell 2");
    case 323:
      return F("ZAlarm relay");
    case 324:
      return F("ZTrouble relay");
    case 325:
      return F("ZReversing relay");
    case 326:
      return F("ZNotification Appliance Ckt. # 3");
    case 327:
      return F("ZNotification Appliance Ckt. #4");
    case 330:
      return F("ZSystem Peripheral trouble");
    case 331:
      return F("ZPolling loop open");
    case 332:
      return F("ZPolling loop short");
    case 333:
      return F("ZExpansion module failure");
    case 334:
      return F("ZRepeater failure");
    case 335:
      return F("ZLocal printer out of paper");
    case 336:
      return F("ZLocal printer failure");
    case 337:
      return F("ZExp. Module DC Loss");
    case 338:
      return F("ZExp. Module Low Batt.");
    case 339:
      return F("ZExp. Module Reset");
    case 341:
      return F("ZExp. Module Tamper");
    case 342:
      return F("ZExp. Module AC Loss");
    case 343:
      return F("ZExp. Module selftest fail");
    case 344:
      return F("ZRF Receiver Jam Detect");
    case 345:
      return F("ZAES Encryption disabled/ enabled");
    case 350:
      return F("ZCommunication  trouble");
    case 351:
      return F("ZTelco 1 fault");
    case 352:
      return F("ZTelco 2 fault");
    case 353:
      return F("ZLong Range Radio xmitter fault");
    case 354:
      return F("ZFailure to communicate event");
    case 355:
      return F("ZLoss of Radio supervision");
    case 356:
      return F("ZLoss of central polling");
    case 357:
      return F("ZLong Range Radio VSWR problem");
    case 358:
      return F("ZPeriodic Comm Test Fail /Restore");
    case 359:
      return F("Z");
    case 360:
      return F("ZNew Registration");
    case 361:
      return F("ZAuthorized  Substitution Registration");
    case 362:
      return F("ZUnauthorized  Substitution Registration");
    case 365:
      return F("ZModule Firmware Update Start/Finish");
    case 366:
      return F("ZModule Firmware Update Failed");
    case 370:
      return F("ZProtection loop");
    case 371:
      return F("ZProtection loop open");
    case 372:
      return F("ZProtection loop short");
    case 373:
      return F("ZFire trouble");
    case 374:
      return F("ZExit error alarm (zone)");
    case 375:
      return F("ZPanic zone trouble");
    case 376:
      return F("ZHoldup zone trouble");
    case 377:
      return F("ZSwinger Trouble");
    case 378:
      return F("ZCrosszone Trouble");
    case 380:
      return F("ZSensor trouble");
    case 381:
      return F("ZLoss of supervision  RF");
    case 382:
      return F("ZLoss of supervision  RPM");
    case 383:
      return F("ZSensor tamper");
    case 384:
      return F("ZRF low battery");
    case 385:
      return F("ZSmoke detector Hi sensitivity");
    case 386:
      return F("ZSmoke detector Low sensitivity");
    case 387:
      return F("ZIntrusion detector Hi sensitivity");
    case 388:
      return F("ZIntrusion detector Low sensitivity");
    case 389:
      return F("ZSensor selftest failure");
    case 391:
      return F("ZSensor Watch trouble");
    case 392:
      return F("ZDrift Compensation Error");
    case 393:
      return F("ZMaintenance Alert");
    case 394:
      return F("ZCO Detector needs replacement");

    // 400: Open/close, remote access and access control
    case 400:
      return F("UOpen/Close");
    case 401:
      return F("UArmed AWAY");
    case 402:
      return F("UGroup O/C");
    case 403:
      return F("UAutomatic O/C");
    case 404:
      return F("ULate to O/C (Note: use 453 or 454 instead )");
    case 405:
      return F("UDeferred O/C (Obsolete do not use )");
    case 406:
      return F("UCancel");
    case 407:
      return F("URemote arm/disarm");
    case 408:
      return F("UQuick arm");
    case 409:
      return F("UKeyswitch O/C");
    case 411:
      return F("UCallback request made");
    case 412:
      return F("USuccessful  download/access");
    case 413:
      return F("UUnsuccessful access");
    case 414:
      return F("USystem shutdown command received");
    case 415:
      return F("UDialer shutdown command received");
    case 416:
      return F("ZSuccessful Upload");
    case 418:
      return F("URemote Cancel");
    case 419:
      return F("URemote Verify");
    case 421:
      return F("UAccess denied");
    case 422:
      return F("UAccess report by user");
    case 423:
      return F("ZForced Access");
    case 424:
      return F("UEgress Denied");
    case 425:
      return F("UEgress Granted");
    case 426:
      return F("ZAccess Door propped open");
    case 427:
      return F("ZAccess point Door Status Monitor trouble");
    case 428:
      return F("ZAccess point Request To Exit trouble");
    case 429:
      return F("UAccess program mode entry");
    case 430:
      return F("UAccess program mode exit");
    case 431:
      return F("UAccess threat level change");
    case 432:
      return F("ZAccess relay/trigger fail");
    case 433:
      return F("ZAccess RTE shunt");
    case 434:
      return F("ZAccess DSM shunt");
    case 435:
      return F("USecond Person Access");
    case 436:
      return F("UIrregular Access");
    case 441:
      return F("UArmed STAY");
    case 442:
      return F("UKeyswitch Armed STAY");
    case 443:
      return F("UArmed with System Trouble Override");
    case 450:
      return F("UException O/C");
    case 451:
      return F("UEarly O/C");
    case 452:
      return F("ULate O/C");
    case 453:
      return F("UFailed to Open");
    case 454:
      return F("UFailed to Close");
    case 455:
      return F("UAutoarm Failed");
    case 456:
      return F("UPartial Arm");
    case 457:
      return F("UExit Error (user)");
    case 458:
      return F("UUser on Premises");
    case 459:
      return F("URecent Close");
    case 461:
      return F("ZWrong Code Entry");
    case 462:
      return F("ULegal Code Entry");
    case 463:
      return F("URearm after Alarm");
    case 464:
      return F("UAutoarm Time Extended");
    case 465:
      return F("ZPanic Alarm Reset");
    case 466:
      return F("UService On/Off Premises");

    // 500: Bypasses and disables
    case 501:
      return F("ZAccess reader disable");
    case 520:
      return F("ZSounder/Relay  Disable");
    case 521:
      return F("ZBell 1 disable");
    case 522:
      return F("ZBell 2 disable");
    case 523:
      return F("ZAlarm relay disable");
    case 524:
      return F("ZTrouble relay disable");
    case 525:
      return F("ZReversing relay disable");
    case 526:
      return F("ZNotification Appliance Ckt. # 3 disable");
    case 527:
      return F("ZNotification Appliance Ckt. # 4 disable");
    case 531:
      return F("ZModule Added");
    case 532:
      return F("ZModule Removed");
    case 551:
      return F("ZDialer disabled");
    case 552:
      return F("ZRadio transmitter disabled");
    case 553:
      return F("ZRemote  Upload/Download disabled");
    case 570:
      return F("ZZone/Sensor bypass");
    case 571:
      return F("ZFire bypass");
    case 572:
      return F("Z24 Hour zone bypass");
    case 573:
      return F("ZBurg. Bypass");
    case 574:
      return F("UGroup bypass");
    case 575:
      return F("ZSwinger bypass");
    case 576:
      return F("ZAccess zone shunt");
    case 577:
      return F("ZAccess point bypass");
    case 578:
      return F("ZVault Bypass");
    case 579:
      return F("ZVent Zone Bypass");

    // 600: Tests and miscellaneous
    case 601:
      return F("ZManual trigger test report");
    case 602:
      return F("ZPeriodic test report");
    case 603:
      return F("ZPeriodic RF transmission");
    case 604:
      return F("UFire test");
    case 605:
      return F("ZStatus report to follow");
    case 606:
      return F("ZListenin to follow");
    case 607:
      return F("UWalk test mode");
    case 608:
      return F("ZPeriodic test  System Trouble Present");
    case 609:
      return F("ZVideo Xmitter active");
    case 611:
      return F("ZPoint tested OK");
    case 612:
      return F("ZPoint not tested");
    case 613:
      return F("ZIntrusion Zone Walk Tested");
    case 614:
      return F("ZFire Zone Walk Tested");
    case 615:
      return F("ZPanic Zone Walk Tested");
    case 616:
      return F("ZService Request");
    case 621:
      return F("ZEvent Log reset");
    case 622:
      return F("ZEvent Log 50% full");
    case 623:
      return F("ZEvent Log 90% full");
    case 624:
      return F("ZEvent Log overflow");
    case 625:
      return F("UTime/Date reset");
    case 626:
      return F("ZTime/Date inaccurate");
    case 627:
      return F("ZProgram mode entry");
    case 628:
      return F("ZProgram mode exit");
    case 629:
      return F("Z32 Hour Event log marker");
    case 630:
      return F("ZSchedule change");
    case 631:
      return F("ZException schedule change");
    case 632:
      return F("ZAccess schedule change");
    case 641:
      return F("ZSenior Watch Trouble");
    case 642:
      return F("ULatchkey Supervision");
    case 643:
      return F("ZRestricted Door Opened");
    case 645:
      return F("ZHelp Arrived");
    case 646:
      return F("ZAddition Help Needed");
    case 647:
      return F("ZAddition Help Cancel");
    case 651:
      return F("ZReserved for Ademco Use");
    case 652:
      return F("UReserved for Ademco Use");
    case 653:
      return F("UReserved for Ademco Use");
    case 654:
      return F("ZSystem Inactivity");
    case 655:
      return F("UUser Code X modified by Installer");

    // 700: Other
    case 703:
      return F("ZAuxiliary #3");
    case 704:
      return F("ZInstaller Test");
    case 750 ... 789:
      return F("ZUser Assigned");
    case 796:
      return F("ZUnable to output signal (Derived Channel)");
    case 798:
      return F("ZSTU Controller down (Derived Channel)");

    // 900: Downloads, tests and system events
    case 900:
      return F("ZDownload Abort");
    case 901:
      return F("ZDownload Start/End");
    case 902:
      return F("ZDownload Interrupted");
    case 903:
      return F("ZDevice Flash Update Started/ Completed");
    case 904:
      return F("ZDevice Flash Update Failed");
    case 910:
      return F("ZAutoclose with Bypass");
    case 911:
      return F("ZBypass Closing");
    case 912:
      return F("ZFire Alarm Silence");
    case 913:
      return F("USupervisory Point test Start/End");
    case 914:
      return F("UHoldup test Start/End");
    case 915:
      return F("UBurg. Test Print Start/End");
    case 916:
      return F("USupervisory Test Print Start/End");
    case 917:
      return F("ZBurg. Diagnostics Start/End");
    case 918:
      return F("ZFire Diagnostics Start/End");
    case 919:
      return F("ZUntyped diagnostics");
    case 920:
      return F("UTrouble Closing (closed with burg. during exit)");
    case 921:
      return F("UAccess Denied Code Unknown");
    case 922:
      return F("ZSupervisory Point Alarm");
    case 923:
      return F("ZSupervisory Point Bypass");
    case 924:
      return F("ZSupervisory Point Trouble");
    case 925:
      return F("ZHoldup Point Bypass");
    case 926:
      return F("ZAC Failure for 4 hours");
    case 927:
      return F("ZOutput Trouble");
    case 928:
      return F("UUser code for event");
    case 929:
      return F("ULogoff");
    case 954:
      return F("ZCS Connection Failure");
    case 961:
      return F("ZRcvr Database Connection Fail/Restore");
    case 962:
      return F("ZLicense Expiration Notify");
    case 999:
      return F("Z1 and 1/3 Day No Read Log");

    default:
      return F("ZUnknown");
  }
}

#if !defined(ARDUINO_MQTT)
}  // namespace alarm_panel
}  // namespace esphome
#endif
