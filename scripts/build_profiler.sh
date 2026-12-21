#!/usr/bin/env bash
# ==============================================================================
# build_profiler.sh: Build the Lightweight Single-Pass drprofile Client
#
# Builds clients/drprofile/ (libdrprofile.so + build/tools/drprofile.drrun64)
# completely separately from the O3 CPU simulator scripts.
# ==============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "$REPO_ROOT"

NPROC="$(nproc 2>/dev/null || echo 4)"

usage() {
    cat <<EOF
Usage: ./scripts/build_profiler.sh [OPTIONS]

Builds the in-process DynamoRIO workload instrumentation client (drprofile):
  - build/clients/lib64/release/libdrprofile.so
  - build/tools/drprofile.drrun64  (invoked via: drrun -t drprofile)

Options:
  --clean       Remove built drprofile library and tool file
  -h, --help    Show this help message
EOF
    exit 0
}

CLEAN=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --clean)
            CLEAN=1
            shift
            ;;
        -h|--help)
            usage
            ;;
        *)
            echo "Error: Unknown option '$1'" >&2
            usage
            ;;
    esac
done

if [[ $CLEAN -eq 1 ]]; then
    echo "[+] Cleaning drprofile artifacts..."
    rm -f build/clients/lib64/release/libdrprofile.so* \
          build/tools/drprofile.drrun64 \
          build/drprofile.drrun64
    echo "[+] Clean complete."
    exit 0
fi

echo "==============================================================================="
echo " Building drprofile Workload Instrumentation Client (${NPROC} parallel jobs)"
echo "==============================================================================="

mkdir -p build
(
    cd build
    use_ninja=0
    if [[ -f CMakeCache.txt ]]; then
        if grep -q "CMAKE_GENERATOR:INTERNAL=Ninja" CMakeCache.txt 2>/dev/null; then
            use_ninja=1
        fi
    elif command -v ninja >/dev/null 2>&1; then
        use_ninja=1
    fi

    if [[ $use_ninja -eq 1 ]]; then
        cmake -GNinja ..
        ninja -j"$NPROC" drrun drprofile
    else
        cmake ..
        make -j"$NPROC" drrun drprofile
    fi
)

if [[ ! -L bin64 ]]; then
    rm -rf bin64
    ln -s build/bin64 bin64
fi

echo "==============================================================================="
echo " [+] drprofile built successfully!"
echo "     Library:   build/clients/lib64/release/libdrprofile.so"
echo "     Tool file: build/tools/drprofile.drrun64"
echo ""
echo " Next step — profile workloads:"
echo "   ./scripts/run_profiler.sh --app all --mode smoke"
echo "   ./scripts/run_profiler.sh -- ./apps/BTree 10000 1000"
echo "==============================================================================="
