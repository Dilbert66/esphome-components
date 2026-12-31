#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "connection.h"
#include "list_entities.h"

#include "esphome/components/json/json_util.h"
#include "esphome/components/mg_lib/mongoose.h"
#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/entity_base.h"
#include "esphome/core/helpers.h"
#include "esphome/core/version.h"

// Oldest supported release: __init__.py, like that of mg_lib, needs esphome.core.Version from 2026.8.0.
#if ESPHOME_VERSION_CODE < VERSION_CODE(2026, 8, 0)
#error "web_keypad requires ESPHome 2026.8.0 or newer"
#endif

#if ESPHOME_VERSION_CODE < VERSION_CODE(2026, 10, 0)
#include "esphome/core/controller.h"
#endif

#ifdef USE_WEBKEYPAD_OTA
#include "esphome/components/ota/ota_backend_factory.h"
#endif

#ifdef USE_WEBKEYPAD_ENCRYPTION
#include "crypto.h"
#endif

// Resources embedded in flash by __init__.py. The CSS and JS are gzip compressed, the others are plain text.
extern const uint8_t ESPHOME_WEBKEYPAD_INDEX_HTML[];
extern const size_t ESPHOME_WEBKEYPAD_INDEX_HTML_SIZE;
#ifdef USE_WEBKEYPAD_CSS_INCLUDE
extern const uint8_t ESPHOME_WEBKEYPAD_CSS_INCLUDE[];
extern const size_t ESPHOME_WEBKEYPAD_CSS_INCLUDE_SIZE;
#endif
#ifdef USE_WEBKEYPAD_JS_INCLUDE
extern const uint8_t ESPHOME_WEBKEYPAD_JS_INCLUDE[];
extern const size_t ESPHOME_WEBKEYPAD_JS_INCLUDE_SIZE;
#endif
#ifdef USE_WEBKEYPAD_CONFIG_INCLUDE
extern const uint8_t ESPHOME_WEBKEYPAD_CONFIG_INCLUDE[];
extern const size_t ESPHOME_WEBKEYPAD_CONFIG_INCLUDE_SIZE;
#endif
#ifdef USE_WEBKEYPAD_LOGIN_INCLUDE
extern const uint8_t ESPHOME_WEBKEYPAD_LOGIN_INCLUDE[];
extern const size_t ESPHOME_WEBKEYPAD_LOGIN_INCLUDE_SIZE;
#endif

namespace esphome {
namespace web_keypad {

/// Server-sent event types, see event_name() for the names used on the wire.
enum class EventType : uint8_t { STATE, LOG, PING, OTA };

/// How much of an entity to describe: everything, or only what changes with its state.
enum JsonDetail : uint8_t { DETAIL_ALL, DETAIL_STATE };

/// Serialized JSON. Payloads up to 640 bytes stay on the stack, larger ones use the heap.
using JsonText = json::SerializationBuffer<>;

struct Credentials {
  const char *username{""};
  const char *password{""};
  /// true: encrypt the payloads. false: use HTTP digest authentication if a password is set.
  bool crypt{false};
#ifdef USE_WEBKEYPAD_ENCRYPTION
  uint8_t aes_key[SHA256HMAC_SIZE];
  uint8_t hmac_key[SHA256HMAC_SIZE];
#endif

  bool has_password() const { return this->password[0] != '\0'; }
};

/** Web server for an alarm keypad, built on the mongoose library.
 *
 *  - `/`            index page; the script and style sheet come from `/0.js` and `/0.css` when embedded
 *  - `/events`      server-sent event stream: configuration, entity states, log lines, OTA progress
 *  - `/api`         JSON commands (`domain`, `oid`, `action`, ...); must be encrypted when encryption is on
 *  - `/<domain>/<object id>[/<action>]`  the same commands as plain URLs, with POST; refused when encryption is on
 *  - `/update`      firmware upload, when OTA is enabled
 *
 * Everything runs in the main loop, so no locking is needed.
 *
 * Source files: web_server.cpp (connections, routing, static files), web_server_events.cpp (event stream),
 * entity_api.cpp (JSON and actions of each entity type), web_server_auth.cpp (login, encryption, other websites),
 * web_server_ota.cpp (firmware upload) and connection.cpp (sending).
 */
#if ESPHOME_VERSION_CODE < VERSION_CODE(2026, 10, 0)
class WebServer : public Controller, public Component {
#else
class WebServer : public Component {
#endif
 public:
  using KeyService = std::function<void(std::string, int)>;

  WebServer() : entities_iterator_(this) {}

  // ---- Configuration, called by the generated code ----

