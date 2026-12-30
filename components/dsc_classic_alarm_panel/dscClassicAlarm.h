// DSC Classic series alarm panel component for ESPHome.
// See README.md for the wiring and the panel settings that it needs.

#pragma once

#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/entity_base.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/text_sensor/text_sensor.h"

#if defined(USE_MQTT)
#include "esphome/components/mqtt/mqtt_client.h"
#endif

#if defined(USE_API)
#include "esphome/components/api/custom_api_device.h"
#endif

#include <string>
#include <vector>

#include "dscClassic.h"

// Same names as in the PowerSeries component, so that the same yaml lambdas work
extern dscClassicInterface dsc;
extern bool forceDisconnect;
extern void disconnectKeybus();

namespace esphome
{
namespace alarm_panel
{

class DSCClassicPanel : public Component
#if defined(USE_API)
    ,
                        public api::CustomAPIDevice
#endif
{
public:
  DSCClassicPanel(uint8_t clockPin, uint8_t readPin, uint8_t pc16Pin, uint8_t writePin, bool invertWrite);

  void setup() override;
  void loop() override;
  void dump_config() override;

  // ---- Configuration, set before setup() ----

  void set_accessCode(const char *code) { accessCode = code; }
  void set_debug(uint8_t level) { debug = level; }
  void set_detailed_state(bool detailed) { detailedState = detailed; }
  void addSensor(binary_sensor::BinarySensor *sensor, const char *id_type);
  void addSensor(text_sensor::TextSensor *sensor, const char *id_type);
  const char *getIdType(const EntityBase *entity) const;

  // ---- Commands, also available as services ----
  // The partition is for compatibility with the PowerSeries component. Only 0 and 1 are valid.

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
  struct BinaryRecord
  {
    binary_sensor::BinarySensor *sensor;
    const char *id;
  };
  struct TextRecord
  {
    text_sensor::TextSensor *sensor;
    const char *id;
    std::string last;
  };

  void startKeybus();
#if defined(USE_ESP32)
  static void setupTask(void *args);
#endif
#if defined(USE_MQTT)
  void on_json_message(JsonObject payload);
#endif

  bool isValidPartition(int32_t partition);
  void sendKeys(const std::string &keys);

  void publishConnection();
  void processKeys(uint32_t now);
  void processFrames(uint32_t now);
  void warnIfNoData(uint32_t now);
  void publishState(bool force);
  void publishKeypadAlarm(uint32_t now);
  void publishBeep(uint32_t now);

  void publishBinary(const char *id, bool state, bool force);
  void publishText(const char *id, const std::string &text, bool force = false);

  std::string zoneName(uint8_t zone) const; // zone is 1-based
  std::string groupName(uint8_t first, uint8_t last) const;
  std::string listAlarms() const;
  const char *partitionState() const;
  void describeState(std::string &line1, std::string &line2, std::string &message) const;

  uint8_t clockPin, readPin, pc16Pin, writePin;
  bool invertWrite;
  const char *accessCode = "";
  uint8_t debug = 0; // 0 = off, 1 = commands, 2 = also frames, 4 = also show the keys
  bool detailedState = false;

  std::vector<BinaryRecord> binarySensors;
  std::vector<TextRecord> textSensors;

  DscClassicDecoder decoder;
  DscClassicFrame frame; // last valid frame
  bool haveFrame = false;
  uint32_t lastProcess = 0; // when the decoder was last called
  DscClassicState published;
  bool forceRefresh = true;

  bool startRequested = false;
  uint32_t startTime = 0;
  bool connectionPublished = false, wasConnected = false;
  bool pc16Missing = false;
  bool noDataWarned = false;

  bool wasBeeping = false, beepActive = false;
  uint32_t beepTime = 0;
  bool keypressActive = false;
  uint32_t keypressTime = 0;
  DscClassicState keypadAlarms; // the keypad alarm flags that were seen last
};

extern DSCClassicPanel *alarmPanelPtr;

// The type id of this sensor, or "" if it is not one of ours or there is no panel yet
const char *get_id_type(const EntityBase *entity);

} // namespace alarm_panel
} // namespace esphome
