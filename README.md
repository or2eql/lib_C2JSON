# lib-C2JSON

Thread-sichere C11/POSIX-Laufzeitbibliothek für strukturiertes C-Objekt-/JSON-Mapping, zustandsbasierte Task-Ausführung (`POST /task`), dynamisches `.so`-Hotplugging und Non-Blocking HTTP/IPv4/IPv6-Kommunikation (`libc2json.so`) — optimiert auch für direkte Einbettung via FFI (z. B. **SBCL / CFFI**).

## Kern-Features

- **C2JSON AST & Sphere-GC** ([`c2json/`](c2json/)): `OBJ`, `ARY`, `ATOM`, `GEN` und `CORE` mit per-Objekt-Locking (`c2json_core_lock()` / `c2json_core_unlock()`) sowie sauberem `dlclose()`-Cleanup beim Teardown.
- **Strike-by-Default Sicherheits-Policy & Auth** ([`c2json/policy.h`](c2json/policy.h)):
  - Kein globaler Zustand: jede Policy (`c2json_policy`) und jedes Cookie (`c2json_cookie`) ist ein referenzgezähltes, mutex-geschütztes Objekt (`c2json_policy_init`, `c2json_policy_retain`, `c2json_policy_destroy`).
  - `@lib`-Plugins werden standardmäßig nur als reine `.so`-Dateinamen aus einem explizit konfigurierten `plugin_dir` akzeptiert; `@name`-Lookups im Hauptprozess erfordern eine explizite Allowlist (`c2json_policy_allow_symbol`).
  - Nicht-Loopback-Server-Binds erfordern ein `X-C2JSON-Cookie` (16–128 sichtbare ASCII-Zeichen); Vergleiche erfolgen per Konstantzeit-Check (`c2json_cookie_equal`).
- **Thread-sicheres Hotplugging & State Machine** ([`hotplugging/`](hotplugging/), [`state-machine/`](state-machine/)):
  - Mutex-gesicherte `PluginRegistry` (`dlopen`/`dlclose` außerhalb von Locks, Refcounting pro Plugin).
  - Deterministische State-Machine mit Checkpoint-Rollback und `StateMachine`-spezifischer Policy.
- **Industrietauglicher POSIX-HTTP-Stack** ([`network/`](network/)):
  - Konsistente `init`/`destroy`-Lebenszyklen für `HTTP_BUF`, `HTTP_SETUP`, `HTTP_DATA_CLIENT`, `HTTP_SERV`, `HTTP_POOL`, `HTTP_SWARM`, `HTTP_CLIENT` und `HTTP_RESPONSE`.
  - **Non-Blocking `poll()`-Event-Loop (`HTTP_SWARM`)** + begrenzter **POSIX-Worker-Pool (`HTTP_POOL`)** mit nicht-blockierendem Backpressure (`http_pool_try_submit` → `503 Service Unavailable`), Slowloris-Schutz (`408 Request Timeout`), `wake_pipe`-Wakeup und Dual-Stack IPv4/IPv6.
  - Abweisung von `Transfer-Encoding: chunked` im Server-Request mit `501 Not Implemented`, Schutz vor abgeschnittenen Response-Headern (> 512 Bytes) und konfigurierbarer Logger (`http_log_set_handler` / `http_server_set_logger`).
  - Opake CFFI-Konstruktoren/Getter für SBCL (`http_setup_create`, `http_server_create`, `http_client_create`, `http_response_create`, `http_c2json_version`).

---

## Projektstruktur

| Verzeichnis | Inhalt |
| :--- | :--- |
| [`c2json/`](c2json/) | Kern-Typen (`ATOM`, `OBJ`, `ARY`, `GEN`, `CORE`), JSON-Parser/Serializer, `c2json_policy` & `c2json_cookie` |
| [`llist/`](llist/), [`dllist/`](dllist/) | Einfach und doppelt verkettete Listen |
| [`hotplugging/`](hotplugging/) | Thread-sichere `PluginRegistry` (`dlopen` / `dlsym` / Refcount) |
| [`state-machine/`](state-machine/) | `CLIST`-Scheduler & `StateMachine` mit AST-Ausführung |
| [`network/`](network/) | `http_buf`, `http_server`, `http_routes`, `http_client`, `http_client_container`, `http_internal` |
| [`tests/`](tests/) | Unit-, Thread-, Netzwerk-, Client-, Hotplugging- und End-to-End-Tests |

---

## Bauen (`.so` & `.a`)

Voraussetzungen unter Linux: `gcc` (C11), `make`, `cmake` (>= 3.16), `ninja` (oder Make), `pthread` und `libcjson-dev` (`cjson/cJSON.h`).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Erzeugt:
- `build/libc2json.so` (Shared Library für C / SBCL / FFI)
- `build/libc2json.a` (statische Bibliothek)

---

## Tests & Verifikation

```bash
# Alle Test-Suiten bauen und ausfuehren
make -C tests run
make -C tests/network test

# Valgrind Memcheck ueber alle Suiten
make -C tests valgrind

# Thread-Checks (Helgrind & DRD) sowie FD-Leak-Check
valgrind --tool=helgrind --error-exitcode=1 ./tests/network/test-threads
valgrind --tool=drd --error-exitcode=1 ./tests/network/test-threads
valgrind --tool=memcheck --leak-check=full --show-leak-kinds=all --track-fds=yes --error-exitcode=1 ./tests/network/test-threads
```

---

## HTTP-Routen (`http_eval`)

- `GET /server` — Liefert den aktuellen Server-Zustand als JSON.
- `POST /server/config` — Aktualisiert `dport` / `name_sock` per JSON-Payload.
- `POST /task` — Nimmt einen JSON-Task-AST entgegen, prüft enthaltene Befehle gegen `c2json_policy` und führt sie über die `StateMachine` aus.
- `GET /quit` (sowie `quit` auf TCP-Ebene) — Initiiert einen geordneten Server-/Schwarm-Shutdown.

---

## Schnelleinstieg in SBCL

```lisp
(sb-alien:load-shared-object "build/libc2json.so")

(sb-alien:define-alien-routine ("http_c2json_version" c2json-version)
    sb-alien:c-string)

(sb-alien:define-alien-routine ("http_setup_create" http-setup-create) (* t))
(sb-alien:define-alien-routine ("http_setup_set_name" http-setup-set-name)
    sb-alien:int (cfg (* t)) (name sb-alien:c-string))
(sb-alien:define-alien-routine ("http_setup_set_ip" http-setup-set-ip)
    sb-alien:int (cfg (* t)) (ip sb-alien:c-string))
(sb-alien:define-alien-routine ("http_setup_free" http-setup-free)
    sb-alien:void (cfg (* (* t))))

(format t "lib-C2JSON Version: ~A~%" (c2json-version)) ; => 2.0.0-posix
```

---

## Lizenz

Dieses Projekt steht unter der **MIT-Lizenz** — siehe [LICENSE](LICENSE).
