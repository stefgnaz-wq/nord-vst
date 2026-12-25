cmake_minimum_required(VERSION 3.22)

# macOS 11: the first with Apple silicon, and the first whose libc++ has std::atomic wait / notify
# (synth/group_pool.h). Read only on Apple, and only before project().
set(CMAKE_OSX_DEPLOYMENT_TARGET 11.0 CACHE STRING "Minimum macOS")

project(NordVST VERSION 0.1.0 LANGUAGES C CXX)   # C: JUCE 9 builds its bundled zlib, libpng and libjpeg as C

# The map pins C++20 for this effort. Unlike tuple-vst there is no licence
# constraint here — this plugin is personal and never distributed — so nothing
# in the dependency policy carries over except the discipline.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# AVX2 everywhere: the ANALOG voices run eight to a register (source/synth/
# lanes.h), and one instruction set for the whole build keeps the CPU from
# switching between SSE and AVX encodings. Every golden is held to the word
# under it: at /fp:precise, MSVC (VS 2022 and later) contracts no a * b + c
# into an FMA, so it is set here rather than trusted as the default. Another
# compiler would need AVX2, FMA (the DRIVE block's exact products, sharc40.h) and no
# contraction (-mavx2 -mfma -ffp-contract=off).
# The plugin is personal, built for the machine it runs on (AVX2 since 2013).
if(MSVC)
    add_compile_options(/arch:AVX2 /fp:precise)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")   # clang-cl reads /fp:precise as contraction on
        add_compile_options(/clang:-ffp-contract=off)
    endif()
