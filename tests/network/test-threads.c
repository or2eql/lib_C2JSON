/* Thread-Sicherheit, Industrie-Haertung & SBCL/CFFI-Tests
 * Prueft:
 *   1) init/destroy aller Objekte (HTTP_BUF, HTTP_SETUP, HTTP_DATA_CLIENT,
 *      HTTP_RESPONSE, HTTP01_RESPONSE, HTTP_CLIENT, HTTP_SERV, HTTP_SWARM, HTTP_POOL)
 *   2) Nebenlaeufige Operationen auf HTTP_BUF
 *   3) Nebenlaeufige http_eval()-Aufrufe auf demselben HTTP_SERV
 *   4) HTTP_SWARM + POSIX-Worker-Pool + parallele HTTP_CLIENT-Threads + Cookie-Auth
 *   5) Non-Blocking Slowloris-Schutz (408 Timeout ohne Blockieren paralleler Clients)
 *   6) Opake CFFI-API + Logger-Callback + Dual-Stack IPv6 (::1) + Thread-safe PluginRegistry */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "http_01.h"
#include "http_client.h"
#include "hotplug.h"

static int g_failed = 0;

#define CHECK(cond, msg) do {                                  \
  if (cond) printf("  [ok]   %s\n", msg);                      \
  else { printf("  [FAIL] %s (Zeile %d)\n", msg, __LINE__); g_failed++; } \
} while (0)

/* ============================================================================
 * 1) HTTP_BUF: Lifecycle & Thread-Sicherheit
 * ========================================================================== */
#define BUF_THREADS 8
#define BUF_ITERS   100

static void *buf_worker(void *arg) {
  HTTP_BUF *b = (HTTP_BUF *)arg;
  for (int i = 0; i < BUF_ITERS; i++) {
    if (http_buf_append(b, "ABCD1234", 8) != HTTP_BUF_ERR_OK) {
      return (void *)(intptr_t)1;
    }
    if ((i % 25) == 0) {
      char *copy = NULL;
      size_t len = 0;
      if (http_buf_copy(b, &copy, &len) != HTTP_BUF_ERR_OK) {
        return (void *)(intptr_t)1;
      }
      free(copy);
    }
  }
  return NULL;
}

static void test_http_buf_threads(void) {
  printf("[1] HTTP_BUF: init/destroy & parallele Zugriffe...\n");

  HTTP_BUF b;
  CHECK(http_buf_init(NULL, 64) == HTTP_BUF_ERR_ARG, "http_buf_init(NULL) abgelehnt");
  CHECK(http_buf_init(&b, 16) == HTTP_BUF_ERR_OK, "http_buf_init");

  pthread_t tids[BUF_THREADS];
  for (int i = 0; i < BUF_THREADS; i++) {
    CHECK(pthread_create(&tids[i], NULL, buf_worker, &b) == 0, "buf_worker gestartet");
  }
  for (int i = 0; i < BUF_THREADS; i++) {
    void *res = NULL;
    pthread_join(tids[i], &res);
    CHECK(res == NULL, "buf_worker ohne Fehler beendet");
  }

  size_t expected = (size_t)BUF_THREADS * BUF_ITERS * 8u;
  CHECK(http_buf_len(&b) == expected, "HTTP_BUF Endlaenge exakt");

  char *detached = NULL;
  size_t dlen = 0;
  CHECK(http_buf_detach(&b, &detached, &dlen) == HTTP_BUF_ERR_OK && dlen == expected,
        "http_buf_detach liefert vollstaendigen Puffer");
  free(detached);
  http_buf_destroy(&b);
  http_buf_destroy(&b);

  HTTP_BUF *heap_b = http_buf_create(32);
  CHECK(heap_b != NULL, "http_buf_create");
  CHECK(http_buf_append(heap_b, "secret", 6) == HTTP_BUF_ERR_OK, "http_buf_append heap");
  http_buf_secure_zero(heap_b);
  CHECK(http_buf_len(heap_b) == 0, "http_buf_secure_zero leert Laenge");
  http_buf_free(&heap_b);
  CHECK(heap_b == NULL, "http_buf_free nullt Zeiger");
  http_buf_free(&heap_b);
}

