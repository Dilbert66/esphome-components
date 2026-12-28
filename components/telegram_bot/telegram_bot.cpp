#include "telegram_bot.h"
#include "esphome/components/json/json_util.h"
#include "esphome/components/network/util.h"
#include "esphome/core/application.h"
#include "esphome/core/entity_base.h"
#include "esphome/core/log.h"
#include "esphome/core/util.h"
#include "ArduinoJson.h"
#if defined(USE_ESP32) && defined(USE_SWITCH)
#include "esphome/components/switch/switch.h"
#endif
#include <cstdlib>


namespace esphome
{
  namespace web_notify
  {
    static const char *const TAG = "telegram";

    // Allocator of the JSON documents: PSRAM when there is any, like the json component does
    static ArduinoJson::Allocator *jsonAllocator()
    {
    #ifdef USE_PSRAM
      static json::SpiRamAllocator allocator;
      return &allocator;
    #else
      return ArduinoJson::detail::DefaultAllocator::instance();
    #endif
    }

    // Stores the string by reference, so it has to outlive the document
    static JsonString linked(const std::string &s) { return JsonString(s.c_str(), s.length(), true); }

    // Parses only the fields that are present in filter
    static bool parseResponse(JsonDocument &doc, JsonDocument &filter, const char *data, size_t len)
    {
      filter.shrinkToFit();
      DeserializationError err = deserializeJson(doc, data, len, DeserializationOption::Filter(filter));
      if (err)
        ESP_LOGE(TAG, "JSON parse error: %s", err.c_str());
      return !err;
    }

    WebNotify::WebNotify()
    {
    }

    WebNotify::~WebNotify()
    {
    }


  void ev_handler_cb(struct mg_connection *c, int ev, void *ev_data) {
    WebNotify *ptr =  (WebNotify *)(c->fn_data);
    if (ptr != NULL)
            ptr->ev_handler(c,ev,ev_data);

    }

      void WebNotify::publish(SendData &out)
    {

      if (!enableSend_ && !out.force)
      {
        ESP_LOGE(TAG, "Message sending is not enabled");
        return;
      }

    // The strings are linked, not copied: out outlives the document
    JsonDocument doc(jsonAllocator());
    JsonObject root = doc.to<JsonObject>();

    if (out.callback_id.length()>0) {
      root["callback_query_id"]=linked(out.callback_id);
      root["cache_time"]=0;
    }
    if (out.message_id.length() > 0) 
      root["message_id"]=linked(out.message_id);
    if (out.chat_id.length() > 0)
      root["chat_id"] = linked(out.chat_id);
    if (out.parse_mode.length()>0)
      root["parse_mode"] = linked(out.parse_mode);
    if(out.disable_notification)
      root["disable_notification"]=out.disable_notification;
    if(out.disable_web_page_preview)
      root["disable_web_page_preview"]=out.disable_web_page_preview;
    if (out.text.length()>0)
      root["text"] = linked(out.text);
    if(out.url.length() > 0)
      root["url"]=linked(out.url);
    if(out.show_alert)
      root["show_alert"]=out.show_alert;
    if (out.cache_time)
      root["cache_time"]=out.cache_time;
    if (out.inline_message_id.length() > 0)
      root["inline_message_id"]=linked(out.inline_message_id);

    if (out.reply_markup.length() > 0 ) {
      // Parsed because it may be written with single quotes or without quotes around the keys
      DeserializationError err = deserializeJson(root["reply_markup"].to<JsonVariant>(), out.reply_markup);
      if (err || !root["reply_markup"].is<JsonObject>())
      {
        ESP_LOGW(TAG, "No valid reply_markup, left out: %s", err.c_str());
        root.remove("reply_markup");
      }
      else
      {
        // Telegram reads these only inside the markup, and only for the types they belong to
        JsonObject markup = root["reply_markup"];
        bool keyboard = markup["keyboard"].is<JsonArray>();
        if (keyboard && out.resize_keyboard)
          markup["resize_keyboard"] = true;
        if (keyboard && out.one_time_keyboard)
          markup["one_time_keyboard"] = true;
        if (out.selective && (keyboard || markup["remove_keyboard"] || markup["force_reply"]))
          markup["selective"] = true;
      }
    }

      if (doc.overflowed())
      {
        ESP_LOGE(TAG, "Not enough memory for the message");
        return;
      }

      outMessage omsg;
      omsg.msg.reserve(measureJson(doc));
      serializeJson(doc, omsg.msg);
      omsg.type = out.type;
      omsg.tag = out.tag;
      enqueue(std::move(omsg));

    }

