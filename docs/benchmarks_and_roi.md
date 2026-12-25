# Benchmark Applications & DynamoRIO Simulation Guide

This directory contains benchmark workloads for architectural evaluation, stressing the Out-of-Order (O3) CPU pipeline, Multi-Level Cache Hierarchy (L1D, L2, shared LLC), and the Hardware Memory Management Unit (MMU) / Page Table Walker (PTW).

---

## 1. Quick Compilation (`build.sh apps`)

Use [`build.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/build.sh) to compile all benchmark suites for the target host architecture:

```bash
# Compile natively for x86-64 (using host gcc):
./build.sh apps x86

# Clean all compiled binaries and temporary object files:
./build.sh apps clean
```

Executable binaries are generated at the root of [`apps/`](file:///media/pravesh/Storage/code/dyn/dynamorio/apps/):
* [`apps/hello`](file:///media/pravesh/Storage/code/dyn/dynamorio/apps/hello): Baseline sanity check application.
* [`apps/BTree`](file:///media/pravesh/Storage/code/dyn/dynamorio/apps/BTree): B+ Tree index lookup and traversal benchmark.
* [`apps/gups`](file:///media/pravesh/Storage/code/dyn/dynamorio/apps/gups): Giga Updates Per Second memory and TLB stressor.
* [`apps/hashjoin/query10`](file:///media/pravesh/Storage/code/dyn/dynamorio/apps/hashjoin/query10): TPC-H Query 10 hash join relational engine.
* [`apps/XSBench`](file:///media/pravesh/Storage/code/dyn/dynamorio/apps/XSBench): Monte Carlo neutron cross-section computational kernel.

---

## 2. Building Simulators & Running Benchmark Jobs

Benchmark execution is driven by three root-level scripts (see [`docs/workflow.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/workflow.md) for full details):

