// Digest authentication, encryption, and the sessions that protect encrypted requests against replay.

#include "web_server.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>

#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include "esphome/core/progmem.h"

namespace esphome {
namespace web_keypad {

static const char *const TAG = "web_keypad.auth";

/// Encoded length of `len` bytes, without a terminator.
static constexpr size_t base64_size(size_t len) { return (len + 2) / 3 * 4; }

/// Encode to base64 without using the heap. Writes base64_size(len) characters and a terminator.
static size_t base64_encode_to(const uint8_t *data, size_t len, char *out) {
  static const uint8_t ALPHABET[] PROGMEM = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char *p = out;
  for (size_t i = 0; i < len; i += 3) {
    const size_t remaining = len - i;
    const uint32_t bits =
        (data[i] << 16) | (remaining > 1 ? data[i + 1] << 8 : 0) | (remaining > 2 ? data[i + 2] : 0);
    *p++ = progmem_read_byte(&ALPHABET[(bits >> 18) & 63]);
    *p++ = progmem_read_byte(&ALPHABET[(bits >> 12) & 63]);
    *p++ = remaining > 1 ? progmem_read_byte(&ALPHABET[(bits >> 6) & 63]) : '=';
    *p++ = remaining > 2 ? progmem_read_byte(&ALPHABET[bits & 63]) : '=';
  }
  *p = '\0';
  return p - out;
}

void WebServer::set_auth(const char *username, const char *password, bool use_encryption) {
  this->credentials_.username = username;
  this->credentials_.password = password;
#ifdef USE_WEBKEYPAD_ENCRYPTION
  this->credentials_.crypt = use_encryption;

  // The page derives the same two keys from the login form, so this must not change.
  static const char *const SALT = "77992288";
  const std::string secret = std::string(username) + SALT + password;
  SHA256HMAC aes_key(secret.data(), secret.size());
  aes_key.doUpdate("aeskey");
  aes_key.doFinal(this->credentials_.aes_key);
  SHA256HMAC hmac_key(secret.data(), secret.size());
  hmac_key.doUpdate("hmackey");
  hmac_key.doFinal(this->credentials_.hmac_key);
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Sessions
// ---------------------------------------------------------------------------------------------------------------------

WebServer::Session &WebServer::create_session_(unsigned long id) {
  this->remove_session_(id);
  this->sessions_.push_back({id, 0, {}});
  Session &session = this->sessions_.back();
  uint8_t random[16];
  static_assert(base64_size(sizeof(random)) < sizeof(session.token), "token does not fit");
  random_bytes(random, sizeof(random));
  base64_encode_to(random, sizeof(random), session.token);
  return session;
}

WebServer::Session *WebServer::find_session_(unsigned long id) {
  for (auto &session : this->sessions_) {
    if (session.id == id)
      return &session;
  }
  return nullptr;
}

void WebServer::remove_session_(unsigned long id) {
  std::erase_if(this->sessions_, [id](const Session &session) { return session.id == id; });
}

// ---------------------------------------------------------------------------------------------------------------------
// HTTP digest authentication (RFC 2617, qop="auth")
// ---------------------------------------------------------------------------------------------------------------------

/// MD5 of the parts joined with colons, as lower case hex.
static void md5_hex(std::initializer_list<mg_str> parts, char (&out)[33]) {
  mg_md5_ctx ctx;
  mg_md5_init(&ctx);
  bool first = true;
  for (const mg_str &part : parts) {
    if (!first)
      mg_md5_update(&ctx, reinterpret_cast<const unsigned char *>(":"), 1);
    first = false;
    mg_md5_update(&ctx, reinterpret_cast<const unsigned char *>(part.buf), part.len);
  }
  unsigned char hash[16];
  mg_md5_final(&ctx, hash);
  mg_hex(hash, sizeof(hash), out);
}

static bool digest_matches(mg_http_message *hm, mg_str realm, const Credentials &credentials) {
  const mg_str *header = mg_http_get_header(hm, "Authorization");
  if (header == nullptr)
    return false;
  const auto get = [header](const char *name) { return mg_http_get_header_var(*header, mg_str(name)); };
  const mg_str username = get("username"), nonce = get("nonce"), nc = get("nc"), cnonce = get("cnonce"),
               qop = get("qop"), response = get("response"), uri = get("uri");
  if (username.len == 0 || nonce.len == 0 || nc.len == 0 || cnonce.len == 0 || qop.len == 0 || response.len == 0 ||
      uri.len == 0)
    return false;

  char ha1[33], ha2[33], expected[33];
  md5_hex({username, realm, mg_str(credentials.password)}, ha1);
  md5_hex({hm->method, hm->uri}, ha2);
  md5_hex({mg_str(ha1), nonce, nc, cnonce, qop, mg_str(ha2)}, expected);
  return mg_strcasecmp(response, mg_str(expected)) == 0;
}

bool check_digest_auth(mg_connection *c, mg_http_message *hm, const Credentials &credentials) {
  static const char *const REALM = "webkeypad";
  if (digest_matches(hm, mg_str(REALM), credentials))
    return true;

  uint8_t random[8];
  char nonce[2 * sizeof(random) + 1];
  mg_random(random, sizeof(random));
  mg_hex(random, sizeof(random), nonce);
  char reply[160];
  int len = ESPHOME_snprintf_P(reply, sizeof(reply),
                               ESPHOME_PSTR("HTTP/1.1 401 Unauthorized\r\n"
                                            "WWW-Authenticate: Digest qop=\"auth\", realm=\"%s\", nonce=\"%s\"\r\n"
                                            "Content-Length: 0\r\n\r\n"),
                               REALM, nonce);
  mg_send(c, reply, len);
  c->recv.len = 0;
  c->is_resp = 0;
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Encryption: AES-256-CBC, authenticated with HMAC-SHA256
// ---------------------------------------------------------------------------------------------------------------------

#ifdef USE_WEBKEYPAD_ENCRYPTION
std::string WebServer::encrypt_(const char *data, size_t len) const {
  // The page expects a zero byte after the text, then padding up to a whole number of blocks. Unlike PKCS#7, there is
  // no padding at all when the text and its zero byte already fill the last block.
  const size_t padded_len = (len + 1 + AES_BLOCKSIZE - 1) / AES_BLOCKSIZE * AES_BLOCKSIZE;
  const uint8_t padding = padded_len - (len + 1);

  uint8_t iv[AES_IV_SIZE];
  random_bytes(iv, sizeof(iv));

  // Three blocks at a time: a multiple of the AES block size and of the 3 bytes that make up 4 base64 characters.
  // This way the result is the only heap allocation.
  static constexpr size_t CHUNK_SIZE = 3 * AES_BLOCKSIZE;
  uint8_t chunk[CHUNK_SIZE];
  char base64[base64_size(CHUNK_SIZE) + 1];

  std::string out;
  out.reserve(base64_size(sizeof(iv)) + base64_size(padded_len) + base64_size(SHA256HMAC_SIZE) + 32);

  // The hash covers the base64 text of the iv, followed by that of the data.
  SHA256HMAC hmac(reinterpret_cast<const char *>(this->credentials_.hmac_key), sizeof(this->credentials_.hmac_key));
  size_t n = base64_encode_to(iv, sizeof(iv), base64);
  hmac.doUpdate(base64, n);
  out += "{\"iv\":\"";
  out.append(base64, n);
  out += "\",\"data\":\"";

  AES aes(this->credentials_.aes_key, iv, AES::AES_MODE_256, AES::CIPHER_ENCRYPT);
  for (size_t offset = 0; offset < padded_len; offset += CHUNK_SIZE) {
    const size_t chunk_len = std::min(CHUNK_SIZE, padded_len - offset);
    const size_t text_len = offset < len ? std::min(chunk_len, len - offset) : 0;
#ifdef USE_ESP8266
    memcpy_P(chunk, data + offset, text_len);
#else
    memcpy(chunk, data + offset, text_len);
#endif
    for (size_t i = text_len; i < chunk_len; i++)
      chunk[i] = offset + i == len ? 0 : padding;
    aes.process(chunk, chunk, chunk_len);
    n = base64_encode_to(chunk, chunk_len, base64);
    hmac.doUpdate(base64, n);
    out.append(base64, n);
  }

  uint8_t hash[SHA256HMAC_SIZE];
  hmac.doFinal(hash);
  n = base64_encode_to(hash, sizeof(hash), base64);
  out += "\",\"hash\":\"";
  out.append(base64, n);
  out += "\"}";
  return out;
}

bool WebServer::decrypt_(JsonObject doc, std::string &out) {
  const char *iv_text = doc[ESPHOME_F("iv")] | "";
  const char *data_text = doc[ESPHOME_F("data")] | "";
  const char *hash_text = doc[ESPHOME_F("hash")] | "";
  const char *seq_text = doc[ESPHOME_F("seq")] | "";
  const int seq = doc[ESPHOME_F("seq")].as<int>();

  // The session token and an increasing sequence number prevent that a recorded message can be sent again.
  // Both are optional for now.
  Session *session = nullptr;
  if (!doc[ESPHOME_F("cid")].isNull()) {
    session = this->find_session_(doc[ESPHOME_F("cid")].as<unsigned long>());
    if (session == nullptr || (seq > 0 && seq <= session->last_seq))
      return false;
  }

  // Check the hash before using any of the data.
  SHA256HMAC hmac(reinterpret_cast<const char *>(this->credentials_.hmac_key), sizeof(this->credentials_.hmac_key));
  hmac.doUpdate(iv_text);
  if (session != nullptr)
    hmac.doUpdate(session->token);
  hmac.doUpdate(seq_text);
  hmac.doUpdate(data_text);
  uint8_t hash[SHA256HMAC_SIZE];
  char expected[base64_size(sizeof(hash)) + 1];
  hmac.doFinal(hash);
  base64_encode_to(hash, sizeof(hash), expected);
  if (strcmp(expected, hash_text) != 0) {
    ESP_LOGD(TAG, "Hash of the encrypted message does not match");
    return false;
  }
  if (session != nullptr && seq > 0)
    session->last_seq = seq;

  uint8_t iv[AES_IV_SIZE];
  if (base64_decode(reinterpret_cast<const uint8_t *>(iv_text), strlen(iv_text), iv, sizeof(iv)) != sizeof(iv))
    return false;

  // Decode and decrypt in place.
  const size_t data_text_len = strlen(data_text);
  out.resize(data_text_len / 4 * 3 + 3);
  auto *buf = reinterpret_cast<uint8_t *>(out.data());
  const size_t len =
      base64_decode(reinterpret_cast<const uint8_t *>(data_text), data_text_len, buf, out.size());
  if (len == 0 || len % AES_BLOCKSIZE != 0)
    return false;
  AES aes(this->credentials_.aes_key, iv, AES::AES_MODE_256, AES::CIPHER_DECRYPT);
  aes.process(buf, buf, len);
  // The page adds a zero byte after the text; the padding follows it.
  out.resize(strnlen(out.data(), len));
  return !out.empty();
}
#endif  // USE_WEBKEYPAD_ENCRYPTION

}  // namespace web_keypad
}  // namespace esphome
