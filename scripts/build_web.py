"""Bettet web/index.html samt CSS und JS als gzip in die Firmware ein.

Laeuft als PlatformIO-Vorstufe oder von Hand: python scripts/build_web.py
"""
import gzip
import hashlib
import re
import sys
from pathlib import Path

try:
    Import("env")  # noqa: F821
    ROOT = Path(env["PROJECT_DIR"])  # noqa: F821
except NameError:
    ROOT = Path(__file__).resolve().parent.parent

WEB = ROOT / "web"
OUT = ROOT / "src" / "generated" / "web_page.h"
FALLBACK = (
    '<!doctype html><html lang="de"><meta charset="utf-8"><title>Silvia</title>'
    "<p>Diese Firmware wurde ohne Weboberfläche gebaut. Die API unter /api ist verfügbar.</p></html>"
)


def asset(ref: str) -> str:
    path = (WEB / ref).resolve()
    if WEB.resolve() not in path.parents or not path.is_file():
        sys.exit(f"build_web: {ref} fehlt in web/")
    return path.read_text(encoding="utf-8")


def build_html() -> str:
    index = WEB / "index.html"
    if not index.is_file():
        print("build_web: web/index.html fehlt, Platzhalterseite wird eingebettet")
        return FALLBACK

    def css(match: re.Match) -> str:
        return "<style>" + asset(match["ref"]).replace("</style", "<\\/style") + "</style>"

    def js(match: re.Match) -> str:
        kind = ' type="module"' if 'type="module"' in match[0] or "defer" in match[0] else ""
        return f"<script{kind}>" + asset(match["ref"]).replace("</script", "<\\/script") + "</script>"

    html = index.read_text(encoding="utf-8")
    local = r'(?P<ref>(?!https?:|//|data:)[^"?]+)(?:\?[^"]*)?'
    html = re.sub(rf'<link\b(?=[^>]*rel="stylesheet")[^>]*href="{local}"[^>]*>', css, html)
    html = re.sub(rf'<script\b[^>]*src="{local}"[^>]*>\s*</script>', js, html)
    if re.search(r'(?:src|href)="(?:https?:)?//', html):
        sys.exit("build_web: externe Ressourcen sind nicht erlaubt, die Seite muss ohne Internet laufen")
    return html


def main() -> None:
    raw = build_html().replace("\r\n", "\n").encode("utf-8")
    packed = gzip.compress(raw, 9, mtime=0)
    etag = hashlib.sha256(packed).hexdigest()[:16]
    rows = (",".join(str(b) for b in packed[i : i + 32]) for i in range(0, len(packed), 32))
    text = (
        "// Erzeugt von scripts/build_web.py\n#pragma once\n#include <cstdint>\n\n"
        f'constexpr char kWebPageEtag[] = "\\"{etag}\\"";\n'
        f"constexpr uint8_t kWebPage[] = {{\n" + ",\n".join(rows) + "\n};\n"
    )
    if not OUT.is_file() or OUT.read_text(encoding="utf-8") != text:
        OUT.parent.mkdir(parents=True, exist_ok=True)
        OUT.write_text(text, encoding="utf-8", newline="\n")
    print(f"build_web: {len(raw)} Bytes, gzip {len(packed)} Bytes, ETag {etag}")


main()
