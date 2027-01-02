#!/bin/bash
# Ventanas (KDE o GNOME) para preparar la SD de ROLLY DSi.
R="$(cd "$(dirname "$0")" && pwd)"
if command -v kdialog >/dev/null && { [[ "$XDG_CURRENT_DESKTOP" == *KDE* ]] || ! command -v zenity >/dev/null; }; then UI=k
elif command -v zenity >/dev/null; then UI=z
else msg="Falta kdialog o zenity. Instala uno desde la tienda de programas."; notify-send "ROLLY DSi" "$msg" 2>/dev/null; echo "$msg"; exit 1; fi
aviso() { if [ $UI = k ]; then kdialog --title "ROLLY DSi" --msgbox "$1"; else zenity --title="ROLLY DSi" --info --no-markup --width=420 --text="$1"; fi; }
falla() { aviso "$1"; exit 1; }
if [ $UI = k ]; then
  GAME="$(kdialog --title "1. Elige el data.win del juego" --getopenfilename "$HOME" "data.win *.win|data.win")" || exit 0
  SD="$(kdialog --title "2. Elige la tarjeta SD" --getexistingdirectory "/run/media/$USER")" || exit 0
else
  GAME="$(zenity --title="1. Elige el data.win del juego" --file-selection)" || exit 0
  SD="$(zenity --title="2. Elige la tarjeta SD" --file-selection --directory --filename="/run/media/$USER/")" || exit 0
fi
SD="${SD%/}"; DIR="$SD/ROLLY"
mkdir -p "$DIR" || falla "No se puede escribir en la SD."
ls "$(dirname "$GAME")"/*.ogg >/dev/null 2>&1 || aviso "Aviso: no hay archivos .ogg junto al data.win. El juego no tendra musica."
T="$(mktemp -d)" || falla "No se pudo crear una carpeta temporal."
trap 'rm -rf "$T"' EXIT
cp "$R/regml-linux" "$T/regml" && chmod +x "$T/regml" || falla "No se pudo preparar la herramienta."
if [ $UI = k ]; then kdialog --title "ROLLY DSi" --passivepopup "Creando los packs, puede tardar varios minutos..." 20 >/dev/null 2>&1 &
else zenity --title="ROLLY DSi" --info --timeout=20 --text="Creando los packs. Puede tardar varios minutos; te avisare al terminar." >/dev/null 2>&1 & fi
"$T/regml" pack-dsi "$GAME" "$DIR" > "$T/log.txt" 2>&1 || falla "No se pudieron crear los packs:
$(tail -n 5 "$T/log.txt")"
if [ ! "$GAME" -ef "$DIR/data.win" ]; then cp -f "$GAME" "$DIR/data.win" || falla "No se pudo copiar data.win. Queda espacio en la SD?"; fi
cp -f "$R/rolly-dsi.nds" "$SD/rolly-dsi.nds" || falla "No se pudo copiar rolly-dsi.nds."
sync
aviso "La SD esta lista. Expulsala, ponla en la DSi y abre rolly-dsi.nds."
