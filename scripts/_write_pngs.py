import base64
from pathlib import Path
import subprocess, sys
from PIL import Image, ImageChops

root = Path('.')
# PNG assets are embedded as base64 text only in the returned SVG strings; extract original
# uploaded bytes by requesting the selected design nodes through the JiShi export JSON.
# This script intentionally accepts the already-written SVG payloads from temp files.
for stem in ('pro-ok', 'pro-error'):
    src = Path('build') / f'{stem}.svg'
    if not src.exists():
        raise SystemExit(f'Missing source export: {src}')
    text = src.read_text(encoding='utf-8')
    marker = 'xlink:href="data:image/png;base64,'
    if marker not in text:
        raise SystemExit(f'No embedded PNG in {src}')
    payload = text.split(marker, 1)[1].split('"', 1)[0]
    out = Path('assets/ui/source') / f'{stem}.png'
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(base64.b64decode(payload))
    print(out, out.stat().st_size)
