# Address-Translation Metrics Reference: Definitions, Collection Mechanics & Research Rationale

This is the dedicated living catalog of every address-translation and memory-characterization metric emitted across both:
- **`drprofile` (in-process instrumentation profiler)**: [`clients/drprofile/drprofile.cpp`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drprofile/drprofile.cpp) and [`scripts/run_profiler.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/scripts/run_profiler.sh) (Sections 1–13).
- **O3 CPU / MMU Simulator (`cpu_simulator_t`)**: [`clients/drcachesim/simulator/mmu/vma_mmu_tracker.cpp`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/mmu/vma_mmu_tracker.cpp) (Section 14).

Whenever a new metric or analytical structure is added to the profiler or simulator, document its exact key name, mathematical definition, collection method, and architectural rationale here.

---

## Table of Contents
1. [Global Execution & Reference Counters](#1-global-execution--reference-counters)
2. [`[PAGES SUMMARY]` — Multi-Granularity Virtual Region Working Set](#2-pages-summary--multi-granularity-virtual-region-working-set)
3. [`[GRANULARITY SUMMARY]` — Code / Data / Union & Global Top-K Concentration](#3-granularity-summary--code--data--union--global-top-k-concentration)
4. [`[VIRTUAL MEMORY AREAS (VMA)]` — VMA Counts, Lifecycle & Unmatched Diagnostics](#4-virtual-memory-areas-vma--vma-counts-lifecycle--unmatched-diagnostics)
5. [`[ACTIVE VMA WORKING SET]` — Windowed Active VMA Distribution](#5-active-vma-working-set--windowed-active-vma-distribution)
6. [`[VMA BUFFER LRU SWEEP]` — Analytical Fully-Associative LRU VMA Buffer](#6-vma-buffer-lru-sweep--analytical-fully-associative-lru-vma-buffer)
7. [`[VMA PROFILE]` — Compact Per-VMA Summary](#7-vma-profile--compact-per-vma-summary)
8. [`[VMA CODE AND DATA BREAKDOWN]` — Full Per-VMA Code vs. Data Attribution](#8-vma-code-and-data-breakdown--full-per-vma-code-vs-data-attribution)
9. [`[VMA TOP-K DATA CONCENTRATION]` — Per-VMA Concentration Curve (K = 1..64)](#9-vma-top-k-data-concentration--per-vma-concentration-curve-k--164)
10. [`[INSTRUCTION MIX - CATEGORIES]` & `[INSTRUCTION MIX - TOP OPCODES]`](#10-instruction-mix---categories--instruction-mix---top-opcodes)
11. [`[HOT 4KB DATA PAGES]`, `[HOT 2MB DATA PAGES]` & `[HOT 4KB CODE PAGES]`](#11-hot-4kb-data-pages-hot-2mb-data-pages--hot-4kb-code-pages)
12. [Aggregate CSV Output (`-csv`)](#12-aggregate-csv-output--csv)
13. [Runner Metadata Trailer (`run_profiler.sh`)](#13-runner-metadata-trailer-run_profilersh)
14. [O3 CPU / MMU Simulator Per-VMA Translation Metrics (`[VMA_MMU_STATS]`)](#14-o3-cpu--mmu-simulator-per-vma-translation-metrics-vma_mmu_stats)
15. [O3 CPU / MMU Simulator SMT Per-Program Resource Sharing Metrics (`[SMT_PER_PROGRAM_STATS]`)](#15-o3-cpu--mmu-simulator-smt-per-program-resource-sharing-metrics-smt_per_program_stats)
16. [Known Measurement Assumptions & Limitations](#16-known-measurement-assumptions--limitations)
17. [Metrics Changelog](#17-metrics-changelog)

---

## 1. Global Execution & Reference Counters

### Why We Track These
Establishes workload scale, compute-vs-memory intensity, load/store asymmetry, and the exact denominators used by all downstream percentages and MPKI calculations.

### How They Are Tracked
- **Instructions & basic blocks**: At JIT translation time (`event_bb_analysis`), each unique basic block (`bb_info_t`) records its static instruction count, respecting `drmgr_is_emulation_start`/`end` so expanded `rep` string and scatter/gather sequences count as their original application instructions rather than synthetic loop instructions. At runtime (`event_bb_insert`), a single locked 64-bit counter (`bb->exec_count`) is incremented once per basic-block execution.
- **Data references & bytes**: When `-no_mem` is off, `drutil_expand_rep_string` and `drx_expand_scatter_gather` expand multi-access instructions into individual memory operands. Each memory operand writes a 16-byte `mem_event_t { addr, is_write, size }` into a per-thread 64 KB `drx_buf` trace buffer (4,096 entries), accumulated in-process inside `process_mem_buffer()` and merged at thread exit.

### Metric Definitions
| Key | Definition / Formula | Notes |
| :--- | :--- | :--- |
| `total_instructions` | $\sum_{\text{bb}} \text{exec\_count}_{\text{bb}} \times \text{num\_instrs}_{\text{bb}}$ | Exact dynamic application instruction count. |
| `total_bb_executions` | $\sum_{\text{bb}} \text{exec\_count}_{\text{bb}}$ | Total dynamic basic blocks executed. |
| `unique_bbs_executed` | Count of translated BBs with `exec_count > 0` | Static code coverage at basic-block granularity. |
| `avg_bb_size` | `total_instructions / total_bb_executions` | Average dynamic instructions per basic block (control-flow density). |
| `total_references` | `total_instructions + total_data_references` | Combined instruction fetches + data loads/stores. |
| `total_data_references` | `data_loads + data_stores` | Denominator for all data-share percentages. `0` in `-no_mem` mode. |
| `data_loads` | Total dynamic memory read operand executions | Includes expanded `rep` / gather reads. |
| `data_stores` | Total dynamic memory write operand executions | Includes expanded `rep` / scatter writes. |
| `bytes_read` | $\sum_{\text{load}} \text{size\_bytes}$ | Total dynamic bytes loaded. |
| `bytes_written` | $\sum_{\text{store}} \text{size\_bytes}$ | Total dynamic bytes stored. |
| `memory_profiling_enabled` | `1` (full mode) or `0` (`-no_mem` mode) | Flag indicating whether data memory instrumentation was active. |

---

## 2. `[PAGES SUMMARY]` — Multi-Granularity Virtual Region Working Set

### Why We Track These
Quantifies address-translation pressure across every level of a modern x86-64 / VMA-aware translation hierarchy:
- **4 KB (`VA >> 12`)**: Base page granularity (L1/L2 TLB baseline).
- **32 KB (`VA >> 15`)**: 8-page sector granularity (matches 64-byte leaf PTE cache line = eight 8-byte PTEs; directly informs sectored L2 TLB / coalesced translation designs).
- **2 MB (`VA >> 21`)**: PMD / huge-page granularity (L2 radix level).
- **1 GB (`VA >> 30`)**: PUD / gigabyte-page granularity (L3 radix level — tells us the next-higher radix-tree span and Page Walk Cache upper-level pressure).
- **VMA (range lookup)**: Contiguous OS virtual memory regions (informs range-translation / VMA-directory architectures).

> **Important distinction**: `unique_2mb_pages_*` and `unique_1gb_regions_*` measure **distinct aligned virtual address regions (`VA >> 21`, `VA >> 30`) touched by the workload**, *not* whether Linux actually backed those regions with THP (`AnonHugePages`) or `hugetlbfs` huge pages.

### How They Are Tracked
- **Hot path**: Only 4 KB VPNs (`va >> 12`) are tracked at runtime—code pages per BB at translation time, data pages in per-thread `vma_data[vma_id].pages_4kb`.
- **Exit folding**: At process exit, the merged 4 KB code, data, and union maps are folded via exact bit shifts (`vpn_4k >> 3` for 32 KB, `>> 9` for 2 MB, `>> 18` for 1 GB) with zero runtime overhead.

### Metric Definitions
| Key | Definition / Formula |
| :--- | :--- |
| `unique_4kb_pages_{total,data,code}` | Distinct `VA >> 12` regions touched by union, data, or code. |
| `unique_4kb_footprint_{data,total}` | `unique_4kb_pages_{data,total} × 4096` bytes, formatted in B/KiB/MiB/GiB. |
| `unique_32kb_regions_{total,data,code}` | Distinct `VA >> 15` regions touched by union, data, or code. |
| `unique_2mb_pages_{total,data,code}` | Distinct `VA >> 21` regions touched by union, data, or code. |
| `unique_1gb_regions_{total,data,code}` | Distinct `VA >> 30` regions touched by union, data, or code. |
| `unique_vmas_touched_{total,data,code}` | Distinct lifetime application `VMA_ID`s receiving ≥ 1 ref (union, data, or code). |
| `hot_pages_top{10,100,1000}_share_pct` | $\frac{\sum_{i=1}^{N} (\text{reads}_i + \text{writes}_i)}{\text{total\_data\_references}} \times 100$ over the top $N$ hottest **4 KB data pages** (data references only). |

---

## 3. `[GRANULARITY SUMMARY]` — Code / Data / Union & Global Top-K Concentration

### Why We Track These
Provides a single side-by-side matrix comparing working-set compression and hot-spot skew across all five translation granularities (`4KB`, `32KB`, `2MB`, `1GB`, `VMA`). Shows immediately how many entries at each granularity are needed to cover a given fraction of all data accesses.

### How It Is Tracked
Computed at exit via `compute_topk_shares_pct()` (`std::partial_sort` of region data-reference counts up to $K = 64$, normalized by `total_data_references`). If fewer than $K$ regions exist, Top-$K$ saturates at the total matched data share (100% for VA regions; `matched / total_data_references` for `VMA`).

### Columns
| Column | Definition |
| :--- | :--- |
| `GRANULARITY` | One of `4KB`, `32KB`, `2MB`, `1GB`, `VMA`. |
| `CODE_UNIQUE` | Distinct regions touched by instruction fetches. |
| `DATA_UNIQUE` | Distinct regions touched by data loads or stores. |
| `UNION_UNIQUE` | Distinct regions touched by code or data (`code ∪ data`). |
| `TOP{1,2,4,8,16,32,64}_DATA_PCT` | Percentage of `total_data_references` captured by the $K$ hottest regions at this granularity. |

---

## 4. `[VIRTUAL MEMORY AREAS (VMA)]` — VMA Counts, Lifecycle & Unmatched Diagnostics

### Why We Track These
1. **Capacity & fragmentation**: Distinguishes application mappings from DynamoRIO runtime mappings and breaks down anonymous, heap, stack, file-backed, and special (`[vdso]`, `[vvar]`) regions.
2. **Dynamicity & shootdown cost**: Quantifies how frequently mappings are created, deleted, resized, permission-changed, or VA-reused—critical for assessing hardware VMA directory invalidation/update complexity.
3. **Attribution sanity**: Exposes any unmatched or DR-internal references so researchers can verify that VMA attribution covers ~100% of execution.

### How They Are Tracked
- `parse_proc_maps()` reads `/proc/self/maps` via raw DR file I/O (`dr_open_file` / `dr_read_file`) and classifies each entry as DR-internal (`is_dr_internal_path(path) || dr_memory_is_dr_internal(start) || dr_memory_is_in_client(start)`) or application VMA (`anon`, `heap`, `stack`, `file`, `special`).
- `reconcile_vmas()` runs at client startup, on every `SYS_mmap`, `SYS_munmap`, `SYS_mremap`, `SYS_brk`, and `SYS_mprotect` (`event_post_syscall`), on bounded lazy refreshes when an address misses (`kMaxLazyRefreshes = 128`, e.g., kernel stack auto-growth), and at exit.
- **Pre-syscall flush**: `event_pre_syscall` flushes the calling thread's `drx_buf` *before* the mapping syscall executes so pre-`munmap`/`mremap` accesses are attributed to the pre-syscall VMA.
- **Identity & VA reuse**: Exact `(start, end, type, path)` matches and anchored in-place growth/shrink matches (same `type` + `path` sharing `start_va` or `end_va`) keep their `VMA_ID`. Unmatched prior VMAs are marked `alive = false` and their ranges saved in `g_deleted_vma_ranges`. New mappings always receive a fresh monotonic `VMA_ID`; if a new mapping overlaps any range in `g_deleted_vma_ranges`, `vma_address_reuses` increments.

### Metric Definitions
| Key | Definition |
| :--- | :--- |
| `vma_initial_app_count` | Active application VMAs at client startup. |
| `vma_peak_app_count` | Maximum simultaneously active application VMAs observed across all reconciliations. |
| `vma_final_app_count` | Active application VMAs at process exit. |
| `vma_total_lifetime_count` | Total distinct monotonic `VMA_ID`s created over the process lifetime (`initial + vma_creations`). |
| `vma_final_total_including_dr` | Final total `/proc/self/maps` lines including DynamoRIO and `drprofile` internal mappings. |
| `vma_final_{anon,heap,stack,file,special}_count` | Final active application VMAs broken down by VMA type. |
| `vma_peak_app_mapped_bytes` | Peak total virtual bytes mapped across active application VMAs. |
| `vma_final_app_mapped_bytes` | Final total virtual bytes mapped across active application VMAs. |
| `vma_syscalls_{mmap,munmap,mremap,brk,mprotect}` | Observed Linux mapping syscall counts. |
| `vma_creations` | New application `VMA_ID`s created after initial startup. |
| `vma_deletions` | Previously active application VMAs retired (`alive = false`). |
| `vma_resizes` | In-place VMA boundary changes (growth/shrink preserving `VMA_ID`). |
| `vma_perm_changes` | In-place permission string changes (e.g., `mprotect`, preserving `VMA_ID`). |
| `vma_address_reuses` | Newly created VMAs whose `[start_va, end_va)` overlapped a previously deleted VMA range. |
| `vma_lazy_refreshes` | Out-of-band `/proc/self/maps` refreshes triggered by an unmatched address (e.g., kernel stack auto-growth). |
| `vma_unmatched_{data,read,write,instr}_refs` | References whose address did not fall in any active app or DR VMA even after lazy refresh. |
| `vma_dr_internal_{data,instr}_refs` | References falling inside a range classified as DR-internal (typically 0, or tiny counts from kernel-merged adjacent anon VMAs). |

---

## 5. `[ACTIVE VMA WORKING SET]` — Windowed Active VMA Distribution

### Why We Track These
**Lifetime peak VMAs overstate hardware VMA directory capacity.** Many VMAs exist only during startup/linking or remain cold for billions of instructions. Measuring how many distinct VMAs actually receive data references inside fixed execution windows directly answers: *"How large does a hardware VMA directory need to be to hold the active working set 50%, 95%, or 99% of the time?"*

### How They Are Tracked
- Configurable via `-window_instrs <N>` (default `100,000` instructions; `0` disables windowing).
- When memory profiling and windowing are both enabled, `g_live_instr_count` is incremented once per basic block by `bb->num_instrs`.
- During each `process_mem_buffer()` flush (4,096 data refs), an $O(1)$ per-thread epoch-stamped array (`flush_vma_stamp[vma_id] != flush_seq`) deduplicates the distinct matched application `VMA_ID`s touched in that flush (typically 1–6 IDs) and inserts them into `g_window_vmas[win_idx]` where `win_idx = g_live_instr_count / window_size`.
- At exit, a count vector of length `vma_windows_total` (zero-filled for windows with no data refs) is sorted to compute `min`, `avg`, `median` (P50), `P95`, `P99` (linear interpolation on sorted vector), `max`, and the 8-bucket histogram.

### Metric Definitions
| Key | Definition |
| :--- | :--- |
| `vma_window_size_instrs` | Configured window size $W$ in dynamic instructions (default `100000`). |
| `vma_windows_total` | Total windows covering execution: $\lceil \text{total\_instructions} / W \rceil$ (expanded if a flush landed past the nominal count). |
| `vma_windows_complete` | Number of full $W$-instruction windows: $\lfloor \text{total\_instructions} / W \rfloor$. |
| `vma_windows_with_data_refs` | Number of windows receiving ≥ 1 matched application data reference. |
| `vma_active_min` | Minimum distinct active data VMAs in any single window. |
| `vma_active_avg` | Mean active data VMAs per window across all `vma_windows_total` windows. |
| `vma_active_median` | 50th percentile active data VMAs per window. |
| `vma_active_p95` | 95th percentile active data VMAs per window. |
| `vma_active_p99` | 99th percentile active data VMAs per window. |
| `vma_active_max` | Maximum distinct active data VMAs observed in any single window. |
| `vma_active_hist_0` | Number of windows touching **0** VMAs. |
| `vma_active_hist_{1,2,3,4}` | Number of windows touching **exactly 1, 2, 3, or 4** distinct VMAs. |
| `vma_active_hist_5_8` | Number of windows touching **5 to 8** distinct VMAs. |
| `vma_active_hist_9_16` | Number of windows touching **9 to 16** distinct VMAs. |
| `vma_active_hist_gt16` | Number of windows touching **more than 16** distinct VMAs. |

---

## 6. `[VMA BUFFER LRU SWEEP]` — Analytical Fully-Associative LRU VMA Buffer

### Why We Track These
Windowed active VMA counts tell you the *spatial* working set size per window, while a **VMA buffer LRU sweep** directly evaluates **temporal reuse and replacement behavior** for a small fully-associative hardware VMA cache at capacities $C \in \{1, 2, 4, 8, 16\}$. It reveals the exact capacity knee (e.g., where thrashing stops and misses drop to compulsory-only levels) and gives hardware-comparable **MPKI**.

### How It Is Tracked
- Uses **Mattson's Stack Algorithm** (per-thread depth-16 LRU stack `vma_lru_stack[16]`).
- Because LRU obeys the inclusion property, a single depth-16 stack yields bit-exact hits and misses for all five capacities $C \in \{1, 2, 4, 8, 16\}$ simultaneously in one pass:
  - For every matched application data reference (`slot_id != 0`):
    - Fast path: if `vma_lru_stack[0] == slot_id`, increment `vma_lru_pos_hits[0]` (hits all $C \ge 1$).
    - Otherwise, scan `pos = 1 .. len-1`; on hit at `pos`, increment `vma_lru_pos_hits[pos]` (hits all $C \ge \text{pos} + 1$) and move `slot_id` to MRU (`index 0`).
    - On miss across all entries, increment `vma_lru_misses`, insert `slot_id` at MRU, and evict LRU if `len == 16`.
- At thread exit, stack-distance hit arrays and miss counts are summed across threads (modeling private per-core VMA buffers).

### Metric Definitions
| Key / Column | Definition / Formula |
| :--- | :--- |
| `vma_buf_total_lookups` | Total matched application data references evaluated (`total_data_references - vma_unmatched_data_refs - vma_dr_internal_data_refs`). |
| `CAPACITY` | Fully-associative LRU entry count: `1`, `2`, `4`, `8`, or `16`. |
| `HITS` | $\sum_{p=0}^{C-1} \text{vma\_lru\_pos\_hits}[p]$ |
| `MISSES` | `vma_buf_total_lookups - HITS` |
| `HIT_RATE_PCT` | `100.0 × HITS / vma_buf_total_lookups` |
| `MISS_RATE_PCT` | `100.0 × MISSES / vma_buf_total_lookups` |
| `MPKI` | `1000.0 × MISSES / total_instructions` (VMA buffer misses per kilo-instruction). |

---

## 7. `[VMA PROFILE]` — Compact Per-VMA Summary

### Why We Track These
Identifies which individual VMAs dominate data traffic, how large their touched working set is at 4 KB / 32 KB / 2 MB, and how concentrated their intra-VMA references are—directly guiding per-VMA translation policies (e.g., which VMAs benefit from huge pages, 32 KB sectors, or pinned range entries).

### How It Is Tracked
Emits one CSV row per touched application VMA (`data_refs > 0 || instruction_refs > 0`), sorted by `DATA_REFS` descending (tie-broken by `INSTR_REFS` descending, then `VMA_ID`).

### Columns
| Column | Definition |
| :--- | :--- |
| `VMA_ID` | Unique monotonic VMA identifier (never reused after `munmap`). |
| `TYPE` | One of `anon`, `heap`, `stack`, `file`, `special`. |
| `SIZE_KB` | Peak mapped VMA size in KiB: `ceil(peak_size_bytes / 1024)`. |
| `DATA_REFS` | `read_refs + write_refs` attributed to this VMA. |
| `DATA_REF_SHARE` | `100.0 × DATA_REFS / total_data_references`. |
| `UNIQUE_4KB` | Distinct data 4 KB pages (`VA >> 12`) touched inside this VMA. |
| `UNIQUE_32KB` | Distinct data 32 KB regions (`VA >> 15`) touched inside this VMA. |
| `UNIQUE_2MB` | Distinct data 2 MB regions (`VA >> 21`) touched inside this VMA. |
| `TOP{1,2,4,8,16}_32KB_SHARE` | Percentage of **this VMA's `DATA_REFS`** falling in its top $K$ hottest 32 KB regions. |
| `TOP{1,2,4,8}_2MB_SHARE` | Percentage of **this VMA's `DATA_REFS`** falling in its top $K$ hottest 2 MB regions. |

---

## 8. `[VMA CODE AND DATA BREAKDOWN]` — Full Per-VMA Code vs. Data Attribution

### Why We Track These
Separates executable (code) VMAs from data VMAs, provides exact virtual address ranges and backing paths (e.g., `[anon]`, `[stack]`, `libc.so.6`, benchmark binary), tracks whether each VMA survived until exit (`ALIVE`), and separates `read_refs` vs. `write_refs` and code vs. data vs. union region counts at 4 KB / 32 KB / 2 MB.

### Columns
| Column | Definition |
| :--- | :--- |
| `VMA_ID`, `TYPE` | Monotonic ID and VMA class (`anon`, `heap`, `stack`, `file`, `special`). |
| `START_VA`, `END_VA` | Latest hex virtual address bounds `[START_VA, END_VA)`. |
| `SIZE_KB` | Peak mapped VMA size in KiB. |
| `ALIVE` | `1` if still mapped at process exit, `0` if unmapped earlier during execution. |
| `INSTR_REFS` | Dynamic instruction fetches executed from this VMA. |
| `READ_REFS`, `WRITE_REFS`, `DATA_REFS` | Data loads, data stores, and their sum attributed to this VMA. |
| `CODE_{4KB,32KB,2MB}` | Distinct virtual regions touched by instruction fetches inside this VMA. |
| `DATA_{4KB,32KB,2MB}` | Distinct virtual regions touched by data loads/stores inside this VMA. |
| `UNION_{4KB,32KB,2MB}` | Distinct virtual regions touched by code or data (`code ∪ data`) inside this VMA. |
| `PATH` | Backing file path or kernel label (`[anon]`, `[heap]`, `[stack]`, `[vdso]`, `[vvar]`). |

---

## 9. `[VMA TOP-K DATA CONCENTRATION]` — Per-VMA Concentration Curve (K = 1..64)

### Why We Track These
Extends `[VMA PROFILE]` with full Top-$K$ concentration curves ($K \in \{1, 2, 4, 8, 16, 32, 64\}$) at **all three granularities (`4KB`, `32KB`, `2MB`)** for every data-active VMA—showing whether hot-set skew within a large VMA is sharp (small cacheable hot set) or flat/uniform (e.g., random pointer chasing or `GUPS`).

### Columns
| Column | Definition |
| :--- | :--- |
| `VMA_ID` | Application VMA identifier (emits 3 rows per VMA with `DATA_REFS > 0`). |
| `GRANULARITY` | `4KB`, `32KB`, or `2MB`. |
| `DATA_REFS` | Total data references attributed to this VMA (denominator for `TOP*_SHARE`). |
| `UNIQUE_REGIONS` | Distinct data regions at this granularity inside this VMA. |
| `TOP{1,2,4,8,16,32,64}_SHARE` | Percentage of this VMA's `DATA_REFS` covered by its $K$ hottest regions at this granularity. |

---

## 10. `[INSTRUCTION MIX - CATEGORIES]` & `[INSTRUCTION MIX - TOP OPCODES]`

### Why We Track These
Characterizes workload execution profile (memory-bound vs. compute-bound vs. branch-heavy vs. vector/FP) without running a cycle-accurate pipeline simulator.

### How They Are Tracked
- Each application instruction in each basic block is assigned to **one mutually-exclusive primary category** at translation time (`classify_instruction()`, priority order: `syscall` → `call` → `return` → `branch_conditional` → `branch_unconditional` → `nop_prefetch` → `mem_read_modify_write` → `mem_load` → `mem_store` → `fp_simd` → `alu_int_move` → `other`). Category percentages sum to `100.0000%`.
- Per-opcode counts are merged by decoded mnemonic string (`decode_opcode_name()`, e.g., combining `OP_mov_ld` + `OP_mov_st` → `op_mov`) and sorted descending; top `-top_opcodes` (default `25`, `0` = all) are printed.

---

## 11. `[HOT 4KB DATA PAGES]`, `[HOT 2MB DATA PAGES]` & `[HOT 4KB CODE PAGES]`

### Why We Track These
Surfaces the exact hottest virtual addresses, read/write balance, and share of traffic for quick manual inspection and correlation with `[VMA CODE AND DATA BREAKDOWN]`.

### Columns
- **`[HOT 4KB DATA PAGES]`** & **`[HOT 2MB DATA PAGES]`**: `rank, page_va[_2mb], total_refs, reads, writes, pct_of_data_refs` (top `-top_pages`, default `20`, denominator = `total_data_references`).
- **`[HOT 4KB CODE PAGES]`**: `rank, code_page_va, instr_fetches, pct_of_instrs` (top `min(top_pages, 10)`, denominator = `total_instructions`).

---

## 12. Aggregate CSV Output (`-csv`)

When `-csv <path>` is specified (enabled by default in `scripts/run_profiler.sh` as `<outdir>/aggregate_summary.csv`), `drprofile` appends one flat CSV row per workload (creating the header automatically if the file does not exist or is empty):

```csv
label,mem_enabled,total_instructions,total_references,total_data_references,
data_loads,data_stores,bytes_read,bytes_written,
code_4kb,data_4kb,union_4kb,
code_32kb,data_32kb,union_32kb,
code_2mb,data_2mb,union_2mb,
code_1gb,data_1gb,union_1gb,
vmas_touched_code,vmas_touched_data,vmas_touched_union,
vma_initial_app,vma_peak_app,vma_final_app,vma_lifetime_total,
vma_creations,vma_deletions,vma_resizes,vma_perm_changes,vma_address_reuses,
vma_unmatched_data_refs,vma_unmatched_instr_refs,
window_size_instrs,windows_total,vma_active_avg,vma_active_median,
vma_active_p95,vma_active_p99,vma_active_max,
data_4kb_top10_pct,data_32kb_top1_pct,data_32kb_top4_pct,data_32kb_top16_pct,
data_2mb_top1_pct,data_2mb_top4_pct,data_vma_top1_pct,data_vma_top4_pct,
vma_buf_lookups,vma_buf_hit_pct_1,vma_buf_hit_pct_2,vma_buf_hit_pct_4,
vma_buf_hit_pct_8,vma_buf_hit_pct_16
```

---

## 13. Runner Metadata Trailer (`run_profiler.sh`)

[`scripts/run_profiler.sh`](file:///media/pravesh/Storage/code/dyn/dynamorio/scripts/run_profiler.sh) appends three execution provenance lines to the end of each `profile_<label>.log`:
- `profile_completed_at`: Wall-clock completion timestamp (`YYYY-MM-DD HH:MM:SS`).
- `profile_duration`: Elapsed wall-clock time (`HH:MM:SS`).
- `profile_command`: Exact workload command line profiled.

---

## 14. O3 CPU / MMU Simulator Per-VMA Translation Metrics (`[VMA_MMU_STATS]`)

Emitted by [`clients/drcachesim/simulator/mmu/vma_mmu_tracker.cpp`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/mmu/vma_mmu_tracker.cpp) inside [`cpu_simulator_t::print_csv_stats()`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/cpu/cpu_simulator.cpp) at the end of every O3 CPU/MMU simulation log (`results/stats_*.log` and `std::cerr`).

### Why We Track These
Global STLB and PTW counters hide *which* memory regions actually dominate costly DRAM page-table walks and *why* those walks go to DRAM. Breaking STLB misses and terminal leaf-PTE cache hit levels down per VMA lets us:
1. Identify the exact VMAs (e.g., large anonymous heap allocations vs. stack or shared libraries) driving STLB misses and DRAM leaf-PTE latency.
2. Quantify how much STLB miss traffic is served cheaply from on-chip caches (`leaf_pte_l1d`, `leaf_pte_l2`, `leaf_pte_llc`) versus main memory (`leaf_pte_dram`), and how sectored L2 TLB co-allocation (`configs/sector.ini`) eliminates sibling L1D/L2 leaf-PTE walks.
3. Separate **compulsory DRAM leaf-PTE misses** (`compulsory_dram`, unavoidable cold page-table fetches on first access to a VPN) from **non-compulsory DRAM leaf-PTE misses** (`noncompulsory_dram`, re-walks of previously accessed VPNs whose leaf PTEs were evicted from L1D, L2, and LLC) — directly bounding the headroom for larger TLBs, sectored TLBs, VMA-aware translation caches, or page-table pinning.

### How They Are Tracked
- **VMA Discovery & Lifecycle (`vma_mmu_tracker_t`)**:
  - **Online (`drrun`) mode**: Reads `/proc/<pid>/maps` for the live target PID on first access, re-reads when `TRACE_MARKER_TYPE_SYSCALL` reports a mapping syscall (`mmap`, `munmap`, `mremap`, `brk`, `mprotect`), and performs bounded lazy refreshes on unmatched addresses. Reconciles active mappings using monotonic `vma_id`s (preserving ID across exact matches and in-place growth, retiring unmapped regions with historical counters intact, and issuing a new `vma_id` on VA reuse). Uses a 4-slot MRU cache + binary search on sorted active ranges so simulation overhead stays minimal.
  - **Offline ChampSim / unit-test mode**: Standalone ChampSim playback ([`run_cpu_sim.cpp`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/cpu/run_cpu_sim.cpp)) explicitly disables `/proc/<pid>/maps` probing (`set_allow_proc_maps(false)`) because ChampSim traces carry synthetic PIDs and no OS VMA metadata; data addresses deterministically map to aligned 1 GB `"synthetic"` segments (`[synthetic-1GB]`), while all STLB miss and leaf-PTE counters remain exact. Unit tests or custom drivers can also register exact VMAs via `register_vma()`.
- **Exact Hardware Translation Attribution**:
  - In [`cpu_core_t::execute_instruction()`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/cpu/cpu_core.cpp), every architectural `OP_LOAD` (including store-to-load forwarded loads) and `OP_STORE` is recorded against its VMA. Speculative wrong-path synthetic loads are intentionally excluded.
  - On non-forwarded loads and stores, `dtlb_->request_with_latency(memref)` propagates each triggered L2 TLB (STLB) miss (`tlb_access_result_t::ptw_walk_addrs[]` and `leaf_pte_hit_levels[]`, sourced directly from `ptw_res.steps.back().cache_hit_level` in [`page_table_walker.cpp`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/mmu/page_table_walker.cpp)), accurately handling cross-page unaligned accesses without overwriting earlier page misses.
  - Each VMA maintains a `seen_vpns` set (`VA >> 12`). When a data STLB miss's leaf PTE goes to `HIT_DRAM`, it increments `compulsory_dram` if that 4 KB VPN is being accessed for the very first time in that VMA, and `noncompulsory_dram` otherwise.

### Aggregate Summary Keys
Emitted immediately before `[VMA_MMU_STATS]`:
- `VMA tracked count`: Number of VMAs with at least one data access or STLB miss.
- `VMA data accesses`, `VMA unique vpn sum`, `VMA stlb misses`, `VMA leaf pte l1d`, `VMA leaf pte l2`, `VMA leaf pte llc`, `VMA leaf pte dram`, `VMA compulsory dram`, `VMA noncompulsory dram`: Sums across all tracked VMAs.

### Per-VMA Table Columns (`[VMA_MMU_STATS]`)
Rows are sorted by `stlb_misses` descending, then `data_accesses` descending, then `vma_id` ascending:

| Column | Definition |
| :--- | :--- |
| `vma_id` | Monotonic unique VMA identity assigned at discovery (`0` = unmatched fallback). |
| `vma_type` | Mapping category: `anon`, `file`, `stack`, `heap`, `special`, `synthetic`, or `unmatched`. |
| `vma_size` | Peak mapped virtual memory extent of the VMA in bytes. |
| `data_accesses` | Total architectural data memory references (loads + stores) attributed to this VMA. |
| `unique_vpn` | Distinct 4 KB virtual pages (`VA >> 12`) touched by data accesses in this VMA. |
| `stlb_misses` | Total unified L2 TLB (STLB) misses for data accesses in this VMA (triggering a hardware PTW walk). |
| `leaf_pte_l1d` | Terminal leaf-PTE requests served by L1D cache (typically sibling PTEs on the same 64 B cache line). |
| `leaf_pte_l2` | Terminal leaf-PTE requests served by L2 cache. |
| `leaf_pte_llc` | Terminal leaf-PTE requests served by LLC (L3 cache). |
| `leaf_pte_dram` | Terminal leaf-PTE requests served by main memory DRAM. |
| `compulsory_dram` | DRAM-bound compulsory VPN misses: leaf-PTE served by DRAM on the **first-ever** data access to that 4 KB VPN in this VMA. |
| `noncompulsory_dram` | DRAM-bound non-compulsory VPN misses: leaf-PTE served by DRAM on a **re-access** of a previously seen 4 KB VPN in this VMA. |
| `path` | Backing file path or kernel annotation (`[anon]`, `[stack]`, `[heap]`, `[vdso]`, etc.; commas sanitized). |
| `pid` | Owning process ID (distinguishes programs in multi-programmed SMT runs). |

### Exact Conservation Invariants
For every VMA row and for the aggregate totals:
$$\text{leaf\_pte\_l1d} + \text{leaf\_pte\_l2} + \text{leaf\_pte\_llc} + \text{leaf\_pte\_dram} = \text{stlb\_misses}$$
$$\text{compulsory\_dram} + \text{noncompulsory\_dram} = \text{leaf\_pte\_dram}$$
$$\text{compulsory\_dram} \le \text{unique\_vpn}$$
$$\sum_{\text{VMA}} \text{data\_accesses} = \text{loads} + \text{stores}$$

Note: Global `PTW walks` and `L2TLB misses` in `stats_*.log` also include **instruction-fetch ITLB misses** (and speculative wrong-path walks when `enable_wrong_path = 1`), so `VMA stlb misses <= L2TLB misses`.

---

## 15. O3 CPU / MMU Simulator SMT Per-Program Resource Sharing Metrics (`[SMT_PER_PROGRAM_STATS]`)

Emitted by [`cpu_simulator_t::print_csv_stats()`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/cpu/cpu_simulator.cpp) right after `[VMA_MMU_STATS]` for both trace-based SMT (`bin/sim_* --trace t1 --trace t2 ... --smt_quantum N`) and live application-based SMT (`drrun -t sim_* -smt_quantum N -- /bin/sh -c "app1 & app2 & wait"`).

### Why We Track These
When multiple independent programs share a single out-of-order core (`num_cores = 1`), aggregate core IPC and miss counts hide asymmetric interference (e.g., a memory-bound pointer-chaser hogging ROB slots and thrashing a 32-set sectored L2 TLB while starving a co-running workload). Breaking every shared hardware structure down per PID exposes exact per-program resource shares and contention bottlenecks.

### How They Are Tracked
- **Architectural Isolation on Shared Hardware**: Each SMT hardware thread has an independent register scoreboard (`scoreboards_by_tid_`) and branch ground-truth PC (`last_pc_by_tid_`), LSQ store-to-load forwarding checks `pid`, branch squashes are TID-scoped, and ROB/SQ retirement enforces per-thread in-order commit within the single shared pool.
- **Physical Cache & PID-Tagged TLB Contention**: Instruction fetches, loads, and committed store drains index L1I, L1D, L2, LLC, and MSHRs using MMU/TLB-translated **physical addresses** (`tlb_access_result_t::paddr`), eliminating false cross-process VA aliasing while preserving realistic shared-cache and MSHR contention.
- **Interleaving**: Offline multi-trace runs step `smt_quantum` instructions round-robin across trace readers (`champsim_trace_reader_t::step_instructions()`); live online `drrun` runs enable bounded round-robin interleaving across concurrent child processes via `-smt_quantum N`.

### Aggregate Keys & Columns (`[SMT_PER_PROGRAM_STATS]`)
Summary scalars: `SMT programs count`, `SMT quantum`.

| Column Group | Columns & Meaning |
| :--- | :--- |
| **Identity & Throughput** | `pid`, `program` (trace basename or live `/proc/<pid>/comm`), `instrs_fetched`, `instrs_retired`, `ipc_share` ($\text{instrs\_retired} / \text{shared\_core\_cycles}$), `loads`, `stores` |
| **Shared ROB / LSQ / BP** | `rob_dispatches`, `rob_share_pct` (% of shared ROB dispatches), `rob_peak` (peak shared ROB entries held), `rob_full_stalls`, `lq_peak`, `sq_peak`, `lsq_forwardings`, `branch_mispredicts` |
| **Shared 3-Level Caches & DRAM** | `l1i_hits`, `l1i_misses`, `l1d_hits`, `l1d_misses`, `l2_hits`, `l2_misses`, `llc_hits`, `llc_misses`, `dram_accesses` |
| **Shared MSHRs** | `l1i_mshr_allocs`, `l1d_mshr_allocs`, `l2_mshr_allocs`, `l3_mshr_allocs` |
| **Shared TLBs & PTW** | `itlb_hits`, `itlb_misses`, `dtlb_hits`, `dtlb_misses`, `l2tlb_hits`, `l2tlb_misses`, `ptw_walks` |

---

## 16. O3 CPU / MMU Simulator CLI Symbol ROI Gating Metrics (`roi_*`)

Emitted in every `stats_*.log` by [`cpu_simulator_t::print_csv_stats()`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/simulator/cpu/cpu_simulator.cpp) to confirm that ROI symbol interception worked as expected, how much startup/initialization work was skipped, and how many ROI references were simulated.

### What the Integer After `|` Means (`--roi-funcs "<symbol>|<arg_num>"`)

In flags like `--roi-funcs "insert|3&find_leaf|3"` or `--roi-funcs "init_array|2"`, the integer after `|` is **`arg_num`** — the number of C function arguments DynamoRIO's `-record_function` reads and emits as `FUNC_ARG` markers on each call (see [`func_trace.cpp`](file:///media/pravesh/Storage/code/dyn/dynamorio/clients/drcachesim/tracer/func_trace.cpp#L144-L150)):

- `insert(root, key, value)` → 3 args (`insert|3`)
- `find_leaf(root, key, verbose)` → 3 args (`find_leaf|3`)
- `init_array(out_custkey, l_tab2)` → 2 args (`init_array|2`)
- `verify(key, index, table)` → 3 args (`verify|3`)
- `HPCC_starts(n)` → 1 arg (`HPCC_starts|1`)

**Why `|0` always works for ROI (and is slightly faster):**
- The integer field is syntactically required by DynamoRIO (`0 <= arg_num <= 14`), **but it does not need to match the real C parameter count when used for ROI gating**.
- Suppose you wrap `verify(key, index, table)`:
  - With `verify|3`, every call writes `FUNC_ID`, `FUNC_RETADDR`, **3 `FUNC_ARG` markers**, then on return `FUNC_ID`, `FUNC_RETVAL`.
  - With `verify|0`, every call skips reading arguments and writes only `FUNC_ID`, `FUNC_RETADDR` (entry) and `FUNC_ID`, `FUNC_RETVAL` (return).
- `cpu_simulator_t` **only checks `FUNC_RETADDR` (entry) and `FUNC_RETVAL` (return)** — it ignores `FUNC_ARG` completely.
- Therefore `|3` and `|0` simulate the **exact same ROI instructions** and produce identical IPC, cache, and TLB results, while `|0` avoids reading/piping unused arguments (which is why `calculate_macro_xs|0` uses `|0` even though it has 12 C parameters).
- **Do not add `|noret`**: DynamoRIO's optional third field (`<symbol>|<arg_num>|noret`) suppresses `FUNC_RETVAL` on return, which breaks both `func` mode (never exits ROI) and `after_func` mode (never enters ROI).

### Why We Need `-roi_mode`

1. **`-record_function` alone does not skip anything**: In DynamoRIO, `-record_function` only drops passive bookmarks (`FUNC_RETADDR` on entry, `FUNC_RETVAL` on return) into the trace stream. Without `-roi_mode`, `cpu_simulator_t` still simulates all of startup, CSV parsing, and table/tree construction. `-roi_mode` tells the simulator how to act on those bookmarks.
2. **Different benchmarks structure their ROI loops differently under `gcc -O3`**:
   - **`-roi_mode func` — "Simulate *inside* this function"**: Used when the ROI kernel is an actual non-inlined function call (e.g., `verify` in **HashJoin**, `calculate_macro_xs` in **XSBench**, `main` in **Hello**):
     ```text
     [ startup / init ]  ──▶  enter verify()  ──▶  [ SIMULATE ]  ──▶  return verify()  ──▶  [ teardown ]
         (skipped)                                  (active ROI)                              (skipped)
     ```
   - **`-roi_mode after_func` — "Skip setup, then simulate *after* this function returns"**: Used when the hot ROI loop is **inlined directly inside `main()`**, so there is no wrapper function around the loop for `func` mode to bracket:
     ```text
     [ startup / malloc / table or tree build ]  ──▶  barrier_func() returns  ──▶  [ SIMULATE hot loop until -sim_refs / exit ]
                      (skipped)                                                             (active ROI)
     ```
     - **GUPS**: The `for (i = 0; i < NUPDATE; i++)` random-update loop is inline inside `main()`. `HPCC_starts()` runs right after `Table[i]=i` initialization and right before the update loop, so `after_func` uses `HPCC_starts` as a starting gate.
     - **BTree**: `gcc -O3` inlines `find()` into `main()`, and `find_leaf()` is also called during tree build (`insert()`). `next()` (the RNG) is called *only* inside the lookup loop. Using `func` mode on `next` would only simulate the tiny RNG function; using `after_func` opens the gate right after tree construction finishes and simulates the full lookup loop (`find_leaf` + inlined payload dereferences).
   - **`-roi_mode off` — "Simulate everything"**: Default when `-roi_mode` is omitted (or `--no-roi` is passed to `generate_jobs.sh`).

### Emitted ROI Counters (`stats_*.log`)

| Metric Key | Meaning |
| :--- | :--- |
| `roi_mode` | Active gating mode (`off`, `func`, or `after_func`). In online `func`/`after_func` mode, the tracer automatically fast-forwards pre-ROI setup in `BBDUP_MODE_FUNC_ONLY` (zero memref piping) and checks `/proc/<pid>/pagemap` on ROI entry so pre-ROI Linux-resident pages never incur fake OS demand page faults. |
| `roi_entries` | How many times a wrapped ROI function was entered (`FUNC_RETADDR`). Must be `> 0` to confirm the symbol matched and fired. |
| `roi_skipped_refs` | References skipped inside the simulator outside ROI (in online `FUNC_ONLY` mode this is `0` for `after_func`, and counts only inter-call/post-ROI refs for `func`). Prints a `[ROI-SKIP]` heartbeat every 100M skipped refs when non-zero. |
| `roi_active_refs` | References actually simulated inside the ROI (matches `-sim_refs` when capped, at which point simulation stops cleanly). |

---

## 17. Known Measurement Assumptions & Limitations

1. **Flush-granularity window alignment (`drprofile`)**: Active VMA windows sample `g_live_instr_count` at each 4,096-ref buffer flush (~4K–12K instructions), which can blur references straddling a window boundary across at most one adjacent window.
2. **Syscall-heavy mapping workloads (`drprofile`)**: Reconciling `/proc/self/maps` on every `mmap`/`munmap`/`mremap`/`brk`/`mprotect` is exact for typical workloads but adds overhead if an application performs tens of thousands of mapping syscalls per second.
3. **Concurrent multi-threaded unmap/reuse (`drprofile`)**: `event_pre_syscall` flushes the *calling* thread's buffer before a VMA mutation; other concurrently running threads' unflushed buffers may momentarily contain pre-mutation addresses.
4. **Kernel-merged adjacent anonymous VMAs (`drprofile`)**: If Linux coalesces an application anonymous mapping adjacent to a DynamoRIO internal anonymous mapping into a single `/proc/self/maps` line, testing `start_va` via `dr_memory_is_dr_internal()` can attribute a tiny fraction of accesses in that line to `vma_dr_internal_data_refs`.
5. **Unlocked live instruction counter (`drprofile`)**: `g_live_instr_count` uses an unlocked 64-bit increment per BB to avoid cross-core cache-line contention; in multi-threaded runs, window index assignment may see minor drift while `total_instructions` remains exact.
6. **Per-thread VMA buffer modeling (`drprofile`)**: The analytical LRU VMA buffer runs per thread (matching private per-core hardware VMA buffers) and does not perform explicit `munmap` shootdowns (preserving exact Mattson stack inclusion across $C \in \{1,2,4,8,16\}$; unmapped VMAs can never alias new mappings because `VMA_ID`s are monotonic).
7. **Asynchronous online pipe lag (`cpu_simulator_t` `[VMA_MMU_STATS]`)**: Because `drmemtrace_launcher` reads `/proc/<pid>/maps` asynchronously over the online FIFO pipe, a tiny fraction of references immediately preceding an `munmap` or `mremap` (typically $<0.1\%$) may fall into `vma_id = 0` (`unmatched`) if the target process unmaps the region before the pipe drains those buffered records.

---

## 18. Metrics Changelog

| Date | Added / Updated Metrics | Motivation |
| :--- | :--- | :--- |
| **Initial (`drprofile` v1)** | Instruction counts, 12-category + mnemonic opcode mix, load/store/byte counts, 4 KB & 2 MB unique/hot pages, Top-10/100/1000 4 KB data share, initial/peak/final VMA snapshots & mapping syscall counts. | Fast single-pass workload characterization without running the O3 CPU simulator or writing traces. |
| **VMA & Multi-Granularity Extension (`drprofile` v2)** | 32 KB (`VA >> 15`) & 1 GB (`VA >> 30`) code/data/union tracking, `[GRANULARITY SUMMARY]`, VMA lifecycle tracking (creations, deletions, resizes, perm changes, VA reuse, unmatched/DR-internal counts), `[VMA PROFILE]`, `[VMA CODE AND DATA BREAKDOWN]`, `[VMA TOP-K DATA CONCENTRATION]` ($K=1..64$), `[ACTIVE VMA WORKING SET]` (configurable instruction windows, avg/median/P95/P99/max + histogram), and `-csv` aggregate export. | VMA-aware address translation research: separating static peak VMA count from temporal active VMA working set and quantifying multi-granularity/per-VMA hot-set skew. |
| **Analytical LRU VMA Buffer (`drprofile` v3)** | `[VMA BUFFER LRU SWEEP]` (`vma_buf_total_lookups`, hits, misses, hit/miss %, MPKI for $C \in \{1, 2, 4, 8, 16\}$) and `vma_buf_hit_pct_{1,2,4,8,16}` CSV columns. | Directly measure hit rate and MPKI of a small fully-associative hardware VMA buffer with LRU replacement in a single pass via Mattson's stack algorithm. |
| **Simulator Per-VMA STLB & Leaf-PTE Attribution (`cpu_simulator_t` v4)** | `[VMA_MMU_STATS]` (`vma_id`, `vma_type`, `vma_size`, `data_accesses`, `unique_vpn`, `stlb_misses`, `leaf_pte_l1d`, `leaf_pte_l2`, `leaf_pte_llc`, `leaf_pte_dram`, `compulsory_dram`, `noncompulsory_dram`, `path`, `pid`) + aggregate `VMA *` CSV summary scalars. | Attribute real STLB misses and leaf-PTE cache/DRAM service levels (split into compulsory vs. non-compulsory DRAM misses) to individual VMAs inside the cycle-level O3 CPU/MMU simulator. |
| **Single-Core SMT Multi-Programmed Sharing (`cpu_simulator_t` v5)** | `[SMT_PER_PROGRAM_STATS]` (`ipc_share`, ROB/LQ/SQ peak & dispatch share, L1I/L1D/L2/LLC/DRAM, MSHR allocs, ITLB/DTLB/L2TLB/PTW per PID) + physical cache tagging and `-smt_quantum` / `--trace ... --trace ...` interleaving. | Measure single-core shared-resource contention (ROB, LSQ, caches, MSHRs, TLBs, PTW) across co-running trace-based and live application-based multi-programmed workloads. |
| **CLI Symbol ROI Gating (`cpu_simulator_t` v6)** | `roi_mode`, `roi_entries`, `roi_skipped_refs`, `roi_active_refs` (paired with online `-record_function`, `-roi_mode func\|after_func`, and clean `-sim_refs` early exit). | Skip benchmark initialization without modifying source code and verify symbol interception, skipped setup work, and exact ROI reference budgets in every stats log. |