elseif(APPLE)
    # One bundle for both Macs (CMAKE_OSX_ARCHITECTURES "arm64;x86_64"): the AVX2 flags go to the
    # x86_64 slice alone, the arm64 one runs the same intrinsics through SIMDe (source/simd.h).
    # Apple's clang contracts by default (-ffp-contract=on), so it is turned off for both.
    # -Xarch_ needs an -arch to match, which CMake passes only from CMAKE_OSX_ARCHITECTURES:
    # unset, it is this machine's.
    if(NOT CMAKE_OSX_ARCHITECTURES)
        set(CMAKE_OSX_ARCHITECTURES ${CMAKE_SYSTEM_PROCESSOR})
    endif()
    if(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
        add_compile_options("SHELL:-Xarch_x86_64 -mavx2" "SHELL:-Xarch_x86_64 -mfma")
    endif()
    add_compile_options(-ffp-contract=off)
else()
    add_compile_options(-mavx2 -mfma -ffp-contract=off)
endif()
# StageImport.h finds its morph tables among ns4::kFields at compile time: more steps than clang's
# default budget.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fconstexpr-steps=100000000>)
endif()

# The sample reader is deliberately dependency-free: the Sample section reads
# Nord's files directly, so it has to work before any plugin framework exists,
# and staying standard-library-only lets the golden-file test run without a
# JUCE build. JUCE arrives when the panel does, not before.
add_library(nordvst_nsmp INTERFACE)
target_include_directories(nordvst_nsmp INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/source)

# SIMDe, header-only (MIT), for the arm64 slice of a Mac build (source/simd.h): pinned to a tag,
# as JUCE is, and fetched on Apple alone, so that a Windows build downloads nothing more.
if(APPLE)
    include(FetchContent)
    FetchContent_Declare(simde
        GIT_REPOSITORY https://github.com/simd-everywhere/simde.git
        GIT_TAG v0.8.2
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(simde)
    include_directories(SYSTEM ${simde_SOURCE_DIR})   # every target: some tests do not link nordvst_nsmp
endif()

# The plugin's version and build commit, for the settings page's ABOUT (tools/build_info.cmake).
set(NORDVST_BUILD_INFO ${CMAKE_CURRENT_BINARY_DIR}/generated/nordvst_build_info.h)
add_custom_target(nordvst_build_info
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR} -DOUT=${NORDVST_BUILD_INFO} -DVERSION=${PROJECT_VERSION}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/build_info.cmake
    BYPRODUCTS ${NORDVST_BUILD_INFO})
add_dependencies(nordvst_nsmp nordvst_build_info)
target_include_directories(nordvst_nsmp INTERFACE ${CMAKE_CURRENT_BINARY_DIR}/generated)

if(MSVC)
    target_compile_options(nordvst_nsmp INTERFACE /W4)
else()
    target_compile_options(nordvst_nsmp INTERFACE -Wall -Wextra)
endif()

enable_testing()

add_executable(nsmp_golden_test tests/nsmp_golden_test.cpp)
target_link_libraries(nsmp_golden_test PRIVATE nordvst_nsmp)

# Held against the whole corpus, not a sample of it: 235 files, every stroke,
# compared on sample counts, extremes, loop points and a checksum over the
# decoded audio. The content directory is gitignored and fetched separately —
# see docs/references.md.
add_test(NAME nsmp_golden
         COMMAND nsmp_golden_test
                 ${CMAKE_CURRENT_SOURCE_DIR}/content/samples
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/nsmp_strokes.tsv)

# The keyboard layout is the part that fails silently: a wrong split still
# produces zones, they simply cover the wrong keys. Cheap to check — no audio
# decode — so it runs separately and fast.
add_executable(nsmp_map_test tests/nsmp_map_test.cpp)
target_link_libraries(nsmp_map_test PRIVATE nordvst_nsmp)

add_test(NAME nsmp_map
         COMMAND nsmp_map_test
                 ${CMAKE_CURRENT_SOURCE_DIR}/content/samples
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/nsmp_zones.tsv)

# The player has no reference implementation to match — the Python side never
# played anything — so this asserts properties rather than bytes.
add_executable(nsmp_player_test tests/nsmp_player_test.cpp)
target_link_libraries(nsmp_player_test PRIVATE nordvst_nsmp)

add_test(NAME nsmp_player
         COMMAND nsmp_player_test
                 "${CMAKE_CURRENT_SOURCE_DIR}/content/samples/16 Violin Mellotron_M400 Sml Stereo 3.0.nsmp3")

# The Piano Library reader against tools/npno_decode.py: every stroke of the
# corpus in content/piano, plus the two things the player does differently for
# it (key-off strokes, seamless loops).
add_executable(npno_golden_test tests/npno_golden_test.cpp)
target_link_libraries(npno_golden_test PRIVATE nordvst_nsmp)

add_test(NAME npno_golden
         COMMAND npno_golden_test
                 ${CMAKE_CURRENT_SOURCE_DIR}/content/piano
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/npno_strokes.tsv)

# PIANO KB TOUCH and the note level against the ARM's stored amplitudes.
add_executable(npno_touch_test tests/npno_touch_test.cpp)
target_link_libraries(npno_touch_test PRIVATE nordvst_nsmp)
add_test(NAME npno_touch COMMAND npno_touch_test ${CMAKE_CURRENT_SOURCE_DIR}/content/piano)

# KB ZONE's key ranges and crossfades against nd-matrix-1's ARM-checked digest.
add_executable(zone_table_test tests/zone_table_test.cpp)
add_test(NAME zone_table COMMAND zone_table_test)

# PIANO TIMBRE against the gain words the ARM wrote.
add_executable(npno_timbre_test tests/npno_timbre_test.cpp)
target_link_libraries(npno_timbre_test PRIVATE nordvst_nsmp)
add_test(NAME npno_timbre COMMAND npno_timbre_test ${CMAKE_CURRENT_SOURCE_DIR}/content/piano)

# Nord's sample categories and piano types against the OS image, and the library decoded.
add_executable(category_test tests/category_test.cpp)
target_link_libraries(category_test PRIVATE nordvst_nsmp)
add_test(NAME category COMMAND category_test ${CMAKE_CURRENT_SOURCE_DIR}/content)

# The PIANO key-up voice against the ARM's key-up lookup, level and decay words.
add_executable(npno_keyup_test tests/npno_keyup_test.cpp)
target_link_libraries(npno_keyup_test PRIVATE nordvst_nsmp)
add_test(NAME npno_keyup COMMAND npno_keyup_test ${CMAKE_CURRENT_SOURCE_DIR}/content/piano)

# PIANO UNISON's two voices against the ARM's: stroke, level, detune and pan.
add_executable(npno_unison_test tests/npno_unison_test.cpp)
target_link_libraries(npno_unison_test PRIVATE nordvst_nsmp)
add_test(NAME npno_unison COMMAND npno_unison_test ${CMAKE_CURRENT_SOURCE_DIR}/content/piano)
add_executable(npno_damper_test tests/npno_damper_test.cpp)
target_link_libraries(npno_damper_test PRIVATE nordvst_nsmp)
add_test(NAME npno_damper COMMAND npno_damper_test ${CMAKE_CURRENT_SOURCE_DIR}/content/piano)

# The streamed piano against the same piano decoded whole, word for word, on
# the largest file; its audio side neither allocating nor waiting; late voices
# under stress (piano-streaming ticket 01). Renders in real time: about 20 s.
find_package(Threads REQUIRED)
add_executable(npno_stream_test tests/npno_stream_test.cpp)
target_link_libraries(npno_stream_test PRIVATE nordvst_nsmp Threads::Threads)

add_test(NAME npno_stream
         COMMAND npno_stream_test
                 "${CMAKE_CURRENT_SOURCE_DIR}/content/piano/Royal Grand 3D XL 6.1.npno")
# Its verdict is on block times and late voices, so nothing runs beside it.
set_tests_properties(npno_stream PROPERTIES RUN_SERIAL TRUE)

# A Stage program's PIANO effects and GLOBAL flags, on programs built field by field (ticket 23).
add_executable(stage_import_fx_test tests/stage_import_fx_test.cpp)
target_link_libraries(stage_import_fx_test PRIVATE nordvst_nsmp)
add_test(NAME stage_import_fx COMMAND stage_import_fx_test)
# Which layer a Stage program's panel shows: SYNTH FOCUS and FX FOCUS imported (ticket 23, point 13).
add_executable(stage_import_focus_test tests/stage_import_focus_test.cpp)
target_link_libraries(stage_import_focus_test PRIVATE nordvst_nsmp)
add_test(NAME stage_import_focus COMMAND stage_import_focus_test)

# A Stage 4 program (.ns4p) or section preset (.ns4n, .ns4y): source/ns4/program.h against
# tools/ns4_decode.py on the factory's in content (analog-port ticket 15, patch-nav ticket 06);
# skipped without them.
add_executable(ns4_program_test tests/ns4_program_test.cpp)
target_link_libraries(ns4_program_test PRIVATE nordvst_nsmp)
add_test(NAME ns4_program
         COMMAND ns4_program_test ${CMAKE_CURRENT_SOURCE_DIR}/content
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/ns4p_fields.tsv
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/ns4_presets.tsv)

# A Wave 2 program (.nw2p): source/nw2/program.h against tools/nw2_layout.py on the programs in
# content/nw2p (wave2-port ticket 92); skipped without them.
add_executable(nw2_program_test tests/nw2_program_test.cpp)
target_link_libraries(nw2_program_test PRIVATE nordvst_nsmp)
add_test(NAME nw2_program
         COMMAND nw2_program_test ${CMAKE_CURRENT_SOURCE_DIR}/content/nw2p
                 ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/nw2p_fields.tsv)

# Opening a Wave 2 program (source/plugin/Wave2Import.h): a built program, the Stage import's
# coverage, and the programs in content/nw2p, skipped without them (wave2-port ticket 92).
add_executable(wave2_import_test tests/wave2_import_test.cpp)
target_link_libraries(wave2_import_test PRIVATE nordvst_nsmp)
add_test(NAME wave2_import COMMAND wave2_import_test ${CMAKE_CURRENT_SOURCE_DIR}/content/nw2p)

# Where a program or section preset sits (source/ns4/slot.h): bank and slot from the CBIN header,
# against the factory programs and presets' `Bank X` folders (patch-nav ticket 01).
add_executable(patch_slot_test tests/patch_slot_test.cpp)
target_link_libraries(patch_slot_test PRIVATE nordvst_nsmp)
add_test(NAME patch_slot COMMAND patch_slot_test ${CMAKE_CURRENT_SOURCE_DIR}/content)

# The patch library (source/ns4/patch_library.h): sources and each patch's place, on a built folder
# and on the content with content/programs as the patch folder (patch-nav ticket 02).
add_executable(patch_library_test tests/patch_library_test.cpp)
target_link_libraries(patch_library_test PRIVATE nordvst_nsmp)
add_test(NAME patch_library COMMAND patch_library_test ${CMAKE_CURRENT_SOURCE_DIR}/content)

# The Mod 2 routines written as direct C++ from the firmware, each held to
# nd-matrix-1's golden vectors at its own tolerance (5e-6, 1e-4 for the delay routines). `--cost` also times them.
add_executable(fx_routines_test tests/fx_routines_test.cpp)
target_link_libraries(fx_routines_test PRIVATE nordvst_nsmp)
target_include_directories(fx_routines_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_routines COMMAND fx_routines_test)

# The Wave 2 envelopes, word for word against the oracle (wave2-port tickets 11, 12, 13).
add_executable(w2_env_test tests/w2_env_test.cpp)
target_link_libraries(w2_env_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_env_test PRIVATE
    W2_ENV_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_env COMMAND w2_env_test)

# The Wave 2 mod wheel directions, against the booted ARM (wave2-port ticket 66).
add_executable(w2_wheel_test tests/w2_wheel_test.cpp)
target_link_libraries(w2_wheel_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_wheel_test PRIVATE
    W2_WHEEL_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_wheel COMMAND w2_wheel_test)

# SKIP ATK and the key-on start flags, against the booted ARM (wave2-port ticket 67).
add_executable(w2_skip_test tests/w2_skip_test.cpp)
target_link_libraries(w2_skip_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_skip_test PRIVATE
    W2_SKIP_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_skip COMMAND w2_skip_test)

# The Wave 2 oscillator pitch with the third envelope, word for word (wave2-port ticket 17).
add_executable(w2_pitch_test tests/w2_pitch_test.cpp)
target_link_libraries(w2_pitch_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_pitch_test PRIVATE
    W2_PITCH_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_pitch COMMAND w2_pitch_test)

# The Stage 4 ANALOG voice's pitch as the Wave 2 increment, held to w2::Pitch (wave2-port ticket 87).
add_executable(w2_voice_pitch_test tests/w2_voice_pitch_test.cpp)
target_link_libraries(w2_voice_pitch_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_voice_pitch_test PRIVATE
    W2_OSC_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_voice_pitch COMMAND w2_voice_pitch_test)

# The Wave 2 oscillator of channel 0, word for word (wave2-port ticket 18).
add_executable(w2_osc_test tests/w2_osc_test.cpp)
target_link_libraries(w2_osc_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_osc_test PRIVATE
    W2_OSC_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_osc COMMAND w2_osc_test ${CMAKE_CURRENT_SOURCE_DIR}/content/wave2/fm_words.bin)

# Its loops on four samples at once against the scalar port, every routine.
add_executable(w2_osc_lanes_test tests/w2_osc_lanes_test.cpp)
target_link_libraries(w2_osc_lanes_test PRIVATE nordvst_nsmp)
add_test(NAME w2_osc_lanes COMMAND w2_osc_lanes_test ${CMAKE_CURRENT_SOURCE_DIR}/content/wave2/fm_words.bin)

# The Wave 2 wave table routine, word for word, on the tables of the user's Wave 2 OS image
# (wave2-port ticket 83).
add_executable(w2_wavetable_test tests/w2_wavetable_test.cpp)
target_link_libraries(w2_wavetable_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_wavetable_test PRIVATE
    W2_WAVETABLE_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_wavetable COMMAND w2_wavetable_test ${CMAKE_CURRENT_SOURCE_DIR}/content/wave2/bank0_CODE.bin)
# The Wave 2 table ensemble routine (bank 0 waves 41, 42, 44), word for word (wave2-port ticket 94).
add_executable(w2_ensemble_test tests/w2_ensemble_test.cpp)
target_link_libraries(w2_ensemble_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_ensemble_test PRIVATE
    W2_OSC_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_ensemble COMMAND w2_ensemble_test ${CMAKE_CURRENT_SOURCE_DIR}/content/wave2/bank0_CODE.bin)

# The Wave 2 filter of channel 0, word for word (wave2-port ticket 19).
add_executable(w2_filter_test tests/w2_filter_test.cpp)
target_link_libraries(w2_filter_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_filter_test PRIVATE
    W2_FILTER_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_filter COMMAND w2_filter_test)

# The Wave 2 sample filter of one voice and its words, word for word (wave2-port ticket 74).
add_executable(w2_sample_filter_test tests/w2_sample_filter_test.cpp)
target_link_libraries(w2_sample_filter_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_sample_filter_test PRIVATE
    W2_SMPFLT_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_sample_filter COMMAND w2_sample_filter_test)

# The Wave 2 output block of channel 0, word for word (wave2-port ticket 21).
add_executable(w2_out_test tests/w2_out_test.cpp)
target_link_libraries(w2_out_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_out_test PRIVATE
    W2_OUT_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_out COMMAND w2_out_test)

# The Wave 2 fade behind the bus reader's gain, word for word (wave2-port ticket 23).
add_executable(w2_fade_test tests/w2_fade_test.cpp)
target_link_libraries(w2_fade_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_fade_test PRIVATE
    W2_FADE_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_fade COMMAND w2_fade_test)

# The Wave 2 routine words the ARM writes, word for word (wave2-port ticket 24).
add_executable(w2_routine_test tests/w2_routine_test.cpp)
target_link_libraries(w2_routine_test PRIVATE nordvst_nsmp)
target_compile_definitions(w2_routine_test PRIVATE
    W2_ROUTINE_DATA="${CMAKE_CURRENT_SOURCE_DIR}/docs/research/data/wave2/")
add_test(NAME w2_routine COMMAND w2_routine_test)

# The MOD 2 unit: PHAS 0's 0-127 laws, the host rate and the four-frame calls,
# against nd-matrix-1's FwLawStage at three host rates.
add_executable(fx_mod2_test tests/fx_mod2_test.cpp)
target_link_libraries(fx_mod2_test PRIVATE nordvst_nsmp)
target_include_directories(fx_mod2_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_mod2 COMMAND fx_mod2_test)

# The MOD 1 unit: every kFx1Type's words and laws against nd-matrix-1's own
# stages at three host rates.
add_executable(fx_mod1_test tests/fx_mod1_test.cpp)
target_link_libraries(fx_mod1_test PRIVATE nordvst_nsmp)
target_include_directories(fx_mod1_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_mod1 COMMAND fx_mod1_test)

# The AMP SIM/EQ routines against nd-matrix-1's golden vectors, the cabinet and
# the unit against its own stages.
add_executable(fx_amp_test tests/fx_amp_test.cpp)
target_link_libraries(fx_amp_test PRIVATE nordvst_nsmp)
target_include_directories(fx_amp_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_amp COMMAND fx_amp_test)

add_executable(fx_delay_test tests/fx_delay_test.cpp)
target_link_libraries(fx_delay_test PRIVATE nordvst_nsmp)
target_include_directories(fx_delay_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_delay COMMAND fx_delay_test)

add_executable(fx_rate_match_test tests/fx_rate_match_test.cpp)
target_link_libraries(fx_rate_match_test PRIVATE nordvst_nsmp)
target_include_directories(fx_rate_match_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_rate_match COMMAND fx_rate_match_test)

add_executable(fx_comp_test tests/fx_comp_test.cpp)
target_link_libraries(fx_comp_test PRIVATE nordvst_nsmp)
target_include_directories(fx_comp_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_comp COMMAND fx_comp_test)

add_executable(fx_reverb_test tests/fx_reverb_test.cpp)
target_link_libraries(fx_reverb_test PRIVATE nordvst_nsmp)
target_include_directories(fx_reverb_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME fx_reverb COMMAND fx_reverb_test)

# SPRING in lanes against each SPRING alone, word for word (ticket 21).
add_executable(fx_reverb_lanes_test tests/fx_reverb_lanes_test.cpp)
target_link_libraries(fx_reverb_lanes_test PRIVATE nordvst_nsmp)
add_test(NAME fx_reverb_lanes COMMAND fx_reverb_lanes_test)

# GLOBAL on the layers' sum: block(sum), word for word, never sum(block per layer) (ticket 23).
add_executable(fx_rack_global_test tests/fx_rack_global_test.cpp)
target_link_libraries(fx_rack_global_test PRIVATE nordvst_nsmp)
add_test(NAME fx_rack_global COMMAND fx_rack_global_test)
# A layer on its own output leaves the GLOBAL bus (ticket 25).
add_executable(fx_rack_apart_test tests/fx_rack_apart_test.cpp)
target_link_libraries(fx_rack_apart_test PRIVATE nordvst_nsmp)
add_test(NAME fx_rack_apart COMMAND fx_rack_apart_test)

# The ANALOG strip stages (SUB OSC 0, LP24, amp ADR, gain de-zipper) against
# nd-matrix-1's own output word for word, and its goldens at its tolerances.
add_executable(synth_stages_test tests/synth_stages_test.cpp)
target_link_libraries(synth_stages_test PRIVATE nordvst_nsmp)
target_include_directories(synth_stages_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_stages COMMAND synth_stages_test)

# UNISON on the single-oscillator stages: their two-lane form against nd-matrix-1's Python models.
add_executable(synth_osc_unison_test tests/synth_osc_unison_test.cpp)
target_link_libraries(synth_osc_unison_test PRIVATE nordvst_nsmp)
target_include_directories(synth_osc_unison_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_osc_unison COMMAND synth_osc_unison_test)

# The ANALOG SHAPE and SHAPE SINE oscillator stages, likewise, and on eight lanes.
add_executable(synth_shapes_test tests/synth_shapes_test.cpp)
target_link_libraries(synth_shapes_test PRIVATE nordvst_nsmp)
target_include_directories(synth_shapes_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_shapes COMMAND synth_shapes_test)

# The ANALOG SYNC oscillator stages, their ratio table and the osc envelope's
# ENV AMT laws, likewise, and on eight lanes.
add_executable(synth_sync_test tests/synth_sync_test.cpp)
target_link_libraries(synth_sync_test PRIVATE nordvst_nsmp)
target_include_directories(synth_sync_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_sync COMMAND synth_sync_test)

# The SYNTH LFO (analog-port ticket 13): the firmware's routines word for word against the SHARC
# oracle, and RATE's words against the ARM's table in the image.
add_executable(synth_lfo_test tests/synth_lfo_test.cpp)
target_link_libraries(synth_lfo_test PRIVATE nordvst_nsmp)
target_include_directories(synth_lfo_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_lfo COMMAND synth_lfo_test ${CMAKE_CURRENT_SOURCE_DIR}/content/firmware/ns4_bank0_CODE.bin)
# The arpeggiator (analog-port ticket 14): source/synth/arp.h against the ARM firmware run on
# unicorn (tests/golden/synth_arp_oracle.h, tools/ndm1_arp_oracle.py); the rate table against the
# image.
add_executable(synth_arp_test tests/synth_arp_test.cpp)
target_link_libraries(synth_arp_test PRIVATE nordvst_nsmp)
target_include_directories(synth_arp_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
# What follows the Master Clock's position under a host's transport (patch-nav ticket 21).
add_executable(clock_sync_test tests/clock_sync_test.cpp)
target_link_libraries(clock_sync_test PRIVATE nordvst_nsmp)
target_include_directories(clock_sync_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME clock_sync COMMAND clock_sync_test)
add_test(NAME synth_arp COMMAND synth_arp_test ${CMAKE_CURRENT_SOURCE_DIR}/content/firmware/ns4_bank0_CODE.bin)

# The ANALOG unison stages (SUPER 0..4, MULTI) on the ARM's P words, likewise, on
# eight lanes, with a bench of each.
add_executable(synth_unison_test tests/synth_unison_test.cpp)
target_link_libraries(synth_unison_test PRIVATE nordvst_nsmp)
target_include_directories(synth_unison_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_unison COMMAND synth_unison_test)

# The WAVE bank and its 46 tables, read at run time from the user's OS image
# (content/firmware/ns4_bank0_CODE.bin, tools/ns4_os_extract.py; never committed):
# the boot table always, the image's tables when it is there, else skipped.
add_executable(synth_wave_test tests/synth_wave_test.cpp)
target_link_libraries(synth_wave_test PRIVATE nordvst_nsmp)
target_include_directories(synth_wave_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_wave
         COMMAND synth_wave_test ${CMAKE_CURRENT_SOURCE_DIR}/content/firmware/ns4_bank0_CODE.bin)

# The firmware FM oscillator (strip types 49..53): both stages, the band-table generator and the
# voice inputs against nd-matrix-1, on float and eight lanes, with a bench of each type.
add_executable(synth_fm_test tests/synth_fm_test.cpp)
target_link_libraries(synth_fm_test PRIVATE nordvst_nsmp)
target_include_directories(synth_fm_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_fm COMMAND synth_fm_test)

# The worker pool of the ANALOG voice groups, under stress (a start / stop race once hung).
add_executable(group_pool_test tests/group_pool_test.cpp)
target_include_directories(group_pool_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/source)
add_test(NAME group_pool COMMAND group_pool_test)
set_tests_properties(group_pool PROPERTIES TIMEOUT 120)

# The synth voice pool the layers share (analog-port ticket 19) against the ARM's own allocations,
# steals and scores (tools/ndm1_voice_pool_oracle.py), word for word.
add_executable(synth_voice_pool_test tests/synth_voice_pool_test.cpp)
target_include_directories(synth_voice_pool_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/source ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_voice_pool COMMAND synth_voice_pool_test)
set_tests_properties(synth_voice_pool PROPERTIES TIMEOUT 120)

# The arpeggiator note walk (UP, DOWN, UP/DOWN, RANDOM, ZIG ZAG, Poly) against the firmware routine
# (Stage 4 0xC01DC280 = Wave 2 0xC012936C) run in unicorn, step for step.
add_executable(arp_walk_test tests/arp_walk_test.cpp)
target_link_libraries(arp_walk_test PRIVATE nordvst_nsmp)
target_include_directories(arp_walk_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME arp_walk COMMAND arp_walk_test)

# PURE 6 and MISC 0..2, the PURE saw helper and the EMPIRICAL per-wave level / cutoff table
# against nd-matrix-1, on float and eight lanes, with a bench of each stage.
add_executable(synth_engine_test tests/synth_engine_test.cpp)
target_link_libraries(synth_engine_test PRIVATE nordvst_nsmp)
target_include_directories(synth_engine_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_engine COMMAND synth_engine_test)

# The six ANALOG filter types, their cutoff laws and the filter envelope, likewise.
add_executable(synth_filters_test tests/synth_filters_test.cpp)
target_link_libraries(synth_filters_test PRIVATE nordvst_nsmp)
target_include_directories(synth_filters_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_filters COMMAND synth_filters_test)

# The filter DRIVE (analog-port ticket 20): the block, the ladder's own gains and the ARM's records
# against the firmware run in nd-matrix-1's SHARC oracle (tools/ndm1_synth_drive_oracle.py).
add_executable(synth_drive_test tests/synth_drive_test.cpp)
target_link_libraries(synth_drive_test PRIVATE nordvst_nsmp)
target_include_directories(synth_drive_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_drive COMMAND synth_drive_test)

# PURE 0..5 and the noise stages on the UNISON level words (analog-port ticket 16) against the
# firmware run in nd-matrix-1's SHARC oracle (tools/ndm1_synth_pure_oracle.py).
add_executable(synth_pure_oracle_test tests/synth_pure_oracle_test.cpp)
target_link_libraries(synth_pure_oracle_test PRIVATE nordvst_nsmp)
target_include_directories(synth_pure_oracle_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME synth_pure_oracle COMMAND synth_pure_oracle_test)

# The ANALOG section: the stages around the 2F decimator, the 46-voice pool,
# and the worst-case bench whose figure is the port's performance budget.
add_executable(analog_section_test tests/analog_section_test.cpp)
target_link_libraries(analog_section_test PRIVATE nordvst_nsmp)
target_include_directories(analog_section_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
add_test(NAME analog_section COMMAND analog_section_test ${CMAKE_CURRENT_SOURCE_DIR}/content/firmware/ns4_bank0_CODE.bin)

# SYNTH UNISON in SAMPLES mode against the ARM's voices: keys, fine tune, gains, pitch words.
add_executable(sample_unison_test tests/sample_unison_test.cpp)
target_link_libraries(sample_unison_test PRIVATE nordvst_nsmp)
add_test(NAME sample_unison COMMAND sample_unison_test ${CMAKE_CURRENT_SOURCE_DIR}/content/samples)

# SAMPLES through the same voices at F (analog-port ticket 11): word for word against the stages
# by hand, on a built instrument always and on a library file when content/samples is there.
add_executable(samples_section_test tests/samples_section_test.cpp)
target_link_libraries(samples_section_test PRIVATE nordvst_nsmp)
add_test(NAME samples_section
         COMMAND samples_section_test
                 "${CMAKE_CURRENT_SOURCE_DIR}/content/samples/16 Violin Mellotron_M400 Sml Stereo 3.0.nsmp3")

# Listening tool, not a test: renders a phrase to WAV so the instrument can be
# heard. Properties are asserted above; whether it sounds right is not
# something a test can settle.
add_executable(nsmp_render tools/nsmp_render.cpp)
target_link_libraries(nsmp_render PRIVATE nordvst_nsmp)

# --- the plugin -------------------------------------------------------------
# JUCE arrives here and not before: the reader and player under source/nsmp are
# framework-free, which is what lets their tests run without a JUCE build.
#
# Licence: JUCE is dual-licensed, commercial or AGPLv3. Unlike tuple-vst, which
# had to take the commercial tier, this project is personal and never
# distributed, so AGPLv3 imposes nothing on it. Pinned to a tag, never a branch.
option(NORDVST_BUILD_PLUGIN "Fetch JUCE and build the plugin" ON)

if(NORDVST_BUILD_PLUGIN)
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG 9.0.6
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(JUCE)

    set(NORDVST_FORMATS VST3 Standalone)
    if(APPLE)
        list(APPEND NORDVST_FORMATS AU)   # Logic hosts Audio Units only
    endif()

    juce_add_plugin(NordVST
        PRODUCT_NAME "Nord VST"
        COMPANY_NAME "personal"
        PLUGIN_MANUFACTURER_CODE Nrdv
        PLUGIN_CODE Nvs1
        FORMATS ${NORDVST_FORMATS}
        IS_SYNTH TRUE
        NEEDS_MIDI_INPUT TRUE
        NEEDS_MIDI_OUTPUT FALSE
        IS_MIDI_EFFECT FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS FALSE
        COPY_PLUGIN_AFTER_BUILD FALSE
    )

    target_sources(NordVST PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
    )

    # The rack's images travel inside the plugin, so it has its panel wherever it
    # is installed. They are what `tools/emit_rack.py --install` puts in
    # content/rack/ (content/ is not in git); without them the editor looks for the
    # folder upwards from the executable, as a build in the tree finds it.
    file(GLOB NORDVST_RACK_FILES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/content/rack/*.png
         ${CMAKE_CURRENT_SOURCE_DIR}/content/rack/*.jpg)
    if(NORDVST_RACK_FILES)
        juce_add_binary_data(nordvst_rack_assets HEADER_NAME RackAssets.h NAMESPACE RackAssets
                             SOURCES ${NORDVST_RACK_FILES})
        target_link_libraries(NordVST PRIVATE nordvst_rack_assets)
        target_compile_definitions(NordVST PRIVATE NORDVST_RACK_EMBEDDED=1)
    endif()

    target_compile_definitions(NordVST PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_DISPLAY_SPLASH_SCREEN=0
    )
    # the repository's content, for a plugin copied out of the tree (VST3 folder): read where it is
    # the settings page's file in %APPDATA% (ticket 25): the plugin's alone, so that no test or tool reads the user's
    target_compile_definitions(NordVST PRIVATE
        NORDVST_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/content"
        NORDVST_USER_SETTINGS=1)

    target_link_libraries(NordVST
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags
    )
endif()

# --- what the panel's parameters mean to the engine -------------------------
# The bridge is framework-free on purpose: it takes numbers, not a parameter
# tree, so its test builds in a second and needs no JUCE, no content and no
# audio. What reads the tree is the processor, and that is checked end to end.
add_executable(panel_bridge_test tests/panel_bridge_test.cpp)
target_compile_features(panel_bridge_test PRIVATE cxx_std_20)
target_link_libraries(panel_bridge_test PRIVATE nordvst_nsmp)
add_test(NAME panel_bridge COMMAND panel_bridge_test)

# What each part of the panel does when pressed or dragged, against the generated table.
add_executable(panel_gesture_test tests/panel_gesture_test.cpp)
target_compile_features(panel_gesture_test PRIVATE cxx_std_20)
add_test(NAME panel_gesture COMMAND panel_gesture_test)

# --- the panel's parameters -------------------------------------------------
# The set a host sees is generated from the composed panel, so what can go
# wrong is the generator and the processor drifting — invisible until a
# parameter list turns up with a hole in it.
if(NORDVST_BUILD_PLUGIN)
    juce_add_console_app(panel_params_test PRODUCT_NAME "panel-params-test")
    target_sources(panel_params_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/panel_params_test.cpp
    )
    target_compile_definitions(panel_params_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(panel_params_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME panel_params COMMAND panel_params_test)
endif()

# --- the rack: what each part shows and does, and the editor drawn headless --
# RackGesture.h is framework-free and tested on its own; rack-render draws the
# real editor to a PNG, the way a person sees the panel.
add_executable(rack_gesture_test tests/rack_gesture_test.cpp)
target_link_libraries(rack_gesture_test PRIVATE nordvst_nsmp)
add_test(NAME rack_gesture COMMAND rack_gesture_test)
# The hover texts (HoverText.h): one for each part of RackLayout.h, and none for a part it has not.
add_executable(hover_text_test tests/hover_text_test.cpp)
target_link_libraries(hover_text_test PRIVATE nordvst_nsmp)
add_test(NAME hover_text COMMAND hover_text_test)
# PIANO SELECT's TYPE key (PianoTypes.h) against the Stage 4's ARM (tools/ndm1_piano_type_oracle.py).
add_executable(piano_type_test tests/piano_type_test.cpp)
target_link_libraries(piano_type_test PRIVATE nordvst_nsmp)
add_test(NAME piano_type COMMAND piano_type_test)
# The editor's loads run off the message thread through LatestJob: the newest request wins.
add_executable(latest_job_test tests/latest_job_test.cpp)
target_compile_features(latest_job_test PRIVATE cxx_std_20)
add_test(NAME latest_job COMMAND latest_job_test)
add_executable(menu_list_test tests/menu_list_test.cpp)
target_compile_features(menu_list_test PRIVATE cxx_std_20)
add_test(NAME menu_list COMMAND menu_list_test)
# The two displays as 128 x 64 dots: every page at every value, nothing cut or overprinted.
add_executable(oled_screen_test tests/oled_screen_test.cpp)
target_link_libraries(oled_screen_test PRIVATE nordvst_nsmp)
add_test(NAME oled_screen COMMAND oled_screen_test)
# The settings page (ticket 25): its values, the sostenuto pedal, its screens.
add_executable(settings_test tests/settings_test.cpp)
target_link_libraries(settings_test PRIVATE nordvst_nsmp)
add_test(NAME settings COMMAND settings_test)
# The times they print under an envelope are those it plays.
add_executable(env_times_test tests/env_times_test.cpp)
target_compile_features(env_times_test PRIVATE cxx_std_20)
target_include_directories(env_times_test PRIVATE source)
add_test(NAME env_times COMMAND env_times_test)

if(NORDVST_BUILD_PLUGIN)
    juce_add_console_app(nordvst_rack_render PRODUCT_NAME "rack-render")
    target_sources(nordvst_rack_render PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tools/rack_render.cpp
    )
    target_compile_definitions(nordvst_rack_render PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(nordvst_rack_render
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)

    # The editor's paint cost, on screen and headless (editor ticket 01): a tool, not a test.
    juce_add_console_app(nordvst_editor_bench PRODUCT_NAME "editor-bench")
    target_sources(nordvst_editor_bench PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tools/editor_bench.cpp
    )
    target_compile_definitions(nordvst_editor_bench PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(nordvst_editor_bench
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)

    if(WIN32)   # these three read the process through Win32
        # The plugin played for a long time as a host does (v1's criteria 6 to 8): a tool, not a test.
        juce_add_console_app(nordvst_host_soak PRODUCT_NAME "host-soak")
        target_sources(nordvst_host_soak PRIVATE
            source/plugin/PluginProcessor.cpp
            source/plugin/PluginEditor.cpp
            tools/host_soak.cpp
        )
        target_compile_definitions(nordvst_host_soak PUBLIC
            JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
            JucePlugin_Name="Nord VST")
        target_link_libraries(nordvst_host_soak
            PRIVATE nordvst_nsmp juce::juce_audio_utils
            PUBLIC juce::juce_recommended_config_flags)
        # the names of a crash's stack, the code left as optimised as the plugin's
        target_compile_options(nordvst_host_soak PRIVATE /Zi)
        target_link_options(nordvst_host_soak PRIVATE /DEBUG /OPT:REF /OPT:ICF)

        # How long a player waits (v1's criterion 2): a tool, not a test.
        juce_add_console_app(nordvst_wait_bench PRODUCT_NAME "wait-bench")
        target_sources(nordvst_wait_bench PRIVATE
            source/plugin/PluginProcessor.cpp
            source/plugin/PluginEditor.cpp
            tools/wait_bench.cpp
        )
        target_compile_definitions(nordvst_wait_bench PUBLIC
            JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
            JUCE_PLUGINHOST_VST3=1 JucePlugin_Name="Nord VST")
        target_link_libraries(nordvst_wait_bench
            PRIVATE nordvst_nsmp juce::juce_audio_utils dbghelp psapi winmm
            PUBLIC juce::juce_recommended_config_flags)
        if(NORDVST_RACK_FILES)   # the images decoded from memory, as in the plugin
            target_link_libraries(nordvst_wait_bench PRIVATE nordvst_rack_assets)
            target_compile_definitions(nordvst_wait_bench PRIVATE NORDVST_RACK_EMBEDDED=1)
        endif()
        target_compile_options(nordvst_wait_bench PRIVATE /Zi)
        target_link_options(nordvst_wait_bench PRIVATE /DEBUG /OPT:REF /OPT:ICF)

        # What each program costs to play (v1's criterion 6): a tool, not a test.
        juce_add_console_app(nordvst_cpu_bench PRODUCT_NAME "cpu-bench")
        target_sources(nordvst_cpu_bench PRIVATE
            source/plugin/PluginProcessor.cpp
            source/plugin/PluginEditor.cpp
            tools/cpu_bench.cpp
        )
        target_compile_definitions(nordvst_cpu_bench PUBLIC
            JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
            JucePlugin_Name="Nord VST")
        target_link_libraries(nordvst_cpu_bench
            PRIVATE nordvst_nsmp juce::juce_audio_utils dbghelp winmm
            PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)   # as the plugin is
        target_compile_options(nordvst_cpu_bench PRIVATE /Zi)
        target_link_options(nordvst_cpu_bench PRIVATE /DEBUG /OPT:REF /OPT:ICF)
    endif()

    # Every factory program, piano and sample played key by key (v1's criterion 4): a tool, not a test.
    juce_add_console_app(nordvst_program_sweep PRODUCT_NAME "program-sweep")
    target_sources(nordvst_program_sweep PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tools/program_sweep.cpp
    )
    target_compile_definitions(nordvst_program_sweep PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(nordvst_program_sweep
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
endif()

# --- what a plugin publishes ------------------------------------------------
# The measurement tickets 08 and 10 are waiting on, and the first piece of
# hosting: JUCE's own VST3 host loads a plugin, asks it for its parameters and
# shuts it down. Needs no DAW and writes nothing.
if(NORDVST_BUILD_PLUGIN)
    juce_add_console_app(nordvst_plugin_scan PRODUCT_NAME "plugin-scan")
    target_sources(nordvst_plugin_scan PRIVATE tools/plugin_scan.cpp)
    target_compile_definitions(nordvst_plugin_scan PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JUCE_PLUGINHOST_VST3=1)
    target_link_libraries(nordvst_plugin_scan
        PRIVATE juce::juce_audio_processors juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
endif()

# --- a program is a file ----------------------------------------------------
# Ticket 14. Writes, so it writes to a temporary directory of its own and never
# touches the store beside the content.
if(NORDVST_BUILD_PLUGIN)
    juce_add_console_app(program_store_test PRODUCT_NAME "program-store-test")
    target_sources(program_store_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/program_store_test.cpp
    )
    target_compile_definitions(program_store_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(program_store_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME program_store COMMAND program_store_test)

    # PIANO A and B (two-pianos tickets 02, 03): a piano each, and a state from when there was one
    # sounds as it did.
    juce_add_console_app(two_pianos_test PRODUCT_NAME "two-pianos-test")
    target_sources(two_pianos_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/two_pianos_test.cpp
    )
    target_compile_definitions(two_pianos_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(two_pianos_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME two_pianos COMMAND two_pianos_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden)

    # PANIC, SUSTPED, PSTICK, LAYER EFFECTS ON and TRANSPOSE, as a played project hears them.
    juce_add_console_app(performance_test PRODUCT_NAME "performance-test")
    target_sources(performance_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/performance_test.cpp
    )
    target_compile_definitions(performance_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(performance_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME performance COMMAND performance_test)

    # The host's bypass: silent, its MIDI still followed on every layer. Needs content/piano and content/samples.
    juce_add_console_app(host_bypass_test PRODUCT_NAME "host-bypass-test")
    target_sources(host_bypass_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/host_bypass_test.cpp
    )
    target_compile_definitions(host_bypass_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(host_bypass_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME host_bypass COMMAND host_bypass_test)

    # GLOBAL by the rack's clicks, heard on every layer. Needs content/piano and content/samples.
    juce_add_console_app(fx_global_test PRODUCT_NAME "fx-global-test")
    target_sources(fx_global_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/fx_global_test.cpp
    )
    target_compile_definitions(fx_global_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(fx_global_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME fx_global COMMAND fx_global_test)

    # MASTER LEVEL after the sum, and its glide. Needs content/piano and content/samples.
    juce_add_console_app(master_level_test PRODUCT_NAME "master-level-test")
    target_sources(master_level_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/master_level_test.cpp
    )
    target_compile_definitions(master_level_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(master_level_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME master_level COMMAND master_level_test)

    # The settings page in the plugin (ticket 25): channels, pedals, outputs, what is kept where.
    # Needs content/piano and content/samples.
    juce_add_console_app(settings_audio_test PRODUCT_NAME "settings-audio-test")
    target_sources(settings_audio_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/settings_audio_test.cpp
    )
    target_compile_definitions(settings_audio_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(settings_audio_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME settings_audio COMMAND settings_audio_test)

    # The settings page clicked in the real editor, headless (ticket 25).
    juce_add_console_app(settings_editor_test PRODUCT_NAME "settings-editor-test")
    target_sources(settings_editor_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/settings_editor_test.cpp
    )
    target_compile_definitions(settings_editor_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(settings_editor_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME settings_editor COMMAND settings_editor_test)

    # The editor's program steps (BANK, PAGE, LIST) load through openLater, off the message thread:
    # the real editor, clicked headless; skipped without the factory programs.
    juce_add_console_app(editor_steps_test PRODUCT_NAME "editor-steps-test")
    target_sources(editor_steps_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/editor_steps_test.cpp
    )
    target_compile_definitions(editor_steps_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(editor_steps_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    # main has some twenty windows on its frame: the default 1 MB stack ran out
    if(MSVC)
        target_link_options(editor_steps_test PRIVATE /STACK:8388608)
    elseif(APPLE)
        target_link_options(editor_steps_test PRIVATE -Wl,-stack_size,0x800000)
    endif()
    add_test(NAME editor_steps COMMAND editor_steps_test)

    # The browser window (patch-nav ticket 05): the programs' bank grid, its names fitting their
    # cells at the rack's 1x scale, a click loading, the tabs, a patch dropped while it is open.
    juce_add_console_app(browser_test PRODUCT_NAME "browser-test")
    target_sources(browser_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/browser_test.cpp
    )
    target_compile_definitions(browser_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(browser_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME browser COMMAND browser_test)

    # The browser's favourites (post-v1 ticket 09): their file, shared by every instance.
    juce_add_console_app(favourites_test PRODUCT_NAME "favourites-test")
    target_sources(favourites_test PRIVATE tests/favourites_test.cpp)
    target_compile_definitions(favourites_test PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    target_link_libraries(favourites_test
        PRIVATE juce::juce_core
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME favourites COMMAND favourites_test)

    # The programs' heads, read once a process and off the message thread: a file added, changed or
    # deleted seen, the display and BROWSE right before the read ends, a window closed in mid-read.
    juce_add_console_app(patch_scan_test PRODUCT_NAME "patch-scan-test")
    target_sources(patch_scan_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/patch_scan_test.cpp
    )
    target_compile_definitions(patch_scan_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(patch_scan_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME patch_scan COMMAND patch_scan_test)

    # Opening a Stage 4 section preset (patch-nav ticket 06) changes the focused layer alone: every
    # parameter and Morph compared before and after; skipped without the factory presets.
    juce_add_console_app(stage_preset_test PRODUCT_NAME "stage-preset-test")
    target_sources(stage_preset_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/stage_preset_test.cpp
    )
    target_compile_definitions(stage_preset_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(stage_preset_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME stage_preset COMMAND stage_preset_test ${CMAKE_CURRENT_SOURCE_DIR}/content)

    # Opening a Stage 4 program (analog-port ticket 15): every factory program in content/ns4p
    # loads, names its wave and VIBRATO as the firmware does, and sounds; skipped without them.
    juce_add_console_app(stage_import_test PRODUCT_NAME "stage-import-test")
    target_sources(stage_import_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/stage_import_test.cpp
    )
    target_compile_definitions(stage_import_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(stage_import_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    # ~10 min in one run, so in parts, side by side under ctest -j. Labelled slow: -LE slow leaves
    # them out of a quick run.
    foreach(part 0 1 2 3)
        add_test(NAME stage_import_${part}
                 COMMAND stage_import_test ${CMAKE_CURRENT_SOURCE_DIR}/content/ns4p
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/ns4p_import.tsv
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/ns4p_import_fx.tsv
                         ${part} 4)
        set_tests_properties(stage_import_${part} PROPERTIES LABELS slow)
    endforeach()
endif()

# --- a control changes the sound --------------------------------------------
# The host's own seam: set a parameter, send MIDI, render, measure. Needs
# content/samples, like nsmp_golden.
if(NORDVST_BUILD_PLUGIN)
    juce_add_console_app(panel_audio_test PRODUCT_NAME "panel-audio-test")
    target_sources(panel_audio_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/panel_audio_test.cpp
    )
    target_compile_definitions(panel_audio_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(panel_audio_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME panel_audio COMMAND panel_audio_test)

    # The Master Clock (patch-nav ticket 21): the host's tempo or the program's, and what follows it.
    juce_add_console_app(master_clock_test PRODUCT_NAME "master-clock-test")
    target_sources(master_clock_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/master_clock_test.cpp
    )
    target_compile_definitions(master_clock_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(master_clock_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME master_clock COMMAND master_clock_test)

    # The editor's loads decode on a worker (openLater): a piano's open holds the message thread
    # for a small part of a cold load. Needs content/piano.
    juce_add_console_app(open_later_test PRODUCT_NAME "open-later-test")
    target_sources(open_later_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/open_later_test.cpp
    )
    target_compile_definitions(open_later_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(open_later_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME open_later COMMAND open_later_test)
    set_tests_properties(open_later PROPERTIES RUN_SERIAL TRUE)   # its verdict compares load times

    # The editor repaints only what moved (frameChanges): every parameter's move draws inside the
    # region named for it. Needs content/rack.
    juce_add_console_app(editor_repaint_test PRODUCT_NAME "editor-repaint-test")
    target_sources(editor_repaint_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/editor_repaint_test.cpp
    )
    target_compile_definitions(editor_repaint_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(editor_repaint_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME editor_repaint COMMAND editor_repaint_test)
    set_tests_properties(editor_repaint PROPERTIES RUN_SERIAL TRUE)   # it waits a second for a blink

    # The hover text in the window (HoverTip.h): off its part and inside the window at every size, away
    # at a press. Needs content/rack.
    juce_add_console_app(hover_tip_test PRODUCT_NAME "hover-tip-test")
    target_sources(hover_tip_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/hover_tip_test.cpp
    )
    target_compile_definitions(hover_tip_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(hover_tip_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME hover_tip COMMAND hover_tip_test)

    # PIANO SELECT (PianoTypes.h): the arrow is the loaded piano's type, the key and the arrows load one.
    # Needs content/rack and content/piano.
    juce_add_console_app(piano_select_test PRODUCT_NAME "piano-select-test")
    target_sources(piano_select_test PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tests/piano_select_test.cpp
    )
    target_compile_definitions(piano_select_test PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1 JUCE_MODAL_LOOPS_PERMITTED=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(piano_select_test
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)
    add_test(NAME piano_select COMMAND piano_select_test)

    # The panel audit (tools/panel_sweep.cpp): does each parameter move the sound. A tool, not a test.
    juce_add_console_app(panel_sweep PRODUCT_NAME "panel-sweep")
    target_sources(panel_sweep PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tools/panel_sweep.cpp
    )
    target_compile_definitions(panel_sweep PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(panel_sweep
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)

    # Listening renders of ticket 12 (tools/render_ticket12.cpp): a tool, not a test, not shipped.
    # cmake --build build --target render_ticket12, then run it with renders/ticket12 as argument.
    juce_add_console_app(render_ticket12 PRODUCT_NAME "render-ticket12")
    target_sources(render_ticket12 PRIVATE
        source/plugin/PluginProcessor.cpp
        source/plugin/PluginEditor.cpp
        tools/render_ticket12.cpp
    )
    target_compile_definitions(render_ticket12 PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
        JucePlugin_Name="Nord VST")
    target_link_libraries(render_ticket12
        PRIVATE nordvst_nsmp juce::juce_audio_utils
        PUBLIC juce::juce_recommended_config_flags)

    if(WIN32)   # reads the process through Win32
        # RAM of the section and the plugin, measured (tools/memory_report.cpp): a tool, not a test.
        juce_add_console_app(memory_report PRODUCT_NAME "memory-report")
        target_sources(memory_report PRIVATE
            source/plugin/PluginProcessor.cpp
            source/plugin/PluginEditor.cpp
            tools/memory_report.cpp
        )
        target_compile_definitions(memory_report PUBLIC
            JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1
            JucePlugin_Name="Nord VST")
        target_link_libraries(memory_report
            PRIVATE nordvst_nsmp juce::juce_audio_utils psapi
            PUBLIC juce::juce_recommended_config_flags)
    endif()
endif()

# --- the panel, drawn headless ----------------------------------------------
# The plugin's own painter, into a PNG, so tools/painter_check.py can put it
# beside the mockup. "One table, three consumers" is a claim about the data;
# two painters reading one row can still disagree about what it means, and a
# centre read as a top-left would put every cap half its width out with nothing
# in the build to say so.
if(NORDVST_BUILD_PLUGIN)
    juce_add_console_app(nordvst_panel_render PRODUCT_NAME "panel-render")
    target_sources(nordvst_panel_render PRIVATE
        source/plugin/PanelPainter.cpp
        tools/panel_render.cpp
    )
    target_compile_definitions(nordvst_panel_render PUBLIC
        JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_STANDALONE_APPLICATION=1)
    target_link_libraries(nordvst_panel_render
        PRIVATE juce::juce_graphics
        PUBLIC juce::juce_recommended_config_flags)
endif()

# --- the hand-drawn control vocabulary is gone ------------------------------
# `ui-mockup/Source/UI` held a second set of controls, drawn rather than
# rendered, built here as its own target so its errors would surface before any
# of it was wired into the plugin. None of it ever was: the panel is composed
# from `panel_openings.json` and painted by `source/plugin/PanelPainter.cpp`,
# which blits the rendered sprites and falls back to its own flat drawing. Two
# vocabularies is one more than a panel can have, and the unused one had begun
# to be quoted in documents as though it described this panel.
#
# Removed 2026-08-19. `ui-mockup/lookdev/` stays: it carries the Arturia
# reference frames, the look-dev evidence images and `knob-lookdev.blend`, which
# `.gitignore` names as what the discarded knob frames regenerate from. Git has
# the vocabulary itself if it is ever wanted back.
