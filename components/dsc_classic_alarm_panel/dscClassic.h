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

#pragma once

// Reads and writes the Keybus of the DSC Classic series.

#include "dscClassicDecoder.h"
#include "esphome/core/defines.h"
#include "esphome/core/hal.h"

#if defined(USE_ESP32)
#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "freertos/FreeRTOS.h"
#elif defined(USE_ESP8266)
#include <Arduino.h>
#endif

constexpr uint8_t CLASSIC_NO_PIN = 255;
constexpr uint8_t CLASSIC_FRAME_BITS = 16;
constexpr uint8_t CLASSIC_PC3000_FRAME_BITS = 24;
constexpr uint8_t CLASSIC_FRAME_BUFFER = 32;
constexpr uint8_t CLASSIC_KEY_BUFFER = 8;
constexpr uint8_t CLASSIC_WRITE_BUFFER = 64;

class dscClassicInterface
{
public:
  void begin(uint8_t clockPin, uint8_t readPin, uint8_t pc16Pin, uint8_t writePin, bool invertWrite);
  void stop();
  void loop();

  // These return false if there is nothing to read
  bool readFrame(DscClassicFrame &frame); // only frames that differ from the one before
  bool readKey(char &key);                // from all keypads, and also the keys that we sent

  // Queues keys: 0-9 * # and F, A, P for the fire, aux and panic keys. Other characters are skipped. Returns false,
  // without sending anything, if there is no connection or no room for all of the keys.
  bool write(const char *keys);

  bool keybusConnected = false; // valid frames were received in the last 3 seconds
  volatile bool running = false;

  // For the log
  volatile bool bufferOverflow = false;
  volatile uint8_t badFrameBits = 0; // size of the last frame that had another size, 0 = none

  // Called by the interrupts
  void clockInterrupt();
  void dataInterrupt();

private:
  void finishFrame();
  void lock();
  void unlock();
  static uint8_t keyCode(char key);
  static char keyChar(uint8_t code);

  uint8_t clockPin_ = CLASSIC_NO_PIN, readPin_ = CLASSIC_NO_PIN, pc16Pin_ = CLASSIC_NO_PIN;
  uint8_t writePin_ = CLASSIC_NO_PIN;
  bool invertWrite_ = true;

  // Used by the interrupts only
  uint32_t clockHighStart_ = 0;
  uint32_t panelBits_ = 0, pc16Bits_ = 0;
  uint8_t bitCount_ = 0;
  uint8_t keyBits_ = 0, keyBitCount_ = 8; // 8 = done, until the first frame starts
  uint8_t writeBit_ = 0;
  bool writing_ = false;
  uint8_t previousBitCount_ = 0;
  uint32_t previousPanel_ = 0, previousPC16_ = 0;
  uint8_t queuedBitCount_ = 0; // 0 = nothing queued yet
  uint32_t queuedPanel_ = 0, queuedPC16_ = 0;

  // Shared between the interrupts and the main loop
  volatile bool newFrame_ = false;
  volatile uint16_t frameCount_ = 0;
  volatile uint32_t panelBuffer_[CLASSIC_FRAME_BUFFER], pc16Buffer_[CLASSIC_FRAME_BUFFER];
  volatile uint8_t bitCountBuffer_[CLASSIC_FRAME_BUFFER];
  volatile uint8_t frameHead_ = 0, frameTail_ = 0;
  volatile uint8_t keyBuffer_[CLASSIC_KEY_BUFFER];
  volatile uint8_t keyHead_ = 0, keyTail_ = 0;
  volatile uint8_t writeKey_ = 0xFF;
  volatile bool writePending_ = false;

  // Used by the main loop only
  char writeBuffer_[CLASSIC_WRITE_BUFFER];
  uint8_t writeHead_ = 0, writeTail_ = 0;
  uint16_t lastFrameCount_ = 0;
  uint32_t lastFrameTime_ = 0;
  bool writeActive_ = false;
  uint32_t writeTime_ = 0, writeGap_ = 0;

#if defined(USE_ESP32)
  gptimer_handle_t timer_ = nullptr;
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
#endif
};
