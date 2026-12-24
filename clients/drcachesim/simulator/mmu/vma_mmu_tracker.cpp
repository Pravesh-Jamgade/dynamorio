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

#include "mmu/vma_mmu_tracker.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifdef LINUX
#    include <sys/syscall.h>
#endif

namespace dynamorio {
namespace drmemtrace {

namespace {
static const uint64_t kPageShift = 12ULL;
static const uint64_t kSyntheticSegmentBytes = (1ULL << 30); // 1 GB fallback segment.
static const uint64_t kMissRefreshCooldown = 4096ULL;
} // namespace

vma_mmu_tracker_t::vma_mmu_tracker_t()
    : allow_proc_maps_(true)
    , next_vma_id_(1)
{
}

void
vma_mmu_tracker_t::reset()
{
    next_vma_id_ = 1;
    records_.clear();
    id_to_index_.clear();
    pid_states_.clear();
}

std::string
vma_mmu_tracker_t::classify_vma_type(const std::string &path)
{
    if (path.empty()) {
        return "anon";
    }
    if (path == "[heap]") {
        return "heap";
    }
    if (path == "[stack]" || path.compare(0, 7, "[stack:") == 0) {
        return "stack";
    }
    if (path.compare(0, 5, "[anon") == 0) {
        return "anon";
    }
    if (path[0] == '[') {
        return "special";
    }
    return "file";
}

std::string
vma_mmu_tracker_t::sanitize_csv_field(const std::string &field)
{
    if (field.empty()) {
        return "[anon]";
    }
    std::string out = field;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] == ',' || out[i] == '\n' || out[i] == '\r') {
            out[i] = '_';
        }
    }
    return out;
}

bool
vma_mmu_tracker_t::is_internal_dr_mapping(const std::string &path)
{
    if (path.empty()) {
        return false;
    }
    if (path.find("libdynamorio.so") != std::string::npos ||
        path.find("libdrmemtrace.so") != std::string::npos ||
        path.find("libdrdecode.so") != std::string::npos) {
        return true;
    }
    return false;
}

bool
vma_mmu_tracker_t::parse_proc_maps_file(memref_pid_t pid,
                                        std::vector<parsed_mapping_t> &out_mappings)
{
    out_mappings.clear();
    if (pid <= 0) {
        return false;
    }
    std::ostringstream oss;
    oss << "/proc/" << pid << "/maps";
    std::ifstream ifs(oss.str().c_str());
    if (!ifs.is_open()) {
        return false;
    }

    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty()) {
            continue;
        }
        size_t dash = line.find('-');
        if (dash == std::string::npos) {
            continue;
        }
        size_t space1 = line.find(' ', dash + 1);
        if (space1 == std::string::npos) {
            continue;
        }
        char *end_ptr1 = nullptr;
        char *end_ptr2 = nullptr;
        uint64_t start_va = std::strtoull(line.c_str(), &end_ptr1, 16);
        uint64_t end_va = std::strtoull(line.c_str() + dash + 1, &end_ptr2, 16);
        if (end_ptr1 == line.c_str() || end_ptr2 == line.c_str() + dash + 1 ||
            end_va <= start_va) {
            continue;
        }

        // /proc/<pid>/maps fields:
        // start-end perms offset dev inode [pathname...]
        std::istringstream iss(line.substr(space1 + 1));
        std::string perms;
        std::string offset;
        std::string dev;
        std::string inode;
        if (!(iss >> perms >> offset >> dev >> inode)) {
            continue;
        }
        std::string path;
        std::getline(iss, path);
        size_t first_non_space = path.find_first_not_of(" \t");
        if (first_non_space != std::string::npos) {
            path = path.substr(first_non_space);
        } else {
            path.clear();
        }

        if (is_internal_dr_mapping(path)) {
            continue;
        }

        parsed_mapping_t m;
        m.start_va = static_cast<addr_t>(start_va);
        m.end_va = static_cast<addr_t>(end_va);
        m.vma_type = classify_vma_type(path);
        m.path = path.empty() ? "[anon]" : sanitize_csv_field(path);
        out_mappings.push_back(m);
    }

    std::sort(out_mappings.begin(), out_mappings.end(),
              [](const parsed_mapping_t &a, const parsed_mapping_t &b) {
                  if (a.start_va != b.start_va) {
                      return a.start_va < b.start_va;
                  }
                  return a.end_va < b.end_va;
              });
    return !out_mappings.empty();
}

