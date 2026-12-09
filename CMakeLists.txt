cmake_minimum_required(VERSION 3.10)
project(SecureMultiGroupChat CXX)

# vertex ai settings
set(VERTEX_PROJECT "my-project-1-506915")
set(VERTEX_REGION  "global")
set(VERTEX_MODEL   "gemini-3.1-flash-lite")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(Threads REQUIRED)
add_compile_options(-Wall -Wextra -fstack-protector-strong)

# cmake -DSANITIZE=address ..   or   cmake -DSANITIZE=thread ..
set(SANITIZE "" CACHE STRING "Sanitizer to build with: address or thread")
if(SANITIZE)
  add_compile_options(-fsanitize=${SANITIZE} -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=${SANITIZE})
endif()

# security: openssl and libsodium
# makes the server's tls certificate if it's missing
if(NOT EXISTS ${CMAKE_SOURCE_DIR}/certs/server.crt)
    execute_process(COMMAND bash ${CMAKE_SOURCE_DIR}/certs/make_cert.sh)
endif()
find_package(OpenSSL REQUIRED)
find_library(SODIUM_LIB sodium REQUIRED)

# bot: libcurl and nlohmann json
find_package(CURL REQUIRED)
find_package(nlohmann_json REQUIRED)

add_executable(chat_server chat_server.cpp chat_state.cpp security.cpp vertex.cpp)
target_link_libraries(chat_server Threads::Threads OpenSSL::SSL OpenSSL::Crypto ${SODIUM_LIB} CURL::libcurl nlohmann_json::nlohmann_json)
target_compile_definitions(chat_server PRIVATE VERTEX_PROJECT="${VERTEX_PROJECT}" VERTEX_REGION="${VERTEX_REGION}" VERTEX_MODEL="${VERTEX_MODEL}")

add_executable(chat_client chat_client.cpp security.cpp)
target_link_libraries(chat_client Threads::Threads OpenSSL::SSL OpenSSL::Crypto ${SODIUM_LIB})

# thread-pool echo server
add_executable(echo_server echo/thread_pool_server.cpp)
target_link_libraries(echo_server Threads::Threads)
add_executable(echo_client echo/echo_client.cpp)

# protocol unit test
add_executable(test_protocol tests/test_protocol.cpp)
target_include_directories(test_protocol PRIVATE ${CMAKE_SOURCE_DIR})

# security unit test
add_executable(test_security tests/test_security.cpp security.cpp)
target_include_directories(test_security PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(test_security OpenSSL::SSL OpenSSL::Crypto ${SODIUM_LIB})

# attack lab
add_executable(attacker tests/attacker.cpp security.cpp)
target_include_directories(attacker PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(attacker OpenSSL::SSL OpenSSL::Crypto ${SODIUM_LIB})

# benchmarks
add_executable(bench tests/bench.cpp security.cpp)
target_include_directories(bench PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(bench Threads::Threads OpenSSL::SSL OpenSSL::Crypto ${SODIUM_LIB})

# log service and cache test
add_executable(log_service log_service.cpp)
add_executable(test_cache tests/test_cache.cpp)
target_include_directories(test_cache PRIVATE ${CMAKE_SOURCE_DIR})

# scheduler test
add_executable(test_scheduler tests/test_scheduler.cpp chat_state.cpp security.cpp vertex.cpp)
target_include_directories(test_scheduler PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(test_scheduler Threads::Threads OpenSSL::SSL OpenSSL::Crypto ${SODIUM_LIB} CURL::libcurl nlohmann_json::nlohmann_json)