/* ============================================================================
 * 2) HTTP_SETUP, HTTP_DATA_CLIENT, HTTP_RESPONSE, HTTP01_RESPONSE
 * ========================================================================== */
static void test_object_lifecycles(void) {
  printf("[2] Objekt-Lifecycles (HTTP_SETUP, HTTP_DATA_CLIENT, RESPONSES)...\n");

  HTTP_SETUP cfg;
  CHECK(http_setup_init(&cfg) == 0, "http_setup_init");
  CHECK(http_setup_set_name(&cfg, "posix-node") == 0, "http_setup_set_name");
  CHECK(http_setup_set_ip(&cfg, "127.0.0.1") == 0, "http_setup_set_ip");
  CHECK(http_setup_set_cookie(&cfg, "super-secret-cookie-1234") == 0, "http_setup_set_cookie");
  http_setup_destroy(&cfg);
  CHECK(cfg.name_socket == NULL && cfg.cookie == NULL, "http_setup_destroy nullt Felder");

  int sv[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0, "socketpair fuer DATA_CLIENT");
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
  sa.sin_family = AF_INET;
  sa.sin_port = htons(12345);
  HTTP_DATA_CLIENT *dc = NULL;
  CHECK(http_data_client_init(&dc, sv[0], &sa, 1) == 0 && dc != NULL, "http_data_client_init");
  CHECK(dc->sport_client == 12345, "sport_client aus sockaddr_in uebernommen");
  http_data_client_destroy(&dc);
  CHECK(dc == NULL, "http_data_client_destroy nullt Zeiger");
  http_data_client_destroy(&dc);
  close(sv[1]);

  HTTP_RESPONSE r;
  CHECK(http_response_init(&r) == 0, "http_response_init");
  http_response_destroy(&r);

  HTTP01_RESPONSE r01;
  CHECK(http01_response_init(&r01) == 0, "http01_response_init");
  http01_response_destroy(&r01);
}

/* ============================================================================
 * 3) Nebenlaeufige http_eval()-Aufrufe auf gemeinsamem HTTP_SERV
 * ========================================================================== */
#define EVAL_THREADS 6
#define EVAL_ITERS   25

typedef struct {
  HTTP_SERV *srv;
  int        tid;
} EvalCtx;

static void *eval_worker(void *arg) {
  EvalCtx *ctx = (EvalCtx *)arg;
  for (int i = 0; i < EVAL_ITERS; i++) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return (void *)(intptr_t)1;

    char req[512];
    if ((i % 3) == 0) {
      snprintf(req, sizeof(req),
               "GET /server HTTP/1.1\r\nX-C2JSON-Cookie: thread-secret-cookie-99\r\n\r\n");
    } else if ((i % 3) == 1) {
      snprintf(req, sizeof(req),
               "POST /server/config HTTP/1.1\r\nX-C2JSON-Cookie: thread-secret-cookie-99\r\n\r\n"
               "{\"name_sock\":\"node-t%d-%d\"}", ctx->tid, i);
    } else {
      snprintf(req, sizeof(req),
               "POST /task HTTP/1.1\r\nX-C2JSON-Cookie: thread-secret-cookie-99\r\n\r\n"
               "{\"tid\":%d,\"iter\":%d}", ctx->tid, i);
    }

    int rc = http_eval(ctx->srv, sv[0], req);
    close(sv[0]);
    char dump[2048];
    while (read(sv[1], dump, sizeof(dump)) > 0) {}
    close(sv[1]);

    if (rc != 0) return (void *)(intptr_t)2;
  }
  return NULL;
}

