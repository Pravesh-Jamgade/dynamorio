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
./build.sh -c configs/sector.ini --name sector_v2 --preset 2B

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
| `-s`, `--set <k=v,...>` | Override INI config value(s) non-destructively via a generated overlay INI in `configs/generated/` (accepts `section.key=val` or unambiguous bare keys like `sector_size=4`, `page_fault_penalty=0`, `l3_size=16MB`). Repeatable. | None |
| `--name <sim_name>` | Custom distinct simulator name (single config only) | `sim_<config_stem>[_<overrides>]` |
| `--no-rebuild` | Reuse existing compiled binaries when only changing config / `--set` overrides | Disabled |
| `--no-jobs` | Build the distinct simulator(s) without generating a jobfile | Disabled |
| `--no-standalone` | Skip building standalone `bin/<sim_name>` (build `drrun` tool only) | Disabled |
| `-p`, `--preset <name>` | Forwarded to `generate_jobs.sh`: `smoke`, `500M`, `1B`, `2B`, `5B`, `10B`, `20B`, `30B` | `smoke` |
| `-a`, `--apps <list>` | Forwarded to `generate_jobs.sh`: `hello,btree,gups,hashjoin,xsbench,all` | Preset default |
| `-o`, `--out <path>` | Output jobfile path | `jobs/jobfile_<sim_name>.txt` (single) / `jobs/jobfile.txt` (multi) |
| `--sim-refs`, `--exit-after`, `--heartbeat`, `--gups-mem`, `--fast-timing`, `--roi`, `--no-roi`, `--roi-funcs`, `--roi-mode`, `--smt-apps`, `--smt-traces`, `--smt-quantum`, `--max-instrs`, `--extra-dr-args` | Forwarded directly to `generate_jobs.sh` | Preset default (ROI ON) |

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

# Override config values from CLI without editing configs/sector.ini (writes configs/generated/sector4_pf0.ini):
./build.sh -c configs/sector.ini --set sector_size=4 --set page_fault_penalty=0 --set l3.size=16MB --name sector4_pf0 --no-rebuild

# Build custom-named 'exp_fast' with 2B preset and fast analytical timing:
./build.sh -c configs/base_server.ini --name exp_fast --preset 2B --fast-timing

# Build all configs/*.ini and generate a combined 500M-ref jobfile:
./build.sh -c all --preset 500M --out jobs/jobfile_500m.txt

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
| `-p`, `--preset <name>` | Scale preset (case-insensitive): `smoke`, `500M`, `1B`, `2B`, `5B`, `10B`, `20B`, `30B` | `smoke` |
| `-a`, `--apps <list>` | Comma-separated apps: `hello,btree,gups,hashjoin,xsbench,all` | Preset default |
| `-o`, `--out <path>` | Output jobfile path | `jobs/jobfile.txt` |
| `--results-dir <dir>` | Directory prefix for `-stats_file` paths | `results` |
| `--sim-refs <N>` | Override `-sim_refs` limit (`0` = unlimited) | Preset default |
| `--exit-after <N>` | Override `-exit_after_tracing` limit (`0` = disabled) | Preset default |
| `--heartbeat <N>` | Override `-heartbeat_interval` | Preset default |
| `--gups-mem <GB>` | Override GUPS table size in GB (`0` = 256 MB) | Preset default |
| `--fast-timing` | Append `-fast_timing` to generated commands | Disabled |
| `--roi` / `--no-roi` | Enable/disable verified per-app CLI symbol ROI interception (`-record_function` + `-roi_mode`). When ROI is ON, `-exit_after_tracing` is omitted by default so pre-ROI setup is not truncated; `-sim_refs` cleanly stops simulation and terminates the app after exact ROI refs. | Enabled (`--roi`) |
| `--roi-funcs "<spec>"` | Override `-record_function` symbol list (e.g. `"insert\|3&find_leaf\|3"`) | Per-app default |
| `--roi-mode <func\|after_func>` | Override `-roi_mode` when using `--roi-funcs` | Per-app default (`func` on override) |
| `--smt-apps "<mix1>,<mix2>"` | Live multi-programmed SMT app mixes joined with `+` (e.g. `btree+xsbench`) | None |
| `--smt-traces "<t1+t2>,..."` | Offline ChampSim SMT trace mixes joined with `+` | None |
| `--smt-quantum <N>` | Instructions per program per SMT round-robin turn | `4` |
| `--max-instrs <N>` | Total instruction budget for `--smt-traces` (`0` = all) | `1000000` |
| `--extra-dr-args "<args>"` | Extra `drrun` flags appended before `--` | None |
| `--append` | Append jobs to existing output file instead of overwriting | Disabled |
| `--list` | Show available configs, built simulators, benchmarks, and presets | — |

