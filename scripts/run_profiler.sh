#!/usr/bin/env bash
# ==============================================================================
# run_profiler.sh: In-Process Workload Instrumentation Runner (drprofile)
#
# Runs applications under DynamoRIO's lightweight drprofile client (no CPU/cache
# simulator, no IPC pipe) to collect:
#   - Total dynamic instructions & instruction mix (categories + opcodes)
#   - Total memory references (loads, stores, bytes read/written)
#   - Unique 4KB, 32KB, 2MB, 1GB virtual regions & VMAs (code, data, union)
#   - Per-VMA profiles & top-K data reference concentration (K=1..64)
#   - Active VMA working-set statistics across instruction windows (avg/med/P95/P99/max)
#   - Aggregate CSV output for offline analysis
# ==============================================================================

set -eo pipefail

SCRIPT_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "$REPO_ROOT"

DRRUN="${REPO_ROOT}/build/bin64/drrun"
TOOL_FILE="${REPO_ROOT}/build/tools/drprofile.drrun64"
OUT_DIR="${REPO_ROOT}/profile_results"
APP=""
MODE="smoke"
TOP_PAGES=20
TOP_OPCODES=25
WINDOW_INSTRS=100000
CSV_FILE=""
NO_MEM=0
GUPS_MEM=""
DRY_RUN=0
SUMMARY_ONLY=0
CUSTOM_NAME=""
CUSTOM_CMD=()

usage() {
    cat <<EOF
Usage:
  ./scripts/run_profiler.sh --app <name> [OPTIONS]          Profile built-in benchmark(s)
  ./scripts/run_profiler.sh [OPTIONS] -- <cmd> [args...]    Profile any custom command

Options:
  --app <name>          Benchmark: hello, btree, gups, hashjoin, xsbench, all
  --mode <mode>         Benchmark scale: smoke (default) or large
  --gups-mem <GB>       Override GUPS table size in GB (0 = 256MB)
  --name <label>        Report label when profiling a custom command (default: binary name)
  --top-pages <N>       Number of top hot 4KB/2MB pages to report (default: 20)
  --top-opcodes <N>     Number of top opcodes to report, 0 = all (default: 25)
  --window-instrs <N>   Instruction window size for active VMA working-set stats (default: 100000, 0 = disable)
  --csv <path>          Aggregate CSV path (default: <outdir>/aggregate_summary.csv)
  --no-mem              Skip memory address tracking (instruction mix + code VMA only, fastest)
  --outdir <dir>        Output directory for profile reports (default: profile_results)
  --summary-only        Print summary table from existing reports in --outdir without running
  --dry-run             Print drrun command(s) without executing
  -h, --help            Show this help message

Examples:
  ./scripts/run_profiler.sh --app hello,btree,xsbench --mode smoke
  ./scripts/run_profiler.sh --app btree --mode smoke --window-instrs 50000
  ./scripts/run_profiler.sh --no-mem --name btree_nomem -- ./apps/BTree 1000 100
  ./scripts/run_profiler.sh --summary-only
EOF
    exit 0
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --app)
            APP="$(echo "$2" | tr '[:upper:]' '[:lower:]')"
            shift 2
            ;;
        --mode)
            MODE="$(echo "$2" | tr '[:upper:]' '[:lower:]')"
            shift 2
            ;;
        --gups-mem)
            GUPS_MEM="$2"
            shift 2
            ;;
        --name)
            CUSTOM_NAME="$2"
            shift 2
            ;;
        --top-pages)
            TOP_PAGES="$2"
            shift 2
            ;;
        --top-opcodes)
            TOP_OPCODES="$2"
            shift 2
            ;;
        --window-instrs)
            WINDOW_INSTRS="$2"
            shift 2
            ;;
        --csv)
            CSV_FILE="$2"
            shift 2
            ;;
        --no-mem)
            NO_MEM=1
            shift
            ;;
        --outdir)
            OUT_DIR="$2"
            shift 2
            ;;
        --summary-only)
            SUMMARY_ONLY=1
            shift
            ;;
        --dry-run)
            DRY_RUN=1
            shift
            ;;
        -h|--help)
            usage
            ;;
        --)
            shift
            CUSTOM_CMD=("$@")
            break
            ;;
        *)
            echo "Error: Unknown option '$1'" >&2
            echo "Tip: Pass custom commands after '--', e.g.: ./scripts/run_profiler.sh -- ./apps/hello" >&2
            exit 1
            ;;
    esac
done

mkdir -p "$OUT_DIR"
if [[ -z "$CSV_FILE" ]]; then
    CSV_FILE="${OUT_DIR}/aggregate_summary.csv"
fi