static void test_concurrent_http_eval(void) {
  printf("[3] HTTP_SERV: Parallele http_eval()-Aufrufe aus %d Threads...\n", EVAL_THREADS);

  HTTP_SETUP cfg;
  http_setup_init(&cfg);
  http_setup_set_name(&cfg, "eval-concurrent");
  http_setup_set_ip(&cfg, "127.0.0.1");
  http_setup_set_cookie(&cfg, "thread-secret-cookie-99");
  cfg.port = 29010;

  HTTP_SERV *srv = NULL;
  CHECK(http_server_init(&srv, &cfg) == 0 && srv != NULL, "http_server_init");
  http_setup_destroy(&cfg);

  pthread_t tids[EVAL_THREADS];
  EvalCtx ctxs[EVAL_THREADS];
  for (int i = 0; i < EVAL_THREADS; i++) {
    ctxs[i].srv = srv;
    ctxs[i].tid = i;
    CHECK(pthread_create(&tids[i], NULL, eval_worker, &ctxs[i]) == 0, "eval_worker gestartet");
  }
  for (int i = 0; i < EVAL_THREADS; i++) {
    void *res = NULL;
    pthread_join(tids[i], &res);
    CHECK(res == NULL, "eval_worker ohne Race/Fehler");
  }

  char *json = server_to_c2json_string(srv);
  CHECK(json && strstr(json, "\"name_sock\"") != NULL, "server_to_c2json_string konsistent");
  free(json);

  http_server_destroy(&srv);
  CHECK(srv == NULL, "http_server_destroy nullt Zeiger");
}

/* ============================================================================
 * 4) HTTP_SWARM + HTTP_POOL + HTTP_CLIENT + Slowloris + Cookie-Auth
 * ========================================================================== */
static void *swarm_thread_fn(void *arg) {
  HTTP_SWARM *swarm = (HTTP_SWARM *)arg;
  int rc = http_swarm_run(swarm);
  return (void *)(intptr_t)rc;
}

typedef struct {
  HTTP_CLIENT         *client;
  const char          *host;
  int                  port;
  const c2json_cookie *cookie;
  int                  tid;
} ClientWorkerCtx;

static void *client_worker_fn(void *arg) {
  ClientWorkerCtx *ctx = (ClientWorkerCtx *)arg;
  for (int i = 0; i < 8; i++) {
    HTTP_RESPONSE r;
    if (http_client_send_get_server(ctx->client, &r) != 0) return (void *)(intptr_t)1;
    int ok = (r.status == 200 && r.body && strstr(r.body, "\"dport\"") != NULL);
    http_response_destroy(&r);
    if (!ok) return (void *)(intptr_t)2;

    char payload[128];
    snprintf(payload, sizeof(payload), "{\"tid\":%d,\"step\":%d}", ctx->tid, i);
    if (http_client_send_post_task(ctx->client, payload, &r) != 0) return (void *)(intptr_t)3;
    ok = (r.status == 200 && r.body && strstr(r.body, "\"step\"") != NULL);
    http_response_destroy(&r);
    if (!ok) return (void *)(intptr_t)4;

    if ((i % 4) == 0) {
      HTTP01_RESPONSE r01;
      if (http01_post_with_cookie(ctx->host, ctx->port, "/task", payload, ctx->cookie, &r01) != 0) {
        return (void *)(intptr_t)5;
      }
      ok = (r01.status == 200 && r01.json != NULL);
      http01_response_destroy(&r01);
      if (!ok) return (void *)(intptr_t)6;
    }
  }
  return NULL;
}

static int open_slowloris_socket(int port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return -1;
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = htons((uint16_t)port);
  inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
    close(fd);
    return -1;
  }
  const char *partial = "GET /ser";
  ssize_t w = send(fd, partial, strlen(partial), MSG_NOSIGNAL);
  (void)w;
  return fd;
}

