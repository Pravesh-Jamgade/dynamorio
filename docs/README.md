# Documentation Index

All project documentation for the DynamoRIO Out-of-Order CPU / MMU Simulator, Benchmark ROI Workflow, and `drprofile` VMA Instrumentation Profiler is maintained in this `docs/` directory.

## Guides

| Document | Contents |
| :--- | :--- |
| **[`workflow.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/workflow.md)** | 3-script simulator workflow (`build.sh`, `generate_jobs.sh`, `run_jobs.sh`), CLI `--set` config overrides, `500M`–`30B` presets, offline ChampSim/CloudSuite traces, and single-core SMT multi-programmed execution. |
| **[`benchmarks_and_roi.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/benchmarks_and_roi.md)** | Benchmark applications (`hello`, `BTree`, `gups`, `hashjoin`, `XSBench`), verified per-app CLI symbol ROI interception (`-record_function` + `-roi_mode`), and direct `drrun` cookbook. |
| **[`metrics_reference.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/metrics_reference.md)** | Complete reference for every counter emitted by `drprofile` and `cpu_simulator_t`: multi-granularity pages, VMA profiles, active VMA working sets, LRU VMA buffer sweep, `[VMA_MMU_STATS]`, `[SMT_PER_PROGRAM_STATS]`, and `roi_*` gating metrics. |
| **[`profiler.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/profiler.md)** | Fast trace-free VMA & page characterization via `clients/drprofile` (`scripts/build_profiler.sh` & `scripts/run_profiler.sh`). |
| **[`architecture.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/architecture.md)** | End-to-end simulator architecture, DynamoRIO `drcachesim` integration, INI schema, and subsystem layout. |
| **[`cpu_simulator.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/cpu_simulator.md)** | Out-of-Order CPU core (`ROB`, `LSQ`, `BTB`/BP, wrong-path speculation), 3-level cache hierarchy & MSHRs, and standalone `run_cpu_sim` / `sim_*` trace runner. |
| **[`mmu_simulator.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/mmu_simulator.md)** | 4-level x86-64 radix page table, Page Table Walker (`PTW`), Page Walk Cache (`PWC`), sectored L2 TLB, huge pages (`4KB`/`2MB`/`1GB`), and coupled PTW-to-data-cache modeling. |

## Quick Start

```bash
# 1. Build distinct simulators from INI configs and generate 500M-ref ROI jobs:
./build.sh -c configs/base.ini,configs/sector.ini -p 500M -o jobs/roi_500m.txt

# 2. Run jobs concurrently and view the summary table:
./scripts/run_jobs.sh --file jobs/roi_500m.txt -n 4 --outdir results_500m

# 3. Run unit tests:
./build.sh test

# 4. Run trace-free VMA/page profiler (no CPU simulation):
./scripts/run_profiler.sh --preset smoke --all
```
