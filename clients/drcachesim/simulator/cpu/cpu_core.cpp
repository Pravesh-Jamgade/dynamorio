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

// Implementation header.
#include "cpu/cpu_core.h"

// Provide std::max and formatting.
#include <algorithm>
#include <iomanip>

// Open outer DynamoRIO namespace.
namespace dynamorio {
// Open drmemtrace simulation namespace.
namespace drmemtrace {

cpu_core_t::cpu_core_t(const cpu_core_knobs_t &knobs,
                       three_level_cache_t *cache_hierarchy,
                       tlb_t *itlb,
                       tlb_t *dtlb,
                       tlb_t *l2_tlb,
                       page_table_walker_t *ptw,
                       vma_mmu_tracker_t *vma_mmu_tracker)
    // Store configuration knobs.
    : knobs_(knobs)
    // Connect external 3-level cache hierarchy.
    , cache_hierarchy_(cache_hierarchy)
    // Connect TLB levels and hardware page table walker.
    , itlb_(itlb)
    , dtlb_(dtlb)
    , l2_tlb_(l2_tlb)
    , ptw_(ptw)
    , vma_mmu_tracker_(vma_mmu_tracker)
    // Initialize Branch Target Buffer & Predictor with configured entries.
    , branch_predictor_(knobs.btb_entries)
    // Initialize Reorder Buffer with configured capacity.
    , rob_(knobs.rob_capacity)
    // Initialize Load-Store Queue with configured capacities.
    , lsq_(knobs.lq_capacity, knobs.sq_capacity)
{
    // Configure speculative wrong-path engine.
    wrong_path_knobs_t wp_knobs;
    wp_knobs.enable_wrong_path = knobs_.enable_wrong_path;
    wp_knobs.max_speculative_depth = knobs_.max_speculative_depth;
    wrong_path_engine_ = speculative_wrong_path_engine_t(wp_knobs);

    // Configure analytical queuing timing engine.
    analytical_engine_params_t ae_params;
    ae_params.dispatch_width = knobs_.dispatch_width;
    ae_params.commit_width = knobs_.commit_width;
    ae_params.rob_capacity = knobs_.rob_capacity;
    ae_params.mshr_capacity = 16; // Modern L1D MSHR capacity for queuing contention.
    ae_params.branch_penalty = knobs_.branch_mispredict_penalty;
    analytical_engine_ = analytical_engine_t(ae_params);
}

register_scoreboard_t &
cpu_core_t::get_scoreboard_for_tid(memref_tid_t tid)
{
    if (!has_primary_tid_) {
        has_primary_tid_ = true;
        primary_tid_ = tid;
        return scoreboard_;
    }
    if (tid == primary_tid_) {
        return scoreboard_;
    }
    auto it = smt_scoreboards_.find(tid);
    if (it == smt_scoreboards_.end()) {
        auto ins = smt_scoreboards_.emplace(tid, register_scoreboard_t());
        return ins.first->second;
    }
    return it->second;
}

smt_pid_stats_t &
cpu_core_t::get_or_create_pid_stats(memref_pid_t pid)
{
    smt_pid_stats_t &st = pid_stats_[pid];
    st.pid = pid;
    return st;
}

void
cpu_core_t::record_pid_tlb_outcome(memref_pid_t pid, bool is_instr,
                                   const tlb_access_result_t &t_res)
{
    smt_pid_stats_t &ps = get_or_create_pid_stats(pid);
    if (is_instr) {
        if (t_res.hit_l1) {
            ++ps.itlb_hits;
        } else {
            ++ps.itlb_misses;
            if (t_res.hit_l2) {
                ++ps.l2tlb_hits;
            } else {
                ++ps.l2tlb_misses;
                if (t_res.ptw_walk) {
                    ps.ptw_walks += (t_res.num_ptw_walks > 0) ? t_res.num_ptw_walks : 1;
                }
            }
        }
    } else {
        if (t_res.hit_l1) {
            ++ps.dtlb_hits;
        } else {
            ++ps.dtlb_misses;
            if (t_res.hit_l2) {
                ++ps.l2tlb_hits;
            } else {
                ++ps.l2tlb_misses;
                if (t_res.ptw_walk) {
                    ps.ptw_walks += (t_res.num_ptw_walks > 0) ? t_res.num_ptw_walks : 1;
                }
            }
        }
    }
}

void
cpu_core_t::record_pid_cache_outcome(memref_pid_t pid, bool is_instr,
                                     const cache_access_result_t &c_res,
                                     int64_t l1i_mshr_delta, int64_t l1d_mshr_delta,
                                     int64_t l2_mshr_delta, int64_t l3_mshr_delta)
{
    smt_pid_stats_t &ps = get_or_create_pid_stats(pid);
    ps.l1i_mshr_allocs += l1i_mshr_delta;
    ps.l1d_mshr_allocs += l1d_mshr_delta;
    ps.l2_mshr_allocs += l2_mshr_delta;
    ps.l3_mshr_allocs += l3_mshr_delta;

    if (is_instr) {
        if (c_res.level == cache_hit_level_t::HIT_L1I) {
            ++ps.l1i_hits;
        } else {
            ++ps.l1i_misses;
            if (c_res.level == cache_hit_level_t::HIT_L2) {
                ++ps.l2_hits;
            } else {
                ++ps.l2_misses;
                if (c_res.level == cache_hit_level_t::HIT_L3) {
                    ++ps.llc_hits;
                } else {
                    ++ps.llc_misses;
                    ++ps.dram_accesses;
                }
            }
        }
    } else {
        if (c_res.level == cache_hit_level_t::HIT_L1D) {
            ++ps.l1d_hits;
        } else {
            ++ps.l1d_misses;
            if (c_res.level == cache_hit_level_t::HIT_L2) {
                ++ps.l2_hits;
            } else {
                ++ps.l2_misses;
                if (c_res.level == cache_hit_level_t::HIT_L3) {
                    ++ps.llc_hits;
                } else {
                    ++ps.llc_misses;
                    ++ps.dram_accesses;
                }
            }
        }
    }
}

bool
cpu_core_t::process_memref(const memref_t &memref)
{
    // If the Front-End is currently stalled recovering from a branch misprediction:
    if (current_cycle_ < branch_recovery_until_cycle_) {
        // Advance the simulation clock to model the pipeline flush restart latency.
        uint64_t flush_delta = branch_recovery_until_cycle_ - current_cycle_;
        step_cycles(flush_delta);
    }

    // Build a dynamic instruction record for the incoming trace reference.
    dyn_instruction_t instr;
    instr.seq_id = next_seq_id_++;
    instr.pid = memref.data.pid;
    instr.tid = memref.data.tid;
    instr.fetch_cycle = current_cycle_;

    // 1. Classify operation and handle Front-End instruction fetch.
    if (type_is_instr(memref.instr.type)) {
        instr.pc = memref.instr.addr;
        instr.op_type = cpu_op_type_t::OP_ALU;
        // Pseudo-assign architectural register dependencies based on PC hash.
        instr.dest_reg = static_cast<int>((instr.pc >> 3) % 32);
        instr.src_regs.push_back(static_cast<int>((instr.pc >> 4) % 32));
        ++total_instructions_fetched_;
        ++get_or_create_pid_stats(instr.pid).instructions_fetched;

        // Route instruction fetch through L1 Instruction TLB if connected.
        tlb_access_result_t itlb_res;
        if (itlb_ != nullptr) {
            itlb_res = itlb_->request_with_latency(memref);
            record_pid_tlb_outcome(instr.pid, /*is_instr=*/true, itlb_res);
            if (!itlb_res.hit_l1) {
                // If ITLB misses, Front-End stalls fetching until translation completes!
                uint64_t itlb_miss_penalty = (itlb_res.latency_cycles > 1) ? (itlb_res.latency_cycles - 1) : 0;
                if (knobs_.fast_timing) {
                    analytical_engine_.add_frontend_stall(itlb_miss_penalty);
                    current_cycle_ = analytical_engine_.get_current_cycle();
                } else {
                    step_cycles(itlb_miss_penalty);
                }
                itlb_miss_stall_cycles_ += itlb_miss_penalty;
                if (itlb_res.is_page_fault && knobs_.page_fault_penalty > 0) {
                    // Isolate OS page-fault handler penalty (already included in step_cycles above).
                    page_fault_stall_cycles_ += knobs_.page_fault_penalty;
                }
            }
        }

        // Route instruction fetch through L1 Instruction Cache using physical address tag
        // (eliminating false cross-process VA aliasing in SMT multi-programmed workloads).
        if (cache_hierarchy_ != nullptr) {
            memref_t icache_ref = memref;
            if (itlb_res.has_paddr) {
                icache_ref.instr.addr = itlb_res.paddr;
            }
            int64_t l1i_m_before = (cache_hierarchy_->get_l1i_mshr(knobs_.core_id) != nullptr)
                ? cache_hierarchy_->get_l1i_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
            int64_t l2_m_before = (cache_hierarchy_->get_l2_mshr(knobs_.core_id) != nullptr)
                ? cache_hierarchy_->get_l2_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
            int64_t l3_m_before = (cache_hierarchy_->get_l3_mshr() != nullptr)
                ? cache_hierarchy_->get_l3_mshr()->get_stats().total_allocations : 0;

            cache_access_result_t icache_res =
                cache_hierarchy_->request_instruction(knobs_.core_id, icache_ref, current_cycle_);

            int64_t l1i_m_after = (cache_hierarchy_->get_l1i_mshr(knobs_.core_id) != nullptr)
                ? cache_hierarchy_->get_l1i_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
            int64_t l2_m_after = (cache_hierarchy_->get_l2_mshr(knobs_.core_id) != nullptr)
                ? cache_hierarchy_->get_l2_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
            int64_t l3_m_after = (cache_hierarchy_->get_l3_mshr() != nullptr)
                ? cache_hierarchy_->get_l3_mshr()->get_stats().total_allocations : 0;
            record_pid_cache_outcome(instr.pid, /*is_instr=*/true, icache_res,
                                     l1i_m_after - l1i_m_before, 0,
                                     l2_m_after - l2_m_before, l3_m_after - l3_m_before);

            if (icache_res.level != cache_hit_level_t::HIT_L1I) {
                // Front-End stalls fetching missing instruction cache line from L2/L3/DRAM!
                if (knobs_.fast_timing) {
                    analytical_engine_.add_frontend_stall(icache_res.latency_cycles);
                    current_cycle_ = analytical_engine_.get_current_cycle();
                } else {
                    step_cycles(icache_res.latency_cycles);
                }
                icache_miss_stall_cycles_ += icache_res.latency_cycles;
            }
        }

        // Branch detection heuristic (per-TID so SMT interleaving never triggers bogus branches):
        addr_t prev_pc = 0;
        auto pc_it = last_pc_by_tid_.find(instr.tid);
        if (pc_it != last_pc_by_tid_.end()) {
            prev_pc = pc_it->second;
        }
        if (prev_pc != 0 && (instr.pc > prev_pc + 16 || instr.pc < prev_pc)) {
            instr.op_type = cpu_op_type_t::OP_BRANCH_COND;
            // Update the shared branch predictor with this thread's observed target jump.
            branch_prediction_t pred = branch_predictor_.update(
                prev_pc, cpu_op_type_t::OP_BRANCH_COND, /*actual_taken=*/true,
                /*actual_target=*/instr.pc);

            // If the branch predictor or BTB mispredicted:
            if (pred.is_mispredicted()) {
                ++get_or_create_pid_stats(instr.pid).branch_mispredicts;
                // Incur pipeline squash penalty.
                if (knobs_.fast_timing) {
                    analytical_engine_.record_branch_mispredict();
                    current_cycle_ = analytical_engine_.get_current_cycle();
                    branch_squash_cycles_ += knobs_.branch_mispredict_penalty;
                } else {
                    branch_recovery_until_cycle_ = current_cycle_ + knobs_.branch_mispredict_penalty;
                    branch_squash_cycles_ += knobs_.branch_mispredict_penalty;

                    // 1. Speculative Wrong-Path Execution!
                    if (wrong_path_engine_.is_enabled()) {
                        std::vector<dyn_instruction_t> wrong_path =
                            wrong_path_engine_.generate_wrong_path_stream(
                                instr.seq_id, prev_pc, pred, knobs_.fetch_width,
                                knobs_.branch_mispredict_penalty, instr.pid, instr.tid,
                                next_seq_id_);

                        register_scoreboard_t &tid_sb = get_scoreboard_for_tid(instr.tid);
                        for (auto &wp_instr : wrong_path) {
                            wrong_path_engine_.simulate_speculative_fetch(
                                knobs_.core_id, wp_instr, cache_hierarchy_, itlb_);

                            if (rob_.can_dispatch()) {
                                rob_.dispatch(wp_instr);
                                tid_sb.allocate_destination(wp_instr);

                                if (wp_instr.op_type == cpu_op_type_t::OP_LOAD) {
                                    if (lsq_.can_dispatch_load()) {
                                        lsq_.dispatch_load(wp_instr);
                                        wrong_path_engine_.simulate_speculative_load(
                                            knobs_.core_id, wp_instr, cache_hierarchy_, dtlb_);
                                    }
                                } else if (wp_instr.op_type == cpu_op_type_t::OP_STORE) {
                                    if (lsq_.can_dispatch_store()) {
                                        lsq_.dispatch_store(wp_instr);
                                    }
                                }
                            }
                        }
                    }

                    // 2. TID-scoped squash: only squash younger speculative instructions of THIS thread!
                    size_t squashed = rob_.squash_after(instr.seq_id, instr.tid);
                    get_scoreboard_for_tid(instr.tid).squash_after(instr.seq_id);
                    lsq_.squash_after(instr.seq_id, instr.tid);
                    wrong_path_engine_.record_squash(squashed);
                }
            }
        }
        last_pc_by_tid_[instr.tid] = instr.pc;
    } else if (memref.data.type == TRACE_TYPE_READ) {
        // Data Load instruction.
        instr.pc = memref.data.pc;
        instr.op_type = cpu_op_type_t::OP_LOAD;
        instr.mem_addr = memref.data.addr;
        instr.mem_size = memref.data.size;
        instr.is_write = false;
        instr.dest_reg = static_cast<int>((instr.mem_addr >> 3) % 32);
        instr.src_regs.push_back(static_cast<int>((instr.pc >> 3) % 32));
        ++total_loads_;
        ++get_or_create_pid_stats(instr.pid).loads;
    } else if (memref.data.type == TRACE_TYPE_WRITE) {
        // Data Store instruction.
        instr.pc = memref.data.pc;
        instr.op_type = cpu_op_type_t::OP_STORE;
        instr.mem_addr = memref.data.addr;
        instr.mem_size = memref.data.size;
        instr.is_write = true;
        instr.dest_reg = -1; // Stores do not produce register results.
        instr.src_regs.push_back(static_cast<int>((instr.pc >> 3) % 32));
        instr.src_regs.push_back(static_cast<int>((instr.mem_addr >> 3) % 32));
        ++total_stores_;
        ++get_or_create_pid_stats(instr.pid).stores;
    } else {
        // Non-memory, non-instruction markers do not consume pipeline slots.
        return true;
    }

    // 2. Dispatch the instruction into the ROB and LSQ (handling backpressure stalls).
    dispatch_instruction(instr);

    // 3. Execute the instruction through dependencies and memory hierarchy.
    execute_instruction(instr);

    // 4. Advance simulation clock and commit ready instructions in program order.
    if (knobs_.fast_timing) {
        analytical_engine_.advance_instruction();
        current_cycle_ = analytical_engine_.get_current_cycle();
        // In fast timing mode, commit completed instructions directly without waiting in a cycle-by-cycle loop.
        std::vector<dyn_instruction_t> retired_instrs;
        size_t committed = rob_.commit(knobs_.commit_width, current_cycle_ + 1000000000ULL, retired_instrs);
        total_uops_retired_ += committed;
        for (const auto &ret_instr : retired_instrs) {
            if (ret_instr.op_type == cpu_op_type_t::OP_LOAD) {
                lsq_.commit_load(ret_instr.seq_id);
            } else if (ret_instr.op_type == cpu_op_type_t::OP_STORE) {
                lsq_.commit_store(ret_instr.seq_id);
            } else {
                ++total_instructions_retired_;
                ++get_or_create_pid_stats(ret_instr.pid).instructions_retired;
            }
        }
        std::vector<dyn_instruction_t> drained_stores;
        lsq_.drain_stores(knobs_.commit_width, drained_stores);
    } else {
        step_cycles(1);
    }

    return true;
}

void
cpu_core_t::dispatch_instruction(dyn_instruction_t &instr)
{
    // Check if the ROB or LSQ is full. If full, step simulation cycles until space frees up!
    if (knobs_.fast_timing) {
        // In fast timing mode, if the ROB or LSQ is full, retire up to commit_width instructions immediately.
        while (!rob_.can_dispatch() ||
               (instr.op_type == cpu_op_type_t::OP_LOAD && !lsq_.can_dispatch_load()) ||
               (instr.op_type == cpu_op_type_t::OP_STORE && !lsq_.can_dispatch_store())) {
            std::vector<dyn_instruction_t> retired_instrs;
            size_t committed = rob_.commit(knobs_.commit_width, current_cycle_ + 1000000000ULL, retired_instrs);
            if (committed == 0) {
                break;
            }
            total_uops_retired_ += committed;
            for (const auto &ret_instr : retired_instrs) {
                if (ret_instr.op_type == cpu_op_type_t::OP_LOAD) {
                    lsq_.commit_load(ret_instr.seq_id);
                } else if (ret_instr.op_type == cpu_op_type_t::OP_STORE) {
                    lsq_.commit_store(ret_instr.seq_id);
                } else {
                    ++total_instructions_retired_;
                    ++get_or_create_pid_stats(ret_instr.pid).instructions_retired;
                }
            }
            std::vector<dyn_instruction_t> drained_stores;
            lsq_.drain_stores(knobs_.commit_width, drained_stores);
        }
    } else {
        smt_pid_stats_t &ps_stall = get_or_create_pid_stats(instr.pid);
        while (!rob_.can_dispatch() ||
               (instr.op_type == cpu_op_type_t::OP_LOAD && !lsq_.can_dispatch_load()) ||
               (instr.op_type == cpu_op_type_t::OP_STORE && !lsq_.can_dispatch_store())) {
            if (!rob_.can_dispatch()) {
                ++ps_stall.rob_full_stalls;
            }
            if (instr.op_type == cpu_op_type_t::OP_LOAD && !lsq_.can_dispatch_load()) {
                ++ps_stall.lq_full_stalls;
            }
            if (instr.op_type == cpu_op_type_t::OP_STORE && !lsq_.can_dispatch_store()) {
                ++ps_stall.sq_full_stalls;
            }
            // Advance clock to allow in-flight instructions to finish and retire.
            step_cycles(1);
        }
    }

    // Record dispatch cycle.
    instr.dispatch_cycle = current_cycle_;
    instr.stage = pipeline_stage_t::STAGE_DISPATCH;

    smt_pid_stats_t &ps = get_or_create_pid_stats(instr.pid);
    // Dispatch into the shared Reorder Buffer.
    rob_.dispatch(instr);
    ++ps.rob_dispatches;
    size_t rob_pk = rob_.get_pid_peak_occupancy(instr.pid);
    if (rob_pk > ps.peak_rob_occupancy) {
        ps.peak_rob_occupancy = rob_pk;
    }

    // Dispatch into the shared Load-Store Queue if a memory operation.
    if (instr.op_type == cpu_op_type_t::OP_LOAD) {
        lsq_.dispatch_load(instr);
        ++ps.lq_dispatches;
        size_t lq_pk = lsq_.get_pid_lq_peak_occupancy(instr.pid);
        if (lq_pk > ps.peak_lq_occupancy) {
            ps.peak_lq_occupancy = lq_pk;
        }
    } else if (instr.op_type == cpu_op_type_t::OP_STORE) {
        lsq_.dispatch_store(instr);
        ++ps.sq_dispatches;
        size_t sq_pk = lsq_.get_pid_sq_peak_occupancy(instr.pid);
        if (sq_pk > ps.peak_sq_occupancy) {
            ps.peak_sq_occupancy = sq_pk;
        }
    }

    // Allocate destination register in this thread's architectural register scoreboard.
    get_scoreboard_for_tid(instr.tid).allocate_destination(instr);
}

void
cpu_core_t::execute_instruction(dyn_instruction_t &instr)
{
    register_scoreboard_t &tid_sb = get_scoreboard_for_tid(instr.tid);
    // Evaluate when all source register operands become ready via this thread's scoreboard.
    uint64_t operand_ready_cycle = current_cycle_;
    tid_sb.check_sources_ready(instr, current_cycle_, operand_ready_cycle);

    // Earliest issue cycle is max(current_cycle_, operand_ready_cycle).
    uint64_t issue_cycle = std::max(current_cycle_, operand_ready_cycle);
    instr.issue_cycle = issue_cycle;
    instr.stage = pipeline_stage_t::STAGE_EXECUTE;

    uint64_t completion_cycle = issue_cycle;

    // Handle execution based on operation category.
    if (instr.op_type == cpu_op_type_t::OP_LOAD) {
        instr.stage = pipeline_stage_t::STAGE_MEMORY;
        uint64_t forwarding_store_id = 0;
        // 1. Probe Store Queue for Store-to-Load Forwarding (PID-isolated for SMT safety)!
        if (lsq_.check_store_forwarding(instr.seq_id, instr.mem_addr, instr.mem_size,
                                        forwarding_store_id, instr.pid)) {
            // Store forwarding hit: 1 cycle latency bypass without accessing cache/TLB!
            completion_cycle = issue_cycle + 1;
            ++get_or_create_pid_stats(instr.pid).lsq_forwardings;
            if (vma_mmu_tracker_ != nullptr) {
                vma_mmu_tracker_->record_forwarded_data_access(
                    instr.pid, instr.mem_addr, instr.mem_size);
            }
        } else {
            // 2. Not forwarded: must access DTLB and 3-level data cache hierarchy.
            uint64_t tlb_latency = 1; // Default 1-cycle L1 DTLB hit.
            tlb_access_result_t t_res;
            if (dtlb_ != nullptr) {
                memref_t memref = {};
                memref.data.type = TRACE_TYPE_READ;
                memref.data.addr = instr.mem_addr;
                memref.data.size = instr.mem_size;
                memref.data.pid = instr.pid;
                memref.data.tid = instr.tid;
                memref.data.pc = instr.pc;
                t_res = dtlb_->request_with_latency(memref);
                tlb_latency = t_res.latency_cycles;
                record_pid_tlb_outcome(instr.pid, /*is_instr=*/false, t_res);
                if (t_res.is_page_fault && knobs_.page_fault_penalty > 0) {
                    // Genuine OS demand page fault traps to kernel and serializes the core.
                    uint64_t pf_pen = knobs_.page_fault_penalty;
                    if (knobs_.fast_timing) {
                        analytical_engine_.add_frontend_stall(pf_pen);
                        current_cycle_ = analytical_engine_.get_current_cycle();
                    } else {
                        step_cycles(pf_pen);
                    }
                    page_fault_stall_cycles_ += pf_pen;
                    tlb_latency = (tlb_latency > pf_pen) ? (tlb_latency - pf_pen) : 1;
                    issue_cycle = std::max(current_cycle_, operand_ready_cycle);
                }
            }
            if (vma_mmu_tracker_ != nullptr) {
                vma_mmu_tracker_->record_data_access(
                    instr.pid, instr.mem_addr, instr.mem_size, t_res);
            }

            // 3. Probe 3-Level Data Cache Hierarchy using physical address tag!
            uint64_t cache_latency = 4; // Default L1D hit latency.
            if (cache_hierarchy_ != nullptr) {
                memref_t memref = {};
                memref.data.type = TRACE_TYPE_READ;
                memref.data.addr = t_res.has_paddr ? t_res.paddr : instr.mem_addr;
                memref.data.size = instr.mem_size;
                memref.data.pid = instr.pid;
                memref.data.tid = instr.tid;
                memref.data.pc = instr.pc;
                int64_t l1d_m_before = (cache_hierarchy_->get_l1d_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l1d_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l2_m_before = (cache_hierarchy_->get_l2_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l2_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l3_m_before = (cache_hierarchy_->get_l3_mshr() != nullptr)
                    ? cache_hierarchy_->get_l3_mshr()->get_stats().total_allocations : 0;

                cache_access_result_t c_res =
                    cache_hierarchy_->request(knobs_.core_id, memref, current_cycle_);
                cache_latency = c_res.latency_cycles;

                int64_t l1d_m_after = (cache_hierarchy_->get_l1d_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l1d_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l2_m_after = (cache_hierarchy_->get_l2_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l2_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l3_m_after = (cache_hierarchy_->get_l3_mshr() != nullptr)
                    ? cache_hierarchy_->get_l3_mshr()->get_stats().total_allocations : 0;
                record_pid_cache_outcome(instr.pid, /*is_instr=*/false, c_res,
                                         0, l1d_m_after - l1d_m_before,
                                         l2_m_after - l2_m_before, l3_m_after - l3_m_before);
            }

            // Total load completion latency: translation latency + cache latency.
            completion_cycle = issue_cycle + tlb_latency + cache_latency;

            // In fast timing mode, record memory miss and calculate HoL blocking stalls.
            if (knobs_.fast_timing) {
                uint64_t total_mem_latency = tlb_latency + cache_latency;
                analytical_engine_.record_memory_miss(total_mem_latency);
                current_cycle_ = analytical_engine_.get_current_cycle();
            }
        }
    } else if (instr.op_type == cpu_op_type_t::OP_STORE) {
        // Translate store memory address via L1 Data TLB during Address Generation (AGU).
        uint64_t tlb_latency = 1; // Default 1-cycle translation.
        tlb_access_result_t t_res;
        if (dtlb_ != nullptr) {
            memref_t memref = {};
            memref.data.type = TRACE_TYPE_WRITE;
            memref.data.addr = instr.mem_addr;
            memref.data.size = instr.mem_size;
            memref.data.pid = instr.pid;
            memref.data.tid = instr.tid;
            memref.data.pc = instr.pc;
            t_res = dtlb_->request_with_latency(memref);
            tlb_latency = t_res.latency_cycles;
            record_pid_tlb_outcome(instr.pid, /*is_instr=*/false, t_res);
            if (t_res.is_page_fault && knobs_.page_fault_penalty > 0) {
                // Genuine OS demand page fault traps to kernel and serializes the core.
                uint64_t pf_pen = knobs_.page_fault_penalty;
                if (knobs_.fast_timing) {
                    analytical_engine_.add_frontend_stall(pf_pen);
                    current_cycle_ = analytical_engine_.get_current_cycle();
                } else {
                    step_cycles(pf_pen);
                }
                page_fault_stall_cycles_ += pf_pen;
                tlb_latency = (tlb_latency > pf_pen) ? (tlb_latency - pf_pen) : 1;
                issue_cycle = std::max(current_cycle_, operand_ready_cycle);
            }
        }
        instr.mem_paddr = t_res.has_paddr ? t_res.paddr : instr.mem_addr;
        if (vma_mmu_tracker_ != nullptr) {
            vma_mmu_tracker_->record_data_access(
                instr.pid, instr.mem_addr, instr.mem_size, t_res);
        }
        // Store address calculation and translation completes at issue_cycle + tlb_latency.
        // It writes to Store Queue and drains to L1D upon in-order ROB commit.
        completion_cycle = issue_cycle + tlb_latency;
    } else {
        // General ALU instructions complete after configured execution latency.
        completion_cycle = issue_cycle + knobs_.alu_latency;
    }

    // Publish result to this thread's scoreboard on writeback.
    tid_sb.mark_writeback(instr, completion_cycle);
    // Mark instruction ready in the Reorder Buffer at completion_cycle.
    rob_.mark_ready(instr.seq_id, completion_cycle);
}

void
cpu_core_t::step_cycles(uint64_t num_cycles)
{
    // Advance simulation clock by num_cycles.
    for (uint64_t c = 0; c < num_cycles; ++c) {
        ++current_cycle_;
        if (cache_hierarchy_ != nullptr) {
            cache_hierarchy_->tick_mshrs(current_cycle_);
        }

        // 1. In-order retirement: commit up to commit_width completed instructions from ROB.
        std::vector<dyn_instruction_t> retired_instrs;
        size_t committed = rob_.commit(knobs_.commit_width, current_cycle_, retired_instrs);
        total_uops_retired_ += committed;

        // Process retiring instructions.
        for (const auto &ret_instr : retired_instrs) {
            if (ret_instr.op_type == cpu_op_type_t::OP_LOAD) {
                // Retire load from Load Queue.
                lsq_.commit_load(ret_instr.seq_id);
            } else if (ret_instr.op_type == cpu_op_type_t::OP_STORE) {
                // Mark store committed in Store Queue, allowing it to drain to L1D cache.
                lsq_.commit_store(ret_instr.seq_id);
            } else {
                // Architectural instruction commit (OP_ALU / OP_BRANCH_*).
                ++total_instructions_retired_;
                ++get_or_create_pid_stats(ret_instr.pid).instructions_retired;
            }
        }

        // 2. Drain committed stores from Store Queue to L1D cache in program order.
        std::vector<dyn_instruction_t> drained_stores;
        lsq_.drain_stores(knobs_.commit_width, drained_stores);
        for (const auto &st_instr : drained_stores) {
            // Issue store write to the 3-level data cache hierarchy using physical address tag.
            if (cache_hierarchy_ != nullptr) {
                memref_t memref = {};
                memref.data.type = TRACE_TYPE_WRITE;
                addr_t paddr = st_instr.mem_paddr;
                if (paddr == 0 && dtlb_ != nullptr) {
                    addr_t ppn = 0;
                    page_size_kind_t kind = page_size_kind_t::PAGE_SIZE_4KB;
                    if (dtlb_->lookup_entry(st_instr.pid, st_instr.mem_addr, &ppn, &kind)) {
                        paddr = (ppn << 12) | (st_instr.mem_addr & 0xFFFULL);
                    }
                }
                memref.data.addr = (paddr != 0) ? paddr : st_instr.mem_addr;
                memref.data.size = st_instr.mem_size;
                memref.data.pid = st_instr.pid;
                memref.data.tid = st_instr.tid;
                memref.data.pc = st_instr.pc;
                int64_t l1d_m_before = (cache_hierarchy_->get_l1d_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l1d_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l2_m_before = (cache_hierarchy_->get_l2_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l2_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l3_m_before = (cache_hierarchy_->get_l3_mshr() != nullptr)
                    ? cache_hierarchy_->get_l3_mshr()->get_stats().total_allocations : 0;

                cache_access_result_t c_res =
                    cache_hierarchy_->request(knobs_.core_id, memref, current_cycle_);

                int64_t l1d_m_after = (cache_hierarchy_->get_l1d_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l1d_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l2_m_after = (cache_hierarchy_->get_l2_mshr(knobs_.core_id) != nullptr)
                    ? cache_hierarchy_->get_l2_mshr(knobs_.core_id)->get_stats().total_allocations : 0;
                int64_t l3_m_after = (cache_hierarchy_->get_l3_mshr() != nullptr)
                    ? cache_hierarchy_->get_l3_mshr()->get_stats().total_allocations : 0;
                record_pid_cache_outcome(st_instr.pid, /*is_instr=*/false, c_res,
                                         0, l1d_m_after - l1d_m_before,
                                         l2_m_after - l2_m_before, l3_m_after - l3_m_before);
            }
        }
    }
}

void
cpu_core_t::flush_and_drain_pipeline()
{
    // Drain all remaining in-flight instructions from the ROB.
    if (knobs_.fast_timing) {
        while (!rob_.empty()) {
            std::vector<dyn_instruction_t> retired_instrs;
            size_t committed = rob_.commit(knobs_.commit_width, current_cycle_ + 1000000000ULL, retired_instrs);
            if (committed == 0) {
                break;
            }
            total_uops_retired_ += committed;
            for (const auto &ret_instr : retired_instrs) {
                if (ret_instr.op_type == cpu_op_type_t::OP_LOAD) {
                    lsq_.commit_load(ret_instr.seq_id);
                } else if (ret_instr.op_type == cpu_op_type_t::OP_STORE) {
                    lsq_.commit_store(ret_instr.seq_id);
                } else {
                    ++total_instructions_retired_;
                    ++get_or_create_pid_stats(ret_instr.pid).instructions_retired;
                }
            }
            std::vector<dyn_instruction_t> drained_stores;
            lsq_.drain_stores(knobs_.commit_width, drained_stores);
        }
    } else {
        while (!rob_.empty()) {
            step_cycles(1);
        }
    }
}

double
cpu_core_t::get_ipc() const
{
    // Calculate Instructions Per Cycle.
    if (current_cycle_ == 0)
        return 0.0;
    return static_cast<double>(total_instructions_retired_) /
        static_cast<double>(current_cycle_);
}

double
cpu_core_t::get_cpi() const
{
    // Calculate Cycles Per Instruction.
    if (total_instructions_retired_ == 0)
        return 0.0;
    return static_cast<double>(current_cycle_) /
        static_cast<double>(total_instructions_retired_);
}

void
cpu_core_t::print_stats(std::ostream &os, const std::string &prefix) const
{
    // Print formatted CPU Core performance summary.
    os << prefix << "Core #" << knobs_.core_id << " Out-of-Order CPU Pipeline stats:\n";
    os << prefix << "  Total instructions fetched:    " << std::setw(12)
       << total_instructions_fetched_ << "\n";
    os << prefix << "  Total instructions retired:    " << std::setw(12)
       << total_instructions_retired_ << "\n";
    os << prefix << "  Total loads:                   " << std::setw(12)
       << total_loads_ << "\n";
    os << prefix << "  Total stores:                  " << std::setw(12)
       << total_stores_ << "\n";
    os << prefix << "  Branch squash penalty cycles:  " << std::setw(12)
       << branch_squash_cycles_ << "\n";
    os << prefix << "  L1I cache miss stall cycles:   " << std::setw(12)
       << icache_miss_stall_cycles_ << "\n";
    os << prefix << "  Total execution cycles:        " << std::setw(12)
       << current_cycle_ << "\n";
    os << std::fixed << std::setprecision(4);
    os << prefix << "  Overall CPI:                   " << std::setw(12)
       << get_cpi() << "\n";
    os << prefix << "  Overall IPC:                   " << std::setw(12)
       << get_ipc() << "\n";

    // Print sub-component breakdowns.
    branch_predictor_.print_stats(os, prefix + "  ");
    rob_.print_stats(os, prefix + "  ");
    lsq_.print_stats(os, prefix + "  ");
    wrong_path_engine_.print_stats(os, prefix + "  ");
}

void
cpu_core_t::reset()
{
    // Reset all internal structures and metrics.
    branch_predictor_.reset();
    scoreboard_.reset();
    rob_.reset();
    lsq_.reset();
    wrong_path_engine_.reset();
    current_cycle_ = 1;
    next_seq_id_ = 1;
    branch_recovery_until_cycle_ = 0;
    has_primary_tid_ = false;
    primary_tid_ = 0;
    smt_scoreboards_.clear();
    last_pc_by_tid_.clear();
    pid_stats_.clear();
    total_instructions_fetched_ = 0;
    total_instructions_retired_ = 0;
    total_uops_retired_ = 0;
    total_loads_ = 0;
    total_stores_ = 0;
    branch_squash_cycles_ = 0;
    icache_miss_stall_cycles_ = 0;
    itlb_miss_stall_cycles_ = 0;
    page_fault_stall_cycles_ = 0;
}

} // namespace drmemtrace
} // namespace dynamorio
