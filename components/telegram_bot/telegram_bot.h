#pragma once
#include "esphome/core/defines.h"
#include "esphome/core/version.h"
#include "esphome/core/component.h"
#include "esphome/core/automation.h"
#include "esphome/components/network/ip_address.h"
#include "esphome/components/json/json_util.h"
#include "esphome/components/mg_lib/mongoose.h"
#include <vector>
#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <type_traits>
#include <cctype>
#include <cstring>
#ifdef USE_ESP32
#include <freertos/FreeRTOS.h>
#endif

#ifdef USE_ESP_IDF
#define PSTR(s)   ((const char *)(s))
#endif

#if defined(USE_RP2040) && not defined(ESP)
#define ESP rp2040
#endif

namespace esphome
{
  namespace web_notify
  {

    enum msgtype
    {
      mtSendMessage,
      mtEditMessageText,
      mtAnswerCallbackQuery,
      mtEditMessageReplyMarkup,
      mtDeleteMessage,
      mtGetMe,
      mtSwitch
    };

    enum class TriggerType
    {
      CMD,
      TEXT,
      CALLBACK
    };

    struct RemoteData
    {
      std::string text;
      std::string chat_id;
      std::string sender;
      std::string sender_id;
      std::string date;
      std::string cmd;
      std::string args;
      bool is_callback = false;
      std::string message_id;
      std::string inline_message_id;
      std::string callback_id;
      bool is_first_cmd = false;
      std::string to;
    };

    struct SendData
    {
      std::string text = "";
      std::string chat_id = "";
      std::string title = "";
      msgtype type = mtSendMessage;
      std::string tag = "";
      std::string message_id = "";
      std::string reply_markup = "";
      std::string callback_id = "";
      std::string parse_mode = "";
      std::string inline_message_id="";
      bool disable_notification = false;
      bool disable_web_page_preview = false;
      bool resize_keyboard = false;
      bool one_time_keyboard = false;
      bool show_alert = false;
      bool selective = false;
      bool force = false;
      int cache_time = 0;
      std::string url;
    };

    class WebNotify :  public Component
    {
    public:
      WebNotify();
      ~WebNotify();

      void setup() override;
      void loop() override;
      float get_setup_priority() const override { return -100.0f; }

      void dump_config() override;
      void publish(SendData &out);

      // force takes anything that converts to bool, except text: as a plain bool it would also
      // accept a string literal, which is meant to be a message or reply_markup
      template <typename T>
        requires(std::is_convertible_v<T, bool> && !std::is_convertible_v<T, std::string>)
      void publish(const std::string &chat_id, const std::string &message, T force)
      {
        SendData out;
        out.chat_id = chat_id;
        out.parse_mode = "html";
        out.text = message;
        out.force = force;
        out.type = mtSendMessage;
        publish(out);
      }
      
      void publish(const std::string &message) { publish(message, false); }

      template <typename T>
        requires(std::is_convertible_v<T, bool> && !std::is_convertible_v<T, std::string>)
      void publish(const std::string &message, T force)
      {
        SendData out;
        out.chat_id=this->telegramUserId_;
        out.parse_mode = "html";
        out.text = message;
        out.force = force;
        out.type = mtSendMessage;
        publish(out);
      }

      void publish(const std::string &chat_id, const std::string &message, const std::string &reply_markup = "", const std::string &parse_mode = "html", bool disable_notification = false, bool disable_web_page_preview = false, bool resize_keyboard = false, bool one_time_keyboard = false)
      {
        SendData out;
        out.text = message;
        out.chat_id = chat_id;
        out.reply_markup = reply_markup;
        out.parse_mode = parse_mode;
        out.disable_notification = disable_notification;
        out.disable_web_page_preview = disable_web_page_preview;
        out.resize_keyboard = resize_keyboard;
        out.one_time_keyboard = one_time_keyboard;
        out.type = mtSendMessage;
        publish(out);
      };

      void turnon_switch(void *f,bool state=true) {
        outMessage out;
        out.type=mtSwitch;
        out.f=f;
        out.state=state;
        enqueue(std::move(out));
      }

      void turnoff_switch(void *f) {
        turnon_switch(f,false);
      }
      



      void answerCallbackQuery(const std::string &message, const std::string &callback_id, bool show_alert = false, std::string url = "", int cache_time = 0, bool force = false)
      {
        SendData out;
        out.text = message;
        out.callback_id = callback_id;
        out.show_alert = show_alert;
        out.url = url;
        out.cache_time = cache_time;
        out.type = mtAnswerCallbackQuery;
        out.chat_id=this->telegramUserId_;
        out.force = force;
        publish(out);
      }


