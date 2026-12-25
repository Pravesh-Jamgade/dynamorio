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

/* cpu_core.h: Complete Out-of-Order (OoO) superscalar CPU core simulator coupling
 * Front-End (Fetch, Decode, BTB/Branch Predictor), Reorder Buffer (ROB), Register
 * Scoreboard (RAW dependencies), Load-Store Queue (LSQ with store forwarding),
 * TLBs, hardware Page Table Walker, and 3-Level Data Cache hierarchy.
 */

#ifndef _DRMEMTRACE_CPU_CORE_H_ // Guard against multiple inclusions.
#define _DRMEMTRACE_CPU_CORE_H_ 1 // Define inclusion guard macro.

// Provide standard integer types.
#include <stdint.h>
// Provide dynamic array and hash map containers.
#include <unordered_map>
#include <vector>
// Provide standard string class.
#include <string>
// Provide standard output streams.
#include <iostream>

// Provide CPU types and pipeline definitions.
#include "cpu/cpu_types.h"
// Provide Branch Target Buffer and branch predictor.
#include "cpu/btb.h"
// Provide Register Dependency Scoreboard.
#include "cpu/reg_deps.h"
// Provide Reorder Buffer.
#include "cpu/rob.h"
// Provide Load-Store Queue.
#include "cpu/lsq.h"
// Provide Speculative Wrong-Path execution engine.
#include "cpu/wrong_path.h"
// Provide Fast Analytical Queuing Timing Engine.
#include "cpu/analytical_engine.h"
// Provide 3-Level Cache hierarchy.
#include "cpu/three_level_cache.h"
// Provide TLB interfaces.
#include "tlb.h"
// Provide hardware Page Table Walker.
#include "mmu/page_table_walker.h"
// Provide per-VMA MMU translation statistics tracker.
#include "mmu/vma_mmu_tracker.h"

// Open outer DynamoRIO namespace.
namespace dynamorio {
// Open drmemtrace simulation namespace.
namespace drmemtrace {

/**
 * @brief Configuration parameters for an Out-of-Order CPU core.
 */
struct cpu_core_knobs_t {
    // Default constructor configuring a modern 4-wide out-of-order pipeline.
    cpu_core_knobs_t()
        : core_id(0)                           // Hardware core index.
        , fetch_width(4)                       // Max instructions fetched per cycle.
        , decode_width(4)                      // Max instructions decoded per cycle.
        , dispatch_width(4)                    // Max instructions dispatched to ROB per cycle.
        , commit_width(4)                      // Max instructions retired from ROB per cycle.
        , rob_capacity(256)                    // Capacity of the Reorder Buffer.
        , lq_capacity(72)                      // Capacity of the Load Queue.
        , sq_capacity(56)                      // Capacity of the Store Queue.
        , btb_entries(1024)                    // Branch Target Buffer slots.
        , branch_mispredict_penalty(14)        // Cycles lost on pipeline flush after misprediction.
        , alu_latency(1)                       // ALU execution latency in cycles.
        , enable_wrong_path(true)              // Enable speculative wrong-path execution.
        , max_speculative_depth(32)            // Max instructions fetched along wrong path.
        , fast_timing(false)                   // Enable non-blocking analytical queuing timing engine.
        , page_fault_penalty(2000)             // OS demand page fault handler penalty in cycles.
    {
    }

    unsigned int core_id;                      // Core identifier.
    size_t fetch_width;                        // Peak instruction fetch rate.
    size_t decode_width;                       // Peak instruction decode rate.
    size_t dispatch_width;                     // Peak instruction dispatch rate.
    size_t commit_width;                       // Peak in-order retirement rate.
    size_t rob_capacity;                       // Reorder Buffer entry limit.
    size_t lq_capacity;                        // Load Queue entry limit.
    size_t sq_capacity;                        // Store Queue entry limit.
    size_t btb_entries;                        // Number of BTB entries.
    uint64_t branch_mispredict_penalty;        // Pipeline flush latency in cycles.
    uint64_t alu_latency;                      // Fixed execution latency for general integer ops.
    bool enable_wrong_path;                    // Whether to simulate speculative wrong-path execution.
    size_t max_speculative_depth;              // Maximum speculative instructions fetched on wrong path.
    bool fast_timing;                          // Whether to use fast analytical queuing timing engine.
    uint64_t page_fault_penalty;               // OS demand page fault handler penalty in cycles.
};

/**
 * @brief Per-program (per-PID) shared-core resource accounting for SMT / multi-programmed runs.
 */
struct smt_pid_stats_t {
    smt_pid_stats_t()
        : pid(0)
        , instructions_fetched(0)
        , instructions_retired(0)
        , loads(0)
        , stores(0)
        , branch_mispredicts(0)
        , rob_dispatches(0)
        , rob_full_stalls(0)
        , lq_dispatches(0)
        , lq_full_stalls(0)
        , sq_dispatches(0)
        , sq_full_stalls(0)
        , lsq_forwardings(0)
        , peak_rob_occupancy(0)
        , peak_lq_occupancy(0)
        , peak_sq_occupancy(0)
        , l1i_hits(0)
        , l1i_misses(0)
        , l1d_hits(0)
        , l1d_misses(0)
        , l2_hits(0)
        , l2_misses(0)
        , llc_hits(0)
        , llc_misses(0)
        , dram_accesses(0)
        , l1i_mshr_allocs(0)
        , l1d_mshr_allocs(0)
        , l2_mshr_allocs(0)
        , l3_mshr_allocs(0)
        , itlb_hits(0)
        , itlb_misses(0)
        , dtlb_hits(0)
        , dtlb_misses(0)
        , l2tlb_hits(0)
        , l2tlb_misses(0)
        , ptw_walks(0)
    {
    }

