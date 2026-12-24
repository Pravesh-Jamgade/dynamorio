#!/usr/bin/env bash
# ==============================================================================
# build.sh: Unified Build Script for DynamoRIO O3 CPU Simulator, Runtime & Apps
#
# Primary Config-Driven Workflow:
#   ./build.sh --config configs/sector.ini [--name <sim_name>] [job options...]
#     1. Validates the INI configuration file(s).
#     2. Builds the DynamoRIO runtime (drrun + drmemtrace_launcher) and
#        standalone trace simulator (bin/run_cpu_sim).
#     3. Generates a distinct named simulator snapshot:
#          - build/clients/bin64/drmemtrace_launcher_<sim_name>
#          - build/tools/<sim_name>.drrun64  (invoked via: drrun -t <sim_name>)
#          - bin/<sim_name>                  (standalone offline trace runner)
#     4. Automatically invokes scripts/generate_jobs.sh to generate a matching
#        jobfile in jobs/ (disable with --no-jobs).
#
# Utility Targets:
#   all (default)  Build standalone simulator and unit tests
#   sim            Build standalone simulator (bin/run_cpu_sim)
#   drrun          Build DynamoRIO runtime (build/bin64/drrun) and drmemtrace
#   test           Build and run unit test suite (bin/unit_tests)
#   apps [arch]    Compile benchmark applications (x86 [default], arm, clean)
#   dataset [opts] Generate or inspect the TPC-H dataset for HashJoin
#   list           List all built distinct named simulators
#   clean          Remove simulator build artifacts (build_sim/, bin/)
#   help           Show usage information
# ==============================================================================

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
cd "$REPO_ROOT"

NPROC="$(nproc 2>/dev/null || echo 4)"

