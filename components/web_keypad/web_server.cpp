#include "web_server.h"

#include <algorithm>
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

/// Time between two attempts to open the port.
static constexpr uint32_t LISTEN_RETRY_MS = 10000;
/// The main loop runs without pauses until a transfer has been still for this long.
static constexpr uint32_t TRANSFER_PAUSE_MS = 500;

static void log_heap() {
#ifdef USE_ESP32
  ESP_LOGD(TAG, "Heap: free %" PRIu32 ", minimum free %" PRIu32 ", largest block %u", esp_get_free_heap_size(),
           esp_get_minimum_free_heap_size(), (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
#endif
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

  this->start_ping_();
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
    if (has_network && (this->last_listen_attempt_ == 0 || millis() - this->last_listen_attempt_ >= LISTEN_RETRY_MS)) {
      this->last_listen_attempt_ = std::max<uint32_t>(millis(), 1);  // 0 means never
      char addr[30];
      snprintf(addr, sizeof(addr), "http://0.0.0.0:%u", this->port_);
      this->started_ = mg_http_listen(&this->mgr_, addr, &WebServer::event_handler, this) != nullptr;
      if (!this->started_)
        ESP_LOGE(TAG, "Cannot listen on port %u, trying again in %u seconds", this->port_,
                 (unsigned) (LISTEN_RETRY_MS / 1000));
    }
  }

  mg_mgr_poll(&this->mgr_, 0);

  if (millis() - this->last_transfer_ >= TRANSFER_PAUSE_MS)
    this->high_frequency_loop_.stop();
}

/// Called for each block of a large transfer. Only one block is handled per loop, so the usual pause between two loops
/// would be most of the transfer time.
void WebServer::on_transfer_progress_() {
  this->last_transfer_ = millis();
  this->high_frequency_loop_.start();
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
  if (!check_origin(c, hm))
    return;
  // With encryption the password never leaves the browser: the payloads are encrypted instead.
  if (this->credentials_.has_password() && !this->credentials_.crypt && !this->check_digest_auth_(c, hm))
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
    this->handle_css_request_(c, hm);
    return;
  }
#endif
#ifdef USE_WEBKEYPAD_JS_INCLUDE
  if (mg_match(hm->uri, mg_str("/0.js"), nullptr)) {
    this->handle_js_request_(c, hm);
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

/// Headers of a resource that never changes without its URL changing: the index page adds a hash of the content to it.
/// The browser keeps it, so the script only has to be sent again after an update.
[[maybe_unused]] static void send_resource_headers(mg_connection *c, const mg_http_message *hm, ProgmemStr content_type,
                                                   size_t len) {
  send_flash(c, ESPHOME_F("HTTP/1.1 200 OK\r\n"
                          "Content-Encoding: gzip\r\n"
                          "Access-Control-Allow-Origin: *\r\n"));
  send_flash(c, content_type);
  send_headers(c,
               hm->query.len > 0 ? ESPHOME_F("Cache-Control: private, max-age=31536000, immutable\r\n")
                                 : ESPHOME_F("Cache-Control: no-cache\r\n"),
               len);
}

#ifdef MG_MAX_CONNECTIONS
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
                         "Cache-Control: no-cache\r\n"
                         "Access-Control-Allow-Origin: *\r\n"),
               ESPHOME_WEBKEYPAD_INDEX_HTML_SIZE);
  send_data(c, ESPHOME_WEBKEYPAD_INDEX_HTML, ESPHOME_WEBKEYPAD_INDEX_HTML_SIZE);
  c->is_resp = 0;  // tells mongoose that the response is complete
}

#ifdef USE_WEBKEYPAD_CSS_INCLUDE
void WebServer::handle_css_request_(mg_connection *c, mg_http_message *hm) {
  send_resource_headers(c, hm, ESPHOME_F("Content-Type: text/css; charset=utf-8\r\n"),
                        ESPHOME_WEBKEYPAD_CSS_INCLUDE_SIZE);
  send_data(c, ESPHOME_WEBKEYPAD_CSS_INCLUDE, ESPHOME_WEBKEYPAD_CSS_INCLUDE_SIZE);
  c->is_resp = 0;
}
#endif

#ifdef USE_WEBKEYPAD_JS_INCLUDE
void WebServer::handle_js_request_(mg_connection *c, mg_http_message *hm) {
  send_resource_headers(c, hm, ESPHOME_F("Content-Type: text/javascript; charset=utf-8\r\n"),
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
  if (c->send.len < len && send_data(c, ESPHOME_WEBKEYPAD_JS_INCLUDE + offset, len)) {
    offset += len;
    this->on_transfer_progress_();
  }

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

#ifndef USE_WEBKEYPAD_ALLOW_ANY_ORIGIN
/// Whether a request from parse_url() changes nothing.
static bool is_read_request(JsonObject doc) {
  if (doc[ESPHOME_F("domain")] == ESPHOME_F("wifisave"))
    return false;  // has no action
  const JsonVariant action = doc[ESPHOME_F("action")];
  return action.isNull() || action == ESPHOME_F("") || action == ESPHOME_F("get") || action == ESPHOME_F("getconfig");
}
#endif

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

  if (!is_api) {
    parse_url(hm, doc.to<JsonObject>());
#ifndef USE_WEBKEYPAD_ALLOW_ANY_ORIGIN
    if (mg_strcasecmp(hm->method, mg_str("POST")) != 0 && !is_read_request(doc.as<JsonObject>())) {
      // Another website can send these with a simple link or picture, and the browser does not say where they come
      // from.
      mg_http_reply(c, 405, "Allow: POST\r\n", "Commands need a POST request\n");
      return;
    }
#endif
  }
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
  const ProgmemStr headers = ESPHOME_F("HTTP/1.1 200 OK\r\n"
                                       "Content-Type: application/json\r\n"
                                       "Access-Control-Allow-Origin: *\r\n");
#ifdef USE_WEBKEYPAD_ENCRYPTION
  if (this->credentials_.crypt) {
    if (c->is_authenticated) {
      // This is an event stream, it does not take requests.
      reply_status_(c, false);
      return;
    }
    send_headers(c, headers, encrypted_size(len));
    if (!this->send_encrypted_(c, json, len))
      c->is_closing = 1;
    c->is_resp = 0;
    return;
  }
#endif
  send_headers(c, headers, len);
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
