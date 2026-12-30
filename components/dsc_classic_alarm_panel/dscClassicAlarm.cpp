// DSC Classic series alarm panel component for ESPHome.
//
// dscClassic.*        reads and writes the Keybus
// dscClassicDecoder.* works out the panel state from the Keybus frames
// This file publishes that state to the sensors and handles the services.

#include "dscClassicAlarm.h"

#include "esphome/components/network/util.h"
#include "esphome/core/log.h"

#include <cstring>

#if defined(USE_ESP32)
#include <esp_chip_info.h>
#include "freertos/task.h"
#endif

static const char *const TAG = "dscclassic";

dscClassicInterface dsc;
bool forceDisconnect = false;

void disconnectKeybus()
{
  dsc.stop();
  forceDisconnect = true;
}

namespace esphome
{
namespace alarm_panel
{

namespace
{
constexpr uint32_t PROCESS_INTERVAL = 50;      // ms between calls of the decoder without new frames
constexpr uint32_t BEEP_TIMEOUT = 2000;        // ms until the beep sensor goes back to 0
constexpr uint32_t KEYPRESS_CLEAR_TIME = 2000; // ms until the keypress sensor is cleared
constexpr uint32_t NO_DATA_WARNING = 15000;    // ms

bool isAccessCode(const std::string &code)
{
  return (code.length() == 4 || code.length() == 6) && code.find_first_not_of("0123456789") == std::string::npos;
}

// "1 3 8" for the bits 0, 2 and 7
std::string listBits(uint16_t bits)
{
  std::string list;
  for (uint8_t bit = 0; bit < 16; bit++)
  {
    if (!(bits & (1 << bit)))
      continue;
    if (!list.empty())
      list += ' ';
    list += std::to_string(bit + 1);
  }
  return list;
}
} // namespace

DSCClassicPanel *alarmPanelPtr = nullptr;

const char *get_id_type(const EntityBase *entity)
{
  return alarmPanelPtr != nullptr ? alarmPanelPtr->getIdType(entity) : "";
}

DSCClassicPanel::DSCClassicPanel(uint8_t clockPin, uint8_t readPin, uint8_t pc16Pin, uint8_t writePin, bool invertWrite)
    : clockPin(clockPin), readPin(readPin), pc16Pin(pc16Pin), writePin(writePin), invertWrite(invertWrite)
{
  alarmPanelPtr = this;
}

// ---------------------------------------------------------------------------------------------------
// Sensors
// ---------------------------------------------------------------------------------------------------

void DSCClassicPanel::addSensor(binary_sensor::BinarySensor *sensor, const char *id_type)
{
  binarySensors.push_back({sensor, id_type});
}

void DSCClassicPanel::addSensor(text_sensor::TextSensor *sensor, const char *id_type)
{
  textSensors.push_back({sensor, id_type, ""});
}

const char *DSCClassicPanel::getIdType(const EntityBase *entity) const
{
  for (const auto &r : binarySensors)
  {
    if (static_cast<const EntityBase *>(r.sensor) == entity)
      return r.id;
  }
  for (const auto &r : textSensors)
  {
    if (static_cast<const EntityBase *>(r.sensor) == entity)
      return r.id;
  }
  return "";
}

void DSCClassicPanel::publishBinary(const char *id, bool state, bool force)
{
  for (auto &r : binarySensors)
  {
    if (strcmp(r.id, id) == 0 && (force || !r.sensor->has_state() || r.sensor->state != state))
      r.sensor->publish_state(state);
  }
}

void DSCClassicPanel::publishText(const char *id, const std::string &text, bool force)
{
  for (auto &r : textSensors)
  {
    if (strcmp(r.id, id) != 0 || (!force && r.last == text))
      continue;
    r.last = text;
    r.sensor->publish_state(text);
  }
}

std::string DSCClassicPanel::zoneName(uint8_t zone) const
{
  const std::string number = std::to_string(zone);
  const std::string id = "z" + number;
  for (const auto &r : binarySensors)
  {
    if (id != r.id)
      continue;
    char name[ESPHOME_FRIENDLY_NAME_MAX_LEN + 1];
    return std::string(r.sensor->get_name_to(name).c_str()) + " (" + number + ")";
  }
  return "Zone " + number;
}

// The zone of a PC3000 group that is in alarm. The panel doesn't tell which one, but often only one is open.
std::string DSCClassicPanel::groupName(uint8_t first, uint8_t last) const
{
  uint8_t zone = 0;
  for (uint8_t z = first; z <= last; z++)
  {
    if (!(decoder.state().openZones & (1 << (z - 1))))
      continue;
    if (zone != 0)
      return "Zones " + std::to_string(first) + "-" + std::to_string(last);
    zone = z;
  }
  return zone != 0 ? zoneName(zone) : "Zones " + std::to_string(first) + "-" + std::to_string(last);
}

std::string DSCClassicPanel::listAlarms() const
{
  const DscClassicState &s = decoder.state();
  std::string list = listBits(s.alarmZones);
  if (s.alarm5to8)
    list += list.empty() ? "5-8" : " 5-8";
  if (s.alarm9to16)
    list += list.empty() ? "9-16" : " 9-16";
  return list;
}

// ---------------------------------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------------------------------

void DSCClassicPanel::setup()
{
#if defined(USE_MQTT)
  mqtt::global_mqtt_client->subscribe_json(mqtt::global_mqtt_client->get_topic_prefix() + "/alarm/set",
                                           [this](const std::string &, JsonObject payload)
                                           { on_json_message(payload); });
#endif

#if defined(USE_API)
#if defined(USE_API_CUSTOM_SERVICES)
  register_service(&DSCClassicPanel::set_alarm_state, "set_alarm_state", {"state", "code", "partition"});
  register_service(&DSCClassicPanel::alarm_disarm, "alarm_disarm", {"code"});
  register_service(&DSCClassicPanel::alarm_arm_home, "alarm_arm_home");
  register_service(&DSCClassicPanel::alarm_arm_night, "alarm_arm_night", {"code"});
  register_service(&DSCClassicPanel::alarm_arm_away, "alarm_arm_away");
  register_service(&DSCClassicPanel::alarm_trigger_panic, "alarm_trigger_panic");
  register_service(&DSCClassicPanel::alarm_trigger_fire, "alarm_trigger_fire");
  register_service(&DSCClassicPanel::alarm_keypress, "alarm_keypress", {"keys"});
  register_service(&DSCClassicPanel::alarm_keypress_partition, "alarm_keypress_partition", {"keys", "partition"});
#else
#error "Missing 'custom_services: true' line in the api: section"
#endif
#endif

  publishText("ss", "offline");
  publishText("ln1_1", "ESP Module Start");
  publishText("ln2_1", " ");
  publishText("bp_1", "0");
}

void DSCClassicPanel::dump_config()
{
  ESP_LOGCONFIG(TAG, "DSC Classic panel:");
  ESP_LOGCONFIG(TAG, "  Clock pin: GPIO%u, read pin: GPIO%u, PC16 pin: GPIO%u", clockPin, readPin, pc16Pin);
  if (writePin != CLASSIC_NO_PIN)
    ESP_LOGCONFIG(TAG, "  Write pin: GPIO%u%s", writePin, invertWrite ? " (inverted)" : "");
  else
    ESP_LOGCONFIG(TAG, "  Write pin: none, read only");
  ESP_LOGCONFIG(TAG, "  Access code for arming: %s", accessCode[0] != '\0' ? "set" : "not set");
}

void DSCClassicPanel::startKeybus()
{
  startRequested = true;
  startTime = millis();
#if defined(USE_ESP32)
  // The interrupts run on the core that sets them up, so do that from a task on the second core if there is one
  esp_chip_info_t info;
  esp_chip_info(&info);
  if (xTaskCreatePinnedToCore(setupTask, "setupTask", 3000, this, 10, nullptr, info.cores > 1 ? 1 : 0) != pdPASS)
    ESP_LOGE(TAG, "Could not start the Keybus");
#else
  dsc.begin(clockPin, readPin, pc16Pin, writePin, invertWrite);
#endif
}

#if defined(USE_ESP32)
void DSCClassicPanel::setupTask(void *args)
{
  auto *panel = static_cast<DSCClassicPanel *>(args);
  dsc.begin(panel->clockPin, panel->readPin, panel->pc16Pin, panel->writePin, panel->invertWrite);
  vTaskDelete(nullptr);
}
#endif

// ---------------------------------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------------------------------

bool DSCClassicPanel::isValidPartition(int32_t partition)
{
  if (partition == 0 || partition == 1)
    return true;
  ESP_LOGW(TAG, "Ignoring command for invalid partition %ld", (long)partition);
  return false;
}

// The keys can hold an access code, so they are only logged at the highest debug level
void DSCClassicPanel::sendKeys(const std::string &keys)
{
  if (!dsc.write(keys.c_str()))
    ESP_LOGW(TAG, "Keys not sent: %s",
             writePin == CLASSIC_NO_PIN ? "there is no write pin"
             : !dsc.keybusConnected     ? "the panel is not connected"
                                        : "too many keys are waiting");
  else if (debug > 3)
    ESP_LOGI(TAG, "Sending keys: %s", keys.c_str());
  else if (debug > 0)
    ESP_LOGI(TAG, "Sending %u keys", (unsigned)keys.length());
}

// Arms, disarms or triggers the panel:
//   S = arm stay, A or W = arm away, N = arm night, D = disarm (needs code), F = fire, P = panic
// Arming uses the configured access code if none is given.
void DSCClassicPanel::set_alarm_state(std::string state, std::string code, int32_t partition)
{
  if (!isValidPartition(partition))
    return;

  if (state == "F" || state == "P")
  {
    sendKeys(state);
    return;
  }

  const bool disarm = state == "D";
  if (!disarm && state != "S" && state != "A" && state != "W" && state != "N")
  {
    ESP_LOGW(TAG, "Ignoring unknown alarm state command");
    return;
  }

  // The same access code arms and disarms, so sending it in the wrong state does the opposite. Without a connection
  // or a first frame the state isn't known.
  if (!dsc.keybusConnected || !haveFrame || pc16Missing)
  {
    ESP_LOGW(TAG, "Ignoring command: the state of the panel is not known");
    return;
  }
  const DscClassicState &s = decoder.state();
  const bool active = s.armed || s.exitDelay || s.alarm;
  if (disarm != active)
  {
    ESP_LOGW(TAG, "Ignoring command: the panel is %s", active ? "already armed" : "not armed");
    return;
  }

  if (!disarm && code.empty())
    code = accessCode;
  if (!isAccessCode(code))
  {
    ESP_LOGE(TAG, "%s needs an access code of 4 or 6 digits", disarm ? "Disarming" : "Arming");
    return;
  }

  if (state == "A" || state == "W")
    code += "*1"; // turns the stay/away zones on
  else if (state == "N")
    code = "*9" + code;
  sendKeys(code);
}

void DSCClassicPanel::alarm_disarm(std::string code) { set_alarm_state("D", code); }
void DSCClassicPanel::alarm_arm_home() { set_alarm_state("S"); }
void DSCClassicPanel::alarm_arm_night(std::string code) { set_alarm_state("N", code); }
void DSCClassicPanel::alarm_arm_away() { set_alarm_state("W"); }
void DSCClassicPanel::alarm_trigger_fire() { set_alarm_state("F"); }
void DSCClassicPanel::alarm_trigger_panic() { set_alarm_state("P"); }
void DSCClassicPanel::alarm_keypress(std::string keystring) { alarm_keypress_partition(keystring, 0); }

// Sends keys to the panel. The single keys S, W and N arm stay, away and night, and R refreshes all sensors.
void DSCClassicPanel::alarm_keypress_partition(std::string keystring, int32_t partition)
{
  if (!isValidPartition(partition))
    return;
  if (keystring.length() == 1)
  {
    switch (keystring[0])
    {
    case 'R': forceRefresh = true; return;
    case 'S':
    case 's': set_alarm_state("S"); return;
    case 'W':
    case 'w': set_alarm_state("W"); return;
    case 'N':
    case 'n': set_alarm_state("N"); return;
    case '<': // the Classic has no menus to scroll through
    case '>': return;
    }
  }
  sendKeys(keystring);
}

#if defined(USE_MQTT)
// {"state": "...", "code": "..."} or {"keys": "..."}, with an optional "partition"
void DSCClassicPanel::on_json_message(JsonObject payload)
{
  const int partition = payload["partition"].is<int>() ? payload["partition"].as<int>() : 0;
  if (payload["state"].is<const char *>())
  {
    const std::string code = payload["code"].is<const char *>() ? payload["code"].as<const char *>() : "";
    set_alarm_state(payload["state"].as<const char *>(), code, partition);
  }
  else if (payload["keys"].is<const char *>())
    alarm_keypress_partition(payload["keys"].as<const char *>(), partition);
}
#endif

// ---------------------------------------------------------------------------------------------------
// Main loop
// ---------------------------------------------------------------------------------------------------

void DSCClassicPanel::loop()
{
  // Wait until the network is up before starting the interrupts
  if (!startRequested && !forceDisconnect && network::is_connected())
    startKeybus();

  const uint32_t now = millis();
  if (dsc.running)
  {
    dsc.loop();
    processKeys(now);
    processFrames(now);
    warnIfNoData(now);
  }
  publishConnection();
  publishBeep(now);
  publishKeypadAlarm(now);
}

void DSCClassicPanel::publishConnection()
{
  if (connectionPublished && dsc.keybusConnected == wasConnected && !forceRefresh)
    return;
  if (!connectionPublished && !dsc.keybusConnected)
    return; // setup() has published this
  if (dsc.keybusConnected != wasConnected)
  {
    if (dsc.keybusConnected)
      ESP_LOGI(TAG, "Panel connected");
    else
      ESP_LOGW(TAG, "Panel disconnected");
    if (dsc.keybusConnected)
      forceRefresh = true;
  }
  connectionPublished = true;
  wasConnected = dsc.keybusConnected;
  publishText("ss", wasConnected ? "online" : "offline", forceRefresh);
}

void DSCClassicPanel::processKeys(uint32_t now)
{
  char key;
  while (dsc.readKey(key))
  {
    decoder.onKey(key, now);
    if (debug > 3)
      ESP_LOGD(TAG, "Key: %c", key);
  }
}

void DSCClassicPanel::processFrames(uint32_t now)
{
  if (dsc.bufferOverflow)
  {
    dsc.bufferOverflow = false;
    ESP_LOGW(TAG, "Keybus buffer overflow");
  }

  DscClassicFrame next;
  while (dsc.readFrame(next))
  {
    if (debug > 1)
      ESP_LOGD(TAG, "Panel: %02X %02X %02X  PC16: %02X %02X", next.zones2, next.zones, next.lights, next.pc16Zones,
               next.pc16Status);

    // This would read as every alarm at once
    pc16Missing = !next.hasPC16();
    if (pc16Missing)
      continue;
    frame = next;
    haveFrame = true;
    decoder.process(frame, now);
    lastProcess = now;
    publishState(false);
  }

  if (!haveFrame || pc16Missing || !dsc.keybusConnected)
    return;
  if (now - lastProcess >= PROCESS_INTERVAL)
  {
    decoder.process(frame, now);
    lastProcess = now;
  }
  publishState(forceRefresh);
  forceRefresh = false;
}

// Tells what is wrong if there is nothing to publish
void DSCClassicPanel::warnIfNoData(uint32_t now)
{
  if (dsc.keybusConnected && !pc16Missing)
  {
    startTime = now;
    noDataWarned = false;
    return;
  }
  if (noDataWarned || now - startTime < NO_DATA_WARNING)
    return;
  noDataWarned = true;
  if (dsc.keybusConnected)
    ESP_LOGE(TAG, "The PC16 pin is always high. Check the wiring, and that the PGM output is set to PC16-OUT.");
  else if (dsc.badFrameBits != 0)
    ESP_LOGE(TAG, "The panel sends %u bits, but the Classic series sends %u or %u. Is this a Classic panel?",
             dsc.badFrameBits, CLASSIC_FRAME_BITS, CLASSIC_PC3000_FRAME_BITS);
  else
    ESP_LOGE(TAG, "No data from the panel. Check the clock and data wiring.");
}

void DSCClassicPanel::publishState(bool force)
{
  const DscClassicState &s = decoder.state();
  if (!force && s == published)
    return;

  publishBinary("tr", s.trouble, force);
  publishBinary("tr_1", s.trouble, force);
  publishBinary("rdy_1", s.ready, force);
  publishBinary("arm_1", s.armed, force);
  publishBinary("al_1", s.alarm, force);
  publishBinary("fa_1", s.fire || s.keypadFire, force);

  std::string summary;
  auto add = [&summary](const std::string &text)
  {
    if (!summary.empty())
      summary += ',';
    summary += text;
  };
  std::string alarmZone;
  for (uint8_t zone = 1; zone <= 16; zone++)
  {
    const uint16_t mask = 1 << (zone - 1);
    const std::string number = std::to_string(zone);
    publishBinary(("z" + number).c_str(), s.openZones & mask, force);
    if (s.openZones & mask)
      add("OP:" + number);
    if (s.alarmZones & mask)
      add("AL:" + number);
    if (s.alarmZones & ~published.alarmZones & mask)
      alarmZone = zoneName(zone);
  }
  if (s.alarm5to8)
    add("AL:5-8");
  if (s.alarm9to16)
    add("AL:9-16");
  if (s.alarm5to8 && !published.alarm5to8)
    alarmZone = groupName(5, 8);
  if (s.alarm9to16 && !published.alarm9to16)
    alarmZone = groupName(9, 16);
  publishText("zs", summary, force);

  if (!alarmZone.empty())
    publishText("za_1", alarmZone);
  else if ((s.exitDelay && !published.exitDelay) || (s.armed && !published.armed))
    publishText("za_1", " ");

  std::string line1, line2, message;
  describeState(line1, line2, message);
  publishText("ps_1", partitionState(), force);
  publishText("msg_1", message, force);
  publishText("ln1_1", line1, force);
  publishText("ln2_1", line2, force);

  published = s;
}

// In the terms of the Home Assistant alarm panel
const char *DSCClassicPanel::partitionState() const
{
  const DscClassicState &s = decoder.state();
  if (s.alarm)
    return "triggered";
  if (s.exitDelay)
    return "arming";
  if (s.armed)
    return s.noEntryDelay ? "armed_night" : s.armedStay ? "armed_home" : "armed_away";
  if (detailedState)
    return s.ready ? "ready" : "not_ready";
  return "disarmed";
}

// The Classic only has lights, so the texts for the display are made here. The message starts with the status code
// that a PowerSeries panel has for the same state.
void DSCClassicPanel::describeState(std::string &line1, std::string &line2, std::string &message) const
{
  const DscClassicState &s = decoder.state();
  const std::string lights = s.zoneLights ? listBits(s.zoneLights) : "None";
  line2 = " ";

  if (s.alarm)
  {
    message = "11 Alarm";
    line1 = "Alarm";
    const std::string alarms = listAlarms();
    if (!alarms.empty())
      line2 = "Zones: " + alarms;
    else if (s.fire || s.keypadFire)
      line2 = "Fire";
  }
  else if (s.exitDelay)
  {
    message = "08 Exit delay";
    line1 = "Exit Delay";
    line2 = s.openZones ? "Open: " + listBits(s.openZones) : "in Progress";
  }
  else if (s.armed)
  {
    message = s.noEntryDelay ? "06 No entry delay" : s.armedStay ? "04 Armed stay" : "05 Armed away";
    line1 = s.armedStay ? "Armed Stay" : "Armed Away";
    if (s.noEntryDelay)
      line2 = "No Entry Delay";
  }
  else if (s.menu != DscClassicMenu::NONE)
  {
    line2 = lights;
    switch (s.menu)
    {
    case DscClassicMenu::PROGRAM:
      message = "E4 Programming";
      line1 = "Programming";
      break;
    case DscClassicMenu::BYPASS:
      message = "A0 Zone bypass";
      line1 = "Zone Bypass";
      break;
    case DscClassicMenu::TROUBLE:
      message = "A1 Trouble menu";
      line1 = "System Troubles";
      break;
    case DscClassicMenu::MEMORY:
      message = "A2 Alarm memory";
      line1 = "Alarm Memory";
      break;
    default:
      message = "9E Main menu";
      line1 = "Keypad Menu";
      break;
    }
  }
  else if (s.ready)
  {
    message = "01 Ready";
    line1 = "System is Ready";
    line2 = s.trouble       ? "Trouble: *2"
            : s.memoryLight ? "Alarm Memory: *3"
            : s.bypassLight ? "Zones Bypassed"
                            : "Ready to Arm";
  }
  else if (s.openZones)
  {
    message = "03 Zones open";
    line1 = "Zones Open";
    line2 = listBits(s.openZones);
  }
  else
  {
    message = "3E Not ready";
    line1 = "Not Ready";
    if (s.trouble)
      line2 = "Trouble: *2";
  }
}

// The panel only turns the keypad beeper on and off. This becomes "1" with the first beep, and "0" again some time
// after the last one.
void DSCClassicPanel::publishBeep(uint32_t now)
{
  const bool beep = decoder.state().beep && dsc.keybusConnected;
  if (beep)
  {
    beepTime = now;
    if (!wasBeeping)
      publishText("bp_1", "1");
    beepActive = true;
  }
  else if (beepActive && now - beepTime > BEEP_TIMEOUT)
  {
    beepActive = false;
    publishText("bp_1", "0");
  }
  wasBeeping = beep;
}

// The fire, aux and panic keys of the keypads
void DSCClassicPanel::publishKeypadAlarm(uint32_t now)
{
  const DscClassicState &s = decoder.state();
  const char *name = nullptr;
  if (s.keypadFire && !keypadAlarms.keypadFire)
    name = "fire";
  else if (s.keypadAux && !keypadAlarms.keypadAux)
    name = "aux";
  else if (s.keypadPanic && !keypadAlarms.keypadPanic)
    name = "panic";
  keypadAlarms = s;

  if (name != nullptr)
  {
    ESP_LOGI(TAG, "Keypad alarm: %s", name);
    publishText("kp_1", name, true);
    keypressActive = true;
    keypressTime = now;
  }
  else if (keypressActive && now - keypressTime > KEYPRESS_CLEAR_TIME)
  {
    keypressActive = false;
    publishText("kp_1", "");
  }
}

} // namespace alarm_panel
} // namespace esphome