    void WebNotify::enqueue(outMessage &&msg)
    {
      if (messages_.size() >= MAX_QUEUE)
        dropOldest();
      messages_.push_back(std::move(msg));
    }

    // Drops the oldest message that can be dropped. Not the one waiting for its response, which is
    // matched to the front of the queue, and not the internal entries.
    void WebNotify::dropOldest()
    {
      bool inFlight = send_.busy && !send_.ping;
      auto it = messages_.begin() + (inFlight ? 1 : 0);
      while (it != messages_.end() && (it->type == mtSwitch || it->type == mtGetMe))
        ++it;
      if (it == messages_.end())
        return;

      ESP_LOGW(TAG, "Send queue full, dropped the oldest message");
      std::string tag;
      if (it->type == mtSendMessage)
        tag = std::move(it->tag);
      it = messages_.erase(it);
      if (tag == "")
        return;

      // Do not let edits of the dropped message change an older one with the same tag
      tags_.erase(tag);
      if (inFlight && messages_.front().type == mtSendMessage && messages_.front().tag == tag)
        messages_.front().tag.clear();
      while (it != messages_.end() && !(it->type == mtSendMessage && it->tag == tag))
      {
        if (it->tag == tag)
          it = messages_.erase(it);
        else
          ++it;
      }
    }

    bool WebNotify::isAllowed(const RemoteData &x)
    {
      if (std::none_of(allowed_chat_ids_.begin(), allowed_chat_ids_.end(),
                       [&x](const std::string &id) { return id == "*" || id == x.chat_id; }))
      {
        ESP_LOGE(TAG, "Chat id %s not allowed to send to bot", x.chat_id.c_str());
        return false;
      }
      if (!allowed_user_ids_.empty() &&
          std::find(allowed_user_ids_.begin(), allowed_user_ids_.end(), x.sender_id) == allowed_user_ids_.end())
      {
        ESP_LOGE(TAG, "User id %s not allowed to send to bot", x.sender_id.c_str());
        return false;
      }
      return true;
    }

    void WebNotify::parseArgs(RemoteData &x)
    {
      if (x.text[0] != '/')
        return;
      size_t n1 = x.text.find(' ');
      size_t n = x.text.find('@');
      // An @ after the command is part of the arguments
      if (n != std::string::npos && n > n1)
        n = std::string::npos;
      if (n != std::string::npos)
      {
        x.cmd = x.text.substr(0, n);
        if (n1 != std::string::npos)
          x.to = x.text.substr(n + 1, n1 - x.cmd.length() - 1);
        else
          x.to = x.text.substr(n + 1);
      }
      else
      {
        x.cmd = x.text.substr(0, n1);
        x.to = "";
      }
      if (n1 != std::string::npos)
        x.args = x.text.erase(0, n1 + 1);
      else
        x.args = "";
    }

    void WebNotify::processMessage(const char *payload, size_t len)
    {
      // A command is run only after the next getUpdates, whose offset confirms it to Telegram. If
      // it restarts the device, Telegram does not send it again. That response may already contain
      // the next command, which then waits for its own confirmation.
      bool confirmed = false;
      std::unique_ptr<RemoteData> next = readUpdate(payload, len, confirmed);
      if (!confirmed)
        return;
      std::unique_ptr<RemoteData> x = std::move(held_);
      held_ = std::move(next);
      if (x == nullptr)
        return;
      parseArgs(*x);
      on_message_.call(*x);
    }

