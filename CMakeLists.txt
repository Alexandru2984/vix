cmake_minimum_required(VERSION 3.20)

project(vix_arena VERSION 1.0.0 LANGUAGES CXX)

if(POLICY CMP0167)
  cmake_policy(SET CMP0167 NEW)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(VIX_SANITIZE "" CACHE STRING "Sanitizers for test builds, e.g. address,undefined or thread")
if(VIX_SANITIZE)
  add_compile_options(-fsanitize=${VIX_SANITIZE} -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
  add_link_options(-fsanitize=${VIX_SANITIZE})
elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  # Turn memory mistakes in this network-facing process into a clean abort.
  add_compile_options(-fstack-protector-strong)
  add_compile_definitions(_GLIBCXX_ASSERTIONS)
  add_link_options(-Wl,-z,relro,-z,now)
endif()

# Boost.System is header-only since 1.69; newer distros ship no compiled
# component, older ones (e.g. Debian bookworm) still do. Accept either.
find_package(Boost QUIET COMPONENTS system)
if(NOT Boost_FOUND)
  find_package(Boost REQUIRED)
endif()
if(TARGET Boost::system)
  set(VIX_BOOST_TARGET Boost::system)
else()
  set(VIX_BOOST_TARGET Boost::headers)
endif()
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Threads REQUIRED)
find_package(PostgreSQL REQUIRED)
find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(PkgConfig REQUIRED)

pkg_check_modules(LIBPQXX REQUIRED libpqxx)

option(VIX_STATIC_LIBPQXX "Link libpqxx statically to avoid runtime ABI mismatches" ON)
if(VIX_STATIC_LIBPQXX)
  find_library(VIX_LIBPQXX_STATIC_LIBRARY
    NAMES libpqxx.a
    PATHS /usr/lib/${CMAKE_LIBRARY_ARCHITECTURE} /usr/lib /usr/local/lib
    REQUIRED
    NO_DEFAULT_PATH
  )
  add_library(vix-libpqxx STATIC IMPORTED GLOBAL)
  set_target_properties(vix-libpqxx PROPERTIES
    IMPORTED_LOCATION "${VIX_LIBPQXX_STATIC_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${LIBPQXX_INCLUDE_DIRS}"
  )
  target_link_libraries(vix-libpqxx INTERFACE PostgreSQL::PostgreSQL)
  set(VIX_LIBPQXX_TARGET vix-libpqxx)
else()
  pkg_check_modules(LIBPQXX REQUIRED IMPORTED_TARGET libpqxx)
  set(VIX_LIBPQXX_TARGET PkgConfig::LIBPQXX)
endif()

include(CTest)

set(ARENA_CORE_SOURCES
  src/GameBots.cpp
  src/GameChallenges.cpp
  src/GameHistory.cpp
  src/GameReports.cpp
  src/GameServer.cpp
  src/GameSimulation.cpp
  src/GameSnapshots.cpp
  src/Persistence.cpp
  src/Records.cpp
  src/World.cpp
  src/Protocol.cpp
  src/Validation.cpp
  src/Utils.cpp
)

add_library(vix-arena-core STATIC ${ARENA_CORE_SOURCES})
target_include_directories(vix-arena-core PUBLIC src)
target_link_libraries(vix-arena-core PUBLIC ${VIX_BOOST_TARGET} nlohmann_json::nlohmann_json Threads::Threads ${VIX_LIBPQXX_TARGET} OpenSSL::Crypto)

target_precompile_headers(vix-arena-core PRIVATE
  <nlohmann/json.hpp> <algorithm> <chrono> <functional> <memory> <mutex> <random> <string> <unordered_map> <vector>)

add_executable(vix-arena src/main.cpp)
target_link_libraries(vix-arena PRIVATE vix-arena-core)
target_precompile_headers(vix-arena PRIVATE <boost/asio.hpp> <boost/beast.hpp> <boost/beast/websocket.hpp> <nlohmann/json.hpp>)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(vix-arena-core PRIVATE -Wall -Wextra -Wpedantic)
  target_compile_options(vix-arena PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(BUILD_TESTING)
  add_executable(vix-arena-tests tests/unit_tests.cpp tests/challenge_tests.cpp)
  target_link_libraries(vix-arena-tests PRIVATE vix-arena-core)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(vix-arena-tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME vix-arena-unit COMMAND vix-arena-tests)
endif()
