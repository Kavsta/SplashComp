find_package(PkgConfig REQUIRED)
pkg_check_modules(SHADERC REQUIRED IMPORTED_TARGET shaderc)
# SPIRV-Cross (Apache-2.0): SPIR-V -> MSL for the Metal GPU backend.
find_path(SPIRV_CROSS_INCLUDE_DIR spirv_cross_c.h
          PATH_SUFFIXES spirv_cross REQUIRED)
set(SPIRV_CROSS_LIBS "")
foreach(lib spirv-cross-c spirv-cross-msl spirv-cross-glsl spirv-cross-hlsl spirv-cross-cpp
            spirv-cross-reflect spirv-cross-core)
    find_library(SPVX_${lib} ${lib} REQUIRED)
    list(APPEND SPIRV_CROSS_LIBS ${SPVX_${lib}})
endforeach()

# Public-domain LZMA SDK 9.20, matching the guest lzma920 import ABI.
set(lzma920_sources third_party/lzma920/LzmaDec.c third_party/lzma920/Lzma2Dec.c)
set_source_files_properties(${lzma920_sources} PROPERTIES LANGUAGE CXX)

add_library(nwiiu_runtime STATIC ${lzma920_sources} src/cafe_lzma.cpp src/memory.cpp src/execution_image.cpp
                                  src/ppc_semantics.cpp src/executor.cpp
                                  src/cafe_runtime.cpp src/cafe_proc_ui.cpp src/dsu_controller.cpp
                                  src/gx2_runtime.cpp src/h264_runtime.cpp
                                  src/latte_surface.cpp src/latte_shader.cpp
                                  src/cafe_coreinit.cpp src/cafe_coreinit_extra.cpp
                                  src/cafe_libs.cpp src/dynamic_rpl.cpp
                                  src/cafe_nfp.cpp src/cafe_zlib.cpp src/cafe_misc.cpp
                                  src/cafe_filesystem.cpp src/cafe_olv.cpp
                                  src/cafe_padscore.cpp src/cafe_swkbd.cpp src/cafe_act.cpp
                                  src/machine.cpp src/machine_host_threads.cpp
                                  src/native_hooks.cpp
                                  src/patch_guard.cpp src/block_chain.cpp src/flightrec.cpp
                                  src/shader_cache.cpp src/pipeline_list.cpp src/lz.cpp
                                  src/shader_optimizer.cpp
                                  src/pm4_shader.cpp src/nw4f_bfsha.cpp src/gfd.cpp
                                  src/shader_scan.cpp src/msl_convert.cpp src/title_config.cpp src/first_launch.cpp src/pretranslate.cpp
                                  src/metalfx_upscale.cpp src/card_text.cpp
                                  src/gpu_time_metal.cpp
                                  src/wua_vfs.cpp)

add_executable(dynamic_rpl_test tests/dynamic_rpl_test.cpp)
target_link_libraries(dynamic_rpl_test PRIVATE nwiiu_runtime)
target_include_directories(dynamic_rpl_test PRIVATE ${CMAKE_SOURCE_DIR}/nWiiUAnalyzer/tests)
add_test(NAME dynamic_rpl_test COMMAND dynamic_rpl_test)
set_target_properties(nwiiu_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)

# .wua (ZArchive, MIT-0) reader for decrypted Wii U titles; needs libzstd.
# Prefer the static archive so a shipped runner has no extra dylib; without
# zstd the runtime builds with a stub (a .wua path then fails with a clear error).
find_library(NWIIU_ZSTD_STATIC NAMES libzstd.a)
find_path(NWIIU_ZSTD_INCLUDE zstd.h)
if(NWIIU_ZSTD_STATIC AND NWIIU_ZSTD_INCLUDE)
    set(NWIIU_ZSTD_LIB ${NWIIU_ZSTD_STATIC})
else()
    pkg_check_modules(ZSTD QUIET IMPORTED_TARGET libzstd)
    if(TARGET PkgConfig::ZSTD)
        set(NWIIU_ZSTD_LIB PkgConfig::ZSTD)
    endif()
endif()
if(NWIIU_ZSTD_LIB)
    enable_language(C)   # sha_256.c (public domain SHA-256 shipped with ZArchive)
    set(NWIIU_ZARCHIVE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zarchive)
    # The reader and code cache use SHA-256. Tests also use the writer.
    add_library(nwiiu_zarchive STATIC ${NWIIU_ZARCHIVE_DIR}/src/zarchivereader.cpp
                                       ${NWIIU_ZARCHIVE_DIR}/src/zarchivewriter.cpp
                                       ${NWIIU_ZARCHIVE_DIR}/src/sha_256.c)
    set_target_properties(nwiiu_zarchive PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_features(nwiiu_zarchive PUBLIC cxx_std_20)
    target_include_directories(nwiiu_zarchive SYSTEM PUBLIC ${NWIIU_ZARCHIVE_DIR}/include
                                                    ${NWIIU_ZARCHIVE_DIR}/src)
    if(NWIIU_ZSTD_STATIC AND NWIIU_ZSTD_INCLUDE)
        target_include_directories(nwiiu_zarchive SYSTEM PRIVATE ${NWIIU_ZSTD_INCLUDE})
    endif()
    target_link_libraries(nwiiu_zarchive PUBLIC ${NWIIU_ZSTD_LIB})
    target_link_libraries(nwiiu_runtime PUBLIC nwiiu_zarchive)
    target_compile_definitions(nwiiu_runtime PUBLIC NWIIU_HAVE_ZSTD=1)
    set(NWIIU_HAVE_WUA ON)
    message(STATUS "nwiiu: .wua support ON (zstd: ${NWIIU_ZSTD_LIB})")
else()
    message(STATUS "nwiiu: libzstd not found, .wua support OFF (stub)")
endif()
# Shader cache translator stamp: a hash of the translator sources, so a changed
# translator invalidates every cached translation (re-configure is triggered
# by CMAKE_CONFIGURE_DEPENDS).
file(SHA256 ${CMAKE_CURRENT_SOURCE_DIR}/src/latte_shader.cpp NWIIU_LATTE_CPP_SHA)
file(SHA256 ${CMAKE_CURRENT_SOURCE_DIR}/include/runtime/latte_shader.h NWIIU_LATTE_H_SHA)
string(SUBSTRING "${NWIIU_LATTE_CPP_SHA}" 0 16 NWIIU_LATTE_CPP_SHA)
string(SUBSTRING "${NWIIU_LATTE_H_SHA}" 0 16 NWIIU_LATTE_H_SHA)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/src/latte_shader.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/include/runtime/latte_shader.h)
set_source_files_properties(src/shader_cache.cpp PROPERTIES COMPILE_DEFINITIONS
    "NWIIU_TRANSLATOR_STAMP=\"${NWIIU_LATTE_CPP_SHA}-${NWIIU_LATTE_H_SHA}\"")