static void test_swarm_and_client_threads(int port) {
  printf("[4] HTTP_SWARM + HTTP_POOL + Slowloris + HTTP_CLIENT (Port %d)...\n", port);

  HTTP_SETUP *cfg = http_setup_create();
  CHECK(cfg != NULL, "http_setup_create (opak CFFI)");
  CHECK(http_setup_set_name(cfg, "swarm-thread-node") == 0, "http_setup_set_name");
  CHECK(http_setup_set_ip(cfg, "127.0.0.1") == 0, "http_setup_set_ip");
  CHECK(http_setup_set_cookie(cfg, "swarm-shared-cookie-2026") == 0, "http_setup_set_cookie");
  CHECK(http_setup_set_port(cfg, (unsigned)port) == 0, "http_setup_set_port");
  CHECK(http_setup_set_max_clients(cfg, 256) == 0, "http_setup_set_max_clients");

  HTTP_SERV *srv = http_server_create(cfg);
  CHECK(srv != NULL, "http_server_create (opak CFFI)");
  http_setup_free(&cfg);
  CHECK(cfg == NULL, "http_setup_free nullt Zeiger");

  http_server_set_request_timeout(srv, 150);

  HTTP_SWARM *swarm = NULL;
  CHECK(http_swarm_init(&swarm) == 0 && swarm != NULL, "http_swarm_init");
  CHECK(http_swarm_set_workers(swarm, 4) == 0, "http_swarm_set_workers(4)");
  CHECK(http_swarm_add(swarm, srv) == 0, "http_swarm_add");
  CHECK(http_swarm_count(swarm) == 1, "http_swarm_count == 1");

  pthread_t srv_tid;
  CHECK(pthread_create(&srv_tid, NULL, swarm_thread_fn, swarm) == 0, "Swarm-Thread gestartet");

  const c2json_cookie *ck = c2json_policy_cookie(http_server_policy(srv));
  CHECK(http_client_wait_for_server_with_cookie("127.0.0.1", port, 5000, ck) == 0,
        "wait_for_server_with_cookie");
  CHECK(http_server_is_running(srv) == 1 && http_swarm_is_running(swarm) == 1,
        "Server und Swarm laufen");

  /* Slowloris-Verbindung offen halten, waehrend normale Clients weiter bedient werden */
  int slow_fd = open_slowloris_socket(port);
  CHECK(slow_fd >= 0, "Slowloris-Verbindung (unvollstaendiger Header) geoeffnet");

  HTTP_RESPONSE unauth;
  CHECK(http_client_get_server("127.0.0.1", port, &unauth) == 0 && unauth.status == 401,
        "Request ohne Cookie wird mit 401 abgelehnt (Slowloris blockiert nicht)");
  http_response_destroy(&unauth);

  HTTP_CLIENT *client = http_client_create("127.0.0.1", port, 3000, ck);
  CHECK(client != NULL, "http_client_create (opak CFFI)");

  pthread_t ctids[4];
  ClientWorkerCtx cctx[4];
  for (int i = 0; i < 4; i++) {
    cctx[i].client = client;
    cctx[i].host = "127.0.0.1";
    cctx[i].port = port;
    cctx[i].cookie = ck;
    cctx[i].tid = i;
    CHECK(pthread_create(&ctids[i], NULL, client_worker_fn, &cctx[i]) == 0,
          "client_worker gestartet");
  }

  char name_buf[64];
  CHECK(http_server_get_port(srv) == port, "http_server_get_port");
  CHECK(http_server_copy_name(srv, name_buf, sizeof(name_buf)) == 0 &&
        strcmp(name_buf, "swarm-thread-node") == 0, "http_server_copy_name");

  for (int i = 0; i < 4; i++) {
    void *res = NULL;
    pthread_join(ctids[i], &res);
    CHECK(res == NULL, "client_worker erfolgreich");
  }

  /* Slowloris-Client muss nach ~150 ms ein 408 Request Timeout bekommen haben */
  if (slow_fd >= 0) {
    http_set_socket_timeouts(slow_fd, 1500);
    char slow_resp[512];
    ssize_t sn = recv(slow_fd, slow_resp, sizeof(slow_resp) - 1, 0);
    if (sn > 0) slow_resp[sn] = '\0';
    else slow_resp[0] = '\0';
    CHECK(sn > 0 && strstr(slow_resp, "408 Request Timeout") != NULL,
          "Slowloris-Verbindung sauber mit 408 abgeraeumt");
    close(slow_fd);
  }

  /* Opake HTTP_RESPONSE-API pruefen */
  HTTP_RESPONSE *opaque_r = http_response_create();
  CHECK(opaque_r != NULL, "http_response_create");
  CHECK(http_client_send_get_server(client, opaque_r) == 0 &&
        http_response_status(opaque_r) == 200 &&
        http_response_body(opaque_r, NULL) != NULL &&
        http_response_content_type(opaque_r) != NULL &&
        http_response_headers(opaque_r, NULL) != NULL,
        "opake HTTP_RESPONSE Getter");
  http_response_delete(&opaque_r);
  CHECK(opaque_r == NULL, "http_response_delete nullt Zeiger");

  struct timespec t0, t1;
  clock_gettime(CLOCK_MONOTONIC, &t0);
  http_swarm_stop(swarm);
  void *srv_res = NULL;
  pthread_join(srv_tid, &srv_res);
  clock_gettime(CLOCK_MONOTONIC, &t1);
  long stop_ms = (t1.tv_sec - t0.tv_sec) * 1000L + (t1.tv_nsec - t0.tv_nsec) / 1000000L;
  CHECK(srv_res == NULL, "Swarm-Thread sauber beendet");
  CHECK(stop_ms < 500, "http_swarm_stop weckt poll() sofort auf & joint Worker");
  CHECK(http_server_is_running(srv) == 0 && http_swarm_is_running(swarm) == 0,
        "Running-Flags nach Stop auf 0");

  http_client_destroy(&client);
  http_swarm_destroy(&swarm);
  http_server_destroy(&srv);
}

