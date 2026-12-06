#!/usr/bin/env bash
# MeshChile · aplica el puente meshchan sobre un árbol del fork observer
# (agessaman/MeshCore, rama observer-firmware) ya clonado.
#
#   ./apply.sh <ruta/al/MeshCore>
#
# Idempotente: si los enganches ya están, no los vuelve a aplicar.
# Los parches están hechos contra FORK_SHA; con otro commit se intenta igual
# (git apply --3way) y, si no entra, falla con un mensaje claro.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
TREE="${1:?uso: apply.sh <ruta/al/MeshCore>}"
FORK_SHA=896655d4   # observer-firmware usado para v1.19.0-meshchile (modelo B)

[ -f "$TREE/examples/simple_repeater/MyMesh.cpp" ] || { echo "!! $TREE no parece un árbol de MeshCore"; exit 1; }

# 1) Módulo: archivos propios, en un directorio propio.
mkdir -p "$TREE/src/helpers/meshchan"
cp "$HERE"/src/*.h "$HERE"/src/*.cpp "$TREE/src/helpers/meshchan/"

# 2) Enganches mínimos en el repetidor y en MQTTBridge.
cd "$TREE"
if grep -q "WITH_MESHCHAN" examples/simple_repeater/MyMesh.cpp; then
  echo "==> enganches meshchan ya aplicados"
else
  head="$(git -c safe.directory='*' rev-parse --short=8 HEAD 2>/dev/null || echo '?')"
  [ "$head" = "$FORK_SHA" ] || echo "!! aviso: el árbol está en $head, los parches son contra $FORK_SHA"
  for p in "$HERE"/patches/*.patch; do
    echo "==> aplicando $(basename "$p")"
    git -c safe.directory='*' apply --3way "$p" || {
      echo "!! $(basename "$p") no entra en este commit del fork: hay que rehacer el parche"; exit 1; }
  done
fi

# 3) Entornos *_repeater_observer_meshchan (extra_configs del fork).
cp "$HERE/platformio-meshchan.ini" platformio.local.ini
echo "==> listo: entornos meshchan en platformio.local.ini"
