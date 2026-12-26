# eBPF Latency Observer — Dashboard & Overlay

## Standalone dashboard (Linux / WSL2)

Run as your regular user in the repository and open **http://127.0.0.1:8765/** in a browser. The Python standard library is sufficient and all assets are served locally. The server exposes the selected captures to other local clients, so use trusted files on a trusted host.

```bash
python3 dashboard/app.py --demo
python3 dashboard/app.py --live /tmp/profiler.jsonl
python3 dashboard/app.py results/*.json
python3 dashboard/app.py bench/market-unix/producer.jsonl bench/market-unix/consumer.jsonl
python3 dashboard/app.py /tmp/profiler.jsonl --port 8766
```

Choose one command. Live mode follows one or more append-only JSON Lines files and waits for complete lines. Restart the viewer when rotating or truncating a capture. The collector writes independently of the unprivileged viewer. Stop the viewer with Ctrl+C.

- **Replay** starts on the last sample. Press Play to restart, scrub the slider or select a point on a trend line to pause on a sample. The refresh selector controls replay speed in samples per tick. Graphs show up to 90 samples. **Overlay** opens the compact floating monitor in a browser popup or picture-in-picture window.
- **Latency** shows the five original buckets. Select a retained slow call and expand Call details to inspect event markers. Opening the details or distribution pauses playback. The colored proportions are totals. The marker strip shows chronology. Missing evidence cannot identify a blocking resource.
- **Threads & CPUs** shows thread snapshots and retained transitions. Select a thread or CPU slice, zoom and pan inside the current sample. Gray areas mean unobserved activity. With reported loss, markers remain visible while inferred spans are suppressed.
- **Syscalls** supports sorting, filtering, percentile buckets and per-call distributions. Advanced metrics require a profiler capture. Baseline samples use the workload’s one-second interval. The p99 sparkline tracks the bucket scale, not an exact percentile.
- **IPC comparison** summarizes all valid lines per file, including those outside the history window. Compare like roles and workloads. Click a file row to inspect it.

- **Latency color** runs continuously from green through yellow, orange and red to dark red. The server grades each sample once, so the dashboard header, the p99 trend, both overlays and the desktop tab agree. Each trend point keeps its own sample's color. Gray means no measurement. The grade is the worst of syscall p99, runnable delay inside retained slow calls and, for the 10k example, delivery p99, interpolated logarithmically between five thresholds per metric. A tail explained by blocking in calls that succeeded stays at yellow or below. A tail with no scheduler attribution, including baseline captures, stays at orange or below. Override thresholds in microseconds before starting any launcher, for example `export OBSERVER_THRESHOLDS='{"syscall":[100,1000,4000,16000,64000],"runnable":[50,500,2000,8000,32000],"delivery":[100,1000,5000,20000,100000]}'`. These are the defaults.

Retained history is bounded per input to 600 samples or 24 MiB of serialized data. Input lines over 4 MiB and malformed samples are counted as invalid. Pausing a live view freezes the browser until resumed. Samples lost when the server history wraps are counted separately from observer drops.

## Watch a producer and consumer together

Run the [integrated command](../README.md) to start both real processes.
The Producer / consumer tab also appears for a pair of files named
`producer.jsonl` and `consumer.jsonl` in the same directory. Use recordings
from the same run and boot. Each lane spans its own measurement windows.
Amber means some blocked time was charged in that window. The table shows
up to 60 recent windows starting before the selected sample ends.
Only the selected source drives the overlay. Set `-Source 1` for the other role.

## Tests

```bash
python3 -B dashboard/run_tests.py
node --check dashboard/view.js
CHROME=/usr/bin/chromium python3 -B dashboard/run_tests.py
```

`run_tests.py` discovers all `dashboard/test_*.py` suites and prints an ASCII summary table. Providing a `CHROME` binary enables the optional headless Chromium UI check, which navigates replay controls, zooms CPU lanes, sorts the syscall table and checks the comparison view.

## Optional Windows launch & desktop overlay

Copy `Observer.cmd`, `overlay.ps1` and `overlay.xaml` (plus `test_overlay.ps1` to run the panel behavior test) from `dashboard/` into a local Windows directory (for example `C:\ObserverDesktop`) and adjust the WSL distribution and repository path inside `Observer.cmd`. The WSL network share can require signed scripts, whereas a local folder requires no administrator rights or execution-policy changes under Windows PowerShell 5.1 (WPF).

```powershell
cd C:\ObserverDesktop
.\Observer.cmd
.\Observer.cmd --check --port 8772
.\Observer.cmd --pid 1234
```

Double-clicking `Observer.cmd` starts the 10,000-row feed example, localhost server, browser dashboard and Windows overlay; closing the overlay ends that session. `--check` tests offscreen desktop rendering and exits. `--pid 1234` builds `profiler` and requests `sudo` for the collector only (replace `1234` with an existing Linux PID from `ps -o pid,comm`; native Windows processes are not traced).

Dashboard pause pins the displayed interval for both overlays within their next refresh. Drag the slider to inspect history; resume jumps to the latest live sample while collection continues in the background.

The panel starts collapsed to a small arrow tab on the right edge. The tab
color is the current latency grade, gray when no measurement is available.
Click the arrow to slide the panel out to the left. It stays open while the
cursor is over it and retracts one second after the cursor leaves. Returning
within that second keeps it open. The pin disables automatic collapse until
clicked again. The arrow also collapses the panel by hand. Collection and
polling continue while collapsed. Only the tab is redrawn.
Drag the title to another height or monitor. The panel snaps to that
monitor's right edge. Double-click the title to return to the primary
screen. Docking follows resolution, taskbar and DPI scaling changes. Minus
switches to a compact view showing the current latency. Plus restores it.
The slider sets the opacity while pinned and not hovered. Dashboard opens
the complete viewer. × closes the overlay, which is separate from collapsing.

### Alternative two-terminal launch for the 10k feed

In one terminal, start the Linux feed from the repository root:

```bash
bash bench/feed.sh
```

Open [the dashboard](http://127.0.0.1:8767/) and select **Overlay** (or open [overlay.html](http://127.0.0.1:8767/overlay.html) directly). For the Windows always-on-top WPF panel, run `.\overlay.ps1` from your local `C:\ObserverDesktop` folder (pass `-Port 8765 -Source 0` to attach to another running dashboard instance). Closing the panel leaves the feed active; Ctrl+C in the feed terminal stops the example.

Test the panel behavior from a local copy of the overlay files while a live
server runs (for example `bash bench/live.sh 8773` in Linux/WSL). The test moves
the cursor for about 15 seconds and restores it:

```powershell
.\test_overlay.ps1 -Port 8773
```

### Reading the numbers

The input file `market-data/updates__10k.txt` contains 10,000 symbol and
integer price pairs for 200 symbols. The `io-intensive` copy is identical.
The feed is a separate local UNIX `SOCK_SEQPACKET` example. The sender waits
10 ms before each packet and repeats the file. The consumer verifies every
symbol and price. Samples cover 100 completed receives. Each UI shows the
last symbol and raw price in that batch. The chart retains 60 display points.

Delivery p99 is the 99th sorted interval of 100 monotonic timestamps from just
before send to just after receive. It includes local socket and scheduling time.
The `recvfrom` syscall timing includes deliberate producer pacing. The slow-call
threshold is 15 ms. CPU refers to the receiver process. This example does
not attach eBPF or measure exchange latency. The original course programs and
inputs are unchanged. Standard `profiler` captures show syscall p99 ranges instead.