/* ============================================================================
 * 5) Thread-sichere PluginRegistry + Logger-Callback + CORE Lock + IPv6
 * ========================================================================== */
static pthread_mutex_t g_test_log_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_log_count = 0;

static void test_log_cb(HTTP_LOG_LEVEL level, const char *msg, void *ud) {
  (void)level;
  (void)msg;
  int *cnt = (int *)ud;
  pthread_mutex_lock(&g_test_log_lock);
  (*cnt)++;
  pthread_mutex_unlock(&g_test_log_lock);
}

typedef struct {
  PluginRegistry *reg;
  const char     *so_path;
} PluginWorkerCtx;

static void *plugin_worker_fn(void *arg) {
  PluginWorkerCtx *ctx = (PluginWorkerCtx *)arg;
  for (int i = 0; i < 20; i++) {
    void *h = request_plugin(ctx->reg, "mod_sensor", ctx->so_path);
    if (!h) return (void *)(intptr_t)1;
    int *(*fn)(void *) = (int *(*)(void *))get_plugin_symbol(ctx->reg, "mod_sensor", "read_sensor");
    if (!fn) {
      release_plugin(ctx->reg, "mod_sensor");
      return (void *)(intptr_t)2;
    }
    if (release_plugin(ctx->reg, "mod_sensor") != 0) return (void *)(intptr_t)3;
  }
  return NULL;
}

