/*
    DSC Keybus Interface

    https://github.com/taligentx/dscKeybusInterface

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

#include "dscKeybus.h"
#include "esphome/core/log.h"
#if !defined(IRAM_ATTR)
#define IRAM_ATTR
#endif

#if defined(ESP32)
#include "soc/gpio_reg.h"
#include "soc/soc_caps.h"

// Interrupts can only run while the flash is being written if they don't use anything in flash. The GPIO driver
// functions are in flash, so the pins are read and set through the registers instead.
static inline __attribute__((always_inline)) bool isrReadPin(byte pin)
{
#if SOC_GPIO_PIN_COUNT > 32
  if (pin >= 32)
    return (REG_READ(GPIO_IN1_REG) >> (pin - 32)) & 1;
#endif
  return (REG_READ(GPIO_IN_REG) >> pin) & 1;
}

static inline __attribute__((always_inline)) void isrWritePin(byte pin, bool level)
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
#elif defined(ESP8266)
// The same for the ESP8266: digitalWrite() calls stopWaveform() and _stopPWM(), which ESPHome replaces with functions
// in flash. Not inline, because there is little instruction RAM.
static __attribute__((noinline)) bool IRAM_ATTR isrReadPin(byte pin)
{
  return pin < 16 ? (GPI >> pin) & 1 : GP16I & 1;
}

static __attribute__((noinline)) void IRAM_ATTR isrWritePin(byte pin, bool level)
{
  if (pin >= 16)
    GP16O = level;
  else if (level)
    GPOS = 1UL << pin;
  else
    GPOC = 1UL << pin;
}
#else
#define isrReadPin(pin) (digitalRead(pin) == HIGH)
#define isrWritePin(pin, level) digitalWrite(pin, level)
#endif

dscKeybusInterface *dscKeybusInterfacePtr; // there is only ever going to be one instance so we can use a global pointer

//Callback functions to the gpio and timer interrupts.  I prefer to send the class instance pointer  when possible via the available argument for the callback
//which saves using a global pointer back to the class.  It's a moot effort since we only ever instantiate one class instance but what the heck..
#ifdef USE_RP2040
void IRAM_ATTR dscClockInterrupt_cb()
{

  if (dscKeybusInterfacePtr != NULL)
    dscKeybusInterfacePtr->dscClockInterrupt();
}
#else
void IRAM_ATTR dscClockInterrupt_cb(void *args)
{
  dscKeybusInterface *ptr = reinterpret_cast<dscKeybusInterface *>(args);
  if (ptr != NULL)
    ptr->dscClockInterrupt();
}
#endif

#if defined(ESP32)
bool IRAM_ATTR dscDataInterrupt_cb(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *user_data)
{
  dscKeybusInterface *ptr =
      reinterpret_cast<dscKeybusInterface *>(user_data); //use class pointer passed as argument since we can
  if (ptr != NULL)
    ptr->dscDataInterrupt();
  return true;
}
#else
void IRAM_ATTR dscDataInterrupt_cb()
{
  //use a global pointer to the class as the Arduino timers do not support passing args to isr callbacks
  if (dscKeybusInterfacePtr != NULL)
    dscKeybusInterfacePtr->dscDataInterrupt();
}
#endif

dscKeybusInterface::dscKeybusInterface(byte setClockPin, byte setReadPin, byte setWritePin, bool setInvertWrite)
{
  dscKeybusInterfacePtr = this;
  if (setClockPin != 255 && setReadPin != 255)
  {
    dscClockPin = setClockPin;
    dscReadPin = setReadPin;
    dscWritePin = setWritePin;
    invertWrite = setInvertWrite;
    if (dscWritePin != 255)
      virtualKeypad = true;
  }
  if (dscWritePin == dscReadPin)
    invertWrite = false;
  processRedundantData = true;
  displayTrailingBits = false;
  processModuleData = false;
  currentDefaultPartition = 1;
  pauseStatus = false;
  running = false;
  firstrun = true;

  // start expander

#if !defined(DISABLE_EXPANDER)
  maxFields05 = 4;
  maxFields11 = 4;
  enableModuleSupervision = false;
  maxZones = 32;
  for (int x = 0; x < 6; x++)
  { //clear all statuses
    moduleSlots[x] = 0xff;
  }
#endif
  //end expander

#if defined(ESP32)
  timer1Mux = portMUX_INITIALIZER_UNLOCKED;
#endif // ESP32
}

void dscKeybusInterface::begin(byte setClockPin, byte setReadPin, byte setWritePin, bool setInvertWrite)
{

  if (setClockPin != 255 && setReadPin != 255)
  {
    dscClockPin = setClockPin;
    dscReadPin = setReadPin;
    dscWritePin = setWritePin;
    invertWrite = setInvertWrite;
    virtualKeypad = false;
    if (dscWritePin != 255)
      virtualKeypad = true;
  }

  if (dscWritePin == dscReadPin)
  {
#if defined(USE_ESP_IDF) || defined(ESP32)
    pinModeEsp32((gpio_num_t)dscClockPin, GPIO_MODE_INPUT, true);          //with pullup
    pinModeEsp32((gpio_num_t)dscReadPin, GPIO_MODE_INPUT_OUTPUT_OD, true); //with pullup, bi-directional with open-drain
#elif defined(ESP8266)
    pinMode8266(dscClockPin, INPUT_PULLUP);
    pinMode8266(dscReadPin, INPUT_OUTPUT_OPEN_DRAIN); //includes pullup
#else
    pinMode(dscClockPin, INPUT_PULLUP);
    pinMode(dscReadPin, INPUT_PULLUP);
#endif
    invertWrite = false;
  }
  else
  {
#if defined(USE_ESP_IDF) || defined(ESP32)
    pinModeEsp32((gpio_num_t)dscClockPin, GPIO_MODE_INPUT, false); //no pullup
    pinModeEsp32((gpio_num_t)dscReadPin, GPIO_MODE_INPUT, false);  //no pullup
#else
    pinMode(dscClockPin, INPUT);
    pinMode(dscReadPin, INPUT);
#endif
    if (virtualKeypad)
    {
#if defined(USE_ESP_IDF) || defined(ESP32)
      pinModeEsp32((gpio_num_t)dscWritePin, GPIO_MODE_OUTPUT, false);
#else
      pinMode(dscWritePin, OUTPUT);
#endif
    }
  }

// Platform-specific timers trigger a read of the data line 250us after the Keybus clock changes
#if defined(ESP8266)
  timer1_isr_init();
  timer1_attachInterrupt(dscDataInterrupt_cb);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_SINGLE);
#elif defined(ESP32)
  gptimer_config_t timer_config = {
      .clk_src = GPTIMER_CLK_SRC_DEFAULT, // Select the default clock source
      .direction = GPTIMER_COUNT_UP,      // Counting direction is up
      .resolution_hz = 1000000,           // Resolution is 1 MHz, i.e., 1 tick equals 1 microsecond
  };

  gptimer_alarm_config_t alarm_config = {
      .alarm_count = 250, // Set the actual alarm period, since the resolution is 1us, 250 is 250us
  };

  gptimer_event_callbacks_t cbs = {
      .on_alarm = dscDataInterrupt_cb, // Call the user callback function when the alarm event occurs
  };

  gptimer_new_timer(&timer_config, &gptimer);
  gptimer_set_alarm_action(gptimer, &alarm_config);
  gptimer_register_event_callbacks(gptimer, &cbs, this);
  gptimer_enable(gptimer);
#endif // ESP32

// Generates an interrupt when the Keybus clock rises or falls - requires a hardware interrupt pin on Arduino/AVR
#if defined(USE_ESP_IDF) || defined(ESP32)
  // Fails if another component has already installed it. The interrupt then works, but not during flash writes.
  gpio_install_isr_service(DSC_CLOCK_INTR_FLAGS);
  gpio_set_intr_type((gpio_num_t)dscClockPin, GPIO_INTR_ANYEDGE);
  gpio_isr_handler_add((gpio_num_t)dscClockPin, dscClockInterrupt_cb, this);
#else
#ifdef USE_RP2040
  attachInterrupt(digitalPinToInterrupt(dscClockPin), dscClockInterrupt_cb, CHANGE);
#else
  attachInterruptArg(digitalPinToInterrupt(dscClockPin), dscClockInterrupt_cb, this, CHANGE);
#endif
#endif

#if !defined(DISABLE_EXPANDER)
  if (maxZones > 32)
  {
    maxFields05 = 6;
    maxFields11 = 6;
  }
  else
  {
    maxFields05 = 4;
    maxFields11 = 4;
  }
#endif
  running = true;
  firstrun = false;
}

void dscKeybusInterface::stop()
{

  // Stops the clock interrupt first, because it uses the timer
#if defined(USE_ESP_IDF) || defined(ESP32)
  gpio_intr_disable((gpio_num_t)dscClockPin);
  gpio_isr_handler_remove((gpio_num_t)dscClockPin);
#else
  detachInterrupt(digitalPinToInterrupt(dscClockPin));
#endif

#if defined(ESP8266)
  timer1_disable();
  timer1_detachInterrupt();
#elif defined(ESP32)
  gptimer_stop(gptimer);
  gptimer_disable(gptimer);
  gptimer_del_timer(gptimer);
#endif

  // Resets the panel capture data and counters
  panelBufferLength = 0;
  for (byte i = 0; i < dscReadSize; i++)
    isrPanelData[i] = 0;
  isrPanelBitTotal = 0;
  isrPanelBitCount = 0;
  isrPanelByteCount = 0;

  // Resets the keypad and module capture data
  for (byte i = 0; i < dscReadSize; i++)
    isrModuleData[i] = 0;
  running = false;
}

bool dscKeybusInterface::loop()
{

// Checks if Keybus data is detected and sets a status flag if data is not detected for 3s
#if defined(ESP32)

  portENTER_CRITICAL(&timer1Mux);

#else
  noInterrupts();
#endif

  if (millis() - keybusTime > 3000)
    keybusConnected = false; // keybusTime is set in dscDataInterrupt() when the clock resets
  else
    keybusConnected = true;

#if defined(ESP32)

  portEXIT_CRITICAL(&timer1Mux);

#else
  interrupts();
#endif

  if (previousKeybus != keybusConnected)
  {
    previousKeybus = keybusConnected;
    keybusChanged = true;
    if (!pauseStatus)
      statusChanged = true;
    if (!keybusConnected)
    {
      clearPendingKeys();
      return true;
    }
  }

  // Skips processing if the panel data buffer is empty
  if (panelBufferLength == 0)
    return false;

  // Copies data from the buffer to panelData[]
  static byte panelBufferIndex = 1;
  byte dataIndex = panelBufferIndex - 1;
  for (byte i = 0; i < dscReadSize; i++)
    panelData[i] = panelBuffer[dataIndex][i];
  panelBitCount = panelBufferBitCount[dataIndex];
  panelByteCount = panelBufferByteCount[dataIndex];
  panelBufferIndex++;

// Resets counters when the buffer is cleared
#if defined(ESP32)
  portENTER_CRITICAL(&timer1Mux);
#else
  noInterrupts();
#endif

  if (panelBufferIndex > panelBufferLength)
  {
    panelBufferIndex = 1;
    panelBufferLength = 0;
  }

#if defined(ESP32)
  portEXIT_CRITICAL(&timer1Mux);
#else
  interrupts();
#endif

  // Waits at startup for the 0x05 status command or a command with valid CRC data to eliminate spurious data.
  static bool startupCycle = true;
  if (startupCycle)
  {
    if (panelData[0] == 0)
      return false;
    else if (panelData[0] == DSC_CMD_STATUS || panelData[0] == DSC_CMD_STATUS_P5_8)
    {
      if (panelByteCount == 6)
        keybusVersion1 = true;
      startupCycle = false;
#if !defined(DISABLE_EXPANDER)
      updateModules();
#endif
    }
    else if (!validCRC())
      return false;
  }

  // Skips redundant data sent constantly while in installer programming
  static byte previousCmd0A[dscReadSize];
  static byte previousCmd0F[dscReadSize];
  static byte previousCmdE6_20[dscReadSize];
  static byte previousCmdE6_21[dscReadSize];
  switch (panelData[0])
  {
  case DSC_CMD_STATUS_PROG_P1: // Partition 1 status in programming
    if (redundantPanelData(previousCmd0A, panelData))
      return false;
    break;

  case DSC_CMD_STATUS_PROG_P2: // Partition 2 status in programming
    if (redundantPanelData(previousCmd0F, panelData))
      return false;
    break;

  case DSC_CMD_EXTENDED:
    if (panelData[2] == DSC_SUB_STATUS_PROG_P1 && redundantPanelData(previousCmdE6_20, panelData))
      return false; // Partition 1 status in programming, zone lights 33-64
    if (panelData[2] == DSC_SUB_STATUS_PROG_P2 && redundantPanelData(previousCmdE6_21, panelData))
      return false; // Partition 2 status in programming
    break;
  }
  if (dscPartitions > 4)
  {
    static byte previousCmdE6_03[dscReadSize];
    if (panelData[0] == DSC_CMD_EXTENDED && panelData[2] == DSC_SUB_STATUS_P5_8 &&
        redundantPanelData(previousCmdE6_03, panelData, 8))
      return false; // Status in alarm/programming, partitions 5-8
  }

#if defined(ESP8266) || defined(ESP32)
#if defined(USE_ESP_IDF)
  taskYIELD();
#else
  yield();
#endif
#endif

  // Processes valid panel data
  switch (panelData[0])
  {
  case DSC_CMD_STATUS:                                   // Panel status: partitions 1-4
  case DSC_CMD_STATUS_P5_8: processPanelStatus(); break; // Panel status: partitions 5-8
  case DSC_CMD_PANEL_CONFIG: processPanel_0x16(); break; // Panel configuration
  case DSC_CMD_ZONES_1_8: processPanel_0x27(); break;    // Panel status and zones 1-8 status
  case DSC_CMD_ZONES_9_16: processPanel_0x2D(); break;   // Panel status and zones 9-16 status
  case DSC_CMD_ZONES_17_24: processPanel_0x34(); break;  // Panel status and zones 17-24 status
  case DSC_CMD_ZONES_25_32: processPanel_0x3E(); break;  // Panel status and zones 25-32 status
  case DSC_CMD_LCD_DISPLAY: processPanel_0x6E(); break;  // Program field output
  case DSC_CMD_PGM_OUTPUTS: processPanel_0x87(); break;  // PGM outputs
  case DSC_CMD_EVENT_P1_2: processPanel_0xA5(); break;   // Date, time, system status messages - partitions 1-2
  case DSC_CMD_EXTENDED:
    if (dscPartitions > 2)
      processPanel_0xE6();
    break; // Extended status command split into multiple subcommands to handle up to 8 partitions/64 zones
  case DSC_CMD_EVENT_P1_8:
    if (dscPartitions > 2)
      processPanel_0xEB();
    break; // Date, time, system status messages - partitions 1-8
  }

  return true;
}

bool dscKeybusInterface::handleModule()
{
  if (!moduleDataCaptured)
    return false;
  moduleDataCaptured = false;

  if (moduleBitCount < 8)
    return false;

  // Determines if a keybus message is a response to a panel command
  switch (moduleCmd)
  {
  case DSC_CMD_MODULE_SUPERVISION:
  case DSC_CMD_KEYPAD_ZONE_QUERY: queryResponse = true; break;
  default: queryResponse = false; break;
  }

  return true;
}

// Keys are only accepted while the panel is connected, so that they can't be sent much later than they were typed.
bool dscKeybusInterface::canSendKeys()
{
  if (keybusConnected)
    return true;
  ESP_LOGW("dscKeybus", "Not sending keys: the panel is not connected");
  return false;
}

// Keeps the interrupts from using data while it is being changed
void dscKeybusInterface::lockInterrupts()
{
#if defined(ESP32)
  portENTER_CRITICAL(&timer1Mux);
#else
  noInterrupts();
#endif
}

void dscKeybusInterface::unlockInterrupts()
{
#if defined(ESP32)
  portEXIT_CRITICAL(&timer1Mux);
#else
  interrupts();
#endif
}

// Adds to the write queue from outside the interrupts, which can also add to it
bool dscKeybusInterface::queueWrite(byte *keys, byte partition, byte len, bool alarm)
{
  lockInterrupts();
  const bool queued = writeCharsToQueue(keys, partition, len, alarm);
  unlockInterrupts();
  if (!queued)
    ESP_LOGE("dscKeybus", "Not sending a %s: the queue is full", len == 1 ? "key" : "request");
  return queued;
}

bool dscKeybusInterface::queueHasRoom(size_t keys, int partition)
{
  const writeQueueBuffer &queue = writeQueues[writeQueueCount > 1 && partition > 4 ? 1 : 0];
  return (queue.inIdx + writeQueueSize - queue.outIdx) % writeQueueSize + keys < writeQueueSize;
}

// Removes all keys that were not sent yet. Called when the connection with the panel is lost.
// Zone updates and the request to set the clock (more than 1 byte) stay queued, because the panel still needs them.
void dscKeybusInterface::clearPendingKeys()
{
#if defined(ESP32)
  portENTER_CRITICAL(&timer1Mux);
#else
  noInterrupts();
#endif

  // Stops the write that was in progress. An update is put back in its queue, unless that has filled up since.
  if (writeDataPending)
  {
    for (byte q = 0; q < writeQueueCount; q++)
    {
      writeQueueBuffer &queue = writeQueues[q];
      const byte last = (queue.outIdx + writeQueueSize - 1) % writeQueueSize;
      if (writeBuffer == (byte *)queue.items[last].data && last != queue.inIdx)
        queue.outIdx = last;
    }
#if !defined(DISABLE_EXPANDER)
    // The same for a zone change
    for (int x = 0; x < moduleIdx; x++)
    {
      moduleType &module = modules[x];
      const byte last = (module.changeOut + moduleQueueSize - 1) % moduleQueueSize;
      if (writeBuffer == module.faultBuffer && last != module.changeIn &&
          !memcmp(module.changes[last], module.faultBuffer, 5))
        module.changeOut = last;
    }
#endif
  }
#if !defined(DISABLE_EXPANDER)
  for (int x = 0; x < moduleIdx; x++)
    modules[x].requests = 0; // ask again when the panel is back
#endif
  writeDataPending = false;
  writeStart = false;
  writeAlarm = false;

  // Stops sending or reading a program field
  pending70 = false;
  pending6E = false;

  for (byte q = 0; q < writeQueueCount; q++)
  {
    writeQueueBuffer &queue = writeQueues[q];
    byte kept = queue.outIdx;
    for (byte i = queue.outIdx; i != queue.inIdx; i = (i + 1) % writeQueueSize)
    {
      if (queue.items[i].len == 1)
        continue;
      if (kept != i)
        queue.items[kept] = queue.items[i];
      kept = (kept + 1) % writeQueueSize;
    }
    queue.inIdx = kept;
  }

#if defined(ESP32)
  portEXIT_CRITICAL(&timer1Mux);
#else
  interrupts();
#endif
}

// Sets up writes for multiple keys sent as a char array
void dscKeybusInterface::write(const char *receivedKeys, int partition)
{
  if (!canSendKeys())
    return;
  if (partition < 1)
    partition = currentDefaultPartition;
  const size_t count = strlen(receivedKeys);
  if (!queueHasRoom(count, partition))
  {
    ESP_LOGE("dscKeybus", "Not sending %u keys: the queue is full", (unsigned)count);
    return;
  }
  for (size_t x = 0; x < count; x++)
  {
    write(receivedKeys[x], partition);
  }
}

// Specifies the key value to be written by dscClockInterrupt() and selects the write partition.
void dscKeybusInterface::write(const char receivedKey, int partition)
{
  if (!canSendKeys())
    return;

  static bool setPartition;
  // Sets the write partition if set by virtual keypad key '/'
  if (partition < 1)
    partition = currentDefaultPartition;
  if (setPartition)
  {
    setPartition = false;
    if (receivedKey >= '1' && receivedKey <= '8')
    {
      currentDefaultPartition = receivedKey - 48;
    }
    return;
  }

  // Sets the binary to write for virtual keypad keys

  bool validKey = true;
  bool isAlarm = false;
  // Skips writing to disabled partitions or partitions not specified in dscKeybusInterface.h
  if (disabled[partition - 1] || dscPartitions < partition)
  {
    switch (receivedKey)
    {
    case '/':
      setPartition = true;
      validKey = false;
      break;
    }
    return;
  }

  // Sets binary for virtual keypad keys
  else
  {
    switch (receivedKey)
    {
    case '/':
      setPartition = true;
      validKey = false;
      break;
    case '0': writeKey = DSC_KEY_0; break;
    case '1': writeKey = DSC_KEY_1; break;
    case '2': writeKey = DSC_KEY_2; break;
    case '3': writeKey = DSC_KEY_3; break;
    case '4': writeKey = DSC_KEY_4; break;
    case '5': writeKey = DSC_KEY_5; break;
    case '6': writeKey = DSC_KEY_6; break;
    case '7': writeKey = DSC_KEY_7; break;
    case '8': writeKey = DSC_KEY_8; break;
    case '9': writeKey = DSC_KEY_9; break;
    case '*': writeKey = DSC_KEY_STAR; break;
    case '#': writeKey = DSC_KEY_POUND; break;
    case 'f':
    case 'F':
      writeKey = DSC_KEY_FIRE;
      isAlarm = true;
      break; // Keypad fire alarm
    case 'b':
    case 'B': writeKey = DSC_KEY_EVENT_BUFFER; break; // Enter event buffer
    case '>': writeKey = DSC_KEY_RIGHT; break;        // Event buffer right arrow
    case '<': writeKey = DSC_KEY_LEFT; break;         // Event buffer left arrow
    case 'l':
    case 'L': writeKey = DSC_KEY_LCD_DATA; break; // LCD keypad data request
    case 's':
    case 'S':
      writeKey = DSC_KEY_STAY;
      writeAccessCode[partition - 1] = true;
      break; // Arm stay
    case 'w':
    case 'W':
      writeKey = DSC_KEY_AWAY;
      writeAccessCode[partition - 1] = true;
      break; // Arm away
    case 'n':
    case 'N':
      writeKey = DSC_KEY_NO_ENTRY_DELAY;
      writeAccessCode[partition - 1] = true;
      break; // Arm with no entry delay (night arm)
    case 'a':
    case 'A':
      writeKey = DSC_KEY_AUX;
      isAlarm = true;
      break; // Keypad auxiliary alarm
    case 'c':
    case 'C': writeKey = DSC_KEY_CHIME; break; // Door chime
    case 'r':
    case 'R': writeKey = DSC_KEY_RESET; break; // Reset
    case 'p':
    case 'P':
      writeKey = DSC_KEY_PANIC;
      isAlarm = true;
      break; // Keypad panic alarm
    case 'x':
    case 'X': writeKey = DSC_KEY_EXIT; break; // Exit
    case '[':
      writeKey = DSC_KEY_OUTPUT_1;
      writeAccessCode[partition - 1] = true;
      break; // Command output 1
    case ']':
      writeKey = DSC_KEY_OUTPUT_2;
      writeAccessCode[partition - 1] = true;
      break; // Command output 2
    case '{':
      writeKey = DSC_KEY_OUTPUT_3;
      writeAccessCode[partition - 1] = true;
      break; // Command output 3
    case '}':
      writeKey = DSC_KEY_OUTPUT_4;
      writeAccessCode[partition - 1] = true;
      break;                                         // Command output 4
    case '$': writeKey = DSC_KEY_PLACEHOLDER; break; //place holder character during text editing

    default:
    {
      validKey = false;
      break;
    }
    }
  }

  if (validKey)
  {
    if (isAlarm)
      queueWrite((byte *)&writeKey, 0, 1, true);
    else
      queueWrite((byte *)&writeKey, partition, 1, false);
  }
}

bool IRAM_ATTR dscKeybusInterface::redundantPanelData(byte previousCmd[], volatile byte currentCmd[], byte checkedBytes)
{
  for (byte i = 0; i < checkedBytes; i++)
  {
    if (previousCmd[i] != currentCmd[i])
    {
      memcpy(previousCmd, (const void *)currentCmd, dscReadSize);
      return false;
    }
  }
  return true;
}

bool dscKeybusInterface::validCRC()
{
  byte byteCount = (panelBitCount - 1) / 8;
  int dataSum = 0;
  for (byte panelByte = 0; panelByte < byteCount; panelByte++)
  {
    if (panelByte != 1)
      dataSum += panelData[panelByte];
  }
  if (dataSum % 256 == panelData[byteCount])
    return true;
  return false;
}

#ifdef ESP32

void dscKeybusInterface::pinModeEsp32(gpio_num_t pin, gpio_mode_t mode, bool enablePullup)
{
  gpio_reset_pin((gpio_num_t)pin);
  gpio_set_direction((gpio_num_t)pin, mode);
  gpio_pulldown_dis((gpio_num_t)pin);
  if (enablePullup)
    gpio_pullup_en((gpio_num_t)pin);
  else
    gpio_pullup_dis((gpio_num_t)pin);
}

#endif

#ifdef ESP8266

//Add INPUT_OUTPUT_OPEN_DRAIN mode
void dscKeybusInterface::pinMode8266(uint8_t pin, uint8_t mode)
{
  if (pin < 16)
  {
    if (mode == INPUT_OUTPUT_OPEN_DRAIN)
    {
      GPF(pin) = GPFFS(GPFFS_GPIO(pin)); //Set mode to GPIO
      GPC(pin) = (GPC(pin) & (0xF << GPCI)) |
                 (1 << GPCD);   //SOURCE(GPIO) | DRIVER(OPEN_DRAIN) | INT_TYPE(UNCHANGED) | WAKEUP_ENABLE(DISABLED)
      GPES = (1 << pin);        //Enable output
      GPF(pin) |= (1 << GPFPU); // Enable  Pullup
    }
    else if (mode == OUTPUT || mode == OUTPUT_OPEN_DRAIN)
    {
      GPF(pin) = GPFFS(GPFFS_GPIO(pin)); //Set mode to GPIO
      GPC(pin) =
          (GPC(pin) & (0xF << GPCI)); //SOURCE(GPIO) | DRIVER(NORMAL) | INT_TYPE(UNCHANGED) | WAKEUP_ENABLE(DISABLED)
      if (mode == OUTPUT_OPEN_DRAIN)
        GPC(pin) |= (1 << GPCD);
      GPES = (1 << pin); //Enable
    }
    else if (mode == INPUT || mode == INPUT_PULLUP)
    {
      GPF(pin) = GPFFS(GPFFS_GPIO(pin)); //Set mode to GPIO
      GPEC = (1 << pin);                 //Disable
      GPC(pin) = (GPC(pin) & (0xF << GPCI)) |
                 (1 << GPCD); //SOURCE(GPIO) | DRIVER(OPEN_DRAIN) | INT_TYPE(UNCHANGED) | WAKEUP_ENABLE(DISABLED)
      if (mode == INPUT_PULLUP)
      {
        GPF(pin) |= (1 << GPFPU); // Enable  Pullup
      }
    }
  }
  else if (pin == 16)
  {
    GPF16 = GP16FFS(GPFFS_GPIO(pin)); //Set mode to GPIO
    GPC16 = 0;
    if (mode == INPUT || mode == INPUT_PULLDOWN_16)
    {
      if (mode == INPUT_PULLDOWN_16)
      {
        GPF16 |= (1 << GP16FPD); //Enable Pulldown
      }
      GP16E &= ~1;
    }
    else if (mode == OUTPUT)
    {
      GP16E |= 1;
    }
  }
}
#endif

void IRAM_ATTR dscKeybusInterface::dscClockInterrupt()

{

  // Data sent from the panel and keypads/modules has latency after a clock change (observed up to 160us for
  // keypad data).  The following sets up a timer for each platform that will call dscDataInterrupt() in
  // 250us to read the data line.

  // AVR Timer1 calls dscDataInterrupt() via ISR(TIMER1_OVF_vect) when the Timer1 counter overflows

#if defined(ESP8266)
  timer1_write(1250);
#elif defined(ESP32)
  gptimer_set_raw_count(gptimer, 0);
  gptimer_start(gptimer);
  portENTER_CRITICAL_ISR(&timer1Mux);
#endif

  static unsigned long previousClockHighTime;
  static bool skipData = false;
  static bool inInputMode = false;

// Panel sends data while the clock is high
  if (isrReadPin(dscClockPin))
  {
    if (virtualKeypad)
    {
#if !defined(USE_ESP_IDF) && !defined(ESP32) && !defined(ESP8266)
      if (dscWritePin == dscReadPin && !inInputMode)
      {
        inInputMode = true;
        pinMode(dscWritePin, INPUT_PULLUP);
      }
#endif
      isrWritePin(dscWritePin, !invertWrite); // Restores the data line after a virtual keypad write
    }
    previousClockHighTime = micros();
  }

  // Keypads and modules send data while the clock is low
  else
  {

    // Saves data and resets counters after the clock cycle is complete (high for at least 1ms)
    if (micros() - previousClockHighTime > 1000)
    { // Tracks the clock high time to find the reset between commands
      keybusTime = millis();
      // Skips incomplete and redundant data from status commands - these are sent constantly on the keybus at a high
      // rate, so they are always skipped.  Checking is required in the ISR to prevent flooding the buffer.

      byte *pcmd = NULL;
      if (isrPanelBitTotal < 8)
        skipData = true;
      else
      {
        byte *bitcount = NULL;
        static byte previousCmd05[dscReadSize];
        static byte previousCmd1B[dscReadSize];
        static byte previousCmd05BitCount;
        static byte previousCmd1BBitCount;

        switch (isrPanelData[0])
        {
        case DSC_CMD_STATUS:
          pcmd = previousCmd05;
          bitcount = &previousCmd05BitCount;
          break;
        case DSC_CMD_STATUS_P5_8:
          pcmd = previousCmd1B;
          bitcount = &previousCmd1BBitCount;
          break;
        }
        //we use the packet bit number to ensure that we don't have a dropped bit. If it doesnt match the previous one, we drop it and take that one as the next to match against
        //this is used as a cheap way to validate that a packet is most likely ok since we don't have checksums for these
        if (pcmd != NULL)
        {
          if (*bitcount != isrPanelBitTotal || redundantPanelData(pcmd, isrPanelData, isrPanelByteCount))
          {

            skipData = true;
          }
          *bitcount = isrPanelBitTotal;
        }
      }
      // Stores new panel data in the panel buffer
      if (skipData)
      {
        // nothing to store
      }
      else if (panelBufferLength >= dscBufferSize)
      {
        bufferOverflow = true;
        if (pcmd != NULL)
          pcmd[0] = 0; // This status is lost: forget it, so that the next repeat isn't skipped
      }
      else
      {
        memcpy((void *)panelBuffer[panelBufferLength], (const void *)isrPanelData, dscReadSize);
        panelBufferBitCount[panelBufferLength] = isrPanelBitTotal;
        panelBufferByteCount[panelBufferLength] = isrPanelByteCount;
        panelBufferLength++;
      }

      if (processModuleData)
      {

        // Stores new keypad and module data - this data is not buffered
        if (moduleDataDetected)
        {
          moduleCmd = isrPanelData[0];
          moduleSubCmd = isrPanelData[2];
          moduleDataDetected = false;
          moduleDataCaptured = true; // Sets a flag for handleModule()
          memcpy((void *)moduleData, (const void *)isrModuleData, dscReadSize);
          moduleBitCount = isrPanelBitTotal;
          moduleByteCount = isrPanelByteCount;
        }

        // Resets the keypad and module capture data

        memset((void *)isrModuleData, 0, dscReadSize);
      }

      // Resets the panel capture data and counters
      memset((void *)isrPanelData, 0, dscReadSize);
      isrPanelBitTotal = 0;
      isrPanelBitCount = 0;
      isrPanelByteCount = 0;
      skipData = false;
    }

    // Virtual keypad
    if (virtualKeypad && writeDataPending)
    {

      if (isrPanelBitTotal == writeDataBit || writeStart)
      {
        writeStart = true;
#if !defined(USE_ESP_IDF) && !defined(ESP32) && !defined(ESP8266)
        if (dscWritePin == dscReadPin && inInputMode)
        { //if bi-directional, we need to switch to write mode on the pin
          inInputMode = false;
          pinMode(dscWritePin, OUTPUT);
        }
#endif

        if (!((writeBuffer[writeBufferIdx] >> (7 - isrPanelBitCount)) & 0x01))
        {
          isrWritePin(dscWritePin, invertWrite);
        }
        if (isrPanelBitCount == 7)
        {

          writeBufferIdx++;

          if (writeBufferIdx == writeBufferLength)
          { //all bits written
            writeStart = false;
            writeDataPending = writeAlarm;
            if (writeAlarm)
            {
              writeAlarm = false;
              writeBufferIdx = 0; //reset byte counter to resend
            }
          }
        }
      }
    }
  }
#if defined(ESP32)

  portEXIT_CRITICAL_ISR(&timer1Mux);

#endif
}

void IRAM_ATTR dscKeybusInterface::dscDataInterrupt()
{

#if defined(ESP32)
  gptimer_stop(gptimer);
  portENTER_CRITICAL_ISR(&timer1Mux);
#endif

// Panel sends data while the clock is high
  if (isrReadPin(dscClockPin))
  {

    // Reads panel data and sets data counters
    if (isrPanelByteCount < dscReadSize)
    { // Limits Keybus data bytes to dscReadSize
      if (isrPanelBitCount < 8)
      {
        // Data is captured in each byte by shifting left by 1 bit and writing to bit 0
        isrPanelData[isrPanelByteCount] <<= 1;
        if (isrReadPin(dscReadPin))
        {
          isrPanelData[isrPanelByteCount] |= 1;
        }
      }

      if (isrPanelBitTotal == 7)
      {
        processPendingResponses(isrPanelData[0]);
      }
      else if (isrPanelBitTotal == 16 && isrPanelData[0] == DSC_CMD_EXTENDED)
      {
        processPendingResponses_0xE6(isrPanelData[2]); //check subcommand
      }

      // Stores the stop bit by itself in byte 1 - this aligns the Keybus bytes with panelData[] bytes
      if (isrPanelBitTotal == 8)
      {
        isrPanelBitCount = 0;
        isrPanelByteCount++;
      }

      // Increments the bit counter if the byte is incomplete
      else if (isrPanelBitCount < 7)
      {
        isrPanelBitCount++;
      }

      // Byte is complete, set the counters for the next byte
      else
      {
        isrPanelBitCount = 0;
        isrPanelByteCount++;
      }

      isrPanelBitTotal++;
    }
  }

  // Keypads and modules send data while the clock is low
  else
  {

    // Keypad and module data is not buffered and skipped if the panel data buffer is filling
    if (processModuleData && isrPanelByteCount < dscReadSize && panelBufferLength <= 1)
    {

      // Data is captured in each byte by shifting left by 1 bit and writing to bit 0
      if (isrPanelBitCount < 8)
      {
        isrModuleData[isrPanelByteCount] <<= 1;
        if (isrReadPin(dscReadPin))
        {
          isrModuleData[isrPanelByteCount] |= 1;
        }
        else
        {
          moduleDataDetected = true; // Keypads and modules send data by pulling the data line low
        }
      }

      // Stores the stop bit by itself in byte 1 - this aligns the Keybus bytes with moduleData[] bytes
      if (isrPanelBitTotal == 8)
      {
        isrModuleData[1] = 1; // Sets the stop bit manually to 1 in byte 1
      }
    }
  }

#if defined(ESP32)

  portEXIT_CRITICAL_ISR(&timer1Mux);

#endif
}

bool IRAM_ATTR dscKeybusInterface::writeCharsToQueue(byte *keys, byte partition, byte len, bool alarm)
{
  writeQueueBuffer &queue = writeQueues[writeQueueCount > 1 && partition > 4 ? 1 : 0];
  const byte next = (queue.inIdx + 1) % writeQueueSize;
  if (len > sizeof(writeQueueType::data) || next == queue.outIdx)
    return false; // doesn't fit
  writeQueueType req;
  req.len = len;
  for (byte i = 0; i < len; i++)
    req.data[i] = keys[i];
  req.alarm = alarm;
  req.writeBit = partitionToBits[partition];
  req.partition = partition;
  queue.items[queue.inIdx] = req;
  queue.inIdx = next;
  return true;
}

void IRAM_ATTR dscKeybusInterface::dscKeybusInterface::updateWriteBuffer(byte *src, int bit, byte partition, int len,
                                                                         bool alarm)
{

  writeBufferLength = len;
  writeDataBit = bit;
  writeBufferIdx = 0;
  writeAlarm = alarm;
  writePartition = partition;
  writeBuffer = src;
  writeDataPending = true; //set flag to send it
}

void IRAM_ATTR dscKeybusInterface::dscKeybusInterface::processPendingResponses(byte cmd)
{

  if (writeDataPending)
    return;

  switch (cmd)
  {
  case DSC_CMD_STATUS_P5_8:
  case DSC_CMD_STATUS_PROG_P1:
  case DSC_CMD_STATUS: processPendingQueue(cmd); break;
#if !defined(DISABLE_EXPANDER)
  case DSC_CMD_MODULE_SUPERVISION:
    if (enableModuleSupervision)
      updateWriteBuffer((byte *)moduleSlots, 9, 1, maxFields11);
    break; //setup supervisory slot response for devices
  case DSC_CMD_EXPANDER_1_QUERY:
    prepareModuleResponse(9, 9);
    break; // the address will depend on the panel request command for the module
  case DSC_CMD_EXPANDER_2_QUERY: prepareModuleResponse(10, 9); break;
  case DSC_CMD_EXPANDER_3_QUERY: prepareModuleResponse(11, 9); break;
#endif
  case DSC_CMD_LCD_DATA_QUERY:
    if (pending70)
    {
      pending70 = false;
      processCmd70();
    }
    break;
  case DSC_CMD_DATE_TIME_QUERY:
    if (pendingD0)
    {
      pendingD0 = false;
      updateWriteBuffer((byte *)cmdD0buffer, 9, 1, 6);
    }
    break;

  default: break;
  }
}

void IRAM_ATTR dscKeybusInterface::processPendingQueue(byte cmd)
{

  // The keys of partitions 5-8 go with command 0x1B, all others with 0x05 and 0x0A
  if (cmd == DSC_CMD_STATUS_P5_8 && writeQueueCount < 2)
    return;
  writeQueueBuffer &queue = writeQueues[cmd == DSC_CMD_STATUS_P5_8 ? 1 : 0];
#if !defined(DISABLE_EXPANDER)
  // Takes turns with the keys, so that they don't hold up each other
  if (cmd != DSC_CMD_STATUS_P5_8)
  {
    moduleRequestSent = (queue.inIdx == queue.outIdx || !moduleRequestSent) && requestModuleUpdate();
    if (moduleRequestSent)
      return;
  }
#endif
  if (queue.inIdx == queue.outIdx)
    return;

  // Populates the write buffer and sets the flag to send it
  writeQueueType &req = queue.items[queue.outIdx];
  updateWriteBuffer((byte *)req.data, req.writeBit, req.partition, req.len, req.alarm);
  queue.outIdx = (queue.outIdx + 1) % writeQueueSize; // advance index to next record
}

void IRAM_ATTR dscKeybusInterface::processPendingResponses_0xE6(byte subcmd)
{

  if (writeDataPending)
    return;
  byte addr;
  switch (subcmd)
  {

#if !defined(DISABLE_EXPANDER)
  case DSC_SUB_EXPANDER_4_QUERY: addr = 12; break;
  case DSC_SUB_EXPANDER_5_QUERY: addr = 13; break;
  case DSC_SUB_EXPANDER_6_QUERY: addr = 14; break;
  case DSC_SUB_EXPANDER_7_QUERY: addr = 16; break;
#endif
  default: return;
  }
  prepareModuleResponse(addr, 17);
}

unsigned int dscKeybusInterface::dec2bcd(unsigned int num)
{
  unsigned int ones = 0;
  unsigned int tens = 0;
  unsigned int temp = 0;
  ones = num % 10;
  temp = num / 10;
  tens = temp << 4;
  return (tens + ones);
}

void dscKeybusInterface::setDateTime(unsigned int year, byte month, byte day, byte hour, byte minute)
{

  int dataSum = 0;
  cmdD0buffer[0] = dec2bcd(year % 100);
  cmdD0buffer[1] = month;
  cmdD0buffer[2] = day;
  cmdD0buffer[3] = dec2bcd(hour);
  cmdD0buffer[4] = dec2bcd(minute);
  for (byte x = 0; x < 5; x++)
  {
    dataSum += cmdD0buffer[x];
  }
  cmdD0buffer[5] = dataSum % 256;
  pendingD0 = true;
  byte zoneupdate[6];
  memset(zoneupdate, 0xFF, 6); //set update slots to 1's. Only zero bits indicate a request
  zoneupdate[3] &= 0xfd;       //set update slot for cmd d0
  queueWrite(zoneupdate, 1, 6);
}

void IRAM_ATTR dscKeybusInterface::processCmd70()
{
  if (pgmBuffer.idx + 5 > pgmBuffer.len)
    return;
  updateWriteBuffer((byte *)&pgmBuffer.data[pgmBuffer.idx], 9, 1, 5);

  pgmBuffer.idx += 5;
  byte key = 0;
  if (pgmBuffer.sendhash)
    key = DSC_KEY_POUND; //'#' // setup to send final # cmd to complete write update to panel
  if (pgmBuffer.idx < pgmBuffer.len)
  {
    pending70 = true;
    key = DSC_KEY_LCD_SEND; //more data available so set up also for next group send request
  }
  if (key)
    writeCharsToQueue(&key, pgmBuffer.partition);
}

void dscKeybusInterface::setLCDReceive(byte digits, byte partition)
{
  if (!canSendKeys())
    return;
  if (!partition)
    partition = currentDefaultPartition;
  pgmBuffer.idx = 0;
  byte b = (digits / 2) + (digits % 2); //full bytes
  b += b / 4;                           //checksum bytes
  b += b % 5 ? 5 - b % 5 : 0;           //round up to next 5 bytes as thats the size of cmds70/6e including chksum
  pgmBuffer.len = b;
  pgmBuffer.partition = partition;
  pending6E = true;
  pgmBuffer.dataPending = false;
  byte key = DSC_KEY_LCD_DATA;
  queueWrite(&key, partition);
}

void dscKeybusInterface::setLCDSend(byte partition, bool sendhash)
{
  if (!canSendKeys())
    return;
  if (!partition)
    partition = currentDefaultPartition;
  int dataSum;
  pgmBuffer.idx = 0;
  pending70 = true;
  byte key = DSC_KEY_LCD_SEND;
  pgmBuffer.sendhash = sendhash;
  pgmBuffer.dataPending = false;

  for (int y = 0; y < pgmBuffer.len; y = y + 5)
  { //calculate checksums for all groups of 4 bytes
    dataSum = 0;
    for (int x = 0; x < 4; x++)
    {
      dataSum += pgmBuffer.data[x + y];
    }
    pgmBuffer.data[y + 4] = dataSum % 256;
  }

  queueWrite(&key, partition);
}
