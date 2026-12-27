/**
 * An extremely minimal crypto library for Arduino devices.
 *
 * The SHA256 and AES implementations are derived from axTLS
 * (http://axtls.sourceforge.net/), Copyright (c) 2008, Cameron Rich.
 *
 * Ported and refactored by Chris Ellis 2016.
 *
 * Reduced to what web_keypad needs: SHA256, HMAC-SHA256 and AES in CBC mode. Nothing in here uses the heap.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace esphome {
namespace web_keypad {

static constexpr size_t SHA256_SIZE = 32;
static constexpr size_t SHA256_BLOCKSIZE = 64;
static constexpr size_t SHA256HMAC_SIZE = SHA256_SIZE;
static constexpr size_t AES_BLOCKSIZE = 16;
static constexpr size_t AES_IV_SIZE = 16;
static constexpr size_t AES_MAX_ROUNDS = 14;

/// Compute a SHA256 hash.
class SHA256 {
 public:
  /// Add data to the hash.
  void doUpdate(const void *data, size_t len);
  /// Finish the hash and store it in `digest`, which must have room for SHA256_SIZE bytes.
  void doFinal(uint8_t *digest);

 private:
  void process_block_(const uint8_t *block);

  uint32_t state_[8] = {0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A, 0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19};
  uint64_t total_len_{0};
  uint8_t buffer_[SHA256_BLOCKSIZE];  ///< data that does not fill a block yet
};

/// Compute a HMAC using SHA256.
class SHA256HMAC {
 public:
  SHA256HMAC(const void *key, size_t key_len);
  /// Add data to the hash.
  void doUpdate(const void *data, size_t len) { this->hash_.doUpdate(data, len); }
  void doUpdate(const char *text) { this->hash_.doUpdate(text, strlen(text)); }
  /// Finish the hash and store it in `digest`, which must have room for SHA256HMAC_SIZE bytes.
  void doFinal(uint8_t *digest);

 private:
  SHA256 hash_;
  uint8_t outer_key_[SHA256_BLOCKSIZE];
};

/// AES 128 and 256 in CBC mode, without padding.
class AES {
 public:
  enum AES_MODE { AES_MODE_128, AES_MODE_256 };
  enum CIPHER_MODE { CIPHER_ENCRYPT, CIPHER_DECRYPT };

  /// `key` has 16 bytes for AES 128 and 32 bytes for AES 256. `iv` is the initialisation vector of AES_IV_SIZE bytes.
  AES(const uint8_t *key, const uint8_t *iv, AES_MODE mode, CIPHER_MODE cipher_mode);

  /// Encrypt or decrypt `len` bytes, which must be a multiple of AES_BLOCKSIZE. `in` and `out` may be the same buffer.
  /// Long data can be processed in several calls: each one continues where the previous one stopped.
  void process(const uint8_t *in, uint8_t *out, size_t len);

 private:
  void convert_key_();
  void encrypt_block_(uint32_t *data) const;
  void decrypt_block_(uint32_t *data) const;

  uint32_t round_keys_[(AES_MAX_ROUNDS + 1) * 4];
  uint32_t iv_[4];  ///< the last encrypted block, or the initialisation vector for the first one
  uint8_t rounds_;
  CIPHER_MODE cipher_mode_;
};

}  // namespace web_keypad
}  // namespace esphome
