// Digest authentication, encryption, and the sessions that protect encrypted requests against replay.

#include "web_server.h"

#include <algorithm>
#include <cstdlib>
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
    const uint32_t bits = (data[i] << 16) | (remaining > 1 ? data[i + 1] << 8 : 0) | (remaining > 2 ? data[i + 2] : 0);
    *p++ = progmem_read_byte(&ALPHABET[(bits >> 18) & 63]);
    *p++ = progmem_read_byte(&ALPHABET[(bits >> 12) & 63]);
    *p++ = remaining > 1 ? progmem_read_byte(&ALPHABET[(bits >> 6) & 63]) : '=';
    *p++ = remaining > 2 ? progmem_read_byte(&ALPHABET[bits & 63]) : '=';
  }
  *p = '\0';
  return p - out;
}

void WebServer::set_auth(const char *username, const char *password) {
  this->credentials_.username = username;
  this->credentials_.password = password;
}

#ifdef USE_WEBKEYPAD_ENCRYPTION
// The keys are calculated while compiling, see _add_encryption() in __init__.py.
void WebServer::set_encryption_keys(const uint8_t *keys) {
  this->credentials_.crypt = true;
  progmem_memcpy(this->credentials_.aes_key, keys, sizeof(this->credentials_.aes_key));
  progmem_memcpy(this->credentials_.hmac_key, keys + sizeof(this->credentials_.aes_key),
                 sizeof(this->credentials_.hmac_key));
}
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Sessions
// ---------------------------------------------------------------------------------------------------------------------

