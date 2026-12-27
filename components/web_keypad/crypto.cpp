/**
 * An extremely minimal crypto library for Arduino devices.
 *
 * The SHA256 and AES implementations are derived from axTLS
 * (http://axtls.sourceforge.net/), Copyright (c) 2008, Cameron Rich.
 *
 * Ported and refactored by Chris Ellis 2016.
 */

#include "esphome/core/defines.h"

#ifdef USE_WEBKEYPAD_ENCRYPTION

#include "crypto.h"

#include <algorithm>

#include "esphome/core/hal.h"
#include "esphome/core/progmem.h"

namespace esphome {
namespace web_keypad {

/// Read and write big-endian words, one byte at a time because the data may not be aligned.
static uint32_t read_be32(const uint8_t *p) {
  return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3];
}
static void write_be32(uint8_t *p, uint32_t value) {
  p[0] = value >> 24;
  p[1] = value >> 16;
  p[2] = value >> 8;
  p[3] = value;
}
static constexpr uint32_t rotate_right(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

// ---------------------------------------------------------------------------------------------------------------------
// SHA256
// ---------------------------------------------------------------------------------------------------------------------

// In flash on the ESP8266, which can read aligned 32-bit words from it directly.
static const uint32_t SHA256_K[64] PROGMEM = {
    0x428A2F98, 0x71374491, 0xB5C0FBCF, 0xE9B5DBA5, 0x3956C25B, 0x59F111F1, 0x923F82A4, 0xAB1C5ED5,
    0xD807AA98, 0x12835B01, 0x243185BE, 0x550C7DC3, 0x72BE5D74, 0x80DEB1FE, 0x9BDC06A7, 0xC19BF174,
    0xE49B69C1, 0xEFBE4786, 0x0FC19DC6, 0x240CA1CC, 0x2DE92C6F, 0x4A7484AA, 0x5CB0A9DC, 0x76F988DA,
    0x983E5152, 0xA831C66D, 0xB00327C8, 0xBF597FC7, 0xC6E00BF3, 0xD5A79147, 0x06CA6351, 0x14292967,
    0x27B70A85, 0x2E1B2138, 0x4D2C6DFC, 0x53380D13, 0x650A7354, 0x766A0ABB, 0x81C2C92E, 0x92722C85,
    0xA2BFE8A1, 0xA81A664B, 0xC24B8B70, 0xC76C51A3, 0xD192E819, 0xD6990624, 0xF40E3585, 0x106AA070,
    0x19A4C116, 0x1E376C08, 0x2748774C, 0x34B0BCB5, 0x391C0CB3, 0x4ED8AA4A, 0x5B9CCA4F, 0x682E6FF3,
    0x748F82EE, 0x78A5636F, 0x84C87814, 0x8CC70208, 0x90BEFFFA, 0xA4506CEB, 0xBEF9A3F7, 0xC67178F2,
};

void SHA256::process_block_(const uint8_t *block) {
  // The message schedule has 64 words, but only the last 16 are ever needed.
  uint32_t w[16];
  for (int i = 0; i < 16; i++)
    w[i] = read_be32(block + i * 4);

  uint32_t a = this->state_[0], b = this->state_[1], c = this->state_[2], d = this->state_[3];
  uint32_t e = this->state_[4], f = this->state_[5], g = this->state_[6], h = this->state_[7];

  for (int i = 0; i < 64; i++) {
    if (i >= 16) {
      const uint32_t w15 = w[(i - 15) & 15], w2 = w[(i - 2) & 15];
      const uint32_t s0 = rotate_right(w15, 7) ^ rotate_right(w15, 18) ^ (w15 >> 3);
      const uint32_t s1 = rotate_right(w2, 17) ^ rotate_right(w2, 19) ^ (w2 >> 10);
      w[i & 15] += s0 + w[(i - 7) & 15] + s1;
    }
    const uint32_t s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
    const uint32_t choice = g ^ (e & (f ^ g));
    const uint32_t temp1 = h + s1 + choice + SHA256_K[i] + w[i & 15];
    const uint32_t s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
    const uint32_t majority = (a & b) | (c & (a | b));
    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + s0 + majority;
  }

  this->state_[0] += a;
  this->state_[1] += b;
  this->state_[2] += c;
  this->state_[3] += d;
  this->state_[4] += e;
  this->state_[5] += f;
  this->state_[6] += g;
  this->state_[7] += h;
}

void SHA256::doUpdate(const void *data, size_t len) {
  const auto *p = static_cast<const uint8_t *>(data);
  size_t buffered = this->total_len_ % SHA256_BLOCKSIZE;
  this->total_len_ += len;
  while (len > 0) {
    const size_t n = std::min(len, SHA256_BLOCKSIZE - buffered);
    memcpy(this->buffer_ + buffered, p, n);
    p += n;
    len -= n;
    buffered += n;
    if (buffered == SHA256_BLOCKSIZE) {
      this->process_block_(this->buffer_);
      buffered = 0;
    }
  }
}

void SHA256::doFinal(uint8_t *digest) {
  // Pad with 0x80 and zeros, so that the length in bits fills the last 8 bytes of a block.
  const uint64_t bits = this->total_len_ * 8;
  size_t used = this->total_len_ % SHA256_BLOCKSIZE;
  this->buffer_[used++] = 0x80;
  if (used > SHA256_BLOCKSIZE - 8) {
    memset(this->buffer_ + used, 0, SHA256_BLOCKSIZE - used);
    this->process_block_(this->buffer_);
    used = 0;
  }
  memset(this->buffer_ + used, 0, SHA256_BLOCKSIZE - 8 - used);
  write_be32(this->buffer_ + SHA256_BLOCKSIZE - 8, bits >> 32);
  write_be32(this->buffer_ + SHA256_BLOCKSIZE - 4, bits);
  this->process_block_(this->buffer_);

  for (int i = 0; i < 8; i++)
    write_be32(digest + i * 4, this->state_[i]);
}

// ---------------------------------------------------------------------------------------------------------------------
// HMAC-SHA256
// ---------------------------------------------------------------------------------------------------------------------

SHA256HMAC::SHA256HMAC(const void *key, size_t key_len) {
  static constexpr uint8_t INNER_PAD = 0x36, OUTER_PAD = 0x5C;

  uint8_t block_key[SHA256_BLOCKSIZE] = {};
  if (key_len > sizeof(block_key)) {
    SHA256 key_hash;
    key_hash.doUpdate(key, key_len);
    key_hash.doFinal(block_key);
  } else {
    memcpy(block_key, key, key_len);
  }

  for (size_t i = 0; i < sizeof(block_key); i++) {
    this->outer_key_[i] = block_key[i] ^ OUTER_PAD;
    block_key[i] ^= INNER_PAD;
  }
  this->hash_.doUpdate(block_key, sizeof(block_key));
}

void SHA256HMAC::doFinal(uint8_t *digest) {
  uint8_t inner_digest[SHA256_SIZE];
  this->hash_.doFinal(inner_digest);

  SHA256 outer;
  outer.doUpdate(this->outer_key_, sizeof(this->outer_key_));
  outer.doUpdate(inner_digest, sizeof(inner_digest));
  outer.doFinal(digest);
}

// ---------------------------------------------------------------------------------------------------------------------
// AES
// ---------------------------------------------------------------------------------------------------------------------

static const uint8_t AES_SBOX[256] PROGMEM = {
    0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B, 0xFE, 0xD7, 0xAB, 0x76,
    0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0, 0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0,
    0xB7, 0xFD, 0x93, 0x26, 0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
    0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2, 0xEB, 0x27, 0xB2, 0x75,
    0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0, 0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84,
    0x53, 0xD1, 0x00, 0xED, 0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
    0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F, 0x50, 0x3C, 0x9F, 0xA8,
    0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5, 0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2,
    0xCD, 0x0C, 0x13, 0xEC, 0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
    0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14, 0xDE, 0x5E, 0x0B, 0xDB,
    0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C, 0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79,
    0xE7, 0xC8, 0x37, 0x6D, 0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
    0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F, 0x4B, 0xBD, 0x8B, 0x8A,
    0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E, 0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E,
    0xE1, 0xF8, 0x98, 0x11, 0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
    0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F, 0xB0, 0x54, 0xBB, 0x16,
};

static const uint8_t AES_INVERSE_SBOX[256] PROGMEM = {
    0x52, 0x09, 0x6A, 0xD5, 0x30, 0x36, 0xA5, 0x38, 0xBF, 0x40, 0xA3, 0x9E, 0x81, 0xF3, 0xD7, 0xFB,
    0x7C, 0xE3, 0x39, 0x82, 0x9B, 0x2F, 0xFF, 0x87, 0x34, 0x8E, 0x43, 0x44, 0xC4, 0xDE, 0xE9, 0xCB,
    0x54, 0x7B, 0x94, 0x32, 0xA6, 0xC2, 0x23, 0x3D, 0xEE, 0x4C, 0x95, 0x0B, 0x42, 0xFA, 0xC3, 0x4E,
    0x08, 0x2E, 0xA1, 0x66, 0x28, 0xD9, 0x24, 0xB2, 0x76, 0x5B, 0xA2, 0x49, 0x6D, 0x8B, 0xD1, 0x25,
    0x72, 0xF8, 0xF6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xD4, 0xA4, 0x5C, 0xCC, 0x5D, 0x65, 0xB6, 0x92,
    0x6C, 0x70, 0x48, 0x50, 0xFD, 0xED, 0xB9, 0xDA, 0x5E, 0x15, 0x46, 0x57, 0xA7, 0x8D, 0x9D, 0x84,
    0x90, 0xD8, 0xAB, 0x00, 0x8C, 0xBC, 0xD3, 0x0A, 0xF7, 0xE4, 0x58, 0x05, 0xB8, 0xB3, 0x45, 0x06,
    0xD0, 0x2C, 0x1E, 0x8F, 0xCA, 0x3F, 0x0F, 0x02, 0xC1, 0xAF, 0xBD, 0x03, 0x01, 0x13, 0x8A, 0x6B,
    0x3A, 0x91, 0x11, 0x41, 0x4F, 0x67, 0xDC, 0xEA, 0x97, 0xF2, 0xCF, 0xCE, 0xF0, 0xB4, 0xE6, 0x73,
    0x96, 0xAC, 0x74, 0x22, 0xE7, 0xAD, 0x35, 0x85, 0xE2, 0xF9, 0x37, 0xE8, 0x1C, 0x75, 0xDF, 0x6E,
    0x47, 0xF1, 0x1A, 0x71, 0x1D, 0x29, 0xC5, 0x89, 0x6F, 0xB7, 0x62, 0x0E, 0xAA, 0x18, 0xBE, 0x1B,
    0xFC, 0x56, 0x3E, 0x4B, 0xC6, 0xD2, 0x79, 0x20, 0x9A, 0xDB, 0xC0, 0xFE, 0x78, 0xCD, 0x5A, 0xF4,
    0x1F, 0xDD, 0xA8, 0x33, 0x88, 0x07, 0xC7, 0x31, 0xB1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xEC, 0x5F,
    0x60, 0x51, 0x7F, 0xA9, 0x19, 0xB5, 0x4A, 0x0D, 0x2D, 0xE5, 0x7A, 0x9F, 0x93, 0xC9, 0x9C, 0xEF,
    0xA0, 0xE0, 0x3B, 0x4D, 0xAE, 0x2A, 0xF5, 0xB0, 0xC8, 0xEB, 0xBB, 0x3C, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2B, 0x04, 0x7E, 0xBA, 0x77, 0xD6, 0x26, 0xE1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0C, 0x7D,
};

static uint8_t sbox(uint32_t x) { return progmem_read_byte(&AES_SBOX[x & 0xFF]); }
static uint8_t inverse_sbox(uint32_t x) { return progmem_read_byte(&AES_INVERSE_SBOX[x & 0xFF]); }

/// Doubling in the Galois field GF(2^8), using the irreducible polynomial x^8+x^4+x^3+x+1.
static uint8_t xtime(uint8_t x) { return (x & 0x80) ? (x << 1) ^ 0x1B : x << 1; }

static constexpr uint32_t pack(uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
  return (a0 << 24) | (a1 << 16) | (a2 << 8) | a3;
}

/// The InvMixColumns step on one column.
static uint32_t inverse_mix_column(uint8_t a0, uint8_t a1, uint8_t a2, uint8_t a3) {
  const uint8_t x0 = xtime(a0 ^ a1), x1 = xtime(a1 ^ a2), x2 = xtime(a2 ^ a3), x3 = xtime(a3 ^ a0);
  const uint8_t x4 = xtime(x0 ^ x1), x5 = xtime(x1 ^ x2), x6 = xtime(x4 ^ x5);
  return pack(x0 ^ a1 ^ a2 ^ a3 ^ x4 ^ x6, x1 ^ a0 ^ a2 ^ a3 ^ x5 ^ x6,  //
              x2 ^ a0 ^ a1 ^ a3 ^ x4 ^ x6, x3 ^ a0 ^ a1 ^ a2 ^ x5 ^ x6);
}

AES::AES(const uint8_t *key, const uint8_t *iv, AES_MODE mode, CIPHER_MODE cipher_mode)
    : rounds_(mode == AES_MODE_256 ? 14 : 10), cipher_mode_(cipher_mode) {
  const int key_words = mode == AES_MODE_256 ? 8 : 4;
  const int total_words = 4 * (this->rounds_ + 1);
  uint32_t *w = this->round_keys_;

  for (int i = 0; i < key_words; i++)
    w[i] = read_be32(key + i * 4);

  uint8_t round_constant = 1;
  for (int i = key_words; i < total_words; i++) {
    uint32_t tmp = w[i - 1];
    if (i % key_words == 0) {
      // Rotate by one byte, substitute, and add the round constant
      tmp = pack(sbox(tmp >> 16) ^ round_constant, sbox(tmp >> 8), sbox(tmp), sbox(tmp >> 24));
      round_constant = xtime(round_constant);
    } else if (key_words == 8 && i % key_words == 4) {
      tmp = pack(sbox(tmp >> 24), sbox(tmp >> 16), sbox(tmp >> 8), sbox(tmp));
    }
    w[i] = w[i - key_words] ^ tmp;
  }

  for (int i = 0; i < 4; i++)
    this->iv_[i] = read_be32(iv + i * 4);

  if (cipher_mode == CIPHER_DECRYPT)
    this->convert_key_();
}

/// Decryption needs InvMixColumns applied to all round keys except the first and the last.
void AES::convert_key_() {
  for (int i = 4; i < this->rounds_ * 4; i++) {
    const uint32_t k = this->round_keys_[i];
    this->round_keys_[i] = inverse_mix_column(k >> 24, k >> 16, k >> 8, k);
  }
}

void AES::process(const uint8_t *in, uint8_t *out, size_t len) {
  for (; len >= AES_BLOCKSIZE; len -= AES_BLOCKSIZE, in += AES_BLOCKSIZE, out += AES_BLOCKSIZE) {
    uint32_t block[4];
    for (int i = 0; i < 4; i++)
      block[i] = read_be32(in + i * 4);

    if (this->cipher_mode_ == CIPHER_ENCRYPT) {
      for (int i = 0; i < 4; i++)
        block[i] ^= this->iv_[i];
      this->encrypt_block_(block);
      memcpy(this->iv_, block, sizeof(block));
    } else {
      uint32_t encrypted[4];
      memcpy(encrypted, block, sizeof(block));
      this->decrypt_block_(block);
      for (int i = 0; i < 4; i++)
        block[i] ^= this->iv_[i];
      memcpy(this->iv_, encrypted, sizeof(encrypted));
    }

    for (int i = 0; i < 4; i++)
      write_be32(out + i * 4, block[i]);
  }
}

void AES::encrypt_block_(uint32_t *data) const {
  const uint32_t *k = this->round_keys_;
  for (int row = 0; row < 4; row++)
    data[row] ^= *k++;

  for (int round = 1; round <= this->rounds_; round++) {
    uint32_t tmp[4];
    for (int row = 0; row < 4; row++) {
      // SubBytes and ShiftRows
      uint8_t a0 = sbox(data[row] >> 24);
      uint8_t a1 = sbox(data[(row + 1) % 4] >> 16);
      uint8_t a2 = sbox(data[(row + 2) % 4] >> 8);
      uint8_t a3 = sbox(data[(row + 3) % 4]);

      // MixColumns, except in the last round
      if (round < this->rounds_) {
        const uint8_t all = a0 ^ a1 ^ a2 ^ a3;
        const uint8_t old_a0 = a0;
        a0 ^= all ^ xtime(a0 ^ a1);
        a1 ^= all ^ xtime(a1 ^ a2);
        a2 ^= all ^ xtime(a2 ^ a3);
        a3 ^= all ^ xtime(a3 ^ old_a0);
      }
      tmp[row] = pack(a0, a1, a2, a3);
    }
    // AddRoundKey. This must wait until all of `data` has been used.
    for (int row = 0; row < 4; row++)
      data[row] = tmp[row] ^ *k++;
  }
}

void AES::decrypt_block_(uint32_t *data) const {
  // Same as encrypting, but with the inverse steps and the round keys in reverse order.
  const uint32_t *k = this->round_keys_ + this->rounds_ * 4;
  for (int row = 0; row < 4; row++)
    data[row] ^= k[row];

  for (int round = 1; round <= this->rounds_; round++) {
    k -= 4;
    uint32_t tmp[4];
    for (int row = 0; row < 4; row++) {
      const uint8_t a0 = inverse_sbox(data[row] >> 24);
      const uint8_t a1 = inverse_sbox(data[(row + 3) % 4] >> 16);
      const uint8_t a2 = inverse_sbox(data[(row + 2) % 4] >> 8);
      const uint8_t a3 = inverse_sbox(data[(row + 1) % 4]);
      tmp[row] = round < this->rounds_ ? inverse_mix_column(a0, a1, a2, a3) : pack(a0, a1, a2, a3);
    }
    for (int row = 0; row < 4; row++)
      data[row] = tmp[row] ^ k[row];
  }
}

}  // namespace web_keypad
}  // namespace esphome

#endif  // USE_WEBKEYPAD_ENCRYPTION