    // Returns the command in the response to getUpdates, if there is one to run. confirmed is set
    // if the server has accepted the offset of the request.
    std::unique_ptr<RemoteData> WebNotify::readUpdate(const char *payload, size_t len, bool &confirmed)
    {
        // On the heap to keep the stack of the main loop small
        std::unique_ptr<RemoteData> x;
        bool skip = false;

        // The document is freed before the automations run
        {
          JsonDocument filter(jsonAllocator());
          filter["ok"] = true;
          filter["parameters"]["retry_after"] = true;
          JsonObject update = filter["result"][0].to<JsonObject>();
          update["update_id"] = true;
          update["callback_query"]["id"] = true;
          update["callback_query"]["data"] = true;
          update["callback_query"]["from"]["username"] = true;
          update["callback_query"]["from"]["id"] = true;
          JsonObject fields = update["callback_query"]["message"].to<JsonObject>();
          for (int i = 0; i < 2; i++)
          {
            fields["message_id"] = true;
            fields["date"] = true;
            fields["chat"]["id"] = true;
            fields["from"]["username"] = true;
            fields["from"]["id"] = true;
            if (i == 0)
              fields = update["message"].to<JsonObject>();
          }
          fields["text"] = true;

          JsonDocument doc(jsonAllocator());
          bool ok = parseResponse(doc, filter, payload, len) && doc["ok"];
          if (!ok)
          {
            ESP_LOGE(TAG, "Error response from server: %.*s", (int)len, payload);
            uint32_t retryAfter = doc["parameters"]["retry_after"];
            if (retryAfter > 0)
              limit(poll_, retryAfter);
            else
              delay(poll_, RETRY_DELAY);
            return nullptr;
          }
          JsonObject result = doc["result"][0];
          if (!result["update_id"])
          {
            confirmed = true;
            return nullptr;
          }

          // Confirmed by the offset of the next request
          int next = result["update_id"].as<int>() + 1;
          if (lastMsgReceived_ == next)
          {
            // Sent again although the request has confirmed it
            delay(poll_, RECONNECT_DELAY);
            return nullptr;
          }
          confirmed = true;
          bool first = lastMsgReceived_ == 0;
          lastMsgReceived_ = next;

          JsonObject query = result["callback_query"];
          bool is_callback = query["id"];
          JsonObject message = is_callback ? query["message"] : result["message"];
          if (!is_callback && !message["text"])
            return nullptr;

          x = std::make_unique<RemoteData>();
          x->is_first_cmd = first;
          x->is_callback = is_callback;
          // The message of a button press was sent by the bot, the query by the person who pressed it
          JsonObject from = (is_callback ? query : message)["from"];
          x->sender = from["username"].as<std::string>();
          x->sender_id = from["id"].as<std::string>();
          x->text = (is_callback ? query["data"] : message["text"]).as<std::string>();
          x->chat_id = message["chat"]["id"].as<std::string>();
          x->date = message["date"].as<std::string>();
          x->message_id = message["message_id"].as<std::string>();
          if (is_callback)
            x->callback_id = query["id"].as<std::string>();
          skip = skipFirst_ && first;
        }

        if (!isAllowed(*x))
          return nullptr;
        if (skip)
        {
          ESP_LOGW(TAG, "First cmd after restart ignored");
          publish(x->chat_id, "First cmd to bot ignored after restart", true);
          return nullptr;
        }
        return x;
    }

    // Removes parse_mode from the JSON of a message, returns false if there is none. The text comes
    // after it, and quotes in the text are escaped, so this can only find the field itself.
    static bool removeParseMode(std::string &msg)
    {
      static const char KEY[] = "\"parse_mode\":\"";
      size_t start = msg.find(KEY);
      if (start == std::string::npos)
        return false;
      size_t end = msg.find('"', start + sizeof(KEY) - 1);
      if (end == std::string::npos)
        return false;
      end++;
      if (msg[end] == ',')
        end++;
      else if (msg[start - 1] == ',')
        start--;
      msg.erase(start, end - start);
      return true;
    }

