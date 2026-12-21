# ==============================================================================
# CMakeLists.txt for drprofile: Lightweight Single-Pass Workload Profiler Client
# ==============================================================================

cmake_minimum_required(VERSION 3.7)

include(../../make/policies.cmake NO_POLICY_SCOPE)

add_library(drprofile SHARED drprofile.cpp)
configure_DynamoRIO_client(drprofile)
use_DynamoRIO_extension(drprofile drmgr)
use_DynamoRIO_extension(drprofile drreg)
use_DynamoRIO_extension(drprofile drutil)
use_DynamoRIO_extension(drprofile drx)
use_DynamoRIO_extension(drprofile droption)
place_shared_lib_in_lib_dir(drprofile)
add_dependencies(drprofile api_headers)

install_target(drprofile ${INSTALL_CLIENTS_LIB})

set(INSTALL_DRPROFILE_CONFIG ${INSTALL_CLIENTS_BASE})
if (X64)
  set(CONFIG_INSTALL ${PROJECT_BINARY_DIR}/drprofile.drrun64)
  set(CONFIG_BUILD ${PROJECT_BINARY_DIR}/tools/drprofile.drrun64)
else (X64)
  set(CONFIG_INSTALL ${PROJECT_BINARY_DIR}/drprofile.drrun32)
  set(CONFIG_BUILD ${PROJECT_BINARY_DIR}/tools/drprofile.drrun32)
endif (X64)

function (write_drprofile_config_file dst libdir)
  if (X64)
    string(REPLACE "lib64" "lib32" alt_libdir ${libdir})
    set(CUR_BIT "64")
    set(ALT_BIT "32")
  else ()
    set(CUR_BIT "32")
    set(ALT_BIT "64")
    string(REPLACE "lib64" "lib32" alt_libdir ${libdir})
  endif ()
  file(WRITE  ${dst} "# drprofile lightweight workload instrumentation client\n")
  file(APPEND ${dst} "CLIENT${CUR_BIT}_REL=${libdir}/${LIB_PFX}drprofile${LIB_EXT}\n")
  file(APPEND ${dst} "CLIENT${ALT_BIT}_REL=${alt_libdir}/${LIB_PFX}drprofile${LIB_EXT}\n")
  file(APPEND ${dst} "TOOL_OP=\n")
endfunction ()

set(BUILD_CLIENTS_LIB clients/${INSTALL_LIB})
write_drprofile_config_file(${CONFIG_INSTALL} ${INSTALL_CLIENTS_LIB})
write_drprofile_config_file(${CONFIG_BUILD} ${BUILD_CLIENTS_LIB})

DR_install(FILES "${CONFIG_INSTALL}" DESTINATION ${INSTALL_DRPROFILE_CONFIG})
register_tool_file("drprofile")
