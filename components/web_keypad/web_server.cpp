#include "web_server.h"

#include <cinttypes>
#include <cstring>

#include "esphome/components/network/util.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/progmem.h"

#if ESPHOME_VERSION_CODE < VERSION_CODE(2026, 10, 0)
#include "esphome/core/controller_registry.h"
#endif
#ifdef USE_LOGGER
#include "esphome/components/logger/logger.h"
#endif
#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif
#ifdef USE_DSC_PANEL
#include "esphome/components/dsc_alarm_panel/dscAlarm.h"
#endif
#ifdef USE_VISTA_PANEL
#include "esphome/components/vista_alarm_panel/vistaalarm.h"
#endif
#ifdef USE_ESP32
#include <esp_heap_caps.h>
#include <esp_system.h>
#endif

namespace esphome {
namespace web_keypad {

static const char *const TAG = "web_keypad";

static constexpr uint32_t PING_INTERVAL_MS = 10000;
/// Reconnect delay the browser uses after losing the event stream, or when it got none because all are taken.
static constexpr uint32_t EVENT_RETRY_MS = 20000;
#ifdef MG_MAX_CONNECTIONS
/// Event streams at the same time. One connection stays free, so that the open pages can always send commands.
/// The ESP32 has no fixed number of connections, so MG_MAX_CONNECTIONS does not exist there.
static constexpr int MAX_EVENT_STREAMS = MG_MAX_CONNECTIONS > 1 ? MG_MAX_CONNECTIONS - 1 : 1;
#endif
/// An event stream with this much unsent data is considered dead.
static constexpr size_t MAX_UNSENT_BYTES = 10000;

/// Per connection state, kept in the user data area of the mongoose connection. Starts zeroed.
struct ConnectionState {
  uint32_t js_offset;          // next byte of the script to send
  uint16_t last_used;          // lower half of millis() when the connection was last busy
  bool keypad_config_pending;  // event stream that is still waiting for the keypad layout
};
static_assert(sizeof(ConnectionState) <= MG_DATA_SIZE, "mongoose user data area is too small");

static ConnectionState &connection_state(mg_connection *c) { return *reinterpret_cast<ConnectionState *>(c->data); }

static const char *event_name(EventType type) {
  switch (type) {
    case EventType::STATE:
      return "state";
    case EventType::LOG:
      return "log";
    case EventType::OTA:
      return "ota";
    default:
      return "ping";
  }
}

static void log_heap() {
#ifdef USE_ESP32
  ESP_LOGD(TAG, "Heap: free %" PRIu32 ", minimum free %" PRIu32 ", largest block %u", esp_get_free_heap_size(),
           esp_get_minimum_free_heap_size(), (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Sending helpers
//
// mg_send() reserves the space for a block at once and can read from flash on the ESP8266. mg_printf() can do neither:
// it adds one character at a time and copies the whole buffer whenever it has grown by MG_IO_SIZE.
// ---------------------------------------------------------------------------------------------------------------------

static bool send_data(mg_connection *c, const void *data, size_t len) { return len == 0 || mg_send(c, data, len); }

static bool send_flash(mg_connection *c, ProgmemStr text) {
  const char *ptr = reinterpret_cast<const char *>(text);
#ifdef USE_ESP8266
  return send_data(c, ptr, strlen_P(ptr));
#else
  return send_data(c, ptr, strlen(ptr));
#endif
}

/// Send a status line with headers, followed by the common headers and the empty line.
static void send_headers(mg_connection *c, ProgmemStr headers, size_t content_length) {
  char buf[40];
  int len = ESPHOME_snprintf_P(buf, sizeof(buf), ESPHOME_PSTR("Content-Length: %u\r\n\r\n"), (unsigned) content_length);
  send_flash(c, headers);
#if WEB_KEYPAD_IDLE_TIMEOUT_MS > 0
  // Announce 3/5 of the real time: a browser that respects it stops using the connection before we close it, so that a
  // command is not sent on a connection that is just being closed.
  char keep_alive[36];
  int keep_alive_len = ESPHOME_snprintf_P(keep_alive, sizeof(keep_alive), ESPHOME_PSTR("Keep-Alive: timeout=%u\r\n"),
                                          (unsigned) (WEB_KEYPAD_IDLE_TIMEOUT_MS * 3 / 5000));
  send_data(c, keep_alive, keep_alive_len);
#endif
  send_data(c, buf, len);
}

/// Send one server-sent event. `data` may point to flash. The id and retry fields are left out when `retry` is 0.
static void send_event(mg_connection *c, const char *name, const char *data, size_t len, uint32_t id = 0,
                       uint32_t retry = 0) {
  char head[80];
  int head_len;
  if (retry != 0) {
    head_len = ESPHOME_snprintf_P(head, sizeof(head),
                                  ESPHOME_PSTR("id: %" PRIu32 "\r\nretry: %" PRIu32 "\r\nevent: %s\r\ndata: "), id,
                                  retry, name);
  } else {
    head_len = ESPHOME_snprintf_P(head, sizeof(head), ESPHOME_PSTR("event: %s\r\ndata: "), name);
  }
  if (!send_data(c, head, head_len) || !send_data(c, data, len) || !send_flash(c, ESPHOME_F("\r\n\r\n"))) {
    // Out of memory. A partial event would corrupt the stream; the browser reconnects by itself.
    c->is_closing = 1;
  }
}

// ---------------------------------------------------------------------------------------------------------------------
// Configuration and component functions
// ---------------------------------------------------------------------------------------------------------------------

void WebServer::add_entity_config(EntityBase *entity, float weight, uint64_t group) {
  this->sorting_entries_.push_back({entity, weight, group});
}

void WebServer::add_sorting_group(uint64_t group_id, const char *group_name, float weight) {
  this->sorting_groups_.push_back({group_id, group_name, weight});
}

float WebServer::get_setup_priority() const { return setup_priority::WIFI - 1.0f; }

void WebServer::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Web Keypad:\n"
                "  Port: %u",
                this->port_);
}

void WebServer::setup() {
#if ESPHOME_VERSION_CODE < VERSION_CODE(2026, 10, 0)
  // Newer releases register the controller in the generated code, see __init__.py.
  ControllerRegistry::register_controller(this);
#endif

  mg_log_set(MG_LL_ERROR);
  mg_mgr_init(&this->mgr_);

#ifdef USE_LOGGER
  if (this->expose_log_ && logger::global_logger != nullptr) {
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2027, 1, 0)
    logger::global_logger->add_log_callback([this](uint8_t level, const char *tag, const char *message,
                                                   size_t message_len) { this->on_log_(message, message_len); });
#else
    logger::global_logger->add_log_callback(
        this, [](void *self, uint8_t level, const char *tag, const char *message, size_t message_len) {
          static_cast<WebServer *>(self)->on_log_(message, message_len);
        });
#endif
  }
#endif

  // Keeps the event streams alive and detects the dead ones.
  this->set_interval(PING_INTERVAL_MS,
                     [this]() { this->push_(EventType::PING, "", 0, millis(), EVENT_RETRY_MS); });
}

void WebServer::loop() {
  if (!this->entities_iterator_.completed() && this->is_ready_for_listing_()) {
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 8, 1)
    this->entities_iterator_.try_advance(1);
#else
    this->entities_iterator_.advance();
#endif
  }