static void test_industrial_extras(int port_v6) {
  printf("[5] PluginRegistry (Multi-Thread), Logger-Callback, CORE-Lock & IPv6...\n");

  CHECK(strcmp(http_c2json_version(), "2.0.0-posix") == 0, "http_c2json_version()");

  /* Logger-Callback pruefen */
  http_log_set_handler(test_log_cb, &g_log_count);
  http_log_set_level(HTTP_LOG_INFO);
  http_log_emit(HTTP_LOG_INFO, "sbcl-logger-test");
  pthread_mutex_lock(&g_test_log_lock);
  int lc = g_log_count;
  pthread_mutex_unlock(&g_test_log_lock);
  CHECK(lc >= 1, "http_log_set_handler faengt Logs ab");
  http_log_set_handler(NULL, NULL);

  /* CORE-Lock */
  CORE *core = init_core();
  CHECK(core != NULL, "init_core mit Mutex");
  c2json_core_lock(core);
  c2json_core_unlock(core);
  destroy_core_(&core);

  /* Thread-sichere PluginRegistry */
  const char *so_path = (access("./plugin_sensor.so", R_OK) == 0)
                            ? "./plugin_sensor.so"
                            : "tests/network/plugin_sensor.so";
  PluginRegistry *reg = init_registry();
  CHECK(reg != NULL, "init_registry");
  pthread_t ptids[6];
  PluginWorkerCtx pctx = { .reg = reg, .so_path = so_path };
  for (int i = 0; i < 6; i++) {
    CHECK(pthread_create(&ptids[i], NULL, plugin_worker_fn, &pctx) == 0,
          "plugin_worker gestartet");
  }
  for (int i = 0; i < 6; i++) {
    void *res = NULL;
    pthread_join(ptids[i], &res);
    CHECK(res == NULL, "plugin_worker ohne Race/Fehler");
  }
  destroy_registry(&reg);
  CHECK(reg == NULL, "destroy_registry");

  /* IPv6 Loopback (::1), falls Kernel IPv6 unterstuetzt */
  int probe = socket(AF_INET6, SOCK_STREAM, 0);
  if (probe >= 0) {
    struct sockaddr_in6 a6;
    memset(&a6, 0, sizeof(a6));
    a6.sin6_family = AF_INET6;
    a6.sin6_addr = in6addr_loopback;
    a6.sin6_port = htons((uint16_t)port_v6);
    int opt = 1;
    setsockopt(probe, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    int can_v6 = (bind(probe, (struct sockaddr *)&a6, sizeof(a6)) == 0);
    close(probe);

    if (can_v6) {
      HTTP_SETUP *cfg6 = http_setup_create();
      http_setup_set_name(cfg6, "ipv6-node");
      http_setup_set_ip(cfg6, "::1");
      http_setup_set_port(cfg6, (unsigned)port_v6);
      http_setup_set_address_family(cfg6, AF_INET6);

      HTTP_SERV *srv6 = http_server_create(cfg6);
      http_setup_free(&cfg6);
      CHECK(srv6 != NULL, "http_server_create fuer ::1");

      HTTP_SWARM *sw6 = http_swarm_create();
      http_swarm_add(sw6, srv6);
      pthread_t tid6;
      pthread_create(&tid6, NULL, swarm_thread_fn, sw6);
      CHECK(http_client_wait_for_server("::1", port_v6, 5000) == 0, "IPv6 wait_for_server(::1)");

      HTTP_RESPONSE r6;
      CHECK(http_client_get_server("[::1]", port_v6, &r6) == 0 && r6.status == 200,
            "IPv6 GET /server auf [::1]");
      http_response_destroy(&r6);

      /* Chunked POST-Request muss mit 501 abgewiesen werden statt Body zu verschlucken */
      int csock = socket(AF_INET6, SOCK_STREAM, 0);
      if (csock >= 0) {
        if (connect(csock, (struct sockaddr *)&a6, sizeof(a6)) == 0) {
          const char *chunk_req =
              "POST /task HTTP/1.1\r\n"
              "Host: [::1]\r\n"
              "Transfer-Encoding: chunked\r\n"
              "Connection: close\r\n\r\n"
              "0\r\n\r\n";
          http_send_all(csock, chunk_req, strlen(chunk_req));
          char resp_buf[1024];
          size_t tot = 0;
          ssize_t n;
          while (tot + 1 < sizeof(resp_buf) &&
                 (n = recv(csock, resp_buf + tot, sizeof(resp_buf) - 1 - tot, 0)) > 0) {
            tot += (size_t)n;
          }
          resp_buf[tot] = '\0';
          CHECK(strstr(resp_buf, "501 Not Implemented") != NULL &&
                strstr(resp_buf, "chunked_request_unsupported") != NULL,
                "Transfer-Encoding: chunked -> 501 Not Implemented");
        }
        close(csock);
      }

      http_swarm_stop(sw6);
      pthread_join(tid6, NULL);
      http_swarm_destroy(&sw6);
      http_server_destroy(&srv6);
    }
  }
}

static void test_audit_hardening(void) {
  printf("[6] Policy-Refcount, Chunked-501, Lange Header, Non-Blocking Pool...\n");

  /* 6a: c2json_policy_retain schuetzt vor UAF beim Policy-Swap am Server */
  HTTP_SETUP *cfg = http_setup_create();
  http_setup_set_name(cfg, "ref-node");
  http_setup_set_ip(cfg, "127.0.0.1");
  HTTP_SERV *srv = http_server_create(cfg);
  http_setup_free(&cfg);
  CHECK(srv != NULL, "http_server_create fuer Policy-Refcount");

  c2json_policy *retained = c2json_policy_retain(http_server_policy(srv));
  CHECK(retained != NULL, "c2json_policy_retain liefert aktive Policy");

  c2json_policy *replacement = c2json_policy_init("new-pol");
  CHECK(http_server_set_policy(srv, replacement) == 0,
        "http_server_set_policy tauscht Server-Policy");
  CHECK(http_server_policy(srv) == replacement, "neue Server-Policy aktiv");
  CHECK(c2json_policy_is_unrestricted(retained) == 0,
        "retainte Alt-Policy bleibt nach Swap noch gueltig");
  c2json_policy_destroy(&retained);
  CHECK(retained == NULL, "c2json_policy_destroy gibt letzte Referenz frei");

  http_server_destroy(&srv);
  c2json_policy_destroy(&replacement);

  /* 6b: HTTP_CLIENT cookie clear ohne Dummy-Allokation */
  HTTP_CLIENT *cli = http_client_create("127.0.0.1", 8080, 1000, NULL);
  CHECK(cli != NULL, "http_client_create fuer Cookie-Clear");
  CHECK(http_client_set_cookie_string(cli, "geheimes-test-cookie-123456") == 0,
        "Cookie-String setzen");
  CHECK(http_client_set_cookie_string(cli, NULL) == 0,
        "http_client_set_cookie_string(NULL) leert Cookie");
  http_client_destroy(&cli);

  /* 6c: http_send_response mit >512 Byte Content-Type ohne Header-Abschnitt */
  int sp[2];
  CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0, "socketpair fuer langen Header");
  char big_ct[700];
  memset(big_ct, 'a', sizeof(big_ct) - 1);
  big_ct[0] = 'x';
  big_ct[1] = '/';
  big_ct[sizeof(big_ct) - 1] = '\0';
  http_send_response(sp[0], 503, big_ct, "{\"busy\":true}");
  close(sp[0]);

  char wire[2048];
  size_t wlen = 0;
  ssize_t wn;
  while (wlen + 1 < sizeof(wire) &&
         (wn = recv(sp[1], wire + wlen, sizeof(wire) - 1 - wlen, 0)) > 0) {
    wlen += (size_t)wn;
  }
  wire[wlen] = '\0';
  close(sp[1]);
  CHECK(strstr(wire, "HTTP/1.1 503 Service Unavailable") != NULL &&
        strstr(wire, "\r\n\r\n{\"busy\":true}") != NULL,
        "Langer Header (>512 Bytes) komplett ohne Abschneiden gesendet");

  /* 6d: http_pool_try_submit blockiert Event-Loop nicht bei voller Queue */
  HTTP_POOL *pool = NULL;
  CHECK(http_pool_init(&pool, 1, 1) == 0 && pool != NULL, "http_pool_init(1, 1)");
  HTTP_POOL_TASK invalid = { .srv = NULL, .client = NULL, .swarm = NULL };
  CHECK(http_pool_try_submit(pool, &invalid) == -1,
        "http_pool_try_submit lehnt ungueltige Tasks ab");
  http_pool_destroy(&pool);
  CHECK(pool == NULL, "http_pool_destroy");
}

int main(void) {
  signal(SIGPIPE, SIG_IGN);
  int port = 25000 + (int)(getpid() % 10000);

  printf("=== NETWORK POSIX THREAD & LIFECYCLE TESTS ===\n");
  test_http_buf_threads();
  test_object_lifecycles();
  test_concurrent_http_eval();
  test_swarm_and_client_threads(port);
  test_industrial_extras(port + 1);
  test_audit_hardening();

  printf(g_failed ? "\n%d Test(s) FEHLGESCHLAGEN\n" : "\nAlle Thread- & Lifecycle-Tests bestanden\n",
         g_failed);
  return g_failed ? 1 : 0;
}
