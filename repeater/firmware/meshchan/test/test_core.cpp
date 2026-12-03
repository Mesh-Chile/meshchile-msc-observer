// Prueba del núcleo meshchan en el PC (sin radio ni broker).
//
// 1) Conformidad: compara contra test/vectores.json, generado por la
//    implementación de referencia (bridge-msc: `cargo run --example vectores`).
// 2) Unidades propias del firmware: dedup en anillo, rate limit, JSON, topic.
//
// Correr con ./test/run.sh

#include "../src/MeshchanCore.h"

#include <ArduinoJson.h>

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string.h>

using namespace meshchan;

static int fallas = 0, pruebas = 0;

#define CHECK(cond, ...)                                     \
  do {                                                       \
    pruebas++;                                               \
    if (!(cond)) {                                           \
      fallas++;                                              \
      std::cerr << "FALLA " << __LINE__ << ": " << #cond;    \
      std::cerr << " | " << __VA_ARGS__ << "\n";             \
    }                                                        \
  } while (0)

static std::string str(JsonVariantConst v) { return v.isNull() ? std::string() : std::string(v.as<const char*>()); }

static void conformidad(const char* path) {
  std::ifstream f(path);
  if (!f) { std::cerr << "no puedo abrir " << path << "\n"; fallas++; return; }
  std::stringstream ss; ss << f.rdbuf();
  std::string json = ss.str();
  JsonDocument doc;
  DeserializationError e = deserializeJson(doc, json);
  if (e) { std::cerr << "vectores ilegibles: " << e.c_str() << "\n"; fallas++; return; }

  CHECK(doc["protocol_version"].as<int>() == PROTOCOL_VERSION, "version");
  CHECK(doc["id_bucket_secs"].as<uint32_t>() == ID_BUCKET_SECS, "bucket");
  CHECK(doc["firmware_max_text_len"].as<size_t>() == FIRMWARE_MAX_TEXT_LEN, "max text");

  for (JsonObjectConst v : doc["message_id"].as<JsonArrayConst>()) {
    std::string c = str(v["channel"]), s = str(v["sender_id"]), t = str(v["text"]);
    uint64_t ts = v["ts"].as<uint64_t>();
    char id[17], prev[17];
    messageId(c.c_str(), s.c_str(), t.c_str(), ts, id);
    messageIdPrevio(c.c_str(), s.c_str(), t.c_str(), ts, prev);
    CHECK(str(v["id"]) == id, "id de [" << c << "|" << s << "|" << t << "|" << ts << "] = " << id << " esperado " << str(v["id"]));
    CHECK(str(v["id_previo"]) == prev, "id_previo " << prev << " esperado " << str(v["id_previo"]));
  }

  for (JsonObjectConst v : doc["split_sender"].as<JsonArrayConst>()) {
    std::string raw = str(v["raw"]);
    SplitResult r = splitSender(raw.c_str());
    bool esperaNick = !v["nick"].isNull();
    CHECK(r.has_nick == esperaNick, "nick? en [" << raw << "]");
    if (esperaNick && r.has_nick) {
      CHECK(std::string(r.nick, r.nick_len) == str(v["nick"]), "nick de [" << raw << "] = [" << std::string(r.nick, r.nick_len) << "]");
    }
    CHECK(std::string(r.text) == str(v["text"]), "texto de [" << raw << "] = [" << r.text << "] esperado [" << str(v["text"]) << "]");
  }

  for (JsonObjectConst v : doc["truncate_bytes"].as<JsonArrayConst>()) {
    std::string s = str(v["s"]);
    size_t max = v["max"].as<size_t>();
    char out[64];
    truncateCopy(s.c_str(), max, out, sizeof(out));
    CHECK(std::string(out) == str(v["out"]), "truncate [" << s << "," << max << "] = [" << out << "]");
  }

  for (JsonObjectConst v : doc["format_injection"].as<JsonArrayConst>()) {
    char out[1024];
    formatInjection(str(v["island"]).c_str(), str(v["sender"]).c_str(), str(v["sender_id"]).c_str(),
                    str(v["text"]).c_str(), v["max"].as<size_t>(), out, sizeof(out));
    CHECK(std::string(out) == str(v["out"]), "inyeccion = [" << out << "] esperado [" << str(v["out"]) << "]");
  }

  for (JsonObjectConst v : doc["presupuesto_texto"].as<JsonArrayConst>()) {
    size_t got = textBudget(v["configured"].as<size_t>(), str(v["node_name"]).c_str());
    CHECK(got == v["out"].as<size_t>(), "presupuesto " << got << " esperado " << v["out"].as<size_t>());
  }
}

