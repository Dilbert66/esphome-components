/*
    DSC Classic series Keybus interface

    Based on dscClassic from https://github.com/taligentx/dscKeybusInterface

    This library is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "dscClassic.h"

#include <cstring>
#include <initializer_list>

#if defined(USE_ESP32)
#include "soc/gpio_reg.h"
#include "soc/soc_caps.h"

// Interrupts can only run while the flash is being written if they don't use anything in flash. The GPIO driver
// functions are in flash, so the pins are read and set through the registers instead.
static inline __attribute__((always_inline)) bool isrReadPin(uint8_t pin)
{
#if SOC_GPIO_PIN_COUNT > 32
  if (pin >= 32)
    return (REG_READ(GPIO_IN1_REG) >> (pin - 32)) & 1;
#endif
  return (REG_READ(GPIO_IN_REG) >> pin) & 1;
}

static inline __attribute__((always_inline)) void isrWritePin(uint8_t pin, bool level)
{
#if SOC_GPIO_PIN_COUNT > 32
  if (pin >= 32)
  {
    REG_WRITE(level ? GPIO_OUT1_W1TS_REG : GPIO_OUT1_W1TC_REG, 1UL << (pin - 32));
    return;
  }
#endif
  REG_WRITE(level ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, 1UL << pin);
}

// Only allow the clock interrupt during flash writes if the timer functions it calls are in RAM (see __init__.py)
#if defined(CONFIG_GPTIMER_CTRL_FUNC_IN_IRAM) &&                                                                       \
    (defined(CONFIG_GPTIMER_ISR_CACHE_SAFE) || defined(CONFIG_GPTIMER_ISR_IRAM_SAFE))
#define DSC_CLOCK_INTR_FLAGS ESP_INTR_FLAG_IRAM
#else
#define DSC_CLOCK_INTR_FLAGS 0
#endif

#define ISR_LOCK() portENTER_CRITICAL_ISR(&mux_)
#define ISR_UNLOCK() portEXIT_CRITICAL_ISR(&mux_)
#else
#define isrReadPin(pin) (digitalRead(pin) == HIGH)
#define isrWritePin(pin, level) digitalWrite(pin, level)
#define ISR_LOCK()
#define ISR_UNLOCK()
#endif

namespace
{
constexpr uint32_t SAMPLE_DELAY = 250;        // us. Data can be up to 160us late after a clock change.
constexpr uint32_t FRAME_GAP = 2000;          // us. The clock is high for longer than this between frames.
constexpr uint32_t CONNECTION_TIMEOUT = 3000; // ms
constexpr uint32_t KEY_GAP = 50;              // ms between keys
constexpr uint32_t ALARM_KEY_GAP = 500;       // ms after a fire, aux or panic key

struct KeyCode
{
  char key;
  uint8_t code;
};
const KeyCode KEY_CODES[] = {{'0', 0xD7}, {'1', 0xBE}, {'2', 0xDE}, {'3', 0xEE}, {'4', 0xBD},
                             {'5', 0xDD}, {'6', 0xED}, {'7', 0xBB}, {'8', 0xDB}, {'9', 0xEB},
                             {'*', 0xB7}, {'#', 0xE7}, {'F', 0x3F}, {'A', 0x5F}, {'P', 0x6F}};

#if defined(USE_ESP8266)
dscClassicInterface *isrInstance; // the timer callback has no argument
#endif
} // namespace

#if defined(USE_ESP32)
static bool IRAM_ATTR classicDataInterrupt(gptimer_handle_t, const gptimer_alarm_event_data_t *, void *arg)
{
  static_cast<dscClassicInterface *>(arg)->dataInterrupt();
  return false;
}
#else
static void IRAM_ATTR classicDataInterrupt()
{
  if (isrInstance != nullptr)
    isrInstance->dataInterrupt();
}
#endif

static void IRAM_ATTR classicClockInterrupt(void *arg) { static_cast<dscClassicInterface *>(arg)->clockInterrupt(); }

void dscClassicInterface::lock()
{
#if defined(USE_ESP32)
  portENTER_CRITICAL(&mux_);
#else
  noInterrupts();
#endif
}

void dscClassicInterface::unlock()
{
#if defined(USE_ESP32)
  portEXIT_CRITICAL(&mux_);
#else
  interrupts();
#endif
}

void dscClassicInterface::begin(uint8_t clockPin, uint8_t readPin, uint8_t pc16Pin, uint8_t writePin, bool invertWrite)
{
  if (running)
    return;
  clockPin_ = clockPin;
  readPin_ = readPin;
  pc16Pin_ = pc16Pin;
  writePin_ = writePin;
  invertWrite_ = invertWrite;

#if defined(USE_ESP32)
  for (const uint8_t pin : {clockPin_, readPin_, pc16Pin_})
  {
    gpio_reset_pin((gpio_num_t)pin); // this turns the pullup on
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode((gpio_num_t)pin, GPIO_FLOATING);
  }
  if (writePin_ != CLASSIC_NO_PIN)
  {
    gpio_reset_pin((gpio_num_t)writePin_);
    gpio_set_pull_mode((gpio_num_t)writePin_, GPIO_FLOATING);
    isrWritePin(writePin_, !invertWrite_); // set the idle level first, so that the data line isn't pulled low
    gpio_set_direction((gpio_num_t)writePin_, GPIO_MODE_OUTPUT);
  }

  gptimer_config_t timerConfig = {};
  timerConfig.clk_src = GPTIMER_CLK_SRC_DEFAULT;
  timerConfig.direction = GPTIMER_COUNT_UP;
  timerConfig.resolution_hz = 1000000; // 1 tick = 1us
  gptimer_alarm_config_t alarmConfig = {};
  alarmConfig.alarm_count = SAMPLE_DELAY;
  gptimer_event_callbacks_t callbacks = {};
  callbacks.on_alarm = classicDataInterrupt;
  ESP_ERROR_CHECK(gptimer_new_timer(&timerConfig, &timer_));
  ESP_ERROR_CHECK(gptimer_set_alarm_action(timer_, &alarmConfig));
  ESP_ERROR_CHECK(gptimer_register_event_callbacks(timer_, &callbacks, this));
  ESP_ERROR_CHECK(gptimer_enable(timer_));

  // Fails if another component has already installed it. The interrupt then works, but not during flash writes.
  gpio_install_isr_service(DSC_CLOCK_INTR_FLAGS);
  gpio_set_intr_type((gpio_num_t)clockPin_, GPIO_INTR_ANYEDGE);
  gpio_isr_handler_add((gpio_num_t)clockPin_, classicClockInterrupt, this);
  gpio_intr_enable((gpio_num_t)clockPin_);
#else
  pinMode(clockPin_, INPUT);
  pinMode(readPin_, INPUT);
  pinMode(pc16Pin_, INPUT);
  if (writePin_ != CLASSIC_NO_PIN)
  {
    digitalWrite(writePin_, !invertWrite_);
    pinMode(writePin_, OUTPUT);
  }
  isrInstance = this;
  timer1_isr_init();
  timer1_attachInterrupt(classicDataInterrupt);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_SINGLE);
  attachInterruptArg(digitalPinToInterrupt(clockPin_), classicClockInterrupt, this, CHANGE);
#endif
  running = true;
}

void dscClassicInterface::stop()
{
  if (!running)
    return;
    // Stops the clock interrupt first, because it uses the timer
#if defined(USE_ESP32)
  gpio_intr_disable((gpio_num_t)clockPin_);
  gpio_isr_handler_remove((gpio_num_t)clockPin_);
  gptimer_stop(timer_); // fails if it isn't counting, which is fine
  gptimer_disable(timer_);
  gptimer_del_timer(timer_);
  timer_ = nullptr;
#else
  detachInterrupt(digitalPinToInterrupt(clockPin_));
  timer1_disable();
  timer1_detachInterrupt();
#endif
  if (writePin_ != CLASSIC_NO_PIN)
    isrWritePin(writePin_, !invertWrite_); // a key may have been cut off
  running = false;
  keybusConnected = false;
  writePending_ = writing_ = writeActive_ = false;
  writeHead_ = writeTail_ = 0;
  bitCount_ = 0;
  keyBitCount_ = 8;
}

uint8_t dscClassicInterface::keyCode(char key)
{
  if (key >= 'a' && key <= 'z')
    key -= 'a' - 'A';
  for (const auto &k : KEY_CODES)
  {
    if (k.key == key)
      return k.code;
  }
  return 0xFF;
}

char dscClassicInterface::keyChar(uint8_t code)
{
  for (const auto &k : KEY_CODES)
  {
    if (k.code == code)
      return k.key;
  }
  return '\0';
}

void dscClassicInterface::loop()
{
  const uint32_t now = esphome::millis();

  if (frameCount_ != lastFrameCount_)
  {
    lastFrameCount_ = frameCount_;
    lastFrameTime_ = now;
    keybusConnected = true;
  }
  else if (keybusConnected && now - lastFrameTime_ > CONNECTION_TIMEOUT)
  {
    keybusConnected = false;
    // Don't send old keys when the panel comes back
    lock();
    writePending_ = false;
    unlock();
    writeActive_ = false;
    writeHead_ = writeTail_ = 0;
  }

  // Sends the next key once the panel had time to handle the last one
  if (writeActive_ && !writePending_)
  {
    writeActive_ = false;
    writeTime_ = now;
  }
  if (!writeActive_ && writeHead_ != writeTail_ && now - writeTime_ > writeGap_)
  {
    const char key = writeBuffer_[writeTail_];
    writeBuffer_[writeTail_] = 0;
    writeTail_ = (writeTail_ + 1) % CLASSIC_WRITE_BUFFER;
    writeGap_ = (key == 'F' || key == 'A' || key == 'P') ? ALARM_KEY_GAP : KEY_GAP;
    writeActive_ = true;
    lock();
    writeKey_ = keyCode(key);
    writePending_ = true;
    unlock();
  }
}

bool dscClassicInterface::write(const char *keys)
{
  if (!keybusConnected || writePin_ == CLASSIC_NO_PIN)
    return false;

  size_t count = 0;
  for (const char *k = keys; *k != '\0'; k++)
    count += keyCode(*k) != 0xFF;
  const size_t used = (writeHead_ + CLASSIC_WRITE_BUFFER - writeTail_) % CLASSIC_WRITE_BUFFER;
  if (count > CLASSIC_WRITE_BUFFER - 1 - used)
    return false; // a part of an access code is of no use

  for (const char *k = keys; *k != '\0'; k++)
  {
    const uint8_t code = keyCode(*k);
    if (code == 0xFF)
      continue;
    writeBuffer_[writeHead_] = keyChar(code);
    writeHead_ = (writeHead_ + 1) % CLASSIC_WRITE_BUFFER;
  }
  return true;
}

bool dscClassicInterface::readFrame(DscClassicFrame &frame)
{
  lock();
  const bool available = frameHead_ != frameTail_;
  uint32_t panel = 0, pc16 = 0;
  uint8_t bits = 0;
  if (available)
  {
    panel = panelBuffer_[frameTail_];
    pc16 = pc16Buffer_[frameTail_];
    bits = bitCountBuffer_[frameTail_];
    frameTail_ = (frameTail_ + 1) % CLASSIC_FRAME_BUFFER;
  }
  unlock();
  if (!available)
    return false;
  frame.extended = bits == CLASSIC_PC3000_FRAME_BITS;
  frame.zones2 = panel >> 16; // the other sizes have 0 here
  frame.zones = panel >> 8;
  frame.lights = panel & 0xFF;
  frame.pc16Zones = pc16 >> 8;
  frame.pc16Status = pc16 & 0xFF;
  return true;
}

bool dscClassicInterface::readKey(char &key)
{
  key = '\0';
  bool available = true;
  while (available && key == '\0') // skips codes that aren't a key
  {
    uint8_t code = 0xFF;
    lock();
    available = keyHead_ != keyTail_;
    if (available)
    {
      code = keyBuffer_[keyTail_];
      keyTail_ = (keyTail_ + 1) % CLASSIC_KEY_BUFFER;
    }
    unlock();
    key = keyChar(code);
  }
  return key != '\0';
}

// ---------------------------------------------------------------------------------------------------
// Interrupts
//
// The panel sends a bit while the clock is high, and the keypads while it is low. A frame has 16 of each, or 24
// from a PC3000. Keypads use the first 8. The clock is
// high for longer during the last bit, and the next frame starts when it goes low again.
// ---------------------------------------------------------------------------------------------------

// The clock changed: has the data line read a bit later, and writes our own keys.
void IRAM_ATTR dscClassicInterface::clockInterrupt()
{
#if defined(USE_ESP32)
  gptimer_set_raw_count(timer_, 0);
  gptimer_start(timer_);
#else
  timer1_write(SAMPLE_DELAY * 5); // 5 ticks per us
#endif

  ISR_LOCK();
  if (isrReadPin(clockPin_))
  {
    if (writePin_ != CLASSIC_NO_PIN)
      isrWritePin(writePin_, !invertWrite_); // releases the data line
    clockHighStart_ = esphome::micros();
  }
  else
  {
    if (esphome::micros() - clockHighStart_ > FRAME_GAP)
    {
      newFrame_ = true;
      writing_ = writePending_;
      writeBit_ = 0;
    }
    if (writing_)
    {
      if (!((writeKey_ >> (7 - writeBit_)) & 1))
        isrWritePin(writePin_, invertWrite_); // pulls the data line low
      if (++writeBit_ == 8)
      {
        writing_ = false;
        writePending_ = false;
      }
    }
  }
  ISR_UNLOCK();
}

// Reads the data lines
void IRAM_ATTR dscClassicInterface::dataInterrupt()
{
#if defined(USE_ESP32)
  gptimer_stop(timer_);
#endif

  ISR_LOCK();
  if (isrReadPin(clockPin_))
  {
    panelBits_ = (panelBits_ << 1) | (isrReadPin(readPin_) ? 1 : 0);
    pc16Bits_ = (pc16Bits_ << 1) | (isrReadPin(pc16Pin_) ? 1 : 0);
    if (bitCount_ < 255)
      bitCount_++;
  }
  else
  {
    if (newFrame_)
    {
      newFrame_ = false;
      finishFrame();
    }
    if (keyBitCount_ < 8)
    {
      keyBits_ = (keyBits_ << 1) | (isrReadPin(readPin_) ? 1 : 0);
      if (++keyBitCount_ == 8 && keyBits_ != 0xFF)
      {
        const uint8_t next = (keyHead_ + 1) % CLASSIC_KEY_BUFFER;
        if (next != keyTail_)
        {
          keyBuffer_[keyHead_] = keyBits_;
          keyHead_ = next;
        }
      }
    }
  }
  ISR_UNLOCK();
}

// Queues the frame if it is new. The Keybus has no checksum, so a frame has to be received twice in a row.
void IRAM_ATTR dscClassicInterface::finishFrame()
{
  if (bitCount_ == CLASSIC_FRAME_BITS || bitCount_ == CLASSIC_PC3000_FRAME_BITS)
  {
    frameCount_ = frameCount_ + 1;
    const bool repeated = bitCount_ == previousBitCount_ && panelBits_ == previousPanel_ && pc16Bits_ == previousPC16_;
    previousBitCount_ = bitCount_;
    previousPanel_ = panelBits_;
    previousPC16_ = pc16Bits_;
    if (repeated && (bitCount_ != queuedBitCount_ || panelBits_ != queuedPanel_ || pc16Bits_ != queuedPC16_))
    {
      const uint8_t next = (frameHead_ + 1) % CLASSIC_FRAME_BUFFER;
      if (next == frameTail_)
        bufferOverflow = true; // it is queued later if the panel still sends it
      else
      {
        panelBuffer_[frameHead_] = panelBits_;
        pc16Buffer_[frameHead_] = pc16Bits_;
        bitCountBuffer_[frameHead_] = bitCount_;
        frameHead_ = next;
        queuedPanel_ = panelBits_;
        queuedPC16_ = pc16Bits_;
        queuedBitCount_ = bitCount_;
      }
    }
  }
  else if (bitCount_ != 0)
    badFrameBits = bitCount_;

  panelBits_ = pc16Bits_ = 0;
  bitCount_ = 0;
  keyBits_ = keyBitCount_ = 0;
}
