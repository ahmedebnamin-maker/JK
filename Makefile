# Portable build for the pure-C++ core, its tests and the HTTP API (used here on Linux; CMake is for Windows).
CXX      ?= g++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O1 -g -pthread -MMD -MP
CORE_SRC  = analyzer.cpp audit.cpp recommend.cpp diagnosis.cpp process_types.cpp disk_scan.cpp disk_health.cpp json_report.cpp \
            data_source.cpp secure_random.cpp http_server.cpp api_service.cpp serve.cpp ai_client.cpp

# Real HTTPS for the AI client: only when cpp-httplib is in third_party/ (needs OpenSSL: libssl-dev).
# Without it everything still builds and AiClient answers "no_transport".
AI_FLAGS =
AI_LIBS  =
ifneq ($(wildcard third_party/httplib.h),)
AI_FLAGS = -Ithird_party -DSYSMON_HAVE_HTTPLIB -DCPPHTTPLIB_OPENSSL_SUPPORT
AI_LIBS  = -lssl -lcrypto
CORE_SRC += ai_http_transport.cpp
endif
CORE_OBJ  = $(CORE_SRC:%.cpp=build/%.o)

all: build/core_tests build/demo_server
build/%.o: %.cpp
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(AI_FLAGS) -c $< -o $@
build/core_tests: $(CORE_OBJ) build/analyzer_tests.o build/api_tests.o build/ai_tests.o build/tests_main.o
	$(CXX) $(CXXFLAGS) $^ -o $@ -pthread $(AI_LIBS)
build/demo_server: $(CORE_OBJ) build/demo_server_main.o
	$(CXX) $(CXXFLAGS) $^ -o $@ -pthread $(AI_LIBS)
test: build/core_tests
	./build/core_tests

# Only the AI client tests (fast, no network):  make ai_test
build/ai_tests_only: build/ai_client.o build/ai_tests.o build/ai_tests_main.o
	$(CXX) $(CXXFLAGS) $^ -o $@ -pthread
ai_test: build/ai_tests_only
	./build/ai_tests_only
clean:
	rm -rf build
-include build/*.d

# Dev only: the whole CLI + --serve on Linux with a FAKE Windows layer (fake_windows_layer.cpp).
build/cli_fake: $(CORE_OBJ) build/main.o build/windows_data_source.o build/fake_windows_layer.o build/analyzer_tests.o build/api_tests.o build/ai_tests.o
	$(CXX) $(CXXFLAGS) $^ -o $@ -pthread $(AI_LIBS)
