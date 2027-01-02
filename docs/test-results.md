# Test results

Verified on 2 January 2027 in an Ubuntu Docker container on an AMD Ryzen 7 5800H. The checks used the merged TileForge engine from `6bcab7c` and the guided presentation. All 27 tests passed in both the Release and AddressSanitizer/UBSan builds.

| Test | Verified evidence |
| --- | --- |
| T01 Scheduling order | The scheduler test and live one-worker scene produced A–B–C for FCFS, B–C–A for SJF and C–A–B for Priority. |
| T02 Worker failure | The real engine test and live scene confirmed that a busy worker was replaced and its interrupted tile was saved once, on attempt 2. |
| T03 Restart and resume | The presentation stopped a run, recovered saved tiles and compared the assembled map with a clean render. All 18,874,385 bytes matched. |
| T04 Parallel performance | Across five FCFS runs per worker count, the median was 9,593.556 ms with one worker, 4,945.715 ms with two and 2,864.413 ms with four. Four workers reached 33.515 tiles/s and 3.349× speedup. |
| T05 Policy comparison | At four workers, median urgent-tile wait was 1,268.235 ms for FCFS, 900.426 ms for SJF and 229.201 ms for Priority. The CSV also records average wait and turnaround. |
| T06 Dashboard | The real engine drove the dashboard in an 80×24 pseudo-terminal. SJF was selected, the displayed worker was killed, the exit and replacement PIDs matched the engine events, and the dashboard finished at 96/96 saved tiles. |

The measured workload used seed 42, a 12×8 grid and 256×256-pixel tiles. The benchmark library ran each policy and worker count five times with fresh directories, for 45 completed runs with zero retries. The measurements use a real-engine harness. [Per-run CSV](results/runs.csv) · [Summary CSV](results/summary.csv).

## CLI integration

The combined build passed 28 tests in both configurations. The CLI test interrupted a headless render, resumed it and compared the image byte for byte with a clean render. It also compared images across all three policies and all three worker counts. In an 80×24 pseudo-terminal, the dashboard CLI selected SJF, recovered from a killed worker and assembled all 96 tiles into an 18,874,385-byte PPM.

The CLI benchmark completed 45 runs with zero retries using seed 42 and a 12×8 grid of 64×64-pixel tiles. Four FCFS workers achieved 2.048× speedup over one worker. At four workers, the median urgent-tile wait was 511.287 ms for FCFS, 427.343 ms for SJF and 109.112 ms for Priority. [Per-run CLI CSV](results/cli-runs.csv) · [CLI summary CSV](results/cli-summary.csv).

A Docker image smoke test also rendered and assembled the map with three workers. The benchmark and image equality checks cover one, two and four workers.
