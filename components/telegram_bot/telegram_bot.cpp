#include "telegram_bot.h"
#include "esphome/components/json/json_util.h"
#include "esphome/components/network/util.h"
#include "esphome/core/application.h"
#include "esphome/core/entity_base.h"
#include "esphome/core/log.h"
#include "esphome/core/util.h"
#include "ArduinoJson.h"
#ifdef USE_ESP32
#include "esphome/components/switch/switch.h"
#endif
#include <cstdlib>


#define ASYNC_CORE 0
 #if defined(USETASK)
 #include <esp_chip_info.h>
 #include <esp_task_wdt.h>
 #endif


namespace esphome
{
  namespace web_notify
  {
    static const char *const TAG = "telegram";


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

    json::JsonBuilder builder;
    JsonObject root = builder.root(); 
    
    if (out.callback_id.length()>0) {
      root["callback_query_id"]=out.callback_id;
      root["cache_time"]=0;
    }
    if (out.message_id.length() > 0) 
      root["message_id"]=out.message_id;
    if (out.chat_id.length() > 0)
      root["chat_id"] = out.chat_id;
    if (out.parse_mode.length()>0)
      root["parse_mode"] = out.parse_mode;
    if(out.disable_notification)
      root["disable_notification"]=out.disable_notification;
    if(out.disable_web_page_preview)
      root["disable_web_page_preview"]=out.disable_web_page_preview;
    if(out.resize_keyboard)
      root["resize_keyboard"]=out.resize_keyboard;
    if(out.one_time_keyboard)
      root["one_time_keyboard"]=out.one_time_keyboard;
    if (out.text.length()>0)
      root["text"] = out.text;
    if(out.url.length() > 0)
      root["url"]=out.url;
    if (out.cache_time)
      root["cache_time"]=out.cache_time;
    if(out.selective)
      root["selective"]=out.selective; 
    if (out.inline_message_id.length() > 0)
      root["inline_message_id"]=out.inline_message_id;

    if (out.reply_markup.length() > 0 ) {
     //ESP_LOGE("test","keyboard=%s\n",out.reply_markup.c_str());
      JsonDocument doc=json::parse_json((const uint8_t*)out.reply_markup.c_str(),out.reply_markup.length());
      JsonObject x = doc.as<JsonObject>();
      root["reply_markup"]=x;
    }   


      outMessage omsg;
      omsg.msg = builder.serialize();
      //printf("out=%s\n",omsg.msg.c_str());
      omsg.type = out.type;
      omsg.tag = out.tag;
      messages_.push(omsg);

    }

    bool WebNotify::isAllowed(std::string chat_id)
    {
      if (std::find(allowed_chat_ids_.begin(), allowed_chat_ids_.end(), "*") != allowed_chat_ids_.end())
        return true;

      if (std::find(allowed_chat_ids_.begin(), allowed_chat_ids_.end(), chat_id) != allowed_chat_ids_.end())
        return true;

      return false;
    }

    void WebNotify::parseArgs(RemoteData &x)
    {
      if (x.text[0] != '/')
        return;
      size_t n = x.text.find("@");
      size_t n1 = x.text.find(" ");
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

    //  ESP_LOGD(TAG, " parse args: cmd=%s,to=%s,args=%s", x.cmd.c_str(), x.to.c_str(), x.args.c_str());
    }