### Default Per-App CLI ROI Interception (`--roi`, Enabled by Default)
| App | `-record_function` | `-roi_mode` | Scope |
| :--- | :--- | :--- | :--- |
| `hello` | `main\|0` | `func` | Inside `main()` (skips CRT/ld startup) |
| `btree` | `next\|0` | `after_func` | Random lookup loop after tree construction finishes |
| `gups` | `HPCC_starts\|1` | `after_func` | Random-update loop after `Table[i]=i` initialization |
| `hashjoin` | `verify\|3` | `func` | Hash-table probe phase (skips CSV parsing & build) |
| `xsbench` | `calculate_macro_xs\|0` | `func` | Macroscopic cross-section lookup kernel (skips grid build) |

### Workload Presets
| Preset | Default Apps | `-sim_refs` | `-exit_after_tracing` (`--no-roi` only) | Heartbeat |
| :--- | :--- | :--- | :--- | :--- |
| `smoke` | `hello, btree, gups, hashjoin, xsbench` | unlimited (`gups`: 5M) | disabled | 1M |
| `500M` | `btree, gups, hashjoin, xsbench` | 500M | 500M | 25M |
| `1B` | `btree, gups, hashjoin, xsbench` | 1B | 1B | 50M |
| `2B` | `btree, gups, hashjoin, xsbench` | 2B | 2B | 50M |
| `5B` | `btree, gups, hashjoin, xsbench` | 5B | 5B | 100M |
| `10B` | `btree, gups, hashjoin, xsbench` | 10B | 10B | 100M |
| `20B` | `btree, gups, hashjoin, xsbench` | 20B | 20B | 250M |
| `30B` | `btree, gups, hashjoin, xsbench` | 30B | 30B | 250M |

### Examples
```bash
# List available configs, built simulator tools, apps, and presets:
./generate_jobs.sh --list

# Generate a smoke jobfile across all configs in configs/*.ini (ROI enabled by default):
./generate_jobs.sh --preset smoke

# Generate a 10B-ref ROI comparison between base and sector on BTree and GUPS:
./generate_jobs.sh -c base,sector -a btree,gups -p 10B -o jobs/compare_10b.txt

# Override ROI symbols (e.g. include both BTree build + lookup, or HashJoin full probe loop):
./generate_jobs.sh -c sector -a btree -p 500M --roi-funcs "insert|3&find_leaf|3" --roi-mode func -o jobs/btree_full.txt
./generate_jobs.sh -c sector -a hashjoin -p 500M --roi-funcs "init_array|2" --roi-mode after_func -o jobs/hj_probe.txt

# Disable ROI (simulate full program from process entry with -exit_after_tracing):
./generate_jobs.sh -c base,sector -p 500M --no-roi -o jobs/full_500m.txt

# Generate jobs for a custom-named simulator with a 64 GB GUPS table at 500M refs:
./generate_jobs.sh -c configs/base_server.ini -t exp_fast -a gups -p 500M --gups-mem 64 -o jobs/gups_64gb.txt

# Verify ROI counters after running:
grep -E "^(roi_|ipc,|L2TLB misses,|VMA stlb misses)" results/stats_*.log
```

> For a full explanation of how each benchmark's ROI symbol was disassembly-verified, how `-record_function` / `-roi_mode` / `-sim_refs` interact across the tracer, simulator, and launcher, and direct `drrun` commands per app, see [`docs/benchmarks_and_roi.md` (Section 5, Method 4)](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/benchmarks_and_roi.md#L399-L530).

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

## 6. Running Offline ChampSim & CloudSuite Traces (`bin/sim_*` / `bin/run_cpu_sim`)

