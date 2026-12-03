// MeshChile · núcleo del protocolo meshchan v0.1. Ver MeshchanCore.h.

#include "MeshchanCore.h"

#include <ArduinoJson.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

namespace meshchan {

// ===================================================================== SHA1

static inline uint32_t rol(uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }

static void sha1Block(uint32_t h[5], const uint8_t* p) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) |
           ((uint32_t)p[4 * i + 2] << 8) | (uint32_t)p[4 * i + 3];
  }
  for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20)      { f = (b & c) | (~b & d);           k = 0x5A827999; }
    else if (i < 40) { f = b ^ c ^ d;                    k = 0x6ED9EBA1; }
    else if (i < 60) { f = (b & c) | (b & d) | (c & d);  k = 0x8F1BBCDC; }
    else             { f = b ^ c ^ d;                    k = 0xCA62C1D6; }
    uint32_t t = rol(a, 5) + f + e + k + w[i];
    e = d; d = c; c = rol(b, 30); b = a; a = t;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void Sha1::init() {
  h[0] = 0x67452301; h[1] = 0xEFCDAB89; h[2] = 0x98BADCFE; h[3] = 0x10325476; h[4] = 0xC3D2E1F0;
  total_len = 0;
  buf_len = 0;
}

void Sha1::update(const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data;
  total_len += len;
  while (len > 0) {
    size_t n = 64 - buf_len;
    if (n > len) n = len;
    memcpy(buf + buf_len, p, n);
    buf_len += n; p += n; len -= n;
    if (buf_len == 64) { sha1Block(h, buf); buf_len = 0; }
  }
}

void Sha1::final(uint8_t out[20]) {
  uint64_t bits = total_len * 8;
  uint8_t pad = 0x80;
  update(&pad, 1);
  uint8_t zero = 0;
  while (buf_len != 56) update(&zero, 1);
  uint8_t len_be[8];
  for (int i = 0; i < 8; i++) len_be[i] = (uint8_t)(bits >> (56 - 8 * i));
  update(len_be, 8);
  for (int i = 0; i < 5; i++) {
    out[4 * i] = (uint8_t)(h[i] >> 24); out[4 * i + 1] = (uint8_t)(h[i] >> 16);
    out[4 * i + 2] = (uint8_t)(h[i] >> 8); out[4 * i + 3] = (uint8_t)h[i];
  }
}

// ===================================================================== id

static const char HEX_DIGITS[] = "0123456789abcdef";

void messageIdBucket(const char* channel, const char* sender_id, const char* text,
                     uint64_t bucket, char* out) {
  const uint8_t US = 0x1F;
  char num[24];
  snprintf(num, sizeof(num), "%llu", (unsigned long long)bucket);
  Sha1 s;
  s.init();
  s.update(channel, strlen(channel)); s.update(&US, 1);
  s.update(sender_id, strlen(sender_id)); s.update(&US, 1);
  s.update(text, strlen(text)); s.update(&US, 1);
  s.update(num, strlen(num));
  uint8_t d[20];
  s.final(d);
  for (int i = 0; i < 8; i++) {
    out[2 * i] = HEX_DIGITS[d[i] >> 4];
    out[2 * i + 1] = HEX_DIGITS[d[i] & 0x0F];
  }
  out[ID_HEX_LEN] = 0;
}

void messageId(const char* channel, const char* sender_id, const char* text, uint64_t ts, char* out) {
  messageIdBucket(channel, sender_id, text, ts / ID_BUCKET_SECS, out);
}

void messageIdPrevio(const char* channel, const char* sender_id, const char* text, uint64_t ts, char* out) {
  uint64_t b = ts / ID_BUCKET_SECS;
  messageIdBucket(channel, sender_id, text, b > 0 ? b - 1 : 0, out);
}

// ===================================================================== texto

SplitResult splitSender(const char* raw) {
  SplitResult r;
  r.has_nick = false; r.nick = raw; r.nick_len = 0; r.text = raw;
  const char* colon = strchr(raw, ':');
  if (!colon) return r;
  size_t n = (size_t)(colon - raw);
  if (n == 0) return r;
  bool has_space = memchr(raw, ' ', n) != NULL;
  if (has_space && n > 24) return r;     // frase larga con ':' al medio, no es un nick
  r.has_nick = true;
  r.nick_len = n;
  r.text = colon + 1;
  if (*r.text == ' ') r.text++;          // exactamente UN espacio del separador "%s: "
  return r;
}

