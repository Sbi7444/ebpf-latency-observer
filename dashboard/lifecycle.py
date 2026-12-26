"""Lifecycle shared by the WSL dashboard launchers."""
import contextlib
import signal
import subprocess as sp
import threading


class Stop:
    """Defer interruption to safe points, including during child startup and cleanup."""

    def __init__(self):
        self.requested = False
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            signal.signal(sig, self.request)

    def request(self, *_):
        self.requested = True

    def check(self, overlay=None):
        if self.requested:
            raise KeyboardInterrupt
        if overlay is not None and overlay.poll() is not None:
            if overlay.returncode:
                raise RuntimeError(f"Overlay exited with status {overlay.returncode}")
            raise KeyboardInterrupt


@contextlib.contextmanager
def serving(server):
    # shutdown() must run outside serve_forever's thread.
    worker = threading.Thread(target=server.serve_forever, args=(.05,), daemon=True)
    worker.start()
    try:
        yield
    finally:
        server.shutdown()
        worker.join(timeout=1)


@contextlib.contextmanager
def desktop(path, port, check=False):
    # WSL's interop relay must never own the terminal. Closing the pipe signals
    # the actual Windows window even when a Linux signal only reaches /init.
    cmd = ["powershell.exe", "-NoProfile", "-NonInteractive", "-STA", "-File", path,
           "-Port", str(port), "-CloseWithServer", "-ParentPipe",
           "-Check" if check else "-OpenDashboard"]
    proc = sp.Popen(cmd, start_new_session=True, stdin=sp.PIPE, stdout=None if check else sp.DEVNULL)
    try:
        yield proc
    finally:
        proc.stdin.close()
        try:
            proc.wait(timeout=4)
        except sp.TimeoutExpired:
            proc.terminate()
            try:
                proc.wait(timeout=1)
            except sp.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=1)
