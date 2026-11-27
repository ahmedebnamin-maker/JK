#include "serve.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <thread>

#include "api_service.h"
#include "http_server.h"
#include "secure_random.h"

namespace {
std::atomic<bool> g_stop{false};
extern "C" void onSignal(int) { g_stop = true; }   // only sets a flag: nothing else is safe inside a signal handler
}  // namespace

int runServer(IDataSource& source, const ServeOptions& options) {
    std::string token;
    try {
        token = randomHexToken(16);   // new every run, so an old link can never be reused
    } catch (const std::exception& e) {
        std::cerr << "Cannot create a secure token: " << e.what() << "\n";
        return 1;
    }

    ApiConfig cfg;
    cfg.token = token;
    cfg.port = options.port;
    ApiService api(source, cfg);

    HttpServer::Options so;
    so.port = options.port;
    HttpServer server([&api](const HttpRequest& r) { return api.handle(r); }, so);

    std::string error;
    if (!server.listen(error)) {
        std::cerr << error << "\n";
        return 1;
    }
    api.setPort(server.port());   // now the Host/Origin checks know the real port
    server.startAccepting();

    const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
    std::cout << "SystemMonitor API is running  (data: " << source.name() << ")\n"
              << "  Address : " << base << "/api/health   (no token needed)\n"
              << "  Token   : " << token << "\n"
              << "  Try     : curl -H \"Authorization: Bearer " << token << "\" " << base << "/api/report\n"
              << "  Page URL: " << base << "/#token=" << token << "   (for the front end, later)\n"
              << "The token changes every run. Only this computer can connect. Press Ctrl+C to stop.\n"
              << std::flush;

    std::signal(SIGINT, onSignal);
    std::signal(SIGTERM, onSignal);
#ifdef SIGBREAK
    std::signal(SIGBREAK, onSignal);
#endif
    while (!g_stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(200));

    std::cout << "\nStopping...\n";
    server.stop();
    return 0;
}
