// MeshChile · puente meshchan dentro del firmware repetidor+observer.
// Ver MeshchanBridge.h.

#if defined(WITH_MESHCHAN) && defined(ESP32)

#include "MeshchanBridge.h"

#include <Arduino.h>
#include <PsychicMqttClient.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <string.h>

#include "MeshchanCerts.h"

#if defined(MESHCHAN_DEBUG)
  // Solo escribe si el USB CDC está listo, para no colgar el loop (mismo criterio que el fork).
  #define MC_LOG(F, ...) do { if (Serial.availableForWrite() > 0) Serial.printf("MESHCHAN: " F "\n", ##__VA_ARGS__); } while (0)
#else
  #define MC_LOG(...) do {} while (0)
#endif

#define MESHCHAN_PREFS_FILE   "/meshchan"
#define MESHCHAN_PREFS_MAGIC  0x4D434831u   // "MCH1"
#define MESHCHAN_PREFS_VER    1

#ifndef MESHCHAN_INBOUND_MAX
  #define MESHCHAN_INBOUND_MAX 640      // payload JSON más grande que se acepta del hub
#endif
#ifndef MESHCHAN_INBOUND_DEPTH
  #define MESHCHAN_INBOUND_DEPTH 4      // mensajes del hub en espera del loop
#endif
#define MESHCHAN_TX_FAIL_REBOOT 5       // envíos rechazados seguidos (pool agotado) -> reboot

// Llave del canal público de MeshCore ("izOH6cXN6mrJ5e26oRXNcg==").
static const uint8_t PUBLIC_PSK[16] = {0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a,
                                       0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72};

struct InboundItem {
  uint16_t len;
  char data[MESHCHAN_INBOUND_MAX];
};

static QueueHandle_t s_inbound = nullptr;
static volatile int s_reserved_tls = 0;
static volatile uint32_t s_drop_oversize = 0, s_drop_full = 0;

int MeshchanBridge::reservedTlsSlots() { return s_reserved_tls; }

// Se ejecuta en la tarea de esp-mqtt: NO toca la malla, solo encola.
static void enqueueInbound(const char* payload) {
  if (!s_inbound) return;
  size_t n = strlen(payload);
  if (n >= MESHCHAN_INBOUND_MAX) { s_drop_oversize++; return; }
  static InboundItem item;   // solo la usa la tarea de esp-mqtt (callbacks serializados)
  item.len = (uint16_t)n;
  memcpy(item.data, payload, n);
  item.data[n] = 0;
  if (xQueueSend(s_inbound, &item, 0) != pdTRUE) s_drop_full++;
}

// ------------------------------------------------------------------- ciclo de vida

MeshchanBridge::MeshchanBridge()
    : _fs(nullptr), _mesh(nullptr), _host(nullptr), _n_ch(0), _mqtt(nullptr), _started(false),
      _subscribed_topics(false), _connected(false), _tx_fail_streak(0),
      _n_rf_pub(0), _n_rf_dup(0), _n_hub_rx(0), _n_hub_inj(0), _n_hub_eco(0), _n_hub_dup(0),
      _n_hub_rate(0), _n_hub_bad(0), _n_drop_queue(0), _n_tx_fail(0), _n_pub_fail(0) {
  _pubkey_hex[0] = 0;
  _client_id[0] = 0;
  defaults();
}

void MeshchanBridge::defaults() {
  memset(&_p, 0, sizeof(_p));
  _p.magic = MESHCHAN_PREFS_MAGIC;
  _p.version = MESHCHAN_PREFS_VER;
  _p.enabled = 0;                                   // de fábrica: APAGADO
  strcpy(_p.host, "bridge-msc.meshchile.cl");
  _p.port = 8884;
  strcpy(_p.prefix, "meshchan/CL");
  strcpy(_p.channels, "Public");
  _p.rate_per_min = 10;
  _p.rate_burst = 5;
  _p.rate_min_interval_s = 3;
  _p.max_text = 178;
}