  void set_port(uint16_t port) { this->port_ = port; }
  void set_partitions(uint8_t partitions) { this->partitions_ = partitions; }
  void set_show_keypad(bool show_keypad) { this->show_keypad_ = show_keypad; }
  /// Whether internal entities are shown.
  void set_include_internal(bool include_internal) { this->include_internal_ = include_internal; }
  /// Whether the page offers the firmware upload form.
  void set_allow_ota(bool allow_ota) { this->allow_ota_ = allow_ota; }
  /// Whether log lines are sent to the page.
  void set_expose_log(bool expose_log) { this->expose_log_ = expose_log; }
  /// Lambda that receives the key presses instead of the alarm panel component.
  void set_service_lambda(KeyService lambda) { this->key_service_ = std::move(lambda); }
  /// The strings are not copied and must stay valid.
  void set_auth(const char *username, const char *password);
#ifdef USE_WEBKEYPAD_ENCRYPTION
  /// Encrypt the payloads. `keys` is in flash: the AES key, followed by the HMAC key.
  void set_encryption_keys(const uint8_t *keys);
#endif
  void add_entity_config(EntityBase *entity, float weight, uint32_t group);
  /// `group_name` is not copied and must stay valid.
  void add_sorting_group(uint32_t group_id, const char *group_name, float weight);

  // ---- Component ----

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override;

  // ---- Entity state callbacks: on_sensor_update(), on_switch_update(), on_event(), ... ----

#define ENTITY_TYPE_(type, singular, plural, count, upper)
#define ENTITY_CONTROLLER_TYPE_(type, singular, plural, count, upper, callback) void on_##callback(type *obj);
#include "esphome/core/entity_types.h"
#undef ENTITY_TYPE_
#undef ENTITY_CONTROLLER_TYPE_

  /// Send an entity to the connected pages. Does nothing for types without an entity_json() overload.
  template<typename T> void push_entity(T *obj, JsonDetail detail) {
    if constexpr (requires { this->entity_json(obj, detail); }) {
      // Checked first, so that no JSON is built when nobody is listening.
      if (!this->has_listeners_())
        return;
      const JsonText json = this->entity_json(obj, detail);
      this->push_(EventType::STATE, json.c_str(), json.size());
    }
  }

  // ---- Entity types (entity_api.cpp) ----
  //
  // entity_json() describes an entity. perform_action_() runs doc["action"] on it and returns false when the request
  // is not valid; types without that overload are read-only. To support another entity type, add its overloads: the
  // routing, the callbacks and the initial listing are generated from ESPHome's own list of entity types.

  /// Chosen for types without an overload of their own, which makes `requires { entity_json(...) }` false for them.
  JsonText entity_json(EntityBase *obj, JsonDetail detail) = delete;
#ifdef USE_SENSOR
  JsonText entity_json(sensor::Sensor *obj, JsonDetail detail);
#endif
#ifdef USE_TEXT_SENSOR
  JsonText entity_json(text_sensor::TextSensor *obj, JsonDetail detail);
#endif
#ifdef USE_BINARY_SENSOR
  JsonText entity_json(binary_sensor::BinarySensor *obj, JsonDetail detail);
#endif
#ifdef USE_SWITCH
  JsonText entity_json(switch_::Switch *obj, JsonDetail detail);
#endif
#ifdef USE_BUTTON
  JsonText entity_json(button::Button *obj, JsonDetail detail);
#endif
#ifdef USE_FAN
  JsonText entity_json(fan::Fan *obj, JsonDetail detail);
#endif
#ifdef USE_LIGHT
  JsonText entity_json(light::LightState *obj, JsonDetail detail);
#endif
#ifdef USE_COVER
  JsonText entity_json(cover::Cover *obj, JsonDetail detail);
#endif
#ifdef USE_VALVE
  JsonText entity_json(valve::Valve *obj, JsonDetail detail);
#endif
#ifdef USE_LOCK
  JsonText entity_json(lock::Lock *obj, JsonDetail detail);
#endif
#ifdef USE_NUMBER
  JsonText entity_json(number::Number *obj, JsonDetail detail);
#endif
#ifdef USE_TEXT
  JsonText entity_json(text::Text *obj, JsonDetail detail);
#endif
#ifdef USE_SELECT
  JsonText entity_json(select::Select *obj, JsonDetail detail);
#endif
#ifdef USE_DATETIME_DATE
  JsonText entity_json(datetime::DateEntity *obj, JsonDetail detail);
#endif
#ifdef USE_DATETIME_TIME
  JsonText entity_json(datetime::TimeEntity *obj, JsonDetail detail);
#endif
#ifdef USE_DATETIME_DATETIME
  JsonText entity_json(datetime::DateTimeEntity *obj, JsonDetail detail);
#endif
#ifdef USE_EVENT
  JsonText entity_json(event::Event *obj, JsonDetail detail);
#endif
#ifdef USE_UPDATE
  JsonText entity_json(update::UpdateEntity *obj, JsonDetail detail);
#endif
#ifdef USE_ALARM_CONTROL_PANEL
  JsonText entity_json(alarm_control_panel::AlarmControlPanel *obj, JsonDetail detail);
#endif

