"""One served document from the split sources under web/.

The page is developed as index.html + app.css + core.js + app.js, but the
device has no filesystem and the CSP only allows inline script/style, so the
build folds the three assets into index.html and embeds THAT single document.
Keeping the split is what lets tests/page_slice.js require core.js directly.
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WEB = ROOT / "web"
# The page ships as a byte array inside the recovery image, so this is an image
# budget, not an HTTP limit. It was 32 KiB until the per-partition restore UI
# (cards, table switch, unlock gate) needed room; 40 KiB still leaves the
# SG350H image in its two erase blocks (0x40000). The per-card restore UI
# (checkboxes, unlock-all, bootcmd editor, UBI reset, the missing-bootcmd
# banner) put it at ~46 KiB, the basic/advanced split with the whole-dump
# button at ~49 KiB, and the separate bootweb/bootcmd page with per-card
# progress at ~59 KiB. 64 KiB leaves ~20 KiB of the 256 KiB image free
# (payload is ~235 KiB of 256 KiB); past that the image stops fitting.
LIMIT = 65536

LINK = '<link rel="stylesheet" href="app.css">'
SCRIPTS = ('<script src="core.js"></script>', '<script src="app.js"></script>')


def _read(name):
    data = (WEB / name).read_bytes()
    if b"</script" in data.lower() and name.endswith(".js"):
        raise ValueError(f"web/{name} contains a literal </script>")
    return data.decode("utf-8")


def _strip(text):
    """Drop comment-only lines from our own scripts.

    The sources stay commented for review; the embedded copy pays for every
    byte. Only comments that START a line are touched, and code after a
    closing */ on the same line is kept, so nothing but prose can disappear.
    Leading indentation and blank lines go too: neither is significant in JS
    without a template literal, and our scripts use none.
    """
    out, inside = [], False
    for line in text.splitlines():
        s = line.strip()
        if inside:
            if "*/" in s:
                inside = False
                rest = s.split("*/", 1)[1].strip()
                if rest:
                    out.append(rest)
            continue
        if s.startswith("/*"):
            if "*/" in s:
                rest = s.split("*/", 1)[1].strip()
                if rest:
                    out.append(rest)
            else:
                inside = True
            continue
        if s.startswith("//"):
            continue
        out.append(line.lstrip(" "))
    return "\n".join(x for x in out if x)


def render():
    """bytes of the single-file page the firmware serves."""
    html = _read("index.html")
    if LINK not in html:
        raise ValueError("web/index.html lost its app.css link")
    # The file is written one element per line; every one of those newlines is
    # a byte inside the image. Only whitespace BETWEEN tags goes (<br> still
    # separates the paragraphs that need a break), and it happens before the
    # CSS/JS are injected so no script body is touched.
    html = re.sub(r">\n<", "><", html)
    # CSS comments are review notes, not content: the embedded copy pays for
    # every byte, so they are dropped here instead of in app.css.
    css = re.sub(r"/\*.*?\*/", "", _read("app.css"), flags=re.S)
    html = html.replace(LINK, "<style>\n" + css + "\n</style>")
    for tag, name in zip(SCRIPTS, ("core.js", "app.js")):
        if tag not in html:
            raise ValueError(f"web/index.html lost {tag}")
        html = html.replace(tag, "<script>\n" + _strip(_read(name)) + "\n</script>")
    page = html.encode("utf-8")
    _syntax_check(html)
    if len(page) > LIMIT:
        raise ValueError(f"single-file page is {len(page)} B, over the {LIMIT} B budget")
    return page


def _syntax_check(html):
    """node --check the inlined scripts when node is available: stripping is
    textual, and a broken page cannot be recovered from the device."""
    import shutil
    import subprocess
    import tempfile
    node = shutil.which("node")
    if not node:
        return
    for i, script in enumerate(re.findall(r"<script>\n(.*?)\n</script>", html, re.S)):
        with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False, encoding="utf-8") as f:
            f.write(script)
            path = f.name
        try:
            done = subprocess.run([node, "--check", path], capture_output=True, text=True)
            if done.returncode:
                raise ValueError(f"inlined script {i} does not parse: {done.stderr.strip()}")
        finally:
            Path(path).unlink(missing_ok=True)


if __name__ == "__main__":
    import sys
    sys.stdout.buffer.write(render())