static inline bool isUtf8Cont(uint8_t c) { return (c & 0xC0) == 0x80; }

size_t truncateLen(const char* s, size_t len, size_t max) {
  if (len <= max) return len;
  size_t end = max;
  while (end > 0 && isUtf8Cont((uint8_t)s[end])) end--;
  return end;
}

size_t truncateCopy(const char* s, size_t max, char* out, size_t out_cap) {
  if (out_cap == 0) return 0;
  size_t lim = max < out_cap - 1 ? max : out_cap - 1;
  size_t n = truncateLen(s, strlen(s), lim);
  memcpy(out, s, n);
  out[n] = 0;
  return n;
}

// Escribe hasta `lim` bytes y recuerda el byte que vendría justo después, para
// poder recortar en un límite de carácter sin componer el texto entero.
struct Appender {
  char* out; size_t lim; size_t pos; int byte_at_lim;
  void push(const char* s, size_t n) {
    for (size_t i = 0; i < n; i++) {
      if (pos < lim) out[pos] = s[i];
      else if (pos == lim) byte_at_lim = (uint8_t)s[i];
      pos++;
    }
  }
  void push(const char* s) { push(s, strlen(s)); }
  size_t finish() {
    size_t end = pos;
    if (pos > lim) {
      end = lim;
      int c = byte_at_lim;
      while (end > 0 && isUtf8Cont((uint8_t)c)) { end--; c = (uint8_t)out[end]; }
    }
    out[end] = 0;
    return end;
  }
};

static inline bool isAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

// Recorta espacios ASCII de los bordes. (Rust usa `trim()` Unicode; la
// diferencia solo afecta nicks con espacios Unicode en los bordes y NO toca el
// id, que se calcula del lado RF sin trim.)
static void trimAscii(const char* s, const char** start, size_t* len) {
  const char* a = s;
  const char* b = s + strlen(s);
  while (a < b && isAsciiSpace(*a)) a++;
  while (b > a && isAsciiSpace(b[-1])) b--;
  *start = a; *len = (size_t)(b - a);
}

size_t formatInjection(const char* island, const char* sender, const char* sender_id,
                       const char* text, size_t max, char* out, size_t out_cap) {
  if (out_cap == 0) return 0;
  const char* nombre; size_t nombre_len;
  trimAscii(sender, &nombre, &nombre_len);
  if (nombre_len == 0) {
    trimAscii(sender_id, &nombre, &nombre_len);
    nombre_len = truncateLen(nombre, nombre_len, 12);
  }
  Appender a;
  a.out = out; a.lim = max < out_cap - 1 ? max : out_cap - 1; a.pos = 0; a.byte_at_lim = -1;
  a.push("["); a.push(island); a.push("] ");
  if (nombre_len > 0) { a.push(nombre, nombre_len); a.push(": "); }
  a.push(text);
  return a.finish();
}

size_t textBudget(size_t configured, const char* node_name) {
  size_t prefijo = strlen(node_name) + 2;   // "nombre" + ": "
  size_t disponible = FIRMWARE_MAX_TEXT_LEN > prefijo ? FIRMWARE_MAX_TEXT_LEN - prefijo : 0;
  if (disponible < 1) disponible = 1;
  return configured < disponible ? configured : disponible;
}

// ===================================================================== dedup

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool dedupKey(const char* id, uint64_t& out) {
  size_t n = strlen(id);
  if (n == 0) return false;
  if (n == ID_HEX_LEN) {
    uint64_t k = 0;
    bool ok = true;
    for (size_t i = 0; i < n && ok; i++) {
      int v = hexVal(id[i]);
      if (v < 0) ok = false; else k = (k << 4) | (uint64_t)v;
    }
    if (ok) { out = k; return true; }
  }
  Sha1 s; s.init(); s.update(id, n);
  uint8_t d[20]; s.final(d);
  uint64_t k = 0;
  for (int i = 0; i < 8; i++) k = (k << 8) | d[i];
  out = k;
  return true;
}

// ===================================================================== rate limit

