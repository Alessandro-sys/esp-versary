#!/usr/bin/env bash
# Prepara le foto in immagini/ e le carica sulla scheda.
set -euo pipefail
cd "$(dirname "$0")"
VENV=~/.venvs/esp/bin
"$VENV/python" tools/prepare_images.py
"$VENV/pio" run -t uploadfs
