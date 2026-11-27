# SystemMonitor: hardware rating, advice and a local web API

One program, two ways to use it:

* **Command line**: prints your device, a rating for your use case, what to do / buy, a live diagnosis and the top apps.
* **Local web API** (`--serve`): the same data as JSON on `http://127.0.0.1:<port>`, for a browser front end.

A browser cannot read hardware, so the program runs on the PC as a "local agent" and the page talks to it.

## Build

Needs C++17. The code is split so that almost everything builds and is tested on any OS:

| Part | Files | Needs Windows? |
|---|---|---|
| Logic (rating, advice, diagnosis, JSON, folder scan) | `analyzer`, `recommend`, `diagnosis`, `process_types`, `disk_scan`, `json_report` | no |
| Local API (data layer, routes + security, sockets, token) | `data_source`, `api_service`, `http_server`, `secure_random`, `serve`, `windows_data_source` | no |
| Windows readers | `monitor.cpp`, `sys_extensions.cpp`, `main.cpp` | yes |

```bat
:: Windows, Visual Studio tools prompt
cmake -S . -B build
cmake --build build --config Release
build\Release\SystemMonitor.exe --test
```

On Linux/macOS (no real hardware readers, but everything else): `make test`, then `./build/demo_server`.

## Run

```
SystemMonitor.exe                      report with a 10 s live sample
SystemMonitor.exe --usecase gaming     office | gaming | creator | dev | auto
SystemMonitor.exe --json               the same JSON as /api/report
SystemMonitor.exe --serve              start the local API (this PC's real data)
SystemMonitor.exe --serve --demo       start the local API with INVENTED data (front-end work)
SystemMonitor.exe --serve --port 9000  choose the port (0 = any free port)
SystemMonitor.exe --scan [folder]      biggest folders
SystemMonitor.exe --elevate            ask for Administrator rights (UAC)
SystemMonitor.exe --test               run all unit + API tests
```

`--serve` prints the address and a **token** that changes on every run.

## The API

```
curl -H "Authorization: Bearer <token>" http://127.0.0.1:8787/api/report
```

| URL | Token | Returns | Suggested refresh |
|---|---|---|---|
| `/api/health` | no | `{ok, dataSource}`: is the program running? | on load / retry |
| `/api/report` | yes | everything below in one object | on load |
| `/api/device` | yes | static hardware | once |
| `/api/assessment?usecase=` | yes | scores, status lines, recommendations | every ~10 s |
| `/api/live` | yes | latest, 30-sample average, 120-point history | every 1 s |
| `/api/processes?limit=` | yes | top apps by RAM and CPU (grouped by name) | every 3-5 s |
| `/api/disks` | yes | SMART health of each physical drive: status, temperature, wear, findings (read once, refreshed every 15 min) | every ~60 s |
| `/api/scan?path=&top=` | yes | biggest folders (up to 10 s, one at a time) | only when the user asks |

Rules for the front end:

* Every body has `schemaVersion` (now `1`). If it is higher than the page knows, tell the user to update.
* `dataSource` is `windows` (real) or `demo` (invented): **show a visible "demo data" banner** for `demo`.
* Every status line and recommendation has a stable `code` (e.g. `ram.pressure`, `storage.free_space`).
  Translate by `code`; if a code is unknown, show the English `text`. Urgency is `now` / `soon` / `ok`.
* Errors are HTTP 4xx/5xx with `{"schemaVersion":1,"error":{"code","message"}}`:
  `401 unauthorized`, `403 forbidden_host|forbidden_origin`, `404 not_found|scan_failed`, `405`, `400 bad_*`, `429 busy`.
* `restrictedProcesses > 0` and `elevated:false` means some processes need Administrator rights (offer `--elevate`).
* `disks.items[].status` is `good` / `warning` / `bad` / `unknown`; an unknown number is `null`. `needsElevation:true` means
  the health data needs Administrator rights (offer `--elevate`). Findings use stable `code`s (`disk.smart_failing`, `disk.reallocated`, ...).
* `assessment.liveUsed` is true once at least 5 live readings exist; before that the advice is specs-only.

