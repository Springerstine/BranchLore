cmake_minimum_required(VERSION 3.22)
project(BranchLore VERSION 0.1.0 LANGUAGES CXX)
set(CMAKE_CXX_EXTENSIONS OFF)
include(cmake/Dependencies.cmake)

add_executable(repomem
  src/adapters/posix.cpp
  src/cli/main.cpp
  src/mcp/server.cpp
  src/core/contract.cpp
  src/core/context.cpp
  src/core/code_map.cpp
  src/core/fuzzy.cpp
  src/core/markdown.cpp
  src/core/slice.cpp
  src/core/related.cpp
  src/core/rank.cpp
  src/core/task_context.cpp
  src/core/boundary.cpp
  src/core/impact.cpp
  src/core/call_graph.cpp
  src/core/select.cpp
  src/core/refresh.cpp
  src/core/setup.cpp
  src/memory/facts.cpp
  src/memory/decisions.cpp
  src/memory/contrast.cpp
  src/memory/delta.cpp
  src/memory/changes.cpp
  src/memory/report.cpp
  src/memory/records.cpp
  src/memory/stats.cpp
  src/adapters/reports.cpp
  src/core/snapshot.cpp
  src/adapters/git.cpp
  src/adapters/branch.cpp
  src/adapters/outline.cpp
  src/adapters/rust_ts_extract.cpp
  src/adapters/sqlite.cpp
  src/adapters/embeddings.cpp)
include(cmake/Structure.cmake)
set_source_files_properties(src/adapters/structure.cpp PROPERTIES COMPILE_DEFINITIONS "parsed_outline=parsed_outline_structure")
# A stored pass is honoured only by the exact source that decides which content is eligible.
set(_rule_sources "${PROJECT_SOURCE_DIR}/src/core/snapshot.cpp" "${PROJECT_SOURCE_DIR}/src/core/project.hpp")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_rule_sources})
set(_rules "")
foreach(_source IN LISTS _rule_sources)
  file(SHA256 "${_source}" _digest)
  string(APPEND _rules "${_digest}")
endforeach()
string(SHA256 _rules "${_rules}")
# A header, not a definition, so a rule edit recompiles one file instead of the whole target.
file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/generated/content_rules.hpp"
  CONTENT "#define BRANCHLORE_CONTENT_RULES \"${_rules}\"\n")
target_include_directories(repomem PRIVATE "${PROJECT_BINARY_DIR}/generated")
target_compile_features(repomem PRIVATE cxx_std_20)
target_include_directories(repomem PRIVATE src)
target_link_libraries(repomem PRIVATE SQLite3::SQLite3 Boost::json OpenSSL::Crypto
  Threads::Threads libgit2::libgit2package)
if(APPLE)
  target_link_libraries(repomem PRIVATE iconv)