target_include_directories(nwiiu_runtime PUBLIC include)
target_include_directories(nwiiu_runtime PRIVATE ${SPIRV_CROSS_INCLUDE_DIR} third_party/lzma920)
target_link_libraries(nwiiu_runtime PUBLIC nwiiu_analyzer PkgConfig::SHADERC
                                           ${SPIRV_CROSS_LIBS})
# Optional: shader optimization stays opt-in and has an identity fallback on
# hosts without SPIRV-Tools. A source-local define avoids rebuilding the lifter.
option(NWIIU_ENABLE_SHADER_OPTIMIZER "Build optional SPIRV-Tools optimization" ON)
if(NWIIU_ENABLE_SHADER_OPTIMIZER)
    find_path(NWIIU_SPIRV_OPT_INCLUDE_DIR spirv-tools/optimizer.hpp)
    find_path(NWIIU_SPIRV_HEADERS_INCLUDE_DIR spirv/unified1/spirv.hpp)
    find_library(NWIIU_SPIRV_OPT_LIBRARY NAMES SPIRV-Tools-opt)
    find_library(NWIIU_SPIRV_TOOLS_LIBRARY NAMES SPIRV-Tools)
    if(NWIIU_SPIRV_OPT_INCLUDE_DIR AND NWIIU_SPIRV_HEADERS_INCLUDE_DIR AND
       NWIIU_SPIRV_OPT_LIBRARY AND NWIIU_SPIRV_TOOLS_LIBRARY)
        set_source_files_properties(src/shader_optimizer.cpp PROPERTIES
            COMPILE_DEFINITIONS NWIIU_HAVE_SPIRV_OPTIMIZER=1
            INCLUDE_DIRECTORIES "${NWIIU_SPIRV_OPT_INCLUDE_DIR};${NWIIU_SPIRV_HEADERS_INCLUDE_DIR}")
        target_link_libraries(nwiiu_runtime PUBLIC
            ${NWIIU_SPIRV_OPT_LIBRARY} ${NWIIU_SPIRV_TOOLS_LIBRARY})
    endif()