print_summary_table() {
    echo "============================================================================================================================================================"
    echo "                                               WORKLOAD INSTRUMENTATION PROFILE SUMMARY (drprofile)                                                         "
    echo "============================================================================================================================================================"
    printf "%-18s | %11s | %11s | %6s | %6s | %5s | %4s | %8s | %16s | %7s | %8s\n" \
        "Workload" "Instrs" "Data Refs" "4KB(U)" "32K(U)" "2M(U)" "1G(U)" "PeakVMA" "ActVMA(avg/p99/m)" "Top10%" "Duration"
    echo "-------------------+-------------+-------------+--------+--------+-------+------+----------+------------------+---------+---------"

    for pfile in "${OUT_DIR}"/profile_*.log; do
        [[ -f "$pfile" ]] || continue

        local base label instrs drefs u4k u32k u2m u1g pvmas aavg ap99 amax act_str top10 dur
        base="$(basename "$pfile")"
        label="$(echo "$base" | sed -E 's/^profile_//; s/\.log$//')"

        instrs="$(awk -F', *' '$1=="total_instructions" {print $2}' "$pfile" 2>/dev/null || true)"
        drefs="$(awk -F', *' '$1=="total_data_references" {print $2}' "$pfile" 2>/dev/null || true)"
        u4k="$(awk -F', *' '$1=="unique_4kb_pages_total" {print $2}' "$pfile" 2>/dev/null || true)"
        u32k="$(awk -F', *' '$1=="unique_32kb_regions_total" {print $2}' "$pfile" 2>/dev/null || true)"
        u2m="$(awk -F', *' '$1=="unique_2mb_pages_total" {print $2}' "$pfile" 2>/dev/null || true)"
        u1g="$(awk -F', *' '$1=="unique_1gb_regions_total" {print $2}' "$pfile" 2>/dev/null || true)"
        pvmas="$(awk -F', *' '$1=="vma_peak_app_count" {print $2}' "$pfile" 2>/dev/null || true)"
        aavg="$(awk -F', *' '$1=="vma_active_avg" {printf "%.1f", $2}' "$pfile" 2>/dev/null || true)"
        ap99="$(awk -F', *' '$1=="vma_active_p99" {printf "%.1f", $2}' "$pfile" 2>/dev/null || true)"
        amax="$(awk -F', *' '$1=="vma_active_max" {print $2}' "$pfile" 2>/dev/null || true)"
        if [[ -n "$aavg" ]]; then
            act_str="${aavg}/${ap99}/${amax}"
        else
            act_str="N/A"
        fi
        top10="$(awk -F', *' '$1=="hot_pages_top10_share_pct" {printf "%.1f%%", $2}' "$pfile" 2>/dev/null || true)"
        dur="$(awk -F', *' '$1=="profile_duration" {print $2}' "$pfile" 2>/dev/null || true)"

        printf "%-18s | %11s | %11s | %6s | %6s | %5s | %4s | %8s | %16s | %7s | %8s\n" \
            "$label" "${instrs:-N/A}" "${drefs:-N/A}" "${u4k:-N/A}" "${u32k:-N/A}" \
            "${u2m:-N/A}" "${u1g:-N/A}" "${pvmas:-N/A}" "$act_str" "${top10:-N/A}" "${dur:-N/A}"
    done
    echo "============================================================================================================================================================"
    echo "Full reports saved in: ${OUT_DIR}/  |  Aggregate CSV: ${CSV_FILE}"
}

if [[ $SUMMARY_ONLY -eq 1 ]]; then
    print_summary_table
    exit 0
fi

