"""Build the standalone replay from the same data and UI as the local server."""
import json
from pathlib import Path
from app import Capture

root = Path(__file__).resolve().parent
captures = []
for path in sorted((root.parent / "results").glob("*.json")):
    capture = Capture(path)
    with path.open("rb") as stream:
        capture.read(stream)
    captures.append(capture)

sources = dict(live=False, paired=False, files=[c.summary() for c in captures])
packets = [json.loads(c.packet(0)) for c in captures]
assert len(packets) == 18 and all(p["samples"] for p in packets)
data = json.dumps([sources, packets], separators=(",", ":")).replace("<", "\\u003c")
js = (root / "view.js").read_text(encoding="utf-8")
js = js[:js.index("function publish()")] + "function publish() {}\n" + js[js.index("async function followCursor()"):]
js = js[:js.index("async function load(url)")] + """
async function load(url) {
    if (url === "/sources") return replaySources;
    const params = new URL(url, "https://localhost").searchParams;
    return replayPackets[Number(params.get("source"))];
}
""" + js[js.index("async function poll("):]
assert "fetch(" not in js
html = (root / "index.html").read_text(encoding="utf-8")
css = (root / "style.css").read_text(encoding="utf-8")
html = html.replace('<link rel="stylesheet" href="style.css">', f"<style>{css} #mini{{display:none}}</style>")
html = html.replace('<script defer src="view.js"></script>', "")
html = html.replace("</body>", f"<script>const [replaySources,replayPackets]={data};\n{js}</script></body>")
assert "const [replaySources" in html
(root.parent / "demo.html").write_text(html, encoding="utf-8")
