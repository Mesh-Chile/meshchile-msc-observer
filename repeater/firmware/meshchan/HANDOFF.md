# Handoff · firmware repetidor + observer + puente meshchan

Estado al **2026-12-02**. Detalle técnico y comandos en [`README.md`](README.md).

## Qué es

Un firmware que convierte un solo equipo en **repetidor + observer + puente** del canal
(Public, #bots, #emergencias) con el hub meshchan, por su propio WiFi y sin Raspberry
Pi. Surgió de la solicitud de "cocinar" un firmware que deje un nodo como puente, igual
que hacemos con el observer.

## Estado

| | |
|---|---|
| Código | `repeater/firmware/meshchan/` (commit `0aa2379`) |
| Flasher | modelo C **EXPERIMENTAL** en v1.19.0 y v1.18.0, `https://flasher-msc.meshchile.cl/?m=C` (commit `fb2ea98`) |
| Release | pre-release [`firmware-v1.19.0-bridge-exp2`](https://github.com/Mesh-Chile/meshchile-msc-observer/releases/tag/firmware-v1.19.0-bridge-exp2) (antes: [`firmware-v1.18.0-bridge-exp1`](https://github.com/Mesh-Chile/meshchile-msc-observer/releases/tag/firmware-v1.18.0-bridge-exp1)) |
| Equipos | Heltec V4, Heltec V3, Xiao S3 WIO; solo rol repeater |
| Base | fork `agessaman/MeshCore` (`observer-firmware`) fijado a `896655d4` (v1.19.0; exp1 usaba `860011d2`) |
| Pruebas | 123/123 en el PC (incluye conformidad con `bridge-msc`); compila en las 3 placas |
| **En placa** | **NO probado.** No había placas disponibles |

Lo están probando voluntarios. Reportan a @n3v1l por Telegram con la salida de
`get meshchan` y `get meshchan.stats`.

## Decisiones tomadas (no re-discutir sin motivo)

- **Base = fork de agessaman**, no upstream: el repetidor oficial no tiene WiFi ni MQTT
  y habría que reescribir el observer. Se fija a un commit por release; el módulo va en
  archivos propios con ~47 líneas de enganche. Idea pendiente: ofrecérselo a agessaman.
- **Rol repetidor**, no companion. Room server queda para después.
- **De fábrica, apagado.** Se enciende con `set meshchan.enabled on` una vez puestas
  user, pass e iata.
- **Credenciales por comandos CLI**, también por RF (admin). La clave del hub se
  **escribe** por RF pero **solo se lee por USB**.
- **Heltec V3:** el puente usa una de sus 2 conexiones TLS, así que el observer queda
  con 1 slot y **el usuario elige cuál** con los `mqttN.preset`.
- El texto al aire es idéntico al de `bridge-msc`: `"<nodo>: [IATA] nick: texto"`.

## Pendiente, en orden

1. **Atender a los testers.** Cada uno necesita usuario del hub:
   `sudo ~/meshchan-hub/nuevo-bridge.sh <usuario>` en nodo4 (ver `MESHCHAN-hub.md` del
   repo del backbone).
2. **Primera prueba en placa:** que conecte al hub, RF→hub y hub→RF (confirmado por
   **otro** nodo que lo oiga al aire), y heap libre con TLS en una Heltec V3 real.
3. Con eso, quitar el "EXPERIMENTAL" (o sacar `exp2` con arreglos).
4. Room server; ofrecer el módulo a agessaman.

## Cómo actualizar

```bash
cd repeater/firmware
./meshchan/test/run.sh                          # pruebas en el PC
./build-chile-firmware.sh --meshchan            # Docker; sale en prebuilt-meshchan/
```

Para otra versión del fork: cambiar `REF` en `build-chile-firmware.sh` y `FORK_SHA` en
`meshchan/apply.sh`; si el parche no entra, rehacer `patches/0001-meshchan-hooks.patch`.

Publicar: copiar los `-merged.bin` a `flasher/firmware/`, **agregar** sus líneas a
`SHA256SUMS.txt` (no regenerarlo entero: el orden cambia según el locale y ensucia el
diff), `./gen-firmwares-json.py`, nuevo pre-release, y `scp -P 61234` de los archivos
a `ubuntu@nodo4.a2d.cl:meshchile-flasher/site/` (nginx los sirve montados, sin reinicio).
Respaldar antes con `*.bak-<tag>`.

## Cómo retirarlo del flasher si algo sale mal

Borrar los 3 `*_observer_meshchan-*-merged.bin` de `flasher/firmware/` y de
`site/firmware/` en nodo4, y correr `./gen-firmwares-json.py`: el modelo C desaparece
solo (`hide_if_empty`). Copiar el `firmwares.json` nuevo al sitio. Los respaldos
`*.bak-exp1` en `site/` dejan el flasher exactamente como estaba antes.

## Trampas encontradas

- **PsychicMqttClient:** `disconnect()` y el destructor esperan en un bucle el evento
  de desconexión, y si no llega, el repetidor se cuelga. Se usa `forceStop()` y el
  cliente no se destruye nunca.
- **`onTopic()` no se puede deshacer**, así que cambiar canales o prefijo requiere `reboot`.
- **La reserva TLS se lee al arrancar** (`MQTTBridge::getMaxActiveSlots()` en el
  `begin()` del observer), así que encender el puente la primera vez requiere `reboot`.
- **CA:** se fijan ISRG Root X1/X2 en vez de usar el bundle global del observer, que solo
  se puede cargar una vez sin riesgo de use-after-free (lo documenta el fork). La cadena
  del hub valida con X1 sola; X1 vence en 2035.
- **Flasher:** los bloques de comandos se insertaban como HTML y `<TU-NODO>`
  desaparecía (también en el modelo B). Arreglado en `cli()` de `app.js`.
- **Archivos root:** `.build-meshchan/` y `prebuilt-meshchan/` los crea Docker como root.

## Relacionado

- [`bridge-msc`](https://github.com/Mesh-Chile/bridge-msc): implementación de
  referencia. `cargo run --example vectores` genera `test/vectores.json`. Ahí sigue
  **sin commit** el arreglo de reinicio automático en `src/main.rs` (incidente del
  2026-11-14 del T-LoRa `cl-bridge`), pendiente de autorización.
