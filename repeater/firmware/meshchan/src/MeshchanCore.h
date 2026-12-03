#pragma once
// MeshChile · núcleo del protocolo meshchan v0.1 para el firmware
// repetidor+observer+bridge.
//
// Todo lo de aquí es lógica pura: no toca radio, WiFi, MQTT ni Arduino, así
// que se compila y se prueba en el PC (test/test_core.cpp) contra los vectores
// que genera la implementación de referencia en Rust (bridge-msc,
// `cargo run --example vectores`). Si un vector deja de coincidir, se rompió la
// compatibilidad de cable con los otros bridges: se arregla el C++, nunca el JSON.
//
// Contrato (meshchan-spec v0.1 + las dos aclaraciones de bridge-msc):
//  - id = hex(SHA1(channel 0x1F sender_id 0x1F text 0x1F decimal(ts/30))[0..8])
//  - sender_id es el NICK (GRP_TXT no trae identidad del emisor)
//  - el texto va BYTE A BYTE: solo se quita el separador ":" + UN espacio
//  - lo inyectado a la RF es "[<isla>] <nick>: <texto>", y el firmware le
//    antepone "<nombre_nodo>: "; todo junto cabe en MAX_TEXT_LEN (160)
//
// Sin memoria dinámica: buffers fijos y salidas con capacidad explícita.

#include <stddef.h>
#include <stdint.h>

namespace meshchan {

static const int PROTOCOL_VERSION = 1;
static const uint32_t ID_BUCKET_SECS = 30;
static const size_t FIRMWARE_MAX_TEXT_LEN = 160;   // MAX_TEXT_LEN de BaseChatMesh.h
static const size_t ID_HEX_LEN = 16;               // 8 bytes en hex

// ---- SHA1 (portable, para que el PC y el ESP32 calculen exactamente igual) ----
struct Sha1 {
  uint32_t h[5];
  uint64_t total_len;
  uint8_t buf[64];
  size_t buf_len;
  void init();
  void update(const void* data, size_t len);
  void final(uint8_t out[20]);
};

// ---- id canónico ----
// `out` debe tener al menos ID_HEX_LEN + 1 bytes (queda terminado en '\0').
void messageIdBucket(const char* channel, const char* sender_id, const char* text,
                     uint64_t bucket, char* out);
void messageId(const char* channel, const char* sender_id, const char* text,
               uint64_t ts, char* out);
// Id del bucket anterior (spec §7): no baja de 0.
void messageIdPrevio(const char* channel, const char* sender_id, const char* text,
                     uint64_t ts, char* out);

// ---- separar "nick: texto" ----
// Parte en el PRIMER ':'. Hay nick si el prefijo no está vacío y, si trae
// espacios, mide <= 24 bytes. Se quita exactamente un ' ' tras el ':'.
// No copia nada: `text` apunta dentro de `raw`.
struct SplitResult {
  bool has_nick;
  const char* nick;      // apunta a raw (sin terminador propio)
  size_t nick_len;
  const char* text;      // apunta a raw, terminado donde termina raw
};
SplitResult splitSender(const char* raw);

// ---- recortes UTF-8 ----
// Largo en bytes <= max que no parte un carácter UTF-8.
size_t truncateLen(const char* s, size_t len, size_t max);
// Copia `s` recortado a `max` bytes (sin partir UTF-8) en `out` (cap incluye el '\0').
size_t truncateCopy(const char* s, size_t max, char* out, size_t out_cap);

// ---- texto a inyectar a la RF ----
// "[<island>] <sender>: <text>"; sin sender usa sender_id recortado a 12 bytes;
// sin ninguno, "[<island>] <text>". Recortado a `max` bytes. Devuelve el largo.
size_t formatInjection(const char* island, const char* sender, const char* sender_id,
                       const char* text, size_t max, char* out, size_t out_cap);

// Bytes que le quedan al texto inyectado una vez que el firmware anteponga
// "<nombre_nodo>: ". Nunca menos de 1.
size_t textBudget(size_t configured, const char* node_name);

// ---- deduplicación: anillo fijo de ids con TTL ----
// Clave de 8 bytes de un id: los ids canónicos son 16 hex; un id ajeno con otro
// formato se resume con SHA1 para no perder la deduplicación. false si está vacío.
bool dedupKey(const char* id_hex, uint64_t& out);

template <int N>
class Dedup {
 public:
  explicit Dedup(uint32_t ttl_ms = 600000) : _ttl_ms(ttl_ms), _next(0) {
    for (int i = 0; i < N; i++) _slots[i].used = false;
  }
  void setTtl(uint32_t ttl_ms) { _ttl_ms = ttl_ms; }
  // true si el id no estaba (vigente) y quedó insertado.
  bool insertIfAbsent(const char* id_hex, uint32_t now_ms) {
    uint64_t k;
    if (!key(id_hex, k)) return true;   // id vacío: no se deduplica, pero tampoco se bloquea
    int found = find(k, now_ms);
    if (found >= 0) return false;
    Slot& s = _slots[_next];
    s.key = k; s.at = now_ms; s.used = true;
    _next = (_next + 1) % N;            // al llenarse pisa el más viejo
    return true;
  }
  bool contains(const char* id_hex, uint32_t now_ms) const {
    uint64_t k;
    if (!key(id_hex, k)) return false;
    return find(k, now_ms) >= 0;
  }
  int size(uint32_t now_ms) const {
    int n = 0;
    for (int i = 0; i < N; i++) if (live(_slots[i], now_ms)) n++;
    return n;
  }

