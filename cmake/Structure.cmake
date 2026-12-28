target_sources(repomem PRIVATE src/adapters/structure.cpp)
target_compile_definitions(repomem PRIVATE BRANCHLORE_STRUCTURE=1)
option(BRANCHLORE_TREE_SITTER "Use locally built tree-sitter grammars when available" ON)
if(BRANCHLORE_TREE_SITTER)
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(TREE_SITTER QUIET IMPORTED_TARGET tree-sitter>=0.25)
  endif()
  set(BRANCHLORE_GRAMMARS "${PROJECT_SOURCE_DIR}/build-deps/grammars" CACHE PATH
    "Where cmake/build-local-grammars.sh put the grammars")
  set(grammars "${BRANCHLORE_GRAMMARS}")
  set(archives
    "${grammars}/c-v0.24.1.a" "${grammars}/cpp-v0.23.4.a"
    "${grammars}/ruby-v0.23.1-p1.a" "${grammars}/javascript-v0.25.0.a"
    "${grammars}/python-v0.25.0-p1.a"
    "${grammars}/rust-v0.24.2.a" "${grammars}/typescript-v0.23.2.a"
    "${grammars}/tsx-v0.23.2.a")
  foreach(archive IN LISTS archives)
    if(NOT EXISTS "${archive}")
      message(STATUS "Missing ${archive}: run cmake/build-local-grammars.sh")
      set(archives "")
      break()
    endif()
  endforeach()
  if(TARGET PkgConfig::TREE_SITTER AND archives)
    target_link_libraries(repomem PRIVATE ${archives} PkgConfig::TREE_SITTER)
    target_compile_definitions(repomem PRIVATE BRANCHLORE_TREE_SITTER=1)
    # Stored parses are reused only by the exact extraction source, grammars and parser that made them.
    set(_syntax "${TREE_SITTER_VERSION}")
    foreach(_source IN ITEMS "${PROJECT_SOURCE_DIR}/src/adapters/structure.cpp"
            "${PROJECT_SOURCE_DIR}/src/adapters/parser_heap.hpp" ${archives})
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source}")
      file(SHA256 "${_source}" _digest)
      string(APPEND _syntax "${_digest}")
    endforeach()
    string(SHA256 _syntax "${_syntax}")
    file(CONFIGURE OUTPUT "${PROJECT_BINARY_DIR}/generated/syntax_rules.hpp"
      CONTENT "#define BRANCHLORE_SYNTAX_RULES \"${_syntax}\"\n")
  else()
    message(STATUS "tree-sitter >=0.25 or pinned local grammars missing: text fallback")
  endif()
endif()