void MeshchanBridge::begin(fs::FS* fs, mesh::Mesh* mesh, MeshchanHost* host, const uint8_t* self_pub_key) {
  _fs = fs;
  _mesh = mesh;
  _host = host;
  mesh::Utils::toHex(_pubkey_hex, self_pub_key, PUB_KEY_SIZE);
  snprintf(_client_id, sizeof(_client_id), "meshchan-%.12s", _pubkey_hex);

  if (!load()) defaults();
  applyChannels();
  _dedup.setTtl(600000);

  // La reserva de una conexión TLS se decide al arrancar: MQTTBridge la lee en
  // su begin(), que corre DESPUÉS de esto.
  s_reserved_tls = (_p.enabled && hasCredentials()) ? 1 : 0;
  MC_LOG("begin: %s, %d canal(es), reserva TLS=%d", _p.enabled ? "encendido" : "apagado",
         _n_ch, (int)s_reserved_tls);
}

bool MeshchanBridge::hasCredentials() const {
  return _p.host[0] && _p.port && _p.user[0] && _p.pass[0] && _p.iata[0];
}

// OJO con PsychicMqttClient: disconnect() (y el destructor, que lo llama) espera
// en un bucle el evento de desconexión, y si no llega el repetidor se cuelga en
// el loop. Por eso se usa forceStop(), que no espera, y el cliente NO se
// destruye nunca: se reutiliza (además, crear y destruir clientes TLS fragmenta
// el heap interno, lo mismo que evita el fork).
void MeshchanBridge::stop() {
  if (_mqtt && _started) _mqtt->forceStop();
  _started = false;
  _connected = false;
}

// Aplica host/puerto/credenciales nuevos: ensureStarted() vuelve a configurar
// y a conectar en la próxima vuelta del loop. Los topics (canales y prefijo) NO
// cambian en caliente: onTopic() no se puede deshacer, así que eso va con reboot.
void MeshchanBridge::restart() {
  stop();
}

void MeshchanBridge::ensureStarted() {
  if (_started) return;
  if (!_p.enabled || !hasCredentials() || s_reserved_tls == 0) return;
  if (!WiFi.isConnected()) return;   // el WiFi lo levanta el observer

  if (!s_inbound) {
    s_inbound = xQueueCreate(MESHCHAN_INBOUND_DEPTH, sizeof(InboundItem));
    if (!s_inbound) { MC_LOG("sin memoria para la cola"); return; }
  }
  if (!_mqtt) {
    _mqtt = new (std::nothrow) PsychicMqttClient();
    if (!_mqtt) { MC_LOG("sin memoria para el cliente MQTT"); return; }
  }

  static char uri[96];
  snprintf(uri, sizeof(uri), "mqtts://%s:%u", _p.host, (unsigned)_p.port);
  _mqtt->setServer(uri);
  _mqtt->setCACert(MESHCHAN_CA_PEM);
  _mqtt->setCredentials(_p.user, _p.pass);
  _mqtt->setClientId(_client_id);
  _mqtt->setKeepAlive(45);
  _mqtt->setCleanSession(true);
  _mqtt->setBufferSize(1024);
  _mqtt->setAutoReconnect(true);
#if ESP_IDF_VERSION_MAJOR == 5
  _mqtt->getMqttConfig()->network.reconnect_timeout_ms = 30000;   // menos churn de TLS si el hub cae
#else
  _mqtt->getMqttConfig()->reconnect_timeout_ms = 30000;
#endif

  if (!_subscribed_topics) {
    _mqtt->onConnect([this](bool) { _connected = true; MC_LOG("conectado al hub"); });
    _mqtt->onDisconnect([this](bool) { _connected = false; MC_LOG("desconectado del hub"); });
    for (int i = 0; i < _n_ch; i++) {
      char topic[96];
      if (meshchan::buildTopic(_p.prefix, _ch[i].name, topic, sizeof(topic)) == 0) continue;
      // onTopic copia el topic y se re-suscribe solo en cada reconexión.
      _mqtt->onTopic(topic, 1, [](char*, char* payload, int, int, bool) { enqueueInbound(payload); });
    }
    _subscribed_topics = true;
  }

  MC_LOG("conectando a %s como %s", uri, _p.user);
  _mqtt->connect();
  _started = true;
}