endif()
if(APPLE)
    target_sources(nwiiu_runtime PRIVATE src/mac_menu_controls.cpp)
    set_source_files_properties(src/mac_menu_controls.cpp PROPERTIES
        COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc")
    target_link_libraries(nwiiu_runtime PUBLIC "-framework AppKit")
    target_link_libraries(nwiiu_runtime PUBLIC "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo" "-framework CoreFoundation"
                                               "-framework CoreText" "-framework CoreGraphics")
    # pmload: MetalFX spatial scaler (Objective-C++ in a .cpp, see metalfx_upscale.h)
    set_source_files_properties(src/metalfx_upscale.cpp PROPERTIES
        COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc")
    # cscombo3: NWIIU_GPU_TIME command-buffer GPU time (diagnostic)
    set_source_files_properties(src/gpu_time_metal.cpp PROPERTIES
        COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc")
    target_link_libraries(nwiiu_runtime PUBLIC "-framework Metal" "-weak_framework MetalFX" "-framework Foundation")
endif()
find_package(Threads REQUIRED)
target_link_libraries(nwiiu_runtime PUBLIC Threads::Threads)
target_compile_options(nwiiu_runtime PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic;-Werror>)

add_executable(memory_test tests/memory_test.cpp)
target_link_libraries(memory_test PRIVATE nwiiu_runtime)
target_include_directories(memory_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME memory_test COMMAND memory_test)

add_executable(async_render_test tests/async_render_test.cpp)
target_link_libraries(async_render_test PRIVATE nwiiu_runtime)
target_include_directories(async_render_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME async_render_test COMMAND async_render_test)
add_test(NAME async_render_lookup_cache_test COMMAND async_render_test)
set_tests_properties(async_render_lookup_cache_test PROPERTIES
    ENVIRONMENT "NWIIU_SNAPSHOT_LOOKUP_CACHE=1")

add_executable(memory_fast_test tests/memory_fast_test.cpp)
target_link_libraries(memory_fast_test PRIVATE nwiiu_runtime)
target_include_directories(memory_fast_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME memory_fast_test COMMAND memory_fast_test)
foreach(gmem_mode arena 1)
    add_test(NAME memory_test_gmem_${gmem_mode} COMMAND memory_test)
    set_tests_properties(memory_test_gmem_${gmem_mode} PROPERTIES ENVIRONMENT "NWIIU_GMEM_FAST=${gmem_mode}")
endforeach()

add_executable(patch_guard_test tests/patch_guard_test.cpp)
target_link_libraries(patch_guard_test PRIVATE nwiiu_runtime)
target_include_directories(patch_guard_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME patch_guard_test COMMAND patch_guard_test)

# pm19 --lean-guard: chain_ok_lean decides exactly like chain_ok.
add_executable(chain_gate_test tests/chain_gate_test.cpp)
target_link_libraries(chain_gate_test PRIVATE nwiiu_runtime)
target_include_directories(chain_gate_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME chain_gate_test COMMAND chain_gate_test)
add_executable(lean_import_test tests/lean_import_test.cpp)
target_link_libraries(lean_import_test PRIVATE nwiiu_runtime)
target_include_directories(lean_import_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME lean_import_test COMMAND lean_import_test)
add_test(NAME lean_import_census_test COMMAND lean_import_test census)
set_tests_properties(lean_import_census_test PROPERTIES
    ENVIRONMENT "NWIIU_HLE_CENSUS=1")
add_test(NAME chain_gate_env_chain_test COMMAND chain_gate_test env_chain)
set_tests_properties(chain_gate_env_chain_test PROPERTIES
    ENVIRONMENT "NWIIU_BLOCK_CHAIN=1")
add_test(NAME chain_gate_disable_test COMMAND chain_gate_test disable)
set_tests_properties(chain_gate_disable_test PROPERTIES
    ENVIRONMENT "NWIIU_DISABLE_LO=0x02000100;NWIIU_DISABLE_HI=0x02000200")

add_executable(paired_single_test tests/paired_single_test.cpp)
target_link_libraries(paired_single_test PRIVATE nwiiu_runtime)
target_include_directories(paired_single_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME paired_single_test COMMAND paired_single_test)

add_executable(reservation_test tests/reservation_test.cpp)
target_link_libraries(reservation_test PRIVATE nwiiu_runtime)
target_include_directories(reservation_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME reservation_test COMMAND reservation_test)

add_executable(execution_image_test tests/execution_image_test.cpp)
target_link_libraries(execution_image_test PRIVATE nwiiu_runtime)
target_include_directories(execution_image_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME execution_image_test COMMAND execution_image_test)

add_executable(executor_test tests/executor_test.cpp)
target_link_libraries(executor_test PRIVATE nwiiu_runtime)
target_include_directories(executor_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME executor_test COMMAND executor_test)

add_executable(cafe_runtime_test tests/cafe_runtime_test.cpp)
target_link_libraries(cafe_runtime_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_runtime_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_runtime_test COMMAND cafe_runtime_test)
add_test(NAME cafe_script_only_active_test COMMAND cafe_runtime_test --script-only-active)
add_test(NAME cafe_script_only_idle_test COMMAND cafe_runtime_test --script-only-idle)

# pm33: macOS menu controls through AppKit's action dispatch on a synthetic menu bar
if(APPLE)
    add_executable(mac_menu_controls_test tests/mac_menu_controls_test.cpp)
    set_source_files_properties(tests/mac_menu_controls_test.cpp PROPERTIES
        COMPILE_OPTIONS "-x;objective-c++;-fobjc-arc")
    target_link_libraries(mac_menu_controls_test PRIVATE nwiiu_runtime "-framework AppKit")
    target_include_directories(mac_menu_controls_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME mac_menu_controls_test COMMAND mac_menu_controls_test)
    set_tests_properties(mac_menu_controls_test PROPERTIES SKIP_RETURN_CODE 77)
endif()

# pm33: DsuController over loopback UDP (fake DSU server, synthetic packets)
add_executable(dsu_controller_test tests/dsu_controller_test.cpp)
target_link_libraries(dsu_controller_test PRIVATE nwiiu_runtime)
target_include_directories(dsu_controller_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME dsu_controller_test COMMAND dsu_controller_test)

add_executable(cafe_proc_ui_test tests/cafe_proc_ui_test.cpp)
target_link_libraries(cafe_proc_ui_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_proc_ui_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_proc_ui_test COMMAND cafe_proc_ui_test)

add_executable(gx2_scan_lazy_test tests/gx2_scan_lazy_test.cpp)
target_link_libraries(gx2_scan_lazy_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_scan_lazy_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_scan_lazy_test COMMAND gx2_scan_lazy_test)

add_executable(gx2_lean_test tests/gx2_lean_test.cpp)
target_link_libraries(gx2_lean_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_lean_test PRIVATE ../nWiiUAnalyzer/tests tests)
add_test(NAME gx2_lean_test COMMAND gx2_lean_test)

add_executable(gx2_prepared_replay_test tests/gx2_prepared_replay_test.cpp)
target_link_libraries(gx2_prepared_replay_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_prepared_replay_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_prepared_replay_test COMMAND gx2_prepared_replay_test)
add_executable(gx2_render_live_test tests/gx2_render_live_test.cpp)
target_link_libraries(gx2_render_live_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_render_live_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_render_live_test COMMAND gx2_render_live_test)
# hitch2: the replay-arena exhaustion / retirement / quarantine tests again on the
# NWIIU_DL_ARENA_FAST=1 path (the profile default since push 17).
add_test(NAME gx2_runtime_dl_arena_fast_test COMMAND gx2_runtime_test)
set_tests_properties(gx2_runtime_dl_arena_fast_test PROPERTIES
    ENVIRONMENT "NWIIU_DL_ARENA_FAST=1")
add_test(NAME gx2_render_live_dl_arena_fast_test COMMAND gx2_render_live_test)
set_tests_properties(gx2_render_live_dl_arena_fast_test PROPERTIES
    ENVIRONMENT "NWIIU_DL_ARENA_FAST=1")

add_executable(idle_census_test tests/idle_census_test.cpp)
target_include_directories(idle_census_test PRIVATE include ../nWiiUAnalyzer/tests)
add_test(NAME idle_census_test COMMAND idle_census_test)

add_executable(swap_pacer_test tests/swap_pacer_test.cpp)
target_link_libraries(swap_pacer_test PRIVATE nwiiu_runtime)
target_include_directories(swap_pacer_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME swap_pacer_test COMMAND swap_pacer_test)
add_executable(display_list_retire_test tests/display_list_retire_test.cpp)
target_link_libraries(display_list_retire_test PRIVATE nwiiu_runtime)
target_include_directories(display_list_retire_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME display_list_retire_test COMMAND display_list_retire_test)
add_executable(frame_cost_test tests/frame_cost_test.cpp)
target_link_libraries(frame_cost_test PRIVATE nwiiu_runtime)
target_include_directories(frame_cost_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME frame_cost_test COMMAND frame_cost_test)
add_executable(render_thread_test tests/render_thread_test.cpp)
target_include_directories(render_thread_test PRIVATE include ../nWiiUAnalyzer/tests)
add_test(NAME render_thread_test COMMAND render_thread_test)
add_executable(tex_upload_batch_test tests/tex_upload_batch_test.cpp)
target_link_libraries(tex_upload_batch_test PRIVATE nwiiu_runtime)
target_include_directories(tex_upload_batch_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME tex_upload_batch_test COMMAND tex_upload_batch_test)
add_executable(tex_preload_test tests/tex_preload_test.cpp)
target_link_libraries(tex_preload_test PRIVATE nwiiu_runtime)
target_include_directories(tex_preload_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME tex_preload_test COMMAND tex_preload_test)

# pm31: NWIIU_EABI_STACK_ARGS (GX2 import arguments 9+ at r1+8, Cafe EABI); the
# gx2lean display-list fixture (stack-argument commands) again with the switch on.
add_executable(gx2_stack_args_test tests/gx2_stack_args_test.cpp)
target_link_libraries(gx2_stack_args_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_stack_args_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_stack_args_test COMMAND gx2_stack_args_test)
add_test(NAME gx2_lean_eabi_stack_args_test COMMAND gx2_lean_test)
set_tests_properties(gx2_lean_eabi_stack_args_test PROPERTIES
    ENVIRONMENT "NWIIU_EABI_STACK_ARGS=1")

add_executable(exec_profile_test tests/exec_profile_test.cpp)
target_link_libraries(exec_profile_test PRIVATE nwiiu_runtime)
target_include_directories(exec_profile_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME exec_profile_test COMMAND exec_profile_test)

add_executable(gx2_tphd_test tests/gx2_tphd_test.cpp)
target_link_libraries(gx2_tphd_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_tphd_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_tphd_test COMMAND gx2_tphd_test)
# tphd-perf: the same GX2 checks with the aperture fast path on
add_test(NAME gx2_tphd_test_aperture_fast COMMAND gx2_tphd_test)
set_tests_properties(gx2_tphd_test_aperture_fast PROPERTIES ENVIRONMENT "NWIIU_APERTURE_FAST=1")
add_executable(aperture_fast_test tests/aperture_fast_test.cpp)
target_link_libraries(aperture_fast_test PRIVATE nwiiu_runtime)
target_include_directories(aperture_fast_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME aperture_fast_test COMMAND aperture_fast_test)
add_executable(gx2_runtime_test tests/gx2_runtime_test.cpp)
target_link_libraries(gx2_runtime_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_runtime_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_runtime_test COMMAND gx2_runtime_test)
add_test(NAME gx2_surface_copy_table_test COMMAND gx2_runtime_test)
set_tests_properties(gx2_surface_copy_table_test PROPERTIES
    ENVIRONMENT "NWIIU_SURFACE_COPY_TABLE=1")
add_test(NAME gx2_depth_copy_view_test COMMAND gx2_runtime_test)
set_tests_properties(gx2_depth_copy_view_test PROPERTIES
    ENVIRONMENT "NWIIU_SURFACE_COPY_TABLE=1;NWIIU_DEPTH_COPY_VIEW=1;NWIIU_GMEM_FAST=1")

add_executable(latte_surface_test tests/latte_surface_test.cpp)
target_link_libraries(latte_surface_test PRIVATE nwiiu_runtime)
target_include_directories(latte_surface_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME latte_surface_test COMMAND latte_surface_test)

add_executable(gx2_bcn_test tests/gx2_bcn_test.cpp)
target_include_directories(gx2_bcn_test PRIVATE include)
add_test(NAME gx2_bcn_test COMMAND gx2_bcn_test)

add_executable(latte_tiling_test tests/latte_tiling_test.cpp)
target_include_directories(latte_tiling_test PRIVATE include)
add_test(NAME latte_tiling_test COMMAND latte_tiling_test)

add_executable(latte_shader_test tests/latte_shader_test.cpp)
target_link_libraries(latte_shader_test PRIVATE nwiiu_runtime)
target_include_directories(latte_shader_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME latte_shader_test COMMAND latte_shader_test)

add_executable(shader_optimizer_test tests/shader_optimizer_test.cpp)
target_link_libraries(shader_optimizer_test PRIVATE nwiiu_runtime)
target_include_directories(shader_optimizer_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME shader_optimizer_test COMMAND shader_optimizer_test)

add_executable(cafe_heap_mirror_test tests/cafe_heap_mirror_test.cpp)
target_link_libraries(cafe_heap_mirror_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_heap_mirror_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_heap_mirror_test COMMAND cafe_heap_mirror_test)

add_executable(cafe_coreinit_test tests/cafe_coreinit_test.cpp)
target_link_libraries(cafe_coreinit_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_coreinit_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_coreinit_test COMMAND cafe_coreinit_test)

add_executable(cafe_heap_test tests/cafe_heap_test.cpp)
target_link_libraries(cafe_heap_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_heap_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_heap_test COMMAND cafe_heap_test)

add_executable(gpu_time_test tests/gpu_time_test.cpp)
target_link_libraries(gpu_time_test PRIVATE nwiiu_runtime)
target_include_directories(gpu_time_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gpu_time_test COMMAND gpu_time_test)

add_executable(gpu_enc_test tests/gpu_enc_test.cpp)
target_link_libraries(gpu_enc_test PRIVATE nwiiu_runtime)
target_include_directories(gpu_enc_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gpu_enc_test COMMAND gpu_enc_test)

add_executable(scan_copy_fast_test tests/scan_copy_fast_test.cpp)
target_link_libraries(scan_copy_fast_test PRIVATE nwiiu_runtime)
target_include_directories(scan_copy_fast_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME scan_copy_fast_test COMMAND scan_copy_fast_test)
add_executable(heap_oplog_test tests/heap_oplog_test.cpp)
target_link_libraries(heap_oplog_test PRIVATE nwiiu_runtime)
target_include_directories(heap_oplog_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME heap_oplog_test COMMAND heap_oplog_test)

add_executable(dl_arena_test tests/dl_arena_test.cpp)
target_link_libraries(dl_arena_test PRIVATE nwiiu_runtime)
target_include_directories(dl_arena_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME dl_arena_test COMMAND dl_arena_test)
add_executable(dl_slow_test tests/dl_slow_test.cpp)
target_link_libraries(dl_slow_test PRIVATE nwiiu_runtime)
target_include_directories(dl_slow_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME dl_slow_test COMMAND dl_slow_test)
add_executable(heap_fast_test tests/heap_fast_test.cpp)
target_link_libraries(heap_fast_test PRIVATE nwiiu_runtime)
target_include_directories(heap_fast_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME heap_fast_test COMMAND heap_fast_test)

add_executable(heap_defer_test tests/heap_defer_test.cpp)
target_link_libraries(heap_defer_test PRIVATE nwiiu_runtime)
target_include_directories(heap_defer_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME heap_defer_test COMMAND heap_defer_test)

add_executable(machine_test tests/machine_test.cpp)
target_link_libraries(machine_test PRIVATE nwiiu_runtime)
target_include_directories(machine_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME machine_test COMMAND machine_test)
add_test(NAME machine_host_sleep_test COMMAND machine_test --host-sleep)
add_test(NAME machine_host_contention_park_test
         COMMAND machine_test --host-contention-park)
add_test(NAME machine_host_contention_yield_test
         COMMAND machine_test --host-contention-yield)

add_executable(cafe_filesystem_test tests/cafe_filesystem_test.cpp)
target_link_libraries(cafe_filesystem_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_filesystem_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_filesystem_test COMMAND cafe_filesystem_test)

if(NWIIU_HAVE_WUA)
    add_executable(wua_vfs_test tests/wua_vfs_test.cpp)
    target_link_libraries(wua_vfs_test PRIVATE nwiiu_runtime)
    target_include_directories(wua_vfs_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME wua_vfs_test COMMAND wua_vfs_test)
    add_executable(nwiiu_wua tools/wua_tool.cpp)
    target_link_libraries(nwiiu_wua PRIVATE nwiiu_runtime)
endif()

add_executable(gx2_texture_signature_test tests/gx2_texture_signature_test.cpp)
target_link_libraries(gx2_texture_signature_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_texture_signature_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_texture_signature_test COMMAND gx2_texture_signature_test)
add_executable(native_movie_test tests/native_movie_test.cpp)
target_link_libraries(native_movie_test PRIVATE nwiiu_runtime)
target_include_directories(native_movie_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME native_movie_test COMMAND native_movie_test)
add_executable(shader_cache_test tests/shader_cache_test.cpp)
target_link_libraries(shader_cache_test PRIVATE nwiiu_runtime)
target_include_directories(shader_cache_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME shader_cache_test COMMAND shader_cache_test)

add_executable(pipeline_list_test tests/pipeline_list_test.cpp)
target_link_libraries(pipeline_list_test PRIVATE nwiiu_runtime)
target_include_directories(pipeline_list_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME pipeline_list_test COMMAND pipeline_list_test)
add_executable(shader_async_test tests/shader_async_test.cpp)
target_link_libraries(shader_async_test PRIVATE nwiiu_runtime)
target_include_directories(shader_async_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME shader_async_test COMMAND shader_async_test)
add_executable(gx2_rt_sample_test tests/gx2_rt_sample_test.cpp)
target_link_libraries(gx2_rt_sample_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_rt_sample_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_rt_sample_test COMMAND gx2_rt_sample_test)

add_executable(gx2_rt_mip_test tests/gx2_rt_mip_test.cpp)
target_link_libraries(gx2_rt_mip_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_rt_mip_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_rt_mip_test COMMAND gx2_rt_mip_test)
add_executable(gx2_format_test tests/gx2_format_test.cpp)
target_link_libraries(gx2_format_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_format_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_format_test COMMAND gx2_format_test)
add_executable(gx2_mrt_test tests/gx2_mrt_test.cpp)
target_link_libraries(gx2_mrt_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_mrt_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_mrt_test COMMAND gx2_mrt_test)
add_executable(target_dump_test tests/target_dump_test.cpp)
target_link_libraries(target_dump_test PRIVATE nwiiu_runtime)
target_include_directories(target_dump_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME target_dump_test COMMAND target_dump_test)
add_executable(gx2_scan_convert_test tests/gx2_scan_convert_test.cpp)
target_link_libraries(gx2_scan_convert_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_scan_convert_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_scan_convert_test COMMAND gx2_scan_convert_test)
add_executable(gx2_state_regs_test tests/gx2_state_regs_test.cpp)
target_link_libraries(gx2_state_regs_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_state_regs_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_state_regs_test COMMAND gx2_state_regs_test)
add_executable(gx2_raster_state_test tests/gx2_raster_state_test.cpp)
target_link_libraries(gx2_raster_state_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_raster_state_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_raster_state_test COMMAND gx2_raster_state_test)

add_executable(gpu_submit_test tests/gpu_submit_test.cpp)
target_link_libraries(gpu_submit_test PRIVATE nwiiu_runtime)
target_include_directories(gpu_submit_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gpu_submit_test COMMAND gpu_submit_test)
add_executable(gpu_stream_test tests/gpu_stream_test.cpp)
target_link_libraries(gpu_stream_test PRIVATE nwiiu_runtime)
target_include_directories(gpu_stream_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gpu_stream_test COMMAND gpu_stream_test)
# pm30 NWIIU_RESIDENT_SLAB: slab allocator for resident vertex data (pure logic).
add_executable(resident_slab_test tests/resident_slab_test.cpp)
target_link_libraries(resident_slab_test PRIVATE nwiiu_runtime)
target_include_directories(resident_slab_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME resident_slab_test COMMAND resident_slab_test)

add_executable(gpu_pass_trace_test tests/gpu_pass_trace_test.cpp)
target_link_libraries(gpu_pass_trace_test PRIVATE nwiiu_runtime)
target_include_directories(gpu_pass_trace_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gpu_pass_trace_test COMMAND gpu_pass_trace_test)

add_executable(gpu_loadstore_test tests/gpu_loadstore_test.cpp)
target_link_libraries(gpu_loadstore_test PRIVATE nwiiu_runtime)
target_include_directories(gpu_loadstore_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gpu_loadstore_test COMMAND gpu_loadstore_test)
add_executable(gx2_surface_cache_test tests/gx2_surface_cache_test.cpp)
target_link_libraries(gx2_surface_cache_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_surface_cache_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_surface_cache_test COMMAND gx2_surface_cache_test)
add_executable(gx2_surface_readback_test tests/gx2_surface_readback_test.cpp)
target_link_libraries(gx2_surface_readback_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_surface_readback_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_surface_readback_test COMMAND gx2_surface_readback_test)
add_executable(gx2_surface_copy_test tests/gx2_surface_copy_test.cpp)
target_link_libraries(gx2_surface_copy_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_surface_copy_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_surface_copy_test COMMAND gx2_surface_copy_test)
add_executable(flightrec_test tests/flightrec_test.cpp)
target_link_libraries(flightrec_test PRIVATE nwiiu_runtime)
target_include_directories(flightrec_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME flightrec_test COMMAND flightrec_test)

add_executable(tphd_hle_test tests/tphd_hle_test.cpp)
target_link_libraries(tphd_hle_test PRIVATE nwiiu_runtime)
target_include_directories(tphd_hle_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME tphd_hle_test COMMAND tphd_hle_test)
add_executable(cafe_olv_test tests/cafe_olv_test.cpp)
target_link_libraries(cafe_olv_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_olv_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_olv_test COMMAND cafe_olv_test)

add_executable(gx2_uniform_read_test tests/gx2_uniform_read_test.cpp)
target_link_libraries(gx2_uniform_read_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_uniform_read_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_uniform_read_test COMMAND gx2_uniform_read_test)
add_executable(gx2_draw_prep_test tests/gx2_draw_prep_test.cpp)
target_link_libraries(gx2_draw_prep_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_draw_prep_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_draw_prep_test COMMAND gx2_draw_prep_test)
add_executable(gx2_prep_draw_test tests/gx2_prep_draw_test.cpp)
target_link_libraries(gx2_prep_draw_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_prep_draw_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_prep_draw_test COMMAND gx2_prep_draw_test)

add_executable(scan_async_test tests/scan_async_test.cpp)
target_link_libraries(scan_async_test PRIVATE nwiiu_runtime)
target_include_directories(scan_async_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME scan_async_test COMMAND scan_async_test)

add_executable(boot_trace_test tests/boot_trace_test.cpp)
target_link_libraries(boot_trace_test PRIVATE nwiiu_runtime)
target_include_directories(boot_trace_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME boot_trace_test COMMAND boot_trace_test)

add_executable(cafe_padscore_test tests/cafe_padscore_test.cpp)
target_link_libraries(cafe_padscore_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_padscore_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_padscore_test COMMAND cafe_padscore_test)

add_executable(cafe_offline_stubs_test tests/cafe_offline_stubs_test.cpp)
target_link_libraries(cafe_offline_stubs_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_offline_stubs_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_offline_stubs_test COMMAND cafe_offline_stubs_test)

add_executable(missing_hle_stub_test tests/missing_hle_stub_test.cpp)
target_link_libraries(missing_hle_stub_test PRIVATE nwiiu_runtime)
target_include_directories(missing_hle_stub_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME missing_hle_stub_test COMMAND missing_hle_stub_test)

add_executable(alarm_fire_test tests/alarm_fire_test.cpp)
target_link_libraries(alarm_fire_test PRIVATE nwiiu_runtime)
target_include_directories(alarm_fire_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME alarm_fire_test COMMAND alarm_fire_test)
set_tests_properties(alarm_fire_test PROPERTIES ENVIRONMENT "NWIIU_ALARM_FIRE=1")
add_test(NAME alarm_fire_off_test COMMAND alarm_fire_test)

add_executable(legacy_si_test tests/legacy_si_test.cpp)
target_link_libraries(legacy_si_test PRIVATE nwiiu_runtime)
target_include_directories(legacy_si_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME legacy_si_test COMMAND legacy_si_test)
set_tests_properties(legacy_si_test PROPERTIES ENVIRONMENT "NWIIU_SI_MODEL=1")
add_test(NAME legacy_si_off_test COMMAND legacy_si_test)

add_executable(cafe_act_test tests/cafe_act_test.cpp)
target_link_libraries(cafe_act_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_act_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_act_test COMMAND cafe_act_test)

add_executable(h264_runtime_test tests/h264_runtime_test.cpp)
target_link_libraries(h264_runtime_test PRIVATE nwiiu_runtime)
target_include_directories(h264_runtime_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME h264_runtime_test COMMAND h264_runtime_test)
if(APPLE)
    add_test(NAME h264_sync_callback_test COMMAND h264_runtime_test --synchronous)
endif()
add_executable(gx2_pm4_resource_test tests/gx2_pm4_resource_test.cpp)
target_link_libraries(gx2_pm4_resource_test PRIVATE nwiiu_runtime)
target_include_directories(gx2_pm4_resource_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gx2_pm4_resource_test COMMAND gx2_pm4_resource_test)

add_executable(lz_test tests/lz_test.cpp)
target_link_libraries(lz_test PRIVATE nwiiu_runtime)
target_include_directories(lz_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME lz_test COMMAND lz_test)

add_executable(pm4_shader_test tests/pm4_shader_test.cpp)
target_link_libraries(pm4_shader_test PRIVATE nwiiu_runtime)
target_include_directories(pm4_shader_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME pm4_shader_test COMMAND pm4_shader_test)

add_executable(nw4f_bfsha_test tests/nw4f_bfsha_test.cpp)
target_link_libraries(nw4f_bfsha_test PRIVATE nwiiu_runtime)
target_include_directories(nw4f_bfsha_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME nw4f_bfsha_test COMMAND nw4f_bfsha_test)

add_executable(msl_convert_test tests/msl_convert_test.cpp)
target_link_libraries(msl_convert_test PRIVATE nwiiu_runtime)
target_include_directories(msl_convert_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME msl_convert_test COMMAND msl_convert_test)

add_executable(shader_stage_test tests/shader_stage_test.cpp)
target_link_libraries(shader_stage_test PRIVATE nwiiu_runtime)
target_include_directories(shader_stage_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME shader_stage_test COMMAND shader_stage_test)

add_executable(gfd_test tests/gfd_test.cpp)
target_link_libraries(gfd_test PRIVATE nwiiu_runtime)
target_include_directories(gfd_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME gfd_test COMMAND gfd_test)

add_executable(shader_scan_test tests/shader_scan_test.cpp)
target_link_libraries(shader_scan_test PRIVATE nwiiu_runtime)
target_include_directories(shader_scan_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME shader_scan_test COMMAND shader_scan_test $<TARGET_FILE:nwiiu_shader_scan> $<TARGET_FILE:nwiiu_pipeline_merge>)
# pixel register variants (V3): needs a gate-hashed pixel register word, so its own process
add_test(NAME shader_scan_pixel_variants_test
         COMMAND shader_scan_test $<TARGET_FILE:nwiiu_shader_scan> $<TARGET_FILE:nwiiu_pipeline_merge> pixel)

# csshaderlist S1/S2: shipped list wiring + first-launch scan + exact PS resolve.
add_executable(shader_list_test tests/shader_list_test.cpp)
target_link_libraries(shader_list_test PRIVATE nwiiu_runtime)
target_include_directories(shader_list_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME shader_list_test COMMAND shader_list_test)
set_tests_properties(shader_list_test PROPERTIES ENVIRONMENT "NWIIU_CUBE=1;NWIIU_SPI_MAP=1")
target_compile_definitions(shader_list_test PRIVATE NWIIU_REPO_DIR="${CMAKE_SOURCE_DIR}")

# NWIIU_SHADER_PRETRANSLATE: exact-key pre-translation of scanned programs.
add_executable(pretranslate_test tests/pretranslate_test.cpp)
target_link_libraries(pretranslate_test PRIVATE nwiiu_runtime)
target_include_directories(pretranslate_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME pretranslate_test COMMAND pretranslate_test)
set_tests_properties(pretranslate_test PROPERTIES ENVIRONMENT "NWIIU_CUBE=1;NWIIU_SPI_MAP=1")

# Offline shader cache prepare (journal replay without the game).
find_package(SDL3 CONFIG QUIET)
if(TARGET SDL3::SDL3)
    add_executable(sdl_controller_test tests/sdl_controller_test.cpp)
    target_link_libraries(sdl_controller_test PRIVATE nwiiu_runtime SDL3::SDL3)
    target_include_directories(sdl_controller_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME sdl_controller_test COMMAND sdl_controller_test)
    set_tests_properties(sdl_controller_test PROPERTIES SKIP_RETURN_CODE 77)

    # pm33: GamePad touch mapping + SDL controller at 1 kHz, dummy video driver, virtual pads
    add_executable(sdl_input_e2e_test tests/sdl_input_e2e_test.cpp)
    target_link_libraries(sdl_input_e2e_test PRIVATE nwiiu_runtime SDL3::SDL3)
    target_include_directories(sdl_input_e2e_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME sdl_input_e2e_test COMMAND sdl_input_e2e_test)
    set_tests_properties(sdl_input_e2e_test PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(sdl_present_geometry_test tests/sdl_present_geometry_test.cpp)
    target_link_libraries(sdl_present_geometry_test PRIVATE nwiiu_runtime SDL3::SDL3)
    target_include_directories(sdl_present_geometry_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME sdl_present_geometry_test COMMAND sdl_present_geometry_test)

    add_executable(shader_optimizer_render_test tests/shader_optimizer_render_test.cpp)
    target_link_libraries(shader_optimizer_render_test PRIVATE nwiiu_runtime SDL3::SDL3)
    target_include_directories(shader_optimizer_render_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME shader_optimizer_render_test COMMAND shader_optimizer_render_test)
    set_tests_properties(shader_optimizer_render_test PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "NWIIU_GPU_BATCH=2;NWIIU_BATCH_FLUSH=8")
    add_executable(rt_snapshot_render_test tests/rt_snapshot_render_test.cpp)
    target_link_libraries(rt_snapshot_render_test PRIVATE nwiiu_runtime SDL3::SDL3)
    target_include_directories(rt_snapshot_render_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME rt_snapshot_render_test COMMAND rt_snapshot_render_test)
    set_tests_properties(rt_snapshot_render_test PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "NWIIU_GPU_BATCH=2;NWIIU_BATCH_FLUSH=8")
    add_executable(resident_geometry_render_test tests/resident_geometry_render_test.cpp)
    target_link_libraries(resident_geometry_render_test PRIVATE nwiiu_runtime SDL3::SDL3)
    target_include_directories(resident_geometry_render_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME resident_geometry_render_test COMMAND resident_geometry_render_test)
    set_tests_properties(resident_geometry_render_test PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "NWIIU_GPU_BATCH=2;NWIIU_BATCH_FLUSH=8")
    add_executable(nwiiu_shader_prepare tools/shader_prepare.cpp)
    target_link_libraries(nwiiu_shader_prepare PRIVATE nwiiu_runtime SDL3::SDL3)
    # pm-mfx: tools/sdl-patched smoke test (skips cleanly on stock SDL)
    add_executable(sdl_metal_handles_test tests/sdl_metal_handles_test.cpp)
    target_link_libraries(sdl_metal_handles_test PRIVATE SDL3::SDL3)
    target_include_directories(sdl_metal_handles_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME sdl_metal_handles_test COMMAND sdl_metal_handles_test)
    # pm-mfx2: crisp compile/loading card (software renderer, no window)
    add_executable(compile_card_render_test tests/compile_card_render_test.cpp)
    target_link_libraries(compile_card_render_test PRIVATE nwiiu_runtime SDL3::SDL3)
    target_include_directories(compile_card_render_test PRIVATE ../nWiiUAnalyzer/tests)
    add_test(NAME compile_card_render_test COMMAND compile_card_render_test)
endif()

# Offline static shader scanner (no GPU needed).
# heapscan: replays an NWIIU_HEAP_OPLOG file (reference vs NWIIU_HEAP_FAST).
add_executable(heap_replay tools/heap_replay.cpp)
target_link_libraries(heap_replay PRIVATE nwiiu_runtime)
add_executable(nwiiu_shader_scan tools/shader_scan.cpp)
target_link_libraries(nwiiu_shader_scan PRIVATE nwiiu_runtime)
add_executable(nwiiu_pipeline_merge tools/pipeline_merge.cpp)
target_link_libraries(nwiiu_pipeline_merge PRIVATE nwiiu_runtime)

add_executable(cafe_swkbd_test tests/cafe_swkbd_test.cpp)
target_link_libraries(cafe_swkbd_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_swkbd_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_swkbd_test COMMAND cafe_swkbd_test)

add_executable(cafe_fs_trace_test tests/cafe_fs_trace_test.cpp)
target_link_libraries(cafe_fs_trace_test PRIVATE nwiiu_runtime)
target_include_directories(cafe_fs_trace_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME cafe_fs_trace_on COMMAND cafe_fs_trace_test on)
add_test(NAME cafe_fs_trace_off COMMAND cafe_fs_trace_test off)

add_executable(gx2_poly_offset_test tests/gx2_poly_offset_test.cpp)
target_include_directories(gx2_poly_offset_test PRIVATE include ../nWiiUAnalyzer/tests)
target_link_libraries(gx2_poly_offset_test PRIVATE ZLIB::ZLIB)
add_test(NAME gx2_poly_offset_test COMMAND gx2_poly_offset_test)

add_executable(gx2_depth_array_test tests/gx2_depth_array_test.cpp)
target_include_directories(gx2_depth_array_test PRIVATE include ../nWiiUAnalyzer/tests)
target_link_libraries(gx2_depth_array_test PRIVATE ZLIB::ZLIB)
add_test(NAME gx2_depth_array_test COMMAND gx2_depth_array_test)

add_executable(gx2_tv_mode_test tests/gx2_tv_mode_test.cpp)
target_include_directories(gx2_tv_mode_test PRIVATE include)
add_test(NAME gx2_tv_mode_test COMMAND gx2_tv_mode_test)

add_executable(pad_script_test tests/pad_script_test.cpp)
target_include_directories(pad_script_test PRIVATE include)
add_test(NAME pad_script_test COMMAND pad_script_test)

add_executable(load_overlay_test tests/load_overlay_test.cpp)
target_link_libraries(load_overlay_test PRIVATE nwiiu_runtime)
target_include_directories(load_overlay_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME load_overlay_test COMMAND load_overlay_test)
add_executable(res_scale_test tests/res_scale_test.cpp)
target_link_libraries(res_scale_test PRIVATE nwiiu_runtime)
target_include_directories(res_scale_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME res_scale_test COMMAND res_scale_test)
add_executable(metalfx_upscale_test tests/metalfx_upscale_test.cpp)
target_link_libraries(metalfx_upscale_test PRIVATE nwiiu_runtime)
target_include_directories(metalfx_upscale_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME metalfx_upscale_test COMMAND metalfx_upscale_test)
add_executable(card_text_test tests/card_text_test.cpp)
target_link_libraries(card_text_test PRIVATE nwiiu_runtime)
target_include_directories(card_text_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME card_text_test COMMAND card_text_test)

add_executable(env_profile_test tests/env_profile_test.cpp)
target_link_libraries(env_profile_test PRIVATE nwiiu_runtime)
target_include_directories(env_profile_test PRIVATE ../nWiiUAnalyzer/tests)
target_compile_definitions(env_profile_test PRIVATE NWIIU_CONFIGS_DIR="${PROJECT_SOURCE_DIR}/configs")
add_test(NAME env_profile_test COMMAND env_profile_test)

add_executable(env_parse_test tests/env_parse_test.cpp)
target_link_libraries(env_parse_test PRIVATE nwiiu_runtime)
target_include_directories(env_parse_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME env_parse_test COMMAND env_parse_test)

add_executable(fs_read_bulk_test tests/fs_read_bulk_test.cpp)
target_link_libraries(fs_read_bulk_test PRIVATE nwiiu_runtime)
target_include_directories(fs_read_bulk_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME fs_read_bulk_test COMMAND fs_read_bulk_test)

add_executable(memory_bulk_test tests/memory_bulk_test.cpp)
target_link_libraries(memory_bulk_test PRIVATE nwiiu_runtime)
target_include_directories(memory_bulk_test PRIVATE ../nWiiUAnalyzer/tests)
add_test(NAME memory_bulk_test COMMAND memory_bulk_test)