 private:
  struct Slot { uint64_t key; uint32_t at; bool used; };
  Slot _slots[N];
  uint32_t _ttl_ms;
  int _next;

  bool live(const Slot& s, uint32_t now_ms) const {
    return s.used && (uint32_t)(now_ms - s.at) < _ttl_ms;
  }
  int find(uint64_t k, uint32_t now_ms) const {
    for (int i = 0; i < N; i++) if (live(_slots[i], now_ms) && _slots[i].key == k) return i;
    return -1;
  }
  static bool key(const char* id, uint64_t& out) { return dedupKey(id, out); }
};

// ---- límite de tasa (token bucket + intervalo mínimo), por canal ----
enum class Denial : uint8_t { None, SinTokens, MuySeguido };

class RateLimiter {
 public:
  RateLimiter() { configure(10, 5, 3000, 0); }
  void configure(uint32_t per_min, uint32_t burst, uint32_t min_interval_ms, uint32_t now_ms);
  Denial tryAcquire(uint32_t now_ms);
  float tokens() const { return _tokens; }

 private:
  float _capacity, _refill_per_ms, _tokens;
  uint32_t _min_interval_ms, _last_refill, _last_grant;
  bool _granted_once;
};

// ---- payload JSON del hub ----
struct ChanMessage {
  int v;
  char id[40];
  char channel[32];
  char text[256];
  char sender[64];
  char sender_id[64];
  char origin_bridge[72];   // pubkey hex (64) del bridge
  char origin_island[16];
  uint64_t ts;
};

// Serializa con los 9 campos del contrato. Devuelve el largo, o 0 si no cupo.
size_t encodeMessage(const ChanMessage& m, char* out, size_t out_cap);
// false si el payload es ilegible o le falta un campo obligatorio
// (como serde en bridge-msc: `v` vale 1 y `sender` "" si no vienen).
bool decodeMessage(const char* payload, size_t len, ChanMessage& out);

enum class Inbound : uint8_t { EcoPropio, OtroCanal, VersionIncompatible, Inyectar };
// `channels`: nombres de los canales puenteados (sin '#').
Inbound classifyInbound(const ChanMessage& m, const char* my_pubkey_hex,
                        const char* const* channels, int n_channels);

// Topic de un canal: "<prefix>/<channel>" (prefix p.ej. "meshchan/CL").
size_t buildTopic(const char* prefix, const char* channel, char* out, size_t out_cap);

}  // namespace meshchan