void MeshchanBridge::loop() {
  if (!_mesh) return;
  ensureStarted();
  drainInbound();
}

// ------------------------------------------------------------------- canales

void MeshchanBridge::applyChannels() {
  _n_ch = 0;
  const char* p = _p.channels;
  uint32_t now = millis();
  while (*p && _n_ch < MAX_CHANNELS) {
    while (*p == ',' || *p == ' ') p++;
    const char* start = p;
    while (*p && *p != ',') p++;
    size_t n = (size_t)(p - start);
    while (n > 0 && start[n - 1] == ' ') n--;
    if (*start == '#') { start++; if (n) n--; }
    if (n == 0 || n >= sizeof(_ch[0].name)) continue;

    Channel& c = _ch[_n_ch];
    memcpy(c.name, start, n);
    c.name[n] = 0;
    memset(&c.gc, 0, sizeof(c.gc));
    if (strcasecmp(c.name, "Public") == 0) {
      memcpy(c.gc.secret, PUBLIC_PSK, 16);
    } else {
      // Canal hashtag: llave = sha256("#nombre")[0..16], como la app y el AlertReporter.
      char tag[32];
      snprintf(tag, sizeof(tag), "#%s", c.name);
      mesh::Utils::sha256(c.gc.secret, 16, (const uint8_t*)tag, strlen(tag));
    }
    mesh::Utils::sha256(c.gc.hash, sizeof(c.gc.hash), c.gc.secret, 16);
    _n_ch++;
  }
  (void)now;
  applyRates();
}

void MeshchanBridge::applyRates() {
  uint32_t now = millis();
  for (int i = 0; i < _n_ch; i++) {
    _ch[i].limiter.configure(_p.rate_per_min, _p.rate_burst, (uint32_t)_p.rate_min_interval_s * 1000u, now);
  }
}

int MeshchanBridge::searchChannelsByHash(const uint8_t* hash, mesh::GroupChannel dest[], int max_matches) {
  if (!_p.enabled) return 0;
  int n = 0;
  for (int i = 0; i < _n_ch && n < max_matches; i++) {
    if (memcmp(_ch[i].gc.hash, hash, sizeof(_ch[i].gc.hash)) == 0) dest[n++] = _ch[i].gc;
  }
  return n;
}

bool MeshchanBridge::onGroupData(mesh::Packet* pkt, uint8_t type, const mesh::GroupChannel& channel,
                                 uint8_t* data, size_t len) {
  (void)pkt;
  const Channel* ch = nullptr;
  for (int i = 0; i < _n_ch; i++) {
    if (memcmp(_ch[i].gc.secret, channel.secret, sizeof(channel.secret)) == 0) { ch = &_ch[i]; break; }
  }
  if (!ch) return false;
  if (type != PAYLOAD_TYPE_GRP_TXT || len < 5) return true;
  if ((data[4] >> 2) != 0) return true;   // solo TXT_TYPE_PLAIN, como BaseChatMesh
  data[len] = 0;                          // el buffer de Mesh es MAX_PACKET_PAYLOAD: cabe
  publishFromRf(*ch, (const char*)&data[5]);
  return true;
}

// ------------------------------------------------------------------- RF -> hub

