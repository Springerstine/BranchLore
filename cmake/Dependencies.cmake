list(PREPEND CMAKE_PREFIX_PATH "${PROJECT_SOURCE_DIR}/build-deps/git" "${PROJECT_SOURCE_DIR}/build-deps/llama")
find_package(libgit2 1.9 CONFIG REQUIRED)
find_package(SQLite3 3.31 REQUIRED)
if(NOT TARGET SQLite3::SQLite3)
  add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
endif()
find_package(Boost 1.78 CONFIG REQUIRED COMPONENTS json)
find_package(OpenSSL 3 REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
include(CheckCXXSourceRuns)
# try_compile cannot see the SQLite3::SQLite3 alias, so probe with the raw library path.
set(CMAKE_REQUIRED_LIBRARIES ${SQLite3_LIBRARIES})
set(CMAKE_REQUIRED_INCLUDES ${SQLite3_INCLUDE_DIRS})
check_cxx_source_runs([=[
  #include <sqlite3.h>
  int main() {
    sqlite3 *db = nullptr;
    return sqlite3_open(":memory:", &db) ||
      sqlite3_exec(db, "CREATE VIRTUAL TABLE docs USING fts5(text)", nullptr, nullptr, nullptr);
  }
]=] HAVE_FTS5)
unset(CMAKE_REQUIRED_LIBRARIES)
unset(CMAKE_REQUIRED_INCLUDES)
if(NOT HAVE_FTS5)
  message(FATAL_ERROR "Supply a local SQLite build with FTS5 enabled")
endif()

option(BRANCHLORE_LLAMA "Link a locally installed llama.cpp CMake package" ON)
set(BRANCHLORE_GPU_LAYERS 0 CACHE STRING "Layers to offload using the installed llama.cpp backend")
if(BRANCHLORE_LLAMA)
  find_package(llama CONFIG REQUIRED)
  if(NOT BRANCHLORE_GPU_LAYERS MATCHES "^[0-9]+$")
    message(FATAL_ERROR "BRANCHLORE_GPU_LAYERS must be a nonnegative integer")
  endif()
else()
  message(STATUS "llama.cpp disabled: lexical-only build")
endif()