size_t
vma_mmu_tracker_t::allocate_vma_record(memref_pid_t pid, addr_t start_va, addr_t end_va,
                                       const std::string &vma_type,
                                       const std::string &path, bool alive,
                                       bool is_unmatched)
{
    vma_mmu_stats_t rec;
    rec.vma_id = is_unmatched ? 0 : next_vma_id_++;
    rec.pid = pid;
    rec.start_va = start_va;
    rec.end_va = end_va;
    rec.vma_size = (end_va > start_va) ? static_cast<uint64_t>(end_va - start_va) : 0;
    rec.vma_type = vma_type;
    rec.path = path.empty() ? (is_unmatched ? "[unmatched]" : "[anon]")
                            : sanitize_csv_field(path);
    rec.alive = alive;

    size_t idx = records_.size();
    records_.push_back(rec);
    if (!is_unmatched) {
        id_to_index_[rec.vma_id] = idx;
    }
    return idx;
}

void
vma_mmu_tracker_t::reconcile_mappings(memref_pid_t pid, pid_vma_state_t &state,
                                      const std::vector<parsed_mapping_t> &mappings)
{
    std::vector<active_range_t> old_active = state.active_ranges;
    std::vector<bool> old_matched(old_active.size(), false);
    std::vector<active_range_t> new_active;
    new_active.reserve(mappings.size());

    // Index old active ranges by start_va for O(1) exact/in-place match.
    std::unordered_map<addr_t, size_t> old_by_start;
    std::unordered_map<addr_t, size_t> old_stack_by_end;
    old_by_start.reserve(old_active.size() * 2 + 1);
    for (size_t i = 0; i < old_active.size(); ++i) {
        old_by_start[old_active[i].start_va] = i;
        const vma_mmu_stats_t &old_rec = records_[old_active[i].record_idx];
        if (old_rec.vma_type == "stack") {
            old_stack_by_end[old_active[i].end_va] = i;
        }
    }

    for (size_t m_idx = 0; m_idx < mappings.size(); ++m_idx) {
        const parsed_mapping_t &m = mappings[m_idx];
        size_t matched_old = SIZE_MAX;

        // 1. Exact or in-place growth/shrink match on start_va + type + path.
        auto it = old_by_start.find(m.start_va);
        if (it != old_by_start.end() && !old_matched[it->second]) {
            const vma_mmu_stats_t &old_rec = records_[old_active[it->second].record_idx];
            if (old_rec.vma_type == m.vma_type && old_rec.path == m.path) {
                matched_old = it->second;
            }
        }
        // 2. Stack downward growth match on end_va + type == "stack".
        if (matched_old == SIZE_MAX && m.vma_type == "stack") {
            auto sit = old_stack_by_end.find(m.end_va);
            if (sit != old_stack_by_end.end() && !old_matched[sit->second]) {
                const vma_mmu_stats_t &old_rec =
                    records_[old_active[sit->second].record_idx];
                if (old_rec.path == m.path) {
                    matched_old = sit->second;
                }
            }
        }

        size_t rec_idx = SIZE_MAX;
        if (matched_old != SIZE_MAX) {
            old_matched[matched_old] = true;
            rec_idx = old_active[matched_old].record_idx;
            vma_mmu_stats_t &rec = records_[rec_idx];
            rec.start_va = m.start_va;
            rec.end_va = m.end_va;
            uint64_t cur_size = static_cast<uint64_t>(m.end_va - m.start_va);
            if (cur_size > rec.vma_size) {
                rec.vma_size = cur_size;
            }
            rec.alive = true;
        } else {
            rec_idx = allocate_vma_record(pid, m.start_va, m.end_va, m.vma_type, m.path,
                                          /*alive=*/true, /*is_unmatched=*/false);
        }

        active_range_t ar;
        ar.start_va = m.start_va;
        ar.end_va = m.end_va;
        ar.record_idx = rec_idx;
        new_active.push_back(ar);
    }

    // Mark unmatched old VMAs as retired (preserving their historical stats).
    for (size_t i = 0; i < old_active.size(); ++i) {
        if (!old_matched[i]) {
            records_[old_active[i].record_idx].alive = false;
        }
    }

    state.active_ranges.swap(new_active);
    state.clear_cache();
}