void MeshchanBridge::publishFromRf(const Channel& ch, const char* raw) {
  meshchan::SplitResult s = meshchan::splitSender(raw);
  char sender[64] = "";
  if (s.has_nick) {
    size_t n = meshchan::truncateLen(s.nick, s.nick_len, sizeof(sender) - 1);
    memcpy(sender, s.nick, n);
    sender[n] = 0;
  }
  // §8.1.1: nunca republicar lo propio. Lo que transmitimos ya queda marcado como
  // visto en la tabla de la malla, pero se compara igual que bridge-msc.
  if (sender[0] && _host && strcmp(sender, _host->meshchanNodeName()) == 0) return;
  if (!*s.text) return;

  uint32_t ts = _mesh->getRTCClock()->getCurrentTime();   // el observer lo mantiene por NTP
  uint32_t now = millis();
  meshchan::ChanMessage m;
  memset(&m, 0, sizeof(m));
  meshchan::messageId(ch.name, sender, s.text, ts, m.id);
  char prev[meshchan::ID_HEX_LEN + 1];
  meshchan::messageIdPrevio(ch.name, sender, s.text, ts, prev);
  if (_dedup.contains(prev, now) || !_dedup.insertIfAbsent(m.id, now)) { _n_rf_dup++; return; }

  if (!_connected || !_mqtt) { _n_pub_fail++; return; }

  m.v = meshchan::PROTOCOL_VERSION;
  strncpy(m.channel, ch.name, sizeof(m.channel) - 1);
  meshchan::truncateCopy(s.text, sizeof(m.text) - 1, m.text, sizeof(m.text));
  strcpy(m.sender, sender);
  strcpy(m.sender_id, sender);   // sender_id es el nick: GRP_TXT no trae identidad
  strncpy(m.origin_bridge, _pubkey_hex, sizeof(m.origin_bridge) - 1);
  strncpy(m.origin_island, _p.iata, sizeof(m.origin_island) - 1);
  m.ts = ts;

  static char body[768];
  size_t n = meshchan::encodeMessage(m, body, sizeof(body));
  char topic[96];
  if (n == 0 || meshchan::buildTopic(_p.prefix, ch.name, topic, sizeof(topic)) == 0) { _n_pub_fail++; return; }
  if (_mqtt->publish(topic, 1, false, body, (int)n, true) < 0) { _n_pub_fail++; return; }
  _n_rf_pub++;
  MC_LOG("RF->hub %s %s: %s", ch.name, sender, s.text);
}

// ------------------------------------------------------------------- hub -> RF

void MeshchanBridge::drainInbound() {
  if (!s_inbound) return;
  static InboundItem item;
  static meshchan::ChanMessage m;
  // Un mensaje por vuelta del loop: la malla (y el repetidor) no esperan.
  if (xQueueReceive(s_inbound, &item, 0) != pdTRUE) return;
  _n_hub_rx++;
  if (!meshchan::decodeMessage(item.data, item.len, m)) { _n_hub_bad++; return; }

  const char* names[MAX_CHANNELS];
  for (int i = 0; i < _n_ch; i++) names[i] = _ch[i].name;
  switch (meshchan::classifyInbound(m, _pubkey_hex, names, _n_ch)) {
    case meshchan::Inbound::EcoPropio: _n_hub_eco++; return;
    case meshchan::Inbound::OtroCanal: return;
    case meshchan::Inbound::VersionIncompatible: _n_hub_bad++; return;
    case meshchan::Inbound::Inyectar: break;
  }
  if (!_dedup.insertIfAbsent(m.id, millis())) { _n_hub_dup++; return; }
  injectToRf(m);
}

