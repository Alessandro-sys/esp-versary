#!/usr/bin/env python3
"""Prepara le foto per il display rotondo 240x240.

Prende tutte le immagini nella cartella `immagini/`, le ritaglia al centro
in un quadrato, le ridimensiona a 240x240 e le salva come JPEG in `data/`
(001.jpg, 002.jpg, ...), nell'ordine alfabetico dei file originali.

Il display è rotondo: gli angoli dell'immagine non si vedono, quindi tieni
il soggetto al centro.
"""

import sys
from pathlib import Path

from PIL import Image, ImageOps

SIZE = 240
QUALITY = 85
EXTENSIONS = {".jpg", ".jpeg", ".png", ".bmp", ".gif", ".webp", ".tif", ".tiff"}

root = Path(__file__).resolve().parent.parent
src_dir = root / "immagini"
out_dir = root / "data"
src_dir.mkdir(exist_ok=True)

sources = sorted(
    p for p in src_dir.iterdir() if p.is_file() and p.suffix.lower() in EXTENSIONS
)
if not sources:
    sys.exit(f"Nessuna immagine trovata in {src_dir}")

out_dir.mkdir(exist_ok=True)
for old in out_dir.glob("*.jpg"):
    old.unlink()

total = 0
for i, src in enumerate(sources, start=1):
    img = Image.open(src)
    img = ImageOps.exif_transpose(img)  # rispetta la rotazione delle foto del telefono
    img = img.convert("RGB")
    img = ImageOps.fit(img, (SIZE, SIZE), Image.LANCZOS, centering=(0.5, 0.5))
    dst = out_dir / f"{i:03d}.jpg"
    img.save(dst, "JPEG", quality=QUALITY, optimize=True, progressive=False)
    total += dst.stat().st_size
    print(f"{src.name} -> {dst.name} ({dst.stat().st_size // 1024} KB)")

print(f"\n{len(sources)} immagini, {total // 1024} KB in totale (spazio disponibile: ~3400 KB)")