uint64_t
vma_mmu_tracker_t::register_vma(memref_pid_t pid, addr_t start_va, addr_t end_va,
                                const std::string &vma_type, const std::string &path)
{
    if (end_va <= start_va) {
        return 0;
    }
    pid_vma_state_t &state = pid_states_[pid];
    state.initialized = true;
    state.explicit_mode = true;
    state.proc_maps_available = false;

    std::string effective_type = vma_type.empty() ? classify_vma_type(path) : vma_type;
    std::string effective_path =
        path.empty() ? ("[" + effective_type + "]") : sanitize_csv_field(path);

    size_t rec_idx = allocate_vma_record(pid, start_va, end_va, effective_type,
                                         effective_path, /*alive=*/true,
                                         /*is_unmatched=*/false);

    // Retire any overlapping active ranges to preserve disjointness on VA reuse.
    std::vector<active_range_t> kept;
    kept.reserve(state.active_ranges.size() + 1);
    for (size_t i = 0; i < state.active_ranges.size(); ++i) {
        const active_range_t &r = state.active_ranges[i];
        if (r.end_va <= start_va || r.start_va >= end_va) {
            kept.push_back(r);
        } else {
            records_[r.record_idx].alive = false;
        }
    }
    active_range_t ar;
    ar.start_va = start_va;
    ar.end_va = end_va;
    ar.record_idx = rec_idx;
    kept.push_back(ar);
    std::sort(kept.begin(), kept.end(),
              [](const active_range_t &a, const active_range_t &b) {
                  return a.start_va < b.start_va;
              });
    state.active_ranges.swap(kept);
    state.clear_cache();
    return records_[rec_idx].vma_id;
}

bool
vma_mmu_tracker_t::refresh_proc_maps(memref_pid_t pid)
{
    pid_vma_state_t &state = pid_states_[pid];
    if (state.explicit_mode || !allow_proc_maps_) {
        state.initialized = true;
        state.proc_maps_available = false;
        return false;
    }
    std::vector<parsed_mapping_t> mappings;
    if (!parse_proc_maps_file(pid, mappings)) {
        state.initialized = true;
        return false;
    }
    state.initialized = true;
    state.proc_maps_available = true;
    state.pending_refresh = false;
    reconcile_mappings(pid, state, mappings);
    return true;
}

void
vma_mmu_tracker_t::on_syscall_marker(memref_pid_t pid, uintptr_t sysnum)
{
    bool is_vma_syscall = false;
#ifdef LINUX
#    ifdef SYS_mmap
    if (sysnum == static_cast<uintptr_t>(SYS_mmap)) {
        is_vma_syscall = true;
    }
#    endif
#    ifdef SYS_munmap
    if (sysnum == static_cast<uintptr_t>(SYS_munmap)) {
        is_vma_syscall = true;
    }
#    endif
#    ifdef SYS_mremap
    if (sysnum == static_cast<uintptr_t>(SYS_mremap)) {
        is_vma_syscall = true;
    }
#    endif
#    ifdef SYS_brk
    if (sysnum == static_cast<uintptr_t>(SYS_brk)) {
        is_vma_syscall = true;
    }
#    endif
#    ifdef SYS_mprotect
    if (sysnum == static_cast<uintptr_t>(SYS_mprotect)) {
        is_vma_syscall = true;
    }
#    endif
#else
    (void)sysnum;
#endif
    if (!is_vma_syscall) {
        return;
    }
    auto it = pid_states_.find(pid);
    if (it != pid_states_.end() && it->second.proc_maps_available &&
        !it->second.explicit_mode) {
        it->second.pending_refresh = true;
    }
}