void MeshchanBridge::injectToRf(const meshchan::ChanMessage& m) {
  Channel* ch = nullptr;
  for (int i = 0; i < _n_ch; i++) if (strcmp(_ch[i].name, m.channel) == 0) { ch = &_ch[i]; break; }
  if (!ch || !_host) return;

  if (ch->limiter.tryAcquire(millis()) != meshchan::Denial::None) {
    _n_hub_rate++;
    MC_LOG("descartado por limite de tasa (%s, de %s)", ch->name, m.sender);
    return;
  }

  const char* node = _host->meshchanNodeName();
  size_t budget = meshchan::textBudget(_p.max_text, node);
  char text[meshchan::FIRMWARE_MAX_TEXT_LEN + 1];
  meshchan::formatInjection(m.origin_island, m.sender, m.sender_id, m.text, budget, text, sizeof(text));

  // Mismo payload que BaseChatMesh::sendGroupMessage: ts(4) + tipo(1) + "<nodo>: <texto>".
  uint8_t buf[5 + meshchan::FIRMWARE_MAX_TEXT_LEN + 1];
  uint32_t ts = _mesh->getRTCClock()->getCurrentTimeUnique();
  memcpy(buf, &ts, 4);
  buf[4] = 0;   // TXT_TYPE_PLAIN
  int n = snprintf((char*)&buf[5], meshchan::FIRMWARE_MAX_TEXT_LEN + 1, "%s: %s", node, text);
  if (n < 0) return;
  if ((size_t)n > meshchan::FIRMWARE_MAX_TEXT_LEN) n = (int)meshchan::FIRMWARE_MAX_TEXT_LEN;

  mesh::Packet* pkt = _mesh->createGroupDatagram(PAYLOAD_TYPE_GRP_TXT, ch->gc, buf, 5 + (size_t)n);
  if (!pkt) {
    // Pool de paquetes agotado (incidente del 2026-11-14 en el T-LoRa): con
    // varios seguidos el nodo no se recupera solo.
    _n_tx_fail++;
    if (++_tx_fail_streak >= MESHCHAN_TX_FAIL_REBOOT) {
      MC_LOG("%d envios rechazados seguidos (pool agotado?) - reiniciando", (int)_tx_fail_streak);
      _host->meshchanReboot();
    }
    return;
  }
  _tx_fail_streak = 0;
  _host->meshchanFlood(pkt);
  _n_hub_inj++;
  MC_LOG("hub->RF %s [%s] %s", ch->name, m.origin_island, m.sender);
}

// ------------------------------------------------------------------- persistencia

bool MeshchanBridge::load() {
  if (!_fs || !_fs->exists(MESHCHAN_PREFS_FILE)) return false;
  File f = _fs->open(MESHCHAN_PREFS_FILE, "r");
  if (!f) return false;
  MeshchanPrefs tmp;
  size_t n = f.read((uint8_t*)&tmp, sizeof(tmp));
  f.close();
  if (n != sizeof(tmp) || tmp.magic != MESHCHAN_PREFS_MAGIC || tmp.version != MESHCHAN_PREFS_VER) return false;
  // terminadores, por si el archivo viene corrupto
  tmp.host[sizeof(tmp.host) - 1] = 0; tmp.user[sizeof(tmp.user) - 1] = 0;
  tmp.pass[sizeof(tmp.pass) - 1] = 0; tmp.iata[sizeof(tmp.iata) - 1] = 0;
  tmp.prefix[sizeof(tmp.prefix) - 1] = 0; tmp.channels[sizeof(tmp.channels) - 1] = 0;
  _p = tmp;
  return true;
}

bool MeshchanBridge::save() {
  if (!_fs) return false;
  File f = _fs->open(MESHCHAN_PREFS_FILE, "w");
  if (!f) return false;
  size_t n = f.write((const uint8_t*)&_p, sizeof(_p));
  f.close();
  return n == sizeof(_p);
}

// ------------------------------------------------------------------- CLI