void RateLimiter::configure(uint32_t per_min, uint32_t burst, uint32_t min_interval_ms, uint32_t now_ms) {
  _capacity = (float)(burst > 0 ? burst : 1);
  _refill_per_ms = (float)per_min / 60000.0f;
  _tokens = _capacity;              // arranca lleno, como bridge-msc
  _min_interval_ms = min_interval_ms;
  _last_refill = now_ms;
  _last_grant = 0;
  _granted_once = false;
}

Denial RateLimiter::tryAcquire(uint32_t now_ms) {
  uint32_t elapsed = now_ms - _last_refill;   // aritmética sin signo: aguanta el wrap de millis()
  if (elapsed > 0) {
    _tokens += (float)elapsed * _refill_per_ms;
    if (_tokens > _capacity) _tokens = _capacity;
    _last_refill = now_ms;
  }
  if (_granted_once && (uint32_t)(now_ms - _last_grant) < _min_interval_ms) return Denial::MuySeguido;
  if (_tokens < 1.0f) return Denial::SinTokens;
  _tokens -= 1.0f;
  _last_grant = now_ms;
  _granted_once = true;
  return Denial::None;
}

// ===================================================================== JSON

size_t encodeMessage(const ChanMessage& m, char* out, size_t out_cap) {
  JsonDocument doc;
  doc["v"] = m.v;
  doc["id"] = m.id;
  doc["channel"] = m.channel;
  doc["text"] = m.text;
  doc["sender"] = m.sender;
  doc["sender_id"] = m.sender_id;
  doc["origin_bridge"] = m.origin_bridge;
  doc["origin_island"] = m.origin_island;
  doc["ts"] = m.ts;
  if (out_cap == 0 || measureJson(doc) + 1 > out_cap) return 0;
  return serializeJson(doc, out, out_cap);
}

static bool copyStr(JsonVariantConst v, char* dst, size_t cap, bool required) {
  if (v.isNull()) {
    if (required) return false;
    dst[0] = 0;
    return true;
  }
  if (!v.is<const char*>()) return false;
  truncateCopy(v.as<const char*>(), cap - 1, dst, cap);
  return true;
}

bool decodeMessage(const char* payload, size_t len, ChanMessage& out) {
  JsonDocument doc;
  if (deserializeJson(doc, payload, len)) return false;
  JsonObjectConst o = doc.as<JsonObjectConst>();
  if (o.isNull()) return false;

  JsonVariantConst v = o["v"];
  if (v.isNull()) out.v = PROTOCOL_VERSION;
  else if (v.is<uint8_t>()) out.v = v.as<uint8_t>();
  else return false;

  JsonVariantConst ts = o["ts"];
  if (!ts.is<uint64_t>()) return false;
  out.ts = ts.as<uint64_t>();

  return copyStr(o["id"], out.id, sizeof(out.id), true) &&
         copyStr(o["channel"], out.channel, sizeof(out.channel), true) &&
         copyStr(o["text"], out.text, sizeof(out.text), true) &&
         copyStr(o["sender"], out.sender, sizeof(out.sender), false) &&
         copyStr(o["sender_id"], out.sender_id, sizeof(out.sender_id), true) &&
         copyStr(o["origin_bridge"], out.origin_bridge, sizeof(out.origin_bridge), true) &&
         copyStr(o["origin_island"], out.origin_island, sizeof(out.origin_island), true);
}

Inbound classifyInbound(const ChanMessage& m, const char* my_pubkey_hex,
                        const char* const* channels, int n_channels) {
  if (m.v > PROTOCOL_VERSION) return Inbound::VersionIncompatible;
  if (strcasecmp(m.origin_bridge, my_pubkey_hex) == 0) return Inbound::EcoPropio;
  for (int i = 0; i < n_channels; i++) {
    if (strcmp(m.channel, channels[i]) == 0) return Inbound::Inyectar;
  }
  return Inbound::OtroCanal;
}

size_t buildTopic(const char* prefix, const char* channel, char* out, size_t out_cap) {
  size_t plen = strlen(prefix);
  while (plen > 0 && prefix[plen - 1] == '/') plen--;
  int n = snprintf(out, out_cap, "%.*s/%s", (int)plen, prefix, channel);
  if (n < 0 || (size_t)n >= out_cap) return 0;
  return (size_t)n;
}

}  // namespace meshchan