    // Response to the message at the front of the queue. Returns false if it has to be sent again.
    bool WebNotify::processResponse(const char *payload, size_t len)
    {
      JsonDocument filter(jsonAllocator());
      filter["ok"] = true;
      filter["result"]["username"] = true;
      filter["result"]["message_id"] = true;
      filter["error_code"] = true;
      filter["description"] = true;
      filter["parameters"]["retry_after"] = true;
      JsonDocument doc(jsonAllocator());
      if (!parseResponse(doc, filter, payload, len) || !doc["ok"].is<bool>())
      {
        ESP_LOGE(TAG, "Unexpected response from server: %.*s", (int)len, payload);
        return false;
      }
      if (messages_.empty())
        return true;

      outMessage &msg = messages_.front();
      bool ok = doc["ok"];
      if (!ok)
      {
        ESP_LOGE(TAG, "Error response from server: %.*s", (int)len, payload);
        if (doc["error_code"] == 429)
        {
          // Rate limit, the message stays in the queue
          limit(send_, std::max<uint32_t>(doc["parameters"]["retry_after"].as<uint32_t>(), 1));
          return true;
        }
        // "Bad Request: can't parse entities: ..."
        const char *description = doc["description"] | "";
        if (doc["error_code"] == 400 && strstr(description, "parse entities") != nullptr && removeParseMode(msg.msg))
        {
          ESP_LOGW(TAG, "Formatting of the message is not valid, sending it as plain text");
          return true;
        }
        ESP_LOGD(TAG, "Removed errored message %s", msg.msg.c_str());
      }
      JsonVariant result = doc["result"];
      if (msg.type == mtGetMe)
      {
        botRequest_ = false;
        if (ok && result["username"])
        {
          set_bot_name(result["username"].as<std::string>());
          ESP_LOGD(TAG, "Set bot name to %s", botName_.c_str());
        }
      }
      if (msg.type == mtSendMessage && msg.tag != "")
      {
        // Do not let later edits change an older message if this one was not sent
        if (ok)
          tags_[msg.tag] = result["message_id"].as<int>();
        else
          tags_.erase(msg.tag);
      }
      else if (msg.type == mtDeleteMessage && ok)
        tags_.erase(msg.tag);
      messages_.pop_front();
      return true;
    }



    void WebNotify::ev_handler(struct mg_connection *c, int ev, void *ev_data)
    {
      if (ev == MG_EV_OPEN)
      {
        c->send.c = c;
        c->recv.c = c;
        if (opening_ != nullptr)
          opening_->c = c;
        return;
      }

      if (c != poll_.c && c != send_.c)
        return;
      Connection &x = c == poll_.c ? poll_ : send_;

      if (ev == MG_EV_CONNECT)
      {
        c->send.c = c;
        c->recv.c = c;
        if (!mg_url_is_ssl(apiHost_.c_str()))
        {
          x.ready = true;
          x.since = millis();
          connectError_ = false;
          connectErrorMessage_ = "Connected";
          return;
        }

        #if defined(USE_ESP32)
        ESP_LOGD(TAG, "TLS init - Before: freeheap: %5lu,minheap: %5lu,maxfree:%5d", esp_get_free_heap_size(), esp_get_minimum_free_heap_size(), heap_caps_get_largest_free_block(8));
        #endif
        struct mg_tls_opts opts = {.name = mg_url_host(apiHost_.c_str())};
        // Verify the server certificate and host name: against the ESP-IDF root CA bundle on the
        // ESP32, and the root certificates of api.telegram.org in mg_lib on the RP2040
        if (verifySsl_)
          opts.ca = mg_str(MG_TLS_CA_ESP_BUNDLE);
        mg_tls_init(c, &opts);
        if (c->tls == NULL)
        {
          mg_error(c, "TLS init error");
          return;
        }
        #if defined(USE_ESP32)
        ESP_LOGD(TAG, "TLS init - After: freeheap: %5lu,minheap: %5lu,maxfree:%5d", esp_get_free_heap_size(), esp_get_minimum_free_heap_size(), heap_caps_get_largest_free_block(8));
        #endif
      }
      else if (ev == MG_EV_TLS_HS)
      {
        x.ready = true;
        x.since = millis();
        connectError_ = false;
        connectErrorMessage_ = "Connected";
      }
      else if (ev == MG_EV_HTTP_MSG)
      {
        if (!x.busy)
          return;
        struct mg_http_message *hm = (struct mg_http_message *)ev_data;
        bool ping = x.ping;
        x.busy = false;
        x.ping = false;
        x.responses++;
        x.since = millis();
        if (&x == &poll_)
          processMessage(hm->body.buf, hm->body.len);
        else if (!ping && !processResponse(hm->body.buf, hm->body.len))
          delay(x, RETRY_DELAY);
        // The connection stays open for the next request
      }
      else if (ev == MG_EV_CLOSE)
      {
        // A kept connection can turn out to be dead only when it is used: repeat the request
        // over a new one at once. A new connection that fails has to wait.
        if (x.dropped)
          delay(x, 0);
        else if (x.failed || x.busy || !x.ready)
          delay(x, x.responses > 0 ? 0 : RETRY_DELAY);
        else if (!isWaiting(x))
          delay(x, RECONNECT_DELAY);
        ESP_LOGD(TAG, "Connection closed (%s), %u responses", x.name, (unsigned)x.responses);
        x.c = nullptr;
        x.ready = x.busy = x.ping = x.failed = x.dropped = false;
        x.responses = 0;
      }
      else if (ev == MG_EV_ERROR)
      {
        x.failed = true;
        connectError_ = true;
        connectErrorMessage_ = std::string((char *)ev_data);
        ESP_LOGE(TAG, "MG_EV_ERROR %lu (%s) %s", c->id, x.name, (char *)ev_data);
      }
    }