 protected:
  bool perform_action_(EntityBase *obj, JsonObject doc) = delete;  ///< for read-only types
#ifdef USE_SWITCH
  bool perform_action_(switch_::Switch *obj, JsonObject doc);
#endif
#ifdef USE_BUTTON
  bool perform_action_(button::Button *obj, JsonObject doc);
#endif
#ifdef USE_FAN
  bool perform_action_(fan::Fan *obj, JsonObject doc);
#endif
#ifdef USE_LIGHT
  bool perform_action_(light::LightState *obj, JsonObject doc);
#endif
#ifdef USE_COVER
  bool perform_action_(cover::Cover *obj, JsonObject doc);
#endif
#ifdef USE_VALVE
  bool perform_action_(valve::Valve *obj, JsonObject doc);
#endif
#ifdef USE_LOCK
  bool perform_action_(lock::Lock *obj, JsonObject doc);
#endif
#ifdef USE_NUMBER
  bool perform_action_(number::Number *obj, JsonObject doc);
#endif
#ifdef USE_TEXT
  bool perform_action_(text::Text *obj, JsonObject doc);
#endif
#ifdef USE_SELECT
  bool perform_action_(select::Select *obj, JsonObject doc);
#endif
#ifdef USE_DATETIME_DATE
  bool perform_action_(datetime::DateEntity *obj, JsonObject doc);
#endif
#ifdef USE_DATETIME_TIME
  bool perform_action_(datetime::TimeEntity *obj, JsonObject doc);
#endif
#ifdef USE_DATETIME_DATETIME
  bool perform_action_(datetime::DateTimeEntity *obj, JsonObject doc);
#endif
#ifdef USE_UPDATE
  bool perform_action_(update::UpdateEntity *obj, JsonObject doc);
#endif

  /// Route a request to the handler of its domain.
  void handle_request_(mg_connection *c, JsonObject doc);
  /// Find the entity named by doc["oid"], then reply with its state or run the requested action.
  template<typename Entities> void handle_entity_request_(mg_connection *c, JsonObject doc, const Entities &entities);
  void set_json_sorting_(JsonObject root, EntityBase *entity) const;

  // ---- Connections and requests (web_server.cpp) ----

  static void event_handler(mg_connection *c, int ev, void *ev_data);
  void on_poll_(mg_connection *c);
  void on_transfer_progress_();
  void on_http_message_(mg_connection *c, mg_http_message *hm);

  void handle_index_request_(mg_connection *c);
#ifdef USE_WEBKEYPAD_CSS_INCLUDE
  void handle_css_request_(mg_connection *c, mg_http_message *hm);
#endif
#ifdef USE_WEBKEYPAD_JS_INCLUDE
  void handle_js_request_(mg_connection *c, mg_http_message *hm);
  void send_js_block_(mg_connection *c);
#endif
#ifdef USE_WEBKEYPAD_PRIVATE_NETWORK_ACCESS
  void handle_pna_cors_request_(mg_connection *c);
#endif
  void handle_api_request_(mg_connection *c, mg_http_message *hm);
  void handle_events_request_(mg_connection *c);
  void handle_auth_request_(mg_connection *c, JsonObject doc);
  void handle_alarm_panel_request_(mg_connection *c, JsonObject doc);
  void handle_wifisave_request_(mg_connection *c, JsonObject doc);
  /// Pass key presses to the lambda or the alarm panel component. Returns false when there is neither.
  bool send_keys_(const std::string &keys, int partition);

  /// Reply 200 with a JSON body, encrypted when encryption is on. `json` may point to flash.
  void reply_json_(mg_connection *c, const char *json, size_t len);
  /// Reply 204 when `ok`, otherwise 404.
  static void reply_status_(mg_connection *c, bool ok);

  // ---- Event stream (web_server_events.cpp) ----

