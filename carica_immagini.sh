#!/usr/bin/env bash
# Carica sulla scheda il programma (src/main.cpp) e le foto della cartella immagini/.
#
# Metti in immagini/ le foto esportate dall'editor (001.jpg, 002.jpg, ...),
# modifica pure il testo in src/main.cpp, e lancia:  ./carica_immagini.sh
#
# Sulla scheda finiscono esattamente le foto presenti in immagini/:
# per toglierne una, cancellala da lì e rilancia lo script.
set -euo pipefail
cd "$(dirname "$0")"
VENV=~/.venvs/esp/bin

echo "== 1/3 Preparo le foto"
"$VENV/python" tools/prepare_images.py

echo "== 2/3 Compilo e carico il programma"
"$VENV/pio" run -t upload

echo "== 3/3 Carico le foto"
"$VENV/pio" run -t uploadfs

echo "Fatto! La scheda si riavvia con programma e foto aggiornati."
