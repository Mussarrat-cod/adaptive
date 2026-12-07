# adaptive_sched: behaviour-driven CPU hog regulation (Linux kernel module)

An OS enhancement built as a loadable kernel module for an existing OS (Ubuntu Linux), run inside a QEMU VM.

## 1. The limitation (basic OS feature: CPU scheduling)
Linux shares the CPU fairly between tasks. When several CPU-hungry processes run at once, a short
interactive task (a shell command, a request handler) has to wait behind them. The kernel has no
automatic policy for this. The only lever is a static `nice` value that a human must set by hand,
so in practice it is never set.

## 2. The enhancement
`adaptive_sched` runs inside the kernel and classifies every task by **behaviour**, not by name:

| Signal (from `task_struct`) | Meaning |
|---|---|
| `se.sum_exec_runtime` + `sched_info.run_delay` | share of the window the task was *runnable* (running or waiting for a CPU) |
| `nvcsw` | how often the task voluntarily went to sleep |

- **Hog** = runnable at least `hog_pct` (90%) of the window and almost never sleeps.
- **Contention** = number of hogs >= number of online CPUs. Without contention nothing is touched.
- Under contention, hogs that stay hogs for `confirm` (2) windows get `nice 19`.
- A throttled task is **restored automatically** when it stops behaving like a hog, when the
  contention disappears, or when the module is unloaded. If a user changes its nice meanwhile, the
  module backs off and does not overwrite it.
- Real-time/deadline tasks, kernel threads and PID 1 are never touched.
- Live state: `cat /proc/adaptive_sched`. Tunables: `/sys/module/adaptive_sched/parameters/*`.


## 3. Files
| File | Purpose |
|---|---|
| `adaptive_sched.c`, `Makefile` | the kernel module |
| `hog.c` | load generator: N busy-loop processes (the problem) |
| `lat.c` | models an interactive task and measures wake-up delay and stall |
| `run_experiment.sh` | runs idle, baseline (problem), and adaptive (fix) in order |
| `compare.py` | before/after table and chart |

## 4. Run it inside the VM (Ubuntu 24.04)
```bash
sudo apt install build-essential linux-headers-$(uname -r) python3-matplotlib
cd adaptive_sched
make                              # builds adaptive_sched.ko, lat, hog
sudo ./run_experiment.sh          # defaults: 3 hogs per CPU, 20 s probe, 6 s warm-up
```
Output: `results/results.csv`, `results/summary.txt`, `results/comparison.png`, plus
`results/proc_adaptive.txt` (the module's view) and `results/dmesg_adaptive.txt` (THROTTLE/RESTORE log).

Do it manually to demo live:
```bash
./hog 6 &                         # terminal 1: start hogs
./lat 10 10 3 before -            # terminal 2: note the stall numbers
sudo insmod adaptive_sched.ko
sleep 3; ./lat 10 10 3 after -    # same test, now regulated
cat /proc/adaptive_sched; ps -C hog -o pid,ni,comm
sudo rmmod adaptive_sched         # hogs return to nice 0
```
Take a VM snapshot before the first `insmod`. A kernel bug panics the VM, and a snapshot makes recovery instant.

## 5. How to read the results
`stall` is the extra time the interactive task lost waiting behind other tasks (lower is better).
`hog CPU seconds` shows the hogs are still getting the leftover CPU (they are demoted, not starved).

## 6. Honest limitations (put these in the write-up)
- It is a policy layer on top of the existing scheduler, not a new scheduler. A module cannot replace the scheduler core.
- Detection is sampled (every 500 ms, 2 windows to confirm), so a hog is caught after roughly 1-1.5 s.
- A genuinely CPU-bound task that is *meant* to be important will be demoted unless you raise `release_pct`, exempt it with a higher `nice` policy, or run it as real-time.
- Modern Linux (EEVDF, kernel 6.6+) already does fairly well for tasks that sleep a lot; the gain is largest when the interactive task also needs a burst of CPU, as `lat` models.
- Tested on Ubuntu 24.04 (kernel 6.8). Other kernel versions may need small API changes.
