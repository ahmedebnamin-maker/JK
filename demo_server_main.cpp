// Runs the API on DEMO data on any OS (no Windows needed). Used for front-end work and for tests.
//   ./demo_server [port]
#include <cstdlib>
#include <iostream>

#include "data_source.h"
#include "serve.h"

int main(int argc, char** argv) {
    ServeOptions opt;
    if (argc > 1) {
        const long p = std::strtol(argv[1], nullptr, 10);
        if (p < 0 || p > 65535) { std::cerr << "port must be 0-65535\n"; return 2; }
        opt.port = static_cast<int>(p);
    }
    DemoDataSource demo;
    return runServer(demo, opt);
}