In addition to live `drrun` instrumentation, every config-driven build (`./build.sh -c <config.ini>`) and standalone build (`./build.sh sim`) produces a standalone trace simulator binary (`bin/sim_<config>` and `bin/run_cpu_sim`) that directly replays compressed or raw **ChampSim** and **CloudSuite** binary traces without DynamoRIO runtime overhead.

### Supported Formats
- **Standard 64-byte ChampSim** (`.trace`, `.gz`, `.xz`): 2 stores, 4 loads per instruction (e.g., DPC-3, Google Datacenter, GAPBS `bc`/`bfs`/`cc`/`sssp`, `llama2.c`).
- **CloudSuite 96-byte ChampSim** (`.trace`, `.gz`, `.xz`): 4 stores, 4 loads, ASID (e.g., `nutch_phase0_core1.trace.xz`).
- Format is auto-detected by default (`--format auto`) or forced via `--format standard`, `--format cloudsuite`, or `--is_cloudsuite`.

### Common Flags
| Flag | Description | Default |
| :--- | :--- | :--- |
| `--config`, `-c <file.ini>` | Load O3 CPU, cache, MMU, and L2 TLB sector config from INI file | Built-in defaults |
| `--trace <path>` | Path to ChampSim trace (`.trace`, `.gz`, `.xz`) | Required |
| `--format <fmt>` | `auto`, `standard` (`default`/`64`), or `cloudsuite` (`cs`/`96`) | `auto` |
| `--is_cloudsuite` | Shortcut to force CloudSuite 96-byte layout | Off |
| `--max_instrs <N>` | Stop after `N` instructions (`0` = replay entire trace) | `1000000` |
| `--stats_file <path>` | Destination CSV statistics log | `stats.log` |
| `--print_interval <N>` | Heartbeat progress interval in instructions | `100000` |

### Examples
```bash
# Baseline (sector=1) on a standard 64-byte ChampSim .gz trace (1M instructions):
./bin/sim_base \
  --config configs/base.ini \
  --trace /media/pravesh/Storage/ALL_TRACES/bc-0.trace.gz \
  --max_instrs 1000000 \
  --stats_file results/stats_bc0_sim_base.log

# Sectored L2 TLB (sector=8) on the same trace:
./bin/sim_sector \
  --config configs/sector.ini \
  --trace /media/pravesh/Storage/ALL_TRACES/bc-0.trace.gz \
  --max_instrs 1000000 \
  --stats_file results/stats_bc0_sim_sector.log

# CloudSuite 96-byte .xz trace (entire trace with --max_instrs 0):
./bin/sim_sector \
  --config configs/sector.ini \
  --trace /media/pravesh/Storage/ALL_TRACES/nutch_phase0_core1.trace.xz \
  --format cloudsuite \
  --max_instrs 1000000 \
  --stats_file results/stats_nutch_sim_sector.log
```