1. [`build.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/build.sh) — Builds a distinct named simulator for a given INI configuration (`configs/base.ini`, `configs/base_server.ini`, `configs/sector.ini`) with optional CLI `--set key=value` overrides and automatically generates its jobfile.
2. [`generate_jobs.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/generate_jobs.sh) — Generates or customizes jobfiles in `jobs/` across reference-count presets (`smoke`, `500M`, `1B`, `2B`, `5B`, `10B`, `20B`, `30B`), single-app or multi-programmed SMT mixes (`--smt-apps`, `--smt-traces`), and configs.
3. [`run_jobs.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/run_jobs.sh) — Executes any jobfile concurrently with `-n <workers>`, isolated IPC pipes, per-job console logs, and a comparative stats summary table.

```bash
# Build a distinct simulator for configs/base_server.ini and generate its smoke jobfile:
./build.sh -c configs/base_server.ini --preset smoke

# Override INI parameters from CLI without editing configs/sector.ini (e.g. 1B-ref preset):
./build.sh -c configs/sector.ini --set sector_size=4 --set page_fault_penalty=0 --name sector4_pf0 --preset 1B --no-rebuild

# Generate live single-core SMT multi-programmed app jobs:
./generate_jobs.sh -c base,sector --smt-apps "btree+xsbench" -p smoke --smt-quantum 4 -o jobs/smt_apps.txt

# Run generated jobs concurrently:
./run_jobs.sh --file jobs/jobfile_sim_base_server.txt -n 4
```

### Reference-Count Presets (`-p` / `--preset`)
| Preset | Default Apps | `-sim_refs` & `-exit_after_tracing` | Heartbeat | GUPS Memory |
| :--- | :--- | ---: | ---: | ---: |
| `smoke` | `hello, btree, gups, hashjoin, xsbench` | unlimited (`gups`: 5M) | `1M` | 256 MB |
| `500M` | `btree, gups, hashjoin, xsbench` | `500M` | `25M` | 128 GB |
| `1B` | `btree, gups, hashjoin, xsbench` | `1B` | `50M` | 128 GB |
| `2B` | `btree, gups, hashjoin, xsbench` | `2B` | `50M` | 128 GB |
| `5B` | `btree, gups, hashjoin, xsbench` | `5B` | `100M` | 128 GB |
| `10B` | `btree, gups, hashjoin, xsbench` | `10B` | `100M` | 128 GB |
| `20B` | `btree, gups, hashjoin, xsbench` | `20B` | `250M` | 128 GB |
| `30B` | `btree, gups, hashjoin, xsbench` | `30B` | `250M` | 128 GB |

---

## 3. Detailed Per-Application Execution Guide

### 3.1. Hello (`apps/hello`)
* **Description**: Minimal C program used to verify simulator initialization, dynamic linker loading, dynamic instruction execution, and stats emission.
* **Standalone Native**:
  ```bash
  ./apps/hello
  ```
* **Under DynamoRIO O3 Simulator (Direct)**:
  ```bash
  ./build/bin64/drrun -t sim_base_server -simulator_type cpu -cpu_config configs/base_server.ini -stats_file results/stats_hello.log -- ./apps/hello
  ```
* **Via Job Scripts**:
  ```bash
  ./generate_jobs.sh -c base_server -a hello -p smoke -o jobs/hello.txt
  ./run_jobs.sh --file jobs/hello.txt
  ```

---

### 3.2. BTree (`apps/BTree`)
* **Description**: Evaluates pointer-chasing memory access patterns and TLB/Cache behavior during B+ Tree traversals and insertions.
* **Arguments**:
  * Positional: `./apps/BTree [num_elements] [num_lookups] [payload_bytes]`
  * Named flags: `./apps/BTree [-e elems] [-l lookups] [-p payload_bytes] [-m mem_gb]`
  * Environment variables: `BTREE_MEM_GB`, `BTREE_ELEMENTS`, `BTREE_LOOKUPS`, `BTREE_PAYLOAD_SIZE`
* **Modes**:
  * **Smoke Test**: `1000` elements, `100` lookups, `16`B payload (instantaneous).
  * **Large Server Test (512 GB RAM)**:
    * **64 GB**: `./apps/BTree 200000000 200000000 256` or `./apps/BTree -m 64` (~60 GB footprint, ~8B refs).
    * **128 GB**: `./apps/BTree 250000000 500000000 512` or `./apps/BTree -m 128` (~143 GB footprint, ~20B refs).
    * **256 GB**: `./apps/BTree 500000000 2000000000 512` or `./apps/BTree -m 256` (~286 GB footprint, ~80B refs).
* **Standalone Native**:
  ```bash
  # Smoke:
  ./apps/BTree 1000 100

  # Server 64 GB:
  ./apps/BTree 200000000 200000000 256

  # Target 128 GB RAM directly:
  ./apps/BTree -m 128
  ```
* **Under DynamoRIO O3 Simulator (Direct)**:
  ```bash
  # Smoke run:
  ./build/bin64/drrun -t sim_base_server -simulator_type cpu -cpu_config configs/base_server.ini -stats_file results/stats_btree_smoke.log -- ./apps/BTree 1000 100

  # Large Server run with 50M heartbeat:
  ./build/bin64/drrun -t sim_base_server -simulator_type cpu -cpu_config configs/base_server.ini -heartbeat_interval 50000000 -stats_file results/stats_btree_large.log -- ./apps/BTree 200000000 200000000 256
  ```
* **Via Job Scripts**:
  ```bash
  # Smoke run:
  ./generate_jobs.sh -c base_server -a btree -p smoke -o jobs/btree_smoke.txt
  ./run_jobs.sh --file jobs/btree_smoke.txt

  # 1B-ref server run (exits cleanly at 1B refs):
  ./generate_jobs.sh -c base_server -a btree -p 1B -o jobs/btree_1b.txt
  ./run_jobs.sh --file jobs/btree_1b.txt
  ```

---

### 3.3. GUPS (`apps/gups`)
* **Description**: Giga Updates Per Second. Performs uniform pseudo-random 64-bit read-modify-write updates across a massive memory table, causing almost 100% TLB and Last-Level Cache misses to heavily exercise the hardware page table walker.
* **Arguments**: `./apps/gups <memory_in_GB>`
  * `0`: Quick smoke test (allocates 256 MB table).
  * `1`: 1 GB table (suitable for typical developer machines with 16GB RAM).
  * `64`: **64 GB table** (recommended for production servers with 512GB RAM).
* **Standalone Native**:
  ```bash
  # Smoke test (256 MB):
  ./apps/gups 0

  # Large test (1 GB for workstations, 64 GB for servers):
  ./apps/gups 1
  ./apps/gups 64
  ```
* **Under DynamoRIO O3 Simulator (Direct)**:
  ```bash
  # 256 MB smoke run:
  ./build/bin64/drrun -t sim_base_server -simulator_type cpu -cpu_config configs/base_server.ini -stats_file results/stats_gups_smoke.log -- ./apps/gups 0

  # 64 GB server run (optionally bounded to 50M references):
  ./build/bin64/drrun -t sim_base_server -simulator_type cpu -cpu_config configs/base_server.ini -sim_refs 50000000 -heartbeat_interval 5000000 -stats_file results/stats_gups_64gb.log -- ./apps/gups 64
  ```
* **Via Job Scripts**:
  ```bash
  # Smoke run:
  ./generate_jobs.sh -c base_server -a gups -p smoke -o jobs/gups_smoke.txt
  ./run_jobs.sh --file jobs/gups_smoke.txt

  # Server 64 GB run bounded to 500M references:
  ./generate_jobs.sh -c base_server -a gups -p 500M --gups-mem 64 -o jobs/gups_64gb_500m.txt
  ./run_jobs.sh --file jobs/gups_64gb_500m.txt
  ```

---

### 3.4. HashJoin (`apps/hashjoin/query10`)
* **Description**: Database relational hash join kernel (TPC-H Query 10). Builds an in-memory hash table on `customer.tbl` and probes it with streamed records from `orders.tbl`.
* **Prerequisites**: Dataset files in `apps/hashjoin/tpch-dbgen-master/` (managed via `./build.sh dataset`, and checked automatically by `run_jobs.sh`).
* **Arguments**:
  ```bash
  ./apps/hashjoin/query10 <hash_algo> <small_tbl> <small_rows> <large_tbl> <large_rows> <hash_table_size> <run_id>
  ```
* **Modes**:
  * **Smoke Test**: 150 customer rows, 1,500 order rows, hash table size 17.
  * **Large Test**: 1,500 customer rows, 15,000 order rows, hash table size 16,381.
* **Standalone Native**:
  ```bash
  # Smoke:
  ./apps/hashjoin/query10 murmur3 apps/hashjoin/tpch-dbgen-master/customer.tbl 150 apps/hashjoin/tpch-dbgen-master/orders.tbl 1500 17 1

  # Large:
  ./apps/hashjoin/query10 murmur3 apps/hashjoin/tpch-dbgen-master/customer.tbl 1500 apps/hashjoin/tpch-dbgen-master/orders.tbl 15000 16381 1
  ```
* **Under DynamoRIO O3 Simulator (Direct)**:
  ```bash
  # Smoke run:
  ./build/bin64/drrun -t sim_base_server -simulator_type cpu -cpu_config configs/base_server.ini -stats_file results/stats_hashjoin_smoke.log -- ./apps/hashjoin/query10 murmur3 apps/hashjoin/tpch-dbgen-master/customer.tbl 150 apps/hashjoin/tpch-dbgen-master/orders.tbl 1500 17 1
  ```
* **Via Job Scripts**:
  ```bash
  # Smoke run:
  ./generate_jobs.sh -c base_server -a hashjoin -p smoke -o jobs/hashjoin_smoke.txt
  ./run_jobs.sh --file jobs/hashjoin_smoke.txt

  # 500M-ref server run:
  ./generate_jobs.sh -c base_server -a hashjoin -p 500M -o jobs/hashjoin_500m.txt
  ./run_jobs.sh --file jobs/hashjoin_500m.txt
  ```

---

### 3.5. XSBench (`apps/XSBench`)
* **Description**: Monte Carlo neutron transport macroscopic cross-section lookup loop. Involves random memory accesses into a large energy grid data structure, stressing memory bandwidth and TLB caches.
* **Arguments**: `./apps/XSBench -s <size> -g <gridpoints> -p <particles> -l <lookups>`
* **Modes**:
  * **Smoke Test**: `-s small -g 100 -p 100 -l 100`
  * **Large Test**: `-s large -g 1000 -p 1000 -l 10000`
* **Standalone Native**:
  ```bash
  # Smoke:
  ./apps/XSBench -s small -g 100 -p 100 -l 100

  # Large:
  ./apps/XSBench -s large -g 1000 -p 1000 -l 10000
  ```
* **Under DynamoRIO O3 Simulator (Direct)**:
  ```bash
  # Smoke run:
  ./build/bin64/drrun -t sim_base_server -simulator_type cpu -cpu_config configs/base_server.ini -stats_file results/stats_xsbench_smoke.log -- ./apps/XSBench -s small -g 100 -p 100 -l 100
  ```
* **Via Job Scripts**:
  ```bash
  # Smoke run:
  ./generate_jobs.sh -c base_server -a xsbench -p smoke -o jobs/xsbench_smoke.txt
  ./run_jobs.sh --file jobs/xsbench_smoke.txt

  # 1B-ref server run:
  ./generate_jobs.sh -c base_server -a xsbench -p 1B -o jobs/xsbench_1b.txt
  ./run_jobs.sh --file jobs/xsbench_1b.txt
  ```

---

## 4. Scraping CSV Metrics & Results

All simulations emit structured CSV formatted statistics both to the terminal and to the file specified by `-stats_file` (default `results/stats_<preset>_<app>_<sim>.log`).

### Scalar Metrics Format:
```csv
ipc, 0.5156
cpi, 1.9394
cycles, 449224
instructions_retired, 231628
instructions_fetched, 179228
loads, 39283
stores, 13117
L1D hits, 51305
L1D misses, 9845
L1D miss rate, 0.1610
L2 hits, 7521
L2 misses, 4181
L2 total miss rate, 0.0137
LLC hits, 0
LLC misses, 4181
PTW walks, 179
PTW memory reads, 194
Avg PTW mem reads, 1.0838
```

### Vector PTW Cache Hit, Per-VMA MMU, and SMT Stats Formats:
```csv
cpu0,ptw_level0, L1I,L1D,L2,LLC,DRAM
cpu0,ptw_level0, 0, 102, 27, 0, 50
cpu0,ptw_level1, 0, 1, 4, 0, 5
cpu0,ptw_level2, 0, 0, 0, 0, 3
cpu0,ptw_level3, 0, 0, 0, 0, 2
cpu0,ptw_level4, 0, 0, 0, 0, 2
[VMA_MMU_STATS]
vma_id, vma_type, vma_size, data_accesses, unique_vpn, stlb_misses, leaf_pte_l1d, leaf_pte_l2, leaf_pte_llc, leaf_pte_dram, compulsory_dram, noncompulsory_dram, path, pid
[SMT_PER_PROGRAM_STATS]
pid, program, instrs_fetched, instrs_retired, ipc_share, loads, stores, rob_dispatches, rob_share_pct, rob_peak, rob_full_stalls, lq_peak, sq_peak, lsq_forwardings, branch_mispredicts, l1i_hits, l1i_misses, l1d_hits, l1d_misses, l2_hits, l2_misses, llc_hits, llc_misses, dram_accesses, l1i_mshr_allocs, l1d_mshr_allocs, l2_mshr_allocs, l3_mshr_allocs, itlb_hits, itlb_misses, dtlb_hits, dtlb_misses, l2tlb_hits, l2tlb_misses, ptw_walks
```
Full definitions for all profiler, per-VMA MMU, SMT, and ROI counters are maintained in [`docs/metrics_reference.md`](file:///media/pravesh/Storage/code/dyn/dynamorio/docs/metrics_reference.md).

### Parsing Metrics with Awk:
```bash
# Extract IPC across all smoke benchmark runs:
awk -F', *' '$1=="ipc" {print FILENAME, $2}' results/stats_smoke_*.log

# Extract Page Table Walks:
awk -F', *' '$1=="PTW walks" {print FILENAME, $2}' results/stats_smoke_*.log
```

---

## 5. Region of Interest (ROI) & Function-Level Simulation

When benchmarking large applications (e.g. GUPS with 64GB table allocation, BTree with 10M elements, or TPC-H database table generation), simulating the entire execution from `main()` spends millions of cycles in setup, libc dynamic linking, and memory allocation.

DynamoRIO supports isolating and simulating **only the critical computational kernel** using Region of Interest (ROI) markers or function filters.

### Method 1: Function Markers via `roi_begin()` / `roi_end()` (Zero External Dependencies)

Define empty, non-inlined functions at the boundaries of your hot loop:

```c
// Prevent compiler from inlining boundary functions
__attribute__((noinline)) void roi_begin() {
    __asm__ volatile("" : : : "memory");
}

__attribute__((noinline)) void roi_end() {
    __asm__ volatile("" : : : "memory");
}

int main() {
    // 1. Setup / Memory Allocation (SKIPPED)
    initialize_huge_tables();

    // 2. Start of Region of Interest
    roi_begin();

    // >>> ONLY THIS CODE IS SIMULATED <<<
    run_benchmark_kernel();

    // 3. End of Region of Interest
    roi_end();

    // 4. Teardown / Verification (SKIPPED)
    verify_and_cleanup();
    return 0;
}
```

* **Compilation**: Compile normally with standard `gcc` (no DynamoRIO headers or libraries needed):
  ```bash
  gcc -O3 my_app.c -o my_app
  ```
* **Execution**: Pass `-record_function` flags to `drrun`:
  ```bash
  ./build/bin64/drrun -t drmemtrace \
    -record_function "roi_begin|0" \
    -record_function "roi_end|0" \
    -simulator_type cpu \
    -cpu_config configs/base_server.ini \
    -- ./my_app
  ```

---

### Method 2: DynamoRIO Native Start/Stop API (`dr_app_start()` / `dr_app_stop()`)

The official DynamoRIO application interface allows the process to run at 100% native CPU hardware speed (zero binary instrumentation overhead) until `dr_app_start()` is reached:

```c
#include "dr_api.h"

int main() {
    // Runs at full native hardware clock speed
    allocate_64gb_memory();

    // Attach DynamoRIO and start cycle-accurate simulation
    dr_app_start();

    // === Region of Interest ===
    run_parallel_kernel();

    // Detach DynamoRIO and return to native execution
    dr_app_stop();

    free_memory();
    return 0;
}
```

* **Compilation**: Link against DynamoRIO:
  ```bash
  gcc -O3 my_app.c \
    -I/media/pravesh/Storage/code/dyn/dynamorio/build/include \
    -L/media/pravesh/Storage/code/dyn/dynamorio/build/lib64/release \
    -ldynamorio \
    -o my_app
  ```
* **Execution**: Run with standard `drrun` (no special flags required):
  ```bash
  ./build/bin64/drrun -t drmemtrace -simulator_type cpu -cpu_config configs/base_server.ini -- ./my_app
  ```

---

### Method 3: Instruction Window ROI (Zero Code Modifications)

If you do not wish to modify application source code, specify instruction thresholds on the command line:

* `-trace_after_instrs <N>`: Fast-forward natively through the first $N$ instructions (skip startup/loading).
* `-trace_for_instrs <M>`: Simulate only the subsequent $M$ instructions (ROI window), then terminate.

```bash
# Skip first 100M instructions of setup, simulate next 20M instructions of ROI:
./build/bin64/drrun -t drmemtrace \
  -trace_after_instrs 100000000 \
  -trace_for_instrs 20000000 \
  -simulator_type cpu \
  -cpu_config configs/base_server.ini \
  -stats_file results/stats_roi.log \
  -- ./apps/gups 1
```

---

### Method 4: CLI Symbol Interception ROI (Zero Code Modifications — Default in `generate_jobs.sh`)

Without editing or recompiling application source code, you can isolate each benchmark's Region of Interest (ROI) by intercepting non-inlined ELF symbols at runtime via `-record_function` and gating the simulator via `-roi_mode`.

#### 4.1. How Each Benchmark's ROI Symbol Was Found

To intercept a symbol reliably without modifying source code, it must satisfy two requirements:
1. **Exist in the compiled binary's symbol table** (global `T` or local `t` ELF symbol, or dynamic symbol).
2. **Actually be called at runtime — not inlined by `gcc -O3`** (a non-static function can still appear in `nm` even when `main()` has completely inlined its call sites).

For each benchmark we inspected both the C source (initialization vs. kernel loops) and `objdump -d <binary>` of `main()` to verify the actual `call` instructions executed:

* **`hello`** (`apps/hello`): `main` (`-roi_mode func`) skips dynamic linker (`ld.so`) and CRT startup (~229K refs) and simulates only `main()`.
* **`btree`** (`apps/BTree`, `apps/btree/btree.c`): `allocate()` → build loop calling `insert()` → random lookup loop calling `redisLrand64()` + `find()` + payload pointer dereferences. Disassembly revealed that `gcc -O3` **inlines `find()` into `main()`**, and `find_leaf()` is also called inside `insert()` during tree construction. By contrast, `next()` (inside `redisLrand64`) is called **exclusively** inside the random lookup loop — so `next|0` with `-roi_mode after_func` skips 100% of tree allocation and construction and simulates the complete lookup loop (both `find_leaf` traversals and inlined payload accesses).
* **`gups`** (`apps/gups`, `apps/gups-app/gups.c`): `malloc()` → `Table[i] = i` initialization → 128 calls to `HPCC_starts()` → inlined `for (i = 0; i < NUPDATE; i++)` random-update loop. Disassembly confirmed `HPCC_starts` is a non-inlined application symbol invoked immediately after `Table` initialization and right before the random-update loop — so `HPCC_starts|1` with `-roi_mode after_func` skips all table initialization (~117M+ refs) and enters ROI at the random updates.
* **`hashjoin`** (`apps/hashjoin/query10`, `apps/hashjoin/main_query10.c`): CSV file parsing (`fgets`/`strtok`) → Build phase (`murmurhash_index` + `store`) → `init_array` → Probe phase (`murmurhash_index` + `verify` + `memcpy`) → output/free. Disassembly confirmed `verify` is not inlined and is called **only** in the probe loop (once per order row) — so `verify|3` with `-roi_mode func` skips CSV loading, hash-table construction, and teardown.
* **`xsbench`** (`apps/XSBench`, `apps/xsbench/src/{Main,Simulation}.c`): Nuclear cross-section grid construction → simulation loop calling `calculate_macro_xs`. Although `run_event_based_simulation` / `run_history_based_simulation` are inlined into `main()`, `calculate_macro_xs` remains a non-inlined local ELF symbol (`t`) resolved via `drsym_lookup_symbol` — so `calculate_macro_xs|0` with `-roi_mode func` skips grid build and captures every cross-section lookup.

#### 4.2. Verified Per-App CLI ROI Table (Auto-Added by `generate_jobs.sh`)

| App | Binary | `-record_function` | `-roi_mode` | What It Captures / Skips | Alternative Symbols |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **`hello`** | `apps/hello` | `"main\|0"` | `func` | Captures `main()`; skips dynamic linker & CRT startup | — |
| **`btree`** | `apps/BTree` | `"next\|0"` | `after_func` | Skips 100% of `allocate()` + `insert()` tree construction; captures the full random lookup loop (`find_leaf` + inlined payload dereferences) | `"insert\|3&find_leaf\|3"` (`func`) for build + lookup |
| **`gups`** | `apps/gups` | `"HPCC_starts\|1"` | `after_func` | Skips `malloc()` + full `Table[i]=i` initialization; captures the `NUPDATE` random-update loop | — |
| **`hashjoin`** | `apps/hashjoin/query10` | `"verify\|3"` | `func` | Skips CSV table parsing + hash-table construction; captures every hash-table probe lookup (`verify`) | `"store\|4&verify\|3"` (`func`) for build + probe; `"init_array\|2"` (`after_func`) for entire probe loop |
| **`xsbench`** | `apps/XSBench` | `"calculate_macro_xs\|0"` | `func` | Skips nuclear cross-section grid construction; captures every macroscopic cross-section lookup | — |

#### 4.3. How the ROI Flags Work End-to-End

1. **Stage 1 — Tracer Fast-Forward (`-record_function "<sym>|<arg_count>"` + `BBDUP_MODE_FUNC_ONLY`)** (`clients/drcachesim/tracer/{tracer.cpp,func_trace.cpp}`):
   * On module load, DynamoRIO resolves each symbol via dynamic symbols (`dr_get_proc_address`) or ELF `.symtab` (`drsym_lookup_symbol`) and installs lightweight `drwrap` pre/post hooks on entry/exit.
   * When `-roi_mode func` or `-roi_mode after_func` is set in online mode, the tracer starts in DynamoRIO's **`BBDUP_MODE_FUNC_ONLY`** mode — **zero memory instrumentation and zero FIFO pipe traffic during pre-ROI setup** (50–100× faster than piping pre-ROI refs; e.g., building a 1M-element B-Tree takes ~2.7s instead of minutes).
   * The instant the ROI trigger fires (first `FUNC_RETADDR` in `func` mode, or first `FUNC_RETVAL` in `after_func` mode), the tracer prints `[ROI] ROI trigger reached ... switching tracer to full memory tracing!` and flips atomically to `BBDUP_MODE_TRACE`, emitting `FUNC_ID` / `FUNC_RETADDR` / `FUNC_RETVAL` markers into the IPC pipe. Passing `|0` skips argument recording while still emitting entry/exit markers.
2. **Stage 2 — Simulator Gating & Pre-ROI Resident Page Detection (`-roi_mode <off|func|after_func>`)** (`clients/drcachesim/simulator/cpu/cpu_simulator.cpp`, `mmu/page_table.cpp`):
   * On ROI entry, `cpu_simulator_t` snapshots the target process's existing `/proc/<pid>/maps` VMAs and opens `/proc/<pid>/pagemap` (readable by non-root parent processes for Bit 63 `Present` / Bit 62 `Swapped`). Pages already faulted by Linux during `FUNC_ONLY` pre-ROI setup are mapped cleanly into `radix_page_table_t` with **zero spurious OS demand page faults** (while still performing full PTW radix walks and valid sector-sibling PTE loads).
   * **`-roi_mode func`**: Tracks per-thread call depth (`roi_depth_by_tid_[tid]`), simulating only while depth `> 0` and skipping inter-call/post-ROI refs (printing `[ROI-SKIP]` progress every 100M skipped refs if any).
   * **`-roi_mode after_func`**: Opens the ROI permanently on the first return (`FUNC_RETVAL`) from the barrier function.
   * **`-roi_mode off`** *(default when omitted)*: Simulates the entire process from entry.
3. **Stage 3 — Clean Early Stop (`-sim_refs` vs. `-exit_after_tracing`)** (`cpu_simulator.cpp`, `clients/drcachesim/launcher.cpp`):
   * **`-sim_refs <N>`** counts **only active ROI references**. The moment `N` ROI references are simulated, `cpu_simulator_t` returns `false` with an empty error string, `drmemtrace_launcher` terminates the traced child cleanly (`SIGKILL` to break out of blocked pipe writes), writes the complete `-stats_file` CSV, and exits `0`.
   * **`-exit_after_tracing <N>`** runs inside the tracer and counts **all** refs (including pre-ROI setup). When `--roi` is enabled in `generate_jobs.sh`, `-exit_after_tracing` is automatically omitted (unless explicitly overridden via `--exit-after`) so long setup phases never abort before ROI starts.

#### 4.4. How to Use ROIs (Practical Cookbook)

##### Standard Workflow (Automatic — Recommended)
ROI interception is **ON by default** in both `build.sh` and `generate_jobs.sh`:
```bash
# Build distinct simulators and generate 500M-ref ROI jobs:
./build.sh -c configs/base.ini,configs/sector.ini -p 500M -o jobs/roi_500m.txt
./scripts/run_jobs.sh --file jobs/roi_500m.txt -n 4 --outdir results_500m

# Generate ROI jobs only (no rebuild) for specific apps/preset:
./scripts/generate_jobs.sh -c base,sector -a btree,gups,xsbench -p 1B -o jobs/roi_1b.txt
./scripts/run_jobs.sh --file jobs/roi_1b.txt --dry-run   # preview generated ROI commands
./scripts/run_jobs.sh --file jobs/roi_1b.txt -n 3 --outdir results_1b

# Fast smoke validation across all 5 apps (~20s total):
./scripts/generate_jobs.sh -c sector -p smoke -o jobs/smoke_roi.txt
./scripts/run_jobs.sh --file jobs/smoke_roi.txt -n 5 --outdir results_smoke
```

##### Customizing or Disabling ROI
```bash
# Include BOTH BTree insert + find_leaf:
./scripts/generate_jobs.sh -c sector -a btree -p 500M \
  --roi-funcs "insert|3&find_leaf|3" --roi-mode func -o jobs/btree_build_lookup.txt

# HashJoin full probe loop (murmurhash_index + verify + memcpy) via barrier:
./scripts/generate_jobs.sh -c sector -a hashjoin -p 500M \
  --roi-funcs "init_array|2" --roi-mode after_func -o jobs/hashjoin_full_probe.txt

# Disable ROI (simulate full program from process entry):
./scripts/generate_jobs.sh -c base,sector -p 500M --no-roi -o jobs/full_500m.txt
```

##### Direct `drrun` Commands per App
```bash
# BTree (lookup loop only, skips tree construction):
./build/bin64/drrun -t sim_sector \
  -record_function "next|0" -roi_mode after_func \
  -simulator_type cpu -cpu_config configs/sector.ini \
  -sim_refs 500000000 -stats_file results/stats_btree_roi.log \
  -- ./apps/BTree 100000000 50000000 256

# GUPS (random-update loop only, skips Table[i]=i initialization):
./build/bin64/drrun -t sim_sector \
  -record_function "HPCC_starts|1" -roi_mode after_func \
  -simulator_type cpu -cpu_config configs/sector.ini \
  -sim_refs 500000000 -stats_file results/stats_gups_roi.log \
  -- ./apps/gups 128

# HashJoin (probe phase only, skips CSV parsing + hash-table build):
./build/bin64/drrun -t sim_sector \
  -record_function "verify|3" -roi_mode func \
  -simulator_type cpu -cpu_config configs/sector.ini \
  -sim_refs 500000000 -stats_file results/stats_hashjoin_roi.log \
  -- ./apps/hashjoin/query10 murmur3 apps/hashjoin/tpch-dbgen-master/customer.tbl 7500000 apps/hashjoin/tpch-dbgen-master/orders.tbl 75000000 8388607 1

# XSBench (cross-section lookup kernel only, skips grid build):
./build/bin64/drrun -t sim_sector \
  -record_function "calculate_macro_xs|0" -roi_mode func \
  -simulator_type cpu -cpu_config configs/sector.ini \
  -sim_refs 500000000 -stats_file results/stats_xsbench_roi.log \
  -- ./apps/XSBench -s XL -l 34 -p 500000

# Hello (main() only, skips CRT/ld startup):
./build/bin64/drrun -t sim_sector \
  -record_function "main|0" -roi_mode func \
  -simulator_type cpu -cpu_config configs/sector.ini \
  -stats_file results/stats_hello_roi.log \
  -- ./apps/hello
```

##### Verifying ROI in Output Stats
Inspect the four `roi_*` counters emitted in every `stats_*.log`:
```bash
grep -E "^(roi_|ipc,|L2TLB misses,|VMA stlb misses)" results_smoke/stats_*.log
```
Example output (`gups` smoke):
```csv
roi_mode, after_func
roi_entries, 128
roi_skipped_refs, 117679960
roi_active_refs, 5000000
```
* `roi_entries > 0` confirms the target symbol matched and fired at runtime.
* `roi_skipped_refs > 0` confirms pre-ROI setup/initialization was skipped.
* `roi_active_refs` is the exact number of ROI references simulated (matches `-sim_refs` when capped).

> **Note on `hashjoin` smoke preset**: `apps/hashjoin/query10` reads its `.tbl` input files to EOF regardless of row count arguments. For fast `smoke` runs, `generate_jobs.sh` automatically uses the small `customer_smoke.tbl` (150 rows) and `orders_smoke.tbl` (1,500 rows) slices when present in `apps/hashjoin/tpch-dbgen-master/`, while `500M`–`30B` presets use the full SF=50 tables.

---

### Behavior with Child Functions & Libraries

* **Dynamic Scope**: Both `dr_app_start()`/`dr_app_stop()` and `-record_function ... -roi_mode func|after_func` capture the full dynamic call tree inside the ROI (child functions, math libraries, `memcpy`, etc.).
* **Pausing Simulation**: With `dr_app_start()`/`dr_app_stop()`, you can pause simulation around non-critical logging:
  ```c
  dr_app_start();
  step_1();

  // Temporarily pause simulation for non-critical logging:
  dr_app_stop();
  printf("Finished step 1\n");
  dr_app_start();

  step_2();
  dr_app_stop();
  ```

---

### ROI Options Comparison Table

| Approach | Code Modification | Compilation / Linker Flags | `drrun` CLI Flags | Overhead Outside ROI |
| :--- | :--- | :--- | :--- | :--- |
| **CLI Symbol Interception (`generate_jobs.sh` default)** | **None** | Standard `gcc` (none) | `-record_function "<sym>\|<n>" -roi_mode <func\|after_func>` | Skips OoO simulation outside ROI; tracer still runs |
| **`roi_begin()` / `roi_end()`** | Minimal (2 empty functions) | Standard `gcc` (none) | `-record_function "roi_begin\|0&roi_end\|0" -roi_mode func` | Skips OoO simulation outside ROI |
| **`dr_app_start()` / `dr_app_stop()`** | `#include "dr_api.h"` | `-I.../build/include -L.../build/lib64/release -ldynamorio` | None (standard `drrun` command) | **0%** (full native hardware speed) |
| **Instruction Window** | **None** | Standard `gcc` (none) | `-trace_after_instrs <N> -trace_for_instrs <M>` | Minimal fast-forward |

