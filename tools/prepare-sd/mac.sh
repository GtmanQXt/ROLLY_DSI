#!/bin/bash
# Ventanas de macOS para preparar la SD de ROLLY DSi. No hace falta Terminal.
R="$(cd "$(dirname "$0")/../Resources" && pwd)"
dialogo() { osascript -e 'on run a' -e 'display dialog (item 1 of a) with title "ROLLY DSi" buttons {"OK"} default button "OK"' -e 'end run' "$1" >/dev/null; }
falla() { dialogo "$1"; exit 1; }
GAME="$(osascript -e 'POSIX path of (choose file with prompt "1. Elige el archivo data.win del juego")')" || exit 0
SD="$(osascript -e 'POSIX path of (choose folder with prompt "2. Elige la tarjeta SD (en la barra de la izquierda)")')" || exit 0
SD="${SD%/}"; DIR="$SD/ROLLY"
mkdir -p "$DIR" || falla "No se puede escribir en la SD."
ls "$(dirname "$GAME")"/*.ogg >/dev/null 2>&1 || dialogo "Aviso: no hay archivos .ogg junto al data.win. El juego no tendra musica."
T="$(mktemp -d)" || falla "No se pudo crear una carpeta temporal."
trap 'rm -rf "$T"' EXIT
cp "$R/regml-$(uname -m)" "$T/regml" || falla "Esta Mac no es compatible."
chmod +x "$T/regml"; xattr -c "$T/regml" 2>/dev/null
osascript -e 'display dialog "Creando los packs. Puede tardar varios minutos; te avisare al terminar." with title "ROLLY DSi" buttons {"OK"} default button "OK" giving up after 20' >/dev/null 2>&1 &
"$T/regml" pack-dsi "$GAME" "$DIR" > "$T/log.txt" 2>&1 || falla "No se pudieron crear los packs:
$(tail -n 5 "$T/log.txt")"
if [ ! "$GAME" -ef "$DIR/data.win" ]; then cp -f "$GAME" "$DIR/data.win" || falla "No se pudo copiar data.win. Queda espacio en la SD?"; fi
cp -f "$R/rolly-dsi.nds" "$SD/rolly-dsi.nds" || falla "No se pudo copiar rolly-dsi.nds."
sync
dialogo "La SD esta lista. Expulsala, ponla en la DSi y abre rolly-dsi.nds."
