"""Optional end-to-end replay test. Set CHROME to the Chromium executable."""
import http.server
import os
import subprocess
import threading
import time
import unittest

from app import Handler, ROOT, synthetic


CHECKS = b"""<script>
window.addEventListener("load", () => {
    const wait = setInterval(() => {
        if (!document.querySelector("#latency [data-i]")) return;
        clearInterval(wait);
        const tabs = document.querySelectorAll("nav button");
        const check = (query, expected) => {
            if (!document.querySelector(query).textContent.includes(expected))
                throw Error(query);
        };
        check("#status", "SYNTHETIC");
        check("#latency", "Latency investigator");
        // The p99 trend keeps one graded color per sample on the continuous scale.
        const stops = [...document.querySelectorAll("#metrics linearGradient stop")].map(s => s.getAttribute("stop-color"));
        if (stops.length !== 60 || !stops.every(c => /^#[0-9A-F]{6}$/.test(c)))
            throw Error("Gradient");
        if (!/^#[0-9A-F]{6}$/.test(document.body.style.getPropertyValue("--level")))
            throw Error("Level");
        document.querySelector("#play").click();
        document.querySelector("#play").click();
        check("#stamp", "1/60");
        const evidence = document.querySelector("#evidence");
        if (evidence.open || document.querySelectorAll("#metrics .tile").length !== 4)
            throw Error("Overview");
        evidence.querySelector("summary").click();
        document.querySelector("[data-marker]").click();
        check("#marker", "CPU");
        document.querySelector(".distribution summary").click();
        check(".distribution", "calls");
        tabs[1].click();
        check("#threads", "CPU 2");
        document.querySelector("#plus").click();
        tabs[2].click();
        check("#calls", "write");
        document.querySelector("[data-key='count']").click();
        document.querySelector("[data-event]").click();
        check("#latency", "read");
        tabs[3].click();
        check("#ipc", "Synthetic market feed");
        tabs[4].click();
        const overlay = document.createElement("iframe");
        overlay.src = "/overlay.html?source=0";
        document.body.append(overlay);
        const verify = setInterval(() => {
            const frame = overlay.contentDocument;
            if (frame.querySelector("#state")?.textContent !== "Synthetic") return;
            if (!document.querySelector("#pair tbody tr")) return;
            clearInterval(verify);
            if (!frame.querySelector("#value").textContent.includes("s")) throw Error("p99");
            if (!/^#[0-9A-F]{6}$/.test(frame.querySelector("#shade stop")?.getAttribute("stop-color")))
                throw Error("Overlay gradient");
            frame.querySelector("#pause").click();
            if (frame.querySelector("#state").textContent !== "Paused") throw Error("Pause");
            document.title = "Replay checks passed";
        }, 50);
    }, 40);
});
</script>"""


class CheckHandler(Handler):
    def do_GET(self):
        if self.path != "/":
            return super().do_GET()
        self.send_response(200)
        self.send_header("Content-Type", "text/html;charset=utf-8")
        self.end_headers()
        self.wfile.write((ROOT / "index.html").read_bytes().replace(b"</body>", CHECKS + b"</body>"))


@unittest.skipUnless(os.environ.get("CHROME"), "Set CHROME for real browser checks")
class BrowserTest(unittest.TestCase):
    def test_browser(self):
        """Optional headless Chrome check for dashboard UI tabs, replay, and overlay."""
        with http.server.ThreadingHTTPServer(("127.0.0.1", 0), CheckHandler) as server:
            server.live = False
            server.paired = True
            server.captures = [synthetic(), synthetic()]
            server.captures[1].name = "producer"
            threading.Thread(target=server.serve_forever, daemon=True).start()
            if os.environ["CHROME"].endswith(".exe"):
                time.sleep(2)  # Allow WSL localhost forwarding to register.
            try:
                result = subprocess.run(
                    [os.environ["CHROME"], "--headless", "--disable-gpu",
                     "--no-first-run", "--disable-extensions", "--disable-background-networking",
                     "--virtual-time-budget=5000", "--dump-dom",
                     f"http://127.0.0.1:{server.server_port}/"],
                    capture_output=True, timeout=30, check=True)
                self.assertTrue(b"<title>Replay checks passed</title>" in result.stdout,
                                str(result.stderr[-500:]) + str(result.stdout[:300]))
            finally:
                server.shutdown()
