#pragma once
// MeshChile · puente meshchan dentro del firmware repetidor+observer.
//
// Puentea uno o más canales de grupo (Public y hashtags) entre la RF y el hub
// MQTT meshchan, con el mismo contrato que bridge-msc (ver MeshchanCore.h).
//
//   RF -> hub : Mesh::onRecvPacket descifra el GRP_TXT con los canales que este
//               módulo entrega en searchChannelsByHash(); onGroupData() lo
//               publica (dedup por id + id del bucket anterior).
//   hub -> RF : el cliente MQTT (tarea de esp-mqtt) encola el payload; loop()
//               (tarea del loop, la única que toca la malla) lo clasifica,
//               deduplica, limita y lo transmite como
//               "<nombre_nodo>: [<isla>] <nick>: <texto>".
//
// Configuración por CLI (USB o admin remoto por RF), en un archivo propio
// (/meshchan) para no tocar el formato de prefs del fork. Viene APAGADO; se
// enciende con `set meshchan.enabled on` una vez puestas las credenciales.
// Los secretos se pueden escribir por RF pero solo se leen por USB.

#if defined(WITH_MESHCHAN) && defined(ESP32)

#include <FS.h>
#include <Mesh.h>

#include "MeshchanCore.h"

class PsychicMqttClient;

struct MeshchanPrefs {
  uint32_t magic;
  uint16_t version;
  uint8_t enabled;
  uint8_t _pad;
  char host[64];
  uint16_t port;
  char user[33];
  char pass[65];
  char iata[8];
  char prefix[32];         // topic = <prefix>/<canal>
  char channels[96];       // "Public,bots,emergencias"
  uint16_t rate_per_min;
  uint16_t rate_burst;
  uint16_t rate_min_interval_s;
  uint16_t max_text;
};

// Lo que el módulo necesita del repetidor (lo implementa MyMesh).
class MeshchanHost {
 public:
  virtual ~MeshchanHost() {}
  virtual const char* meshchanNodeName() = 0;
  // Flood con el alcance de región y el path.hash.mode del repetidor.
  virtual void meshchanFlood(mesh::Packet* pkt) = 0;
  virtual void meshchanReboot() = 0;
};

class MeshchanBridge {
 public:
  static const int MAX_CHANNELS = 4;
  static const int DEDUP_SLOTS = 256;

  MeshchanBridge();

  void begin(fs::FS* fs, mesh::Mesh* mesh, MeshchanHost* host, const uint8_t* self_pub_key);
  void loop();

  // Ganchos de la malla (los llama MyMesh).
  int searchChannelsByHash(const uint8_t* hash, mesh::GroupChannel dest[], int max_matches);
  // true si el canal es uno de los puenteados (y lo procesó).
  bool onGroupData(mesh::Packet* pkt, uint8_t type, const mesh::GroupChannel& channel,
                   uint8_t* data, size_t len);

  // CLI: true si el comando era de meshchan (y dejó la respuesta en `reply`).
  bool handleCommand(uint32_t sender_timestamp, const char* command, char* reply);

  // Conexiones TLS que el puente le quita al observer mientras está encendido.
  // MQTTBridge::getMaxActiveSlots() la descuenta.
  static int reservedTlsSlots();

 private:
  struct Channel {
    char name[24];
    mesh::GroupChannel gc;
    meshchan::RateLimiter limiter;
  };

  // estado
  fs::FS* _fs;
  mesh::Mesh* _mesh;
  MeshchanHost* _host;
  char _pubkey_hex[65];
  char _client_id[32];
  MeshchanPrefs _p;
  Channel _ch[MAX_CHANNELS];
  int _n_ch;
  meshchan::Dedup<DEDUP_SLOTS> _dedup;
  PsychicMqttClient* _mqtt;
  bool _started;            // connect() ya se llamó para la config actual
  bool _subscribed_topics;  // onTopic() registrado
  volatile bool _connected;
  uint8_t _tx_fail_streak;

  // contadores para `get meshchan.status`
  uint32_t _n_rf_pub, _n_rf_dup, _n_hub_rx, _n_hub_inj, _n_hub_eco, _n_hub_dup,
      _n_hub_rate, _n_hub_bad, _n_drop_queue, _n_tx_fail, _n_pub_fail;

  // configuración
  void defaults();
  bool load();
  bool save();
  void applyChannels();
  void applyRates();
  bool hasCredentials() const;
  void restart();
  void stop();
  void ensureStarted();

  // flujo
  void publishFromRf(const Channel& ch, const char* raw);
  void drainInbound();
  void injectToRf(const meshchan::ChanMessage& m);

  // CLI
  bool cmdSet(uint32_t sender_timestamp, const char* cfg, char* reply);
  bool cmdGet(uint32_t sender_timestamp, const char* cfg, char* reply);
  void formatStatus(char* reply);
};

#endif  // WITH_MESHCHAN && ESP32
