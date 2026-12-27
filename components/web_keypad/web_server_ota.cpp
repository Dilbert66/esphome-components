// Firmware upload: a POST to /update with the raw image as body. The page sends the headers x-filename and x-filesize.

#include "web_server.h"

#ifdef USE_WEBKEYPAD_OTA

#include <algorithm>
#include <cinttypes>
#include <cstdlib>

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome {
namespace web_keypad {

static const char *const TAG = "web_keypad.ota";

static constexpr uint32_t PROGRESS_INTERVAL_MS = 1000;
#if MG_ENABLE_SOCKET
static constexpr size_t OTA_BUFFER_SIZE = 4096;
#endif
/// Leaves the page enough time to receive the last messages.
static constexpr uint32_t REBOOT_DELAY_MS = 2000;

/// The image is written block by block as it arrives, because it does not fit in memory. This starts once the request
/// headers are complete (MG_EV_HTTP_HDRS), before mongoose tries to collect the whole body.
void WebServer::handle_ota_event_(mg_connection *c, int ev, void *ev_data) {
  if (!c->is_ota) {
    auto *hm = static_cast<mg_http_message *>(ev_data);
    if (ev != MG_EV_HTTP_HDRS || hm == nullptr || !mg_match(hm->uri, mg_str("/update*"), nullptr))
      return;
    if (!check_origin(c, hm)) {
      c->recv.len = 0;
      c->is_draining = 1;
      return;
    }
    if (this->credentials_.has_password() && !this->check_digest_auth_(c, hm)) {
      c->is_draining = 1;  // mongoose no longer handles requests on this connection, so the retry needs a new one
      return;
    }

    this->ota_abort_();  // a previous upload that was never finished
    const mg_str *filename = mg_http_get_header(hm, "x-filename");
    const mg_str *filesize = mg_http_get_header(hm, "x-filesize");
    this->ota_.filename = filename != nullptr ? std::string(filename->buf, filename->len) : std::string();
    this->ota_.expected =
        filesize != nullptr ? strtoul(std::string(filesize->buf, filesize->len).c_str(), nullptr, 10) : 0;
    if (this->ota_.expected == 0)
      this->ota_.expected = hm->body.len;  // from the Content-Length header
    this->ota_.received = 0;

    c->is_ota = 1;
    c->pfn = nullptr;                         // from now on the received data is ours, not mongoose's
    mg_iobuf_del(&c->recv, 0, hm->head.len);  // leaves the first part of the image
#if MG_ENABLE_SOCKET
    // mongoose reads once per loop with its own sockets (ESP32), as much as fits.
    mg_iobuf_resize(&c->recv, std::max(c->recv.len, OTA_BUFFER_SIZE));
#endif
    this->ota_.failed = !this->ota_begin_();
  }

  if (ev == MG_EV_CLOSE) {
    c->is_ota = 0;
    this->ota_abort_();
    return;
  }

  // After an error the rest of the upload is still read, so that the browser gets to see the reply.
  const size_t len = std::min(c->recv.len, this->ota_.expected - this->ota_.received);
  if (len > 0) {
    if (!this->ota_.failed)
      this->ota_.failed = !this->ota_write_(c->recv.buf, len);
    this->ota_.received += len;
    c->recv.len = 0;
    this->on_transfer_progress_();
  }
  if (this->ota_.received < this->ota_.expected)
    return;

  if (!this->ota_.failed)
    this->ota_.failed = !this->ota_end_();
  if (this->ota_.failed) {
    mg_http_reply(c, 500, "Connection: close\r\n", "Update failed\n");
  } else {
    mg_http_reply(c, 200, "Connection: close\r\n", "%lu ok\n", (unsigned long) this->ota_.received);
  }
  c->is_ota = 0;
  c->is_draining = 1;  // close the connection after sending the reply
}

bool WebServer::ota_begin_() {
  ESP_LOGI(TAG, "Update started: %s, %zu bytes", this->ota_.filename.c_str(), this->ota_.expected);
  char message[100];
  int len =
      ESPHOME_snprintf_P(message, sizeof(message), ESPHOME_PSTR("OTA Update Started: %s"), this->ota_.filename.c_str());
  this->push_(EventType::OTA, message, std::min<size_t>(len, sizeof(message) - 1));

  this->ota_backend_ = ota::make_ota_backend();
  if (!this->ota_backend_) {
    this->ota_error_("Failed to create OTA backend", 0);
    return false;
  }
  const auto error = this->ota_backend_->begin(this->ota_.expected);
  if (error != ota::OTA_RESPONSE_OK) {
    this->ota_error_("OTA begin failed", error);
    this->ota_backend_.reset();
    return false;
  }
  return true;
}

bool WebServer::ota_write_(uint8_t *data, size_t len) {
  const auto error = this->ota_backend_->write(data, len);
  if (error != ota::OTA_RESPONSE_OK) {
    this->ota_error_("OTA write failed", error);
    this->ota_abort_();
    return false;
  }

  const uint32_t now = millis();
  if (now - this->ota_.last_progress > PROGRESS_INTERVAL_MS) {
    this->ota_.last_progress = now;
    char message[100];
    int message_len =
        ESPHOME_snprintf_P(message, sizeof(message), ESPHOME_PSTR("OTA in progress: %zu bytes written of %zu"),
                           this->ota_.received + len, this->ota_.expected);
    ESP_LOGD(TAG, "%s", message);
    this->push_(EventType::OTA, message, message_len);
  }
  return true;
}

bool WebServer::ota_end_() {
  const auto error = this->ota_backend_->end();  // verifies the image
  this->ota_backend_.reset();
  if (error != ota::OTA_RESPONSE_OK) {
    this->ota_error_("OTA end failed", error);
    return false;
  }

  ESP_LOGI(TAG, "Update successful, rebooting");
  static const char MESSAGE[] = "OTA completed";  // the page looks for this text
  this->push_(EventType::OTA, MESSAGE, sizeof(MESSAGE) - 1);
  this->set_timeout(REBOOT_DELAY_MS, []() { App.safe_reboot(); });
  return true;
}

void WebServer::ota_abort_() {
  if (!this->ota_backend_)
    return;
  this->ota_backend_->abort();
  this->ota_backend_.reset();
}

void WebServer::ota_error_(const char *message, int code) {
  char buf[64];
  int len = snprintf(buf, sizeof(buf), "%s: %d", message, code);
  ESP_LOGE(TAG, "%s", buf);
  this->push_(EventType::OTA, buf, len);
}

}  // namespace web_keypad
}  // namespace esphome

#endif  // USE_WEBKEYPAD_OTA