  if (!this->started_) {
    // Start listening once there is a network: a connection, or our own access point.
    bool has_network = network::is_connected();
#if defined(USE_WIFI) && !defined(USE_CAPTIVE_PORTAL)
    has_network = has_network || wifi::global_wifi_component->is_ap_active();
#endif
    if (has_network) {
      char addr[30];
      snprintf(addr, sizeof(addr), "http://0.0.0.0:%u", this->port_);
      if (mg_http_listen(&this->mgr_, addr, &WebServer::event_handler, this) == nullptr)
        ESP_LOGE(TAG, "Cannot listen on port %u", this->port_);
      this->started_ = true;
    }
  }

  mg_mgr_poll(&this->mgr_, 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Connection events
// ---------------------------------------------------------------------------------------------------------------------

void WebServer::event_handler(mg_connection *c, int ev, void *ev_data) {
  auto *self = static_cast<WebServer *>(c->fn_data);
  if (self == nullptr)
    return;

#ifdef USE_WEBKEYPAD_OTA
  // An upload takes over its connection, from the request headers on.
  if (!c->is_sending)
    self->handle_ota_event_(c, ev, ev_data);
#endif

  switch (ev) {
    case MG_EV_POLL:
      self->on_poll_(c);
      break;
    case MG_EV_ACCEPT:
      connection_state(c).last_used = static_cast<uint16_t>(millis());
      ESP_LOGD(TAG, "Connection %lu accepted", c->id);
      log_heap();
      break;
    case MG_EV_HTTP_MSG:
      if (!c->is_ota)
        self->on_http_message_(c, static_cast<mg_http_message *>(ev_data));
      break;
    case MG_EV_CLOSE:
      ESP_LOGD(TAG, "Connection %lu closed", c->id);
      self->remove_session_(c->id);
      log_heap();
      break;
    default:
      break;
  }
}

#if WEB_KEYPAD_IDLE_TIMEOUT_MS > 0
/// Whether the connection is between two requests, or has not sent its first one yet.
static bool connection_is_idle(const mg_connection *c) {
  return !c->is_event && !c->is_ota && !c->is_sending && !c->is_resp && c->recv.len == 0 && c->send.len == 0;
}
#endif

/// Called for every connection in each loop: continues pending transfers, closes idle connections and frees memory.
void WebServer::on_poll_(mg_connection *c) {
#ifdef USE_WEBKEYPAD_JS_INCLUDE
  if (c->is_sending)
    this->send_js_block_(c);
#endif
  // Wait until the first events have left, so that the send buffer never has to hold everything at once.
  if (c->is_event && c->send.len == 0 && connection_state(c).keypad_config_pending) {
    connection_state(c).keypad_config_pending = false;
    this->send_keypad_config_event_(c);
  }

  if (!c->is_accepted)
    return;
  // Shrink buffers that grew for a large transfer. An event stream keeps a small send buffer because it is about to
  // send again, other connections a small receive buffer for the next request.
  if (c->recv.len == 0 && c->recv.size > MG_IO_SIZE && !c->is_ota)
    mg_iobuf_resize(&c->recv, c->is_event ? 0 : MG_IO_SIZE);
  if (c->send.len == 0 && c->send.size > MG_IO_SIZE)
    mg_iobuf_resize(&c->send, c->is_event ? MG_IO_SIZE : 0);

#if WEB_KEYPAD_IDLE_TIMEOUT_MS > 0
  const auto now = static_cast<uint16_t>(millis());
  if (!connection_is_idle(c)) {
    connection_state(c).last_used = now;
  } else if (static_cast<uint16_t>(now - connection_state(c).last_used) >= WEB_KEYPAD_IDLE_TIMEOUT_MS) {
    c->is_closing = 1;
  }
#endif
}

void WebServer::on_http_message_(mg_connection *c, mg_http_message *hm) {
  // With encryption the password never leaves the browser: the payloads are encrypted instead.
  if (this->credentials_.has_password() && !this->credentials_.crypt &&
      !check_digest_auth(c, hm, this->credentials_))
    return;

  if (mg_match(hm->uri, mg_str("/events"), nullptr)) {
    this->handle_events_request_(c);
    return;
  }
  if (mg_match(hm->uri, mg_str("/"), nullptr)) {
    this->handle_index_request_(c);
    return;
  }
#ifdef USE_WEBKEYPAD_CSS_INCLUDE
  if (mg_match(hm->uri, mg_str("/0.css"), nullptr)) {
    this->handle_css_request_(c);
    return;
  }
#endif
#ifdef USE_WEBKEYPAD_JS_INCLUDE
  if (mg_match(hm->uri, mg_str("/0.js"), nullptr)) {
    this->handle_js_request_(c);
    return;
  }
#endif
#ifdef USE_WEBKEYPAD_PRIVATE_NETWORK_ACCESS
  if (mg_strcasecmp(hm->method, mg_str("OPTIONS")) == 0 &&
      mg_http_get_header(hm, "Access-Control-Request-Private-Network") != nullptr) {
    this->handle_pna_cors_request_(c);
    return;
  }
#endif
  this->handle_api_request_(c, hm);
}

// ---------------------------------------------------------------------------------------------------------------------
// Static resources
// ---------------------------------------------------------------------------------------------------------------------

#ifdef MG_MAX_CONNECTIONS
/// Whether as many pages as possible have an event stream.
static bool all_streams_taken(const mg_connection *conns) {
  int streams = 0;
  for (const mg_connection *c = conns; c != nullptr; c = c->next) {
    if (c->is_event && !c->is_closing)
      streams++;
  }
  return streams >= MAX_EVENT_STREAMS;
}

/// Sent instead of the page when there is no event stream left for it. It opens the real page as soon as there is one.
/// A page that is being reloaded gets this too, because the browser only closes the old stream once it has an answer.
/// That is why the first try comes quickly, and the text is not shown before it has failed.
static void send_too_many_pages(mg_connection *c) {
  const ProgmemStr page = ESPHOME_F(
      "<!DOCTYPE html><html><head><meta charset=UTF-8><meta name=viewport content=\"width=device-width\">"
      "<title>Too many open pages</title></head><body style=\"font-family:sans-serif;margin:2em\">"
      "<div id=m hidden><h2>Too many open pages</h2><p>This device cannot serve another page right now. Close the "
      "keypad in another tab or on another device. It then opens here by itself.</p></div><script>"
      "function t(){fetch(location.origin+'/',{cache:'no-store'}).then(r=>r.ok?location.reload():f(),f)}"
      "function f(){m.hidden=false;setTimeout(t,5000)}"
      "setTimeout(t,300)</script></body></html>");
#ifdef USE_ESP8266
  const size_t len = strlen_P(reinterpret_cast<const char *>(page));
#else
  const size_t len = strlen(reinterpret_cast<const char *>(page));
#endif
  send_headers(c,
               ESPHOME_F("HTTP/1.1 503 Service Unavailable\r\n"
                         "Content-Type: text/html\r\n"
                         "Cache-Control: no-store\r\n"
                         "Connection: close\r\n"),
               len);
  send_flash(c, page);
  c->is_draining = 1;  // leave the connection to the open pages
}
#endif

void WebServer::handle_index_request_(mg_connection *c) {
#ifdef MG_MAX_CONNECTIONS
  if (all_streams_taken(this->mgr_.conns)) {
    send_too_many_pages(c);
    return;
  }
#endif
  send_headers(c,
               ESPHOME_F("HTTP/1.1 200 OK\r\n"
                         "Content-Type: text/html\r\n"
                         "Access-Control-Allow-Origin: *\r\n"),
               ESPHOME_WEBKEYPAD_INDEX_HTML_SIZE);
  send_data(c, ESPHOME_WEBKEYPAD_INDEX_HTML, ESPHOME_WEBKEYPAD_INDEX_HTML_SIZE);
  c->is_resp = 0;  // tells mongoose that the response is complete
}

#ifdef USE_WEBKEYPAD_CSS_INCLUDE
void WebServer::handle_css_request_(mg_connection *c) {
  send_headers(c,
               ESPHOME_F("HTTP/1.1 200 OK\r\n"
                         "Content-Type: text/css; charset=utf-8\r\n"
                         "Content-Encoding: gzip\r\n"
                         "Access-Control-Allow-Origin: *\r\n"),
               ESPHOME_WEBKEYPAD_CSS_INCLUDE_SIZE);
  send_data(c, ESPHOME_WEBKEYPAD_CSS_INCLUDE, ESPHOME_WEBKEYPAD_CSS_INCLUDE_SIZE);
  c->is_resp = 0;
}
#endif

#ifdef USE_WEBKEYPAD_JS_INCLUDE
void WebServer::handle_js_request_(mg_connection *c) {
  send_headers(c,
               ESPHOME_F("HTTP/1.1 200 OK\r\n"
                         "Content-Type: text/javascript; charset=utf-8\r\n"
                         "Content-Encoding: gzip\r\n"
                         "Access-Control-Allow-Origin: *\r\n"),
               ESPHOME_WEBKEYPAD_JS_INCLUDE_SIZE);
  connection_state(c).js_offset = 0;
  c->is_sending = 1;
  this->send_js_block_(c);
}

/// The script is large, so it is sent in blocks of 1 kB, one per loop, instead of buffering all of it.
void WebServer::send_js_block_(mg_connection *c) {
  static constexpr size_t BLOCK_SIZE = 1024;
  uint32_t &offset = connection_state(c).js_offset;
  const size_t len = std::min<size_t>(BLOCK_SIZE, ESPHOME_WEBKEYPAD_JS_INCLUDE_SIZE - offset);

  // Wait while a previous block is still in the buffer.
  if (c->send.len < len && send_data(c, ESPHOME_WEBKEYPAD_JS_INCLUDE + offset, len))
    offset += len;

  if (offset >= ESPHOME_WEBKEYPAD_JS_INCLUDE_SIZE) {
    c->is_sending = 0;
    c->is_resp = 0;
  }
}
#endif

#ifdef USE_WEBKEYPAD_PRIVATE_NETWORK_ACCESS
/// Lets a page from a public site access this device, see https://wicg.github.io/private-network-access/
void WebServer::handle_pna_cors_request_(mg_connection *c) {
  char mac[MAC_ADDRESS_PRETTY_BUFFER_SIZE];
  get_mac_address_pretty_into_buffer(mac);
  send_flash(c, ESPHOME_F("HTTP/1.1 200 OK\r\n"
                          "Access-Control-Allow-Private-Network:true\r\n"
                          "Private-Network-Access-Name:"));
  send_data(c, App.get_name().c_str(), App.get_name().size());
  send_flash(c, ESPHOME_F("\r\nPrivate-Network-Access-ID:"));
  send_data(c, mac, strlen(mac));
  send_headers(c, ESPHOME_F("\r\n"), 0);
  c->is_resp = 0;
}
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------------------------------------------------

/// Decode a percent encoded string in place.
static void percent_decode(char *str) {
  char *dst = str;
  for (const char *src = str; *src != '\0'; src++) {
    if (*src == '+') {
      *dst++ = ' ';
    } else if (*src == '%' && isxdigit(src[1]) && isxdigit(src[2])) {
      const char hex[] = {src[1], src[2], '\0'};
      *dst++ = static_cast<char>(strtol(hex, nullptr, 16));
      src += 2;
    } else {
      *dst++ = *src;
    }
  }
  *dst = '\0';
}

/// Add the name=value pairs of a query string to `doc`. Modifies `query`.
static void parse_query(char *query, JsonObject doc) {
  static constexpr int MAX_PARAMS = 15;
  for (int i = 0; i < MAX_PARAMS && query != nullptr && *query != '\0'; i++) {
    char *next = strchr(query, '&');
    if (next != nullptr)
      *next++ = '\0';
    char *value = strchr(query, '=');
    if (value != nullptr) {
      *value++ = '\0';
      percent_decode(value);
    }
    percent_decode(query);
    // ArduinoJson copies a char *
    doc[query] = value != nullptr ? value : const_cast<char *>("");
    query = next;
  }
}

/// Convert a request for /<domain>/<object id>[/<action>] to the JSON form used by /api.
static void parse_url(mg_http_message *hm, JsonObject doc) {
  const mg_str params = hm->query.len > 0 ? hm->query : hm->body;
  std::string query(params.buf, params.len);
  parse_query(query.data(), doc);

  // Set after the parameters, which therefore cannot override these.
  doc[ESPHOME_F("method")] = JsonString(hm->method.buf, hm->method.len);

  // Captures of mg_match(), plus the empty entry that ends the list. "*" does not match a slash, "#" does.
  mg_str parts[3];
  mg_str oid_and_action[3];
  if (mg_match(hm->uri, mg_str("/*/#"), parts)) {
    doc[ESPHOME_F("domain")] = JsonString(parts[0].buf, parts[0].len);
    if (mg_match(parts[1], mg_str("*/#"), oid_and_action)) {
      doc[ESPHOME_F("oid")] = JsonString(oid_and_action[0].buf, oid_and_action[0].len);
      doc[ESPHOME_F("action")] = JsonString(oid_and_action[1].buf, oid_and_action[1].len);
    } else {
      doc[ESPHOME_F("oid")] = JsonString(parts[1].buf, parts[1].len);
    }
  }
}

void WebServer::handle_api_request_(mg_connection *c, mg_http_message *hm) {
  const bool is_api = mg_match(hm->uri, mg_str("/api"), nullptr);
  JsonDocument doc;
  if (is_api)
    doc = json::parse_json(reinterpret_cast<const uint8_t *>(hm->body.buf), hm->body.len);

#ifdef USE_WEBKEYPAD_ENCRYPTION
  if (this->credentials_.crypt) {
    // Being able to encrypt is what proves that the sender knows the password. Without it nothing is accepted:
    // no plain JSON, and none of the /<domain>/<object id> URLs, which are always plain.
    std::string text;
    if (!is_api || !this->decrypt_(doc.as<JsonObject>(), text)) {
      mg_http_reply(c, 403, "", "");
      return;
    }
    doc = json::parse_json(text);
    this->handle_request_(c, doc.as<JsonObject>());
    return;
  }
#endif

  if (!is_api)
    parse_url(hm, doc.to<JsonObject>());
  this->handle_request_(c, doc.as<JsonObject>());
}

void WebServer::reply_status_(mg_connection *c, bool ok) {
  if (ok) {
    send_flash(c, ESPHOME_F("HTTP/1.1 204 No Content\r\n"
                            "Access-Control-Allow-Origin: *\r\n\r\n"));
    c->is_resp = 0;
  } else {
    mg_http_reply(c, 404, "", "");
  }
}

void WebServer::reply_json_(mg_connection *c, const char *json, size_t len) {
#ifdef USE_WEBKEYPAD_ENCRYPTION
  std::string encrypted;
  if (this->credentials_.crypt) {
    if (c->is_authenticated) {
      // This is an event stream, it does not take requests.
      reply_status_(c, false);
      return;
    }
    encrypted = this->encrypt_(json, len);
    json = encrypted.data();
    len = encrypted.size();
  }
#endif
  send_headers(c,
               ESPHOME_F("HTTP/1.1 200 OK\r\n"
                         "Content-Type: application/json\r\n"
                         "Access-Control-Allow-Origin: *\r\n"),
               len);
  send_data(c, json, len);
  c->is_resp = 0;
}

/// Sent by the page once it has decrypted the first event: unlocks its event stream.
void WebServer::handle_auth_request_(mg_connection *c, JsonObject doc) {
  const JsonVariant cid = doc[ESPHOME_F("cid")];
  if (doc[ESPHOME_F("action")] != ESPHOME_F("set") || cid.isNull()) {
    reply_status_(c, false);
    return;
  }
  const auto id = cid.as<unsigned long>();
  for (mg_connection *stream = this->mgr_.conns; stream != nullptr; stream = stream->next) {
    if (stream->id == id) {
      stream->is_authenticated = 1;
      this->entities_iterator_.begin(this->include_internal_);
      ESP_LOGD(TAG, "Connection %lu authenticated", id);
      break;
    }
  }
  reply_status_(c, true);
}

void WebServer::handle_alarm_panel_request_(mg_connection *c, JsonObject doc) {
  const JsonVariant action = doc[ESPHOME_F("action")];
#ifdef USE_WEBKEYPAD_CONFIG_INCLUDE
  if (action == ESPHOME_F("getconfig") && doc[ESPHOME_F("method")] == ESPHOME_F("GET")) {
    this->reply_json_(c, reinterpret_cast<const char *>(ESPHOME_WEBKEYPAD_CONFIG_INCLUDE),
                      ESPHOME_WEBKEYPAD_CONFIG_INCLUDE_SIZE);
    return;
  }
#endif

  const JsonVariant keys = doc[ESPHOME_F("keys")];
  if (action != ESPHOME_F("set") || keys.isNull()) {
    reply_status_(c, false);
    return;
  }
  const JsonVariant partition = doc[ESPHOME_F("partition")];
  reply_status_(c, this->send_keys_(keys.as<std::string>(), partition.isNull() ? 1 : partition.as<int>()));
}

bool WebServer::send_keys_(const std::string &keys, int partition) {
  if (this->key_service_) {
    this->key_service_(keys, partition);
    return true;
  }
#if defined(USE_DSC_PANEL) || defined(USE_VISTA_PANEL)
  if (alarm_panel::alarmPanelPtr != nullptr) {
    alarm_panel::alarmPanelPtr->alarm_keypress_partition(keys, partition);
    return true;
  }
#endif
  return false;
}

/// Store new WiFi credentials.
void WebServer::handle_wifisave_request_(mg_connection *c, JsonObject doc) {
#ifdef USE_WIFI
  const auto ssid = doc[ESPHOME_F("ssid")].as<std::string>();
  const auto psk = doc[ESPHOME_F("psk")].as<std::string>();
  if (!doc[ESPHOME_F("ssid")].isNull() && !ssid.empty()) {
    ESP_LOGI(TAG,
             "Requested WiFi Settings Change:\n"
             "  SSID='%s'\n"
             "  Password=" LOG_SECRET("'%s'"),
             ssid.c_str(), psk.c_str());
    wifi::global_wifi_component->save_wifi_sta(ssid, doc[ESPHOME_F("psk")].isNull() ? std::string() : psk);
    reply_status_(c, true);
    return;
  }
#endif
  reply_status_(c, false);
}

// ---------------------------------------------------------------------------------------------------------------------
// Event stream
// ---------------------------------------------------------------------------------------------------------------------

void WebServer::handle_events_request_(mg_connection *c) {
  c->pfn = nullptr;  // no more HTTP requests on this connection
  send_flash(c, ESPHOME_F("HTTP/1.1 200 OK\r\n"
                          "Content-Type: text/event-stream\r\n"
                          "Cache-Control: no-cache\r\n"
                          "Connection: keep-alive\r\n"
                          "Access-Control-Allow-Origin: *\r\n\r\n"));
#ifdef MG_MAX_CONNECTIONS
  if (all_streams_taken(this->mgr_.conns)) {
    // The page was sent before the last stream was taken, or it lost its stream to another page. An error status would
    // make the browser give up. This way it tries again, and gets a stream once there is one.
    char retry[24];
    const int len =
        ESPHOME_snprintf_P(retry, sizeof(retry), ESPHOME_PSTR("retry: %" PRIu32 "\r\n\r\n"), EVENT_RETRY_MS);
    send_data(c, retry, len);
    c->is_draining = 1;
    ESP_LOGW(TAG, "Too many open pages: no live data for connection %lu", c->id);
    return;
  }
#endif
  c->is_event = 1;
  this->send_config_events_(c);
  connection_state(c).keypad_config_pending = true;  // continued in on_poll_()
}

/// Send one of the events that a page needs to get started. Unlike push_(), this also works before the page has
/// authenticated. `data` may point to flash.
void WebServer::send_config_event_(mg_connection *c, const char *name, const char *data, size_t len, bool encrypt,
                                   uint32_t id, uint32_t retry) const {
#ifdef USE_WEBKEYPAD_ENCRYPTION
  if (encrypt && this->credentials_.crypt) {
    const std::string encrypted = this->encrypt_(data, len);
    send_event(c, name, encrypted.data(), encrypted.size(), id, retry);
    return;
  }
#endif
  send_event(c, name, data, len, id, retry);
}

/// General settings, for the first event.
JsonText WebServer::config_json_(unsigned long cid, const char *token) const {
  char comment[Application::ESPHOME_COMMENT_SIZE_MAX];
  App.get_comment_string(comment);

  json::JsonBuilder builder;
  JsonObject root = builder.root();
  root[ESPHOME_F("title")] = App.get_friendly_name().empty() ? App.get_name() : App.get_friendly_name();
  root[ESPHOME_F("comment")] = static_cast<const char *>(comment);
  root[ESPHOME_F("ota")] = this->allow_ota_;
  root[ESPHOME_F("log")] = this->expose_log_;
  root[ESPHOME_F("lang")] = "en";
  root[ESPHOME_F("partitions")] = this->partitions_;
  root[ESPHOME_F("keypad")] = this->show_keypad_;
  root[ESPHOME_F("crypt")] = this->credentials_.crypt;
  root[ESPHOME_F("cid")] = cid;
  root[ESPHOME_F("token")] = token;
  return builder.serialize();
}

static JsonText sorting_group_json(const char *name, float weight) {
  json::JsonBuilder builder;
  JsonObject root = builder.root();
  root[ESPHOME_F("name")] = name;
  root[ESPHOME_F("sorting_weight")] = weight;
  return builder.serialize();
}

#ifdef USE_ESP8266
// These events hold nothing secret, and the ESP8266 has too little memory to encrypt a large keypad layout.
static constexpr bool ENCRYPT_LAYOUT = false;
#else
static constexpr bool ENCRYPT_LAYOUT = true;
#endif

void WebServer::send_config_events_(mg_connection *c) {
  const Session &session = this->create_session_(c->id);
  const JsonText config = this->config_json_(c->id, session.token);
  this->send_config_event_(c, "ping", config.data(), config.size(), true, millis(), EVENT_RETRY_MS);

  for (const auto &group : this->sorting_groups_) {
    const JsonText json = sorting_group_json(group.name, group.weight);
    this->send_config_event_(c, "sorting_group", json.data(), json.size(), ENCRYPT_LAYOUT);
  }
}

void WebServer::send_keypad_config_event_(mg_connection *c) {
#ifdef USE_WEBKEYPAD_CONFIG_INCLUDE
  this->send_config_event_(c, "key_config", reinterpret_cast<const char *>(ESPHOME_WEBKEYPAD_CONFIG_INCLUDE),
                           ESPHOME_WEBKEYPAD_CONFIG_INCLUDE_SIZE, ENCRYPT_LAYOUT);
#endif
  // With encryption the page has to authenticate first, see handle_auth_request_().
  if (!this->credentials_.crypt)
    this->entities_iterator_.begin(this->include_internal_);
}

bool WebServer::is_listener_(const mg_connection *c) const {
  return c->is_event && !c->is_closing && (!this->credentials_.crypt || c->is_authenticated);
}

bool WebServer::has_listeners_() const {
  for (const mg_connection *c = this->mgr_.conns; c != nullptr; c = c->next) {
    if (this->is_listener_(c))
      return true;
  }
  return false;
}

/// Whether to list the next entity: only when the previous one has left, so that a long list doesn't pile up in the
/// send buffer. One idle stream is enough, otherwise a page that no longer responds would hold up the others.
bool WebServer::is_ready_for_listing_() const {
  bool has_listeners = false;
  for (const mg_connection *c = this->mgr_.conns; c != nullptr; c = c->next) {
    if (!this->is_listener_(c))
      continue;
    if (c->send.len == 0)
      return true;
    has_listeners = true;
  }
  return !has_listeners;
}

void WebServer::push_(EventType type, const char *data, size_t len, uint32_t id, uint32_t retry) {
  if (!this->has_listeners_())
    return;

#ifdef USE_WEBKEYPAD_ENCRYPTION
  std::string encrypted;
  if (this->credentials_.crypt && len > 0) {
    encrypted = this->encrypt_(data, len);
    data = encrypted.data();
    len = encrypted.size();
  }
#endif

  for (mg_connection *c = this->mgr_.conns; c != nullptr; c = c->next) {
    if (!this->is_listener_(c))
      continue;
    send_event(c, event_name(type), data, len, id, retry);
    if (c->send.len > MAX_UNSENT_BYTES) {
      // Mark it before logging: the log line is itself sent to all listeners.
      c->is_closing = 1;
      ESP_LOGD(TAG, "Event stream %lu does not respond, closing it", c->id);
    }
  }
}

void WebServer::on_log_(const char *message, size_t len) {
  if (!this->has_listeners_())
    return;

  std::string escaped;
  escaped.reserve(len + 16);
  for (const char *p = message; *p != '\0'; p++) {
    char escape = 0;
    switch (*p) {
      case '"':
      case '/':
      case '\\':
        escape = *p;
        break;
      case '\b':
        escape = 'b';
        break;
      case '\f':
        escape = 'f';
        break;
      case '\n':
        escape = 'n';
        break;
      case '\r':
        escape = 'r';
        break;
      case '\t':
        escape = 't';
        break;
      default:
        break;
    }
    if (escape != 0) {
      escaped += '\\';
      escaped += escape;
    } else {
      escaped += *p;
    }
  }
  this->push_(EventType::LOG, escaped.data(), escaped.size());
}

// ---------------------------------------------------------------------------------------------------------------------
// Entity callbacks
// ---------------------------------------------------------------------------------------------------------------------

#define ENTITY_TYPE_(type, singular, plural, count, upper)
#define ENTITY_CONTROLLER_TYPE_(type, singular, plural, count, upper, callback) \
  void WebServer::on_##callback(type *obj) { \
    if (this->include_internal_ || !obj->is_internal()) \
      this->push_entity(obj, DETAIL_STATE); \
  }
#include "esphome/core/entity_types.h"
#undef ENTITY_TYPE_
#undef ENTITY_CONTROLLER_TYPE_

}  // namespace web_keypad
}  // namespace esphome
