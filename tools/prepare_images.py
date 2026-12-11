#!/usr/bin/env python3
"""Prepara le foto della cartella `immagini/` per la scheda (cartella `data/`).

`immagini/` è la cartella di riferimento: la scheda riceve esattamente le foto
che ci sono dentro.

- Le foto esportate dall'editor (tools/editor_foto.html), cioè JPEG 240x240
  chiamati 001.jpg, 002.jpg, ..., vengono copiate così come sono, senza
  ricomprimerle.
- Qualsiasi altra immagine viene ritagliata al centro in un quadrato,
  ridotta a 240x240 e numerata dopo l'ultimo numero presente.
"""

import re
import shutil
import sys
from pathlib import Path

from PIL import Image, ImageOps

SIZE = 240
QUALITY = 85
EXTENSIONS = {".jpg", ".jpeg", ".png", ".bmp", ".gif", ".webp", ".tif", ".tiff"}
NUMBERED = re.compile(r"\d{3}\.jpg")

root = Path(__file__).resolve().parent.parent
src_dir = root / "immagini"
out_dir = root / "data"
src_dir.mkdir(exist_ok=True)
out_dir.mkdir(exist_ok=True)

sources = sorted(
    p for p in src_dir.iterdir() if p.is_file() and p.suffix.lower() in EXTENSIONS
)
if not sources:
    sys.exit(f"Nessuna immagine trovata in {src_dir}")


def ready_for_board(path: Path) -> bool:
    """Già pronta: nome 001.jpg..., JPEG 240x240."""
    if not NUMBERED.fullmatch(path.name):
        return False
    try:
        with Image.open(path) as im:
            return im.format == "JPEG" and im.size == (SIZE, SIZE)
    except OSError:
        return False


ready = [p for p in sources if ready_for_board(p)]
others = [p for p in sources if p not in ready]

for old in out_dir.glob("*.jpg"):
    old.unlink()

for p in ready:
    shutil.copyfile(p, out_dir / p.name)
    print(f"{p.name}  pronta, copiata")

next_num = max((int(p.name[:3]) for p in ready), default=0) + 1
for p in others:
    img = Image.open(p)
    img = ImageOps.exif_transpose(img)  # rispetta la rotazione delle foto del telefono
    img = img.convert("RGB")
    img = ImageOps.fit(img, (SIZE, SIZE), Image.LANCZOS, centering=(0.5, 0.5))
    dst = out_dir / f"{next_num:03d}.jpg"
    img.save(dst, "JPEG", quality=QUALITY, optimize=True, progressive=False)
    print(f"{p.name}  ritagliata al centro -> {dst.name}")
    next_num += 1

photos = sorted(out_dir.glob("*.jpg"))
total = sum(p.stat().st_size for p in photos)
print(f"\n{len(photos)} foto, {total // 1024} KB di ~3400 KB")
print(f"Nell'editor, 'Numera da' per le prossime foto: {next_num}")
