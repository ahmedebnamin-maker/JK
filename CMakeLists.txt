cmake_minimum_required(VERSION 3.16)
project(SystemMonitor LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)

# Portable core: no Windows API calls, so it builds and is tested on any platform.
#   analyzer / recommend / diagnosis / process_types / disk_scan / json_report : the logic
#   data_source        : IDataSource + demo data          http_server : loopback-only HTTP server
#   api_service        : routes + security rules          serve       : token + start/stop
include_directories(${CMAKE_SOURCE_DIR}/third_party)
add_library(core STATIC
    analyzer.cpp audit.cpp recommend.cpp diagnosis.cpp process_types.cpp disk_scan.cpp disk_health.cpp json_report.cpp
    data_source.cpp secure_random.cpp http_server.cpp api_service.cpp serve.cpp
    ai_client.cpp
    windows_data_source.cpp)
target_include_directories(core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(core PUBLIC Threads::Threads)
# AI client: the real HTTPS call is built only when cpp-httplib is in third_party/ (and OpenSSL is installed).
# Without it everything still builds and the AI client answers "no_transport".
if(EXISTS ${CMAKE_SOURCE_DIR}/third_party/httplib.h)
    find_package(OpenSSL REQUIRED)
    target_sources(core PRIVATE ai_http_transport.cpp)
    target_compile_definitions(core PRIVATE SYSMON_HAVE_HTTPLIB CPPHTTPLIB_OPENSSL_SUPPORT)
    target_link_libraries(core PUBLIC OpenSSL::SSL OpenSSL::Crypto)
endif()
if(WIN32)
    target_link_libraries(core PUBLIC ws2_32 bcrypt)   # sockets + secure random (MSVC also gets them from #pragma comment)
endif()
if(MSVC)
    target_compile_options(core PRIVATE /W4 /utf-8)
else()
    target_compile_options(core PRIVATE -Wall -Wextra)
endif()

# Unit + API tests (portable). Run: ctest   or   ./core_tests
add_executable(core_tests tests_main.cpp analyzer_tests.cpp api_tests.cpp ai_tests.cpp)
target_link_libraries(core_tests PRIVATE core)
enable_testing()
add_test(NAME core_tests COMMAND core_tests)

# Not Windows: a fake Windows layer lets the sampler thread and the whole program run for testing.
if(NOT WIN32)
    add_executable(demo_server demo_server_main.cpp)
    target_link_libraries(demo_server PRIVATE core)
    add_executable(wds_test wds_test.cpp fake_windows_layer.cpp)
    target_link_libraries(wds_test PRIVATE core)
    add_test(NAME windows_data_source_threads COMMAND wds_test)
endif()

# The Windows program (monitor + process tools + CLI + local web API).
if(WIN32)
    add_executable(SystemMonitor main.cpp monitor.cpp sys_extensions.cpp disk_health_reader.cpp analyzer_tests.cpp api_tests.cpp ai_tests.cpp)
    target_link_libraries(SystemMonitor PRIVATE core)
    if(MSVC)
        target_compile_options(SystemMonitor PRIVATE /W4 /utf-8)
        # Static runtime: no extra DLLs next to the exe (smaller DLL-hijacking surface).
        set_property(TARGET SystemMonitor core core_tests PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        # asInvoker: never forces Administrator; elevation is requested only on demand.
        target_link_options(SystemMonitor PRIVATE /MANIFESTUAC:level='asInvoker'
            /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA /guard:cf)
        target_compile_options(SystemMonitor PRIVATE /guard:cf)
        target_link_libraries(SystemMonitor PRIVATE setupapi)
    else()
        # MinGW ignores #pragma comment(lib, ...): list the Windows libraries explicitly.
        target_link_libraries(SystemMonitor PRIVATE iphlpapi dxgi dxguid powrprof psapi shell32 setupapi)
    endif()
endif()