    memref_pid_t pid;
    int64_t instructions_fetched;
    int64_t instructions_retired;
    int64_t loads;
    int64_t stores;
    int64_t branch_mispredicts;
    int64_t rob_dispatches;
    int64_t rob_full_stalls;
    int64_t lq_dispatches;
    int64_t lq_full_stalls;
    int64_t sq_dispatches;
    int64_t sq_full_stalls;
    int64_t lsq_forwardings;
    size_t peak_rob_occupancy;
    size_t peak_lq_occupancy;
    size_t peak_sq_occupancy;
    int64_t l1i_hits;
    int64_t l1i_misses;
    int64_t l1d_hits;
    int64_t l1d_misses;
    int64_t l2_hits;
    int64_t l2_misses;
    int64_t llc_hits;
    int64_t llc_misses;
    int64_t dram_accesses;
    int64_t l1i_mshr_allocs;
    int64_t l1d_mshr_allocs;
    int64_t l2_mshr_allocs;
    int64_t l3_mshr_allocs;
    int64_t itlb_hits;
    int64_t itlb_misses;
    int64_t dtlb_hits;
    int64_t dtlb_misses;
    int64_t l2tlb_hits;
    int64_t l2tlb_misses;
    int64_t ptw_walks;
};

/**
 * @brief Out-of-Order CPU Core pipeline simulator.
 */
class cpu_core_t {
public:
    /**
     * @brief Constructs an Out-of-Order CPU Core simulator.
     *
     * @param knobs Configuration parameters.
     * @param cache_hierarchy Pointer to the unified 3-level cache hierarchy (or nullptr).
     * @param itlb Pointer to core's L1 Instruction TLB (or nullptr).
     * @param dtlb Pointer to core's L1 Data TLB (or nullptr).
     * @param l2_tlb Pointer to core's unified L2 TLB (or nullptr).
     * @param ptw Pointer to core's hardware Page Table Walker (or nullptr).
     */
    cpu_core_t(const cpu_core_knobs_t &knobs,
               three_level_cache_t *cache_hierarchy = nullptr,
               tlb_t *itlb = nullptr,
               tlb_t *dtlb = nullptr,
               tlb_t *l2_tlb = nullptr,
               page_table_walker_t *ptw = nullptr,
               vma_mmu_tracker_t *vma_mmu_tracker = nullptr);

    /**
     * @brief Destructor.
     */
    virtual ~cpu_core_t() = default;

    /**
     * @brief Ingests and processes a single trace memory reference through the OoO pipeline.
     *
     * @param memref Trace memory reference record.
     * @return True on success; false on failure.
     */
    bool
    process_memref(const memref_t &memref);

    /**
     * @brief Advances simulation time to drain all remaining in-flight instructions from
     *        the ROB, LSQ, and cache hierarchy upon end of trace.
     */
    void
    flush_and_drain_pipeline();

    /**
     * @brief Prints comprehensive CPU core, front-end, ROB, LSQ, and performance statistics.
     *
     * @param os Output stream (e.g. std::cerr).
     * @param prefix Line indentation prefix string.
     */
    void
    print_stats(std::ostream &os, const std::string &prefix = "") const;

    /**
     * @brief Resets all pipeline structures, queues, tables, and statistics.
     */
    void
    reset();

    // Query methods.
    uint64_t get_current_cycle() const { return current_cycle_; } // Return current simulation clock cycle.
    int64_t total_instructions_retired() const { return total_instructions_retired_; } // Committed architectural instructions.
    int64_t total_uops_retired() const { return total_uops_retired_; } // Total committed ROB entries (instrs + loads + stores).
    int64_t total_instructions_fetched() const { return total_instructions_fetched_; } // Fetched instructions.
    int64_t total_loads() const { return total_loads_; } // Total load operations.
    int64_t total_stores() const { return total_stores_; } // Total store operations.
    int64_t branch_squash_cycles() const { return branch_squash_cycles_; } // Penalty cycles from squashes.
    int64_t icache_miss_stall_cycles() const { return icache_miss_stall_cycles_; } // L1I miss stall cycles.
    int64_t itlb_miss_stall_cycles() const { return itlb_miss_stall_cycles_; } // L1 ITLB miss stall cycles.
    int64_t page_fault_stall_cycles() const { return page_fault_stall_cycles_; } // Translation stall cycles caused by page faults.
    double get_ipc() const; // Computed instructions per cycle.
    double get_cpi() const; // Computed cycles per instruction.

