// JSON representation and actions of each entity type, and the routing of requests to them.

#include "web_server.h"

#include <cinttypes>
#include <cmath>
#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/progmem.h"

#ifdef USE_DSC_PANEL
#include "esphome/components/dsc_alarm_panel/dscAlarm.h"
#endif
#ifdef USE_VISTA_PANEL
#include "esphome/components/vista_alarm_panel/vistaalarm.h"
#endif

namespace esphome {
namespace web_keypad {

// ---------------------------------------------------------------------------------------------------------------------
// JSON helpers
//
// ESPHOME_F() keeps the key names in flash on the ESP8266. On other platforms ArduinoJson then stores a pointer to the
// literal instead of a copy of it. A const char * value is always copied, so it may point to a local buffer.
// ---------------------------------------------------------------------------------------------------------------------

using ObjectIdBuffer = char[OBJECT_ID_MAX_LEN];

/// ESPHome object id of an entity, written to `buffer`.
static const char *get_object_id(EntityBase *entity, ObjectIdBuffer &buffer) {
  entity->get_object_id_to(buffer);
  return buffer;
}

#if defined(USE_DSC_PANEL) || defined(USE_VISTA_PANEL)
/// Id type assigned by the alarm panel, if any, otherwise the ESPHome object id. `buffer` is only used for the latter.
[[maybe_unused]] static const char *get_panel_object_id(EntityBase *entity, ObjectIdBuffer &buffer) {
  const char *id_type = alarm_panel::alarmPanelPtr->getIdType(entity);
  return id_type[0] != '\0' ? id_type : get_object_id(entity, buffer);
}

// Only binary and text sensors can belong to the alarm panel. The compiler picks these overloads for them, so the
// panel's list is not searched for other types. That needs the real type: an EntityBase * always gets the ESPHome
// object id.
#ifdef USE_BINARY_SENSOR
static const char *get_object_id(binary_sensor::BinarySensor *entity, ObjectIdBuffer &buffer) {
  return get_panel_object_id(entity, buffer);
}
#endif
#ifdef USE_TEXT_SENSOR
static const char *get_object_id(text_sensor::TextSensor *entity, ObjectIdBuffer &buffer) {
  return get_panel_object_id(entity, buffer);
}
#endif
#endif

/// Convert a LogString, which is in flash on the ESP8266, to a type that ArduinoJson can read.
[[maybe_unused]] static ProgmemStr to_json_string(const LogString *str) { return reinterpret_cast<ProgmemStr>(str); }

/// Set the fields shared by all entities. The page splits "id" at the first dash into the domain and the object id.
/// Binary and text sensors must pass their `object_id`, as it may come from the alarm panel. By default it is the
/// ESPHome object id.
static void set_json_id(JsonObject root, EntityBase *obj, const char *domain, JsonDetail detail,
                        const char *object_id = nullptr) {
  ObjectIdBuffer object_id_buf;
  if (object_id == nullptr)
    object_id = get_object_id(obj, object_id_buf);
  char id[ESPHOME_DOMAIN_MAX_LEN + 1 + sizeof(object_id_buf)];
  snprintf(id, sizeof(id), "%s-%s", domain, object_id);
  root[ESPHOME_F("id")] = static_cast<const char *>(id);
  if (detail != DETAIL_ALL)
    return;

#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 11, 0)
  char name_buf[ENTITY_NAME_BUF_SIZE];
  root[ESPHOME_F("name")] = obj->get_name_to(name_buf).c_str();
#else
  root[ESPHOME_F("name")] = obj->get_name();
#endif
  char icon_buf[MAX_ICON_LENGTH];
  root[ESPHOME_F("icon")] = obj->get_icon_to(icon_buf);
  root[ESPHOME_F("entity_category")] = obj->get_entity_category();
  root[ESPHOME_F("domain")] = domain;
  if (obj->is_disabled_by_default())
    root[ESPHOME_F("is_disabled_by_default")] = true;
}

/// set_json_id() plus the raw value and the state as text.
template<typename V, typename S>
static void set_json_state(JsonObject root, EntityBase *obj, const char *domain, V value, S state, JsonDetail detail,
                           const char *object_id = nullptr) {
  set_json_id(root, obj, domain, detail, object_id);
  root[ESPHOME_F("value")] = value;
  root[ESPHOME_F("state")] = state;
}

void WebServer::set_json_sorting_(JsonObject root, EntityBase *entity) const {
#ifdef USE_WEBSERVER_SORTING
  for (const auto &entry : this->sorting_entries_) {
    if (entry.entity != entity)
      continue;
    root[ESPHOME_F("sorting_weight")] = entry.weight;
    for (const auto &group : this->sorting_groups_) {
      if (group.id == entry.group_id) {
        root[ESPHOME_F("sorting_group")] = group.name;
        break;
      }
    }
    break;
  }
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Request helpers
// ---------------------------------------------------------------------------------------------------------------------

/// Call `apply` with the value of a numeric parameter, if it is present and valid.
template<typename T, typename F> [[maybe_unused]] static void with_number(JsonObject doc, ProgmemStr name, F &&apply) {
  const JsonVariant param = doc[name];
  if (param.isNull())
    return;
  // Parameters are strings in URLs, but may be numbers in JSON.
  const optional<T> value = parse_number<T>(param.as<std::string>());
  if (value.has_value())
    apply(*value);
}

/// Whether the request asks for the state of the entity instead of an action.
static bool is_state_request(JsonObject doc, bool allow_action_by_get) {
  const JsonVariant action = doc[ESPHOME_F("action")];
  if (action.isNull() || action == ESPHOME_F("") || action == ESPHOME_F("get"))
    return true;
  return !allow_action_by_get && doc[ESPHOME_F("method")] == ESPHOME_F("GET");
}

template<typename Entities>
void WebServer::handle_entity_request_(mg_connection *c, JsonObject doc, const Entities &entities) {
  const char *oid = doc[ESPHOME_F("oid")];
  if (oid == nullptr) {
    reply_status_(c, false);
    return;
  }

  for (auto *obj : entities) {
    ObjectIdBuffer buffer;
    if (strcmp(get_object_id(obj, buffer), oid) != 0)
      continue;

    if constexpr (requires { this->perform_action_(obj, doc); }) {
      bool allow_action_by_get = false;
#ifdef USE_SWITCH
      // Switches have always accepted actions in GET requests; for other types a GET request never changes anything.
      allow_action_by_get = std::is_same_v<decltype(obj), switch_::Switch *>;
#endif
      if (!is_state_request(doc, allow_action_by_get)) {
        reply_status_(c, this->perform_action_(obj, doc));
        return;
      }
    }
    if constexpr (requires { this->entity_json(obj, DETAIL_STATE); }) {
      const bool all = doc[ESPHOME_F("detail")] == ESPHOME_F("all");
      const JsonText json = this->entity_json(obj, all ? DETAIL_ALL : DETAIL_STATE);
      this->reply_json_(c, json.data(), json.size());
      return;
    }
    break;
  }
  reply_status_(c, false);
}

void WebServer::handle_request_(mg_connection *c, JsonObject doc) {
  const JsonVariant domain = doc[ESPHOME_F("domain")];

  if (domain == ESPHOME_F("auth")) {
    this->handle_auth_request_(c, doc);
    return;
  }
  if (domain == ESPHOME_F("alarm_panel")) {
    this->handle_alarm_panel_request_(c, doc);
    return;
  }
  if (domain == ESPHOME_F("wifisave")) {
    this->handle_wifisave_request_(c, doc);
    return;
  }

  // One test per entity type in this build, for example: if (domain == "sensor") ... App.get_sensors()
#define ENTITY_TYPE_(type, singular, plural, count, upper) \
  if (domain == ESPHOME_F(#singular)) { \
    this->handle_entity_request_(c, doc, App.get_##plural()); \
    return; \
  }
#define ENTITY_CONTROLLER_TYPE_(type, singular, plural, count, upper, callback) \
  ENTITY_TYPE_(type, singular, plural, count, upper)
#include "esphome/core/entity_types.h"
#undef ENTITY_TYPE_
#undef ENTITY_CONTROLLER_TYPE_

  reply_status_(c, false);
}

// ---------------------------------------------------------------------------------------------------------------------
// Entity types
//
// Actions are deferred, so that they run after the reply has been queued and outside of the network code.
// ---------------------------------------------------------------------------------------------------------------------

#ifdef USE_SENSOR
JsonText WebServer::entity_json(sensor::Sensor *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  const StringRef uom = obj->get_unit_of_measurement_ref();
  char state[VALUE_ACCURACY_MAX_LEN] = "NA";
  if (!std::isnan(obj->state))
    value_accuracy_with_uom_to_buf(state, obj->state, obj->get_accuracy_decimals(), uom);
  set_json_state<float, const char *>(root, obj, "sensor", obj->state, state, detail);
  if (detail == DETAIL_ALL) {
    this->set_json_sorting_(root, obj);
    if (!uom.empty())
      root[ESPHOME_F("uom")] = uom;
  }
  return builder.serialize();
}
#endif

#ifdef USE_TEXT_SENSOR
JsonText WebServer::entity_json(text_sensor::TextSensor *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  // The keypad uses id_code to find its display lines.
  ObjectIdBuffer buffer;
  const char *object_id = get_object_id(obj, buffer);
  root[ESPHOME_F("id_code")] = object_id;
  const char *state = obj->state.c_str();
  set_json_state(root, obj, "text_sensor", state, state, detail, object_id);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}
#endif

#ifdef USE_BINARY_SENSOR
JsonText WebServer::entity_json(binary_sensor::BinarySensor *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  // The keypad uses id_code to find its status lights.
  ObjectIdBuffer buffer;
  const char *object_id = get_object_id(obj, buffer);
  root[ESPHOME_F("id_code")] = object_id;
  set_json_state(root, obj, "binary_sensor", obj->state, obj->state ? "ON" : "OFF", detail, object_id);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}
#endif

#ifdef USE_SWITCH
JsonText WebServer::entity_json(switch_::Switch *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_state(root, obj, "switch", obj->state, obj->state ? "ON" : "OFF", detail);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(switch_::Switch *obj, JsonObject doc) {
  const JsonVariant action = doc[ESPHOME_F("action")];
  if (action == ESPHOME_F("toggle")) {
    this->defer([obj]() { obj->toggle(); });
  } else if (action == ESPHOME_F("turn_on")) {
    this->defer([obj]() { obj->turn_on(); });
  } else if (action == ESPHOME_F("turn_off")) {
    this->defer([obj]() { obj->turn_off(); });
  } else {
    return false;
  }
  return true;
}
#endif

#ifdef USE_BUTTON
JsonText WebServer::entity_json(button::Button *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_id(root, obj, "button", detail);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(button::Button *obj, JsonObject doc) {
  if (doc[ESPHOME_F("action")] != ESPHOME_F("press"))
    return false;
  this->defer([obj]() { obj->press(); });
  return true;
}
#endif

#ifdef USE_FAN
JsonText WebServer::entity_json(fan::Fan *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_state(root, obj, "fan", obj->state, obj->state ? "ON" : "OFF", detail);
  const auto traits = obj->get_traits();
  if (traits.supports_speed()) {
    root[ESPHOME_F("speed_level")] = obj->speed;
    root[ESPHOME_F("speed_count")] = traits.supported_speed_count();
  }
  if (traits.supports_oscillation())
    root[ESPHOME_F("oscillation")] = obj->oscillating;
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(fan::Fan *obj, JsonObject doc) {
  const JsonVariant action = doc[ESPHOME_F("action")];
  if (action == ESPHOME_F("toggle")) {
    this->defer([obj]() { obj->toggle().perform(); });
    return true;
  }
  if (action == ESPHOME_F("turn_off")) {
    this->defer([obj]() { obj->turn_off().perform(); });
    return true;
  }
  if (action != ESPHOME_F("turn_on"))
    return false;

  auto call = obj->turn_on();
  with_number<int>(doc, ESPHOME_F("speed_level"), [&call](int speed) { call.set_speed(speed); });
  const JsonVariant oscillation = doc[ESPHOME_F("oscillation")];
  if (!oscillation.isNull()) {
    switch (parse_on_off(oscillation.as<std::string>().c_str())) {
      case PARSE_ON:
        call.set_oscillating(true);
        break;
      case PARSE_OFF:
        call.set_oscillating(false);
        break;
      case PARSE_TOGGLE:
        call.set_oscillating(!obj->oscillating);
        break;
      case PARSE_NONE:
        return false;
    }
  }
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_LIGHT
static ProgmemStr color_mode_to_string(light::ColorMode mode) {
  switch (mode) {
    case light::ColorMode::ON_OFF:
      return ESPHOME_F("onoff");
    case light::ColorMode::BRIGHTNESS:
      return ESPHOME_F("brightness");
    case light::ColorMode::WHITE:
      return ESPHOME_F("white");
    case light::ColorMode::COLOR_TEMPERATURE:
      return ESPHOME_F("color_temp");
    case light::ColorMode::COLD_WARM_WHITE:
      return ESPHOME_F("cwww");
    case light::ColorMode::RGB:
      return ESPHOME_F("rgb");
    case light::ColorMode::RGB_WHITE:
      return ESPHOME_F("rgbw");
    case light::ColorMode::RGB_COLOR_TEMPERATURE:
      return ESPHOME_F("rgbct");
    case light::ColorMode::RGB_COLD_WARM_WHITE:
      return ESPHOME_F("rgbww");
    default:
      return nullptr;
  }
}

/// Same fields as ESPHome's LightJSONSchema::dump_json(). That can't be used here, because since version 2026.9 it is
/// only part of the build together with the mqtt or web_server component.
static void set_light_json(JsonObject root, light::LightState *obj) {
  using light::ColorCapability;
  const auto to_uint8 = [](float value) { return (uint8_t) roundf(value * 255.0f); };

  if (obj->supports_effects()) {
    root[ESPHOME_F("effect")] = obj->get_effect_name();
    root[ESPHOME_F("effect_index")] = obj->get_current_effect_index();
    root[ESPHOME_F("effect_count")] = obj->get_effect_count();
  }
  const auto &values = obj->remote_values;
  const auto mode = values.get_color_mode();
  const ProgmemStr mode_name = color_mode_to_string(mode);
  if (mode_name != nullptr)
    root[ESPHOME_F("color_mode")] = mode_name;
  if (mode & ColorCapability::BRIGHTNESS)
    root[ESPHOME_F("brightness")] = to_uint8(values.get_brightness());

  JsonObject color = root[ESPHOME_F("color")].to<JsonObject>();
  if (mode & ColorCapability::RGB) {
    const float brightness = values.get_color_brightness();
    color[ESPHOME_F("r")] = to_uint8(brightness * values.get_red());
    color[ESPHOME_F("g")] = to_uint8(brightness * values.get_green());
    color[ESPHOME_F("b")] = to_uint8(brightness * values.get_blue());
  }
  if (mode & ColorCapability::WHITE) {
    color[ESPHOME_F("w")] = to_uint8(values.get_white());
    root[ESPHOME_F("white_value")] = to_uint8(values.get_white());
  }
  if (mode & ColorCapability::COLOR_TEMPERATURE)
    root[ESPHOME_F("color_temp")] = (uint32_t) values.get_color_temperature();
  if (mode & ColorCapability::COLD_WARM_WHITE) {
    color[ESPHOME_F("c")] = to_uint8(values.get_cold_white());
    color[ESPHOME_F("w")] = to_uint8(values.get_warm_white());
  }
}

JsonText WebServer::entity_json(light::LightState *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_id(root, obj, "light", detail);
  root[ESPHOME_F("state")] = obj->remote_values.is_on() ? "ON" : "OFF";
  set_light_json(root, obj);
  if (detail == DETAIL_ALL) {
    JsonArray effects = root[ESPHOME_F("effects")].to<JsonArray>();
    effects.add("None");
    for (auto *effect : obj->get_effects())
      effects.add(effect->get_name());
    this->set_json_sorting_(root, obj);
  }
  return builder.serialize();
}

bool WebServer::perform_action_(light::LightState *obj, JsonObject doc) {
  const JsonVariant action = doc[ESPHOME_F("action")];
  if (action == ESPHOME_F("toggle")) {
    this->defer([obj]() { obj->toggle().perform(); });
    return true;
  }
  const bool turn_on = action == ESPHOME_F("turn_on");
  if (!turn_on && action != ESPHOME_F("turn_off"))
    return false;

  auto call = turn_on ? obj->turn_on() : obj->turn_off();
  // Times are in seconds
  with_number<uint32_t>(doc, ESPHOME_F("transition"), [&call](uint32_t s) { call.set_transition_length(s * 1000); });
  if (turn_on) {
    // Levels are 0 to 255
    with_number<float>(doc, ESPHOME_F("brightness"), [&call](float v) { call.set_brightness(v / 255.0f); });
    with_number<float>(doc, ESPHOME_F("r"), [&call](float v) { call.set_red(v / 255.0f); });
    with_number<float>(doc, ESPHOME_F("g"), [&call](float v) { call.set_green(v / 255.0f); });
    with_number<float>(doc, ESPHOME_F("b"), [&call](float v) { call.set_blue(v / 255.0f); });
    with_number<float>(doc, ESPHOME_F("white_value"), [&call](float v) { call.set_white(v / 255.0f); });
    with_number<float>(doc, ESPHOME_F("color_temp"), [&call](float v) { call.set_color_temperature(v); });
    with_number<uint32_t>(doc, ESPHOME_F("flash"), [&call](uint32_t s) { call.set_flash_length(s * 1000); });
    const char *effect = doc[ESPHOME_F("effect")];
    if (effect != nullptr)
      call.set_effect(effect);
  }
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_COVER
JsonText WebServer::entity_json(cover::Cover *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_state(root, obj, "cover", obj->position, obj->is_fully_closed() ? "CLOSED" : "OPEN", detail);
  root[ESPHOME_F("current_operation")] = to_json_string(cover::cover_operation_to_str(obj->current_operation));
  const auto traits = obj->get_traits();
  if (traits.get_supports_position())
    root[ESPHOME_F("position")] = obj->position;
  if (traits.get_supports_tilt())
    root[ESPHOME_F("tilt")] = obj->tilt;
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(cover::Cover *obj, JsonObject doc) {
  const JsonVariant action = doc[ESPHOME_F("action")];
  auto call = obj->make_call();
  if (action == ESPHOME_F("open")) {
    call.set_command_open();
  } else if (action == ESPHOME_F("close")) {
    call.set_command_close();
  } else if (action == ESPHOME_F("stop")) {
    call.set_command_stop();
  } else if (action != ESPHOME_F("set")) {
    return false;
  }

  const auto traits = obj->get_traits();
  if ((!doc[ESPHOME_F("position")].isNull() && !traits.get_supports_position()) ||
      (!doc[ESPHOME_F("tilt")].isNull() && !traits.get_supports_tilt()))
    return false;
  with_number<float>(doc, ESPHOME_F("position"), [&call](float v) { call.set_position(v); });
  with_number<float>(doc, ESPHOME_F("tilt"), [&call](float v) { call.set_tilt(v); });
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_VALVE
JsonText WebServer::entity_json(valve::Valve *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_state(root, obj, "valve", obj->position, obj->is_fully_closed() ? "CLOSED" : "OPEN", detail);
  root[ESPHOME_F("current_operation")] = to_json_string(valve::valve_operation_to_str(obj->current_operation));
  if (obj->get_traits().get_supports_position())
    root[ESPHOME_F("position")] = obj->position;
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(valve::Valve *obj, JsonObject doc) {
  const JsonVariant action = doc[ESPHOME_F("action")];
  auto call = obj->make_call();
  if (action == ESPHOME_F("open")) {
    call.set_command_open();
  } else if (action == ESPHOME_F("close")) {
    call.set_command_close();
  } else if (action == ESPHOME_F("stop")) {
    call.set_command_stop();
  } else if (action == ESPHOME_F("toggle")) {
    call.set_command_toggle();
  } else if (action != ESPHOME_F("set")) {
    return false;
  }
  with_number<float>(doc, ESPHOME_F("position"), [&call](float v) { call.set_position(v); });
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_LOCK
JsonText WebServer::entity_json(lock::Lock *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_state(root, obj, "lock", obj->state, to_json_string(lock::lock_state_to_string(obj->state)), detail);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(lock::Lock *obj, JsonObject doc) {
  const JsonVariant action = doc[ESPHOME_F("action")];
  if (action == ESPHOME_F("lock")) {
    this->defer([obj]() { obj->lock(); });
  } else if (action == ESPHOME_F("unlock")) {
    this->defer([obj]() { obj->unlock(); });
  } else if (action == ESPHOME_F("open")) {
    this->defer([obj]() { obj->open(); });
  } else {
    return false;
  }
  return true;
}
#endif

#ifdef USE_NUMBER
JsonText WebServer::entity_json(number::Number *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  const StringRef uom = obj->get_unit_of_measurement_ref();
  const int8_t accuracy = step_to_accuracy_decimals(obj->traits.get_step());
  char value[VALUE_ACCURACY_MAX_LEN] = "\"NaN\"";
  char state[VALUE_ACCURACY_MAX_LEN] = "NA";
  if (!std::isnan(obj->state)) {
    value_accuracy_to_buf(value, obj->state, accuracy);
    value_accuracy_with_uom_to_buf(state, obj->state, accuracy, uom);
  }
  set_json_state<const char *, const char *>(root, obj, "number", value, state, detail);
  if (detail == DETAIL_ALL) {
    const auto set_number = [&](ProgmemStr key, float number) {
      char buf[VALUE_ACCURACY_MAX_LEN];
      value_accuracy_to_buf(buf, number, accuracy);
      root[key] = static_cast<const char *>(buf);
    };
    set_number(ESPHOME_F("min_value"), obj->traits.get_min_value());
    set_number(ESPHOME_F("max_value"), obj->traits.get_max_value());
    set_number(ESPHOME_F("step"), obj->traits.get_step());
    root[ESPHOME_F("mode")] = (int) obj->traits.get_mode();
    if (!uom.empty())
      root[ESPHOME_F("uom")] = uom;
    this->set_json_sorting_(root, obj);
  }
  return builder.serialize();
}

bool WebServer::perform_action_(number::Number *obj, JsonObject doc) {
  if (doc[ESPHOME_F("action")] != ESPHOME_F("set"))
    return false;
  auto call = obj->make_call();
  with_number<float>(doc, ESPHOME_F("value"), [&call](float v) { call.set_value(v); });
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_TEXT
JsonText WebServer::entity_json(text::Text *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  const bool is_password = obj->traits.get_mode() == text::TextMode::TEXT_MODE_PASSWORD;
  const char *value = obj->state.c_str();
  set_json_state(root, obj, "text", value, is_password ? "********" : value, detail);
  root[ESPHOME_F("min_length")] = obj->traits.get_min_length();
  root[ESPHOME_F("max_length")] = obj->traits.get_max_length();
  root[ESPHOME_F("pattern")] = obj->traits.get_pattern_c_str();
  if (detail == DETAIL_ALL) {
    root[ESPHOME_F("mode")] = (int) obj->traits.get_mode();
    this->set_json_sorting_(root, obj);
  }
  return builder.serialize();
}

bool WebServer::perform_action_(text::Text *obj, JsonObject doc) {
  if (doc[ESPHOME_F("action")] != ESPHOME_F("set"))
    return false;
  const JsonVariant value = doc[ESPHOME_F("value")];
  if (!value.isNull()) {
    auto call = obj->make_call();
    call.set_value(value.as<std::string>());
    this->defer([call]() mutable { call.perform(); });
  }
  return true;
}
#endif

#ifdef USE_SELECT
JsonText WebServer::entity_json(select::Select *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  const StringRef option = obj->has_state() ? obj->current_option() : StringRef();
  set_json_state(root, obj, "select", option, option, detail);
  if (detail == DETAIL_ALL) {
    JsonArray options = root[ESPHOME_F("option")].to<JsonArray>();
    for (const char *item : obj->traits.get_options())
      options.add(item);
    this->set_json_sorting_(root, obj);
  }
  return builder.serialize();
}

bool WebServer::perform_action_(select::Select *obj, JsonObject doc) {
  if (doc[ESPHOME_F("action")] != ESPHOME_F("set"))
    return false;
  auto call = obj->make_call();
  const char *option = doc[ESPHOME_F("option")];
  if (option != nullptr)
    call.set_option(option);
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_DATETIME_DATE
JsonText WebServer::entity_json(datetime::DateEntity *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  char value[16];
  snprintf(value, sizeof(value), "%d-%02d-%02d", obj->year, obj->month, obj->day);
  set_json_state<const char *, const char *>(root, obj, "date", value, value, detail);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(datetime::DateEntity *obj, JsonObject doc) {
  const char *value = doc[ESPHOME_F("value")];
  if (doc[ESPHOME_F("action")] != ESPHOME_F("set") || value == nullptr)
    return false;
  auto call = obj->make_call();
  call.set_date(value);
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_DATETIME_TIME
JsonText WebServer::entity_json(datetime::TimeEntity *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  char value[16];
  snprintf(value, sizeof(value), "%02d:%02d:%02d", obj->hour, obj->minute, obj->second);
  set_json_state<const char *, const char *>(root, obj, "time", value, value, detail);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(datetime::TimeEntity *obj, JsonObject doc) {
  const char *value = doc[ESPHOME_F("value")];
  if (doc[ESPHOME_F("action")] != ESPHOME_F("set") || value == nullptr)
    return false;
  auto call = obj->make_call();
  call.set_time(value);
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_DATETIME_DATETIME
JsonText WebServer::entity_json(datetime::DateTimeEntity *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  char value[32];
  snprintf(value, sizeof(value), "%d-%02d-%02d %02d:%02d:%02d", obj->year, obj->month, obj->day, obj->hour, obj->minute,
           obj->second);
  set_json_state<const char *, const char *>(root, obj, "datetime", value, value, detail);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}

bool WebServer::perform_action_(datetime::DateTimeEntity *obj, JsonObject doc) {
  const char *value = doc[ESPHOME_F("value")];
  if (doc[ESPHOME_F("action")] != ESPHOME_F("set") || value == nullptr)
    return false;
  auto call = obj->make_call();
  call.set_datetime(value);
  this->defer([call]() mutable { call.perform(); });
  return true;
}
#endif

#ifdef USE_EVENT
JsonText WebServer::entity_json(event::Event *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  set_json_id(root, obj, "event", detail);
  if (detail == DETAIL_ALL) {
    // No event_type here: a listing must not look like a new event.
    JsonArray event_types = root[ESPHOME_F("event_types")].to<JsonArray>();
    for (const char *event_type : obj->get_event_types())
      event_types.add(event_type);
    char device_class[MAX_DEVICE_CLASS_LENGTH];
    root[ESPHOME_F("device_class")] = obj->get_device_class_to(device_class);
    this->set_json_sorting_(root, obj);
  } else if (!obj->get_last_event_type().empty()) {
    root[ESPHOME_F("event_type")] = obj->get_last_event_type();
  }
  return builder.serialize();
}
#endif

#ifdef USE_UPDATE
JsonText WebServer::entity_json(update::UpdateEntity *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  const auto &info = obj->update_info;
  set_json_state(root, obj, "update", info.latest_version.c_str(),
                 to_json_string(update::update_state_to_string(obj->state)), detail);
  if (detail == DETAIL_ALL) {
    root[ESPHOME_F("current_version")] = info.current_version;
    root[ESPHOME_F("title")] = info.title;
    root[ESPHOME_F("summary")] = info.summary;
    root[ESPHOME_F("release_url")] = info.release_url;
    this->set_json_sorting_(root, obj);
  }
  return builder.serialize();
}

bool WebServer::perform_action_(update::UpdateEntity *obj, JsonObject doc) {
  if (doc[ESPHOME_F("action")] != ESPHOME_F("install"))
    return false;
  this->defer([obj]() { obj->perform(); });
  return true;
}
#endif

#ifdef USE_ALARM_CONTROL_PANEL
// Read-only: the panel is operated through the keypad, see handle_alarm_panel_request_().
JsonText WebServer::entity_json(alarm_control_panel::AlarmControlPanel *obj, JsonDetail detail) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();

  const auto state = obj->get_state();
  set_json_state(root, obj, "alarm_control_panel", state,
                 to_json_string(alarm_control_panel::alarm_control_panel_state_to_string(state)), detail);
  if (detail == DETAIL_ALL)
    this->set_json_sorting_(root, obj);
  return builder.serialize();
}
#endif

}  // namespace web_keypad
}  // namespace esphome