endif()
if(BRANCHLORE_LLAMA)
  target_link_libraries(repomem PRIVATE llama)
  target_compile_definitions(repomem PRIVATE BRANCHLORE_LLAMA=1 BRANCHLORE_GPU_LAYERS=${BRANCHLORE_GPU_LAYERS})
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(repomem PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(MSVC)
  target_compile_options(repomem PRIVATE /utf-8 /W3)
  target_compile_definitions(repomem PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()
if(WIN32)
  target_link_libraries(repomem PRIVATE advapi32 shell32)
  target_sources(repomem PRIVATE src/cli/windows.manifest)
endif()
# Build-tree binaries may use absolute library directories. Installed binaries
# may use only $ORIGIN-relative entries. Empty or relative build entries are rejected.
set(_repomem_build_rpath "")
foreach(_prefix IN LISTS CMAKE_PREFIX_PATH)
  if(EXISTS "${_prefix}/lib")
    list(APPEND _repomem_build_rpath "${_prefix}/lib")
  endif()
endforeach()
if(DEFINED TREE_SITTER_LIBRARY_DIRS)
  list(APPEND _repomem_build_rpath ${TREE_SITTER_LIBRARY_DIRS})
endif()
set(_repomem_checked "")
foreach(_entry IN LISTS _repomem_build_rpath)
  if(_entry STREQUAL "")
    continue()
  endif()
  if(NOT IS_ABSOLUTE "${_entry}")
    message(FATAL_ERROR "BUILD_RPATH entry must be a non-empty absolute path: '${_entry}'")
  endif()
  list(APPEND _repomem_checked "${_entry}")
endforeach()
option(BRANCHLORE_BUNDLE "Link with only the installed runtime path, so the build directory does not matter" OFF)
if(BRANCHLORE_BUNDLE)
  set(_repomem_checked "\$ORIGIN" "\$ORIGIN/../lib")
endif()
# CMake list expansion can leave a trailing separator; reject that empty entry.
# Windows loads DLLs from the executable directory, so it has no RPATH.
if(NOT WIN32)
  string(REPLACE ";" ":" _repomem_build_rpath_text "${_repomem_checked}")
  if(_repomem_build_rpath_text MATCHES "(^|:)$" OR _repomem_build_rpath_text MATCHES "::")
    message(FATAL_ERROR "BUILD_RPATH contains an empty entry: '${_repomem_build_rpath_text}'")
  endif()
  # Keep the dollar escaped so CMake does not treat ORIGIN as a variable.
  set(_repomem_install_rpath "\$ORIGIN:\$ORIGIN/../lib")
  if(_repomem_install_rpath STREQUAL "" OR _repomem_install_rpath MATCHES "(^|:)$" OR _repomem_install_rpath MATCHES "::")
    message(FATAL_ERROR "INSTALL_RPATH contains an empty entry")
  endif()
endif()
if(APPLE)
  # A Mach-O program has one load command for each directory, which CMake writes and edits correctly itself.
  set_target_properties(repomem PROPERTIES
    BUILD_RPATH "${_repomem_checked}"
    INSTALL_RPATH "@loader_path;@loader_path/../lib"
    BUILD_WITH_INSTALL_RPATH ${BRANCHLORE_BUNDLE}
    INSTALL_RPATH_USE_LINK_PATH FALSE)
elseif(_repomem_checked AND NOT WIN32)
  list(REMOVE_DUPLICATES _repomem_checked)
  string(REPLACE ";" ":" _repomem_build_rpath_text "${_repomem_checked}")
  # CMake appends a trailing colon to BUILD_RPATH, which is an empty entry.
  # Link the build-tree path explicitly and keep install RPATH on the target.
  set_target_properties(repomem PROPERTIES
    SKIP_BUILD_RPATH TRUE
    INSTALL_RPATH ""
    BUILD_WITH_INSTALL_RPATH FALSE
    INSTALL_RPATH_USE_LINK_PATH FALSE
    BUILD_RPATH_USE_ORIGIN FALSE)
  target_link_options(repomem PRIVATE "-Wl,-rpath,${_repomem_build_rpath_text}")
endif()
include(GNUInstallDirs)
install(TARGETS repomem RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(NOT APPLE AND NOT WIN32)
  install(CODE "
  file(RPATH_SET
    FILE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/repomem\"
    NEW_RPATH \"${_repomem_install_rpath}\")
")
endif()
if(WIN32)
  add_custom_command(TARGET repomem POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:repomem> $<TARGET_FILE_DIR:repomem>
    COMMAND_EXPAND_LISTS)
endif()

include(CTest)
if(BUILD_TESTING)
  find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
  add_executable(snapshot_test tests/snapshot.cpp src/core/snapshot.cpp src/adapters/git.cpp src/adapters/posix.cpp)
  target_compile_features(snapshot_test PRIVATE cxx_std_20)
  target_include_directories(snapshot_test PRIVATE src "${PROJECT_BINARY_DIR}/generated")
  target_link_libraries(snapshot_test PRIVATE SQLite3::SQLite3 Boost::json OpenSSL::Crypto libgit2::libgit2package)
  if(APPLE)
    target_link_libraries(snapshot_test PRIVATE iconv)
  endif()
  if(MSVC)
    target_compile_options(snapshot_test PRIVATE /utf-8 /W3)
    target_compile_definitions(snapshot_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  endif()
  if(WIN32)
    target_link_libraries(snapshot_test PRIVATE advapi32)
    target_sources(snapshot_test PRIVATE src/cli/windows.manifest)
    add_custom_command(TARGET snapshot_test POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:snapshot_test> $<TARGET_FILE_DIR:snapshot_test>
      COMMAND_EXPAND_LISTS)
  endif()
  if(_repomem_checked AND NOT APPLE AND NOT WIN32)
    set_target_properties(snapshot_test PROPERTIES SKIP_BUILD_RPATH TRUE)
    target_link_options(snapshot_test PRIVATE "-Wl,-rpath,${_repomem_build_rpath_text}")
  endif()
  add_test(NAME snapshot COMMAND snapshot_test)
  add_executable(fuzzy_test tests/fuzzy.cpp src/core/fuzzy.cpp src/adapters/outline.cpp src/adapters/rust_ts_extract.cpp src/core/snapshot.cpp
    src/adapters/git.cpp src/adapters/posix.cpp)
  target_compile_features(fuzzy_test PRIVATE cxx_std_20)
  target_include_directories(fuzzy_test PRIVATE src "${PROJECT_BINARY_DIR}/generated")
  target_link_libraries(fuzzy_test PRIVATE SQLite3::SQLite3 Boost::json OpenSSL::Crypto libgit2::libgit2package)
  add_executable(markdown_test tests/markdown.cpp src/core/markdown.cpp src/adapters/outline.cpp src/adapters/rust_ts_extract.cpp src/core/snapshot.cpp
    src/adapters/git.cpp src/adapters/posix.cpp)
  target_compile_features(markdown_test PRIVATE cxx_std_20)
  target_include_directories(markdown_test PRIVATE src "${PROJECT_BINARY_DIR}/generated")
  target_link_libraries(markdown_test PRIVATE SQLite3::SQLite3 Boost::json OpenSSL::Crypto libgit2::libgit2package)
  if(APPLE)
    target_link_libraries(fuzzy_test PRIVATE iconv)
    target_link_libraries(markdown_test PRIVATE iconv)
  endif()
  add_executable(rank_test tests/rank.cpp src/core/rank.cpp src/core/fuzzy.cpp src/adapters/outline.cpp src/adapters/rust_ts_extract.cpp
    src/core/snapshot.cpp src/adapters/git.cpp src/adapters/posix.cpp)
  target_compile_features(rank_test PRIVATE cxx_std_20)
  target_include_directories(rank_test PRIVATE src "${PROJECT_BINARY_DIR}/generated")
  target_link_libraries(rank_test PRIVATE SQLite3::SQLite3 Boost::json OpenSSL::Crypto libgit2::libgit2package)
  add_test(NAME fuzzy COMMAND fuzzy_test)
  add_test(NAME markdown COMMAND markdown_test)
  add_test(NAME rank COMMAND rank_test)
  add_executable(setup_test tests/setup_test.cpp src/core/setup.cpp src/adapters/posix.cpp)
  target_compile_features(setup_test PRIVATE cxx_std_20)
  target_include_directories(setup_test PRIVATE src)
  target_link_libraries(setup_test PRIVATE Boost::json OpenSSL::Crypto)
  if(MSVC)
    target_compile_options(setup_test PRIVATE /utf-8 /W3)
    target_compile_definitions(setup_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  endif()
  if(WIN32)
    target_link_libraries(setup_test PRIVATE advapi32)
  endif()
  add_test(NAME setup_native COMMAND setup_test)
  add_test(NAME setup COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/setup_test.py" $<TARGET_FILE:repomem> -v)
  if(archives AND TARGET PkgConfig::TREE_SITTER)
    add_executable(parser_memory_test tests/parser_memory.cpp)
    target_compile_features(parser_memory_test PRIVATE cxx_std_20)
    target_include_directories(parser_memory_test PRIVATE src)
    target_link_libraries(parser_memory_test PRIVATE ${archives} PkgConfig::TREE_SITTER)
    if(_repomem_checked AND NOT APPLE AND NOT WIN32)
      set_target_properties(parser_memory_test PROPERTIES SKIP_BUILD_RPATH TRUE)
      target_link_options(parser_memory_test PRIVATE "-Wl,-rpath,${_repomem_build_rpath_text}")
    endif()
    add_test(NAME parser_memory COMMAND parser_memory_test)
    set_tests_properties(parser_memory PROPERTIES TIMEOUT 60)
  endif()
  add_test(NAME first_slice COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/first_slice.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME content_checks COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/content_checks.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME secret_filter COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/secret_filter.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME memory COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/memory.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME structure COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/structure.py" $<TARGET_FILE:repomem>)
  # Each needs only the program and the helpers in support.py.
  foreach(_name IN ITEMS contract slice since records impact stats options fuzzy_markdown task_context outline_rust_ts cloud_mcp call_graph token_use safe_config search_paging)
    add_test(NAME ${_name} COMMAND Python3::Interpreter -B
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/${_name}.py" $<TARGET_FILE:repomem> -v)
    set_tests_properties(${_name} PROPERTIES TIMEOUT 120)
  endforeach()
  if(archives AND TARGET PkgConfig::TREE_SITTER)
    set_tests_properties(outline_rust_ts PROPERTIES ENVIRONMENT "BRANCHLORE_EXPECT_GRAMMARS=1")
  endif()
  add_test(NAME grammars COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/grammars.py")
  # The options suite sends every slice and impact call again for each file. A busy
  # machine can take more than the 120 second limit used elsewhere. Under parallel
  # ctest this suite has taken about 300 seconds.
  set_tests_properties(options PROPERTIES TIMEOUT 480)
  # stats sends 60 MCP calls in one session. Under parallel ctest that can pass 120 seconds.
  set_tests_properties(stats PROPERTIES TIMEOUT 240)
  set_tests_properties(slice PROPERTIES TIMEOUT 600)
  # Run these alone. secret_filter is CPU-heavy, and impact scan counts stay
  # easier to read when the suite does not share the machine with other tests.
  set_tests_properties(impact secret_filter PROPERTIES RUN_SERIAL TRUE)
  # The same program with a stand-in for the embedding model. It is only for tests and is not installed.
  add_executable(repomem_stub tests/stub_embeddings.cpp "$<FILTER:$<TARGET_OBJECTS:repomem>,EXCLUDE,/embeddings[.][^/]*$>")
  target_compile_features(repomem_stub PRIVATE cxx_std_20)
  target_include_directories(repomem_stub PRIVATE src)
  target_link_libraries(repomem_stub PRIVATE $<TARGET_PROPERTY:repomem,LINK_LIBRARIES>)
  if(WIN32)
    target_sources(repomem_stub PRIVATE src/cli/windows.manifest)
    add_custom_command(TARGET repomem_stub POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:repomem_stub> $<TARGET_FILE_DIR:repomem_stub>
      COMMAND_EXPAND_LISTS)
  endif()
  if(_repomem_checked AND NOT APPLE AND NOT WIN32)
    set_target_properties(repomem_stub PROPERTIES SKIP_BUILD_RPATH TRUE)
    target_link_options(repomem_stub PRIVATE "-Wl,-rpath,${_repomem_build_rpath_text}")
  endif()
  add_test(NAME hybrid COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/hybrid.py" $<TARGET_FILE:repomem> $<TARGET_FILE:repomem_stub> -v)
  set_tests_properties(hybrid PROPERTIES TIMEOUT 60)
  add_test(NAME evaluation COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/evaluation.py")
  add_test(NAME completeness COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/completeness.py")
  add_test(NAME packaging COMMAND Python3::Interpreter -B "${CMAKE_CURRENT_SOURCE_DIR}/tests/packaging.py")
  set_tests_properties(packaging PROPERTIES TIMEOUT 60)
  add_test(NAME changes COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/changes.py" $<TARGET_FILE:repomem> -v)
  add_test(NAME change_aware COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/eval/change_aware.py" --exe $<TARGET_FILE:repomem>
    --allow-missing-parser)
  set_tests_properties(change_aware PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME roadmap COMMAND Python3::Interpreter
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/roadmap.py" $<TARGET_FILE:repomem> -v)
  add_executable(arch_report_test tests/arch_report.cpp src/adapters/structure.cpp
    src/adapters/outline.cpp src/adapters/rust_ts_extract.cpp src/adapters/sqlite.cpp src/core/snapshot.cpp src/core/fuzzy.cpp
    src/core/code_map.cpp src/core/call_graph.cpp src/adapters/posix.cpp src/adapters/git.cpp)
  target_compile_features(arch_report_test PRIVATE cxx_std_20)
  target_include_directories(arch_report_test PRIVATE src "${PROJECT_BINARY_DIR}/generated")
  target_link_libraries(arch_report_test PRIVATE SQLite3::SQLite3 Boost::json OpenSSL::Crypto
    libgit2::libgit2package)
  if(APPLE)
    target_link_libraries(arch_report_test PRIVATE iconv)
  endif()
  if(_repomem_checked AND NOT APPLE AND NOT WIN32)
    set_target_properties(arch_report_test PROPERTIES SKIP_BUILD_RPATH TRUE)
    target_link_options(arch_report_test PRIVATE "-Wl,-rpath,${_repomem_build_rpath_text}")
  endif()
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(arch_report_test PRIVATE -ffunction-sections -fdata-sections)
  endif()
  if(APPLE)
    target_link_options(arch_report_test PRIVATE -Wl,-dead_strip)
  elseif(NOT WIN32 AND NOT MSVC)
    target_link_options(arch_report_test PRIVATE -Wl,--gc-sections)
  endif()
  target_compile_definitions(arch_report_test PRIVATE BRANCHLORE_STRUCTURE=1)
  add_test(NAME arch_report_cpp COMMAND arch_report_test)
  add_test(NAME arch_report COMMAND Python3::Interpreter -B
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/arch_report.py" $<TARGET_FILE:repomem> -v)
  if(WIN32)
    add_test(NAME junction_race COMMAND Python3::Interpreter
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/junction_race.py" $<TARGET_FILE:repomem> -v)
    set_tests_properties(junction_race PROPERTIES TIMEOUT 60)
  endif()
  set_tests_properties(snapshot evaluation changes change_aware fuzzy markdown grammars setup setup_native arch_report arch_report_cpp PROPERTIES TIMEOUT 60)
  # first_slice, content_checks, packaging, memory, structure, and roadmap can pass 60 seconds
  # when ctest runs them beside other suites.
  set_tests_properties(first_slice content_checks packaging memory structure roadmap PROPERTIES TIMEOUT 180)
  set_tests_properties(secret_filter PROPERTIES TIMEOUT 180)
  if("${CMAKE_CXX_FLAGS}" MATCHES "-fsanitize=")
    # Sanitizers make the program many times slower. Only then do the timed tests get at least three times as long.
    set_tests_properties(secret_filter PROPERTIES TIMEOUT 540)
    set_tests_properties(impact options PROPERTIES TIMEOUT 360)
    set_tests_properties(slice PROPERTIES TIMEOUT 1800)
    set_property(TEST secret_filter impact APPEND PROPERTY ENVIRONMENT BRANCHLORE_TEST_SLOWDOWN=3)
  endif()
  find_program(NODE_EXECUTABLE node)
  if(NODE_EXECUTABLE)
    add_test(NAME node_client COMMAND "${NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/client.mjs" $<TARGET_FILE:repomem>)
    set_tests_properties(node_client PROPERTIES TIMEOUT 40)
  endif()
  if(WIN32)
    # Python on Windows otherwise uses the process code page for text files and pipes.
    set(_python_tests snapshot first_slice content_checks secret_filter memory structure contract slice since
      records impact stats options hybrid evaluation packaging changes change_aware roadmap junction_race
      fuzzy_markdown task_context outline_rust_ts grammars arch_report setup)
    if(NODE_EXECUTABLE)
      list(APPEND _python_tests node_client)
    endif()
    set_property(TEST ${_python_tests} APPEND PROPERTY ENVIRONMENT "PYTHONUTF8=1")
  endif()
endif()
