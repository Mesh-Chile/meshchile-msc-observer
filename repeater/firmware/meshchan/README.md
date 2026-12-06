# meshchan · repetidor + observer + bridge en un solo equipo

Módulo que agrega el **puente meshchan** (canal público y hashtags ↔ hub MQTT)
al firmware observer modelo B (fork `agessaman/MeshCore`, rama
`observer-firmware`). Un solo equipo **repite**, **observa** (paquetes al
analizador y al mapa) y **puentea** su isla con las demás, sin Raspberry Pi
ni PC.

Es la implementación en C++ del protocolo meshchan v0.1. La de referencia es
[`bridge-msc`](https://github.com/Mesh-Chile/bridge-msc) (Rust), y las dos
**calculan exactamente lo mismo**: ver *Conformidad*.

## Compilar

```bash
cd repeater/firmware
./build-chile-firmware.sh --meshchan          # Heltec v4, Heltec v3, Xiao S3
./build-chile-firmware.sh --meshchan heltec_v4_repeater_observer_meshchan
```

Sale en `prebuilt-meshchan/`. Usa el fork **fijado a un commit**
(`REF`, hoy `860011d2`), no la rama móvil, y le aplica `apply.sh`:

1. copia `src/` a `src/helpers/meshchan/` del fork;
2. aplica `patches/0001-meshchan-hooks.patch` (≈45 líneas en 3 archivos);
3. deja `platformio-meshchan.ini` como `platformio.local.ini`, que el fork
   ya incluye vía `extra_configs`. Así no se toca ningún `.ini` del fork.

**Actualizar el fork:** cambiar `REF` en `build-chile-firmware.sh` y
`FORK_SHA` en `apply.sh`. Si el parche no entra, `apply.sh` falla con un
mensaje claro: hay que rehacerlo, son pocas líneas.

## Configurar (por USB o por RF)

Viene **apagado**. Primero el observer normal (`set wifi.ssid`, `set wifi.pwd`,
slots `mqttN.*`). Después:

```
set meshchan.user cjc
set meshchan.pass <clave que entrega @n3v1l>
set meshchan.iata CJC
set meshchan.channels Public,bots,emergencias
set meshchan.enabled on
reboot
```

| Comando | Qué hace |
|---|---|
| `get meshchan` | estado de una línea (conectado, isla, canales, contadores) |
| `get meshchan.stats` | contadores detallados (publicados, inyectados, descartados…) |
| `set meshchan.enabled on\|off` | encender/apagar. Encender exige user, pass e iata |
| `set meshchan.host` / `.port` | hub (por defecto `bridge-msc.meshchile.cl:8884`) |
| `set meshchan.user` / `.pass` | credenciales del hub. Se aplican en caliente |
| `set meshchan.iata` | etiqueta de la isla, va en `[IATA]` al inyectar |
| `set meshchan.channels` | hasta 4, separados por coma. `Public` o nombre de hashtag (con o sin `#`) |
| `set meshchan.prefix` | prefijo de topic (por defecto `meshchan/CL`) |
| `set meshchan.rate <por_min> <ráfaga> <intervalo_s>` | límite hub→RF por canal (por defecto `10 5 3`) |
| `set meshchan.maxlen` | techo de texto configurado (por defecto 178; el firmware igual recorta a 160 con el nombre) |
| `meshchan reconnect` | reconecta al hub |

**Qué se aplica cuándo:** host, puerto, usuario y clave se aplican al tiro.
Canales y prefijo, con `reboot` (las suscripciones no se pueden deshacer en
caliente). Encender, con `reboot` la primera vez, porque ahí se reserva la
conexión TLS del observer.

**Por RF:** cualquier admin del repetidor (app MeshCore → Administrar → línea
de comandos) puede usar todos los comandos. Los secretos se pueden **escribir**
por RF pero **solo se leen por USB**: `get meshchan.pass` por RF responde
`******** (solo por USB)`. Es la misma política que usa el fork con
`wifi.pwd`. La llave de todo pasa a ser la **clave de admin**: el alta tiene
que cambiar la que viene por defecto.

## Conexiones TLS (Heltec v3)

Sin PSRAM el observer mantiene 2 conexiones TLS. El puente usa una, así que
con meshchan encendido el observer conecta **solo su primer slot habilitado**.
El usuario elige cuál con los `mqttN.preset`, y el CLI del fork avisa si un
slot queda fuera (`won't connect: 1-slot limit`). Con PSRAM (v4, Xiao S3) el
observer pasa de 5 a 4 conexiones.

## Cómo funciona

- **RF → hub:** el repetidor solo descifra los canales configurados
  (`searchChannelsByHash`). Del `GRP_TXT` separa `nick: texto` (solo el
  separador, byte a byte), calcula el id, descarta duplicados (también contra el
  bucket anterior) y publica con QoS 1.
- **hub → RF:** el cliente MQTT corre en la tarea de esp-mqtt y solo **encola**.
  El loop (la única tarea que toca la malla) descarta el eco propio, otros
  canales, versiones mayores y duplicados, aplica el límite de tasa y transmite
  `"<nombre_nodo>: [IATA] nick: texto"` con el alcance de región del
  repetidor. Es el mismo texto que pone `bridge-msc` en el aire.
- **Anti-loop:** lo que transmite el propio nodo queda marcado como visto en la
  tabla de la malla, así que su eco no se republica. Igual se compara el nick
  con el nombre del nodo, como `bridge-msc`.
- **Pool agotado:** con 5 envíos rechazados seguidos el nodo se reinicia. Es lo
  que pasó con el T-LoRa el 2026-11-14.
- **TLS:** se fijan ISRG Root X1/X2 (Let's Encrypt, hasta 2035) en vez de usar
  el bundle global del observer, que solo se puede cargar una vez sin riesgo.
- **Config** en `/meshchan`, un archivo propio, aparte de las prefs del fork.

## Conformidad

```bash
./test/run.sh       # 123 pruebas en el PC, con ASan/UBSan
```

`test/vectores.json` lo genera la implementación de referencia:

```bash
cd bridge-msc && cargo run -q --no-default-features --example vectores > vectores.json
```

Si un vector deja de coincidir se rompió la compatibilidad de cable: se arregla
el C++, nunca el JSON.

**Diferencia conocida:** al limpiar el nick para inyectar, Rust recorta espacios
Unicode y aquí solo ASCII. No afecta al id (que se calcula sin recortar), así
que no rompe la deduplicación entre bridges.

## Pendiente

- **Publicado como EXPERIMENTAL** en el flasher (modelo C, `?m=C`) y en el
  pre-release `firmware-v1.19.0-bridge-exp2` (sobre MeshCore v1.19.0, fork `896655d4`;
  el `firmware-v1.18.0-bridge-exp1` sigue publicado), para que lo prueben voluntarios.
- Probar en placa (no hay ninguna disponible al 2026-12-02): conexión al hub,
  las dos direcciones, heap libre con TLS en una Heltec v3 real.
- Room server: mismo módulo, otro ejemplo del fork.
- Ofrecer el módulo a agessaman como función genérica "puente canal ↔ MQTT".