Examples of every response are in `sample.json` (= `/api/report`) and `samples/`.
**They come from the demo data source**, not from a real PC. Make the real one with
`SystemMonitor.exe --json > real.json` and compare the shape.

## Security model

* Listens on `127.0.0.1` only (a test fails if it ever listens on all interfaces). Windows: `SO_EXCLUSIVEADDRUSE`.
* A random 128-bit token per run (OS secure random), compared in constant time. Without it every `/api/*` URL except health answers 401.
* `Host` must be `127.0.0.1:<port>` or `localhost:<port>` (stops DNS rebinding); a foreign `Origin` header is refused.
* GET only, no request bodies, no CORS headers (the page will be served by the same program, same origin).
* Strict parser with limits: 8 KB headers, 5 s I/O timeout, 8 simultaneous connections, no `%00`, no duplicate Host.
* `/api/scan` refuses UNC/network paths (Windows would send credentials to that server) and `..`.
* Internal error details are never sent to the client. `--elevate` is opt-in; the exe never forces Administrator.

## Architecture (the OOP part)

```
HttpServer  --HttpRequest-->  ApiService  --asks-->  IDataSource   (interface)
(sockets, parsing, limits)    (routes, token, Host,     |-- DemoDataSource     (invented data, any OS)
                               Origin, JSON)            `-- WindowsDataSource  (sampler thread + monitors)
```

`ApiService` knows only the interface `IDataSource`, so the same code serves real data, demo data, or a fake that
throws errors in a test. Look at `api_tests.cpp` for `ThrowingSource`, `FewSamplesSource`, `SlowScanSource`.

## AI client (optional, the only part that talks to the internet)

`ai_client.h/.cpp` sends a text prompt to Google Gemini and returns the reply. **Nothing is sent unless you set both variables**:

```
AI_ENDPOINT=https://generativelanguage.googleapis.com/v1beta/models/<model>:generateContent   (no key in the URL)
AI_API_KEY=<your key>                                                                         (sent as the x-goog-api-key header)
AI_TIMEOUT_SECONDS=10                                                                         (optional, 1..60)
```

* Whatever you pass to `GeminiClient::ask()` leaves the PC. Do not send file paths, user names or full process lists without the
  user's consent, and pass text that comes from outside (process / folder names) through `sanitizeUntrustedText()`.
  The reply is untrusted text: show it, never run it or use it to choose a file or a command.
* Every failure is an `AiResult` with a stable code (`not_configured`, `timeout`, `unauthorized`, `rate_limited`, `blocked`, ...).
  The key never appears in an error message. `http://` is accepted only for `localhost`; redirects are not followed.
* The real HTTPS call is `ai_http_transport.cpp`. It is built only when `third_party/httplib.h`
  ([cpp-httplib](https://github.com/yhirose/cpp-httplib)) exists and OpenSSL is installed (`libssl-dev` on Linux). Without it the
  program still builds and `ask()` answers `no_transport`. **This file has not been compiled against the real header yet.**
* Do not put your own key inside an exe you give to other people.
* Tests (no network, fake transport): `make ai_test`, and they also run in `core_tests` / `--test`.

## Tests

`core_tests` runs the logic tests and the API tests (including real sockets and abusive requests).
`wds_test` checks the sampler thread (build it with `-fsanitize=thread` to look for data races).

## Known limits

* Prices are approximate US street prices. Texts are English; Arabic needs translation by `code` (numbers inside
  the sentences are not yet separate fields).
* No HTTPS on the local API (its traffic never leaves the PC; only the optional AI client above goes out). IPv6 is not used.
* Disk health (`disk_health_reader.cpp`) is Windows-only and has NOT been run on real drives yet: the decoding of the
  SMART bytes is tested on Linux (including random garbage under ASan/UBSan), but the Windows calls must be tried on real
  SATA and NVMe drives. SATA SMART needs Administrator rights; drives behind USB bridges usually report nothing.
* Windows-only code paths (Winsock, BCrypt, the readers) must be built and run on Windows.
