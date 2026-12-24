# `drprofile`: Fast Single-Pass DynamoRIO VMA-Aware Workload Profiler

`drprofile` is a lightweight in-process DynamoRIO instrumentation client ([`clients/drprofile/drprofile.cpp`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drprofile/drprofile.cpp)) for VMA-aware address translation research. It collects multi-granularity virtual working sets, per-VMA profiles, and windowed active VMA counts **without running the O3 CPU/cache simulator, without an IPC pipe, and without generating offline traces**.

> For complete field-by-field definitions, exact formulas, collection mechanics, and architectural rationale for every metric, see [`METRICS_REFERENCE.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drprofile/METRICS_REFERENCE.md).

---

## 1. Metrics Collected (Single Pass)

| Category | Metrics Reported | Implementation |
| :--- | :--- | :--- |
| **Instruction Counts & Mix** | `total_instructions`, `total_bb_executions`, `unique_bbs_executed`, `avg_bb_size`, 12 mutually-exclusive categories, mnemonic-merged Top-$N$ opcodes | One 64-bit inline counter per basic block; emulation-aware (`drmgr_is_emulation_start`/`end`) for `rep` string & scatter/gather ops |
| **Memory References** | `total_references`, `total_data_references`, `data_loads`, `data_stores`, `bytes_read`, `bytes_written` | Per-thread 64 KB `drx_buf` trace buffer (4,096 × 16 B entries) flushed in-process |
| **Multi-Granularity Regions** | Separate **code**, **data**, and **union** unique counts at `4 KB` (`VA >> 12`), `32 KB` (`VA >> 15`), `2 MB` (`VA >> 21`), `1 GB` (`VA >> 30`), and `VMA` (range lookup), plus global Top-K data shares ($K \in \{1,2,4,8,16,32,64\}$) | Tracked at 4 KB on the hot path; `32 KB`, `2 MB`, and `1 GB` folded exactly at exit |
| **Per-VMA Profiles (`VMAProfile`)** | `[VMA PROFILE]` (VMA ID, type, size KB, data refs, share, unique 4K/32K/2M, Top-$K$ 32 KB & 2 MB shares), `[VMA CODE AND DATA BREAKDOWN]` (start/end VA, alive flag, instr/read/write refs, separate code/data/union 4K/32K/2M, path), and `[VMA TOP-K DATA CONCENTRATION]` ($K \in \{1,2,4,8,16,32,64\}$ at 4 KB, 32 KB, 2 MB) | Monotonic `vma_id` lifecycle tracking via `/proc/self/maps` reconciliation on `mmap`/`munmap`/`mremap`/`brk`/`mprotect`; per-thread 4-slot MRU VMA cache + single hot-path hash lookup |
| **Active VMA Working Set** | Execution divided into configurable windows (`-window_instrs`, default `100,000`): total/complete windows, active data VMA `min`, `avg`, `median`, `P95`, `P99`, `max`, and bucket histogram (`0, 1, 2, 3, 4, 5-8, 9-16, >16`) | Per-BB live instruction counter + O(1) epoch-stamped active VMA set per buffer flush |
| **Analytical LRU VMA Buffer** | `[VMA BUFFER LRU SWEEP]`: hits, misses, hit rate %, miss rate %, and MPKI across fully-associative LRU capacities $C \in \{1, 2, 4, 8, 16\}$ | Per-thread depth-16 Mattson LRU stack (evaluates all 5 capacities simultaneously with 1-compare MRU fast path) |
| **VMA Lifecycle & Unmatched** | `vma_creations`, `vma_deletions`, `vma_resizes`, `vma_perm_changes`, `vma_address_reuses`, `vma_lazy_refreshes`, `vma_unmatched_{data,read,write,instr}_refs`, `vma_dr_internal_{data,instr}_refs`, and mapping syscall counts | Pre-syscall thread buffer flush before VMA mutations; DynamoRIO/client mappings excluded via `dr_memory_is_dr_internal` / `dr_memory_is_in_client` |
| **Aggregate CSV Export** | Single-row-per-run flat CSV (`-csv <path>`) with all aggregate counts, multi-granularity working sets, VMA lifecycle stats, active VMA window percentiles, and Top-K shares | Appends cleanly with auto-header creation for offline pandas/R/matplotlib analysis |

---

## 2. Building & Running (Separate Scripts)

The instrumentation workflow is kept **separate** from the simulator scripts (`build.sh`, `generate_jobs.sh`, `run_jobs.sh`):

```bash
# 1. Build libdrprofile.so and build/tools/drprofile.drrun64:
./scripts/build_profiler.sh

# 2. Profile built-in benchmarks (generates per-workload reports + aggregate_summary.csv):
./scripts/run_profiler.sh --app hello,btree,xsbench --mode smoke

# 3. Profile with custom instruction window size:
./scripts/run_profiler.sh --app btree --mode smoke --window-instrs 50000

# 4. Profile any custom command:
./scripts/run_profiler.sh --name my_btree -- ./apps/BTree 100000 10000

# 5. Ultra-fast instruction-mix + code VMA mode (skips per-reference data tracking):
./scripts/run_profiler.sh --no-mem --name btree_nomem -- ./apps/BTree 1000 100

# 6. Print summary table from existing reports:
./scripts/run_profiler.sh --summary-only --outdir profile_results
```

### Direct `drrun` Invocation
```bash
./build/bin64/drrun -t drprofile \
  -output profile_results/my_report.log \
  -csv profile_results/aggregate_summary.csv \
  -label my_run \
  -window_instrs 100000 \
  -top_pages 20 \
  -top_opcodes 25 \
  -- ./apps/BTree 10000 1000
```

### Client Options (`-t drprofile`)
| Flag | Description | Default |
| :--- | :--- | :--- |
| `-output <path>` | Write structured report to file (empty = stdout) | `""` (stdout) |
| `-csv <path>` | Append one aggregate summary row to CSV file (creates header if new) | `""` (disabled) |
| `-label <name>` | Workload label written to the first column of `-csv` | `"workload"` |
| `-window_instrs <N>` | Window size in dynamic instructions for active VMA working-set stats (`0` = disable) | `100000` |
| `-top_pages <N>` | Number of top hot 4 KB / 2 MB pages to display | `20` |
| `-top_opcodes <N>` | Number of top opcodes to display (`0` = all) | `25` |
| `-no_mem` | Skip per-reference data address tracking (BB instruction mix + code VMAs + VMA lifecycle only) | `false` |