static bool startsWith(const char* s, const char* prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

bool MeshchanBridge::handleCommand(uint32_t sender_timestamp, const char* command, char* reply) {
  while (*command == ' ') command++;
  if (startsWith(command, "set meshchan.")) return cmdSet(sender_timestamp, command + 13, reply);
  if (startsWith(command, "get meshchan.")) return cmdGet(sender_timestamp, command + 13, reply);
  if (strcmp(command, "get meshchan") == 0 || strcmp(command, "meshchan") == 0) {
    formatStatus(reply);
    return true;
  }
  if (strcmp(command, "meshchan reconnect") == 0) {
    if (!_p.enabled) { strcpy(reply, "Err - meshchan apagado"); return true; }
    restart();
    strcpy(reply, "OK - reconectando");
    return true;
  }
  return false;
}

// Copia un valor de texto validando el largo. Responde el error en `reply`.
static bool setStr(char* dst, size_t cap, const char* val, const char* name, char* reply) {
  if (strlen(val) >= cap) {
    snprintf(reply, 160, "Err - %s: maximo %u caracteres", name, (unsigned)(cap - 1));
    return false;
  }
  strcpy(dst, val);
  return true;
}

bool MeshchanBridge::cmdSet(uint32_t sender_timestamp, const char* cfg, char* reply) {
  (void)sender_timestamp;   // escribir se permite por USB y por RF (admin)
  const char* sp = strchr(cfg, ' ');
  char key[24];
  size_t klen = sp ? (size_t)(sp - cfg) : strlen(cfg);
  if (klen == 0 || klen >= sizeof(key)) { strcpy(reply, "Err - uso: set meshchan.<campo> <valor>"); return true; }
  memcpy(key, cfg, klen);
  key[klen] = 0;
  const char* val = sp ? sp + 1 : "";
  while (*val == ' ') val++;

  bool reconnect = false;      // cambia algo de la conexión al hub (se aplica en caliente)
  bool needs_reboot = false;   // cambia los topics (canales o prefijo)
  if (strcmp(key, "enabled") == 0) {
    bool on;
    if (strcmp(val, "on") == 0) on = true;
    else if (strcmp(val, "off") == 0) on = false;
    else { strcpy(reply, "Err - uso: set meshchan.enabled on|off"); return true; }
    if (on && !hasCredentials()) {
      strcpy(reply, "Err - faltan datos: meshchan.user, .pass e .iata");
      return true;
    }
    _p.enabled = on ? 1 : 0;
    if (!save()) { strcpy(reply, "Err - no se pudo guardar"); return true; }
    if (!on) {
      stop();
      strcpy(reply, "OK - meshchan apagado (reboot libera la conexion TLS)");
    } else if (s_reserved_tls == 0) {
      strcpy(reply, "OK - meshchan encendido: haz reboot para activarlo");
    } else {
      strcpy(reply, "OK - meshchan encendido");
    }
    return true;
  } else if (strcmp(key, "host") == 0) {
    if (!setStr(_p.host, sizeof(_p.host), val, "host", reply)) return true;
    reconnect = true;
  } else if (strcmp(key, "port") == 0) {
    int port = atoi(val);
    if (port <= 0 || port > 65535) { strcpy(reply, "Err - puerto invalido"); return true; }
    _p.port = (uint16_t)port;
    reconnect = true;
  } else if (strcmp(key, "user") == 0) {
    if (!setStr(_p.user, sizeof(_p.user), val, "user", reply)) return true;
    reconnect = true;
  } else if (strcmp(key, "pass") == 0) {
    if (!setStr(_p.pass, sizeof(_p.pass), val, "pass", reply)) return true;
    reconnect = true;
  } else if (strcmp(key, "iata") == 0) {
    if (!setStr(_p.iata, sizeof(_p.iata), val, "iata", reply)) return true;
  } else if (strcmp(key, "prefix") == 0) {
    if (!setStr(_p.prefix, sizeof(_p.prefix), val, "prefix", reply)) return true;
    needs_reboot = true;
  } else if (strcmp(key, "channels") == 0) {
    if (!*val) { strcpy(reply, "Err - uso: set meshchan.channels Public,bots"); return true; }
    if (!setStr(_p.channels, sizeof(_p.channels), val, "channels", reply)) return true;
    needs_reboot = true;
  } else if (strcmp(key, "rate") == 0) {
    unsigned per_min = 0, burst = 0, min_int = 0;
    if (sscanf(val, "%u %u %u", &per_min, &burst, &min_int) != 3 || per_min == 0 || burst == 0 ||
        per_min > 600 || burst > 60 || min_int > 600) {
      strcpy(reply, "Err - uso: set meshchan.rate <por_min> <rafaga> <intervalo_s>");
      return true;
    }
    _p.rate_per_min = per_min; _p.rate_burst = burst; _p.rate_min_interval_s = min_int;
    applyRates();
  } else if (strcmp(key, "maxlen") == 0) {
    int ml = atoi(val);
    if (ml < 20 || ml > 178) { strcpy(reply, "Err - maxlen entre 20 y 178"); return true; }
    _p.max_text = (uint16_t)ml;
  } else {
    snprintf(reply, 160, "Err - campo desconocido: %s", key);
    return true;
  }

  if (!save()) { strcpy(reply, "Err - no se pudo guardar"); return true; }
  if (needs_reboot) { strcpy(reply, "OK - guardado, haz reboot para aplicarlo"); return true; }
  if (reconnect && _started) restart();
  strcpy(reply, reconnect && _p.enabled ? "OK - aplicado, reconectando" : "OK");
  return true;
}

bool MeshchanBridge::cmdGet(uint32_t sender_timestamp, const char* cfg, char* reply) {
  bool serial = (sender_timestamp == 0);
  if (strcmp(cfg, "enabled") == 0) sprintf(reply, "> %s", _p.enabled ? "on" : "off");
  else if (strcmp(cfg, "host") == 0) sprintf(reply, "> %s", _p.host);
  else if (strcmp(cfg, "port") == 0) sprintf(reply, "> %u", (unsigned)_p.port);
  else if (strcmp(cfg, "user") == 0) sprintf(reply, "> %s", _p.user);
  else if (strcmp(cfg, "pass") == 0) {
    // Solo por USB; por RF se ve si está puesta, nunca el valor.
    if (!_p.pass[0]) strcpy(reply, "> (sin definir)");
    else if (serial) sprintf(reply, "> %s", _p.pass);
    else strcpy(reply, "> ******** (solo por USB)");
  }
  else if (strcmp(cfg, "iata") == 0) sprintf(reply, "> %s", _p.iata);
  else if (strcmp(cfg, "prefix") == 0) sprintf(reply, "> %s", _p.prefix);
  else if (strcmp(cfg, "channels") == 0) sprintf(reply, "> %s", _p.channels);
  else if (strcmp(cfg, "rate") == 0)
    sprintf(reply, "> %u/min rafaga %u intervalo %us", (unsigned)_p.rate_per_min,
            (unsigned)_p.rate_burst, (unsigned)_p.rate_min_interval_s);
  else if (strcmp(cfg, "maxlen") == 0) sprintf(reply, "> %u", (unsigned)_p.max_text);
  else if (strcmp(cfg, "status") == 0) formatStatus(reply);
  else if (strcmp(cfg, "stats") == 0)
    snprintf(reply, 160, "> rf pub %lu dup %lu | hub rx %lu iny %lu eco %lu dup %lu tasa %lu malos %lu | fallos tx %lu pub %lu cola %lu",
             (unsigned long)_n_rf_pub, (unsigned long)_n_rf_dup, (unsigned long)_n_hub_rx,
             (unsigned long)_n_hub_inj, (unsigned long)_n_hub_eco, (unsigned long)_n_hub_dup,
             (unsigned long)_n_hub_rate, (unsigned long)_n_hub_bad, (unsigned long)_n_tx_fail,
             (unsigned long)_n_pub_fail, (unsigned long)(s_drop_full + s_drop_oversize));
  else snprintf(reply, 160, "Err - campo desconocido: %s", cfg);
  return true;
}

void MeshchanBridge::formatStatus(char* reply) {
  const char* estado;
  if (!_p.enabled) estado = "apagado";
  else if (!hasCredentials()) estado = "faltan credenciales";
  else if (s_reserved_tls == 0) estado = "pendiente de reboot";
  else if (!WiFi.isConnected()) estado = "sin WiFi";
  else if (_connected) estado = "conectado";
  else estado = "conectando";
  snprintf(reply, 160, "> meshchan %s | %s@%s:%u | %s | %s | iny %lu pub %lu",
           estado, _p.user[0] ? _p.user : "-", _p.host, (unsigned)_p.port,
           _p.iata[0] ? _p.iata : "-", _p.channels,
           (unsigned long)_n_hub_inj, (unsigned long)_n_rf_pub);
}

#endif  // WITH_MESHCHAN && ESP32
