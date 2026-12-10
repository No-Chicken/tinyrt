# Build, test and desktop runner

## Build and test on Windows

Use an x64 MSVC developer terminal and UTF-8 console (`chcp 65001`). Install
CMake 3.24+, Ninja, Python 3.10+ and `pip install -r requirements-test.txt`.
Fetch the locked dependency with `python scripts/fetch_wamr.py`, or supply an
existing clean checkout of the exact revision in `dependencies.lock.json`.

```sh
cmake -S . -B build -G Ninja -DWAMR_ROOT_DIR=/path/to/wamr -DPython3_EXECUTABLE=/path/to/python
cmake --build build
ctest --test-dir build --output-on-failure
```

Without an override WAMR_ROOT_DIR is `third_party/wamr`. Configuration verifies
both revision and cleanliness. There is no fallback to a machine-specific path.
The full host suite currently uses Windows BCrypt; Linux is not validated and
the root build rejects it explicitly. Store and manager test directories can
also be configured separately. Firmware adapters may compile core C sources
and use the PSA crypto backend, while binding all hardware operations themselves.

## Host runtime integration

For an SDK host harness, include `cmake/HostWamr.cmake` from a C/C++ CMake
project after setting WAMR_ROOT_DIR. It exposes `tinyrt_wamr` and
`tinyrt_runtime`; link the latter for public headers and runtime dependencies.
The root `tinyrt-run` executable validates raw Wasm and accepts bounded stdin
events. Its output is host validation, not device acceptance.

`tinyrt-run app.wasm --min-api-level 3 --permissions 77 --mic input.wav`
replays mono 16 kHz PCM16 at the runner's virtual time (WAV sample zero is
time zero). A missing `--mic` makes `mic_open` return -2. Use `advance` to
deliver samples and subscribed level events, or `mic_level peak rms flags`
for explicit level input. `tinyrt-mic-features input.wav output.csv` runs the
firmware's feature extractor on each complete 160-sample frame. The CSV's
integer columns use the units in `tinyrt_mic_frame_t` without rescaling. Both tools read
EEDB playback, settling and overrun sample intervals from the adjacent JSON sidecar.
CSV timestamps use its capture start time. The runner uses virtual time.

Every app session starts without Wi-Fi credentials. A Level 7 guest can use
`wifi_configure` to supply credentials for its current session. Its status is
1 (configured, offline) in the default runner or 2 when a local response was
provided with `--https-response body.bin`. The fixture supplies only a body.
A GET before configuration returns -2, including for existing Level 6 guests.
The runner retains only the configured flag and resets it on teardown.
Apps that want to remember credentials can use their own STORAGE blob and
configure Wi-Fi again at startup.

SDK `tinyrt.py run` drives this real WAMR classic interpreter and exports
466×466 round-screen PNGs. Desktop timings are not device FPS, and desktop fonts
need not match device fonts.