void
vma_mmu_tracker_t::insert_mru(pid_vma_state_t &state, addr_t start_va, addr_t end_va,
                              size_t record_idx)
{
    for (size_t i = state.mru_cache.size() - 1; i > 0; --i) {
        state.mru_cache[i] = state.mru_cache[i - 1];
    }
    state.mru_cache[0].start_va = start_va;
    state.mru_cache[0].end_va = end_va;
    state.mru_cache[0].record_idx = record_idx;
}

size_t
vma_mmu_tracker_t::lookup_active_range(pid_vma_state_t &state, addr_t vaddr)
{
    // Fast inline slot-0 MRU check.
    if (state.mru_cache[0].record_idx != SIZE_MAX &&
        vaddr >= state.mru_cache[0].start_va && vaddr < state.mru_cache[0].end_va) {
        return state.mru_cache[0].record_idx;
    }
    // Check remaining MRU slots and promote to slot 0 on hit.
    for (size_t i = 1; i < state.mru_cache.size(); ++i) {
        if (state.mru_cache[i].record_idx != SIZE_MAX &&
            vaddr >= state.mru_cache[i].start_va && vaddr < state.mru_cache[i].end_va) {
            mru_slot_t hit = state.mru_cache[i];
            for (size_t j = i; j > 0; --j) {
                state.mru_cache[j] = state.mru_cache[j - 1];
            }
            state.mru_cache[0] = hit;
            return hit.record_idx;
        }
    }

    // Binary search sorted active_ranges for upper_bound on start_va.
    const std::vector<active_range_t> &ranges = state.active_ranges;
    if (ranges.empty()) {
        return SIZE_MAX;
    }
    size_t lo = 0;
    size_t hi = ranges.size();
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1);
        if (ranges[mid].start_va <= vaddr) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo == 0) {
        return SIZE_MAX;
    }
    const active_range_t &cand = ranges[lo - 1];
    if (vaddr >= cand.start_va && vaddr < cand.end_va) {
        insert_mru(state, cand.start_va, cand.end_va, cand.record_idx);
        return cand.record_idx;
    }
    return SIZE_MAX;
}

size_t
vma_mmu_tracker_t::resolve_vma_index(memref_pid_t pid, addr_t vaddr)
{
    pid_vma_state_t &state = pid_states_[pid];

    if (!state.initialized) {
        refresh_proc_maps(pid);
    } else if (state.pending_refresh && state.proc_maps_available &&
               !state.explicit_mode) {
        refresh_proc_maps(pid);
    }

    size_t idx = lookup_active_range(state, vaddr);
    if (idx != SIZE_MAX) {
        return idx;
    }

    // Miss on active ranges: try a bounded lazy refresh of /proc/<pid>/maps.
    if (state.proc_maps_available && !state.explicit_mode) {
        addr_t miss_vpn = vaddr >> kPageShift;
        bool should_refresh =
            (miss_vpn != state.last_miss_vpn) || (state.miss_refresh_cooldown == 0);
        if (should_refresh) {
            state.last_miss_vpn = miss_vpn;
            state.miss_refresh_cooldown = kMissRefreshCooldown;
            if (refresh_proc_maps(pid)) {
                idx = lookup_active_range(state, vaddr);
                if (idx != SIZE_MAX) {
                    return idx;
                }
            }
        } else {
            --state.miss_refresh_cooldown;
        }
    }

    // Offline trace / unit test fallback when /proc/<pid>/maps is unavailable and no
    // explicit VMAs were registered: partition into synthetic 1 GB virtual segments.
    if (!state.proc_maps_available && !state.explicit_mode) {
        addr_t seg_start = vaddr & ~static_cast<addr_t>(kSyntheticSegmentBytes - 1ULL);
        addr_t seg_end = seg_start + static_cast<addr_t>(kSyntheticSegmentBytes);
        if (seg_end <= seg_start) {
            seg_end = ~static_cast<addr_t>(0);
        }
        size_t rec_idx = allocate_vma_record(pid, seg_start, seg_end, "synthetic",
                                             "[synthetic-1GB]", /*alive=*/true,
                                             /*is_unmatched=*/false);
        active_range_t ar;
        ar.start_va = seg_start;
        ar.end_va = seg_end;
        ar.record_idx = rec_idx;
        auto pos = std::lower_bound(
            state.active_ranges.begin(), state.active_ranges.end(), ar,
            [](const active_range_t &a, const active_range_t &b) {
                return a.start_va < b.start_va;
            });
        state.active_ranges.insert(pos, ar);
        insert_mru(state, seg_start, seg_end, rec_idx);
        return rec_idx;
    }

    // Unmatched fallback record for this PID.
    if (state.unmatched_record_idx == SIZE_MAX) {
        state.unmatched_record_idx = allocate_vma_record(
            pid, 0, 0, "unmatched", "[unmatched]", /*alive=*/false, /*is_unmatched=*/true);
    }
    return state.unmatched_record_idx;
}