> **Note on `[VMA_MMU_STATS]` for ChampSim Traces**: ChampSim binary traces contain instruction and load/store virtual addresses only — they do not carry Linux `/proc/<pid>/maps` VMA tables or `mmap`/`munmap` events. Accordingly, `run_cpu_sim` disables host `/proc/<pid>/maps` probing and groups data accesses into deterministic **1 GB aligned synthetic segments** (`vma_type = synthetic`, `path = [synthetic-1GB]`), while all STLB miss and leaf-PTE counters (`data_accesses`, `unique_vpn`, `stlb_misses`, `leaf_pte_l1d/l2/llc/dram`, `compulsory_dram`, `noncompulsory_dram`) are tracked identically to online runs. See [`docs/metrics_reference.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/metrics_reference.md#14-o3-cpu--mmu-simulator-per-vma-translation-metrics-vma_mmu_stats).

### Multi-Programmed Single-Core SMT (Both Trace-Based & Live Application-Based)

Both offline ChampSim traces and live DynamoRIO applications can run as **multi-programmed SMT workloads sharing a single core** (`num_cores = 1`), contending simultaneously for the shared ROB, LQ, SQ, BTB, L1I/L1D/L2/LLC caches (physically tagged via MMU/TLB translation to avoid false VA aliasing), MSHRs, ITLB/DTLB/L2 TLB (PID-tagged), and PTW/PWC, while preserving per-thread register scoreboards, per-TID branch tracking, PID-isolated LSQ forwarding, and TID-scoped squashes:

```bash
# 1. Trace-based SMT (direct): 2+ ChampSim traces interleaved every 4 instructions on 1 core
./bin/sim_sector --config configs/sector.ini \
  --trace /media/pravesh/Storage/ALL_TRACES/bc-0.trace.gz \
  --trace /media/pravesh/Storage/ALL_TRACES/bfs-10.trace.gz \
  --smt_quantum 4 --max_instrs 1000000 \
  --stats_file results/stats_smt_bc_bfs_sector.log

# 2. Live application-based SMT (direct via drrun with -smt_quantum 4)
./build/bin64/drrun -t sim_sector -simulator_type cpu -cpu_config configs/sector.ini \
  -smt_quantum 4 -stats_file results/stats_smt_btree_xsbench_sector.log \
  -- /bin/sh -c "./apps/BTree 1000 100 & ./apps/XSBench -s small -g 100 -p 100 -l 100 & wait"

# 3. Generate & run batch SMT jobfiles (both trace-based and app-based) via the 3-script workflow:
./generate_jobs.sh -c base,sector --smt-apps "btree+xsbench,btree+gups" -p smoke --smt-quantum 4 -o jobs/smt_apps.txt
./generate_jobs.sh -c base,sector --smt-traces "/media/pravesh/Storage/ALL_TRACES/bc-0.trace.gz+/media/pravesh/Storage/ALL_TRACES/bfs-10.trace.gz" --smt-quantum 4 --max-instrs 1000000 -o jobs/smt_traces.txt
./run_jobs.sh --file jobs/smt_apps.txt -n 4
```

Every stats log emits `[SMT_PER_PROGRAM_STATS]` detailing each program's share of the shared core's ROB, LQ, SQ, caches, MSHRs, TLBs, and PTW walks (plus per-PID `[VMA_MMU_STATS]`). See [`docs/metrics_reference.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/metrics_reference.md#15-o3-cpu--mmu-simulator-smt-per-program-resource-sharing-metrics-smt_per_program_stats).

---

## 7. Output Files & Results Structure

| File Pattern | Description |
| :--- | :--- |
| `results/console_lineXX.log` | Complete stdout/stderr log and timing summary for job #XX in the jobfile. |
| `results/stats_<preset>_<app>_<sim>.log` | Machine-readable CSV statistics (config header, git commit ID, IPC, cache hit/miss rates, ROB/LSQ stats, L2 TLB sector stats, PTW cache breakdown, `[VMA_MMU_STATS]`, completion time, duration). |

---

## 8. Workload Instrumentation Profiler (Separate Scripts)

For fast VMA-aware workload characterization **without running the O3 CPU simulator or generating offline traces**, two separate instrumentation scripts drive the lightweight [`drprofile`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/profiler.md) DynamoRIO client in a single in-process pass:
- Total instructions, instruction mix by category & mnemonic-merged opcode
- Unique virtual regions for **code**, **data**, and **union** at `4 KB` (`VA >> 12`), `32 KB` (`VA >> 15`), `2 MB` (`VA >> 21`), `1 GB` (`VA >> 30`), and `VMA`
- Per-VMA profiles (`[VMA PROFILE]`, `[VMA CODE AND DATA BREAKDOWN]`, `[VMA TOP-K DATA CONCENTRATION]` for $K=1,2,4,8,16,32,64$) with creation/deletion/address-reuse tracking
- Active VMA working-set statistics (`avg`, `median`, `P95`, `P99`, `max`) across configurable instruction windows (default `100,000` instructions)
- Analytical fully-associative LRU VMA buffer sweep (`[VMA BUFFER LRU SWEEP]`) across capacities `1, 2, 4, 8, 16` (hits, misses, hit rate %, miss rate %, MPKI)
- Aggregate CSV export (`--csv`, default `profile_results/aggregate_summary.csv`) for offline analysis
- Full metric definitions, formulas, collection mechanics, and rationale: [`docs/metrics_reference.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/metrics_reference.md)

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