usage() {
    cat <<EOF
Usage:
  ./build.sh --config <ini|name|all> [OPTIONS]    Build distinct simulator(s) & generate jobs
  ./build.sh <TARGET> [TARGET_OPTIONS]            Run a specific build/maintenance target

Config-Driven Build Options:
  -c, --config <path|list|all>  INI config file, comma-separated list, or 'all' (configs/*.ini)
                                Accepts paths (configs/sector.ini) or bare names (sector)
  -s, --set <k=v[,k2=v2...]>    Override INI config value(s) via a generated overlay INI in
                                configs/generated/ (leaves original configs/*.ini untouched).
                                Accepts 'section.key=val' (e.g. l2_tlb.sector_size=4, l3.size=16MB)
                                or unambiguous bare keys (e.g. sector_size=4, page_fault_penalty=0,
                                rob_capacity=512, dram_latency=200, l3_size=16MB). Repeatable.
  --name <sim_name>             Custom distinct simulator name (single config only;
                                default: sim_<config_stem>[_<overrides>])
  --no-rebuild                  Reuse existing compiled binaries when only changing config/--set
  --no-jobs                     Build named simulator(s) without generating a jobfile
  --no-standalone               Skip building standalone bin/<sim_name> (build drrun tool only)

Job Generation Options (forwarded to scripts/generate_jobs.sh):
  -p, --preset <name>           Workload preset: smoke (default), 500M, 1B, 2B, 5B, 10B, 20B, 30B
  -a, --apps <list>             Comma-separated apps: hello,btree,gups,hashjoin,xsbench,all
  -o, --out <path>              Output jobfile path (default: jobs/jobfile_<sim_name>.txt)
  --results-dir <dir>           Stats output directory prefix (default: results)
  --sim-refs <N>                Override -sim_refs limit (0 = unlimited)
  --exit-after <N>              Override -exit_after_tracing limit (0 = disabled)
  --heartbeat <N>               Override -heartbeat_interval
  --gups-mem <GB>               Override GUPS memory size in GB
  --fast-timing                 Enable -fast_timing in generated jobs
  --roi / --no-roi              Enable (default) or disable per-app CLI symbol ROI interception
  --roi-funcs "<spec>"          Override -record_function symbol list (e.g. "find_leaf|3&insert|3")
  --roi-mode <func|after_func>  Override -roi_mode when using --roi-funcs
  --smt-apps "<mix1>,<mix2>"    Live multi-programmed SMT app mixes joined with '+'
  --smt-traces "<t1+t2>,..."    Offline ChampSim SMT trace mixes joined with '+'
  --smt-quantum <N>             Instructions per program per SMT turn (default: 4)
  --max-instrs <N>              Max total instructions for --smt-traces (default: 1000000)
  --extra-dr-args "<args>"      Extra flags appended to drrun commands

Utility Targets:
  all (default)                 Build standalone simulator (bin/run_cpu_sim) and unit tests
  sim                           Build standalone simulator only (bin/run_cpu_sim)
  drrun | cmake | runtime       Build DynamoRIO runtime (build/bin64/drrun) and drmemtrace
  test                          Build and run unit test suite (bin/unit_tests)
  apps [x86|arm|clean]          Compile benchmark applications in apps/ (default: x86)
  dataset [OPTIONS]             Manage HashJoin TPC-H dataset:
                                  --scale <SF>  TPC-H Scale Factor (default: 50, ~10 GB)
                                  --force, -f   Force regeneration even if present
                                  --check       Check dataset presence and size
                                  --clean       Remove generated .tbl dataset files
  list                          List all built distinct simulators
  clean                         Remove simulator objects and binaries (build_sim/, bin/)
  help | -h | --help            Show this help message

Examples:
  ./build.sh -c configs/sector.ini                         # Build 'sim_sector' + jobs/jobfile_sim_sector.txt
  ./build.sh -c configs/sector.ini --set sector_size=4 --set page_fault_penalty=0 --name sector4_pf0
  ./build.sh -c configs/sector.ini --set l2_tlb.sector_size=2,l3.size=16MB --no-rebuild
  ./build.sh -c base_server --name exp1 --preset 2B        # Build 'exp1' + 2B-ref jobs in jobs/jobfile_exp1.txt
  ./build.sh -c all --preset smoke                         # Build sim_<cfg> for every configs/*.ini + jobs/jobfile.txt
  ./build.sh apps                                          # Compile all x86-64 benchmark apps
  ./build.sh test                                          # Build and run unit tests
  ./build.sh list                                          # Show built distinct simulators
EOF
    exit 0
}

# Verify Makefile integrity: detect if in-source cmake overwrote our custom Makefile.
check_makefile() {
    if grep -q "CMAKE_BINARY_DIR" Makefile 2>/dev/null; then
        echo "[!] Warning: Root Makefile was overwritten by in-source CMake execution."
        echo "[!] Restoring original simulator Makefile from Git..."
        git checkout Makefile 2>/dev/null || true
        rm -f CMakeCache.txt
    fi
}

# Resolve config token (path or bare stem) to a repo-relative INI path.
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
    echo "Available configs in configs/:" >&2
    ls -1 configs/*.ini 2>/dev/null | sed 's/^/  - /' >&2 || true
    exit 1
}

# Sanitize simulator name (alphanumeric, underscore, hyphen).
sanitize_name() {
    echo "$1" | sed -E 's/[^A-Za-z0-9_-]+/_/g; s/^_+//; s/_+$//'
}

# Map a CLI --set key (either 'section.key' or unambiguous bare key) to 'section key'.
resolve_ini_override_key() {
    local raw_key
    raw_key="$(echo "$1" | tr '[:upper:]' '[:lower:]' | xargs)"
    if [[ "$raw_key" == *.* ]]; then
        local sec="${raw_key%%.*}"
        local key="${raw_key#*.}"
        echo "${sec} ${key}"
        return 0
    fi
    case "$raw_key" in
        sector_size|l2_tlb_sector_size|sector)     echo "l2_tlb sector_size" ;;
        entries|l2_tlb_entries)                    echo "l2_tlb entries" ;;
        l2_tlb_assoc)                              echo "l2_tlb assoc" ;;
        page_fault_penalty|pwc_entries|pwc_assoc|page_size) echo "mmu ${raw_key}" ;;
        dram_latency|line_size)                    echo "memory ${raw_key}" ;;
        heartbeat_interval|sim_refs|stats_file)    echo "simulation ${raw_key}" ;;
        num_cores|fetch_width|decode_width|dispatch_width|commit_width|rob_capacity|rob_size|lq_capacity|lq_size|sq_capacity|sq_size|btb_entries|branch_mispredict_penalty|alu_latency|enable_wrong_path|max_speculative_depth|fast_timing)
                                                   echo "cpu ${raw_key}" ;;
        l1i_size)          echo "l1i size" ;;
        l1i_assoc)         echo "l1i assoc" ;;
        l1i_latency)       echo "l1i latency" ;;
        l1i_mshr_capacity) echo "l1i mshr_capacity" ;;
        l1d_size)          echo "l1d size" ;;
        l1d_assoc)         echo "l1d assoc" ;;
        l1d_latency)       echo "l1d latency" ;;
        l1d_mshr_capacity) echo "l1d mshr_capacity" ;;
        l2_size)           echo "l2 size" ;;
        l2_assoc)          echo "l2 assoc" ;;
        l2_latency)        echo "l2 latency" ;;
        l2_mshr_capacity)  echo "l2 mshr_capacity" ;;
        l3_size)           echo "l3 size" ;;
        l3_assoc)          echo "l3 assoc" ;;
        l3_latency)        echo "l3 latency" ;;
        l3_mshr_capacity)  echo "l3 mshr_capacity" ;;
        *)
            echo "Error: Ambiguous or unknown bare config key '${raw_key}'." >&2
            echo "Use explicit 'section.key=value' syntax (e.g. --set l2_tlb.sector_size=4, --set l3.size=16MB)." >&2
            exit 1
            ;;
    esac
}

# Create a non-destructive overlay INI file in configs/generated/<sim_name>.ini that
# includes the base config and overrides all CLI --set key=value pairs.
generate_override_ini() {
    local base_cfg="$1"
    local sim_name="$2"
    shift 2
    local overrides=("$@")

    local gen_dir="configs/generated"
    mkdir -p "$gen_dir"
    local out_ini="${gen_dir}/${sim_name}.ini"

    local abs_base
    abs_base="$(readlink -f "$base_cfg")"
    local rel_inc
    rel_inc="$(python3 -c "import os,sys; print(os.path.relpath(sys.argv[1], sys.argv[2]))" "$abs_base" "$(readlink -f "$gen_dir")" 2>/dev/null || echo "$abs_base")"

    {
        echo "# Auto-generated overlay config by build.sh at $(date +"%Y-%m-%d %H:%M:%S")"
        echo "# Base config: ${base_cfg}"
        echo "include = ${rel_inc}"
        echo ""
        for ov in "${overrides[@]}"; do
            local kpart="${ov%%=*}"
            local vpart="${ov#*=}"
            local resolved sec key
            resolved="$(resolve_ini_override_key "$kpart")"
            sec="${resolved%% *}"
            key="${resolved#* }"
            echo "[${sec}]"
            echo "${key} = $(echo "$vpart" | xargs)"
            echo ""
        done
    } > "$out_ini"

    echo "$out_ini"
}

build_drrun() {
    echo "[+] Building DynamoRIO runtime (drrun) and drmemtrace using ${NPROC} parallel jobs..."
    mkdir -p build
    (
        cd build
        local use_ninja=0
        if [[ -f CMakeCache.txt ]]; then
            if grep -q "CMAKE_GENERATOR:INTERNAL=Ninja" CMakeCache.txt 2>/dev/null; then
                use_ninja=1
            fi
        elif command -v ninja >/dev/null 2>&1; then
            use_ninja=1
        fi

        if [[ $use_ninja -eq 1 ]]; then
            cmake -GNinja ..
            ninja -j"$NPROC" drrun drmemtrace drmemtrace_launcher drmemtrace_simulator
        else
            cmake ..
            make -j"$NPROC" drrun drmemtrace drmemtrace_launcher drmemtrace_simulator
        fi
    )

    if [[ ! -L bin64 ]]; then
        rm -rf bin64
        ln -s build/bin64 bin64
    fi
    echo "[+] DynamoRIO runtime ready: build/bin64/drrun (and bin64/drrun)"
}

# Create a distinct named simulator snapshot for both drrun (-t <sim_name>) and standalone (bin/<sim_name>).
create_named_simulator() {
    local sim_name="$1"
    local cfg_path="$2"
    local with_standalone="$3"

    local src_launcher="${REPO_ROOT}/build/clients/bin64/drmemtrace_launcher"
    local dst_launcher="${REPO_ROOT}/build/clients/bin64/drmemtrace_launcher_${sim_name}"
    local dst_tool="${REPO_ROOT}/build/tools/${sim_name}.drrun64"

    if [[ ! -x "$src_launcher" ]]; then
        echo "Error: Expected compiled launcher at ${src_launcher}" >&2
        exit 1
    fi

    # Snapshot the statically-linked simulator launcher under a distinct name.
    cp -f "$src_launcher" "$dst_launcher"
    chmod +x "$dst_launcher"

    # Write a dedicated DynamoRIO tool descriptor so `drrun -t <sim_name>` runs this exact snapshot.
    cat > "$dst_tool" <<EOF
# Auto-generated by build.sh for config: ${cfg_path}
# Built at: $(date +"%Y-%m-%d %H:%M:%S") (commit: $(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || echo "unknown"))
FRONTEND_REL=clients/bin64/drmemtrace_launcher_${sim_name}
TOOL_OP=-dr
TOOL_OP_DR_PATH
TOOL_OP_DR_BUNDLE=-dr_ops
TOOL_OP=-tracer
CLIENT64_REL=clients/lib64/release/libdrmemtrace.so
TOOL_OP=-tracer_alt
CLIENT32_REL=clients/lib32/release/libdrmemtrace.so
EOF

    # Also snapshot standalone offline trace simulator if requested.
    if [[ "$with_standalone" -eq 1 && -x "${REPO_ROOT}/bin/run_cpu_sim" ]]; then
        cp -f "${REPO_ROOT}/bin/run_cpu_sim" "${REPO_ROOT}/bin/${sim_name}"
        chmod +x "${REPO_ROOT}/bin/${sim_name}"
    fi

    echo "[+] Created distinct simulator '${sim_name}' for config '${cfg_path}':"
    echo "    - Live tool:   ./build/bin64/drrun -t ${sim_name} -simulator_type cpu -cpu_config ${cfg_path} -- <app>"
    echo "    - Launcher:    build/clients/bin64/drmemtrace_launcher_${sim_name}"
    echo "    - Tool file:   build/tools/${sim_name}.drrun64"
    if [[ "$with_standalone" -eq 1 && -x "${REPO_ROOT}/bin/${sim_name}" ]]; then
        echo "    - Standalone:  ./bin/${sim_name} --config ${cfg_path} --trace <trace>"
    fi
}

list_simulators() {
    echo "Built Distinct Simulators (drrun -t <name>):"
    local found=0
    if [[ -d "${REPO_ROOT}/build/tools" ]]; then
        for tf in "${REPO_ROOT}"/build/tools/*.drrun64; do
            [[ -f "$tf" ]] || continue
            local tname
            tname="$(basename "$tf" .drrun64)"
            # Skip stock built-in tools unless explicitly custom.
            case "$tname" in
                drmemtrace|drcachesim|drcov|drcpusim) continue ;;
            esac
            local cfg_line
            cfg_line="$(grep -m1 '^# Auto-generated by build.sh for config:' "$tf" 2>/dev/null | sed 's/^# Auto-generated by build.sh for config: //' || echo "custom")"
            printf "  - %-24s (config: %s)\n" "$tname" "$cfg_line"
            found=1
        done
    fi
    if [[ $found -eq 0 ]]; then
        echo "  (none yet — run './build.sh --config configs/sector.ini' to build one)"
    fi

    echo ""
    echo "Available Configurations (configs/*.ini):"
    for cf in "${REPO_ROOT}"/configs/*.ini; do
        [[ -f "$cf" ]] || continue
        echo "  - configs/$(basename "$cf")"
    done
}

build_apps() {
    local target_arch="${1:-x86}"

    if [[ "$target_arch" == "clean" ]]; then
        echo "Cleaning compiled benchmark applications..."
        (cd "$REPO_ROOT/apps/btree" && (make clean 2>/dev/null || rm -f BTree *.o))
        rm -f "$REPO_ROOT/apps/BTree"
        (cd "$REPO_ROOT/apps/gups-app" && (make clean 2>/dev/null || rm -f gups *.o *.a))
        rm -f "$REPO_ROOT/apps/gups"
        rm -f "$REPO_ROOT/apps/hashjoin/query10"
        (cd "$REPO_ROOT/apps/hashjoin/tpch-dbgen-master" && (make clean 2>/dev/null || rm -f dbgen qgen *.o))
        (cd "$REPO_ROOT/apps/xsbench/src" && (make clean 2>/dev/null || rm -f XSBench *.o))
        rm -f "$REPO_ROOT/apps/XSBench"
        echo "Benchmark applications cleaned."
        return 0
    fi

    local arch_name cc_bin
    case "$target_arch" in
        x86|x86_64)
            arch_name="x86"
            cc_bin="gcc"
            ;;
        arm|arm64|aarch64)
            arch_name="arm"
            cc_bin="aarch64-linux-gnu-gcc"
            if ! command -v "$cc_bin" >/dev/null 2>&1; then
                echo "Error: $cc_bin is not installed." >&2
                echo "Install with: sudo apt-get install -y gcc-aarch64-linux-gnu" >&2
                exit 1
            fi
            ;;
        *)
            echo "Error: Unknown architecture '$target_arch'. Use x86, arm, or clean." >&2
            exit 1
            ;;
    esac

    echo "=========================================================="
    echo " Compiling benchmark applications ($arch_name via $cc_bin)"
    echo "=========================================================="

    if [[ -f "$REPO_ROOT/apps/hello.c" ]]; then
        echo "1. Compiling hello..."
        "$cc_bin" -O3 "$REPO_ROOT/apps/hello.c" -o "$REPO_ROOT/apps/hello"
    fi

    echo "2. Compiling BTree..."
    (
        cd "$REPO_ROOT/apps/btree"
        "$cc_bin" -std=gnu99 -Wall -O3 btree.c -o BTree
        cp BTree "$REPO_ROOT/apps/BTree"
    )

    echo "3. Compiling GUPS..."
    (
        cd "$REPO_ROOT/apps/gups-app"
        "$cc_bin" -O3 gups.c -o gups
        cp gups "$REPO_ROOT/apps/gups"
    )

    echo "4. Compiling HashJoin (query10)..."
    (
        cd "$REPO_ROOT/apps/hashjoin"
        "$cc_bin" -O3 main_query10.c hash_table.c murmurhash3.c hash_join.c fnv1a.c -o query10 -lm
    )

    echo "5. Compiling XSBench..."
    (
        cd "$REPO_ROOT/apps/xsbench/src"
        make clean >/dev/null 2>&1 || true
        make CC="$cc_bin"
        cp XSBench "$REPO_ROOT/apps/XSBench"
    )

    echo "=========================================================="
    echo " Benchmark applications built in apps/"
    echo "=========================================================="
}

manage_dataset() {
    local dbgen_dir="${REPO_ROOT}/apps/hashjoin/tpch-dbgen-master"
    local cust_tbl="${dbgen_dir}/customer.tbl"
    local orders_tbl="${dbgen_dir}/orders.tbl"
    local scale=50
    local force=0
    local check_only=0
    local clean_only=0

    while [[ $# -gt 0 ]]; do
        case "$1" in
            --scale)
                scale="$2"
                shift 2
                ;;
            --force|-f)
                force=1
                shift
                ;;
            --check)
                check_only=1
                shift
                ;;
            --clean)
                clean_only=1
                shift
                ;;
            --help|-h)
                usage
                ;;
            *)
                echo "Error: Unknown dataset option '$1'" >&2
                exit 1
                ;;
        esac
    done

    if [[ $clean_only -eq 1 ]]; then
        echo "[+] Cleaning TPC-H table files in ${dbgen_dir}..."
        rm -f "${dbgen_dir}"/*.tbl
        echo "[+] TPC-H table files removed."
        return 0
    fi

    dataset_is_present() {
        [[ -s "$cust_tbl" && -s "$orders_tbl" ]] || return 1
        local osize
        osize="$(stat -c%s "$orders_tbl" 2>/dev/null || stat -f%z "$orders_tbl" 2>/dev/null || echo 0)"
        (( osize >= 1073741824 ))
    }

    if [[ $check_only -eq 1 ]]; then
        if dataset_is_present; then
            echo "[+] HashJoin Large Dataset: FOUND & READY"
            ls -lh "$cust_tbl" "$orders_tbl"
            return 0
        else
            echo "[-] HashJoin Large Dataset: NOT FOUND or INCOMPLETE"
            [[ -f "$cust_tbl" ]] && ls -lh "$cust_tbl" || echo "  - customer.tbl: Missing"
            [[ -f "$orders_tbl" ]] && ls -lh "$orders_tbl" || echo "  - orders.tbl: Missing"
            return 1
        fi
    fi

    echo "==============================================================================="
    echo " HashJoin TPC-H Dataset Manager (Target: Scale Factor SF=${scale})"
    echo "==============================================================================="

    if [[ $force -eq 0 ]] && dataset_is_present; then
        echo "[+] Large HashJoin dataset already exists. Skipping generation."
        ls -lh "$cust_tbl" "$orders_tbl"
        echo "[*] Tip: Use './build.sh dataset --force' to regenerate."
        echo "==============================================================================="
        return 0
    fi

    if [[ ! -d "$dbgen_dir" ]]; then
        echo "Error: dbgen directory not found at: ${dbgen_dir}" >&2
        exit 1
    fi

    (
        cd "$dbgen_dir"
        if [[ ! -x ./dbgen ]]; then
            echo "[+] Compiling dbgen executable..."
            make -f makefile
        fi
        echo "[+] Generating customer table (-T c) at SF=${scale}..."
        ./dbgen -T c -s "${scale}" -f
        echo "[+] Generating orders table (-T O) at SF=${scale}..."
        ./dbgen -T O -s "${scale}" -f
    )

    echo "==============================================================================="
    echo "[+] HashJoin dataset generation completed successfully:"
    ls -lh "$cust_tbl" "$orders_tbl"
    echo "==============================================================================="
}

# Handle direct utility targets when invoked as first positional argument.
if [[ $# -eq 0 ]]; then
    check_makefile
    echo "[+] Building simulator and tests using ${NPROC} parallel jobs..."
    make -j"$NPROC" all
    echo ""
    echo "=========================================================="
    echo "  BUILD SUCCESSFUL!"
    echo "  Config build:  ./build.sh -c configs/sector.ini"
    echo "  Run tests:     ./build.sh test"
    echo "  Build apps:    ./build.sh apps"
    echo "=========================================================="
    exit 0
fi

case "$1" in
    help|-h|--help)
        usage
        ;;
    clean)
        check_makefile
        echo "[+] Cleaning simulator build artifacts..."
        make clean
        exit 0
        ;;
    test)
        check_makefile
        echo "[+] Building and running unit tests using ${NPROC} parallel jobs..."
        make -j"$NPROC" test
        exit 0
        ;;
    sim)
        check_makefile
        echo "[+] Building standalone simulator using ${NPROC} parallel jobs..."
        make -j"$NPROC" sim
        exit 0
        ;;
    drrun|cmake|runtime)
        build_drrun
        exit 0
        ;;
    apps)
        shift
        build_apps "${1:-x86}"
        exit 0
        ;;
    dataset)
        shift
        manage_dataset "$@"
        exit 0
        ;;
    list)
        list_simulators
        exit 0
        ;;
    all)
        check_makefile
        echo "[+] Building simulator and tests using ${NPROC} parallel jobs..."
        make -j"$NPROC" all
        exit 0
        ;;
esac

# Otherwise, parse config-driven build & job-generation options.
CONFIG_SPEC=""
CUSTOM_NAME=""
GEN_JOBS=1
WITH_STANDALONE=1
NO_REBUILD=0
OUT_JOBFILE=""
SET_OVERRIDES=()
JOB_GEN_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        -c|--config|--configs)
            CONFIG_SPEC="$2"
            shift 2
            ;;
        -s|--set)
            IFS=',' read -ra _OV_PARTS <<< "$2"
            for _ov in "${_OV_PARTS[@]}"; do
                _ov="$(echo "$_ov" | xargs)"
                [[ -n "$_ov" ]] || continue
                if [[ "$_ov" != *=* ]]; then
                    echo "Error: Invalid --set override '${_ov}'. Expected 'key=value' or 'section.key=value'." >&2
                    exit 1
                fi
                # Validate key syntax immediately before building.
                resolve_ini_override_key "${_ov%%=*}" >/dev/null
                SET_OVERRIDES+=("$_ov")
            done
            shift 2
            ;;
        --name)
            CUSTOM_NAME="$(sanitize_name "$2")"
            shift 2
            ;;
        --no-rebuild)
            NO_REBUILD=1
            shift
            ;;
        --no-jobs)
            GEN_JOBS=0
            shift
            ;;
        --no-standalone)
            WITH_STANDALONE=0
            shift
            ;;
        -o|--out)
            OUT_JOBFILE="$2"
            shift 2
            ;;
        -p|--preset|-a|--apps|--results-dir|--sim-refs|--exit-after|--heartbeat|--gups-mem|--roi-funcs|--roi-mode|--smt-apps|--smt-traces|--smt-quantum|--max-instrs|--extra-dr-args)
            JOB_GEN_ARGS+=("$1" "$2")
            shift 2
            ;;
        --fast-timing|--roi|--no-roi)
            JOB_GEN_ARGS+=("$1")
            shift
            ;;
        -h|--help)
            usage
            ;;
        *)
            # Allow passing a config file directly as positional argument (e.g. ./build.sh configs/sector.ini).
            if [[ -z "$CONFIG_SPEC" && ( -f "$1" || -f "configs/$1" || -f "configs/$1.ini" || "$1" == "all" ) ]]; then
                CONFIG_SPEC="$1"
                shift
            else
                echo "Error: Unknown target or option '$1'" >&2
                echo "Run './build.sh --help' for usage." >&2
                exit 1
            fi
            ;;
    esac
done

if [[ -z "$CONFIG_SPEC" ]]; then
    echo "Error: No configuration specified. Pass --config <file|name|all> or a build target." >&2
    echo "Run './build.sh --help' for usage." >&2
    exit 1
fi

# Expand CONFIG_SPEC into a list of validated config paths.
CONFIG_LIST=()
if [[ "$CONFIG_SPEC" == "all" ]]; then
    for cf in configs/*.ini; do
        [[ -f "$cf" ]] || continue
        CONFIG_LIST+=("$cf")
    done
    if [[ ${#CONFIG_LIST[@]} -eq 0 ]]; then
        echo "Error: No .ini configuration files found in configs/" >&2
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

if [[ -n "$CUSTOM_NAME" && ${#CONFIG_LIST[@]} -gt 1 ]]; then
    echo "Error: --name can only be used when building a single configuration." >&2
    exit 1
fi

echo "==============================================================================="
echo " Config-Driven Simulator Build (${#CONFIG_LIST[@]} config(s))"
if [[ ${#SET_OVERRIDES[@]} -gt 0 ]]; then
    echo " CLI Config Overrides: ${SET_OVERRIDES[*]}"
fi
echo "==============================================================================="

# 1. Compile DynamoRIO runtime & simulator launcher once (unless --no-rebuild with existing binaries).
if [[ $NO_REBUILD -eq 1 && -x "${REPO_ROOT}/build/clients/bin64/drmemtrace_launcher" ]]; then
    echo "[+] --no-rebuild: reusing existing compiled build/clients/bin64/drmemtrace_launcher"
else
    build_drrun
fi

# 2. Compile standalone trace simulator if enabled.
if [[ $WITH_STANDALONE -eq 1 ]]; then
    if [[ $NO_REBUILD -eq 1 && -x "${REPO_ROOT}/bin/run_cpu_sim" ]]; then
        echo "[+] --no-rebuild: reusing existing compiled bin/run_cpu_sim"
    else
        check_makefile
        echo "[+] Building standalone trace simulator using ${NPROC} parallel jobs..."
        make -j"$NPROC" sim
    fi
fi

# 3. Create distinct named simulator snapshot(s) and overlay INI(s) if --set overrides were given.
SIM_NAMES=()
EFFECTIVE_CONFIGS=()
for cfg in "${CONFIG_LIST[@]}"; do
    stem="$(basename "$cfg" .ini)"
    if [[ -n "$CUSTOM_NAME" ]]; then
        sim_name="$CUSTOM_NAME"
    elif [[ ${#SET_OVERRIDES[@]} -gt 0 ]]; then
        ov_suffix=""
        for ov in "${SET_OVERRIDES[@]}"; do
            kpart="${ov%%=*}"
            vpart="${ov#*=}"
            kshort="${kpart##*.}"
            ov_suffix+="_$(sanitize_name "${kshort}_${vpart}")"
        done
        sim_name="sim_$(sanitize_name "$stem")${ov_suffix}"
    else
        sim_name="sim_$(sanitize_name "$stem")"
    fi

    eff_cfg="$cfg"
    if [[ ${#SET_OVERRIDES[@]} -gt 0 ]]; then
        eff_cfg="$(generate_override_ini "$cfg" "$sim_name" "${SET_OVERRIDES[@]}")"
        echo "[+] Generated overlay INI config: ${eff_cfg}"
    fi

    create_named_simulator "$sim_name" "$eff_cfg" "$WITH_STANDALONE"
    SIM_NAMES+=("$sim_name")
    EFFECTIVE_CONFIGS+=("$eff_cfg")
done

# 4. Automatically generate jobs referencing the distinct named simulator(s).
if [[ $GEN_JOBS -eq 1 ]]; then
    echo ""
    echo "==============================================================================="
    echo " Generating Jobs for Built Simulator(s)"
    echo "==============================================================================="

    if [[ ! -x "${REPO_ROOT}/scripts/generate_jobs.sh" ]]; then
        echo "Error: Job generator script not found at scripts/generate_jobs.sh" >&2
        exit 1
    fi

    if [[ ${#EFFECTIVE_CONFIGS[@]} -eq 1 ]]; then
        target_jobfile="${OUT_JOBFILE:-jobs/jobfile_${SIM_NAMES[0]}.txt}"
        "${REPO_ROOT}/scripts/generate_jobs.sh" \
            --config "${EFFECTIVE_CONFIGS[0]}" \
            --tool "${SIM_NAMES[0]}" \
            --out "${target_jobfile}" \
            ${JOB_GEN_ARGS[@]+"${JOB_GEN_ARGS[@]}"}
        echo ""
        echo "Next step — run generated jobs:"
        echo "  ./run_jobs.sh --file ${target_jobfile} -n 4"
    else
        target_jobfile="${OUT_JOBFILE:-jobs/jobfile.txt}"
        for idx in "${!EFFECTIVE_CONFIGS[@]}"; do
            append_flag=()
            if [[ $idx -gt 0 ]]; then
                append_flag=(--append)
            fi
            "${REPO_ROOT}/scripts/generate_jobs.sh" \
                --config "${EFFECTIVE_CONFIGS[$idx]}" \
                --tool "${SIM_NAMES[$idx]}" \
                --out "${target_jobfile}" \
                ${append_flag[@]+"${append_flag[@]}"} \
                ${JOB_GEN_ARGS[@]+"${JOB_GEN_ARGS[@]}"}
        done
        echo ""
        echo "Next step — run generated jobs:"
        echo "  ./run_jobs.sh --file ${target_jobfile} -n 4"
    fi
fi