    // Structure accessors.
    branch_predictor_t &get_branch_predictor() { return branch_predictor_; }
    rob_t &get_rob() { return rob_; }
    lsq_t &get_lsq() { return lsq_; }
    register_scoreboard_t &get_scoreboard() { return scoreboard_; }
    speculative_wrong_path_engine_t &get_wrong_path_engine() { return wrong_path_engine_; }
    const std::unordered_map<memref_pid_t, smt_pid_stats_t> &get_pid_stats() const
    {
        return pid_stats_;
    }

private:
    // Returns the per-thread architectural register scoreboard (aliasing `scoreboard_` for
    // the primary thread so single-thread accessors stay backward compatible).
    register_scoreboard_t &
    get_scoreboard_for_tid(memref_tid_t tid);

    // Records cache hit/miss and MSHR allocation deltas into per-PID SMT statistics.
    void
    record_pid_cache_outcome(memref_pid_t pid, bool is_instr,
                             const cache_access_result_t &c_res,
                             int64_t l1i_mshr_delta, int64_t l1d_mshr_delta,
                             int64_t l2_mshr_delta, int64_t l3_mshr_delta);

    // Records TLB/PTW hit/miss outcomes into per-PID SMT statistics.
    void
    record_pid_tlb_outcome(memref_pid_t pid, bool is_instr,
                           const tlb_access_result_t &t_res);

    // Returns mutable per-PID stats entry.
    smt_pid_stats_t &
    get_or_create_pid_stats(memref_pid_t pid);
    // Dispatches an instruction into the ROB, scoreboard, and LSQ, advancing cycles if stalled.
    void
    dispatch_instruction(dyn_instruction_t &instr);

    // Executes dynamic instruction: evaluates dependencies, memory hierarchy, and writeback.
    void
    execute_instruction(dyn_instruction_t &instr);

    // Advances the simulation clock by `num_cycles`, retiring ready instructions from the ROB.
    void
    step_cycles(uint64_t num_cycles = 1);

    cpu_core_knobs_t knobs_;                   // Core configuration parameters.
    three_level_cache_t *cache_hierarchy_;     // 3-level data cache hierarchy.
    tlb_t *itlb_;                              // L1 Instruction TLB.
    tlb_t *dtlb_;                              // L1 Data TLB.
    tlb_t *l2_tlb_;                            // Unified L2 TLB.
    page_table_walker_t *ptw_;                 // Hardware Page Table Walker.
    vma_mmu_tracker_t *vma_mmu_tracker_;       // Optional shared per-VMA MMU stats tracker.

    branch_predictor_t branch_predictor_;      // Front-End BTB & Branch Predictor.
    register_scoreboard_t scoreboard_;         // Register Dependency Scoreboard.
    rob_t rob_;                                // Reorder Buffer.
    lsq_t lsq_;                                // Load-Store Queue.
    speculative_wrong_path_engine_t wrong_path_engine_; // Speculative wrong-path engine.
    analytical_engine_t analytical_engine_;    // Fast analytical queuing performance engine.

    uint64_t current_cycle_ = 1;               // Current processor clock cycle.
    uint64_t next_seq_id_ = 1;                 // Sequence ID counter for dynamic instructions.
    uint64_t branch_recovery_until_cycle_ = 0; // Front-End stall horizon during branch flush.
    bool has_primary_tid_ = false;             // True once primary TID binds to `scoreboard_`.
    memref_tid_t primary_tid_ = 0;             // Primary TID aliased to `scoreboard_`.
    std::unordered_map<memref_tid_t, register_scoreboard_t> smt_scoreboards_; // Extra SMT thread scoreboards.
    std::unordered_map<memref_tid_t, addr_t> last_pc_by_tid_; // Per-thread previous PC for branch ground truth.
    std::unordered_map<memref_pid_t, smt_pid_stats_t> pid_stats_; // Per-PID shared-core SMT stats.

    // Statistics counters.
    int64_t total_instructions_fetched_ = 0;   // Instructions fetched into pipeline.
    int64_t total_instructions_retired_ = 0;   // Architectural instructions committed from the ROB.
    int64_t total_uops_retired_ = 0;           // Total ROB entries committed (instrs + load/store uops).
    int64_t total_loads_ = 0;                  // Total load instructions executed.
    int64_t total_stores_ = 0;                 // Total store instructions executed.
    int64_t branch_squash_cycles_ = 0;         // Cycles lost to branch misprediction flushes.
    int64_t icache_miss_stall_cycles_ = 0;     // Front-End stall cycles due to L1I cache misses.
    int64_t itlb_miss_stall_cycles_ = 0;       // Front-End stall cycles due to L1 ITLB translation misses.
    int64_t page_fault_stall_cycles_ = 0;      // Core stall cycles due to OS demand page faults.
};

} // namespace drmemtrace
} // namespace dynamorio

#endif /* _DRMEMTRACE_CPU_CORE_H_ */
