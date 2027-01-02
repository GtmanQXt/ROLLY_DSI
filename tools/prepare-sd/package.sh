#!/bin/bash
# package.sh VERSION NDS REGML_LINUX REGML_WINDOWS REGML_MAC_ARM64 REGML_MAC_X86_64 PREPARAR_EXE OUT_DIR
# Builds RollyDS-vVERSION.zip. The binaries are built beforehand (see README, "Release package").
set -e
H="$(cd "$(dirname "$0")" && pwd)"; V=$1; OUT="$(mkdir -p "$8" && cd "$8" && pwd)"; N=RollyDS-v$V
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT; P="$T/$N"; A="$P/Preparar SD (Mac).app/Contents"
mkdir -p "$A/MacOS" "$A/Resources"
cp "$2" "$P/rolly-dsi.nds"; cp "$3" "$P/regml-linux"; cp "$4" "$P/regml-windows.exe"; cp "$7" "$P/Preparar-SD.exe"
cp "$5" "$A/Resources/regml-arm64"; cp "$6" "$A/Resources/regml-x86_64"; cp "$2" "$A/Resources/rolly-dsi.nds"
cp "$H/mac.sh" "$A/MacOS/preparar"; sed "s/VERSION/$V/" "$H/Info.plist" > "$A/Info.plist"
cp "$H/linux.sh" "$P/preparar.sh"; cp "$H/linux.desktop" "$P/Preparar SD.desktop"
sed "s/VERSION/$V/" "$H/LEEME.txt" > "$P/LEEME.txt"; cp "$H/../../LICENSE" "$P/LICENSE"
cp -r "$H/licenses" "$P/licencias"
chmod +x "$A/MacOS/preparar" "$A/Resources/regml-"* "$P/regml-linux" "$P/preparar.sh" "$P/Preparar SD.desktop"
rm -f "$OUT/$N.zip"; (cd "$T" && zip -q -r -9 "$OUT/$N.zip" "$N"); echo "$OUT/$N.zip"
