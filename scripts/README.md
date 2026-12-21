# Scripts Directory: Build, Job Generation & Execution Guide

This repository uses **three streamlined scripts** for building the DynamoRIO Out-of-Order (O3) CPU, MMU/Page Table Walker, and 3-Level Cache simulator, generating experiment jobfiles, and running jobs in parallel.

---

## 1. Directory Structure & Root Symlinks

All workflows are accessible directly from the repository root:

```text
dynamorio/
├── build.sh                                     # 1. Build distinct simulator(s), apps, dataset, tests
├── generate_jobs.sh -> scripts/generate_jobs.sh # 2. Generate experiment jobfiles
├── run_jobs.sh      -> scripts/run_jobs.sh      # 3. Execute jobfiles concurrently & summarize stats
├── configs/
│   ├── base.ini                                 # Baseline desktop O3 configuration
│   ├── base_server.ini                          # Server-grade O3 configuration (includes base.ini)
│   └── sector.ini                               # Sectored L2 TLB configuration (includes base.ini)
├── scripts/
│   ├── generate_jobs.sh                         # Jobfile generator implementation
│   ├── run_jobs.sh                              # Parallel job runner implementation
│   ├── build_profiler.sh                        # Separate: build drprofile instrumentation client
│   ├── run_profiler.sh                          # Separate: run in-process workload profiling (no sim)
│   └── README.md                                # This documentation
└── jobs/
    └── jobfile*.txt                             # Generated command lists (one command per line)
```

---

## 2. Quick Start Workflow

```bash
# 1. Build a distinct simulator for a configuration AND generate its jobs automatically:
./build.sh --config configs/sector.ini

# 2. Preview the generated commands without executing:
./run_jobs.sh --file jobs/jobfile_sim_sector.txt --dry-run

# 3. Run the jobs concurrently (e.g. 4 workers):
./run_jobs.sh --file jobs/jobfile_sim_sector.txt -n 4
```

You can build multiple configurations with distinct binary snapshots that never overwrite each other:

```bash
# Build distinct simulator binaries for every config in configs/*.ini and generate jobs/jobfile.txt:
./build.sh -c all --preset smoke

# Or build a custom-named experiment snapshot before changing C++ simulator code:
./build.sh -c configs/sector.ini --name sector_v2 --preset 30min

# Inspect all built distinct simulators:
./build.sh list
```

---

## 3. Build Script (`build.sh`)

### Purpose
[`build.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/build.sh) is the single build entry point for the simulator, DynamoRIO runtime, benchmark applications, TPC-H dataset, and unit tests.

When invoked with `--config` (`-c`), it:
1. Validates the INI configuration file(s).
2. Compiles DynamoRIO (`drrun` + `drmemtrace_launcher`) and the standalone simulator (`bin/run_cpu_sim`) in parallel across all CPU cores.
3. Snapshots a **distinct named simulator** (default `sim_<config_stem>`, or custom via `--name`):
   - `build/clients/bin64/drmemtrace_launcher_<sim_name>` — immutable simulator binary
   - `build/tools/<sim_name>.drrun64` — DynamoRIO tool descriptor (`drrun -t <sim_name>`)
   - `bin/<sim_name>` — standalone offline trace simulator binary
4. Automatically invokes [`scripts/generate_jobs.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/scripts/generate_jobs.sh) to produce a ready-to-run jobfile (skip with `--no-jobs`).

### Syntax
```bash
./build.sh --config <ini|name|all> [OPTIONS]
./build.sh <TARGET> [TARGET_OPTIONS]
```

### Config-Driven Options
| Flag | Description | Default |
| :--- | :--- | :--- |
| `-c`, `--config <spec>` | Config path (`configs/sector.ini`), bare stem (`sector`), comma-separated list, or `all` | — |
| `--name <sim_name>` | Custom distinct simulator name (single config only) | `sim_<config_stem>` |
| `--no-jobs` | Build the distinct simulator(s) without generating a jobfile | Disabled |
| `--no-standalone` | Skip building standalone `bin/<sim_name>` (build `drrun` tool only) | Disabled |
| `-p`, `--preset <name>` | Forwarded to `generate_jobs.sh`: `smoke`, `large`, `30min`, `2hr`, `12hr` | `smoke` |
| `-a`, `--apps <list>` | Forwarded to `generate_jobs.sh`: `hello,btree,gups,hashjoin,xsbench,all` | Preset default |
| `-o`, `--out <path>` | Output jobfile path | `jobs/jobfile_<sim_name>.txt` (single) / `jobs/jobfile.txt` (multi) |
| `--sim-refs`, `--exit-after`, `--heartbeat`, `--gups-mem`, `--fast-timing`, `--extra-dr-args` | Forwarded directly to `generate_jobs.sh` | Preset default |

