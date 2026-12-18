#!/bin/bash
# Fase 1: arma a mano un .nds de prueba con el juego dentro (NitroFS).
# Uso: ./armar-prueba.sh CARPETA_DEL_JUEGO [salida.nds]
# CARPETA_DEL_JUEGO tiene data.win y los packs que genera `regml pack-dsi`:
# regml-dsi.texpack, regml-dsi.fontpack y (opcional) regml-dsi.sndpack.
# El .nds resultante lleva tu copia del juego: es solo para tu uso, no lo compartas.
set -euo pipefail
aqui=$(cd "$(dirname "$0")" && pwd)
juego=$(cd "${1:?Uso: $0 CARPETA_DEL_JUEGO [salida.nds]}" && pwd)
salida=${2:-undertale-dsi.nds}
for f in data.win regml-dsi.texpack regml-dsi.fontpack; do
    [ -f "$juego/$f" ] || { echo "Falta $juego/$f (genera los packs con: regml pack-dsi data.win)" >&2; exit 1; }
done
[ -f "$juego/regml-dsi.sndpack" ] || echo "Aviso: no hay regml-dsi.sndpack, el juego ira sin sonido" >&2
for f in ndstool rolly-dsi.elf arm7.elf icono.gif; do
    [ -f "$aqui/$f" ] || { echo "Falta $aqui/$f (viene en el kit de la version)" >&2; exit 1; }
done
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir "$tmp/reGML"
for f in data.win regml-dsi.texpack regml-dsi.fontpack regml-dsi.sndpack; do
    [ -f "$juego/$f" ] && ln -s "$juego/$f" "$tmp/reGML/$f"
done
"$aqui/ndstool" -c "$salida" -7 "$aqui/arm7.elf" -9 "$aqui/rolly-dsi.elf" -d "$tmp" \
    -b "$aqui/icono.gif" "Undertale;Rolly DS;TimGoTheCreator / Rolly DS" > /dev/null
echo "Listo: $salida ($(du -h "$salida" | cut -f1))"
