#!/usr/bin/env bash
# ==============================================================================
# generate_jobs.sh: Jobfile Generator for DynamoRIO O3 CPU Simulator
#
# Generates clean, ready-to-run jobfiles in jobs/ pairing one or more INI
# configurations (and their distinct named simulator tools built by build.sh)
# with benchmark workloads across preset or custom scales.
# ==============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "$REPO_ROOT"

CONFIG_SPEC="all"
TOOL_OVERRIDE=""
PRESET="smoke"
APPS_SPEC=""
OUT_FILE=""
RESULTS_DIR="results"
SIM_REFS_OVERRIDE=""
EXIT_AFTER_OVERRIDE=""
HEARTBEAT_OVERRIDE=""
GUPS_MEM_OVERRIDE=""
FAST_TIMING=0
USE_ROI=1
ROI_FUNCS_OVERRIDE=""
ROI_MODE_OVERRIDE=""
EXTRA_DR_ARGS=""
SMT_APPS_SPEC=""
SMT_TRACES_SPEC=""
SMT_QUANTUM="4"
MAX_INSTRS="1000000"
APPEND=0
LIST_ONLY=0

usage() {
    cat <<EOF
Usage: ./generate_jobs.sh [OPTIONS]

Options:
  -c, --config, --configs <spec>  INI config path, bare stem, comma-separated list, or 'all'
                                  (default: all -> auto-discovers configs/*.ini)
  -t, --tool <name>               Distinct drrun tool name (e.g. sim_sector).
                                  Default: auto-selects sim_<cfg> if built, else drmemtrace
  -p, --preset <name>             Workload preset (default: smoke; case-insensitive):
                                    smoke  Fast sanity run (hello, btree, gups, hashjoin, xsbench)
                                    500M   500M refs + exit_after_tracing (heartbeat 25M)
                                    1B     1B refs + exit_after_tracing (heartbeat 50M)
                                    2B     2B refs + exit_after_tracing (heartbeat 50M)
                                    5B     5B refs + exit_after_tracing (heartbeat 100M)
                                    10B    10B refs + exit_after_tracing (heartbeat 100M)
                                    20B    20B refs + exit_after_tracing (heartbeat 250M)
                                    30B    30B refs + exit_after_tracing (heartbeat 250M)
  -a, --apps <list>               Comma-separated apps: hello,btree,gups,hashjoin,xsbench,all
  -o, --out <path>                Output jobfile path (default: jobs/jobfile.txt)
  --results-dir <dir>             Directory prefix for -stats_file outputs (default: results)
  --sim-refs <N>                  Override -sim_refs limit (0 = unlimited)
  --exit-after <N>                Override -exit_after_tracing limit (0 = disabled)
  --heartbeat <N>                 Override -heartbeat_interval
  --gups-mem <GB>                 Override GUPS table size in GB (0 = 256MB)
  --fast-timing                   Include -fast_timing flag in generated commands
  --roi                           Enable per-app CLI symbol ROI interception (default: ON):
                                    hello:    -record_function "main|0" -roi_mode func
                                    btree:    -record_function "next|0" -roi_mode after_func
                                    gups:     -record_function "HPCC_starts|1" -roi_mode after_func
                                    hashjoin: -record_function "verify|3" -roi_mode func
                                    xsbench:  -record_function "calculate_macro_xs|0" -roi_mode func
  --no-roi                        Disable ROI symbol interception (simulate entire program)
  --roi-funcs "<spec>"            Override -record_function spec (e.g. "find_leaf|3&insert|3")
  --roi-mode <func|after_func>    Override -roi_mode when using --roi-funcs (default: func)
  --smt-apps "<mix1>,<mix2>"      Live multi-programmed SMT app mixes joined with '+'
                                  (e.g. "btree+xsbench,btree+gups") run on 1 shared core via drrun
  --smt-traces "<t1+t2>,<t3+t4>"  Offline ChampSim SMT trace mixes joined with '+'
                                  (e.g. "/path/bc-0.trace.gz+/path/bfs-10.trace.gz")
  --smt-quantum <N>               Instructions per program per SMT turn (default: 4)
  --max-instrs <N>                Max total instructions for --smt-traces (default: 1000000; 0 = all)
  --extra-dr-args "<args>"        Additional flags appended to drrun before '--'
  --append                        Append generated jobs to existing output file
  --list                          List available configs, built simulators, apps, and presets
  -h, --help                      Show this help message

Examples:
  ./generate_jobs.sh                                        # Smoke jobs for all configs/*.ini
  ./generate_jobs.sh -c sector -p 2B -o jobs/sector_2b.txt  # 2B-ref jobs for configs/sector.ini
  ./generate_jobs.sh -c base,sector -a btree,gups -p 500M   # Compare base vs sector at 500M refs
  ./generate_jobs.sh -c base,sector --smt-apps "btree+xsbench" -p smoke -o jobs/smt_apps.txt
  ./generate_jobs.sh -c base,sector --smt-traces "/media/pravesh/Storage/ALL_TRACES/bc-0.trace.gz+/media/pravesh/Storage/ALL_TRACES/bfs-10.trace.gz" --max-instrs 1000000 -o jobs/smt_traces.txt
  ./generate_jobs.sh --list                                 # Show configs, simulators, and presets
EOF
    exit 0
}

resolve_config_path() {
    local input="$1"
    if [[ -f "$input" ]]; then
        echo "$input"
        return 0
    elif [[ -f "configs/${input}" ]]; then
        echo "configs/${input}"
        return 0
    elif [[ -f "configs/${input}.ini" ]]; then
        echo "configs/${input}.ini"
        return 0
    fi
    echo "Error: Configuration file not found: '${input}'" >&2
    exit 1
}

sanitize_name() {
    echo "$1" | sed -E 's/[^A-Za-z0-9_-]+/_/g; s/^_+//; s/_+$//'
}

list_all() {
    echo "Available Configurations (configs/*.ini):"
    for cf in configs/*.ini; do
        [[ -f "$cf" ]] || continue
        local stem tool_hint
        stem="$(basename "$cf" .ini)"
        if [[ -f "build/tools/sim_${stem}.drrun64" ]]; then
            tool_hint="built tool: sim_${stem}"
        else
            tool_hint="no distinct build yet (will use drmemtrace; run './build.sh -c ${cf}')"
        fi
        printf "  - %-28s [%s]\n" "$cf" "$tool_hint"
    done

    echo ""
    echo "Available Benchmarks (with default CLI ROI symbol interception):"
    echo "  - hello     Minimal sanity check binary (apps/hello)               [ROI: main|0 (func)]"
    echo "  - btree     B+ Tree pointer-chasing traversal (apps/BTree)         [ROI: next|0 (after_func)]"
    echo "  - gups      Random memory updates / TLB stressor (apps/gups)       [ROI: HPCC_starts|1 (after_func)]"
    echo "  - hashjoin  TPC-H Query 10 relational hash join (apps/hashjoin)    [ROI: verify|3 (func)]"
    echo "  - xsbench   Monte Carlo neutron cross-section lookup (apps/XSBench)[ROI: calculate_macro_xs|0 (func)]"

    echo ""
    echo "Available Presets:"
    echo "  - smoke     Quick verification (small footprints; gups capped at 5M refs)"
    echo "  - 500M      Server footprints capped at 500M refs + exit_after_tracing (heartbeat 25M)"
    echo "  - 1B        Server footprints capped at 1B refs + exit_after_tracing (heartbeat 50M)"
    echo "  - 2B        Server footprints capped at 2B refs + exit_after_tracing (heartbeat 50M)"
    echo "  - 5B        Server footprints capped at 5B refs + exit_after_tracing (heartbeat 100M)"
    echo "  - 10B       Server footprints capped at 10B refs + exit_after_tracing (heartbeat 100M)"
    echo "  - 20B       Server footprints capped at 20B refs + exit_after_tracing (heartbeat 250M)"
    echo "  - 30B       Server footprints capped at 30B refs + exit_after_tracing (heartbeat 250M)"
    exit 0
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -c|--config|--configs)
            CONFIG_SPEC="$2"
            shift 2
            ;;
        -t|--tool)
            TOOL_OVERRIDE="$2"
            shift 2
            ;;
        -p|--preset)
            PRESET="$(echo "$2" | tr '[:upper:]' '[:lower:]')"
            shift 2
            ;;
        -a|--apps)
            APPS_SPEC="$(echo "$2" | tr '[:upper:]' '[:lower:]')"
            shift 2
            ;;
        -o|--out)
            OUT_FILE="$2"
            shift 2
            ;;
        --results-dir)
            RESULTS_DIR="$2"
            shift 2
            ;;
        --sim-refs)
            SIM_REFS_OVERRIDE="$2"
            shift 2
            ;;
        --exit-after)
            EXIT_AFTER_OVERRIDE="$2"
            shift 2
            ;;
        --heartbeat)
            HEARTBEAT_OVERRIDE="$2"
            shift 2
            ;;
        --gups-mem)
            GUPS_MEM_OVERRIDE="$2"
            shift 2
            ;;
        --fast-timing)
            FAST_TIMING=1
            shift
            ;;
        --roi)
            USE_ROI=1
            shift
            ;;
        --no-roi)
            USE_ROI=0
            shift
            ;;
        --roi-funcs)
            ROI_FUNCS_OVERRIDE="$2"
            USE_ROI=1
            shift 2
            ;;
        --roi-mode)
            ROI_MODE_OVERRIDE="$2"
            USE_ROI=1
            shift 2
            ;;
        --smt-apps)
            SMT_APPS_SPEC="$(echo "$2" | tr '[:upper:]' '[:lower:]')"
            shift 2
            ;;
        --smt-traces)
            SMT_TRACES_SPEC="$2"
            shift 2
            ;;
        --smt-quantum)
            SMT_QUANTUM="$2"
            shift 2
            ;;
        --max-instrs)
            MAX_INSTRS="$2"
            shift 2
            ;;
        --extra-dr-args)
            EXTRA_DR_ARGS="$2"
            shift 2
            ;;
        --append)
            APPEND=1
            shift
            ;;
        --list)
            LIST_ONLY=1
            shift
            ;;
        -h|--help)
            usage
            ;;
        *)
            echo "Error: Unknown option '$1'" >&2
            echo "Run './generate_jobs.sh --help' for usage." >&2
            exit 1
            ;;
    esac
done

if [[ $LIST_ONLY -eq 1 ]]; then
    list_all
fi

# Validate preset and set defaults.
case "$PRESET" in
    smoke)
        DEFAULT_APPS="hello,btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="0"
        DEFAULT_EXIT_AFTER="0"
        DEFAULT_HEARTBEAT="1000000"
        DEFAULT_GUPS_MEM="0"
        ;;
    500m)
        DEFAULT_APPS="btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="500000000"
        DEFAULT_EXIT_AFTER="500000000"
        DEFAULT_HEARTBEAT="25000000"
        DEFAULT_GUPS_MEM="128"
        ;;
    1b)
        DEFAULT_APPS="btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="1000000000"
        DEFAULT_EXIT_AFTER="1000000000"
        DEFAULT_HEARTBEAT="50000000"
        DEFAULT_GUPS_MEM="128"
        ;;
    2b)
        DEFAULT_APPS="btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="2000000000"
        DEFAULT_EXIT_AFTER="2000000000"
        DEFAULT_HEARTBEAT="50000000"
        DEFAULT_GUPS_MEM="128"
        ;;
    5b)
        DEFAULT_APPS="btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="5000000000"
        DEFAULT_EXIT_AFTER="5000000000"
        DEFAULT_HEARTBEAT="100000000"
        DEFAULT_GUPS_MEM="128"
        ;;
    10b)
        DEFAULT_APPS="btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="10000000000"
        DEFAULT_EXIT_AFTER="10000000000"
        DEFAULT_HEARTBEAT="100000000"
        DEFAULT_GUPS_MEM="128"
        ;;
    20b)
        DEFAULT_APPS="btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="20000000000"
        DEFAULT_EXIT_AFTER="20000000000"
        DEFAULT_HEARTBEAT="250000000"
        DEFAULT_GUPS_MEM="128"
        ;;
    30b)
        DEFAULT_APPS="btree,gups,hashjoin,xsbench"
        DEFAULT_SIM_REFS="30000000000"
        DEFAULT_EXIT_AFTER="30000000000"
        DEFAULT_HEARTBEAT="250000000"
        DEFAULT_GUPS_MEM="128"
        ;;
    *)
        echo "Error: Unknown preset '${PRESET}'. Valid: smoke, 500M, 1B, 2B, 5B, 10B, 20B, 30B" >&2
        exit 1
        ;;
esac

# Expand config list.
CONFIG_LIST=()
if [[ "$CONFIG_SPEC" == "all" ]]; then
    for cf in configs/*.ini; do
        [[ -f "$cf" ]] || continue
        CONFIG_LIST+=("$cf")
    done
    if [[ ${#CONFIG_LIST[@]} -eq 0 ]]; then
        echo "Error: No .ini files found in configs/" >&2
        exit 1
    fi
else
    IFS=',' read -ra RAW_CFGS <<< "$CONFIG_SPEC"
    for item in "${RAW_CFGS[@]}"; do
        item="$(echo "$item" | xargs)"
        [[ -n "$item" ]] || continue
        CONFIG_LIST+=("$(resolve_config_path "$item")")
    done
fi

if [[ -n "$TOOL_OVERRIDE" && ${#CONFIG_LIST[@]} -gt 1 ]]; then
    echo "Error: --tool cannot be used with multiple configs at once." >&2
    exit 1
fi

# Expand app list.
if [[ -z "$APPS_SPEC" ]]; then
    APPS_SPEC="$DEFAULT_APPS"
elif [[ "$APPS_SPEC" == "all" ]]; then
    APPS_SPEC="hello,btree,gups,hashjoin,xsbench"
fi

APP_LIST=()
IFS=',' read -ra RAW_APPS <<< "$APPS_SPEC"
for app in "${RAW_APPS[@]}"; do
    app="$(echo "$app" | xargs)"
    [[ -n "$app" ]] || continue
    case "$app" in
        hello|btree|gups|hashjoin|xsbench) APP_LIST+=("$app") ;;
        *)
            echo "Error: Unknown app '${app}'. Valid: hello, btree, gups, hashjoin, xsbench, all" >&2
            exit 1
            ;;
    esac
done

# Determine output jobfile path.
if [[ -z "$OUT_FILE" ]]; then
    OUT_FILE="jobs/jobfile.txt"
fi
mkdir -p "$(dirname "$OUT_FILE")"

# Resolve benchmark command line for (app, preset).
get_app_cmd() {
    local app="$1"
    local preset="$2"
    local gups_mem="${GUPS_MEM_OVERRIDE:-$DEFAULT_GUPS_MEM}"

    case "$app" in
        hello)
            echo "./apps/hello"
            ;;
        btree)
            case "$preset" in
                smoke)      echo "./apps/BTree 1000 100" ;;
                500m|1b|2b) echo "./apps/BTree 100000000 50000000 256" ;;
                5b|10b)     echo "./apps/BTree 200000000 200000000 256" ;;
                20b|30b)    echo "./apps/BTree 250000000 500000000 512" ;;
            esac
            ;;
        gups)
            echo "./apps/gups ${gups_mem}"
            ;;
        hashjoin)
            if [[ "$preset" == "smoke" ]]; then
                if [[ -f "apps/hashjoin/tpch-dbgen-master/customer_smoke.tbl" && -f "apps/hashjoin/tpch-dbgen-master/orders_smoke.tbl" ]]; then
                    echo "./apps/hashjoin/query10 murmur3 apps/hashjoin/tpch-dbgen-master/customer_smoke.tbl 150 apps/hashjoin/tpch-dbgen-master/orders_smoke.tbl 1500 17 1"
                else
                    echo "./apps/hashjoin/query10 murmur3 apps/hashjoin/tpch-dbgen-master/customer.tbl 150 apps/hashjoin/tpch-dbgen-master/orders.tbl 1500 17 1"
                fi
            else
                echo "./apps/hashjoin/query10 murmur3 apps/hashjoin/tpch-dbgen-master/customer.tbl 7500000 apps/hashjoin/tpch-dbgen-master/orders.tbl 75000000 8388607 1"
            fi
            ;;
        xsbench)
            case "$preset" in
                smoke) echo "./apps/XSBench -s small -g 100 -p 100 -l 100" ;;
                *)     echo "./apps/XSBench -s XL -l 34 -p 500000" ;;
            esac
            ;;
    esac
}

# Resolve verified CLI symbol interception ROI flags per benchmark (no app source edits needed).
get_app_roi_flags() {
    local app="$1"
    if [[ -n "$ROI_FUNCS_OVERRIDE" ]]; then
        local rmode="${ROI_MODE_OVERRIDE:-func}"
        echo "-record_function \"${ROI_FUNCS_OVERRIDE}\" -roi_mode ${rmode}"
        return 0
    fi
    case "$app" in
        hello)    echo '-record_function "main|0" -roi_mode func' ;;
        btree)    echo '-record_function "next|0" -roi_mode after_func' ;;
        gups)     echo '-record_function "HPCC_starts|1" -roi_mode after_func' ;;
        hashjoin) echo '-record_function "verify|3" -roi_mode func' ;;
        xsbench)  echo '-record_function "calculate_macro_xs|0" -roi_mode func' ;;
    esac
}

# Initialize or append to jobfile.
if [[ $APPEND -eq 0 ]]; then
    {
        echo "# Generated by scripts/generate_jobs.sh at $(date +"%Y-%m-%d %H:%M:%S")"
        echo "# Preset: ${PRESET} | Apps: ${APPS_SPEC} | Configs: ${CONFIG_LIST[*]}"
    } > "$OUT_FILE"
else
    {
        echo ""
        echo "# Appended by scripts/generate_jobs.sh at $(date +"%Y-%m-%d %H:%M:%S")"
        echo "# Preset: ${PRESET} | Apps: ${APPS_SPEC} | Configs: ${CONFIG_LIST[*]}"
    } >> "$OUT_FILE"
fi

GENERATED_COUNT=0

for cfg in "${CONFIG_LIST[@]}"; do
    cfg_stem="$(sanitize_name "$(basename "$cfg" .ini)")"

    # Determine distinct drrun tool name for this config.
    if [[ -n "$TOOL_OVERRIDE" ]]; then
        tool_name="$TOOL_OVERRIDE"
        exp_label="$TOOL_OVERRIDE"
    elif [[ -f "build/tools/sim_${cfg_stem}.drrun64" ]]; then
        tool_name="sim_${cfg_stem}"
        exp_label="sim_${cfg_stem}"
    else
        tool_name="drmemtrace"
        exp_label="${cfg_stem}"
    fi

    # 1. Standard single-app online jobs (skipped if only --smt-apps or --smt-traces was requested).
    if [[ -z "$SMT_APPS_SPEC" && -z "$SMT_TRACES_SPEC" ]]; then
        for app in "${APP_LIST[@]}"; do
            app_cmd="$(get_app_cmd "$app" "$PRESET")"

            sim_refs="${SIM_REFS_OVERRIDE:-$DEFAULT_SIM_REFS}"
            # Keep smoke GUPS bounded by default so smoke runs complete quickly.
            if [[ "$PRESET" == "smoke" && "$app" == "gups" && -z "$SIM_REFS_OVERRIDE" ]]; then
                sim_refs="5000000"
            fi

            exit_after="${EXIT_AFTER_OVERRIDE:-$DEFAULT_EXIT_AFTER}"
            # When ROI gating is active, do not auto-attach -exit_after_tracing because
            # it counts pre-ROI setup refs and could terminate the app before ROI runs;
            # -sim_refs stops simulation and terminates the app cleanly once ROI refs complete.
            if [[ $USE_ROI -eq 1 && -z "$EXIT_AFTER_OVERRIDE" ]]; then
                exit_after="0"
            fi
            heartbeat="${HEARTBEAT_OVERRIDE:-$DEFAULT_HEARTBEAT}"
            stats_file="${RESULTS_DIR}/stats_${PRESET}_${app}_${exp_label}.log"

            cmd="./build/bin64/drrun -t ${tool_name}"
            if [[ "$exit_after" != "0" && -n "$exit_after" ]]; then
                cmd+=" -exit_after_tracing ${exit_after}"
            fi
            if [[ $USE_ROI -eq 1 ]]; then
                cmd+=" $(get_app_roi_flags "$app")"
            fi
            cmd+=" -simulator_type cpu -cpu_config ${cfg}"
            if [[ "$sim_refs" != "0" && -n "$sim_refs" ]]; then
                cmd+=" -sim_refs ${sim_refs}"
            fi
            if [[ "$heartbeat" != "0" && -n "$heartbeat" ]]; then
                cmd+=" -heartbeat_interval ${heartbeat}"
            fi
            if [[ $FAST_TIMING -eq 1 ]]; then
                cmd+=" -fast_timing"
            fi
            if [[ -n "$EXTRA_DR_ARGS" ]]; then
                cmd+=" ${EXTRA_DR_ARGS}"
            fi
            cmd+=" -stats_file ${stats_file} -- ${app_cmd}"

            echo "$cmd" >> "$OUT_FILE"
            GENERATED_COUNT=$(( GENERATED_COUNT + 1 ))
        done
    fi

    # 2. Live application-based SMT jobs (--smt-apps "btree+xsbench,...").
    if [[ -n "$SMT_APPS_SPEC" ]]; then
        IFS=',' read -ra SMT_MIXES <<< "$SMT_APPS_SPEC"
        for mix in "${SMT_MIXES[@]}"; do
            mix="$(echo "$mix" | xargs)"
            [[ -n "$mix" ]] || continue
            IFS='+' read -ra MIX_APPS <<< "$mix"
            if [[ ${#MIX_APPS[@]} -lt 2 ]]; then
                echo "Error: --smt-apps mix '${mix}' must join 2+ apps with '+' (e.g. btree+xsbench)" >&2
                exit 1
            fi
            sh_parts=""
            has_gups=0
            for mapp in "${MIX_APPS[@]}"; do
                mapp="$(echo "$mapp" | xargs)"
                case "$mapp" in
                    hello|btree|gups|hashjoin|xsbench) ;;
                    *)
                        echo "Error: Unknown app '${mapp}' in --smt-apps mix '${mix}'" >&2
                        exit 1
                        ;;
                esac
                [[ "$mapp" == "gups" ]] && has_gups=1
                mcmd="$(get_app_cmd "$mapp" "$PRESET")"
                sh_parts+="${mcmd} & "
            done
            sh_parts+="wait"

            mix_label="$(sanitize_name "$mix")"
            sim_refs="${SIM_REFS_OVERRIDE:-$DEFAULT_SIM_REFS}"
            if [[ "$PRESET" == "smoke" && $has_gups -eq 1 && -z "$SIM_REFS_OVERRIDE" ]]; then
                sim_refs="10000000"
            fi
            exit_after="${EXIT_AFTER_OVERRIDE:-$DEFAULT_EXIT_AFTER}"
            # When ROI gating is active, do not auto-attach -exit_after_tracing because
            # it counts pre-ROI setup refs and could terminate the app before ROI runs;
            # -sim_refs stops simulation and terminates the app cleanly once ROI refs complete.
            if [[ $USE_ROI -eq 1 && -z "$EXIT_AFTER_OVERRIDE" ]]; then
                exit_after="0"
            fi
            heartbeat="${HEARTBEAT_OVERRIDE:-$DEFAULT_HEARTBEAT}"
            stats_file="${RESULTS_DIR}/stats_smt_${PRESET}_${mix_label}_${exp_label}.log"

            cmd="./build/bin64/drrun -t ${tool_name}"
            if [[ "$exit_after" != "0" && -n "$exit_after" ]]; then
                cmd+=" -exit_after_tracing ${exit_after}"
            fi
            cmd+=" -simulator_type cpu -cpu_config ${cfg} -smt_quantum ${SMT_QUANTUM}"
            if [[ "$sim_refs" != "0" && -n "$sim_refs" ]]; then
                cmd+=" -sim_refs ${sim_refs}"
            fi
            if [[ "$heartbeat" != "0" && -n "$heartbeat" ]]; then
                cmd+=" -heartbeat_interval ${heartbeat}"
            fi
            if [[ $FAST_TIMING -eq 1 ]]; then
                cmd+=" -fast_timing"
            fi
            if [[ -n "$EXTRA_DR_ARGS" ]]; then
                cmd+=" ${EXTRA_DR_ARGS}"
            fi
            cmd+=" -stats_file ${stats_file} -- /bin/sh -c \"${sh_parts}\""

            echo "$cmd" >> "$OUT_FILE"
            GENERATED_COUNT=$(( GENERATED_COUNT + 1 ))
        done
    fi

    # 3. Offline ChampSim trace-based SMT jobs (--smt-traces "t1.gz+t2.gz,...").
    if [[ -n "$SMT_TRACES_SPEC" ]]; then
        standalone_bin="./bin/run_cpu_sim"
        if [[ -x "./bin/${exp_label}" ]]; then
            standalone_bin="./bin/${exp_label}"
        fi
        IFS=',' read -ra TRACE_MIXES <<< "$SMT_TRACES_SPEC"
        for tmix in "${TRACE_MIXES[@]}"; do
            tmix="$(echo "$tmix" | xargs)"
            [[ -n "$tmix" ]] || continue
            IFS='+' read -ra MIX_TRACES <<< "$tmix"
            trace_args=""
            mix_label=""
            for tpath in "${MIX_TRACES[@]}"; do
                tpath="$(echo "$tpath" | xargs)"
                [[ -n "$tpath" ]] || continue
                trace_args+=" --trace ${tpath}"
                tbase="$(basename "$tpath")"
                tbase="${tbase%.gz}"; tbase="${tbase%.xz}"; tbase="${tbase%.trace}"; tbase="${tbase%.champsimtrace}"
                tbase="$(sanitize_name "$tbase")"
                if [[ -z "$mix_label" ]]; then
                    mix_label="$tbase"
                else
                    mix_label+="_${tbase}"
                fi
            done
            stats_file="${RESULTS_DIR}/stats_smt_trace_${mix_label}_${exp_label}.log"
            cmd="${standalone_bin} --config ${cfg}${trace_args} --smt_quantum ${SMT_QUANTUM} --max_instrs ${MAX_INSTRS} --stats_file ${stats_file}"
            echo "$cmd" >> "$OUT_FILE"
            GENERATED_COUNT=$(( GENERATED_COUNT + 1 ))
        done
    fi
done

echo "[+] Generated ${GENERATED_COUNT} job(s) in: ${OUT_FILE} (preset: ${PRESET})"