### Utility Targets
| Target | Command | Description |
| :--- | :--- | :--- |
| `all` | `./build.sh` or `./build.sh all` | Build standalone simulator (`bin/run_cpu_sim`) and unit tests (`bin/unit_tests`). |
| `sim` | `./build.sh sim` | Build standalone trace simulator (`bin/run_cpu_sim`). |
| `drrun` | `./build.sh drrun` | Build DynamoRIO runtime (`build/bin64/drrun`) and `drmemtrace`. |
| `test` | `./build.sh test` | Compile and run the full unit test suite. |
| `apps` | `./build.sh apps [x86\|arm\|clean]` | Compile benchmark apps (`hello`, `BTree`, `gups`, `query10`, `XSBench`) or clean them. |
| `dataset` | `./build.sh dataset [--scale N] [--force] [--check] [--clean]` | Manage the HashJoin TPC-H dataset (`SF=50`, ~10 GB). |
| `list` | `./build.sh list` | List all built distinct simulators and available `configs/*.ini` files. |
| `clean` | `./build.sh clean` | Remove simulator object files and binaries (`build_sim/`, `bin/`). |

### Examples
```bash
# Build 'sim_sector' from configs/sector.ini and generate jobs/jobfile_sim_sector.txt:
./build.sh -c configs/sector.ini

# Build custom-named 'exp_fast' with 30min preset and fast analytical timing:
./build.sh -c configs/base_server.ini --name exp_fast --preset 30min --fast-timing

# Build all configs/*.ini and generate a combined large jobfile:
./build.sh -c all --preset large --out jobs/jobfile_large.txt

# Compile benchmark apps and verify TPC-H dataset:
./build.sh apps
./build.sh dataset --check

# Run unit tests:
./build.sh test
```

---

## 4. Job Generator Script (`generate_jobs.sh`)