static void unidades() {
  // --- SHA1 contra vectores FIPS 180 conocidos
  {
    const char* casos[][2] = {
      {"", "da39a3ee5e6b4b0d3255bfef95601890afd80709"},
      {"abc", "a9993e364706816aba3e25717850c26c9cd0d89d"},
      {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", "84983e441c3bd26ebaae4aa1f95129e5e54670f1"},
    };
    for (auto& c : casos) {
      Sha1 s; s.init(); s.update(c[0], strlen(c[0]));
      uint8_t d[20]; s.final(d);
      char hex[41];
      for (int i = 0; i < 20; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
      CHECK(std::string(hex) == c[1], "sha1(" << c[0] << ") = " << hex);
    }
    // un millón de 'a', en trozos que cruzan los bloques de 64
    Sha1 s; s.init();
    std::string chunk(1000, 'a');
    for (int i = 0; i < 1000; i++) s.update(chunk.data(), chunk.size());
    uint8_t d[20]; s.final(d);
    char hex[41];
    for (int i = 0; i < 20; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
    CHECK(std::string(hex) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f", "sha1 millon de a = " << hex);
  }

  // --- dedup
  {
    Dedup<4> d(1000);
    CHECK(d.insertIfAbsent("0123456789abcdef", 0), "primera vez entra");
    CHECK(!d.insertIfAbsent("0123456789abcdef", 500), "repetido dentro del TTL");
    CHECK(!d.insertIfAbsent("0123456789ABCDEF", 500), "el hex no distingue mayusculas");
    CHECK(d.contains("0123456789abcdef", 999), "vigente");
    CHECK(!d.contains("0123456789abcdef", 1000), "vencido al cumplir el TTL");
    CHECK(d.insertIfAbsent("0123456789abcdef", 1000), "vencido se vuelve a aceptar");
    // anillo: al llenarse pisa el más viejo
    Dedup<2> r(100000);
    r.insertIfAbsent("aaaaaaaaaaaaaaaa", 0);
    r.insertIfAbsent("bbbbbbbbbbbbbbbb", 1);
    r.insertIfAbsent("cccccccccccccccc", 2);
    CHECK(!r.contains("aaaaaaaaaaaaaaaa", 3), "el mas viejo salio del anillo");
    CHECK(r.contains("cccccccccccccccc", 3), "el nuevo esta");
    CHECK(r.size(3) == 2, "tamano acotado");
    // ids ajenos (no 16 hex) igual se deduplican
    Dedup<4> x(1000);
    CHECK(x.insertIfAbsent("id-raro", 0), "id raro entra");
    CHECK(!x.insertIfAbsent("id-raro", 1), "id raro repetido");
    CHECK(x.insertIfAbsent("", 0) && x.insertIfAbsent("", 0), "id vacio no bloquea");
    // wrap de millis()
    Dedup<4> w(1000);
    w.insertIfAbsent("dddddddddddddddd", 0xFFFFFF00u);
    CHECK(w.contains("dddddddddddddddd", 0x00000010u), "aguanta el wrap de millis");
  }

  // --- rate limit (mismos casos que ratelimit.rs)
  {
    RateLimiter rl; rl.configure(10, 3, 0, 0);
    CHECK(rl.tryAcquire(0) == Denial::None, "rafaga 1");
    CHECK(rl.tryAcquire(0) == Denial::None, "rafaga 2");
    CHECK(rl.tryAcquire(0) == Denial::None, "rafaga 3");
    CHECK(rl.tryAcquire(0) == Denial::SinTokens, "corta tras la rafaga");

    RateLimiter r2; r2.configure(60, 1, 0, 0);   // 1 token/s
    CHECK(r2.tryAcquire(0) == Denial::None, "1/s primero");
    CHECK(r2.tryAcquire(0) == Denial::SinTokens, "1/s sin tokens");
    CHECK(r2.tryAcquire(2000) == Denial::None, "recarga con el tiempo");

    RateLimiter r3; r3.configure(600, 10, 3000, 0);
    CHECK(r3.tryAcquire(0) == Denial::None, "intervalo primero");
    CHECK(r3.tryAcquire(1000) == Denial::MuySeguido, "muy seguido");
    CHECK(r3.tryAcquire(3000) == Denial::None, "pasado el intervalo");

    RateLimiter r4; r4.configure(600, 2, 0, 0);
    r4.tryAcquire(3600000);
    CHECK(r4.tokens() <= 2.0f, "no acumula sobre la capacidad");
  }

  // --- JSON
  {
    ChanMessage m = {};
    m.v = 1;
    strcpy(m.id, "9f2a7c1b4e6d8a03"); strcpy(m.channel, "Public");
    strcpy(m.text, "comillas \" barra \\ y ñ 🌋"); strcpy(m.sender, "juan");
    strcpy(m.sender_id, "juan"); strcpy(m.origin_bridge, "a1b2c3");
    strcpy(m.origin_island, "CJC"); m.ts = 1800000000ull;
    char buf[512];
    size_t n = encodeMessage(m, buf, sizeof(buf));
    CHECK(n > 0, "serializa");
    ChanMessage back = {};
    CHECK(decodeMessage(buf, n, back), "ida y vuelta: " << buf);
    CHECK(strcmp(back.text, m.text) == 0, "texto intacto");
    CHECK(back.ts == m.ts && back.v == 1, "ts y v");
    JsonDocument d; deserializeJson(d, buf, n);
    CHECK(d.as<JsonObjectConst>().size() == 9, "exactamente 9 campos");
    char chico[20];
    CHECK(encodeMessage(m, chico, sizeof(chico)) == 0, "no cabe -> 0");

    const char* sinV = R"({"id":"a","channel":"c","text":"t","sender_id":"s","origin_bridge":"b","origin_island":"i","ts":1})";
    ChanMessage x = {};
    CHECK(decodeMessage(sinV, strlen(sinV), x) && x.v == 1 && x.sender[0] == 0, "sin v ni sender");
    const char* futuro = R"({"v":1,"id":"a","channel":"c","text":"t","sender":"j","sender_id":"s","origin_bridge":"b","origin_island":"i","ts":1,"nuevo":42})";
    CHECK(decodeMessage(futuro, strlen(futuro), x), "campos desconocidos se ignoran");
    const char* faltaTs = R"({"id":"a","channel":"c","text":"t","sender_id":"s","origin_bridge":"b","origin_island":"i"})";
    CHECK(!decodeMessage(faltaTs, strlen(faltaTs), x), "falta ts -> ilegible");
    const char* vMala = R"({"v":300,"id":"a","channel":"c","text":"t","sender_id":"s","origin_bridge":"b","origin_island":"i","ts":1})";
    CHECK(!decodeMessage(vMala, strlen(vMala), x), "v fuera de u8 -> ilegible");
    CHECK(!decodeMessage("[1,2]", 5, x), "no es objeto");
    CHECK(!decodeMessage("{roto", 5, x), "json roto");
    const char* esc = R"({"id":"a","channel":"c","text":"ñ 🌋","sender_id":"s","origin_bridge":"b","origin_island":"i","ts":1})";
    CHECK(decodeMessage(esc, strlen(esc), x) && std::string(x.text) == "ñ 🌋", "escapes unicode -> UTF-8: " << x.text);
  }

  // --- clasificación
  {
    const char* mios[] = {"Public", "bots"};
    ChanMessage m = {};
    m.v = 1; strcpy(m.channel, "Public"); strcpy(m.origin_bridge, "AABB");
    CHECK(classifyInbound(m, "aabb", mios, 2) == Inbound::EcoPropio, "eco propio sin distinguir mayusculas");
    strcpy(m.origin_bridge, "CCDD");
    CHECK(classifyInbound(m, "aabb", mios, 2) == Inbound::Inyectar, "remoto se inyecta");
    strcpy(m.channel, "bots");
    CHECK(classifyInbound(m, "aabb", mios, 2) == Inbound::Inyectar, "segundo canal");
    strcpy(m.channel, "otro");
    CHECK(classifyInbound(m, "aabb", mios, 2) == Inbound::OtroCanal, "otro canal");
    strcpy(m.channel, "Public"); m.v = 2;
    CHECK(classifyInbound(m, "aabb", mios, 2) == Inbound::VersionIncompatible, "version mayor");
  }

  // --- topic
  {
    char t[64];
    buildTopic("meshchan/CL", "Public", t, sizeof(t));
    CHECK(std::string(t) == "meshchan/CL/Public", t);
    buildTopic("meshchan/CL/", "bots", t, sizeof(t));
    CHECK(std::string(t) == "meshchan/CL/bots", t);
    CHECK(buildTopic("meshchan/CL", "Public", t, 8) == 0, "no cabe");
  }

  // --- lo que sale al aire cabe en el firmware
  {
    const char* nodo = "cl-rpt-cerro";
    size_t max = textBudget(178, nodo);
    char out[256];
    std::string largo(500, 'x');
    size_t n = formatInjection("CJC", "juan", "juan", largo.c_str(), max, out, sizeof(out));
    CHECK(strlen(nodo) + 2 + n <= FIRMWARE_MAX_TEXT_LEN, "cabe en el aire: " << strlen(nodo) + 2 + n);
    // buffer de salida mas chico que max: igual corta en limite UTF-8
    char chico[8];
    formatInjection("CJC", "ñ", "", "ññññ", 178, chico, sizeof(chico));
    CHECK(std::string(chico) == "[CJC] ", "corte por capacidad sin partir UTF-8: [" << chico << "]");
  }
}

int main(int argc, char** argv) {
  const char* vec = argc > 1 ? argv[1] : "test/vectores.json";
  conformidad(vec);
  unidades();
  std::cout << (pruebas - fallas) << "/" << pruebas << " ok\n";
  return fallas == 0 ? 0 : 1;
}
