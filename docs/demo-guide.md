# Presentation guide

The show is nine screens in a terminal, about six minutes in all. Everything live on screen is the real engine with real worker processes. Where a run is slowed down so people can follow it, the screen says by how much.

## Before the presentation

1. Start Docker Desktop and wait until it says it is running.
2. While you still have internet, build it once, and again after any change to the code:

   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\present.ps1 -Prepare
   ```

3. Open Windows Terminal, make it full screen with `F11`, and enlarge the text with `Ctrl` `+` until the back row can read it. Keep at least 80 x 24 characters; 100 x 30 or more looks better.
4. Run it, and go through every screen once:

   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\present.ps1
   ```

5. Plug in the laptop and turn off notifications and sleep.

On Ubuntu, `./scripts/present.sh` builds and runs it in one step.

## Keys

| Key | What it does |
| --- | --- |
| `Space`, `Enter` or `→` | next screen |
| `←` or `Backspace` | previous screen |
| `1` to `9` | jump to a screen |
| `r` | start this screen again |
| `q` | quit |

Presentation remotes that send Page Up and Page Down also work.

## The screens

| # | Screen | Press | Say | Time |
| --- | --- | --- | --- | --- |
| 1 | Title | | One map is too slow for one process. We split it into tiles and share them between four. | 20 s |
| 2 | Design | | The supervisor owns the queue. Each worker is its own process with two pipes. | 45 s |
| 3 | Scheduling | wait 10 s | Same jobs, three orders. SJF has the lowest average wait. Priority runs the urgent job first, but B then waits longest. | 60 s |
| 4 | Parallel render | `p` twice | FCFS fills row by row. Priority starts in the centre. `f` runs it at full speed, and `w` changes the number of workers. | 60 s |
| 5 | Crash | `k` | I just sent SIGKILL to a real process. Its tile goes back in the queue, a new PID takes over, and the tile is saved once. | 60 s |
| 6 | Resume | `s`, then `s` | Stop half way and every worker is gone. Start again and the saved tiles are reused, not drawn again. | 45 s |
| 7 | Proof | wait | The resumed map and a clean one, compared byte by byte. | 30 s |
| 8 | Results | | The measured speedup, and what each policy does to waiting time. | 45 s |
| 9 | Close | | Who built what, and questions. | |

On screen 6, let the second run finish before moving on, so that screen 7 compares that same map. If you skip ahead, screen 7 makes its own stopped and resumed run.

Screen 8 uses locally measured results from the real engine and benchmark library. See [test results](test-results.md) for the setup and CSV files.

## Who answers what

| Topic | Owner |
| --- | --- |
| Scheduling, benchmarks, this show | Raybaal |
| Processes, pipes, crash recovery | Saad |
| Terrain, tile files, resume | Qossain |
| Dashboard, integration | Haisam |

## Likely questions

**Why processes and not threads?** A crash in a thread takes down the whole program. A crash in a worker process leaves the supervisor and the other workers running.

**Why pipes?** They fit one supervisor and a few workers. The kernel closes a dead worker's end, so the supervisor sees end-of-file and knows at once that it died.

**How do you avoid busy waiting?** The supervisor sleeps in `poll()` until a result arrives, a worker dies or the timeout passes.

**What stops two workers from drawing the same tile?** Only the supervisor takes tiles from the queue, and it gives each worker one at a time.

**What if a worker dies while writing a file?** It writes to a temporary file. The supervisor checks the size and checksum, then uses `rename()`, which is atomic. Half a tile is never published.

**Are there zombies or orphans?** The supervisor reaps every child with `waitpid()`. If the supervisor itself dies, the kernel kills the workers, because each one sets `PR_SET_PDEATHSIG`.

**Can a tile starve?** Under Priority, normal tiles wait until every urgent one has started. They still all run, because the number of tiles is fixed. With an endless stream of urgent work we would need ageing.

**Is this SJF realistic?** SJF needs to know how long a job takes. We estimate the cost by sampling the terrain, without drawing the tile.

**Why is four workers not exactly four times faster?** Saving tiles, scheduling and starting processes take time, and the last tiles do not finish together.

**What if a tile always crashes its worker?** After five attempts it is marked as failed, and the rest of the map still finishes.

## If something goes wrong

| Problem | Do this |
| --- | --- |
| A screen shows an error | Press `r` to run it again, or move on |
| The run ends before you press `k` | Press `r`, then `k` |
| "Docker is not running" | Start Docker Desktop and wait about a minute |
| The window is too small | Press `Ctrl` `-` until the picture returns |
| The colours look wrong | Use Windows Terminal, not the old console window |