      void editMessageText(const std::string &message,  const std::string &message_id, const std::string &chat_id ="", const std::string &inline_keyboard = "", const std::string &parse_mode = "html", bool disable_web_page_preview = false)
      {
        if (message_id=="") return;
        SendData out;
        if (chat_id.length() > 0)
          out.chat_id = chat_id;
        else
          out.chat_id=this->telegramUserId_;
        out.text = message;
        out.message_id = message_id;
        out.reply_markup = "{'inline_keyboard':" + inline_keyboard + "}";
        out.parse_mode = parse_mode;
        out.disable_web_page_preview = disable_web_page_preview;
        out.type = mtEditMessageText;
        publish(out);
      }

      void editMessageReplyMarkup(const std::string &message_id, const std::string &chat_id = "", const std::string &inline_keyboard = "", bool disable_web_page_preview = false)
      {
        SendData out;
        out.chat_id = chat_id;
        out.message_id = message_id;
        out.reply_markup = "{'inline_keyboard':" + inline_keyboard + "}";
        out.disable_web_page_preview = disable_web_page_preview;
        out.type = mtEditMessageReplyMarkup;
        publish(out);
      }

      void set_bot_id(std::string &&bot_id) { botId_ = bot_id; }
      void set_bot_name(std::string bot_name) { botName_ = bot_name; }

      void set_chat_id(std::string &&chat_id)
      {
        telegramUserId_ = chat_id;
        if (telegramUserId_ != "" && std::find(allowed_chat_ids_.begin(), allowed_chat_ids_.end(), telegramUserId_) == allowed_chat_ids_.end())
          allowed_chat_ids_.push_back(telegramUserId_);
      }
      std::string get_chat_id() { return telegramUserId_; }
      std::string get_bot_id() { return botId_; }
      void add_chatid(std::string &&chat_id) { allowed_chat_ids_.push_back(std::move(chat_id)); }
      // With at least one user id, only these users can send commands, in any of the allowed chats
      void add_userid(std::string &&user_id) { allowed_user_ids_.push_back(std::move(user_id)); }
      void set_api_host(std::string &&api_host) { apiHost_ = "https://" + std::move(api_host); }
      void set_bot_enable(bool enable) { enableBot_ = enable; }
      void set_send_enable(bool enable) { enableSend_ = enable; }
      void set_skip_first(bool skip) {skipFirst_= skip;}
      void set_verify_ssl(bool verify) { verifySsl_ = verify; }
      void set_keep_connection(bool keep) { keepConnection_ = keep; }
      bool get_bot_status() { return enableBot_; }
      bool get_send_status() { return enableSend_; }
      bool get_connect_error() { return connectError_;}
      std::string get_connect_error_message() { return connectErrorMessage_; }
      
      uint8_t get_queue_size() { return messages_.size();}

      const std::string &get_bot_name() { return botName_; }
      
      using on_message_callback_t = void(RemoteData &x);

      CallbackManager<on_message_callback_t> on_message_;

      void set_on_message(std::function<on_message_callback_t> &&callback)
      {
        this->on_message_.add(std::move(callback));
      }

      std::string telegramUserId_{};

      void set_bot_id_f(std::function<optional<std::string>()> &&f);
      void set_chat_id_f(std::function<optional<std::string>()> &&f);

      void ev_handler(struct mg_connection *c, int ev, void *ev_data);
     
    private:


      struct mg_mgr  mgr_;
     

      bool botRequest_{};
      bool skipFirst_{};

      struct outMessage
      {
        std::string msg;
        void *f = nullptr;
        bool state = false;
        msgtype type = mtSendMessage;
        std::string tag;
      };

      std::string apiHost_ = "https://api.telegram.org/";
      int lastMsgReceived_ = 0;
      std::string botId_ = "";
      std::string botName_ = "";

      bool enableBot_ = false;
      bool enableSend_ = true;
      bool verifySsl_ = true;
      bool keepConnection_ = false;
      std::string connectErrorMessage_{};
      bool connectError_=false;