    bool WebNotify::processMessage(const char *payload)
    {


        JsonDocument doc=json::parse_json((const uint8_t*) payload,strlen(payload));
        JsonObject root = doc.as<JsonObject>();
        if (root["result"][0]["callback_query"]["id"])
        {
          int update_id = root["result"][0]["update_id"];
          // we ignore the first message on initial start to avoid a reboot loop if ignore_first flag is set
          if (skipFirst_ && lastMsgReceived_ == 0) {
              std::string to=root["result"][0]["callback_query"]["message"]["chat"]["id"].as<std::string>();
              publish(to,"First cmd to bot ignored after restart",1);
              lastMsgReceived_ = update_id;
          }
          update_id = update_id + 1;
          if (lastMsgReceived_ != update_id)
          {

            RemoteData * x = new RemoteData;
            if (lastMsgReceived_ == 0)
              x->is_first_cmd = true;
            else
              x->is_first_cmd = false;
            lastMsgReceived_ = update_id;
            x->sender = root["result"][0]["callback_query"]["message"]["from"]["username"].as<std::string>();
            x->text = root["result"][0]["callback_query"]["data"].as<std::string>();
            x->chat_id = root["result"][0]["callback_query"]["message"]["chat"]["id"].as<std::string>();
            x->date = root["result"][0]["callback_query"]["message"]["date"].as<std::string>();
            x->message_id = root["result"][0]["callback_query"]["message"]["message_id"].as<std::string>();
            x->callback_id = root["result"][0]["callback_query"]["id"].as<std::string>();
            x->is_callback = true;
            x->cmd = "";
            x->args = "";
            if (!isAllowed(x->chat_id))
            {
              ESP_LOGE(TAG,"Chat id %s not allowed to send to bot", x->chat_id.c_str());
              return true;
            }
            parseArgs(*x);
            on_message_.call(*x);
            delete x;
          }
          /*
              } else if (root["result"][0]["channel_post"]["id"]) {
                int update_id = root["result"][0]["update_id"];
                update_id = update_id + 1;
                //we ignore the first message on initial start to avoid a reboot loop
                if (lastMsgReceived_ == 0) lastMsgReceived_ = update_id;

                if (lastMsgReceived_ != update_id) {
                  std::string sender = root["result"][0]["channel_post"]["message"]["from"]["username"];
                  std::string text = root["result"][0]["channel_post"]["message"]["text"];
                  std::string chat_id = root["result"][0]["channel_post"]["message"]["chat"]["id"];
                  std::string date = root["result"][0]["channel_post"]["message"]["date"];

                  // m.sender = sender;
                  // m.text = text;
                  // m.chat_id = chat_id;
                  //m.date = date;
                  // m.is_callback=false;
                  lastMsgReceived_ = update_id;
                }
          */
        }
        //{"ok":true,"result":true}

        else if (root["result"][0]["message"]["text"])
        {
          int update_id = root["result"][0]["update_id"];
          update_id = update_id + 1;
                        
          if (skipFirst_ && lastMsgReceived_ == 0) {
              std::string to=root["result"][0]["message"]["chat"]["id"].as<std::string>();
            //  publish(to,"First cmd to bot ignored after restart",1);
          }
          

          if (lastMsgReceived_ != update_id)
          {

            RemoteData * x = new RemoteData;
            if (lastMsgReceived_ == 0)
              x->is_first_cmd = true;
            else
              x->is_first_cmd = false;
            lastMsgReceived_ = update_id;
            x->sender = root["result"][0]["message"]["from"]["username"].as<std::string>();
            x->text = root["result"][0]["message"]["text"].as<std::string>();
            x->chat_id = root["result"][0]["message"]["chat"]["id"].as<std::string>();
            x->date = root["result"][0]["message"]["date"].as<std::string>();
            x->message_id = root["result"][0]["message"]["message_id"].as<std::string>();
            x->is_callback = false;
            x->cmd = "";
            x->args = "";
            if (!isAllowed(x->chat_id))
            {
              ESP_LOGE(TAG, "Chat id %s not allowed to send to bot", x->chat_id.c_str());
              return true;
            }
            parseArgs(*x);
            on_message_.call(*x);
            delete x;
          }
        }
        else if (root["result"][0]["update_id"])
        {
          int update_id = root["result"][0]["update_id"];
          lastMsgReceived_ = update_id + 1;
        }
        else
        {
          bool ok = root["ok"];
          if (!ok)
          {
            delay(poll_, RETRY_DELAY);
            ESP_LOGE(TAG, "Error response from server: %s", payload);
          }
        }
        return true;
    }

