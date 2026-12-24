/* **********************************************************
 * Copyright (c) 2026 Google, Inc.  All rights reserved.
 * **********************************************************/

/*
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * * Redistributions of source code must retain the above copyright notice,
 *   this list of conditions and the following disclaimer.
 *
 * * Redistributions in binary form must reproduce the above copyright notice,
 *   this list of conditions and the following disclaimer in the documentation
 *   and/or other materials provided with the distribution.
 *
 * * Neither the name of Google, Inc. nor the names of its contributors may be
 *   used to endorse or promote products derived from this software without
 *   specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL VMWARE, INC. OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH
 * DAMAGE.
 */

/* vma_mmu_tracker.h: Per-VMA data translation, STLB miss, and leaf-PTE cache-level
 * breakdown tracker for the Out-of-Order CPU / MMU simulator.
 */

#ifndef _DRMEMTRACE_VMA_MMU_TRACKER_H_
#define _DRMEMTRACE_VMA_MMU_TRACKER_H_ 1

#include <stdint.h>
#include <array>
#include <ostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "memref.h"
#include "mmu/mmu_types.h"
#include "tlb.h"

namespace dynamorio {
namespace drmemtrace {

/**
 * @brief Per-VMA STLB and leaf-PTE translation counters.
 */
struct vma_mmu_stats_t {
    vma_mmu_stats_t()
        : vma_id(0)
        , pid(0)
        , start_va(0)
        , end_va(0)
        , vma_size(0)
        , vma_type("unmatched")
        , path("[unmatched]")
        , alive(false)
        , data_accesses(0)
        , stlb_misses(0)
        , leaf_pte_l1d(0)
        , leaf_pte_l2(0)
        , leaf_pte_llc(0)
        , leaf_pte_dram(0)
        , compulsory_dram(0)
        , noncompulsory_dram(0)
    {
    }

    uint64_t vma_id;                      // Monotonic unique VMA identity (0 = unmatched).
    memref_pid_t pid;                     // Owning process ID.
    addr_t start_va;                      // Inclusive virtual start address.
    addr_t end_va;                        // Exclusive virtual end address.
    uint64_t vma_size;                    // Peak mapped virtual memory size in bytes.
    std::string vma_type;                 // anon, file, stack, heap, special, synthetic, unmatched.
    std::string path;                     // Backing file path or annotation.
    bool alive;                           // True if currently present in active mapping table.

    uint64_t data_accesses;               // Total architectural data references (loads + stores).
    std::unordered_set<addr_t> seen_vpns; // Distinct 4 KB VPNs (VA >> 12) accessed in this VMA.
    uint64_t stlb_misses;                 // Total STLB (L2 TLB) misses triggering PTW walks.
    uint64_t leaf_pte_l1d;                // Leaf-PTE requests served by L1D cache.
    uint64_t leaf_pte_l2;                 // Leaf-PTE requests served by L2 cache.
    uint64_t leaf_pte_llc;                // Leaf-PTE requests served by LLC (L3).
    uint64_t leaf_pte_dram;               // Leaf-PTE requests served by DRAM.
    uint64_t compulsory_dram;             // DRAM-bound compulsory VPN misses (first access to VPN).
    uint64_t noncompulsory_dram;          // DRAM-bound non-compulsory VPN misses (re-accessed VPN).

    uint64_t
    unique_vpn() const
    {
        return static_cast<uint64_t>(seen_vpns.size());
    }
};

/**
 * @brief Aggregated summary totals across all tracked VMAs.
 */
struct vma_mmu_totals_t {
    vma_mmu_totals_t()
        : active_vma_count(0)
        , data_accesses(0)
        , unique_vpn_sum(0)
        , stlb_misses(0)
        , leaf_pte_l1d(0)
        , leaf_pte_l2(0)
        , leaf_pte_llc(0)
        , leaf_pte_dram(0)
        , compulsory_dram(0)
        , noncompulsory_dram(0)
    {
    }

    uint64_t active_vma_count;
    uint64_t data_accesses;
    uint64_t unique_vpn_sum;
    uint64_t stlb_misses;
    uint64_t leaf_pte_l1d;
    uint64_t leaf_pte_l2;
    uint64_t leaf_pte_llc;
    uint64_t leaf_pte_dram;
    uint64_t compulsory_dram;
    uint64_t noncompulsory_dram;
};

/**
 * @brief Tracks per-VMA data accesses, unique VPNs, STLB misses, and leaf-PTE
 *        service levels (L1D/L2/LLC/DRAM, compulsory vs. non-compulsory DRAM).
 *
 * Online runs automatically discover VMAs from /proc/<pid>/maps and refresh on
 * mapping-change syscall markers or unmatched addresses. Offline traces and unit
 * tests may register VMAs explicitly via register_vma(), or rely on the automatic
 * 1 GB synthetic region fallback when /proc/<pid>/maps is unavailable.
 */
class vma_mmu_tracker_t {
public:
    vma_mmu_tracker_t();
    ~vma_mmu_tracker_t() = default;

