cmake_minimum_required(VERSION 3.22)
project(BranchLore VERSION 0.1.0 LANGUAGES CXX)
set(CMAKE_CXX_EXTENSIONS OFF)
include(cmake/Dependencies.cmake)

add_executable(repomem
  src/cli/main.cpp
  src/mcp/server.cpp
  src/core/context.cpp
  src/core/refresh.cpp
  src/memory/facts.cpp
  src/memory/decisions.cpp
  src/memory/contrast.cpp
  src/memory/delta.cpp
  src/memory/changes.cpp
  src/memory/report.cpp
  src/adapters/reports.cpp
  src/core/snapshot.cpp
  src/adapters/git.cpp
  src/adapters/sqlite.cpp
  src/adapters/embeddings.cpp)
include(cmake/Structure.cmake)
target_compile_features(repomem PRIVATE cxx_std_20)
target_include_directories(repomem PRIVATE src)
target_link_libraries(repomem PRIVATE SQLite3::SQLite3 Boost::json OpenSSL::Crypto
  Threads::Threads libgit2::libgit2package)
if(BRANCHLORE_LLAMA)
  target_link_libraries(repomem PRIVATE llama)
  target_compile_definitions(repomem PRIVATE BRANCHLORE_LLAMA=1 BRANCHLORE_GPU_LAYERS=${BRANCHLORE_GPU_LAYERS})
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(repomem PRIVATE -Wall -Wextra -Wpedantic)
endif()
# Make the Linux/macOS binary runnable without a manual LD_LIBRARY_PATH.
set(_repomem_rpath "")
foreach(_prefix IN LISTS CMAKE_PREFIX_PATH)
  if(EXISTS "${_prefix}/lib")
    list(APPEND _repomem_rpath "${_prefix}/lib")
  endif()
endforeach()
if(DEFINED TREE_SITTER_LIBRARY_DIRS)
  list(APPEND _repomem_rpath ${TREE_SITTER_LIBRARY_DIRS})
endif()
if(_repomem_rpath)
  list(REMOVE_DUPLICATES _repomem_rpath)
  set_target_properties(repomem PROPERTIES
    BUILD_RPATH "${_repomem_rpath}"
    INSTALL_RPATH "${_repomem_rpath}"
    BUILD_RPATH_USE_ORIGIN TRUE)
endif()

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
  add_test(NAME first_slice COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/first_slice.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME memory COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/memory.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME structure COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/structure.py" $<TARGET_FILE:repomem>)
  add_test(NAME evaluation COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/evaluation.py")
  add_test(NAME changes COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/changes.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME change_aware COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/eval/change_aware.py" --exe $<TARGET_FILE:repomem>
    --allow-missing-parser)
  add_test(NAME roadmap COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/roadmap.py" $<TARGET_FILE:repomem> -v)
  set_tests_properties(first_slice memory structure evaluation changes change_aware roadmap PROPERTIES TIMEOUT 60)
  find_program(NODE_EXECUTABLE node)
  if(NODE_EXECUTABLE)
    add_test(NAME node_client COMMAND "${NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/client.mjs" $<TARGET_FILE:repomem>)
    set_tests_properties(node_client PROPERTIES TIMEOUT 40)
  endif()
endif()
