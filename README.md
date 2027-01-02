# TileForge

TileForge renders a terrain map with several processes. A supervisor splits the map into tiles, picks the next one with a CPU scheduling policy, and sends it to one of up to four worker processes over pipes. If a worker dies, its tile is retried. If the program stops, the next run picks up from the tiles already saved.

It is an Operating Systems lab project in C++17 for Ubuntu.

## Build and test

```sh
sudo apt update && sudo apt install -y g++ cmake make
cmake -S . -B build
cmake --build build -j"$(nproc)"
ctest --test-dir build --output-on-failure -j"$(nproc)"
```

On Windows, use WSL or this container:

```sh
docker run --rm -it -v "$PWD:/src" -w /src ubuntu:24.04 bash
```

The container runs as root and has no `sudo`, so install the tools there with `apt update && apt install -y g++ cmake make`.

Add `-DTILEFORGE_SANITIZE=ON` to the first `cmake` command to build with AddressSanitizer and UBSan. CI runs both builds on every pull request.

## Run TileForge

From the repository root after building:

```sh
./build/tileforge render --seed 42 --grid 12x8 --tile-size 256 --workers 4 --policy fcfs --run-dir runs/map --out map.ppm
./build/tileforge dashboard --seed 42 --grid 12x8 --tile-size 256 --workers 4 --run-dir runs/dashboard
./build/tileforge bench --seed 42 --grid 12x8 --tile-size 256 --workers 1,2,4 --policies fcfs,sjf,priority --repeats 5 --out-dir runs/bench
```

In the dashboard, press `1`, `2` or `3` to select a policy, `s` to start, `k` to kill a busy worker and see recovery, and `q` to stop. In a headless render, press Ctrl-C to let in-flight tiles finish. Rerun with the same seed, grid, tile size and run directory to resume from saved tiles. The benchmark writes `runs.csv` and `summary.csv`.

Run `./scripts/demo.sh` for the guided CLI exercise covering dispatch order, worker replacement and byte-for-byte comparison after resume.

## Run the guided demo on Windows

With Docker Desktop running, open PowerShell in the repository root and run:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\present.ps1 -Prepare
powershell -ExecutionPolicy Bypass -File scripts\present.ps1
```

Press Space to advance, 5 to jump to worker recovery or 8 to show the measured results. On Ubuntu, run `./scripts/present.sh`. [Presenter’s guide](docs/demo-guide.md)

## Documents

- [Project report and assessment evidence](docs/assessment.md)
- [Requirements](docs/requirements.md)
- [Architecture and shared interfaces](docs/architecture.md)
- [Team plan](docs/team-plan.md)
- [Contributing](CONTRIBUTING.md)
- [Test results](docs/test-results.md)