    /**
     * @brief Explicitly registers a VMA for a PID (useful for offline traces and unit tests).
     *
     * @return The assigned unique vma_id.
     */
    uint64_t
    register_vma(memref_pid_t pid, addr_t start_va, addr_t end_va,
                 const std::string &vma_type, const std::string &path = "");

    /**
     * @brief Enables or disables live /proc/<pid>/maps probing (disabled for offline
     *        traces such as ChampSim so synthetic PIDs never probe unrelated host processes).
     */
    void
    set_allow_proc_maps(bool allow)
    {
        allow_proc_maps_ = allow;
    }

    /**
     * @brief Refreshes active VMAs for `pid` from /proc/<pid>/maps if available.
     *
     * @return True if /proc/<pid>/maps was successfully read and parsed.
     */
    bool
    refresh_proc_maps(memref_pid_t pid);

    /**
     * @brief Notifies the tracker of a trace syscall marker so mapping changes
     *        (mmap, munmap, mremap, brk, mprotect) trigger a VMA refresh.
     */
    void
    on_syscall_marker(memref_pid_t pid, uintptr_t sysnum);

    /**
     * @brief Records a single architectural data access (load or store) and its
     *        corresponding TLB/STLB translation result.
     */
    void
    record_data_access(memref_pid_t pid, addr_t vaddr, size_t size,
                       const tlb_access_result_t &tlb_res);

    /**
     * @brief Records a single store-forwarded load (counts as data_accesses and
     *        unique_vpn, without an STLB miss).
     */
    void
    record_forwarded_data_access(memref_pid_t pid, addr_t vaddr, size_t size);

    /**
     * @brief Looks up stats by unique vma_id (returns nullptr if not found).
     */
    const vma_mmu_stats_t *
    get_vma_stats(uint64_t vma_id) const;

    /**
     * @brief Computes aggregated totals across all VMAs with data accesses or STLB misses.
     */
    vma_mmu_totals_t
    compute_totals() const;

    /**
     * @brief Emits aggregate summary scalars and the [VMA_MMU_STATS] CSV table.
     */
    void
    print_csv_stats(std::ostream &os) const;

    /**
     * @brief Resets all tracked VMAs and counters.
     */
    void
    reset();

private:
    struct active_range_t {
        addr_t start_va;
        addr_t end_va;
        size_t record_idx;
    };

    struct mru_slot_t {
        addr_t start_va;
        addr_t end_va;
        size_t record_idx;
    };

    struct parsed_mapping_t {
        addr_t start_va;
        addr_t end_va;
        std::string vma_type;
        std::string path;
    };

    struct pid_vma_state_t {
        pid_vma_state_t()
            : initialized(false)
            , explicit_mode(false)
            , proc_maps_available(false)
            , pending_refresh(false)
            , unmatched_record_idx(SIZE_MAX)
            , miss_refresh_cooldown(0)
            , last_miss_vpn(0)
        {
            clear_cache();
        }

        void
        clear_cache()
        {
            for (size_t i = 0; i < mru_cache.size(); ++i) {
                mru_cache[i].start_va = 0;
                mru_cache[i].end_va = 0;
                mru_cache[i].record_idx = SIZE_MAX;
            }
        }

        bool initialized;
        bool explicit_mode;
        bool proc_maps_available;
        bool pending_refresh;
        size_t unmatched_record_idx;
        uint64_t miss_refresh_cooldown;
        addr_t last_miss_vpn;
        std::vector<active_range_t> active_ranges; // Sorted by start_va ascending.
        std::array<mru_slot_t, 4> mru_cache;       // Fast 4-entry MRU lookup cache.
    };

    static std::string
    classify_vma_type(const std::string &path);

    static std::string
    sanitize_csv_field(const std::string &field);

    static bool
    is_internal_dr_mapping(const std::string &path);

    static bool
    parse_proc_maps_file(memref_pid_t pid, std::vector<parsed_mapping_t> &out_mappings);

    void
    reconcile_mappings(memref_pid_t pid, pid_vma_state_t &state,
                       const std::vector<parsed_mapping_t> &mappings);

    size_t
    allocate_vma_record(memref_pid_t pid, addr_t start_va, addr_t end_va,
                        const std::string &vma_type, const std::string &path,
                        bool alive, bool is_unmatched);

    size_t
    lookup_active_range(pid_vma_state_t &state, addr_t vaddr);

    size_t
    resolve_vma_index(memref_pid_t pid, addr_t vaddr);

    void
    insert_mru(pid_vma_state_t &state, addr_t start_va, addr_t end_va, size_t record_idx);

    void
    record_stlb_miss(vma_mmu_stats_t &rec, bool is_first_vpn_access,
                     ptw_cache_hit_level_t leaf_level);

    bool allow_proc_maps_;
    uint64_t next_vma_id_;
    std::vector<vma_mmu_stats_t> records_;
    std::unordered_map<uint64_t, size_t> id_to_index_;
    std::unordered_map<memref_pid_t, pid_vma_state_t> pid_states_;
};

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _DRMEMTRACE_VMA_MMU_TRACKER_H_ */