if [[ -z "$APP" && ${#CUSTOM_CMD[@]} -eq 0 ]]; then
    echo "Error: Specify --app <name> or provide a command after '--'." >&2
    usage
fi

if [[ $DRY_RUN -eq 0 ]]; then
    if [[ ! -x "$DRRUN" || ! -f "$TOOL_FILE" ]]; then
        echo "Error: drprofile client not built yet." >&2
        echo "Build it first via: ./scripts/build_profiler.sh" >&2
        exit 1
    fi
fi

run_profile() {
    local label="$1"
    shift
    local app_cmd=("$@")

    local report_file="${OUT_DIR}/profile_${label}.log"
    local console_file="${OUT_DIR}/console_${label}.log"

    local dr_args=(
        -t drprofile
        -output "$report_file"
        -csv "$CSV_FILE"
        -label "$label"
        -top_pages "$TOP_PAGES"
        -top_opcodes "$TOP_OPCODES"
        -window_instrs "$WINDOW_INSTRS"
    )
    if [[ $NO_MEM -eq 1 ]]; then
        dr_args+=(-no_mem)
    fi

    echo "================================================================================"
    echo " [PROFILE] Workload: ${label}"
    echo " [CMD]     ${DRRUN} ${dr_args[*]} -- ${app_cmd[*]}"
    echo " [OUT]     ${report_file}"
    echo "================================================================================"

    if [[ $DRY_RUN -eq 1 ]]; then
        echo "[DRY-RUN] Skipping execution."
        return 0
    fi

    local t_start t_end elapsed dur_str comp_time
    t_start="$(date +%s)"

    "${DRRUN}" "${dr_args[@]}" -- "${app_cmd[@]}" > "$console_file" 2>&1
    local ret=$?

    t_end="$(date +%s)"
    elapsed=$(( t_end - t_start ))
    dur_str="$(printf "%02d:%02d:%02d" $(( elapsed / 3600 )) $(( (elapsed % 3600) / 60 )) $(( elapsed % 60 )))"
    comp_time="$(date +"%Y-%m-%d %H:%M:%S")"

    if [[ -f "$report_file" ]]; then
        {
            echo "profile_completed_at, ${comp_time}"
            echo "profile_duration, ${dur_str}"
            echo "profile_command, ${app_cmd[*]}"
        } >> "$report_file"
    fi

    if [[ $ret -eq 0 ]]; then
        echo "[DONE] [${comp_time}] ${label} profiled in ${dur_str}. Report: ${report_file}"
    else
        echo "[FAIL] [${comp_time}] ${label} exited with code ${ret} after ${dur_str}. Console: ${console_file}" >&2
    fi
    return $ret
}

if [[ ${#CUSTOM_CMD[@]} -gt 0 ]]; then
    label="${CUSTOM_NAME:-$(basename "${CUSTOM_CMD[0]}")}"
    run_profile "$label" "${CUSTOM_CMD[@]}"
else
    run_named_app() {
        local target="$1"
        case "$target" in
            hello)
                run_profile "hello_${MODE}" "${REPO_ROOT}/apps/hello"
                ;;
            btree)
                if [[ "$MODE" == "smoke" ]]; then
                    run_profile "btree_${MODE}" "${REPO_ROOT}/apps/BTree" "1000" "100"
                else
                    run_profile "btree_${MODE}" "${REPO_ROOT}/apps/BTree" "1000000" "100000" "256"
                fi
                ;;
            gups)
                local gmem="${GUPS_MEM}"
                if [[ -z "$gmem" ]]; then
                    [[ "$MODE" == "smoke" ]] && gmem="0" || gmem="1"
                fi
                run_profile "gups_${MODE}_${gmem}gb" "${REPO_ROOT}/apps/gups" "$gmem"
                ;;
            hashjoin)
                if [[ "$MODE" == "smoke" ]]; then
                    run_profile "hashjoin_${MODE}" "${REPO_ROOT}/apps/hashjoin/query10" "murmur3" \
                        "${REPO_ROOT}/apps/hashjoin/tpch-dbgen-master/customer.tbl" "150" \
                        "${REPO_ROOT}/apps/hashjoin/tpch-dbgen-master/orders.tbl" "1500" "17" "1"
                else
                    run_profile "hashjoin_${MODE}" "${REPO_ROOT}/apps/hashjoin/query10" "murmur3" \
                        "${REPO_ROOT}/apps/hashjoin/tpch-dbgen-master/customer.tbl" "150000" \
                        "${REPO_ROOT}/apps/hashjoin/tpch-dbgen-master/orders.tbl" "1500000" "131071" "1"
                fi
                ;;
            xsbench)
                if [[ "$MODE" == "smoke" ]]; then
                    run_profile "xsbench_${MODE}" "${REPO_ROOT}/apps/XSBench" "-s" "small" "-g" "100" "-p" "100" "-l" "100"
                else
                    run_profile "xsbench_${MODE}" "${REPO_ROOT}/apps/XSBench" "-s" "large" "-g" "1000" "-p" "1000" "-l" "10000"
                fi
                ;;
            *)
                echo "Error: Unknown app '${target}'. Valid: hello, btree, gups, hashjoin, xsbench, all" >&2
                exit 1
                ;;
        esac
    }

    if [[ "$APP" == "all" ]]; then
        for a in hello btree gups hashjoin xsbench; do
            run_named_app "$a"
        done
    else
        IFS=',' read -ra APP_ARR <<< "$APP"
        for a in "${APP_ARR[@]}"; do
            a="$(echo "$a" | xargs)"
            [[ -n "$a" ]] && run_named_app "$a"
        done
    fi
fi

if [[ $DRY_RUN -eq 0 ]]; then
    echo ""
    print_summary_table
fi