      // HTTP keep-alive connection to the API server. getUpdates occupies its connection for
      // as long as it waits for a command. With keep_connection messages are sent over a second
      // one, otherwise a single connection is passed between the two roles.
      struct Connection
      {
        const char *name;
        struct mg_connection *c = nullptr;
        bool ready = false;          // connected, TLS handshake done
        bool busy = false;           // request sent, waiting for the response
        bool ping = false;           // the request is a keep-alive ping, not a queued message
        bool failed = false;         // error or timeout, set until closed
        bool dropped = false;        // closed by us on purpose, set until closed
        uint32_t responses = 0;      // responses received over this connection
        uint32_t since = 0;          // start of the current state (connecting, busy, idle), millis
        uint32_t timeout = 0;        // limit for the connecting and busy states, ms
        uint32_t waitStart = 0;      // no connect or request until waitStart + wait, millis
        uint32_t wait = 0;
        uint32_t limitStart = 0;     // rate limit of the server: no request until limitStart + limit
        uint32_t limit = 0;
      };
      Connection poll_{"poll"};
      Connection send_{"send"};
      Connection *opening_ = nullptr;
      uint32_t pollStopped_ = 0;     // when sending took over the connection, millis

      static const uint32_t RETRY_DELAY = 15000;     // ms, after an error
      static const uint32_t RECONNECT_DELAY = 1000;  // ms, after the server closed an idle connection
      static const uint32_t CONNECT_TIMEOUT = 20000; // ms, including the TLS handshake
      static const uint32_t SEND_TIMEOUT = 8000;     // ms, response to a message
      static const uint32_t PING_INTERVAL = 50000;   // ms, keeps the idle send connection open
      static const uint32_t IDLE_CLOSE = 2000;       // ms, send connection without keep_connection
      static const uint32_t POLL_PAUSE = 1000;       // ms, wait for more messages before getUpdates
      static const uint32_t POLL_PAUSE_MAX = 5000;   // ms, the most that messages can hold up getUpdates
      static const size_t MAX_QUEUE = 20;            // messages, then the oldest one is dropped
      static const uint32_t POLL_TIMEOUT = 50;       // seconds, the most Telegram waits in getUpdates

      void maintain(Connection &x, const Connection &other, bool wanted);
      void shareConnection(bool pending);
      void handOver(Connection &from, Connection &to);
      bool isWaiting(const Connection &x) { return millis() - x.waitStart < x.wait || millis() - x.limitStart < x.limit; }
      bool isIdle(const Connection &x);
      bool canSend(const Connection &x) { return isIdle(x) && !isWaiting(x); }
      void setBusy(Connection &x, uint32_t timeout);
      void delay(Connection &x, uint32_t ms);
      void limit(Connection &x, uint32_t seconds);
      void sendUpdatesRequest();
      void sendNextMessage();
      void sendPost(struct mg_connection *c, msgtype type, const std::string &body, const std::string &prefix = "");
      bool processResponse(const char *payload, size_t len);
      void enqueue(outMessage &&msg);
      void dropOldest();
      std::deque<outMessage> messages_;
      std::map<std::string, int> tags_; // message_id of the last message published with each tag
      std::vector<std::string> allowed_chat_ids_;
      std::vector<std::string> allowed_user_ids_;
      bool isAllowed(const RemoteData &x);
      void parseArgs(RemoteData &x);
      void processMessage(const char *payload, size_t len);
      std::unique_ptr<RemoteData> readUpdate(const char *payload, size_t len, bool &confirmed);
      // Command that is run once Telegram has confirmed that it will not send it again
      std::unique_ptr<RemoteData> held_;

      optional<std::function<optional<std::string>()>> chat_id_f_{};
      optional<std::function<optional<std::string>()>> bot_id_f_{};
    };