### Purpose
[`scripts/generate_jobs.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/scripts/generate_jobs.sh) generates clean jobfiles pairing configurations (and their distinct named simulator tools) with benchmark workloads. It is invoked automatically by `build.sh -c ...` and can also be run standalone anytime to regenerate or customize jobfiles without recompiling.

### Syntax
```bash
./generate_jobs.sh [OPTIONS]
```

### Options Reference
| Flag | Description | Default |
| :--- | :--- | :--- |
| `-c`, `--config <spec>` | Config path, bare stem, comma-separated list, or `all` (`configs/*.ini`) | `all` |
| `-t`, `--tool <name>` | Distinct `drrun -t <name>` tool (single config only). Auto-selects `sim_<cfg>` if built, else `drmemtrace` | Auto |
| `-p`, `--preset <name>` | Scale preset: `smoke`, `large`, `30min`, `2hr`, `12hr` | `smoke` |
| `-a`, `--apps <list>` | Comma-separated apps: `hello,btree,gups,hashjoin,xsbench,all` | Preset default |
| `-o`, `--out <path>` | Output jobfile path | `jobs/jobfile.txt` |
| `--results-dir <dir>` | Directory prefix for `-stats_file` paths | `results` |
| `--sim-refs <N>` | Override `-sim_refs` limit (`0` = unlimited) | Preset default |
| `--exit-after <N>` | Override `-exit_after_tracing` limit (`0` = disabled) | Preset default |
| `--heartbeat <N>` | Override `-heartbeat_interval` | Preset default |
| `--gups-mem <GB>` | Override GUPS table size in GB (`0` = 256 MB) | Preset default |
| `--fast-timing` | Append `-fast_timing` to generated commands | Disabled |
| `--extra-dr-args "<args>"` | Extra `drrun` flags appended before `--` | None |
| `--append` | Append jobs to existing output file instead of overwriting | Disabled |
| `--list` | Show available configs, built simulators, benchmarks, and presets | — |

### Workload Presets
| Preset | Default Apps | `-sim_refs` | `-exit_after_tracing` | Heartbeat |
| :--- | :--- | :--- | :--- | :--- |
| `smoke` | `hello, btree, gups, hashjoin, xsbench` | unlimited (`gups`: 5M) | disabled | 1M |
| `large` | `btree, gups, hashjoin, xsbench` | 50M | disabled | 5M |
| `30min` | `btree, gups, hashjoin, xsbench` | 2.5B | 2.5B | 50M |
| `2hr` | `btree, gups, hashjoin, xsbench` | 10B | 10B | 100M |
| `12hr` | `btree, gups, hashjoin, xsbench` | 60B | 60B | 500M |

### Examples
```bash
# List available configs, built simulator tools, apps, and presets:
./generate_jobs.sh --list

# Generate a smoke jobfile across all configs in configs/*.ini:
./generate_jobs.sh --preset smoke

# Generate a 2-hour comparison between base and sector on BTree and GUPS:
./generate_jobs.sh -c base,sector -a btree,gups -p 2hr -o jobs/compare_2hr.txt

# Generate jobs for a custom-named simulator with a 64 GB GUPS table:
./generate_jobs.sh -c configs/base_server.ini -t exp_fast -a gups -p large --gups-mem 64 -o jobs/gups_64gb.txt
```

---

## 5. Parallel Job Runner Script (`run_jobs.sh`)

### Purpose
[`scripts/run_jobs.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/scripts/run_jobs.sh) executes commands from any jobfile concurrently (up to $N$ jobs at a time). For each job it assigns a globally unique IPC pipe name, routes `-stats_file` into `--outdir`, records start/completion timestamps and `HH:MM:SS` duration, verifies the HashJoin TPC-H dataset if needed, and prints a comparative metrics summary table upon completion.

### Syntax
```bash
./run_jobs.sh [JOBFILE] [OPTIONS]
```

### Options Reference
| Flag | Description | Default |
| :--- | :--- | :--- |
| `-f`, `--file <path>` | Path to jobfile (also accepted as a positional argument) | `jobs/jobfile.txt` |
| `-n`, `-j`, `--parallel <N>` | Number of jobs to execute concurrently | `1` |
| `--lines`, `--jobs <RANGES>` | Comma-separated job numbers or ranges (e.g. `1`, `1-4`, `1,3,5-8`) | All jobs |
| `--outdir <dir>` | Directory for console logs and CSV stats files | `results` |
| `--dry-run` | Print selected commands without executing | Disabled |
| `--stats-only` | Skip execution and render summary table from existing stats in `--outdir` | Disabled |
| `-h`, `--help` | Display usage help | — |

### Examples
```bash
# Preview commands in default jobfile:
./run_jobs.sh --dry-run

# Run jobs 1 through 4 concurrently with 4 workers:
./run_jobs.sh -n 4 --lines 1-4

# Run a specific simulator's jobfile with 8 workers into a custom output directory:
./run_jobs.sh --file jobs/jobfile_sim_sector.txt -n 8 --outdir results_sector

# Print summary table from completed stats without re-running:
./run_jobs.sh --stats-only --outdir results_sector
```

---

## 6. Output Files & Results Structure

| File Pattern | Description |
| :--- | :--- |
| `results/console_lineXX.log` | Complete stdout/stderr log and timing summary for job #XX in the jobfile. |
| `results/stats_<preset>_<app>_<sim>.log` | Machine-readable CSV statistics (config header, git commit ID, IPC, cache hit/miss rates, ROB/LSQ stats, L2 TLB sector stats, PTW cache breakdown, completion time, duration). |

---

## 7. Workload Instrumentation Profiler (Separate Scripts)

For fast VMA-aware workload characterization **without running the O3 CPU simulator or generating offline traces**, two separate instrumentation scripts drive the lightweight [`clients/drprofile/`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drprofile/README.md) DynamoRIO client in a single in-process pass:
- Total instructions, instruction mix by category & mnemonic-merged opcode
- Unique virtual regions for **code**, **data**, and **union** at `4 KB` (`VA >> 12`), `32 KB` (`VA >> 15`), `2 MB` (`VA >> 21`), `1 GB` (`VA >> 30`), and `VMA`
- Per-VMA profiles (`[VMA PROFILE]`, `[VMA CODE AND DATA BREAKDOWN]`, `[VMA TOP-K DATA CONCENTRATION]` for $K=1,2,4,8,16,32,64$) with creation/deletion/address-reuse tracking
- Active VMA working-set statistics (`avg`, `median`, `P95`, `P99`, `max`) across configurable instruction windows (default `100,000` instructions)
- Aggregate CSV export (`--csv`, default `profile_results/aggregate_summary.csv`) for offline analysis

- [`scripts/build_profiler.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/scripts/build_profiler.sh) — Builds `build/clients/lib64/release/libdrprofile.so` and `build/tools/drprofile.drrun64`.
- [`scripts/run_profiler.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/scripts/run_profiler.sh) — Profiles named benchmarks (`--app hello,btree,gups,hashjoin,xsbench,all`, `--mode smoke|large`) or any custom command after `--`, supporting `--window-instrs`, `--csv`, `--no-mem`, `--outdir`, and `--summary-only`.

```bash
# Build the drprofile instrumentation client:
./scripts/build_profiler.sh

# Profile benchmarks in smoke mode (writes reports + profile_results/aggregate_summary.csv):
./scripts/run_profiler.sh --app hello,btree,xsbench --mode smoke

# Profile with custom window size or arbitrary command:
./scripts/run_profiler.sh --app btree --mode smoke --window-instrs 50000
./scripts/run_profiler.sh --no-mem --name btree_nomem -- ./apps/BTree 1000 100

# Re-display summary table from saved profile reports:
./scripts/run_profiler.sh --summary-only
```