    void WebNotify::delay(Connection &x, uint32_t ms)
    {
      x.waitStart = millis();
      x.wait = ms;
    }

    // Rate limit: unlike the wait set by delay, it is not shortened when the connection closes
    void WebNotify::limit(Connection &x, uint32_t seconds)
    {
      if (seconds == 0)
        return;
      ESP_LOGW(TAG, "Too many requests (%s), waiting %u s", x.name, (unsigned)seconds);
      x.limitStart = millis();
      x.limit = std::min<uint32_t>(seconds, 24 * 3600) * 1000;
    }

    void WebNotify::setBusy(Connection &x, uint32_t timeout)
    {
      x.busy = true;
      x.since = millis();
      x.timeout = timeout;
    }

    bool WebNotify::isIdle(const Connection &x)
    {
      return x.c != nullptr && x.ready && !x.busy && !x.c->is_closing && !x.c->is_draining;
    }

    void WebNotify::handOver(Connection &from, Connection &to)
    {
      to.c = from.c;
      to.ready = true;
      to.responses = from.responses;
      to.since = millis();
      from.c = nullptr;
      from.ready = false;
      from.responses = 0;
    }

    // Without keep_connection: use one connection for both roles, so that sending does not need
    // more heap than waiting for commands
    void WebNotify::shareConnection(bool pending)
    {
      if (pending && send_.c == nullptr && poll_.c != nullptr)
      {
        if (isIdle(poll_))
        {
          pollStopped_ = millis();
          handOver(poll_, send_);
        }
        else if (poll_.busy && !held_ && !poll_.c->is_closing)
        {
          // getUpdates can not be cancelled in any other way. Nothing is lost: an update
          // is sent again until it is confirmed by the next request. The request that confirms
          // a command is answered at once and not interrupted.
          pollStopped_ = millis();
          poll_.dropped = true;
          poll_.c->is_closing = 1;
        }
      }
      else if (!pending && enableBot_ && poll_.c == nullptr && isIdle(send_))
      {
        // Stay ready for a moment: a message that interrupts getUpdates costs a TLS handshake.
        // Do not let a command wait for that.
        if (held_ || millis() - send_.since >= POLL_PAUSE || millis() - pollStopped_ >= POLL_PAUSE_MAX)
          handOver(send_, poll_);
      }
    }

    // Opens the connection if it is wanted, closes it if it is not or if it hangs
    void WebNotify::maintain(Connection &x, const Connection &other, bool wanted)
    {
      if (x.c != nullptr)
      {
        if (x.c->is_closing)
          return;
        if ((x.busy || !x.ready) && millis() - x.since > x.timeout)
        {
          ESP_LOGE(TAG, "Timeout (%s), closing the connection", x.name);
          x.failed = true;
          x.c->is_closing = 1;
        }
        else if (!wanted)
        {
          x.dropped = true;
          x.c->is_closing = 1;
        }
        return;
      }

      // One TLS handshake at a time: it blocks the main loop and needs a lot of heap
      if (!wanted || (other.c != nullptr && !other.ready) || isWaiting(x))
        return;

      if (botName_ == "" && !botRequest_)
      {
        outMessage out;
        out.type = mtGetMe;
        enqueue(std::move(out));
        botRequest_ = true;
      }

      ESP_LOGD(TAG, "Connecting to telegram (%s)...", x.name);
      x.since = millis();
      x.timeout = CONNECT_TIMEOUT;
      opening_ = &x;
      struct mg_connection *c = mg_http_connect(&mgr_, apiHost_.c_str(), ev_handler_cb, this);
      opening_ = nullptr;
      if (c == NULL)
      {
        x.c = nullptr;
        delay(x, RETRY_DELAY);
      }
    }

