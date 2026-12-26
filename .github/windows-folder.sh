#!/bin/bash
# SPDX-License-Identifier: EUPL-1.2
# windows-folder.sh PROGRAMS FOLDER
# Puts both programs into a folder with the libraries and Qt plugins they need, so that they start
# on a Windows without Qt. For the UCRT64 shell of MSYS2.
set -euo pipefail
programs=$1
folder=$2
plugins=$MINGW_PREFIX/share/qt6/plugins

mkdir -p "$folder"
cp "$programs"/hobel.exe "$programs"/hobelcam.exe "$folder"
# hobel draws pictures without a screen, for which it needs offscreen.
for plugin in platforms/qwindows platforms/qoffscreen styles/qmodernwindowsstyle; do
  mkdir -p "$folder/${plugin%/*}"
  cp "$plugins/$plugin.dll" "$folder/${plugin%/*}"
done
find "$folder" -name '*.exe' -o -name '*.dll' | while read -r file; do ldd "$file"; done |
  awk -v from="$MINGW_PREFIX/" 'index($3, from) == 1 { print $3 }' | sort -u |
  xargs -r cp -t "$folder"
