
# Consider dependencies only in project.
set(CMAKE_DEPENDS_IN_PROJECT_ONLY OFF)

# The set of languages for which implicit dependencies are needed:
set(CMAKE_DEPENDS_LANGUAGES
  "ASM"
  )
# The set of files for implicit dependencies of each language:
set(CMAKE_DEPENDS_CHECK_ASM
  "/home/pravesh/dynamorio/core/arch/x86/x86.asm" "/home/pravesh/dynamorio/core/CMakeFiles/dynamorio.dir/arch/x86/x86.asm.o"
  )
set(CMAKE_ASM_COMPILER_ID "GNU")

# Preprocessor definitions for this target.
set(CMAKE_TARGET_DEFINITIONS_ASM
  "DYNAMORIO_INTERNAL"
  "_LARGEFILE64_SOURCE"
  "dynamorio_EXPORTS"
  )

# The include file search paths:
set(CMAKE_ASM_TARGET_INCLUDE_PATH
  "core/drlibc"
  "core/ir/x86"
  "core/arch/x86"
  "core/unix"
  "core/ir"
  "core/arch"
  "core/lib"
  "."
  "include/annotations"
  )

# The set of dependency files which are needed:
set(CMAKE_DEPENDS_DEPENDENCY_FILES
  "/home/pravesh/dynamorio/core/annotations.c" "core/CMakeFiles/dynamorio.dir/annotations.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/annotations.c.o.d"
  "/home/pravesh/dynamorio/core/arch/arch.c" "core/CMakeFiles/dynamorio.dir/arch/arch.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/arch.c.o.d"
  "/home/pravesh/dynamorio/core/arch/clean_call_opt_shared.c" "core/CMakeFiles/dynamorio.dir/arch/clean_call_opt_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/clean_call_opt_shared.c.o.d"
  "/home/pravesh/dynamorio/core/arch/emit_utils_shared.c" "core/CMakeFiles/dynamorio.dir/arch/emit_utils_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/emit_utils_shared.c.o.d"
  "/home/pravesh/dynamorio/core/arch/interp.c" "core/CMakeFiles/dynamorio.dir/arch/interp.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/interp.c.o.d"
  "/home/pravesh/dynamorio/core/arch/mangle_shared.c" "core/CMakeFiles/dynamorio.dir/arch/mangle_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/mangle_shared.c.o.d"
  "/home/pravesh/dynamorio/core/arch/proc_shared.c" "core/CMakeFiles/dynamorio.dir/arch/proc_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/proc_shared.c.o.d"
  "/home/pravesh/dynamorio/core/arch/retcheck.c" "core/CMakeFiles/dynamorio.dir/arch/retcheck.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/retcheck.c.o.d"
  "/home/pravesh/dynamorio/core/arch/sideline.c" "core/CMakeFiles/dynamorio.dir/arch/sideline.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/sideline.c.o.d"
  "/home/pravesh/dynamorio/core/arch/x86/clean_call_opt.c" "core/CMakeFiles/dynamorio.dir/arch/x86/clean_call_opt.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/x86/clean_call_opt.c.o.d"
  "/home/pravesh/dynamorio/core/arch/x86/emit_utils.c" "core/CMakeFiles/dynamorio.dir/arch/x86/emit_utils.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/x86/emit_utils.c.o.d"
  "/home/pravesh/dynamorio/core/arch/x86/mangle.c" "core/CMakeFiles/dynamorio.dir/arch/x86/mangle.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/x86/mangle.c.o.d"
  "/home/pravesh/dynamorio/core/arch/x86/optimize.c" "core/CMakeFiles/dynamorio.dir/arch/x86/optimize.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/x86/optimize.c.o.d"
  "/home/pravesh/dynamorio/core/arch/x86/proc.c" "core/CMakeFiles/dynamorio.dir/arch/x86/proc.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/x86/proc.c.o.d"
  "/home/pravesh/dynamorio/core/arch/x86/x86_to_x64.c" "core/CMakeFiles/dynamorio.dir/arch/x86/x86_to_x64.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/x86/x86_to_x64.c.o.d"
  "/home/pravesh/dynamorio/core/arch/x86_code.c" "core/CMakeFiles/dynamorio.dir/arch/x86_code.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/arch/x86_code.c.o.d"
  "/home/pravesh/dynamorio/core/buildmark.c" "core/CMakeFiles/dynamorio.dir/buildmark.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/buildmark.c.o.d"
  "/home/pravesh/dynamorio/core/config.c" "core/CMakeFiles/dynamorio.dir/config.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/config.c.o.d"
  "/home/pravesh/dynamorio/core/dispatch.c" "core/CMakeFiles/dynamorio.dir/dispatch.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/dispatch.c.o.d"
  "/home/pravesh/dynamorio/core/dynamo.c" "core/CMakeFiles/dynamorio.dir/dynamo.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/dynamo.c.o.d"
  "/home/pravesh/dynamorio/core/emit.c" "core/CMakeFiles/dynamorio.dir/emit.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/emit.c.o.d"
  "/home/pravesh/dynamorio/core/fcache.c" "core/CMakeFiles/dynamorio.dir/fcache.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/fcache.c.o.d"
  "/home/pravesh/dynamorio/core/fragment.c" "core/CMakeFiles/dynamorio.dir/fragment.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/fragment.c.o.d"
  "/home/pravesh/dynamorio/core/hashtable.c" "core/CMakeFiles/dynamorio.dir/hashtable.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/hashtable.c.o.d"
  "/home/pravesh/dynamorio/core/heap.c" "core/CMakeFiles/dynamorio.dir/heap.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/heap.c.o.d"
  "/home/pravesh/dynamorio/core/hotpatch.c" "core/CMakeFiles/dynamorio.dir/hotpatch.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/hotpatch.c.o.d"
  "/home/pravesh/dynamorio/core/io.c" "core/CMakeFiles/dynamorio.dir/io.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/io.c.o.d"
  "/home/pravesh/dynamorio/core/ir/decode_shared.c" "core/CMakeFiles/dynamorio.dir/ir/decode_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/decode_shared.c.o.d"
  "/home/pravesh/dynamorio/core/ir/disassemble_shared.c" "core/CMakeFiles/dynamorio.dir/ir/disassemble_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/disassemble_shared.c.o.d"
  "/home/pravesh/dynamorio/core/ir/encode_shared.c" "core/CMakeFiles/dynamorio.dir/ir/encode_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/encode_shared.c.o.d"
  "/home/pravesh/dynamorio/core/ir/instr_shared.c" "core/CMakeFiles/dynamorio.dir/ir/instr_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/instr_shared.c.o.d"
  "/home/pravesh/dynamorio/core/ir/instrlist.c" "core/CMakeFiles/dynamorio.dir/ir/instrlist.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/instrlist.c.o.d"
  "/home/pravesh/dynamorio/core/ir/ir_utils_shared.c" "core/CMakeFiles/dynamorio.dir/ir/ir_utils_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/ir_utils_shared.c.o.d"
  "/home/pravesh/dynamorio/core/ir/isa_regdeps/decode.c" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/decode.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/decode.c.o.d"
  "/home/pravesh/dynamorio/core/ir/isa_regdeps/disassemble.c" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/disassemble.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/disassemble.c.o.d"
  "/home/pravesh/dynamorio/core/ir/isa_regdeps/encode.c" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/encode.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/encode.c.o.d"
  "/home/pravesh/dynamorio/core/ir/isa_regdeps/encoding_common.c" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/encoding_common.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/isa_regdeps/encoding_common.c.o.d"
  "/home/pravesh/dynamorio/core/ir/opnd_shared.c" "core/CMakeFiles/dynamorio.dir/ir/opnd_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/opnd_shared.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/decode.c" "core/CMakeFiles/dynamorio.dir/ir/x86/decode.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/decode.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/decode_fast.c" "core/CMakeFiles/dynamorio.dir/ir/x86/decode_fast.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/decode_fast.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/decode_table.c" "core/CMakeFiles/dynamorio.dir/ir/x86/decode_table.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/decode_table.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/disassemble.c" "core/CMakeFiles/dynamorio.dir/ir/x86/disassemble.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/disassemble.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/encode.c" "core/CMakeFiles/dynamorio.dir/ir/x86/encode.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/encode.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/instr.c" "core/CMakeFiles/dynamorio.dir/ir/x86/instr.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/instr.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/ir_utils.c" "core/CMakeFiles/dynamorio.dir/ir/x86/ir_utils.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/ir_utils.c.o.d"
  "/home/pravesh/dynamorio/core/ir/x86/opnd.c" "core/CMakeFiles/dynamorio.dir/ir/x86/opnd.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/ir/x86/opnd.c.o.d"
  "/home/pravesh/dynamorio/core/jit_opt.c" "core/CMakeFiles/dynamorio.dir/jit_opt.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/jit_opt.c.o.d"
  "/home/pravesh/dynamorio/core/lib/instrument.c" "core/CMakeFiles/dynamorio.dir/lib/instrument.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/lib/instrument.c.o.d"
  "/home/pravesh/dynamorio/core/lib/module_api.c" "core/CMakeFiles/dynamorio.dir/lib/module_api.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/lib/module_api.c.o.d"
  "/home/pravesh/dynamorio/core/link.c" "core/CMakeFiles/dynamorio.dir/link.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/link.c.o.d"
  "/home/pravesh/dynamorio/core/loader_shared.c" "core/CMakeFiles/dynamorio.dir/loader_shared.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/loader_shared.c.o.d"
  "/home/pravesh/dynamorio/core/module_list.c" "core/CMakeFiles/dynamorio.dir/module_list.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/module_list.c.o.d"
  "/home/pravesh/dynamorio/core/moduledb.c" "core/CMakeFiles/dynamorio.dir/moduledb.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/moduledb.c.o.d"
  "/home/pravesh/dynamorio/core/monitor.c" "core/CMakeFiles/dynamorio.dir/monitor.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/monitor.c.o.d"
  "/home/pravesh/dynamorio/core/native_exec.c" "core/CMakeFiles/dynamorio.dir/native_exec.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/native_exec.c.o.d"
  "/home/pravesh/dynamorio/core/nudge.c" "core/CMakeFiles/dynamorio.dir/nudge.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/nudge.c.o.d"
  "/home/pravesh/dynamorio/core/options.c" "core/CMakeFiles/dynamorio.dir/options.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/options.c.o.d"
  "/home/pravesh/dynamorio/core/perfctr.c" "core/CMakeFiles/dynamorio.dir/perfctr.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/perfctr.c.o.d"
  "/home/pravesh/dynamorio/core/perscache.c" "core/CMakeFiles/dynamorio.dir/perscache.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/perscache.c.o.d"
  "/home/pravesh/dynamorio/core/rct.c" "core/CMakeFiles/dynamorio.dir/rct.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/rct.c.o.d"
  "/home/pravesh/dynamorio/core/stats.c" "core/CMakeFiles/dynamorio.dir/stats.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/stats.c.o.d"
  "/home/pravesh/dynamorio/core/string.c" "core/CMakeFiles/dynamorio.dir/string.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/string.c.o.d"
  "/home/pravesh/dynamorio/core/synch.c" "core/CMakeFiles/dynamorio.dir/synch.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/synch.c.o.d"
  "/home/pravesh/dynamorio/core/translate.c" "core/CMakeFiles/dynamorio.dir/translate.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/translate.c.o.d"
  "/home/pravesh/dynamorio/core/unix/coredump.c" "core/CMakeFiles/dynamorio.dir/unix/coredump.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/coredump.c.o.d"
  "/home/pravesh/dynamorio/core/unix/diagnost.c" "core/CMakeFiles/dynamorio.dir/unix/diagnost.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/diagnost.c.o.d"
  "/home/pravesh/dynamorio/core/unix/ksynch_linux.c" "core/CMakeFiles/dynamorio.dir/unix/ksynch_linux.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/ksynch_linux.c.o.d"
  "/home/pravesh/dynamorio/core/unix/loader.c" "core/CMakeFiles/dynamorio.dir/unix/loader.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/loader.c.o.d"
  "/home/pravesh/dynamorio/core/unix/loader_linux.c" "core/CMakeFiles/dynamorio.dir/unix/loader_linux.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/loader_linux.c.o.d"
  "/home/pravesh/dynamorio/core/unix/memcache.c" "core/CMakeFiles/dynamorio.dir/unix/memcache.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/memcache.c.o.d"
  "/home/pravesh/dynamorio/core/unix/memquery.c" "core/CMakeFiles/dynamorio.dir/unix/memquery.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/memquery.c.o.d"
  "/home/pravesh/dynamorio/core/unix/memquery_linux.c" "core/CMakeFiles/dynamorio.dir/unix/memquery_linux.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/memquery_linux.c.o.d"
  "/home/pravesh/dynamorio/core/unix/module.c" "core/CMakeFiles/dynamorio.dir/unix/module.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/module.c.o.d"
  "/home/pravesh/dynamorio/core/unix/module_elf.c" "core/CMakeFiles/dynamorio.dir/unix/module_elf.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/module_elf.c.o.d"
  "/home/pravesh/dynamorio/core/unix/native_elf.c" "core/CMakeFiles/dynamorio.dir/unix/native_elf.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/native_elf.c.o.d"
  "/home/pravesh/dynamorio/core/unix/nudgesig.c" "core/CMakeFiles/dynamorio.dir/unix/nudgesig.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/nudgesig.c.o.d"
  "/home/pravesh/dynamorio/core/unix/os.c" "core/CMakeFiles/dynamorio.dir/unix/os.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/os.c.o.d"
  "/home/pravesh/dynamorio/core/unix/pcprofile.c" "core/CMakeFiles/dynamorio.dir/unix/pcprofile.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/pcprofile.c.o.d"
  "/home/pravesh/dynamorio/core/unix/rseq_linux.c" "core/CMakeFiles/dynamorio.dir/unix/rseq_linux.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/rseq_linux.c.o.d"
  "/home/pravesh/dynamorio/core/unix/signal.c" "core/CMakeFiles/dynamorio.dir/unix/signal.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/signal.c.o.d"
  "/home/pravesh/dynamorio/core/unix/signal_linux.c" "core/CMakeFiles/dynamorio.dir/unix/signal_linux.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/signal_linux.c.o.d"
  "/home/pravesh/dynamorio/core/unix/signal_linux_x86.c" "core/CMakeFiles/dynamorio.dir/unix/signal_linux_x86.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/signal_linux_x86.c.o.d"
  "/home/pravesh/dynamorio/core/unix/stackdump.c" "core/CMakeFiles/dynamorio.dir/unix/stackdump.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/stackdump.c.o.d"
  "/home/pravesh/dynamorio/core/unix/tls_linux_x86.c" "core/CMakeFiles/dynamorio.dir/unix/tls_linux_x86.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/unix/tls_linux_x86.c.o.d"
  "/home/pravesh/dynamorio/core/utils.c" "core/CMakeFiles/dynamorio.dir/utils.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/utils.c.o.d"
  "/home/pravesh/dynamorio/core/vmareas.c" "core/CMakeFiles/dynamorio.dir/vmareas.c.o" "gcc" "core/CMakeFiles/dynamorio.dir/vmareas.c.o.d"
  )

# Targets to which this target links.
set(CMAKE_TARGET_LINKED_INFO_FILES
  "/home/pravesh/dynamorio/core/CMakeFiles/drlibc.dir/DependInfo.cmake"
  "/home/pravesh/dynamorio/core/CMakeFiles/drmemfuncs.dir/DependInfo.cmake"
  )

# Fortran module output directory.
set(CMAKE_Fortran_TARGET_MODULE_DIR "")