  void start_ping_();
  /// Whether `c` is an open event stream that may receive data.
  bool is_listener_(const mg_connection *c) const;
  bool has_listeners_() const;
  bool is_ready_for_listing_() const;
  /// Send an event to all listeners.
  void push_(EventType type, const char *data, size_t len, uint32_t id = 0, uint32_t retry = 0);
  /// First events of a new stream: the server settings and the sorting groups.
  void send_config_events_(mg_connection *c);
  /// Last configuration event, the keypad layout. Starts the initial listing of the entities.
  void send_keypad_config_event_(mg_connection *c);
  void send_config_event_(mg_connection *c, const char *name, const char *data, size_t len, bool encrypt,
                          uint32_t id = 0, uint32_t retry = 0) const;
  JsonText config_json_(unsigned long cid, const char *token) const;
  void on_log_(const char *message, size_t len);

  // ---- Login and encryption (web_server_auth.cpp) ----

  /// HTTP digest authentication. Sends the 401 reply and returns false when the request is not authorized.
  bool check_digest_auth_(mg_connection *c, mg_http_message *hm);
  /// Returns false when the nonce is unknown, or was already used with this count.
  bool use_nonce_(mg_str nonce, mg_str count);

  /// The browser counts its requests, so that a recorded request can't be sent again. This remembers which counts were
  /// received. Parallel requests can arrive in another order.
  struct RequestCounter {
    uint32_t last_count;  // highest count received, 0: none yet
    uint32_t seen;        // bit n: (last_count - n) was received
    /// Whether this count was not received before. Also false when it is too old to know.
    bool is_new(uint32_t count) const;
    void add(uint32_t count);
  };

  /// A random number given to a browser for its login.
  struct Nonce : RequestCounter {
    uint8_t value[8];  // sent as 16 hex digits; all zero: this entry is free
  };

  /// An open event stream. Encrypted requests refer to it to protect against replayed messages.
  struct Session : RequestCounter {
    unsigned long id;  // connection id
    char token[25];    // 16 random bytes in base64
  };
  Session &create_session_(unsigned long id);
  Session *find_session_(unsigned long id);
  void remove_session_(unsigned long id);

#ifdef USE_WEBKEYPAD_ENCRYPTION
  /// Encrypt `len` bytes at `data`, which may point to flash, into a {"iv", "data", "hash"} JSON object.
  std::string encrypt_(const char *data, size_t len) const;
  /// The same, straight into the send buffer of a connection. Returns false when there is not enough memory.
  bool send_encrypted_(mg_connection *c, const char *data, size_t len) const;
  /// Encrypt and pass the result to `write(const char *, size_t)` in small pieces.
  template<typename F> void encrypt_to_(const char *data, size_t len, F &&write) const;
  /// Check and decrypt a message made by the page. Returns false when it is not authentic.
  bool decrypt_(JsonObject doc, std::string &out);
#endif

  // ---- Firmware upload (web_server_ota.cpp) ----

#ifdef USE_WEBKEYPAD_OTA
  void handle_ota_event_(mg_connection *c, int ev, void *ev_data);
  bool ota_begin_();
  bool ota_write_(uint8_t *data, size_t len);
  bool ota_end_();
  /// Free the resources of an unfinished upload.
  void ota_abort_();
  /// Log an error and show it on the page.
  void ota_error_(const char *message, int code);

  struct {
    size_t expected{0};
    size_t received{0};
    std::string filename;
    bool failed{false};
    uint32_t last_progress{0};
  } ota_;
  ota::OTABackendPtr ota_backend_{nullptr};
#endif

  struct SortingEntry {
    EntityBase *entity;
    float weight;
    uint32_t group_id;
  };
  struct SortingGroup {
    uint32_t id;
    const char *name;
    float weight;
  };

  mg_mgr mgr_{};
  ListEntitiesIterator entities_iterator_;
  Credentials credentials_;
  KeyService key_service_;
  StaticVector<SortingEntry, WEBKEYPAD_SORTING_ENTRIES> sorting_entries_;
  StaticVector<SortingGroup, WEBKEYPAD_SORTING_GROUPS> sorting_groups_;
  // Short. A vector needs far less heap than a std::map, which allocates every element separately.
  std::vector<Session> sessions_;
  std::array<Nonce, 8> nonces_{};  // last used first
  HighFrequencyLoopRequester high_frequency_loop_;
  uint32_t last_transfer_{0};
  uint32_t last_listen_attempt_{0};
  uint16_t port_{80};
  uint8_t partitions_{1};
  bool show_keypad_{true};
  bool include_internal_{false};
  bool allow_ota_{false};
  bool expose_log_{false};
  bool started_{false};
};

#ifdef USE_WEBKEYPAD_ENCRYPTION
/// Length of a text of `len` bytes after encryption.
size_t encrypted_size(size_t len);
#endif

/// Refuses requests that a page of another website makes. Sends the 403 reply and returns false in that case.
bool check_origin(mg_connection *c, mg_http_message *hm);

}  // namespace web_keypad
}  // namespace esphome