WebServer::Session &WebServer::create_session_(unsigned long id) {
  this->remove_session_(id);
  this->sessions_.push_back({});
  Session &session = this->sessions_.back();
  session.id = id;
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

static constexpr uint32_t COUNTER_WINDOW = 32;  // bits in RequestCounter::seen

bool WebServer::RequestCounter::is_new(uint32_t count) const {
  if (count == 0)
    return false;
  if (count > this->last_count)
    return true;
  const uint32_t age = this->last_count - count;
  return age < COUNTER_WINDOW && (this->seen & (1UL << age)) == 0;
}

void WebServer::RequestCounter::add(uint32_t count) {
  if (count > this->last_count) {
    const uint32_t step = count - this->last_count;
    this->seen = (step < COUNTER_WINDOW ? this->seen << step : 0) | 1;
    this->last_count = count;
  } else {
    this->seen |= 1UL << (this->last_count - count);
  }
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

/// The path and query as they were sent. mongoose splits them at the question mark.
static mg_str request_target(const mg_http_message *hm) {
  const size_t query_len = hm->query.buf != nullptr ? hm->query.len + 1 : 0;
  return mg_str_n(hm->uri.buf, hm->uri.len + query_len);
}

/// Whether the response was made with the right username and password.
static bool digest_matches(mg_http_message *hm, const mg_str &header, mg_str realm, const Credentials &credentials) {
  const auto get = [&header](const char *name) { return mg_http_get_header_var(header, mg_str(name)); };
  const mg_str nonce = get("nonce"), nc = get("nc"), cnonce = get("cnonce"), qop = get("qop"),
               response = get("response");
  if (nonce.len == 0 || nc.len == 0 || cnonce.len == 0 || qop.len == 0 || response.len == 0)
    return false;

  char ha1[33], ha2[33], expected[33];
  // Our own username, not the one in the request: with any other the response does not match.
  md5_hex({mg_str(credentials.username), realm, mg_str(credentials.password)}, ha1);
  md5_hex({hm->method, request_target(hm)}, ha2);
  md5_hex({mg_str(ha1), nonce, nc, cnonce, qop, mg_str(ha2)}, expected);
  return mg_strcasecmp(response, mg_str(expected)) == 0;
}

bool WebServer::use_nonce_(mg_str nonce, mg_str count_text) {
  Nonce received{};
  if (nonce.len != 2 * sizeof(received.value) ||
      parse_hex(nonce.buf, nonce.len, received.value, sizeof(received.value)) != nonce.len)
    return false;
  static constexpr uint8_t FREE[sizeof(received.value)] = {};
  if (memcmp(received.value, FREE, sizeof(FREE)) == 0)
    return false;
  const auto it = std::find_if(this->nonces_.begin(), this->nonces_.end(), [&received](const Nonce &entry) {
    return memcmp(entry.value, received.value, sizeof(entry.value)) == 0;
  });
  char hex[9];
  if (it == this->nonces_.end() || count_text.len >= sizeof(hex))
    return false;
  memcpy(hex, count_text.buf, count_text.len);
  hex[count_text.len] = '\0';
  const uint32_t count = strtoul(hex, nullptr, 16);
  if (!it->is_new(count))
    return false;
  it->add(count);
  std::rotate(this->nonces_.begin(), it, it + 1);
  return true;
}

bool WebServer::check_digest_auth_(mg_connection *c, mg_http_message *hm) {
  static const char *const REALM = "webkeypad";
  const mg_str *header = mg_http_get_header(hm, "Authorization");
  const bool matches = header != nullptr && digest_matches(hm, *header, mg_str(REALM), this->credentials_);
  if (matches &&
      this->use_nonce_(mg_http_get_header_var(*header, mg_str("nonce")), mg_http_get_header_var(*header, mg_str("nc"))))
    return true;

  // Replace the oldest nonce that was never used, so that requests without a login can't push out those in use.
  auto slot = std::find_if(this->nonces_.rbegin(), this->nonces_.rend(),
                           [](const Nonce &entry) { return entry.last_count == 0; });
  if (slot == this->nonces_.rend())
    slot = this->nonces_.rbegin();
  *slot = {};
  random_bytes(slot->value, sizeof(slot->value));
  char nonce[2 * sizeof(slot->value) + 1];
  mg_hex(slot->value, sizeof(slot->value), nonce);

  // "stale" tells the browser to repeat the request with the new nonce, without asking for the password again.
  char reply[176];
  int len = ESPHOME_snprintf_P(reply, sizeof(reply),
                               ESPHOME_PSTR("HTTP/1.1 401 Unauthorized\r\n"
                                            "WWW-Authenticate: Digest qop=\"auth\", realm=\"%s\", nonce=\"%s\"%s\r\n"
                                            "Content-Length: 0\r\n\r\n"),
                               REALM, nonce, matches ? ", stale=true" : "");
  mg_send(c, reply, len);
  // The newest one goes to the front
  std::rotate(this->nonces_.begin(), slot.base() - 1, slot.base());
  c->recv.len = 0;
  c->is_resp = 0;
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Other websites
//
// Any website that is open in a browser can make that browser send requests to this device. The browser adds the header
// "Origin" with the address of the site to those that could do something. Our own page has our own address there.
// ---------------------------------------------------------------------------------------------------------------------

bool check_origin(mg_connection *c, mg_http_message *hm) {
#ifdef USE_WEBKEYPAD_ALLOW_ANY_ORIGIN
  return true;
#else
  const mg_str *origin = mg_http_get_header(hm, "Origin");
  if (origin == nullptr || origin->len == 0)
    return true;  // not from a page, for example a script

  const mg_str *host = mg_http_get_header(hm, "Host");
  for (const char *scheme : {"http://", "https://"}) {
    const size_t scheme_len = strlen(scheme);
    if (host != nullptr && origin->len > scheme_len && strncmp(origin->buf, scheme, scheme_len) == 0 &&
        mg_strcasecmp(mg_str_n(origin->buf + scheme_len, origin->len - scheme_len), *host) == 0)
      return true;
  }
#ifdef USE_WEBKEYPAD_ALLOWED_ORIGINS
  for (const char *allowed : {USE_WEBKEYPAD_ALLOWED_ORIGINS}) {
    if (mg_strcasecmp(*origin, mg_str(allowed)) == 0)
      return true;
  }
#endif

  ESP_LOGW(TAG, "Refused a request from %.*s, see the option allowed_origins", (int) std::min<size_t>(origin->len, 100),
           origin->buf);
  mg_http_reply(c, 403, "", "");
  return false;
#endif
}

// ---------------------------------------------------------------------------------------------------------------------
// Encryption: AES-256-CBC, authenticated with HMAC-SHA256
// ---------------------------------------------------------------------------------------------------------------------

#ifdef USE_WEBKEYPAD_ENCRYPTION
// {"iv":"...","data":"...","hash":"..."}, with base64 in each field
static constexpr char ENCRYPTED_IV[] = "{\"iv\":\"";
static constexpr char ENCRYPTED_DATA[] = "\",\"data\":\"";
static constexpr char ENCRYPTED_HASH[] = "\",\"hash\":\"";
static constexpr char ENCRYPTED_END[] = "\"}";

/// Length of the text with a zero byte after it, padded to a whole number of blocks.
static size_t padded_size(size_t len) { return (len + 1 + AES_BLOCKSIZE - 1) / AES_BLOCKSIZE * AES_BLOCKSIZE; }

size_t encrypted_size(size_t len) {
  return sizeof(ENCRYPTED_IV) - 1 + base64_size(AES_IV_SIZE) + sizeof(ENCRYPTED_DATA) - 1 +
         base64_size(padded_size(len)) + sizeof(ENCRYPTED_HASH) - 1 + base64_size(SHA256HMAC_SIZE) +
         sizeof(ENCRYPTED_END) - 1;
}

template<typename F> void WebServer::encrypt_to_(const char *data, size_t len, F &&write) const {
  // The page expects a zero byte after the text, then padding up to a whole number of blocks. Unlike PKCS#7, there is
  // no padding at all when the text and its zero byte already fill the last block.
  const size_t padded_len = padded_size(len);
  const uint8_t padding = padded_len - (len + 1);

  uint8_t iv[AES_IV_SIZE];
  random_bytes(iv, sizeof(iv));

  // Three blocks at a time: a multiple of the AES block size and of the 3 bytes that make up 4 base64 characters.
  static constexpr size_t CHUNK_SIZE = 3 * AES_BLOCKSIZE;
  uint8_t chunk[CHUNK_SIZE];
  char base64[base64_size(CHUNK_SIZE) + 1];

  // The hash covers the base64 text of the iv, followed by that of the data.
  SHA256HMAC hmac(reinterpret_cast<const char *>(this->credentials_.hmac_key), sizeof(this->credentials_.hmac_key));
  size_t n = base64_encode_to(iv, sizeof(iv), base64);
  hmac.doUpdate(base64, n);
  write(ENCRYPTED_IV, sizeof(ENCRYPTED_IV) - 1);
  write(base64, n);
  write(ENCRYPTED_DATA, sizeof(ENCRYPTED_DATA) - 1);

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
    write(base64, n);
  }

  uint8_t hash[SHA256HMAC_SIZE];
  hmac.doFinal(hash);
  n = base64_encode_to(hash, sizeof(hash), base64);
  write(ENCRYPTED_HASH, sizeof(ENCRYPTED_HASH) - 1);
  write(base64, n);
  write(ENCRYPTED_END, sizeof(ENCRYPTED_END) - 1);
}

std::string WebServer::encrypt_(const char *data, size_t len) const {
  std::string out;
  out.reserve(encrypted_size(len));
  this->encrypt_to_(data, len, [&out](const char *part, size_t part_len) { out.append(part, part_len); });
  return out;
}

bool WebServer::send_encrypted_(mg_connection *c, const char *data, size_t len) const {
  if (!reserve_send(c, encrypted_size(len)))
    return false;
  this->encrypt_to_(data, len, [c](const char *part, size_t part_len) { send_data(c, part, part_len); });
  return true;
}

bool WebServer::decrypt_(JsonObject doc, std::string &out) {
  const char *iv_text = doc[ESPHOME_F("iv")] | "";
  const char *data_text = doc[ESPHOME_F("data")] | "";
  const char *hash_text = doc[ESPHOME_F("hash")] | "";
  const char *seq_text = doc[ESPHOME_F("seq")] | "";
  const uint32_t seq = parse_number<uint32_t>(seq_text).value_or(0);

  // The token of the session and the sequence number prevent that a recorded message can be sent again.
  Session *session = nullptr;
  if (!doc[ESPHOME_F("cid")].isNull()) {
    session = this->find_session_(doc[ESPHOME_F("cid")].as<unsigned long>());
    if (session == nullptr || !session->is_new(seq)) {
      ESP_LOGD(TAG, "Refused an encrypted message that is old or was sent before");
      return false;
    }
  } else {
#ifndef USE_WEBKEYPAD_OPTIONAL_SEQUENCE
    ESP_LOGW(TAG, "Refused an encrypted message without cid and seq");
    return false;
#endif
  }

  // Check the hash before using any of the data.
  SHA256HMAC hmac(reinterpret_cast<const char *>(this->credentials_.hmac_key), sizeof(this->credentials_.hmac_key));
  hmac.doUpdate(iv_text);
  if (session != nullptr) {
    hmac.doUpdate(session->token);
    hmac.doUpdate(seq_text);
  }
  hmac.doUpdate(data_text);
  uint8_t hash[SHA256HMAC_SIZE];
  char expected[base64_size(sizeof(hash)) + 1];
  hmac.doFinal(hash);
  base64_encode_to(hash, sizeof(hash), expected);
  if (strcmp(expected, hash_text) != 0) {
    ESP_LOGD(TAG, "Hash of the encrypted message does not match");
    return false;
  }
  if (session != nullptr)
    session->add(seq);

  uint8_t iv[AES_IV_SIZE];
  if (base64_decode(reinterpret_cast<const uint8_t *>(iv_text), strlen(iv_text), iv, sizeof(iv)) != sizeof(iv))
    return false;

  // Decode and decrypt in place.
  const size_t data_text_len = strlen(data_text);
  out.resize(data_text_len / 4 * 3 + 3);
  auto *buf = reinterpret_cast<uint8_t *>(out.data());
  const size_t len = base64_decode(reinterpret_cast<const uint8_t *>(data_text), data_text_len, buf, out.size());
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
