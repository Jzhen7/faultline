cmake_minimum_required(VERSION 3.20)
project(faultline CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
# No -DNDEBUG: internal assertions stay on in every build, including fuzzing.
set(CMAKE_CXX_FLAGS_RELEASE "-O2")
option(FAULTLINE_SANITIZE "Address and undefined-behaviour sanitizers" OFF)
add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
if(FAULTLINE_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -g)
  add_link_options(-fsanitize=address,undefined)
elseif(WIN32)
  add_link_options(-static)
endif()
find_package(Threads REQUIRED)
enable_testing()

set(CORE src/raft/rng.cpp src/raft/raft.cpp src/kv/kv.cpp src/node/node.cpp
         src/storage/disk.cpp src/storage/storage.cpp
         src/checker/invariants.cpp src/checker/linearizability.cpp
         src/sim/run_spec.cpp src/sim/sim.cpp src/sim/shrink.cpp)
add_library(faultline_core STATIC ${CORE})
target_include_directories(faultline_core PUBLIC src)

if(EMSCRIPTEN)
  add_executable(faultline_wasm src/wasm/api.cpp)
  target_link_libraries(faultline_wasm PRIVATE faultline_core)
  set_target_properties(faultline_wasm PROPERTIES OUTPUT_NAME faultline SUFFIX .mjs)
  target_link_options(faultline_wasm PRIVATE --no-entry -sMODULARIZE -sEXPORT_ES6
    -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH -sFILESYSTEM=0
    -sEXPORTED_RUNTIME_METHODS=ccall)
  return()
endif()

add_executable(faultline-sim src/sim/main.cpp)
target_link_libraries(faultline-sim PRIVATE faultline_core Threads::Threads)

foreach(t raft kv storage node checker sim)
  add_executable(test_${t} tests/test_${t}.cpp)
  target_link_libraries(test_${t} PRIVATE faultline_core)
  add_test(NAME ${t} COMMAND test_${t})
endforeach()

# Deliberate bugs. Each is compiled into its own copy of the core, never into the real one.
# The number is a seed at or just before the first one that catches the bug.
foreach(pair ACK_BEFORE_SYNC:11 FORGET_VOTE:264 COMMIT_OLD_TERM:91 STALE_READ:1319 NO_DEDUP:0
        TRUNCATE_CORRUPT:63 SNAPSHOT_NO_SESSIONS:13)
  string(REPLACE ":" ";" pair ${pair})
  list(GET pair 0 bug)
  list(GET pair 1 seed)
  add_library(core_${bug} STATIC ${CORE})
  target_include_directories(core_${bug} PUBLIC src)
  target_compile_definitions(core_${bug} PUBLIC FAULTLINE_BUG_${bug})
  add_executable(faultline-sim-${bug} EXCLUDE_FROM_ALL src/sim/main.cpp)
  target_link_libraries(faultline-sim-${bug} PRIVATE core_${bug} Threads::Threads)
  add_executable(test_bug_${bug} tests/test_bug.cpp)
  target_link_libraries(test_bug_${bug} PRIVATE core_${bug})
  add_test(NAME catches_${bug} COMMAND test_bug_${bug} ${seed})
endforeach()