    template <typename... Ts>
    class TelegramPublishAction : public Action<Ts...>
    {
    public:
      TelegramPublishAction(WebNotify *parent) : parent_(parent) {}
      TEMPLATABLE_VALUE(std::string, to)
      TEMPLATABLE_VALUE(std::string, message)
      TEMPLATABLE_VALUE(std::string, reply_markup)
      TEMPLATABLE_VALUE(std::string, keyboard)
      TEMPLATABLE_VALUE(std::string, inline_keyboard)
      TEMPLATABLE_VALUE(std::string, parse_mode)
      TEMPLATABLE_VALUE(std::string, title)
      TEMPLATABLE_VALUE(std::string, tag)
      TEMPLATABLE_VALUE(bool, disable_notification)
      TEMPLATABLE_VALUE(bool, disable_web_page_preview)
      TEMPLATABLE_VALUE(bool, resize_keyboard)
      TEMPLATABLE_VALUE(bool, one_time_keyboard)
      TEMPLATABLE_VALUE(bool, force)

#if ESPHOME_VERSION_CODE >= VERSION_CODE(2025, 11, 0)
  void play(const Ts&... x) override
#else
  void play(Ts... x) override
#endif
      {
         auto y = std::make_unique<SendData>();

        y->reply_markup = this->reply_markup_.value(x...);
        if (y->reply_markup == "")
        {
          std::string keyboard = this->keyboard_.value(x...);
          if (keyboard == "none" || keyboard == "false")
            y->reply_markup = "{remove_keyboard: true}";
          else if (keyboard != "")
            y->reply_markup = "{'keyboard':" + keyboard + "}";
          else
          {
            keyboard = this->inline_keyboard_.value(x...);
            if (keyboard != "")
              y->reply_markup = "{'inline_keyboard':" + keyboard + "}";
          }
        }
        y->parse_mode = this->parse_mode_.value(x...);
        y->chat_id = this->to_.value(x...);
        if (y->chat_id == "")
          y->chat_id = this->parent_->telegramUserId_;

        y->disable_notification = this->disable_notification_.value(x...);
        y->disable_web_page_preview = this->disable_web_page_preview_.value(x...);
        y->resize_keyboard = this->resize_keyboard_.value(x...);
        y->one_time_keyboard = this->one_time_keyboard_.value(x...);

        y->text = this->message_.value(x...);
        std::string title = this->title_.value(x...);
        if (title != "")
          y->text.insert(0, title + "\n");
        y->force = this->force_.value(x...);
        y->tag = this->tag_.value(x...);
        y->type = mtSendMessage;
        this->parent_->publish(*y);
      }

    protected:
      WebNotify *parent_;
    };

    template <typename... Ts>
    class TelegramAnswerCallBackAction : public Action<Ts...>
    {
    public:
      TelegramAnswerCallBackAction(WebNotify *parent) : parent_(parent) {}
      TEMPLATABLE_VALUE(std::string, message)
      TEMPLATABLE_VALUE(std::string, callback_id)
      TEMPLATABLE_VALUE(bool, show_alert)
      TEMPLATABLE_VALUE(std::string, url)
      TEMPLATABLE_VALUE(int32_t, cache_time)

#if ESPHOME_VERSION_CODE >= VERSION_CODE(2025, 11, 0)
  void play(const Ts&... x) override
#else
  void play(Ts... x) override
#endif
      {
         auto y = std::make_unique<SendData>();
        y->callback_id = this->callback_id_.value(x...);
        y->show_alert = this->show_alert_.value(x...);
        y->text = this->message_.value(x...);
        y->url = this->url_.value(x...);
        y->cache_time = this->cache_time_.value(x...);
        y->type = mtAnswerCallbackQuery;
        this->parent_->publish(*y);
      }

    protected:
      WebNotify *parent_;
    };

    template <typename... Ts>
    class TelegramDeleteMessageAction : public Action<Ts...>
    {
    public:
      TelegramDeleteMessageAction(WebNotify *parent) : parent_(parent) {}
      TEMPLATABLE_VALUE(std::string, chat_id)
      TEMPLATABLE_VALUE(std::string, message_id)
      TEMPLATABLE_VALUE(std::string, tag)
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2025, 11, 0)
  void play(const Ts&... x) override
#else
  void play(Ts... x) override
#endif
      {
         auto y = std::make_unique<SendData>();
        y->chat_id = this->chat_id_.value(x...);
        y->message_id = this->message_id_.value(x...);
        y->tag = this->tag_.value(x...);

        y->type = mtDeleteMessage;
        this->parent_->publish(*y);
      }

    protected:
      WebNotify *parent_;
    };