    void WebNotify::sendUpdatesRequest()
    {
      struct mg_str host = mg_url_host(apiHost_.c_str());
      // Only confirms the command if there is one waiting for it: answered at once
      uint32_t timeout = held_ ? 0 : POLL_TIMEOUT;
      mg_printf(poll_.c, "GET /bot%s", botId_.c_str());
      mg_printf(poll_.c, "/getUpdates?limit=1&timeout=%d&offset=%d", (int)timeout, lastMsgReceived_);
      // allowed_updates=["message","callback_query"]
      mg_printf(poll_.c, "&allowed_updates=%s HTTP/1.1\r\n", "%5B%22message%22,%22callback_query%22%5D");
      mg_printf(poll_.c, "Host: %.*s\r\n", host.len, host.buf);
      mg_printf(poll_.c, "Accept: application/json\r\n");
      mg_printf(poll_.c, "Cache-Control: no-cache\r\n\r\n");
      setBusy(poll_, held_ ? SEND_TIMEOUT : (POLL_TIMEOUT + 15) * 1000);
    }

    void WebNotify::sendPost(struct mg_connection *c, msgtype type, const std::string &body, const std::string &prefix)
    {
      struct mg_str host = mg_url_host(apiHost_.c_str());
      const char *method = "sendMessage";
      if (type == mtEditMessageText)
        method = "editMessageText";
      else if (type == mtAnswerCallbackQuery)
        method = "answerCallbackQuery";
      else if (type == mtEditMessageReplyMarkup)
        method = "editMessageReplyMarkup";
      else if (type == mtDeleteMessage)
        method = "deleteMessage";
      else if (type == mtGetMe)
        method = "getMe";
      // The prefix replaces the opening brace of the body
      size_t skip = prefix.empty() ? 0 : 1;
      mg_printf(c, "POST /bot%s", botId_.c_str());
      mg_printf(c, "/%s HTTP/1.1\r\n", method);
      mg_printf(c, "Host: %.*s\r\n", host.len, host.buf);
      mg_printf(c, "Content-Type: application/json\r\n");
      mg_printf(c, "Content-Length: %d\r\n\r\n", (int)(prefix.length() + body.length() - skip));
      mg_send(c, prefix.data(), prefix.length());
      mg_send(c, body.data() + skip, body.length() - skip);
    }

    void WebNotify::sendNextMessage()
    {
      // Messages are sent in order, one at a time: when an edit gets here, the message it
      // refers to by tag has already been answered and its message_id is known.
      while (!messages_.empty())
      {
        const outMessage &msg = messages_.front();
        if (msg.type != mtSwitch)
        {
          if (msg.tag == "" || msg.type == mtSendMessage || tags_.count(msg.tag))
            break;
          ESP_LOGW(TAG, "No message with tag '%s', skipped", msg.tag.c_str());
          messages_.pop_front();
          continue;
        }
        #if defined(USE_ESP32) && defined(USE_SWITCH)
        auto *sw = static_cast<switch_::Switch *>(msg.f);
        bool state = msg.state;
        #endif
        messages_.pop_front();
        #if defined(USE_ESP32) && defined(USE_SWITCH)
        if (state)
          sw->turn_on();
        else
          sw->turn_off();
        #endif
      }

      if (!messages_.empty())
      {
        // Stays in the queue until the server responds
        const outMessage &msg = messages_.front();
        std::string prefix;
        if (msg.tag != "" && msg.type != mtSendMessage)
          prefix = "{\"message_id\":" + std::to_string(tags_[msg.tag]) + ",";
        sendPost(send_.c, msg.type, msg.msg, prefix);
        setBusy(send_, SEND_TIMEOUT);
      }
      else if (!keepConnection_)
      {
        if (millis() - send_.since > IDLE_CLOSE)
        {
          send_.dropped = true;
          send_.c->is_closing = 1;
        }
      }
      else if (millis() - send_.since > PING_INTERVAL)
      {
        sendPost(send_.c, mtGetMe, "");
        setBusy(send_, SEND_TIMEOUT);
        send_.ping = true;
      }
    }