    // Response to the message at the front of the queue. Returns false if it has to be sent again.
    bool WebNotify::processResponse(const char *payload)
    {
      JsonDocument doc = json::parse_json((const uint8_t *)payload, strlen(payload));
      JsonObject root = doc.as<JsonObject>();
      if (!root["ok"].is<bool>())
      {
        ESP_LOGE(TAG, "Unexpected response from server: %s", payload);
        return false;
      }
      if (messages_.empty())
        return true;

      const outMessage &msg = messages_.front();
      bool ok = root["ok"];
      if (msg.type == mtGetMe)
      {
        botRequest_ = false;
        if (ok && root["result"]["username"])
        {
          set_bot_name(root["result"]["username"].as<std::string>());
          ESP_LOGD(TAG, "Set bot name to %s", botName_.c_str());
        }
      }
      if (!ok)
      {
        ESP_LOGE(TAG, "Error response from server: %s", payload);
        ESP_LOGD(TAG, "Removed errored message %s", msg.msg.c_str());
      }
      if (msg.type == mtSendMessage && msg.tag != "")
      {
        // Do not let later edits change an older message if this one was not sent
        if (ok)
          tags_[msg.tag] = root["result"]["message_id"].as<int>();
        else
          tags_.erase(msg.tag);
      }
      else if (msg.type == mtDeleteMessage && ok)
        tags_.erase(msg.tag);
      messages_.pop();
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
        #if defined(USE_ESP32)
        // Verify the server certificate and host name against the ESP-IDF root CA bundle
        if (verifySsl_)
          opts.ca = mg_str(MG_TLS_CA_ESP_BUNDLE);
        #endif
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
        std::string payload = std::string(hm->body.buf, hm->body.len);
        bool ping = x.ping;
        x.busy = false;
        x.ping = false;
        x.responses++;
        x.since = millis();
        if (&x == &poll_)
          processMessage(payload.c_str());
        else if (!ping && !processResponse(payload.c_str()))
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
          handOver(poll_, send_);
        else if (poll_.busy && !poll_.c->is_closing)
        {
          // getUpdates can not be cancelled in any other way. Nothing is lost: an update
          // is sent again until it is confirmed by the next request.
          poll_.dropped = true;
          poll_.c->is_closing = 1;
        }
      }
      else if (!pending && enableBot_ && poll_.c == nullptr && isIdle(send_))
        handOver(send_, poll_);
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
        messages_.push(out);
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
      mg_printf(poll_.c, "GET /bot%s", botId_.c_str());
      mg_printf(poll_.c, "/getUpdates?limit=1&timeout=%d&offset=%d HTTP/1.1\r\n", (int)POLL_TIMEOUT, lastMsgReceived_);
      mg_printf(poll_.c, "Host: %.*s\r\n", host.len, host.buf);
      mg_printf(poll_.c, "Accept: application/json\r\n");
      mg_printf(poll_.c, "Cache-Control: no-cache\r\n\r\n");
      setBusy(poll_, (POLL_TIMEOUT + 15) * 1000);
    }

    void WebNotify::sendPost(struct mg_connection *c, msgtype type, const std::string &body)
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
      mg_printf(c, "POST /bot%s", botId_.c_str());
      mg_printf(c, "/%s HTTP/1.1\r\n", method);
      mg_printf(c, "Host: %.*s\r\n", host.len, host.buf);
      mg_printf(c, "Content-Type: application/json\r\n");
      mg_printf(c, "Content-Length: %d\r\n\r\n", (int)body.length());
      mg_send(c, body.data(), body.length());
    }

    void WebNotify::sendNextMessage()
    {
      // Messages are sent in order, one at a time: when an edit gets here, the message it
      // refers to by tag has already been answered and its message_id is known.
      while (!messages_.empty())
      {
        outMessage outmsg = messages_.front();
        if (outmsg.type != mtSwitch)
        {
          if (outmsg.tag == "" || outmsg.type == mtSendMessage || tags_.count(outmsg.tag))
            break;
          ESP_LOGW(TAG, "No message with tag '%s', skipped", outmsg.tag.c_str());
          messages_.pop();
          continue;
        }
        messages_.pop();
        #if defined(USE_ESP32)
        if (outmsg.state)
          static_cast<switch_::Switch *>(outmsg.f)->turn_on();
        else
          static_cast<switch_::Switch *>(outmsg.f)->turn_off();
        #endif
      }

      if (!messages_.empty())
      {
        // Stays in the queue until the server responds
        const outMessage &msg = messages_.front();
        std::string body = msg.msg;
        if (msg.tag != "" && msg.type != mtSendMessage)
          body = "{\"message_id\":" + std::to_string(tags_[msg.tag]) + "," + body.substr(1);
        sendPost(send_.c, msg.type, body);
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

        #if  defined(USETASK)

        void WebNotify::telegramTask(void *args)
        {
          mg_log_set(MG_LL_ERROR); //MG_LL_NONE, MG_LL_ERROR, MG_LL_INFO, MG_LL_DEBUG, MG_LL_VERBOSE
          mg_mgr_init(&mgr_);

          static unsigned long checkTime = millis();
          for (;;)
          {
                  mg_mgr_poll(&mgr_, 1);

                  vTaskDelay(4 / portTICK_PERIOD_MS);
    #if not defined(ARDUINO_MQTT)
            if (millis() - checkTime > 30000)
            {
              #if defined(USE_ESP32)
              UBaseType_t uxHighWaterMark = uxTaskGetStackHighWaterMark(NULL);
              ESP_LOGD(TAG, "Task stack level: %5d", (uint16_t)uxHighWaterMark);
              #endif
              checkTime = millis();
            }
    #endif
          }
          vTaskDelete(NULL);
        }
    #endif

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
      ESP_LOGD(TAG, "chat id=[%s],bot id=[%s]", telegramUserId_.c_str(), botId_.c_str());
      #if !defined(USETASK)
      mg_log_set(MG_LL_ERROR); //MG_LL_NONE, MG_LL_ERROR, MG_LL_INFO, MG_LL_DEBUG, MG_LL_VERBOSE
      mg_mgr_init(&mgr_);
      #endif
      // std::string msg="{\"chat_id\":"+std::string(telegramUserId_.c_str())+",\"text\":\"Esphome Telegram client started.\"}";
      // outMessage out;
      // out.msg=msg;
      // out.type=mtSendMessage;
      // messages_.push(out);

      #if defined(USETASK)
            esp_chip_info_t info;
            esp_chip_info(&info);
            ESP_LOGD(TAG, "Cores: %d,main task core=%d", info.cores, xPortGetCoreID());
            uint8_t core = info.cores > 1 ? ASYNC_CORE : 0;
            xTaskCreatePinnedToCore(
                this->telegramTask, // Function to implement the task
                "telegramTask",     // Name of the task
                8192,               // Stack size
                (void *)this,       // Task input parameter
                1,                 // Priority of the task
                &xHandle            // Task handle.
                ,
                core // Core where the task should run
            );
      #endif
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

       #if !defined(USETASK)
      mg_mgr_poll(&mgr_, 0);

       #endif
    }

    void WebNotify::dump_config()
    {
      // ESP_LOGCONFIG(TAG, "Web Server:");
      // ESP_LOGCONFIG(TAG, "  Address: %s:%u", network::get_use_address().c_str(), port_);
    }

    void WebNotify::set_bot_id_f(std::function<optional<std::string>()> &&f) { this->bot_id_f_ = f; }
    void WebNotify::set_chat_id_f(std::function<optional<std::string>()> &&f) { this->chat_id_f_ = f; }


  } // namespace web_notify
} // namespace esphome
