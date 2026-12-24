/* ==============================================================================
 * drprofile.cpp: Fast Single-Pass DynamoRIO VMA-Aware Workload Profiler
 *
 * Collects architectural workload & address-translation characteristics purely
 * via in-process instrumentation (no CPU/cache simulator, no IPC pipe, no
 * offline trace files):
 *   1. Total dynamic instructions, BB counts, category mix, and opcode mix
 *   2. Total memory references (loads, stores, bytes read/written)
 *   3. Unique virtual regions separately for code, data, and their union at:
 *        - 4 KB  (va >> 12)
 *        - 32 KB (va >> 15)
 *        - 2 MB  (va >> 21)
 *        - 1 GB  (va >> 30)
 *        - VMA   (range lookup)
 *   4. Per-VMA profiles (VMAProfile): start/end VA, type, size, lifecycle
 *      (creations, deletions, resizes, permission changes, address reuse),
 *      instruction/read/write refs, code & data unique counts at 4KB/32KB/2MB,
 *      and top-K data concentration for K = 1, 2, 4, 8, 16, 32, 64
 *   5. Active VMA working-set statistics across configurable instruction
 *      windows (default: 100,000 instructions): avg, max, median, P95, P99
 *   6. Unmatched VMA reference counts, DynamoRIO internal filtering, and
 *      optional flat aggregate CSV export for offline analysis
 * ==============================================================================
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <cinttypes>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef LINUX
#    include <sys/syscall.h>
#endif

#include "dr_api.h"
#include "drmgr.h"
#include "droption.h"
#include "drreg.h"
#include "drutil.h"
#include "drx.h"

namespace {

using ::dynamorio::droption::DROPTION_SCOPE_CLIENT;
using ::dynamorio::droption::droption_t;

// -----------------------------------------------------------------------------
// Client CLI Options
// -----------------------------------------------------------------------------
static droption_t<std::string> op_output(
    DROPTION_SCOPE_CLIENT, "output", "",
    "Path to output profile report file (empty = stdout)",
    "Write profiling report to this file instead of stdout.");

static droption_t<std::string> op_csv(
    DROPTION_SCOPE_CLIENT, "csv", "",
    "Path to aggregate CSV output file (appends row if file exists)",
    "Write one-row aggregate CSV summary suitable for offline analysis.");

static droption_t<std::string> op_label(
    DROPTION_SCOPE_CLIENT, "label", "",
    "Workload label recorded in CSV output",
    "Optional label identifying this workload in the aggregate CSV file.");

static droption_t<unsigned int> op_top_pages(
    DROPTION_SCOPE_CLIENT, "top_pages", 20,
    "Number of top hot 4KB and 2MB pages to report",
    "Number of hottest 4KB and 2MB virtual pages to print (default: 20).");

static droption_t<unsigned int> op_top_opcodes(
    DROPTION_SCOPE_CLIENT, "top_opcodes", 25,
    "Number of top opcodes to report (0 = all)",
    "Number of most frequent opcodes to print (default: 25, 0 = all).");

static droption_t<uint64_t> op_window_instrs(
    DROPTION_SCOPE_CLIENT, "window_instrs", 100000,
    "Execution window size in dynamic instructions for active VMA tracking (0 = disable)",
    "Divide execution into windows of N instructions to measure distinct active data VMAs.");

static droption_t<bool> op_no_mem(
    DROPTION_SCOPE_CLIENT, "no_mem", false,
    "Skip per-reference memory address tracking (BB instruction mix + VMA only)",
    "Disable memory operand address instrumentation for near-native speed.");

// -----------------------------------------------------------------------------
// Instruction Categories (Mutually Exclusive Primary Classification)
// -----------------------------------------------------------------------------
enum InstrCategory : int {
    CAT_LOAD = 0,
    CAT_STORE,
    CAT_RMW,
    CAT_BRANCH_COND,
    CAT_BRANCH_UNCOND,
    CAT_CALL,
    CAT_RET,
    CAT_FP_SIMD,
    CAT_ALU_INT,
    CAT_SYSCALL,
    CAT_NOP_PREFETCH,
    CAT_OTHER,
    CAT_COUNT
};

static const char *const kCategoryNames[CAT_COUNT] = {
    "mem_load",
    "mem_store",
    "mem_read_modify_write",
    "branch_conditional",
    "branch_unconditional",
    "call",
    "return",
    "fp_simd",
    "alu_int_move",
    "syscall",
    "nop_prefetch",
    "other",
};

static InstrCategory
classify_instruction(instr_t *instr)
{
    if (instr_is_syscall(instr))
        return CAT_SYSCALL;
    if (instr_is_call(instr))
        return CAT_CALL;
    if (instr_is_return(instr))
        return CAT_RET;
    if (instr_is_cbr(instr))
        return CAT_BRANCH_COND;
    if (instr_is_ubr(instr) || instr_is_mbr(instr))
        return CAT_BRANCH_UNCOND;
    if (instr_is_nop(instr) || instr_is_prefetch(instr))
        return CAT_NOP_PREFETCH;

    bool reads = instr_reads_memory(instr);
    bool writes = instr_writes_memory(instr);
    if (reads && writes)
        return CAT_RMW;
    if (reads)
        return CAT_LOAD;
    if (writes)
        return CAT_STORE;

    uint cat = instr_get_category(instr);
    if (instr_is_floating(instr) ||
        (cat & (DR_INSTR_CATEGORY_FP | DR_INSTR_CATEGORY_SIMD)) != 0)
        return CAT_FP_SIMD;

    if ((cat & (DR_INSTR_CATEGORY_MATH | DR_INSTR_CATEGORY_MOVE |
                DR_INSTR_CATEGORY_CONVERT)) != 0)
        return CAT_ALU_INT;

    if (cat == DR_INSTR_CATEGORY_UNCATEGORIZED)
        return CAT_ALU_INT;
    return CAT_OTHER;
}

// -----------------------------------------------------------------------------
// VMA Data Structures & Lifecycle Management
// -----------------------------------------------------------------------------
struct raw_vma_t {
    uint64_t start_va = 0;
    uint64_t end_va = 0;
    std::string perms;
    std::string type; // "anon", "heap", "stack", "file", "special"
    std::string path;
    bool is_dr = false;
};

struct active_vma_t {
    uint64_t start_va;
    uint64_t end_va;
    uint32_t vma_id; // 1-based into g_vma_profiles
};

struct dr_range_t {
    uint64_t start_va;
    uint64_t end_va;
};

struct VMAProfile {
    uint32_t vma_id = 0;
    uint64_t start_va = 0;
    uint64_t end_va = 0;
    uint64_t peak_size_bytes = 0;
    std::string type;
    std::string perms;
    std::string path;
    bool alive = true;

    uint64_t instruction_refs = 0;
    uint64_t read_refs = 0;
    uint64_t write_refs = 0;

    // 4 KB maps maintained at exit; 32 KB / 2 MB / 1 GB folded from 4 KB.
    std::unordered_map<uint64_t, uint64_t> freq_4kb;      // data refs per 4KB VA>>12
    std::unordered_map<uint64_t, uint64_t> freq_32kb;     // data refs per 32KB VA>>15
    std::unordered_map<uint64_t, uint64_t> freq_2mb;      // data refs per 2MB VA>>21
    std::unordered_map<uint64_t, uint64_t> freq_1gb;      // data refs per 1GB VA>>30

    std::unordered_map<uint64_t, uint64_t> code_freq_4kb; // instr refs per 4KB VA>>12
    std::unordered_map<uint64_t, uint64_t> code_freq_32kb;
    std::unordered_map<uint64_t, uint64_t> code_freq_2mb;
    std::unordered_map<uint64_t, uint64_t> code_freq_1gb;

    uint64_t data_refs() const { return read_refs + write_refs; }
};

struct vma_snapshot_summary_t {
    uint64_t total_vmas = 0;
    uint64_t app_vmas = 0;
    uint64_t dr_vmas = 0;
    uint64_t anon_vmas = 0;
    uint64_t heap_vmas = 0;
    uint64_t stack_vmas = 0;
    uint64_t file_vmas = 0;
    uint64_t special_vmas = 0;
    uint64_t total_bytes = 0;
    uint64_t app_bytes = 0;
    uint64_t anon_bytes = 0;
    uint64_t heap_bytes = 0;
    uint64_t stack_bytes = 0;
    uint64_t file_bytes = 0;
};

// -----------------------------------------------------------------------------
// Basic-Block Metadata (Allocated Once per Unique BB, Incremented Once per Exec)
// -----------------------------------------------------------------------------
struct bb_code_page_t {
    uint32_t vma_id; // 0 = unmatched app, UINT32_MAX = DR internal
    uint64_t vpn_4k;
    uint32_t count;
};

struct bb_info_t {
    uint64_t exec_count = 0;
    uint32_t num_instrs = 0;
    uint32_t cat_counts[CAT_COUNT] = {};
    std::vector<std::pair<int, uint32_t>> opcode_counts;
    std::vector<bb_code_page_t> code_pages;
};

// -----------------------------------------------------------------------------
// Data Memory Reference Trace Buffer Entry (16 bytes, 2048 entries = 32 KB)
// -----------------------------------------------------------------------------
struct mem_event_t {
    uintptr_t addr;
    uint32_t is_write;
    uint32_t size;
};
static_assert(sizeof(mem_event_t) == 16, "mem_event_t must be 16 bytes");

// 64 KB (16 OS pages, 4096 entries): matches baseline guard-page fault rate
// while aligning within ~4-12K instructions of 100K-instruction windows.
static constexpr size_t kBufNumEntries = 4096;
static constexpr size_t kBufSizeBytes = kBufNumEntries * sizeof(mem_event_t);

struct page_rw_t {
    uint64_t reads = 0;
    uint64_t writes = 0;
    uint64_t total() const { return reads + writes; }
};

struct page_stats_t {
    uint64_t reads = 0;
    uint64_t writes = 0;
    uint64_t code_fetches = 0;

    uint64_t total_data() const { return reads + writes; }
    uint64_t total_all() const { return reads + writes + code_fetches; }
};

struct thread_vma_data_t {
    uint64_t reads = 0;
    uint64_t writes = 0;
    std::unordered_map<uint64_t, page_rw_t> pages_4kb;
};

struct cached_vma_slot_t {
    uint64_t start_va;
    uint64_t end_va;
    uint32_t vma_id;
};

static constexpr size_t kVmaCacheSlots = 4;
static constexpr size_t kVmaLruMaxCap = 16;
static constexpr std::array<size_t, 5> kVmaLruCapacities = { 1, 2, 4, 8, 16 };

struct per_thread_t {
    uint64_t total_loads = 0;
    uint64_t total_stores = 0;
    uint64_t total_bytes_read = 0;
    uint64_t total_bytes_written = 0;

    uint64_t unmatched_reads = 0;
    uint64_t unmatched_writes = 0;
    uint64_t dr_internal_reads = 0;
    uint64_t dr_internal_writes = 0;

    // Indexed directly by vma_id (0 = unmatched, 1..N = VMAProfile::vma_id).
    // Single hot-path hash lookup per memory ref covers both global and per-VMA maps!
    std::vector<thread_vma_data_t> vma_data;

    // 4-entry MRU cache of active VMAs validated against g_vma_epoch.
    uint64_t cached_epoch = 0;
    cached_vma_slot_t vma_cache[kVmaCacheSlots] = {};

    // Per-flush active VMA stamp array (O(1) deduplication per buffer flush).
    uint64_t flush_seq = 0;
    std::vector<uint64_t> flush_vma_stamp;
    std::vector<uint32_t> flush_active_vmas;

    // Analytical fully-associative LRU VMA buffer (Mattson stack of depth 16).
    // Evaluates capacities C in {1, 2, 4, 8, 16} simultaneously in one pass.
    uint32_t vma_lru_stack[kVmaLruMaxCap] = {};
    size_t vma_lru_len = 0;
    uint64_t vma_lru_pos_hits[kVmaLruMaxCap] = {};
    uint64_t vma_lru_misses = 0;
};

// -----------------------------------------------------------------------------
// Global State
// -----------------------------------------------------------------------------
static void *g_bb_lock = nullptr;
static void *g_data_lock = nullptr;
static void *g_vma_rwlock = nullptr;
static void *g_window_lock = nullptr;

static std::vector<bb_info_t *> g_bbs;
static uint64_t g_translate_dummy = 0;
static uint64_t g_live_instr_count = 0; // Incremented once per BB when windowing enabled
static int g_tls_idx = -1;
static drx_buf_t *g_mem_buf = nullptr;

// VMA tracking tables (protected by g_vma_rwlock).
static uint64_t g_vma_epoch = 1;
static std::vector<VMAProfile> g_vma_profiles; // index = vma_id - 1
static std::vector<active_vma_t> g_active_vmas; // sorted by start_va
static std::vector<dr_range_t> g_dr_ranges;     // sorted by start_va
static std::vector<std::pair<uint64_t, uint64_t>> g_deleted_vma_ranges;

// VMA lifecycle & summary counters (protected by g_vma_rwlock).
static vma_snapshot_summary_t g_initial_vma;
static vma_snapshot_summary_t g_peak_vma;
static uint64_t g_peak_app_bytes = 0;
static uint64_t g_mmap_syscalls = 0;
static uint64_t g_munmap_syscalls = 0;
static uint64_t g_mremap_syscalls = 0;
static uint64_t g_brk_syscalls = 0;
static uint64_t g_mprotect_syscalls = 0;
static uint64_t g_vma_creations = 0;
static uint64_t g_vma_deletions = 0;
static uint64_t g_vma_resizes = 0;
static uint64_t g_vma_perm_changes = 0;
static uint64_t g_vma_address_reuses = 0;
static uint64_t g_vma_lazy_refreshes = 0;
static constexpr uint64_t kMaxLazyRefreshes = 128;

// Global merged data-access stats (populated at thread exit, protected by g_data_lock).
static uint64_t g_total_loads = 0;
static uint64_t g_total_stores = 0;
static uint64_t g_total_bytes_read = 0;
static uint64_t g_total_bytes_written = 0;
static uint64_t g_unmatched_reads = 0;
static uint64_t g_unmatched_writes = 0;
static uint64_t g_dr_internal_reads = 0;
static uint64_t g_dr_internal_writes = 0;
static uint64_t g_vma_lru_pos_hits[kVmaLruMaxCap] = {};
static uint64_t g_vma_lru_misses = 0;
static std::unordered_map<uint64_t, page_stats_t> g_data_pages;

// Per-window active data VMA sets (protected by g_window_lock).
// window_idx -> sorted small vector of distinct active app vma_ids in that window.
static std::unordered_map<uint64_t, std::vector<uint32_t>> g_window_vmas;

static constexpr uint32_t kVmaIdUnmatched = 0;
static constexpr uint32_t kVmaIdDrInternal = 0xFFFFFFFFU;

// -----------------------------------------------------------------------------
// /proc/self/maps Parser & VMA Reconciliation
// -----------------------------------------------------------------------------
static bool
is_dr_internal_path(const std::string &path)
{
    return path.find("libdynamorio") != std::string::npos ||
           path.find("libdrprofile") != std::string::npos ||
           path.find("libdrmgr") != std::string::npos ||
           path.find("libdrreg") != std::string::npos ||
           path.find("libdrutil") != std::string::npos ||
           path.find("libdrx") != std::string::npos;
}

static bool
parse_proc_maps(std::vector<raw_vma_t> &raw_out, vma_snapshot_summary_t &summary)
{
    raw_out.clear();
    summary = vma_snapshot_summary_t();
#ifdef LINUX
    file_t f = dr_open_file("/proc/self/maps", DR_FILE_READ);
    if (f == INVALID_FILE)
        return false;

    std::string content;
    content.reserve(32768);
    char buf[8192];
    ssize_t n = 0;
    while ((n = dr_read_file(f, buf, sizeof(buf))) > 0)
        content.append(buf, static_cast<size_t>(n));
    dr_close_file(f);

    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        if (line.empty())
            continue;
        size_t dash = line.find('-');
        size_t space1 = line.find(' ');
        if (dash == std::string::npos || space1 == std::string::npos || dash > space1)
            continue;

        uint64_t start = std::strtoull(line.c_str(), nullptr, 16);
        uint64_t end = std::strtoull(line.c_str() + dash + 1, nullptr, 16);
        if (end <= start)
            continue;
        uint64_t bytes = end - start;

        std::istringstream ls(line);
        std::string addr_range, perms, offset, dev, inode, path;
        ls >> addr_range >> perms >> offset >> dev >> inode;
        std::getline(ls, path);
        size_t first_non_ws = path.find_first_not_of(" \t");
        if (first_non_ws != std::string::npos)
            path = path.substr(first_non_ws);
        else
            path.clear();

        summary.total_vmas++;
        summary.total_bytes += bytes;

        bool is_dr = (!path.empty() && is_dr_internal_path(path)) ||
                     dr_memory_is_dr_internal(reinterpret_cast<const byte *>(start)) ||
                     dr_memory_is_in_client(reinterpret_cast<const byte *>(start));

        raw_vma_t entry;
        entry.start_va = start;
        entry.end_va = end;
        entry.perms = perms;
        entry.path = path;
        entry.is_dr = is_dr;

        if (is_dr) {
            summary.dr_vmas++;
            entry.type = "dr_internal";
            raw_out.push_back(std::move(entry));
            continue;
        }

        summary.app_vmas++;
        summary.app_bytes += bytes;

        if (path.empty()) {
            entry.type = "anon";
            entry.path = "[anon]";
            summary.anon_vmas++;
            summary.anon_bytes += bytes;
        } else if (path == "[heap]") {
            entry.type = "heap";
            summary.heap_vmas++;
            summary.heap_bytes += bytes;
        } else if (path == "[stack]" || path.rfind("[stack:", 0) == 0) {
            entry.type = "stack";
            summary.stack_vmas++;
            summary.stack_bytes += bytes;
        } else if (path[0] == '[') {
            entry.type = "special";
            summary.special_vmas++;
        } else {
            entry.type = "file";
            summary.file_vmas++;
            summary.file_bytes += bytes;
        }

        raw_out.push_back(std::move(entry));
    }
    return true;
#else
    return false;
#endif
}

static bool
overlaps_any_deleted(uint64_t start_va, uint64_t end_va)
{
    for (const auto &r : g_deleted_vma_ranges) {
        if (start_va < r.second && end_va > r.first)
            return true;
    }
    return false;
}

// Reconciles current /proc/self/maps with g_active_vmas & g_vma_profiles.
// Caller must NOT hold g_vma_rwlock.
static vma_snapshot_summary_t
reconcile_vmas(bool is_initial)
{
    std::vector<raw_vma_t> raw;
    vma_snapshot_summary_t summary;
    if (!parse_proc_maps(raw, summary))
        return summary;

    dr_rwlock_write_lock(g_vma_rwlock);

    if (summary.app_vmas > g_peak_vma.app_vmas)
        g_peak_vma = summary;
    if (summary.app_bytes > g_peak_app_bytes)
        g_peak_app_bytes = summary.app_bytes;

    // Separate app VMAs and DR internal ranges.
    std::vector<const raw_vma_t *> new_app;
    new_app.reserve(raw.size());
    g_dr_ranges.clear();
    for (const auto &r : raw) {
        if (r.is_dr)
            g_dr_ranges.push_back({ r.start_va, r.end_va });
        else
            new_app.push_back(&r);
    }
    std::sort(g_dr_ranges.begin(), g_dr_ranges.end(),
              [](const dr_range_t &a, const dr_range_t &b) {
                  return a.start_va < b.start_va;
              });

    std::vector<bool> old_matched(g_active_vmas.size(), false);
    std::vector<uint32_t> new_assigned_id(new_app.size(), 0);

    // Pass 1: Exact range + type + path match -> preserve VMA_ID.
    // (Also catches mprotect permission changes in-place.)
    for (size_t ni = 0; ni < new_app.size(); ++ni) {
        const raw_vma_t *nr = new_app[ni];
        for (size_t oi = 0; oi < g_active_vmas.size(); ++oi) {
            if (old_matched[oi])
                continue;
            const active_vma_t &oa = g_active_vmas[oi];
            if (oa.start_va == nr->start_va && oa.end_va == nr->end_va) {
                VMAProfile &prof = g_vma_profiles[oa.vma_id - 1];
                if (prof.type == nr->type && prof.path == nr->path) {
                    old_matched[oi] = true;
                    new_assigned_id[ni] = oa.vma_id;
                    if (prof.perms != nr->perms) {
                        prof.perms = nr->perms;
                        if (!is_initial)
                            g_vma_perm_changes++;
                    }
                    break;
                }
            }
        }
    }

    // Pass 2: In-place growth/shrink match (e.g. [heap] brk growth, [stack] downward
    // growth, or anonymous/file VMA anchored at the same start_va or end_va).
    for (size_t ni = 0; ni < new_app.size(); ++ni) {
        if (new_assigned_id[ni] != 0)
            continue;
        const raw_vma_t *nr = new_app[ni];
        for (size_t oi = 0; oi < g_active_vmas.size(); ++oi) {
            if (old_matched[oi])
                continue;
            const active_vma_t &oa = g_active_vmas[oi];
            VMAProfile &prof = g_vma_profiles[oa.vma_id - 1];
            if (prof.type == nr->type && prof.path == nr->path &&
                (oa.start_va == nr->start_va || oa.end_va == nr->end_va)) {
                old_matched[oi] = true;
                new_assigned_id[ni] = oa.vma_id;
                prof.start_va = nr->start_va;
                prof.end_va = nr->end_va;
                uint64_t sz = nr->end_va - nr->start_va;
                if (sz > prof.peak_size_bytes)
                    prof.peak_size_bytes = sz;
                if (prof.perms != nr->perms) {
                    prof.perms = nr->perms;
                    if (!is_initial)
                        g_vma_perm_changes++;
                }
                if (!is_initial)
                    g_vma_resizes++;
                break;
            }
        }
    }

    // Mark unmatched old VMAs as deleted and record their address ranges for reuse tracking.
    bool table_changed = is_initial;
    for (size_t oi = 0; oi < g_active_vmas.size(); ++oi) {
        if (!old_matched[oi]) {
            const active_vma_t &oa = g_active_vmas[oi];
            g_vma_profiles[oa.vma_id - 1].alive = false;
            g_deleted_vma_ranges.push_back({ oa.start_va, oa.end_va });
            if (!is_initial)
                g_vma_deletions++;
            table_changed = true;
        }
    }

    // Allocate brand-new VMA_IDs for newly created VMAs (including address-reused mappings!).
    std::vector<active_vma_t> next_active;
    next_active.reserve(new_app.size());
    for (size_t ni = 0; ni < new_app.size(); ++ni) {
        const raw_vma_t *nr = new_app[ni];
        uint32_t vid = new_assigned_id[ni];
        if (vid == 0) {
            vid = static_cast<uint32_t>(g_vma_profiles.size() + 1);
            VMAProfile prof;
            prof.vma_id = vid;
            prof.start_va = nr->start_va;
            prof.end_va = nr->end_va;
            prof.peak_size_bytes = nr->end_va - nr->start_va;
            prof.type = nr->type;
            prof.perms = nr->perms;
            prof.path = nr->path;
            prof.alive = true;
            g_vma_profiles.push_back(std::move(prof));
            if (!is_initial) {
                g_vma_creations++;
                if (overlaps_any_deleted(nr->start_va, nr->end_va))
                    g_vma_address_reuses++;
            }
            table_changed = true;
        }
        next_active.push_back({ nr->start_va, nr->end_va, vid });
    }

    std::sort(next_active.begin(), next_active.end(),
              [](const active_vma_t &a, const active_vma_t &b) {
                  return a.start_va < b.start_va;
              });

    if (next_active.size() != g_active_vmas.size()) {
        table_changed = true;
    } else if (!table_changed) {
        for (size_t i = 0; i < next_active.size(); ++i) {
            if (next_active[i].start_va != g_active_vmas[i].start_va ||
                next_active[i].end_va != g_active_vmas[i].end_va ||
                next_active[i].vma_id != g_active_vmas[i].vma_id) {
                table_changed = true;
                break;
            }
        }
    }

    g_active_vmas.swap(next_active);
    if (table_changed)
        g_vma_epoch++;

    dr_rwlock_write_unlock(g_vma_rwlock);
    return summary;
}

// Binary search active app VMAs. Caller MUST hold g_vma_rwlock (read or write).
static inline uint32_t
lookup_vma_locked(uint64_t addr, uint64_t *out_start = nullptr,
                  uint64_t *out_end = nullptr)
{
    size_t lo = 0;
    size_t hi = g_active_vmas.size();
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        if (g_active_vmas[mid].end_va <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < g_active_vmas.size() && addr >= g_active_vmas[lo].start_va &&
        addr < g_active_vmas[lo].end_va) {
        if (out_start != nullptr)
            *out_start = g_active_vmas[lo].start_va;
        if (out_end != nullptr)
            *out_end = g_active_vmas[lo].end_va;
        return g_active_vmas[lo].vma_id;
    }

    // Check if address lies in a DR internal mapping.
    lo = 0;
    hi = g_dr_ranges.size();
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        if (g_dr_ranges[mid].end_va <= addr)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo < g_dr_ranges.size() && addr >= g_dr_ranges[lo].start_va &&
        addr < g_dr_ranges[lo].end_va) {
        return kVmaIdDrInternal;
    }

    return kVmaIdUnmatched;
}

static uint32_t
lookup_vma_with_lazy_refresh(uint64_t addr)
{
    dr_rwlock_read_lock(g_vma_rwlock);
    uint32_t vid = lookup_vma_locked(addr);
    bool can_refresh = (vid == kVmaIdUnmatched && g_vma_lazy_refreshes < kMaxLazyRefreshes);
    dr_rwlock_read_unlock(g_vma_rwlock);

    if (can_refresh) {
        reconcile_vmas(false);
        dr_rwlock_write_lock(g_vma_rwlock);
        g_vma_lazy_refreshes++;
        vid = lookup_vma_locked(addr);
        dr_rwlock_write_unlock(g_vma_rwlock);
    }
    return vid;
}

// -----------------------------------------------------------------------------
// Memory Buffer Flush Callback (Runs In-Process Only Every 2048 Memory Refs)
// -----------------------------------------------------------------------------
static void
process_mem_buffer(per_thread_t *tdata, void *buf_base, size_t size)
{
    const mem_event_t *entries = static_cast<const mem_event_t *>(buf_base);
    size_t count = size / sizeof(mem_event_t);
    if (count == 0)
        return;

    const uint64_t window_size = op_window_instrs.get_value();
    const bool track_windows = (window_size > 0);
    if (track_windows) {
        tdata->flush_seq++;
        tdata->flush_active_vmas.clear();
    }

    dr_rwlock_read_lock(g_vma_rwlock);

    if (tdata->cached_epoch != g_vma_epoch) {
        for (size_t s = 0; s < kVmaCacheSlots; ++s)
            tdata->vma_cache[s] = { 0, 0, 0 };
        tdata->cached_epoch = g_vma_epoch;
    }

    uint64_t slot0_start = tdata->vma_cache[0].start_va;
    uint64_t slot0_end = tdata->vma_cache[0].end_va;
    uint32_t slot0_vid = tdata->vma_cache[0].vma_id;

    for (size_t i = 0; i < count; ++i) {
        const uint64_t addr = static_cast<uint64_t>(entries[i].addr);
        const uint64_t vpn = addr >> 12;
        const bool is_write = (entries[i].is_write != 0);
        const uint32_t ref_size = entries[i].size;

        if (is_write) {
            tdata->total_stores++;
            tdata->total_bytes_written += ref_size;
        } else {
            tdata->total_loads++;
            tdata->total_bytes_read += ref_size;
        }

        // Fast-path: check slot 0 directly (hits on the vast majority of consecutive refs).
        uint32_t vid = kVmaIdUnmatched;
        if (addr >= slot0_start && addr < slot0_end) {
            vid = slot0_vid;
        } else {
            bool cache_hit = false;
            for (size_t s = 1; s < kVmaCacheSlots; ++s) {
                if (addr >= tdata->vma_cache[s].start_va && addr < tdata->vma_cache[s].end_va) {
                    vid = tdata->vma_cache[s].vma_id;
                    cached_vma_slot_t hit_slot = tdata->vma_cache[s];
                    for (size_t k = s; k > 0; --k)
                        tdata->vma_cache[k] = tdata->vma_cache[k - 1];
                    tdata->vma_cache[0] = hit_slot;
                    slot0_start = hit_slot.start_va;
                    slot0_end = hit_slot.end_va;
                    slot0_vid = hit_slot.vma_id;
                    cache_hit = true;
                    break;
                }
            }

            if (!cache_hit) {
                uint64_t v_start = 0, v_end = 0;
                vid = lookup_vma_locked(addr, &v_start, &v_end);

                // Handle kernel stack auto-growth or late VMA visibility via bounded lazy refresh.
                if (vid == kVmaIdUnmatched && g_vma_lazy_refreshes < kMaxLazyRefreshes) {
                    dr_rwlock_read_unlock(g_vma_rwlock);
                    reconcile_vmas(false);
                    dr_rwlock_write_lock(g_vma_rwlock);
                    g_vma_lazy_refreshes++;
                    dr_rwlock_write_unlock(g_vma_rwlock);

                    dr_rwlock_read_lock(g_vma_rwlock);
                    for (size_t s = 0; s < kVmaCacheSlots; ++s)
                        tdata->vma_cache[s] = { 0, 0, 0 };
                    slot0_start = slot0_end = 0;
                    slot0_vid = 0;
                    tdata->cached_epoch = g_vma_epoch;
                    vid = lookup_vma_locked(addr, &v_start, &v_end);
                }

                if (vid != kVmaIdUnmatched && vid != kVmaIdDrInternal && v_end > v_start) {
                    for (size_t k = kVmaCacheSlots - 1; k > 0; --k)
                        tdata->vma_cache[k] = tdata->vma_cache[k - 1];
                    tdata->vma_cache[0] = { v_start, v_end, vid };
                    slot0_start = v_start;
                    slot0_end = v_end;
                    slot0_vid = vid;
                }
            }
        }

        // Attribute reference to per-thread VMA table (single hash lookup!).
        uint32_t slot_id = vid;
        if (vid == kVmaIdDrInternal) {
            if (is_write)
                tdata->dr_internal_writes++;
            else
                tdata->dr_internal_reads++;
            slot_id = kVmaIdUnmatched;
        } else if (vid == kVmaIdUnmatched) {
            if (is_write)
                tdata->unmatched_writes++;
            else
                tdata->unmatched_reads++;
            slot_id = kVmaIdUnmatched;
        }

        if (slot_id >= tdata->vma_data.size())
            tdata->vma_data.resize(static_cast<size_t>(slot_id) + 16);

        thread_vma_data_t &vdata = tdata->vma_data[slot_id];
        page_rw_t &ps = vdata.pages_4kb[vpn];
        if (is_write) {
            vdata.writes++;
            ps.writes++;
        } else {
            vdata.reads++;
            ps.reads++;
        }

        // Analytical fully-associative LRU VMA buffer lookup (Mattson stack, C=1,2,4,8,16).
        if (slot_id != kVmaIdUnmatched) {
            if (tdata->vma_lru_len > 0 && tdata->vma_lru_stack[0] == slot_id) {
                // Fast-path MRU hit (hits every capacity C >= 1).
                tdata->vma_lru_pos_hits[0]++;
            } else {
                size_t pos = 1;
                while (pos < tdata->vma_lru_len && tdata->vma_lru_stack[pos] != slot_id)
                    pos++;
                if (pos < tdata->vma_lru_len) {
                    // Hit at stack depth `pos` (hits every capacity C >= pos + 1).
                    tdata->vma_lru_pos_hits[pos]++;
                    for (size_t k = pos; k > 0; --k)
                        tdata->vma_lru_stack[k] = tdata->vma_lru_stack[k - 1];
                    tdata->vma_lru_stack[0] = slot_id;
                } else {
                    // Miss at all capacities <= 16: insert at MRU and evict LRU if full.
                    tdata->vma_lru_misses++;
                    size_t shift_end = (tdata->vma_lru_len < kVmaLruMaxCap)
                                           ? tdata->vma_lru_len++
                                           : (kVmaLruMaxCap - 1);
                    for (size_t k = shift_end; k > 0; --k)
                        tdata->vma_lru_stack[k] = tdata->vma_lru_stack[k - 1];
                    tdata->vma_lru_stack[0] = slot_id;
                }
            }
        }

        // Record distinct active app VMA in this flush for instruction-window tracking.
        if (track_windows && slot_id != kVmaIdUnmatched) {
            if (slot_id >= tdata->flush_vma_stamp.size())
                tdata->flush_vma_stamp.resize(static_cast<size_t>(slot_id) + 16, 0);
            if (tdata->flush_vma_stamp[slot_id] != tdata->flush_seq) {
                tdata->flush_vma_stamp[slot_id] = tdata->flush_seq;
                tdata->flush_active_vmas.push_back(slot_id);
            }
        }
    }

    dr_rwlock_read_unlock(g_vma_rwlock);

    // Record this flush's active VMAs into the current global instruction window.
    if (track_windows && !tdata->flush_active_vmas.empty()) {
        uint64_t win_idx = g_live_instr_count / window_size;
        dr_mutex_lock(g_window_lock);
        std::vector<uint32_t> &wv = g_window_vmas[win_idx];
        for (uint32_t vid : tdata->flush_active_vmas) {
            if (std::find(wv.begin(), wv.end(), vid) == wv.end())
                wv.push_back(vid);
        }
        dr_mutex_unlock(g_window_lock);
    }
}

static void
flush_thread_mem_buffer_now(void *drcontext)
{
    if (g_mem_buf == nullptr)
        return;
    per_thread_t *tdata = static_cast<per_thread_t *>(
        drmgr_get_tls_field(drcontext, g_tls_idx));
    if (tdata == nullptr)
        return;

    void *buf_base = drx_buf_get_buffer_base(drcontext, g_mem_buf);
    void *buf_ptr = drx_buf_get_buffer_ptr(drcontext, g_mem_buf);
    if (buf_base != nullptr && buf_ptr > buf_base) {
        size_t used = static_cast<size_t>(
            static_cast<byte *>(buf_ptr) - static_cast<byte *>(buf_base));
        process_mem_buffer(tdata, buf_base, used);
        drx_buf_set_buffer_ptr(drcontext, g_mem_buf, buf_base);
    }
}

static void
mem_buf_full_cb(void *drcontext, void *buf_base, size_t size)
{
    per_thread_t *tdata = static_cast<per_thread_t *>(
        drmgr_get_tls_field(drcontext, g_tls_idx));
    if (tdata != nullptr && size > 0)
        process_mem_buffer(tdata, buf_base, size);
}

// -----------------------------------------------------------------------------
// Syscall Hooks for VMA Mutations (mmap / munmap / mremap / brk / mprotect)
// -----------------------------------------------------------------------------
static bool
event_filter_syscall(void *drcontext, int sysnum)
{
    (void)drcontext;
#ifdef LINUX
    switch (sysnum) {
#    ifdef SYS_mmap
    case SYS_mmap:
#    endif
#    ifdef SYS_munmap
    case SYS_munmap:
#    endif
#    ifdef SYS_mremap
    case SYS_mremap:
#    endif
#    ifdef SYS_brk
    case SYS_brk:
#    endif
#    ifdef SYS_mprotect
    case SYS_mprotect:
#    endif
        return true;
    default:
        return false;
    }
#else
    (void)sysnum;
    return false;
#endif
}

static bool
event_pre_syscall(void *drcontext, int sysnum)
{
#ifdef LINUX
    // Flush calling thread's buffered memory references BEFORE the VMA map changes,
    // so prior accesses are attributed to the pre-syscall VMA (critical for munmap/mremap).
    switch (sysnum) {
#    ifdef SYS_mmap
    case SYS_mmap:
#    endif
#    ifdef SYS_munmap
    case SYS_munmap:
#    endif
#    ifdef SYS_mremap
    case SYS_mremap:
#    endif
#    ifdef SYS_brk
    case SYS_brk:
#    endif
#    ifdef SYS_mprotect
    case SYS_mprotect:
#    endif
        flush_thread_mem_buffer_now(drcontext);
        break;
    default:
        break;
    }
#else
    (void)drcontext;
    (void)sysnum;
#endif
    return true;
}

static void
event_post_syscall(void *drcontext, int sysnum)
{
    (void)drcontext;
#ifdef LINUX
    bool mutated = false;
    dr_rwlock_write_lock(g_vma_rwlock);
    switch (sysnum) {
#    ifdef SYS_mmap
    case SYS_mmap:
        g_mmap_syscalls++;
        mutated = true;
        break;
#    endif
#    ifdef SYS_munmap
    case SYS_munmap:
        g_munmap_syscalls++;
        mutated = true;
        break;
#    endif
#    ifdef SYS_mremap
    case SYS_mremap:
        g_mremap_syscalls++;
        mutated = true;
        break;
#    endif
#    ifdef SYS_brk
    case SYS_brk:
        g_brk_syscalls++;
        mutated = true;
        break;
#    endif
#    ifdef SYS_mprotect
    case SYS_mprotect:
        g_mprotect_syscalls++;
        mutated = true;
        break;
#    endif
    default:
        break;
    }
    dr_rwlock_write_unlock(g_vma_rwlock);

    if (mutated)
        reconcile_vmas(false);
#else
    (void)sysnum;
#endif
}

// -----------------------------------------------------------------------------
// Thread Lifecycle Events
// -----------------------------------------------------------------------------
static void
event_thread_init(void *drcontext)
{
    per_thread_t *tdata = new per_thread_t();
    tdata->vma_data.resize(64);
    tdata->flush_vma_stamp.resize(64, 0);
    tdata->flush_active_vmas.reserve(16);
    drmgr_set_tls_field(drcontext, g_tls_idx, tdata);
}

static void
event_thread_exit(void *drcontext)
{
    per_thread_t *tdata = static_cast<per_thread_t *>(
        drmgr_get_tls_field(drcontext, g_tls_idx));
    if (tdata == nullptr)
        return;

    // drx_buf's thread-exit callback (priority DRMGR_PRIORITY_THREAD_EXIT_DRX_BUF)
    // has already flushed remaining buffered entries into mem_buf_full_cb().
    dr_mutex_lock(g_data_lock);
    g_total_loads += tdata->total_loads;
    g_total_stores += tdata->total_stores;
    g_total_bytes_read += tdata->total_bytes_read;
    g_total_bytes_written += tdata->total_bytes_written;
    g_unmatched_reads += tdata->unmatched_reads;
    g_unmatched_writes += tdata->unmatched_writes;
    g_dr_internal_reads += tdata->dr_internal_reads;
    g_dr_internal_writes += tdata->dr_internal_writes;
    for (size_t p = 0; p < kVmaLruMaxCap; ++p)
        g_vma_lru_pos_hits[p] += tdata->vma_lru_pos_hits[p];
    g_vma_lru_misses += tdata->vma_lru_misses;

    // Merge per-thread VMA page tables into global page table AND global VMAProfiles.
    dr_rwlock_write_lock(g_vma_rwlock);
    for (size_t vid = 0; vid < tdata->vma_data.size(); ++vid) {
        const thread_vma_data_t &tv = tdata->vma_data[vid];
        if (tv.reads == 0 && tv.writes == 0)
            continue;

        for (const auto &kv : tv.pages_4kb) {
            page_stats_t &gd = g_data_pages[kv.first];
            gd.reads += kv.second.reads;
            gd.writes += kv.second.writes;
        }

        if (vid >= 1 && vid <= g_vma_profiles.size()) {
            VMAProfile &vp = g_vma_profiles[vid - 1];
            vp.read_refs += tv.reads;
            vp.write_refs += tv.writes;
            for (const auto &kv : tv.pages_4kb)
                vp.freq_4kb[kv.first] += kv.second.total();
        }
    }
    dr_rwlock_write_unlock(g_vma_rwlock);
    dr_mutex_unlock(g_data_lock);

    delete tdata;
    drmgr_set_tls_field(drcontext, g_tls_idx, nullptr);
}

// -----------------------------------------------------------------------------
// Instrumentation Phases: App2App -> Analysis -> Insertion
// -----------------------------------------------------------------------------
static dr_emit_flags_t
event_bb_app2app(void *drcontext, void *tag, instrlist_t *bb,
                 bool for_trace, bool translating)
{
    (void)tag;
    (void)for_trace;
    (void)translating;
    if (!op_no_mem.get_value()) {
        if (!drutil_expand_rep_string(drcontext, bb))
            DR_ASSERT(false);
        if (!drx_expand_scatter_gather(drcontext, bb, nullptr))
            DR_ASSERT(false);
    }
    return DR_EMIT_DEFAULT;
}

static dr_emit_flags_t
event_bb_analysis(void *drcontext, void *tag, instrlist_t *bb,
                  bool for_trace, bool translating, void **user_data)
{
    (void)drcontext;
    (void)tag;
    (void)for_trace;

    if (translating) {
        // Compute the exact app instruction count (no heap allocation, no lock)
        // so event_bb_insert emits the identical immediate size during PC translation.
        uintptr_t n_app = 0;
        bool in_emu = false;
        for (instr_t *instr = instrlist_first(bb); instr != nullptr;
             instr = instr_get_next(instr)) {
            if (drmgr_is_emulation_start(instr)) {
                emulated_instr_t em;
                em.size = sizeof(em);
                if (drmgr_get_emulated_instr_data(instr, &em) && em.instr != nullptr)
                    n_app++;
                in_emu = true;
                continue;
            }
            if (drmgr_is_emulation_end(instr)) {
                in_emu = false;
                continue;
            }
            if (!in_emu && instr_is_app(instr))
                n_app++;
        }
        *user_data = reinterpret_cast<void *>(n_app);
        return DR_EMIT_DEFAULT;
    }

    bb_info_t *info = new bb_info_t();
    std::unordered_map<int, uint32_t> op_map;
    // Key: (vpn_4k -> (vma_id, count))
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> code_pg_map;

    uint64_t last_vpn = UINT64_MAX;
    uint32_t last_vid = kVmaIdUnmatched;

    auto record_app_instr = [&](instr_t *ins, app_pc pc) {
        info->num_instrs++;
        InstrCategory cat = classify_instruction(ins);
        info->cat_counts[cat]++;
        op_map[instr_get_opcode(ins)]++;
        if (pc != nullptr) {
            uint64_t addr = reinterpret_cast<uintptr_t>(pc);
            uint64_t vpn = addr >> 12;
            uint32_t vid = last_vid;
            if (vpn != last_vpn) {
                vid = lookup_vma_with_lazy_refresh(addr);
                last_vpn = vpn;
                last_vid = vid;
            }
            auto &entry = code_pg_map[vpn];
            entry.first = vid;
            entry.second++;
        }
    };

    bool in_emulation = false;
    for (instr_t *instr = instrlist_first(bb); instr != nullptr;
         instr = instr_get_next(instr)) {
        if (drmgr_is_emulation_start(instr)) {
            emulated_instr_t em;
            em.size = sizeof(em);
            if (drmgr_get_emulated_instr_data(instr, &em) && em.instr != nullptr)
                record_app_instr(em.instr, em.pc);
            in_emulation = true;
            continue;
        }
        if (drmgr_is_emulation_end(instr)) {
            in_emulation = false;
            continue;
        }
        if (!in_emulation && instr_is_app(instr))
            record_app_instr(instr, instr_get_app_pc(instr));
    }

    info->opcode_counts.assign(op_map.begin(), op_map.end());
    info->code_pages.reserve(code_pg_map.size());
    for (const auto &kv : code_pg_map)
        info->code_pages.push_back({ kv.second.first, kv.first, kv.second.second });

    dr_mutex_lock(g_bb_lock);
    g_bbs.push_back(info);
    dr_mutex_unlock(g_bb_lock);

    *user_data = info;
    return DR_EMIT_DEFAULT;
}

static void
instrument_mem_operand(void *drcontext, instrlist_t *ilist, instr_t *where,
                       opnd_t ref, bool is_write)
{
    reg_id_t reg_ptr = DR_REG_NULL;
    reg_id_t reg_addr = DR_REG_NULL;

    if (drreg_reserve_register(drcontext, ilist, where, nullptr, &reg_ptr) !=
            DRREG_SUCCESS ||
        drreg_reserve_register(drcontext, ilist, where, nullptr, &reg_addr) !=
            DRREG_SUCCESS) {
        DR_ASSERT(false);
        return;
    }

    bool ok = drutil_insert_get_mem_addr(drcontext, ilist, where, ref, reg_addr, reg_ptr);
    if (ok) {
        uint32_t ref_size = drutil_opnd_mem_size_in_bytes(ref, where);

        drx_buf_insert_load_buf_ptr(drcontext, g_mem_buf, ilist, where, reg_ptr);

        // Store offset 0 (addr) FIRST so guard-page overflow faults cleanly before any partial writes.
        drx_buf_insert_buf_store(drcontext, g_mem_buf, ilist, where, reg_ptr,
                                 DR_REG_NULL, opnd_create_reg(reg_addr), OPSZ_PTR,
                                 static_cast<short>(offsetof(mem_event_t, addr)));
        drx_buf_insert_buf_store(drcontext, g_mem_buf, ilist, where, reg_ptr,
                                 reg_addr, OPND_CREATE_INT32(is_write ? 1 : 0), OPSZ_4,
                                 static_cast<short>(offsetof(mem_event_t, is_write)));
        drx_buf_insert_buf_store(drcontext, g_mem_buf, ilist, where, reg_ptr,
                                 reg_addr, OPND_CREATE_INT32(static_cast<int>(ref_size)),
                                 OPSZ_4, static_cast<short>(offsetof(mem_event_t, size)));

        drx_buf_insert_update_buf_ptr(drcontext, g_mem_buf, ilist, where, reg_ptr,
                                      reg_addr, static_cast<ushort>(sizeof(mem_event_t)));
    }

    drreg_unreserve_register(drcontext, ilist, where, reg_addr);
    drreg_unreserve_register(drcontext, ilist, where, reg_ptr);
}

static dr_emit_flags_t
event_bb_insert(void *drcontext, void *tag, instrlist_t *bb, instr_t *instr,
                bool for_trace, bool translating, void *user_data)
{
    (void)tag;
    (void)for_trace;
    (void)translating;

    bb_info_t *info = translating ? nullptr : static_cast<bb_info_t *>(user_data);

    // 1. Once per basic block (at the first instruction), increment BB execution count.
    if (drmgr_is_first_instr(drcontext, instr)) {
        uint64_t *counter_ptr = (info != nullptr) ? &info->exec_count : &g_translate_dummy;
        drx_insert_counter_update(
            drcontext, bb, instr,
            static_cast<dr_spill_slot_t>(SPILL_SLOT_MAX + 1),
            IF_AARCHXX_OR_RISCV64_(static_cast<dr_spill_slot_t>(SPILL_SLOT_MAX + 1))
                counter_ptr,
            1,
            DRX_COUNTER_64BIT | IF_X86_ELSE(DRX_COUNTER_LOCK, 0));

        // Increment live instruction counter for active-VMA window tracking (only when memory
        // profiling and windowing are both enabled; zero overhead in --no-mem mode).
        if (!op_no_mem.get_value() && op_window_instrs.get_value() > 0) {
            uint64_t n_app = translating
                                 ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(user_data))
                                 : (info != nullptr ? static_cast<uint64_t>(info->num_instrs) : 0);
            int delta = (n_app > 0) ? static_cast<int>(n_app) : 1;
            uint64_t *live_ptr = (info != nullptr) ? &g_live_instr_count : &g_translate_dummy;
            drx_insert_counter_update(
                drcontext, bb, instr,
                static_cast<dr_spill_slot_t>(SPILL_SLOT_MAX + 1),
                IF_AARCHXX_OR_RISCV64_(static_cast<dr_spill_slot_t>(SPILL_SLOT_MAX + 1))
                    live_ptr,
                delta,
                DRX_COUNTER_64BIT);
        }
    }

    // 2. If memory profiling is enabled, instrument memory operands.
    if (!op_no_mem.get_value() && instr_is_app(instr)) {
        if (instr_reads_memory(instr)) {
            int nsrcs = instr_num_srcs(instr);
            for (int i = 0; i < nsrcs; ++i) {
                opnd_t op = instr_get_src(instr, i);
                if (opnd_is_memory_reference(op))
                    instrument_mem_operand(drcontext, bb, instr, op, false);
            }
        }
        if (instr_writes_memory(instr)) {
            int ndsts = instr_num_dsts(instr);
            for (int i = 0; i < ndsts; ++i) {
                opnd_t op = instr_get_dst(instr, i);
                if (opnd_is_memory_reference(op))
                    instrument_mem_operand(drcontext, bb, instr, op, true);
            }
        }
    }

    return DR_EMIT_DEFAULT;
}

// -----------------------------------------------------------------------------
// Analytics Helpers (Top-K Concentration, Percentiles, Formatting)
// -----------------------------------------------------------------------------
static constexpr std::array<size_t, 7> kTopKValues = { 1, 2, 4, 8, 16, 32, 64 };

static std::string
format_bytes(uint64_t bytes)
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    if (bytes >= (1ULL << 30))
        oss << (static_cast<double>(bytes) / static_cast<double>(1ULL << 30)) << " GiB";
    else if (bytes >= (1ULL << 20))
        oss << (static_cast<double>(bytes) / static_cast<double>(1ULL << 20)) << " MiB";
    else if (bytes >= (1ULL << 10))
        oss << (static_cast<double>(bytes) / static_cast<double>(1ULL << 10)) << " KiB";
    else
        oss << bytes << " B";
    return oss.str();
}

static inline double
pct(uint64_t num, uint64_t den)
{
    return den > 0 ? (100.0 * static_cast<double>(num) / static_cast<double>(den)) : 0.0;
}

// Returns Top-K share (in percent, 0..100) for K in {1,2,4,8,16,32,64} from a frequency map.
static std::array<double, 7>
compute_topk_shares_pct(const std::unordered_map<uint64_t, uint64_t> &freq_map,
                        uint64_t total_refs)
{
    std::array<double, 7> shares = {};
    if (total_refs == 0 || freq_map.empty())
        return shares;

    std::vector<uint64_t> counts;
    counts.reserve(freq_map.size());
    for (const auto &kv : freq_map)
        counts.push_back(kv.second);

    const size_t max_k = std::min<size_t>(64, counts.size());
    std::partial_sort(counts.begin(), counts.begin() + static_cast<ptrdiff_t>(max_k),
                      counts.end(), std::greater<uint64_t>());

    uint64_t prefix = 0;
    size_t ki = 0;
    for (size_t i = 0; i < max_k; ++i) {
        prefix += counts[i];
        while (ki < kTopKValues.size() && (i + 1) == kTopKValues[ki]) {
            shares[ki] = pct(prefix, total_refs);
            ki++;
        }
    }
    // If unique regions < K, top-K covers 100% of refs in this map.
    while (ki < kTopKValues.size()) {
        shares[ki] = pct(prefix, total_refs);
        ki++;
    }
    return shares;
}

// Linear-interpolated percentile (p in [0.0, 100.0]) on a sorted non-empty vector.
static double
compute_percentile(const std::vector<uint64_t> &sorted, double p)
{
    if (sorted.empty())
        return 0.0;
    if (sorted.size() == 1)
        return static_cast<double>(sorted[0]);
    double idx = (p / 100.0) * static_cast<double>(sorted.size() - 1);
    size_t lo = static_cast<size_t>(std::floor(idx));
    size_t hi = static_cast<size_t>(std::ceil(idx));
    double frac = idx - static_cast<double>(lo);
    return static_cast<double>(sorted[lo]) * (1.0 - frac) +
           static_cast<double>(sorted[hi]) * frac;
}

static size_t
count_union_keys(const std::unordered_map<uint64_t, uint64_t> &a,
                 const std::unordered_map<uint64_t, uint64_t> &b)
{
    if (a.empty())
        return b.size();
    if (b.empty())
        return a.size();
    size_t total = a.size();
    for (const auto &kv : b) {
        if (a.find(kv.first) == a.end())
            total++;
    }
    return total;
}

static std::string
csv_escape(const std::string &s)
{
    if (s.find_first_of(",\"\n\r") == std::string::npos)
        return s;
    std::string out = "\"";
    for (char c : s) {
        if (c == '"')
            out += "\"\"";
        else
            out += c;
    }
    out += "\"";
    return out;
}

// -----------------------------------------------------------------------------
// Report & CSV Emission at Process Exit
// -----------------------------------------------------------------------------
static void
event_exit(void)
{
    // Capture final VMA snapshot before tearing down.
    vma_snapshot_summary_t final_vma = reconcile_vmas(false);

    // 1. Aggregate basic-block statistics (instructions, categories, opcodes, code pages,
    //    and per-VMA code references/pages).
    uint64_t total_instrs = 0;
    uint64_t total_bb_execs = 0;
    uint64_t unique_bbs_executed = 0;
    uint64_t unmatched_instr_refs = 0;
    uint64_t dr_internal_instr_refs = 0;
    uint64_t cat_totals[CAT_COUNT] = {};
    std::unordered_map<int, uint64_t> opcode_totals;
    std::unordered_map<uint64_t, uint64_t> code_pages_4k;

    for (bb_info_t *bb : g_bbs) {
        if (bb->exec_count > 0) {
            unique_bbs_executed++;
            total_bb_execs += bb->exec_count;
            total_instrs += bb->exec_count * bb->num_instrs;
            for (int c = 0; c < CAT_COUNT; ++c) {
                if (bb->cat_counts[c] > 0)
                    cat_totals[c] += bb->exec_count * bb->cat_counts[c];
            }
            for (const auto &kv : bb->opcode_counts)
                opcode_totals[kv.first] += bb->exec_count * kv.second;
            for (const auto &cp : bb->code_pages) {
                uint64_t refs = bb->exec_count * cp.count;
                code_pages_4k[cp.vpn_4k] += refs;
                if (cp.vma_id == kVmaIdDrInternal) {
                    dr_internal_instr_refs += refs;
                } else if (cp.vma_id >= 1 && cp.vma_id <= g_vma_profiles.size()) {
                    VMAProfile &vp = g_vma_profiles[cp.vma_id - 1];
                    vp.instruction_refs += refs;
                    vp.code_freq_4kb[cp.vpn_4k] += refs;
                } else {
                    unmatched_instr_refs += refs;
                }
            }
        }
        delete bb;
    }
    g_bbs.clear();

    // 2. Build multi-granularity global maps separately for code, data, and union:
    //    4KB (VA>>12), 32KB (VA>>15), 2MB (VA>>21), 1GB (VA>>30).
    std::unordered_map<uint64_t, page_stats_t> all_pages_4k = g_data_pages;
    for (const auto &kv : code_pages_4k)
        all_pages_4k[kv.first].code_fetches += kv.second;

    std::unordered_map<uint64_t, uint64_t> data_4k_freq, data_32k_freq, data_2m_freq, data_1g_freq;
    std::unordered_map<uint64_t, uint64_t> code_32k_freq, code_2m_freq, code_1g_freq;
    std::unordered_map<uint64_t, page_stats_t> all_pages_32k, all_pages_2m, all_pages_1g;
    std::unordered_map<uint64_t, page_stats_t> data_pages_2m;

    for (const auto &kv : all_pages_4k) {
        const uint64_t vpn4k = kv.first;
        const uint64_t vpn32k = vpn4k >> 3;  // VA >> 15
        const uint64_t vpn2m = vpn4k >> 9;   // VA >> 21
        const uint64_t vpn1g = vpn4k >> 18;  // VA >> 30
        const uint64_t drefs = kv.second.total_data();
        const uint64_t crefs = kv.second.code_fetches;

        auto accum_all = [&](std::unordered_map<uint64_t, page_stats_t> &m, uint64_t k) {
            page_stats_t &p = m[k];
            p.reads += kv.second.reads;
            p.writes += kv.second.writes;
            p.code_fetches += crefs;
        };
        accum_all(all_pages_32k, vpn32k);
        accum_all(all_pages_2m, vpn2m);
        accum_all(all_pages_1g, vpn1g);

        if (drefs > 0) {
            data_4k_freq[vpn4k] += drefs;
            data_32k_freq[vpn32k] += drefs;
            data_2m_freq[vpn2m] += drefs;
            data_1g_freq[vpn1g] += drefs;

            page_stats_t &dp2m = data_pages_2m[vpn2m];
            dp2m.reads += kv.second.reads;
            dp2m.writes += kv.second.writes;
        }
        if (crefs > 0) {
            code_32k_freq[vpn32k] += crefs;
            code_2m_freq[vpn2m] += crefs;
            code_1g_freq[vpn1g] += crefs;
        }
    }

    // 3. Fold per-VMA 4KB maps into 32KB, 2MB, and 1GB (separately for code and data).
    uint64_t vmas_touched_code = 0;
    uint64_t vmas_touched_data = 0;
    uint64_t vmas_touched_union = 0;
    for (auto &vp : g_vma_profiles) {
        bool has_code = (vp.instruction_refs > 0);
        bool has_data = (vp.data_refs() > 0);
        if (has_code)
            vmas_touched_code++;
        if (has_data)
            vmas_touched_data++;
        if (has_code || has_data)
            vmas_touched_union++;

        for (const auto &kv : vp.freq_4kb) {
            vp.freq_32kb[kv.first >> 3] += kv.second;
            vp.freq_2mb[kv.first >> 9] += kv.second;
            vp.freq_1gb[kv.first >> 18] += kv.second;
        }
        for (const auto &kv : vp.code_freq_4kb) {
            vp.code_freq_32kb[kv.first >> 3] += kv.second;
            vp.code_freq_2mb[kv.first >> 9] += kv.second;
            vp.code_freq_1gb[kv.first >> 18] += kv.second;
        }
    }

    const uint64_t total_data_refs = g_total_loads + g_total_stores;
    const uint64_t total_all_refs = total_instrs + total_data_refs;
    const uint64_t unmatched_data_refs = g_unmatched_reads + g_unmatched_writes;
    const uint64_t dr_internal_data_refs = g_dr_internal_reads + g_dr_internal_writes;

    // 4. Compute global Top-K shares at 4KB, 32KB, 2MB, 1GB, and VMA.
    std::unordered_map<uint64_t, uint64_t> vma_data_freq;
    for (const auto &vp : g_vma_profiles) {
        if (vp.data_refs() > 0)
            vma_data_freq[vp.vma_id] = vp.data_refs();
    }
    const auto g_topk_4kb = compute_topk_shares_pct(data_4k_freq, total_data_refs);
    const auto g_topk_32kb = compute_topk_shares_pct(data_32k_freq, total_data_refs);
    const auto g_topk_2mb = compute_topk_shares_pct(data_2m_freq, total_data_refs);
    const auto g_topk_1gb = compute_topk_shares_pct(data_1g_freq, total_data_refs);
    const auto g_topk_vma = compute_topk_shares_pct(vma_data_freq, total_data_refs);

    // 5. Compute active VMA working-set window statistics.
    const uint64_t window_size = op_window_instrs.get_value();
    const bool windows_enabled = (!op_no_mem.get_value() && window_size > 0);
    uint64_t windows_total = 0;
    uint64_t windows_complete = 0;
    uint64_t windows_with_data = 0;
    double win_avg = 0.0, win_median = 0.0, win_p95 = 0.0, win_p99 = 0.0;
    uint64_t win_min = 0, win_max = 0;
    uint64_t win_hist[8] = {}; // 0, 1, 2, 3, 4, 5-8, 9-16, >16

    if (windows_enabled && total_instrs > 0) {
        windows_complete = total_instrs / window_size;
        windows_total = (total_instrs + window_size - 1) / window_size;

        // Include any max recorded window_idx if g_live_instr_count slightly exceeded total_instrs.
        uint64_t max_seen_win = 0;
        for (const auto &kv : g_window_vmas) {
            if (kv.first > max_seen_win)
                max_seen_win = kv.first;
        }
        if (!g_window_vmas.empty() && max_seen_win + 1 > windows_total)
            windows_total = max_seen_win + 1;

        std::vector<uint64_t> counts(static_cast<size_t>(windows_total), 0);
        uint64_t sum_active = 0;
        for (const auto &kv : g_window_vmas) {
            if (kv.first < windows_total) {
                uint64_t c = static_cast<uint64_t>(kv.second.size());
                counts[static_cast<size_t>(kv.first)] = c;
                if (c > 0)
                    windows_with_data++;
                sum_active += c;
            }
        }

        for (uint64_t c : counts) {
            if (c == 0)
                win_hist[0]++;
            else if (c <= 4)
                win_hist[c]++;
            else if (c <= 8)
                win_hist[5]++;
            else if (c <= 16)
                win_hist[6]++;
            else
                win_hist[7]++;
        }

        std::sort(counts.begin(), counts.end());
        win_min = counts.front();
        win_max = counts.back();
        win_avg = static_cast<double>(sum_active) / static_cast<double>(counts.size());
        win_median = compute_percentile(counts, 50.0);
        win_p95 = compute_percentile(counts, 95.0);
        win_p99 = compute_percentile(counts, 99.0);
    }

    // 6. Sort hot 4KB/2MB/code pages and opcodes (preserving all existing sections!).
    struct hot_page_t {
        uint64_t vpn;
        page_stats_t st;
    };
    std::vector<hot_page_t> hot_4k;
    hot_4k.reserve(g_data_pages.size());
    for (const auto &kv : g_data_pages)
        hot_4k.push_back({ kv.first, kv.second });
    std::sort(hot_4k.begin(), hot_4k.end(), [](const hot_page_t &a, const hot_page_t &b) {
        return a.st.total_data() > b.st.total_data();
    });

    std::vector<hot_page_t> hot_2m;
    hot_2m.reserve(data_pages_2m.size());
    for (const auto &kv : data_pages_2m)
        hot_2m.push_back({ kv.first, kv.second });
    std::sort(hot_2m.begin(), hot_2m.end(), [](const hot_page_t &a, const hot_page_t &b) {
        return a.st.total_data() > b.st.total_data();
    });

    std::vector<std::pair<uint64_t, uint64_t>> hot_code_4k(code_pages_4k.begin(),
                                                           code_pages_4k.end());
    std::sort(hot_code_4k.begin(), hot_code_4k.end(),
              [](const std::pair<uint64_t, uint64_t> &a,
                 const std::pair<uint64_t, uint64_t> &b) { return a.second > b.second; });

    auto sum_top_n_4k = [&](size_t n) -> uint64_t {
        uint64_t s = 0;
        size_t lim = std::min(n, hot_4k.size());
        for (size_t i = 0; i < lim; ++i)
            s += hot_4k[i].st.total_data();
        return s;
    };

    std::unordered_map<std::string, uint64_t> mnemonic_totals;
    for (const auto &kv : opcode_totals) {
        const char *name = decode_opcode_name(kv.first);
        mnemonic_totals[name != nullptr ? name : "unknown"] += kv.second;
    }
    std::vector<std::pair<std::string, uint64_t>> sorted_ops(mnemonic_totals.begin(),
                                                             mnemonic_totals.end());
    std::sort(sorted_ops.begin(), sorted_ops.end(),
              [](const std::pair<std::string, uint64_t> &a,
                 const std::pair<std::string, uint64_t> &b) {
                  return a.second > b.second;
              });

    // Sort VMAs by data_refs descending, then instruction_refs descending, then vma_id.
    std::vector<const VMAProfile *> sorted_vmas;
    sorted_vmas.reserve(g_vma_profiles.size());
    for (const auto &vp : g_vma_profiles) {
        if (vp.data_refs() > 0 || vp.instruction_refs > 0)
            sorted_vmas.push_back(&vp);
    }
    std::sort(sorted_vmas.begin(), sorted_vmas.end(),
              [](const VMAProfile *a, const VMAProfile *b) {
                  if (a->data_refs() != b->data_refs())
                      return a->data_refs() > b->data_refs();
                  if (a->instruction_refs != b->instruction_refs)
                      return a->instruction_refs > b->instruction_refs;
                  return a->vma_id < b->vma_id;
              });

    // 7. Build structured report.
    std::ostringstream out;
    out << std::fixed << std::setprecision(4);

    out << "================================================================================\n";
    out << " DRPROFILE: IN-PROCESS WORKLOAD INSTRUMENTATION REPORT\n";
    out << "================================================================================\n";
    out << "total_instructions, " << total_instrs << "\n";
    out << "total_bb_executions, " << total_bb_execs << "\n";
    out << "unique_bbs_executed, " << unique_bbs_executed << "\n";
    out << "avg_bb_size, "
        << (total_bb_execs > 0
                ? (static_cast<double>(total_instrs) / static_cast<double>(total_bb_execs))
                : 0.0)
        << "\n";
    out << "total_references, " << total_all_refs << "\n";
    out << "total_data_references, " << total_data_refs << "\n";
    out << "data_loads, " << g_total_loads << "\n";
    out << "data_stores, " << g_total_stores << "\n";
    out << "bytes_read, " << g_total_bytes_read << "\n";
    out << "bytes_written, " << g_total_bytes_written << "\n";
    out << "memory_profiling_enabled, " << (op_no_mem.get_value() ? 0 : 1) << "\n";

    out << "--------------------------------------------------------------------------------\n";
    out << "[PAGES SUMMARY]\n";
    out << "unique_4kb_pages_total, " << all_pages_4k.size() << "\n";
    out << "unique_4kb_pages_data, " << g_data_pages.size() << "\n";
    out << "unique_4kb_pages_code, " << code_pages_4k.size() << "\n";
    out << "unique_4kb_footprint_data, " << format_bytes(g_data_pages.size() * 4096ULL)
        << "\n";
    out << "unique_4kb_footprint_total, " << format_bytes(all_pages_4k.size() * 4096ULL)
        << "\n";
    out << "unique_32kb_regions_total, " << all_pages_32k.size() << "\n";
    out << "unique_32kb_regions_data, " << data_32k_freq.size() << "\n";
    out << "unique_32kb_regions_code, " << code_32k_freq.size() << "\n";
    out << "unique_2mb_pages_total, " << all_pages_2m.size() << "\n";
    out << "unique_2mb_pages_data, " << data_pages_2m.size() << "\n";
    out << "unique_2mb_pages_code, " << code_2m_freq.size() << "\n";
    out << "unique_1gb_regions_total, " << all_pages_1g.size() << "\n";
    out << "unique_1gb_regions_data, " << data_1g_freq.size() << "\n";
    out << "unique_1gb_regions_code, " << code_1g_freq.size() << "\n";
    out << "unique_vmas_touched_total, " << vmas_touched_union << "\n";
    out << "unique_vmas_touched_data, " << vmas_touched_data << "\n";
    out << "unique_vmas_touched_code, " << vmas_touched_code << "\n";
    if (total_data_refs > 0) {
        out << "hot_pages_top10_share_pct, " << pct(sum_top_n_4k(10), total_data_refs)
            << "\n";
        out << "hot_pages_top100_share_pct, " << pct(sum_top_n_4k(100), total_data_refs)
            << "\n";
        out << "hot_pages_top1000_share_pct, " << pct(sum_top_n_4k(1000), total_data_refs)
            << "\n";
    }

    out << "--------------------------------------------------------------------------------\n";
    out << "[GRANULARITY SUMMARY]\n";
    out << "GRANULARITY, CODE_UNIQUE, DATA_UNIQUE, UNION_UNIQUE, "
           "TOP1_DATA_PCT, TOP2_DATA_PCT, TOP4_DATA_PCT, TOP8_DATA_PCT, "
           "TOP16_DATA_PCT, TOP32_DATA_PCT, TOP64_DATA_PCT\n";
    auto emit_gran_row = [&](const char *gname, size_t cu, size_t du, size_t uu,
                             const std::array<double, 7> &tk) {
        out << gname << ", " << cu << ", " << du << ", " << uu;
        for (size_t i = 0; i < 7; ++i)
            out << ", " << tk[i];
        out << "\n";
    };
    emit_gran_row("4KB", code_pages_4k.size(), g_data_pages.size(), all_pages_4k.size(),
                  g_topk_4kb);
    emit_gran_row("32KB", code_32k_freq.size(), data_32k_freq.size(), all_pages_32k.size(),
                  g_topk_32kb);
    emit_gran_row("2MB", code_2m_freq.size(), data_2m_freq.size(), all_pages_2m.size(),
                  g_topk_2mb);
    emit_gran_row("1GB", code_1g_freq.size(), data_1g_freq.size(), all_pages_1g.size(),
                  g_topk_1gb);
    emit_gran_row("VMA", vmas_touched_code, vmas_touched_data, vmas_touched_union,
                  g_topk_vma);

    out << "--------------------------------------------------------------------------------\n";
    out << "[VIRTUAL MEMORY AREAS (VMA)]\n";
    out << "vma_initial_app_count, " << g_initial_vma.app_vmas << "\n";
    out << "vma_peak_app_count, " << g_peak_vma.app_vmas << "\n";
    out << "vma_final_app_count, " << final_vma.app_vmas << "\n";
    out << "vma_total_lifetime_count, " << g_vma_profiles.size() << "\n";
    out << "vma_final_total_including_dr, " << final_vma.total_vmas << "\n";
    out << "vma_final_anon_count, " << final_vma.anon_vmas << "\n";
    out << "vma_final_heap_count, " << final_vma.heap_vmas << "\n";
    out << "vma_final_stack_count, " << final_vma.stack_vmas << "\n";
    out << "vma_final_file_count, " << final_vma.file_vmas << "\n";
    out << "vma_final_special_count, " << final_vma.special_vmas << "\n";
    out << "vma_peak_app_mapped_bytes, " << g_peak_app_bytes << " ("
        << format_bytes(g_peak_app_bytes) << ")\n";
    out << "vma_final_app_mapped_bytes, " << final_vma.app_bytes << " ("
        << format_bytes(final_vma.app_bytes) << ")\n";
    out << "vma_syscalls_mmap, " << g_mmap_syscalls << "\n";
    out << "vma_syscalls_munmap, " << g_munmap_syscalls << "\n";
    out << "vma_syscalls_mremap, " << g_mremap_syscalls << "\n";
    out << "vma_syscalls_brk, " << g_brk_syscalls << "\n";
    out << "vma_syscalls_mprotect, " << g_mprotect_syscalls << "\n";
    out << "vma_creations, " << g_vma_creations << "\n";
    out << "vma_deletions, " << g_vma_deletions << "\n";
    out << "vma_resizes, " << g_vma_resizes << "\n";
    out << "vma_perm_changes, " << g_vma_perm_changes << "\n";
    out << "vma_address_reuses, " << g_vma_address_reuses << "\n";
    out << "vma_lazy_refreshes, " << g_vma_lazy_refreshes << "\n";
    out << "vma_unmatched_data_refs, " << unmatched_data_refs << "\n";
    out << "vma_unmatched_read_refs, " << g_unmatched_reads << "\n";
    out << "vma_unmatched_write_refs, " << g_unmatched_writes << "\n";
    out << "vma_unmatched_instr_refs, " << unmatched_instr_refs << "\n";
    out << "vma_dr_internal_data_refs, " << dr_internal_data_refs << "\n";
    out << "vma_dr_internal_instr_refs, " << dr_internal_instr_refs << "\n";

    out << "--------------------------------------------------------------------------------\n";
    out << "[ACTIVE VMA WORKING SET]\n";
    out << "vma_window_size_instrs, " << window_size << "\n";
    out << "vma_windows_total, " << windows_total << "\n";
    out << "vma_windows_complete, " << windows_complete << "\n";
    out << "vma_windows_with_data_refs, " << windows_with_data << "\n";
    if (windows_enabled && windows_total > 0) {
        out << "vma_active_min, " << win_min << "\n";
        out << "vma_active_avg, " << win_avg << "\n";
        out << "vma_active_median, " << win_median << "\n";
        out << "vma_active_p95, " << win_p95 << "\n";
        out << "vma_active_p99, " << win_p99 << "\n";
        out << "vma_active_max, " << win_max << "\n";
        out << "vma_active_hist_0, " << win_hist[0] << "\n";
        out << "vma_active_hist_1, " << win_hist[1] << "\n";
        out << "vma_active_hist_2, " << win_hist[2] << "\n";
        out << "vma_active_hist_3, " << win_hist[3] << "\n";
        out << "vma_active_hist_4, " << win_hist[4] << "\n";
        out << "vma_active_hist_5_8, " << win_hist[5] << "\n";
        out << "vma_active_hist_9_16, " << win_hist[6] << "\n";
        out << "vma_active_hist_gt16, " << win_hist[7] << "\n";
    }

    // Analytical fully-associative LRU VMA buffer sweep for capacities {1, 2, 4, 8, 16}.
    uint64_t vma_buf_lookups = g_vma_lru_misses;
    for (size_t p = 0; p < kVmaLruMaxCap; ++p)
        vma_buf_lookups += g_vma_lru_pos_hits[p];

    std::array<uint64_t, 5> vma_buf_hits = {};
    std::array<uint64_t, 5> vma_buf_misses = {};
    std::array<double, 5> vma_buf_hit_pct = {};
    for (size_t ci = 0; ci < kVmaLruCapacities.size(); ++ci) {
        size_t cap = kVmaLruCapacities[ci];
        uint64_t h = 0;
        for (size_t p = 0; p < cap; ++p)
            h += g_vma_lru_pos_hits[p];
        vma_buf_hits[ci] = h;
        vma_buf_misses[ci] = vma_buf_lookups - h;
        vma_buf_hit_pct[ci] = pct(h, vma_buf_lookups);
    }

    out << "--------------------------------------------------------------------------------\n";
    out << "[VMA BUFFER LRU SWEEP]\n";
    out << "vma_buf_total_lookups, " << vma_buf_lookups << "\n";
    out << "CAPACITY, HITS, MISSES, HIT_RATE_PCT, MISS_RATE_PCT, MPKI\n";
    for (size_t ci = 0; ci < kVmaLruCapacities.size(); ++ci) {
        double miss_pct = pct(vma_buf_misses[ci], vma_buf_lookups);
        double mpki = (total_instrs > 0)
                          ? (1000.0 * static_cast<double>(vma_buf_misses[ci]) /
                             static_cast<double>(total_instrs))
                          : 0.0;
        out << kVmaLruCapacities[ci] << ", " << vma_buf_hits[ci] << ", "
            << vma_buf_misses[ci] << ", " << vma_buf_hit_pct[ci] << ", "
            << miss_pct << ", " << mpki << "\n";
    }

    // Required [VMA PROFILE] CSV table matching specification C.
    out << "--------------------------------------------------------------------------------\n";
    out << "[VMA PROFILE]\n";
    out << "VMA_ID, TYPE, SIZE_KB, DATA_REFS, DATA_REF_SHARE, "
           "UNIQUE_4KB, UNIQUE_32KB, UNIQUE_2MB, "
           "TOP1_32KB_SHARE, TOP2_32KB_SHARE, TOP4_32KB_SHARE, TOP8_32KB_SHARE, TOP16_32KB_SHARE, "
           "TOP1_2MB_SHARE, TOP2_2MB_SHARE, TOP4_2MB_SHARE, TOP8_2MB_SHARE\n";
    for (const VMAProfile *vp : sorted_vmas) {
        const uint64_t drefs = vp->data_refs();
        const uint64_t size_kb = (vp->peak_size_bytes + 1023ULL) / 1024ULL;
        const auto tk32 = compute_topk_shares_pct(vp->freq_32kb, drefs);
        const auto tk2m = compute_topk_shares_pct(vp->freq_2mb, drefs);
        out << vp->vma_id << ", " << vp->type << ", " << size_kb << ", "
            << drefs << ", " << pct(drefs, total_data_refs) << ", "
            << vp->freq_4kb.size() << ", " << vp->freq_32kb.size() << ", "
            << vp->freq_2mb.size() << ", "
            << tk32[0] << ", " << tk32[1] << ", " << tk32[2] << ", "
            << tk32[3] << ", " << tk32[4] << ", "
            << tk2m[0] << ", " << tk2m[1] << ", " << tk2m[2] << ", "
            << tk2m[3] << "\n";
    }

    // Detailed per-VMA code & data breakdown (instruction/read/write refs, code vs data vs union).
    out << "--------------------------------------------------------------------------------\n";
    out << "[VMA CODE AND DATA BREAKDOWN]\n";
    out << "VMA_ID, TYPE, START_VA, END_VA, SIZE_KB, ALIVE, "
           "INSTR_REFS, READ_REFS, WRITE_REFS, DATA_REFS, "
           "CODE_4KB, CODE_32KB, CODE_2MB, "
           "DATA_4KB, DATA_32KB, DATA_2MB, "
           "UNION_4KB, UNION_32KB, UNION_2MB, PATH\n";
    for (const VMAProfile *vp : sorted_vmas) {
        const uint64_t size_kb = (vp->peak_size_bytes + 1023ULL) / 1024ULL;
        const size_t u4k = count_union_keys(vp->freq_4kb, vp->code_freq_4kb);
        const size_t u32k = count_union_keys(vp->freq_32kb, vp->code_freq_32kb);
        const size_t u2m = count_union_keys(vp->freq_2mb, vp->code_freq_2mb);
        out << vp->vma_id << ", " << vp->type << ", "
            << "0x" << std::hex << vp->start_va << ", 0x" << vp->end_va << std::dec << ", "
            << size_kb << ", " << (vp->alive ? 1 : 0) << ", "
            << vp->instruction_refs << ", " << vp->read_refs << ", " << vp->write_refs
            << ", " << vp->data_refs() << ", "
            << vp->code_freq_4kb.size() << ", " << vp->code_freq_32kb.size() << ", "
            << vp->code_freq_2mb.size() << ", "
            << vp->freq_4kb.size() << ", " << vp->freq_32kb.size() << ", "
            << vp->freq_2mb.size() << ", "
            << u4k << ", " << u32k << ", " << u2m << ", "
            << csv_escape(vp->path) << "\n";
    }

    // Full per-VMA Top-K data reference concentration at 4KB, 32KB, and 2MB for K=1,2,4,8,16,32,64.
    if (total_data_refs > 0) {
        out << "--------------------------------------------------------------------------------\n";
        out << "[VMA TOP-K DATA CONCENTRATION]\n";
        out << "VMA_ID, GRANULARITY, DATA_REFS, UNIQUE_REGIONS, "
               "TOP1_SHARE, TOP2_SHARE, TOP4_SHARE, TOP8_SHARE, "
               "TOP16_SHARE, TOP32_SHARE, TOP64_SHARE\n";
        for (const VMAProfile *vp : sorted_vmas) {
            const uint64_t drefs = vp->data_refs();
            if (drefs == 0)
                continue;
            auto emit_vma_tk = [&](const char *gran,
                                   const std::unordered_map<uint64_t, uint64_t> &m) {
                const auto tk = compute_topk_shares_pct(m, drefs);
                out << vp->vma_id << ", " << gran << ", " << drefs << ", " << m.size();
                for (size_t i = 0; i < 7; ++i)
                    out << ", " << tk[i];
                out << "\n";
            };
            emit_vma_tk("4KB", vp->freq_4kb);
            emit_vma_tk("32KB", vp->freq_32kb);
            emit_vma_tk("2MB", vp->freq_2mb);
        }
    }

    out << "--------------------------------------------------------------------------------\n";
    out << "[INSTRUCTION MIX - CATEGORIES]\n";
    out << "category, count, pct\n";
    for (int c = 0; c < CAT_COUNT; ++c) {
        out << "cat_" << kCategoryNames[c] << ", " << cat_totals[c] << ", "
            << pct(cat_totals[c], total_instrs) << "%\n";
    }

    out << "--------------------------------------------------------------------------------\n";
    unsigned int top_ops = op_top_opcodes.get_value();
    size_t op_limit = (top_ops == 0) ? sorted_ops.size()
                                     : std::min<size_t>(top_ops, sorted_ops.size());
    out << "[INSTRUCTION MIX - TOP " << op_limit << " OPCODES (of " << sorted_ops.size()
        << " unique)]\n";
    out << "opcode, count, pct\n";
    for (size_t i = 0; i < op_limit; ++i) {
        out << "op_" << sorted_ops[i].first << ", " << sorted_ops[i].second << ", "
            << pct(sorted_ops[i].second, total_instrs) << "%\n";
    }

    unsigned int top_pg = op_top_pages.get_value();
    if (!hot_4k.empty() && top_pg > 0) {
        size_t lim = std::min<size_t>(top_pg, hot_4k.size());
        out << "--------------------------------------------------------------------------------\n";
        out << "[HOT 4KB DATA PAGES - TOP " << lim << " (of " << hot_4k.size()
            << " unique)]\n";
        out << "rank, page_va, total_refs, reads, writes, pct_of_data_refs\n";
        for (size_t i = 0; i < lim; ++i) {
            uint64_t va = hot_4k[i].vpn << 12;
            out << (i + 1) << ", 0x" << std::hex << va << std::dec << ", "
                << hot_4k[i].st.total_data() << ", " << hot_4k[i].st.reads << ", "
                << hot_4k[i].st.writes << ", "
                << pct(hot_4k[i].st.total_data(), total_data_refs) << "%\n";
        }
    }

    if (!hot_2m.empty() && top_pg > 0) {
        size_t lim = std::min<size_t>(top_pg, hot_2m.size());
        out << "--------------------------------------------------------------------------------\n";
        out << "[HOT 2MB DATA PAGES - TOP " << lim << " (of " << hot_2m.size()
            << " unique)]\n";
        out << "rank, page_va_2mb, total_refs, reads, writes, pct_of_data_refs\n";
        for (size_t i = 0; i < lim; ++i) {
            uint64_t va = hot_2m[i].vpn << 21;
            out << (i + 1) << ", 0x" << std::hex << va << std::dec << ", "
                << hot_2m[i].st.total_data() << ", " << hot_2m[i].st.reads << ", "
                << hot_2m[i].st.writes << ", "
                << pct(hot_2m[i].st.total_data(), total_data_refs) << "%\n";
        }
    }

    if (!hot_code_4k.empty() && top_pg > 0) {
        size_t lim = std::min<size_t>(std::min<unsigned int>(top_pg, 10),
                                      hot_code_4k.size());
        out << "--------------------------------------------------------------------------------\n";
        out << "[HOT 4KB CODE PAGES - TOP " << lim << " (of " << hot_code_4k.size()
            << " unique)]\n";
        out << "rank, code_page_va, instr_fetches, pct_of_instrs\n";
        for (size_t i = 0; i < lim; ++i) {
            uint64_t va = hot_code_4k[i].first << 12;
            out << (i + 1) << ", 0x" << std::hex << va << std::dec << ", "
                << hot_code_4k[i].second << ", " << pct(hot_code_4k[i].second, total_instrs)
                << "%\n";
        }
    }
    out << "================================================================================\n";

    std::string report = out.str();
    std::string out_path = op_output.get_value();
    if (!out_path.empty()) {
        file_t f = dr_open_file(out_path.c_str(), DR_FILE_WRITE_OVERWRITE);
        if (f != INVALID_FILE) {
            dr_write_file(f, report.data(), report.size());
            dr_close_file(f);
        } else {
            dr_fprintf(STDERR, "drprofile: failed to open output file '%s', printing to stdout\n",
                       out_path.c_str());
            dr_write_file(STDOUT, report.data(), report.size());
        }
    } else {
        dr_write_file(STDOUT, report.data(), report.size());
    }

    // 8. Optional aggregate CSV output suitable for offline analysis.
    std::string csv_path = op_csv.get_value();
    if (!csv_path.empty()) {
        bool need_header = !dr_file_exists(csv_path.c_str());
        if (!need_header) {
            uint64 existing_sz = 0;
            file_t rf = dr_open_file(csv_path.c_str(), DR_FILE_READ);
            if (rf != INVALID_FILE) {
                if (dr_file_size(rf, &existing_sz) && existing_sz == 0)
                    need_header = true;
                dr_close_file(rf);
            }
        }
        file_t cf = dr_open_file(csv_path.c_str(), DR_FILE_WRITE_APPEND);
        if (cf != INVALID_FILE) {
            std::ostringstream csv;
            csv << std::fixed << std::setprecision(4);
            if (need_header) {
                csv << "label,mem_enabled,total_instructions,total_references,total_data_references,"
                       "data_loads,data_stores,bytes_read,bytes_written,"
                       "code_4kb,data_4kb,union_4kb,"
                       "code_32kb,data_32kb,union_32kb,"
                       "code_2mb,data_2mb,union_2mb,"
                       "code_1gb,data_1gb,union_1gb,"
                       "vmas_touched_code,vmas_touched_data,vmas_touched_union,"
                       "vma_initial_app,vma_peak_app,vma_final_app,vma_lifetime_total,"
                       "vma_creations,vma_deletions,vma_resizes,vma_perm_changes,vma_address_reuses,"
                       "vma_unmatched_data_refs,vma_unmatched_instr_refs,"
                       "window_size_instrs,windows_total,vma_active_avg,vma_active_median,"
                       "vma_active_p95,vma_active_p99,vma_active_max,"
                       "data_4kb_top10_pct,data_32kb_top1_pct,data_32kb_top4_pct,data_32kb_top16_pct,"
                       "data_2mb_top1_pct,data_2mb_top4_pct,data_vma_top1_pct,data_vma_top4_pct,"
                       "vma_buf_lookups,vma_buf_hit_pct_1,vma_buf_hit_pct_2,vma_buf_hit_pct_4,"
                       "vma_buf_hit_pct_8,vma_buf_hit_pct_16\n";
            }
            std::string lbl = op_label.get_value();
            if (lbl.empty())
                lbl = "workload";
            csv << csv_escape(lbl) << "," << (op_no_mem.get_value() ? 0 : 1) << ","
                << total_instrs << "," << total_all_refs << "," << total_data_refs << ","
                << g_total_loads << "," << g_total_stores << ","
                << g_total_bytes_read << "," << g_total_bytes_written << ","
                << code_pages_4k.size() << "," << g_data_pages.size() << "," << all_pages_4k.size() << ","
                << code_32k_freq.size() << "," << data_32k_freq.size() << "," << all_pages_32k.size() << ","
                << code_2m_freq.size() << "," << data_2m_freq.size() << "," << all_pages_2m.size() << ","
                << code_1g_freq.size() << "," << data_1g_freq.size() << "," << all_pages_1g.size() << ","
                << vmas_touched_code << "," << vmas_touched_data << "," << vmas_touched_union << ","
                << g_initial_vma.app_vmas << "," << g_peak_vma.app_vmas << ","
                << final_vma.app_vmas << "," << g_vma_profiles.size() << ","
                << g_vma_creations << "," << g_vma_deletions << "," << g_vma_resizes << ","
                << g_vma_perm_changes << "," << g_vma_address_reuses << ","
                << unmatched_data_refs << "," << unmatched_instr_refs << ","
                << window_size << "," << windows_total << ","
                << win_avg << "," << win_median << "," << win_p95 << "," << win_p99 << "," << win_max << ","
                << pct(sum_top_n_4k(10), total_data_refs) << ","
                << g_topk_32kb[0] << "," << g_topk_32kb[2] << "," << g_topk_32kb[4] << ","
                << g_topk_2mb[0] << "," << g_topk_2mb[2] << ","
                << g_topk_vma[0] << "," << g_topk_vma[2] << ","
                << vma_buf_lookups << ","
                << vma_buf_hit_pct[0] << "," << vma_buf_hit_pct[1] << ","
                << vma_buf_hit_pct[2] << "," << vma_buf_hit_pct[3] << ","
                << vma_buf_hit_pct[4] << "\n";
            std::string csv_str = csv.str();
            dr_write_file(cf, csv_str.data(), csv_str.size());
            dr_close_file(cf);
        } else {
            dr_fprintf(STDERR, "drprofile: failed to open CSV file '%s'\n", csv_path.c_str());
        }
    }

    if (g_mem_buf != nullptr)
        drx_buf_free(g_mem_buf);
    drmgr_unregister_tls_field(g_tls_idx);
    dr_mutex_destroy(g_bb_lock);
    dr_mutex_destroy(g_data_lock);
    dr_rwlock_destroy(g_vma_rwlock);
    dr_mutex_destroy(g_window_lock);
    drx_exit();
    drutil_exit();
    drreg_exit();
    drmgr_exit();
}

} // namespace

DR_EXPORT void
dr_client_main(client_id_t id, int argc, const char *argv[])
{
    dr_set_client_name("DynamoRIO Workload Profiler (drprofile)",
                       "https://dynamorio.org/");

    std::string parse_err;
    if (!dynamorio::droption::droption_parser_t::parse_argv(
            DROPTION_SCOPE_CLIENT, argc, argv, &parse_err, nullptr)) {
        dr_fprintf(STDERR, "drprofile: usage error: %s\n", parse_err.c_str());
        dr_abort();
    }

    if (!drmgr_init() || !drutil_init() || !drx_init()) {
        dr_fprintf(STDERR, "drprofile: failed to initialize DR extensions\n");
        dr_abort();
    }

    drreg_options_t ops = { sizeof(ops), 3, false };
    if (drreg_init(&ops) != DRREG_SUCCESS) {
        dr_fprintf(STDERR, "drprofile: failed to initialize drreg\n");
        dr_abort();
    }

    g_bb_lock = dr_mutex_create();
    g_data_lock = dr_mutex_create();
    g_vma_rwlock = dr_rwlock_create();
    g_window_lock = dr_mutex_create();

    g_tls_idx = drmgr_register_tls_field();
    DR_ASSERT(g_tls_idx != -1);

    if (!op_no_mem.get_value()) {
        g_mem_buf = drx_buf_create_trace_buffer(kBufSizeBytes, mem_buf_full_cb);
        DR_ASSERT(g_mem_buf != nullptr);
    }

    // Build initial active VMA table and record initial VMA summary.
    g_initial_vma = reconcile_vmas(true);

    drmgr_priority_t thread_exit_prio = {
        sizeof(thread_exit_prio),
        "drprofile.thread_exit",
        nullptr,
        DRMGR_PRIORITY_NAME_DRX_BUF_EXIT,
        0,
    };

    dr_register_exit_event(event_exit);
    if (!drmgr_register_thread_init_event(event_thread_init) ||
        !drmgr_register_thread_exit_event_ex(event_thread_exit, &thread_exit_prio) ||
        !drmgr_register_bb_app2app_event(event_bb_app2app, nullptr) ||
        !drmgr_register_bb_instrumentation_event(event_bb_analysis, event_bb_insert,
                                                 nullptr)) {
        dr_fprintf(STDERR, "drprofile: failed to register instrumentation events\n");
        dr_abort();
    }

    dr_register_filter_syscall_event(event_filter_syscall);
    drmgr_register_pre_syscall_event(event_pre_syscall);
    drmgr_register_post_syscall_event(event_post_syscall);

    (void)id;
}