    void WebNotify::setup()
    {

      ESP_LOGCONFIG(TAG, "Setting up web client...");

      if (this->chat_id_f_.has_value())
      {
        auto val = (*this->chat_id_f_)();
        if (val.has_value())
        {
          set_chat_id(std::string(*val));
        }
      }
      if (this->bot_id_f_.has_value())
      {
        auto val = (*this->bot_id_f_)();
        if (val.has_value())
        {
          set_bot_id(std::string(*val));
        }
      }
      ESP_LOGD(TAG, "chat id=[%s],bot id %s", telegramUserId_.c_str(), botId_.empty() ? "not set" : "set");
      mg_log_set(MG_LL_ERROR); //MG_LL_NONE, MG_LL_ERROR, MG_LL_INFO, MG_LL_DEBUG, MG_LL_VERBOSE
      mg_mgr_init(&mgr_);
    }


    void WebNotify::loop()
    {
      // Without the network the connections are dead, do not wait for them to time out
      bool online = network::is_connected() && botId_.length() > 0;
      bool pending = messages_.size() && (enableSend_ || enableBot_);
      bool wantSend = keepConnection_ || send_.c != nullptr || pending;
      bool wantPoll = enableBot_;
      if (!keepConnection_)
      {
        // After an error wait for commands until it is time to send again
        pending = pending && !isWaiting(send_);
        shareConnection(pending);
        wantSend = send_.c != nullptr || (pending && poll_.c == nullptr);
        wantPoll = enableBot_ && (poll_.c != nullptr || (!pending && send_.c == nullptr));
      }
      maintain(send_, poll_, online && wantSend);
      maintain(poll_, send_, online && wantPoll);
      if (canSend(send_))
        sendNextMessage();
      if (canSend(poll_))
        sendUpdatesRequest();

      static unsigned long checkTime = millis();
      if (millis() - checkTime > 60000)
      {
        checkTime = millis();
        #if defined(USE_ESP32)
        UBaseType_t uxHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
        ESP_LOGD(TAG, "Stack high water mark: %5d", (uint16_t)uxHighWaterMark);
        #endif
      }

      mg_mgr_poll(&mgr_, 0);
    }

    void WebNotify::dump_config()
    {
      ESP_LOGCONFIG(TAG,
                    "Telegram bot:\n"
                    "  Server: %s\n"
                    "  Bot token: %s\n"
                    "  Default chat id: %s\n"
                    "  Receive commands: %s\n"
                    "  Send messages: %s\n"
                    "  Keep send connection open: %s\n"
                    "  Skip first command after boot: %s",
                    apiHost_.c_str(), botId_.empty() ? "not set" : "set", telegramUserId_.c_str(), YESNO(enableBot_),
                    YESNO(enableSend_), YESNO(keepConnection_), YESNO(skipFirst_));
      if (botName_ != "")
        ESP_LOGCONFIG(TAG, "  Bot name: %s", botName_.c_str());
      for (const auto &id : allowed_chat_ids_)
        ESP_LOGCONFIG(TAG, "  Allowed chat id: %s", id.c_str());
      if (allowed_user_ids_.empty())
        ESP_LOGCONFIG(TAG, "  Allowed user ids: everyone in the allowed chats");
      for (const auto &id : allowed_user_ids_)
        ESP_LOGCONFIG(TAG, "  Allowed user id: %s", id.c_str());
      ESP_LOGCONFIG(TAG, "  Verify server certificate: %s", YESNO(verifySsl_));
      #if defined(USE_ESP32)
      #ifdef CONFIG_MBEDTLS_DYNAMIC_BUFFER
      ESP_LOGCONFIG(TAG, "  Dynamic TLS buffers: YES");
      #else
      ESP_LOGCONFIG(TAG, "  Dynamic TLS buffers: NO");
      #endif
      #endif
    }

    void WebNotify::set_bot_id_f(std::function<optional<std::string>()> &&f) { this->bot_id_f_ = f; }
    void WebNotify::set_chat_id_f(std::function<optional<std::string>()> &&f) { this->chat_id_f_ = f; }


  } // namespace web_notify
} // namespace esphome
