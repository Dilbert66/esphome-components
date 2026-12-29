// The event stream: settings, entity states, log lines and upload progress for the open pages.

#include "web_server.h"

#include <cinttypes>
#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/progmem.h"

namespace esphome {
namespace web_keypad {

static const char *const TAG = "web_keypad.events";

static constexpr uint32_t PING_INTERVAL_MS = 10000;
/// Reconnect delay the browser uses after losing the event stream, or when it got none because all are taken.
static constexpr uint32_t EVENT_RETRY_MS = 20000;
/// An event stream with this much unsent data is considered dead.
static constexpr size_t MAX_UNSENT_BYTES = 10000;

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

/// Keeps the event streams alive and detects the dead ones.
void WebServer::start_ping_() {
  this->set_interval(PING_INTERVAL_MS, [this]() { this->push_(EventType::PING, "", 0, millis(), EVENT_RETRY_MS); });
}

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
    if (!reserve_send(c, event_overhead(retry) + encrypted_size(len)) || !send_event_head(c, name, id, retry) ||
        !this->send_encrypted_(c, data, len) || !send_event_end(c))
      c->is_closing = 1;  // see send_event()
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
#ifdef USE_WEBKEYPAD_LOGIN_INCLUDE
  // First, because the page needs it to make the keys from the login form. Not secret.
  this->send_config_event_(c, "login", reinterpret_cast<const char *>(ESPHOME_WEBKEYPAD_LOGIN_INCLUDE),
                           ESPHOME_WEBKEYPAD_LOGIN_INCLUDE_SIZE, false);
#endif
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

}  // namespace web_keypad
}  // namespace esphome
