# TileForge project report and assessment evidence

TileForge is a C++17 terrain renderer for the Operating Systems lab. A supervisor schedules tiles for up to four worker processes. It publishes complete tiles, replaces failed workers and resumes from valid tiles saved by a previous run.

## Assessment checklist

| Component | Marks | What to show |
| --- | ---: | --- |
| Project proposal submission | 2 | Show the original proposal and the course portal’s submission confirmation. The repository records the planned scope and division of work. [Requirements](requirements.md) · [Team plan](team-plan.md) |
| GitHub implementation and version control | 5 | Open the repository and show the individual commits, module PRs, merge commits and automated checks. [Merged PRs](https://github.com/mors-templar/TileForge/pulls?q=is%3Apr+is%3Amerged) · [Main history](https://github.com/mors-templar/TileForge/commits/main/) · [CI runs](https://github.com/mors-templar/TileForge/actions) |
| Software engineering model and process | 4 | Explain the incremental integration described below. Show how the shared contracts let the team develop and test modules independently before integration. [Foundation PR](https://github.com/mors-templar/TileForge/pull/1) · [Architecture](architecture.md) |
| Project demonstration | 4 | Use scenes 3, 5, 6, 7 and 8 to show scheduling, worker recovery, resume, byte equality and measured results. [Presenter’s guide](demo-guide.md) |
| Understanding of the project | 3 | Explain the role of the supervisor, both pipes, the handling of partial work and the difference between average wait and urgent-tile wait. See the walkthrough below. |
| Completion against commitment | 4 | Walk from R1–R7 to the matching tests. The CLI delivers the three planned commands, and the final Docker build includes the CLI and guided demo. [Requirements](requirements.md) · [Verified results](test-results.md) · [Integration PR](https://github.com/mors-templar/TileForge/pull/14) |
| Documentation and report | 3 | Use this report as the starting point. The README provides build and run commands, and the technical documentation links the design to the requirements and measurements. [README](../README.md) · [Raw runs](results/runs.csv) · [CLI benchmark runs](results/cli-runs.csv) |
| **Total** | **25** | |

Repository evidence establishes the implementation and its verification. It does not establish whether the proposal was submitted through the course portal.

## What the team built and how it integrated

1. **Define the contract.** The foundation PR established the configuration, pipe messages, engine events, storage interface and acceptance tests.
2. **Build modules against the contract.** Scheduling and metrics were developed alongside terrain and storage, worker IPC and crash recovery, and the dashboard. Module tests used fixed fixtures or isolated processes while dependencies were still landing.
3. **Integrate in dependency order.** Separate PRs brought the modules into `main`. The final integration connected the headless renderer, dashboard and benchmark CLI. Release and sanitizer builds exercised the shared implementation.
4. **Verify delivered behavior.** The final combined build passed 28 tests in both configurations. A live terminal run replaced a worker and saved all 96 tiles. A stopped and resumed render matched a clean output byte for byte, and the CLI exported five measured runs for each policy and worker count.

| Contributor | Evidence |
| --- | --- |
| Raybaal | Shared contracts, scheduling, metrics and benchmarks. [Foundation](https://github.com/mors-templar/TileForge/pull/1) · [Metrics](https://github.com/mors-templar/TileForge/pull/2) · [Scheduling](https://github.com/mors-templar/TileForge/pull/3) · [Benchmark fixes](https://github.com/mors-templar/TileForge/pull/4) |
| Saad | Worker processes, IPC, the supervisor and recovery. [Worker processes](https://github.com/mors-templar/TileForge/pull/8) · [Supervisor](https://github.com/mors-templar/TileForge/pull/9) · [Crash recovery](https://github.com/mors-templar/TileForge/pull/10) |
| Qossain | Deterministic terrain, tile storage and resume. [Terrain](https://github.com/mors-templar/TileForge/pull/5) · [Storage](https://github.com/mors-templar/TileForge/pull/6) · [Resume](https://github.com/mors-templar/TileForge/pull/7) |
| Haisam | Dashboard state and terminal view. [State](https://github.com/mors-templar/TileForge/pull/11) · [View](https://github.com/mors-templar/TileForge/pull/12) |
| Repository owner | Guided presentation and final CLI integration. [Presentation](https://github.com/mors-templar/TileForge/pull/13) · [CLI integration](https://github.com/mors-templar/TileForge/pull/14) |

## Live walkthrough

1. **Scheduling.** In scene 3, show the same three jobs under FCFS, SJF and Priority. All three policies are non-preemptive. SJF uses an estimated cost, and Priority dispatches urgent tiles first.
2. **Processes and failure.** Jump to scene 5 and press `k` while a worker is busy. Point to the old PID, the retry and the new PID. The supervisor reads any completed result first, reaps the dead worker and requeues unfinished work with its original queue position.
3. **Storage and restart.** In scene 6, press `s` mid-run, wait for the stop, then press `s` to resume. Workers write temporary files. The supervisor validates a tile and atomically renames it into place. On restart, valid saved tiles are recovered. Scene 7 compares the resumed image with a fresh one.
4. **Measurements.** Scene 8 shows a 3.349× FCFS speedup with four workers for the 256-pixel tile workload. At four workers, urgent tiles waited 229 ms under Priority and 1,268 ms under FCFS in that run set. The result depends on workload and machine. Time spent queued measures wait, and turnaround includes the time from entering the queue to publication.

The project targets local shared-memory machines through separate processes and pipes. Its scope is one supervisor, one to four workers, a terminal interface and one run directory per active render. [Architecture](architecture.md) · [Benchmark setup and full measurements](test-results.md)
