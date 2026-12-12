cmake_minimum_required(VERSION 3.16)
project(lib_C2JSON C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)   # noetig fuer die .so (SBCL/CFFI)

set(C2JSON_SOURCES
        c2json/c2json.c
        c2json/atoms.c
        c2json/policy.c
        llist/llist.c
        dllist/dllist.c
        state-machine/state_machine.c
        state-machine/cllist-2.c
        hotplugging/hotplug.c
        network/http_buf.c
        network/http_routes.c
        network/http_server.c
        network/http_internal.c
        network/http_client.c
        network/http_client_container.c)

set(C2JSON_INCLUDE_DIRS
        ${CMAKE_CURRENT_SOURCE_DIR}/c2json
        ${CMAKE_CURRENT_SOURCE_DIR}/llist
        ${CMAKE_CURRENT_SOURCE_DIR}/dllist
        ${CMAKE_CURRENT_SOURCE_DIR}/state-machine
        ${CMAKE_CURRENT_SOURCE_DIR}/hotplugging
        ${CMAKE_CURRENT_SOURCE_DIR}/network)

# Shared Library: wird von SBCL per dlopen geladen (libc2json.so)
find_package(Threads REQUIRED)
find_library(CJSON_LIBRARY NAMES cjson REQUIRED)
find_path(CJSON_INCLUDE_DIR NAMES cjson/cJSON.h REQUIRED)

add_library(lib_C2JSON SHARED ${C2JSON_SOURCES})
set_target_properties(lib_C2JSON PROPERTIES OUTPUT_NAME c2json)
target_include_directories(lib_C2JSON PUBLIC ${C2JSON_INCLUDE_DIRS})
target_include_directories(lib_C2JSON PUBLIC ${CJSON_INCLUDE_DIR})
target_link_libraries(lib_C2JSON PUBLIC ${CMAKE_DL_LIBS} Threads::Threads m ${CJSON_LIBRARY})
target_compile_options(lib_C2JSON PRIVATE -Wall -Wextra)

# Statische Variante fuer C-Programme (libc2json.a)
add_library(lib_C2JSON_static STATIC ${C2JSON_SOURCES})
set_target_properties(lib_C2JSON_static PROPERTIES OUTPUT_NAME c2json)
target_include_directories(lib_C2JSON_static PUBLIC ${C2JSON_INCLUDE_DIRS} ${CJSON_INCLUDE_DIR})
target_link_libraries(lib_C2JSON_static PUBLIC ${CMAKE_DL_LIBS} Threads::Threads m ${CJSON_LIBRARY})
target_compile_options(lib_C2JSON_static PRIVATE -Wall -Wextra)

# Tests laufen weiterhin ueber die Makefiles in tests/ (ctest / make check)
enable_testing()
add_test(NAME all-tests
        COMMAND make -C ${CMAKE_CURRENT_SOURCE_DIR}/tests run)
add_test(NAME network-client
        COMMAND make -C ${CMAKE_CURRENT_SOURCE_DIR}/tests/network test)
add_test(NAME valgrind
        COMMAND make -C ${CMAKE_CURRENT_SOURCE_DIR}/tests valgrind)