    template <typename... Ts>
    class TelegramEditMessageAction : public Action<Ts...>
    {
    public:
      TelegramEditMessageAction(WebNotify *parent) : parent_(parent) {}
      TEMPLATABLE_VALUE(std::string, chat_id)
      TEMPLATABLE_VALUE(std::string, message)
      TEMPLATABLE_VALUE(std::string, inline_keyboard)
      TEMPLATABLE_VALUE(std::string, parse_mode)
      TEMPLATABLE_VALUE(std::string, title)
      TEMPLATABLE_VALUE(std::string, message_id)
      TEMPLATABLE_VALUE(std::string, tag)
      TEMPLATABLE_VALUE(bool, disable_web_page_preview)
      TEMPLATABLE_VALUE(std::string, reply_markup)

#if ESPHOME_VERSION_CODE >= VERSION_CODE(2025, 11, 0)
  void play(const Ts&... x) override
#else
  void play(Ts... x) override
#endif
      {
         auto y = std::make_unique<SendData>();
        y->chat_id = this->chat_id_.value(x...);
        y->reply_markup = this->reply_markup_.value(x...);
        if (y->reply_markup == "")
        {
          std::string keyboard = this->inline_keyboard_.value(x...);
          if (keyboard != "")
            y->reply_markup = "{'inline_keyboard':" + keyboard + "}";
        }
        y->parse_mode = this->parse_mode_.value(x...);
        y->disable_web_page_preview = this->disable_web_page_preview_.value(x...);
        y->text = this->message_.value(x...);
        y->message_id = this->message_id_.value(x...);
        y->tag = this->tag_.value(x...);
        std::string title = this->title_.value(x...);
        if (title != "")
          y->text.insert(0, title + "\n");
        y->type = mtEditMessageText;
        this->parent_->publish(*y);
      }

    protected:
      WebNotify *parent_;
    };

    template <typename... Ts>
    class TelegramEditReplyMarkupAction : public Action<Ts...>
    {
    public:
      TelegramEditReplyMarkupAction(WebNotify *parent) : parent_(parent) {}
      TEMPLATABLE_VALUE(std::string, chat_id)
      TEMPLATABLE_VALUE(std::string, message_id)
      TEMPLATABLE_VALUE(std::string, tag)
      TEMPLATABLE_VALUE(std::string, reply_markup)
      TEMPLATABLE_VALUE(std::string, inline_keyboard)
      TEMPLATABLE_VALUE(bool, disable_web_page_preview)

#if ESPHOME_VERSION_CODE >= VERSION_CODE(2025, 11, 0)
  void play(const Ts&... x) override
#else
  void play(Ts... x) override
#endif
      {

         auto y = std::make_unique<SendData>();
        y->chat_id = this->chat_id_.value(x...);
        if (y->chat_id == "")
          y->chat_id = this->parent_->telegramUserId_;
        y->reply_markup = this->reply_markup_.value(x...);
        if (y->reply_markup == "")
        {
          std::string keyboard = this->inline_keyboard_.value(x...);
          if (keyboard != "")
            y->reply_markup = "{'inline_keyboard':" + keyboard + "}";
        }
        y->disable_web_page_preview = this->disable_web_page_preview_.value(x...);
        y->message_id = this->message_id_.value(x...);
        y->tag = this->tag_.value(x...);
        y->type = mtEditMessageReplyMarkup;
        this->parent_->publish(*y);
      }

    protected:
      WebNotify *parent_;
    };

    class TelegramMessageTrigger : public Trigger<RemoteData&>
    {
    public:
      TelegramMessageTrigger(const char *cmd, TriggerType type, WebNotify *parent) : cmd_(cmd), type_(type), parent_(parent)
      {
        parent->set_on_message([this](RemoteData &x) { this->processMessage(x); });
      }

    protected:
      static bool stringsEqual(const std::string &str1, const std::string &str2)
      {
        return str1.length() == str2.length() &&
               std::equal(str1.begin(), str1.end(), str2.begin(), [](unsigned char a, unsigned char b) { return tolower(a) == tolower(b); });
      }

      // cmd_ is a list with a comma before and after each entry
      bool listed(const std::string &s) const
      {
        for (const char *p = strchr(cmd_, ','); p != nullptr; p = strchr(p + 1, ','))
          if (strncmp(p + 1, s.c_str(), s.length()) == 0 && p[1 + s.length()] == ',')
            return true;
        return false;
      }

      void processMessage(RemoteData &x)
      {
        if (x.to != "" && !stringsEqual(x.to, parent_->get_bot_name()))
          return;
        if (x.is_callback != (type_ == TriggerType::CALLBACK))
          return;
        if (type_ != TriggerType::CALLBACK && (x.cmd != "") != (type_ == TriggerType::CMD))
          return;

        if (strstr(cmd_, ",*,") != nullptr || listed(type_ == TriggerType::CMD ? x.cmd : x.text))
          this->trigger(x);
      }

      const char *cmd_;  // string literal, stays in flash
      TriggerType type_;
      WebNotify *parent_;
    };

  } // namespace web_notify
} // namespace esphome