void
vma_mmu_tracker_t::record_stlb_miss(vma_mmu_stats_t &rec, bool is_first_vpn_access,
                                    ptw_cache_hit_level_t leaf_level)
{
    ++rec.stlb_misses;
    switch (leaf_level) {
    case ptw_cache_hit_level_t::HIT_L1D:
        ++rec.leaf_pte_l1d;
        break;
    case ptw_cache_hit_level_t::HIT_L2:
        ++rec.leaf_pte_l2;
        break;
    case ptw_cache_hit_level_t::HIT_L3:
        ++rec.leaf_pte_llc;
        break;
    case ptw_cache_hit_level_t::HIT_DRAM:
    default:
        ++rec.leaf_pte_dram;
        if (is_first_vpn_access) {
            ++rec.compulsory_dram;
        } else {
            ++rec.noncompulsory_dram;
        }
        break;
    }
}

void
vma_mmu_tracker_t::record_forwarded_data_access(memref_pid_t pid, addr_t vaddr,
                                                size_t size)
{
    tlb_access_result_t hit_res;
    hit_res.hit_l1 = true;
    hit_res.num_ptw_walks = 0;
    record_data_access(pid, vaddr, size, hit_res);
}

void
vma_mmu_tracker_t::record_data_access(memref_pid_t pid, addr_t vaddr, size_t size,
                                      const tlb_access_result_t &tlb_res)
{
    size_t idx0 = resolve_vma_index(pid, vaddr);
    vma_mmu_stats_t &rec0 = records_[idx0];
    ++rec0.data_accesses;

    addr_t vpn0 = vaddr >> kPageShift;
    bool vpn0_is_first = rec0.seen_vpns.insert(vpn0).second;

    size_t eff_size = (size > 0) ? size : 1;
    addr_t end_addr = vaddr + static_cast<addr_t>(eff_size - 1);
    addr_t end_vpn = end_addr >> kPageShift;

    // Fast path: no STLB miss (L1 DTLB hit, L2 TLB hit, or store-forwarding hit).
    if (tlb_res.num_ptw_walks == 0) {
        if (end_vpn != vpn0) {
            size_t idx_end = (end_addr >= rec0.start_va && end_addr < rec0.end_va)
                ? idx0
                : resolve_vma_index(pid, end_addr);
            records_[idx_end].seen_vpns.insert(end_vpn);
        }
        return;
    }

    // Slow path: one or more STLB misses (PTW walks) occurred for this data access.
    bool end_vpn_seen_recorded = (end_vpn == vpn0);
    for (uint8_t k = 0; k < tlb_res.num_ptw_walks; ++k) {
        addr_t miss_addr = tlb_res.ptw_walk_addrs[k];
        addr_t miss_vpn = miss_addr >> kPageShift;
        ptw_cache_hit_level_t leaf_lvl = tlb_res.leaf_pte_hit_levels[k];

        if (miss_vpn == vpn0) {
            record_stlb_miss(records_[idx0], vpn0_is_first, leaf_lvl);
        } else {
            size_t midx = (miss_addr >= records_[idx0].start_va &&
                           miss_addr < records_[idx0].end_va)
                ? idx0
                : resolve_vma_index(pid, miss_addr);
            bool miss_is_first = records_[midx].seen_vpns.insert(miss_vpn).second;
            record_stlb_miss(records_[midx], miss_is_first, leaf_lvl);
            if (miss_vpn == end_vpn) {
                end_vpn_seen_recorded = true;
            }
        }
    }

    if (!end_vpn_seen_recorded) {
        size_t idx_end = (end_addr >= records_[idx0].start_va &&
                          end_addr < records_[idx0].end_va)
            ? idx0
            : resolve_vma_index(pid, end_addr);
        records_[idx_end].seen_vpns.insert(end_vpn);
    }
}

