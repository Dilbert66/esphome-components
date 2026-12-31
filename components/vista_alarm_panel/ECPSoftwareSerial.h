/*
SoftwareSerial.h

SoftwareSerial.cpp - Implementation of the Arduino software serial for ESP8266/ESP32.
Copyright (c) 2015-2016 Peter Lerup. All rights reserved.
Copyright (c) 2018-2019 Dirk O. Kaar. All rights reserved.

This library is free software; you can redistribute it and/or
modify it under the terms of the GNU Lesser General Public
License as published by the Free Software Foundation; either
version 2.1 of the License, or (at your option) any later version.

This library is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
Lesser General Public License for more details.

You should have received a copy of the GNU Lesser General Public
License along with this library; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA

Modified for 4800 8E2
*/

#pragma once

#if !defined(ALWAYS_INLINE_ATTR)
#define ALWAYS_INLINE_ATTR __attribute__((always_inline))
#endif

#include <inttypes.h>

#if defined(USE_ESP_IDF)
// Defined here for all files of this component, as this is the header that they all include
#ifndef ESP32
#define ESP32
#endif
#include <cstring>
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include <esp_attr.h>
#include <stdio.h>
#include <cstdlib>
#include <string>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "esp_private/esp_clk.h"
typedef char byte;
#define INPUT (0x0)
#define OUTPUT (0x1)
#define INPUT_PULLUP (0x2)
#define INPUT_PULLDOWN (0x3)
#define HIGH 1
#define LOW 0
#else
#include <Stream.h>
#include "Arduino.h"
#endif

#include <functional>
#include <atomic>

#if defined(USE_RP2040) && !defined(IRAM_ATTR)
#define IRAM_ATTR
#endif

#if defined(ESP32)
#include "soc/gpio_reg.h"
#include "soc/soc_caps.h"

// Interrupts can only run while the flash is being written if they don't use anything in flash. The GPIO driver
// functions are in flash, so the pins are read and set through the registers instead.
static inline __attribute__((always_inline)) bool isrReadPin(int pin)
{
#if SOC_GPIO_PIN_COUNT > 32
  if (pin >= 32)
    return (REG_READ(GPIO_IN1_REG) >> (pin - 32)) & 1;
#endif
  return (REG_READ(GPIO_IN_REG) >> pin) & 1;
}

static inline __attribute__((always_inline)) void isrWritePin(int pin, bool level)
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

// Only allow the interrupts during flash writes if the timer functions they call are in RAM
#if defined(CONFIG_ESP_TIMER_IN_IRAM)
#define VISTA_INTR_FLAGS ESP_INTR_FLAG_IRAM
#else
#define VISTA_INTR_FLAGS 0
#endif
#elif defined(ESP8266)
// The same for the ESP8266: digitalWrite() calls stopWaveform() and _stopPWM(), which ESPHome replaces with functions
// in flash. Not expanded in place, because there is little instruction RAM.
inline __attribute__((noinline)) bool IRAM_ATTR isrReadPin(int pin)
{
  return pin < 16 ? (GPI >> pin) & 1 : GP16I & 1;
}

inline __attribute__((noinline)) void IRAM_ATTR isrWritePin(int pin, bool level)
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

#if defined(USE_RP2040) && !defined(ESP)
#define ESP rp2040
#endif

// If only one tx or rx wanted then use this as parameter for the unused pin
constexpr int SW_SERIAL_UNUSED_PIN = -1;

enum SoftwareSerialConfig
{
  SWSERIAL_5N1 = 0,
  SWSERIAL_6N1,
  SWSERIAL_7N1,
  SWSERIAL_8E2  // ecp is 4800 8E2
};

// This class is compatible with the corresponding AVR one,
// the constructor however has an optional rx buffer size.
// Baudrates up to 115200 can be used.

class SoftwareSerial
{
 public:
  SoftwareSerial(int receivePin, int transmitPin, bool invertRx = false, bool invertTx = false, int bufSize = 64,
                 int isrBufSize = 0, int inputRx = INPUT);
  virtual ~SoftwareSerial();

  void begin(int32_t baud = 2400) { begin(baud, SWSERIAL_8E2); }
  void begin(int32_t baud, SoftwareSerialConfig config);
  void setConfig(int32_t baud, SoftwareSerialConfig config);
  void setBaud(int32_t baud);
  // Transmit control pin
  void setTransmitEnablePin(int transmitEnablePin);
  bool overflow();
  bool processSingle = false;

  int available();
  int peek();
  int read(bool processRxbits);
  int read();
  size_t write(uint8_t b, bool parity, int32_t baud);
  size_t write(uint8_t byte, bool interrupt = true);

  // Disable or enable interrupts on the rx pin
  void enableRx(bool on);
  // One wire control
  void enableTx(bool on);
  uint8_t checkParity(uint8_t b);

  void rxRead();
  void rxSave(bool);

  int bitsAvailable();

  void end();

  bool m_parity = true;

  // Bytes received with a wrong parity since the start, on all ports. The main loop logs them.
  static std::atomic<uint32_t> parityErrors;

  bool isValidGPIOpin(int pin);
  bool debug;

 private:
  unsigned long m_bitTime;
  /* check m_rxValid that calling is safe */
  void rxBits();

  static void disableInterrupts();
  static void restoreInterrupts();

  // Member variables
  bool m_oneWire;
  int m_rxPin = SW_SERIAL_UNUSED_PIN;
  int m_txPin = SW_SERIAL_UNUSED_PIN;
  bool m_rxValid = false;
  bool m_rxEnabled = false;
  bool m_txValid = false;
  bool m_invert;
  bool m_invert_tx;
  bool m_invert_rx;
  uint8_t m_input_type;
  bool m_overflow = false;
  int8_t m_dataBits;
  int32_t m_bitCycles;
  int16_t m_4800_bitCycles;
  int m_inPos, m_outPos;
  int m_bufSize = 0;
  uint8_t *m_buffer = 0;
  // the ISR stores the relative bit times in the buffer.
  // The inversion corrected level is used as sign bit (2's complement):
  // 1 = positive including 0, 0 = negative.
  std::atomic<int> m_isrInPos, m_isrOutPos;
  int m_isrBufSize = 0;
  std::atomic<uint32_t> *m_isrBuffer;
  std::atomic<bool> m_isrOverflow;
  std::atomic<uint32_t> m_isrLastCycle;
  int m_rxCurBit;  // 0 - 7: data bits. -1: start bit. 8: stop bit.
  uint8_t m_rxCurByte = 0;
  uint8_t m_rxParity = 0;  // received parity bit of the current byte
#ifndef ESP32
  static uint32_t m_savedPS;
#else
  static portMUX_TYPE m_interruptsMux;
#endif

  static inline unsigned long IRAM_ATTR microsToTicks(unsigned long micros) ALWAYS_INLINE_ATTR { return micros << 1; }
  static inline unsigned long ticksToMicros(unsigned long ticks) ALWAYS_INLINE_ATTR { return ticks >> 1; }

  static inline unsigned long IRAM_ATTR ticks() ALWAYS_INLINE_ATTR
  {

#if defined(ESP32) || defined(USE_ESP_IDF)
    return (unsigned long) esp_timer_get_time() << 1;

#else
    return micros() << 1;

#endif
  }

  void IRAM_ATTR digitalWritePin(int pin, int val) { isrWritePin(pin, val); }
};