const vma_mmu_stats_t *
vma_mmu_tracker_t::get_vma_stats(uint64_t vma_id) const
{
    auto it = id_to_index_.find(vma_id);
    if (it == id_to_index_.end()) {
        return nullptr;
    }
    return &records_[it->second];
}

vma_mmu_totals_t
vma_mmu_tracker_t::compute_totals() const
{
    vma_mmu_totals_t totals;
    for (size_t i = 0; i < records_.size(); ++i) {
        const vma_mmu_stats_t &r = records_[i];
        if (r.data_accesses == 0 && r.stlb_misses == 0) {
            continue;
        }
        ++totals.active_vma_count;
        totals.data_accesses += r.data_accesses;
        totals.unique_vpn_sum += r.unique_vpn();
        totals.stlb_misses += r.stlb_misses;
        totals.leaf_pte_l1d += r.leaf_pte_l1d;
        totals.leaf_pte_l2 += r.leaf_pte_l2;
        totals.leaf_pte_llc += r.leaf_pte_llc;
        totals.leaf_pte_dram += r.leaf_pte_dram;
        totals.compulsory_dram += r.compulsory_dram;
        totals.noncompulsory_dram += r.noncompulsory_dram;
    }
    return totals;
}

void
vma_mmu_tracker_t::print_csv_stats(std::ostream &os) const
{
    vma_mmu_totals_t totals = compute_totals();
    os << "VMA tracked count, " << totals.active_vma_count << "\n";
    os << "VMA data accesses, " << totals.data_accesses << "\n";
    os << "VMA unique vpn sum, " << totals.unique_vpn_sum << "\n";
    os << "VMA stlb misses, " << totals.stlb_misses << "\n";
    os << "VMA leaf pte l1d, " << totals.leaf_pte_l1d << "\n";
    os << "VMA leaf pte l2, " << totals.leaf_pte_l2 << "\n";
    os << "VMA leaf pte llc, " << totals.leaf_pte_llc << "\n";
    os << "VMA leaf pte dram, " << totals.leaf_pte_dram << "\n";
    os << "VMA compulsory dram, " << totals.compulsory_dram << "\n";
    os << "VMA noncompulsory dram, " << totals.noncompulsory_dram << "\n";

    std::vector<const vma_mmu_stats_t *> sorted;
    sorted.reserve(records_.size());
    for (size_t i = 0; i < records_.size(); ++i) {
        if (records_[i].data_accesses > 0 || records_[i].stlb_misses > 0) {
            sorted.push_back(&records_[i]);
        }
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const vma_mmu_stats_t *a, const vma_mmu_stats_t *b) {
                  if (a->stlb_misses != b->stlb_misses) {
                      return a->stlb_misses > b->stlb_misses;
                  }
                  if (a->data_accesses != b->data_accesses) {
                      return a->data_accesses > b->data_accesses;
                  }
                  return a->vma_id < b->vma_id;
              });

    os << "[VMA_MMU_STATS]\n";
    os << "vma_id, vma_type, vma_size, data_accesses, unique_vpn, stlb_misses, "
          "leaf_pte_l1d, leaf_pte_l2, leaf_pte_llc, leaf_pte_dram, "
          "compulsory_dram, noncompulsory_dram, path, pid\n";
    for (size_t i = 0; i < sorted.size(); ++i) {
        const vma_mmu_stats_t *r = sorted[i];
        os << r->vma_id << ", " << r->vma_type << ", " << r->vma_size << ", "
           << r->data_accesses << ", " << r->unique_vpn() << ", " << r->stlb_misses
           << ", " << r->leaf_pte_l1d << ", " << r->leaf_pte_l2 << ", "
           << r->leaf_pte_llc << ", " << r->leaf_pte_dram << ", "
           << r->compulsory_dram << ", " << r->noncompulsory_dram << ", " << r->path
           << ", " << r->pid << "\n";
    }
}

} // namespace drmemtrace
} // namespace dynamorio
