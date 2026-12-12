/* Test fuer http_client + http_client_container gegen den c2json_server.
 * Startet ./c2json_server als Kindprozess (Port 8080), prueft die Client-API
 * und beendet den Server per /quit. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include "http_client.h"
#include "http_client_container.h"

#define HOST "127.0.0.1"
#define PORT 8080

static int failed = 0;
#define CHECK(cond, msg) do { \
  if (cond) printf("  [ok]   %s\n", msg); \
  else { printf("  [FAIL] %s\n", msg); failed++; } \
} while (0)

int main(void) {
  pid_t pid = fork();
  if (pid == 0) {
    freopen("/dev/null", "w", stdout);
    execl("./c2json_server", "c2json_server", (char *)NULL);
    _exit(127);
  }

  printf("--- HTTP-Client Test ---\n");

  /* Fehlerfaelle ohne Server (Port 1 ist garantiert zu) */
  HTTP_RESPONSE r;
  CHECK(http_client_request("GET", HOST, 1, "/", NULL, 300, &r) != 0, "Verbindung zu geschlossenem Port schlaegt fehl");
  CHECK(http_client_request(NULL, HOST, PORT, "/", NULL, 300, &r) != 0, "NULL-Methode wird abgelehnt");

  CHECK(http_client_wait_for_server(HOST, PORT, 5000) == 0, "wait_for_server");

  /* Low-Level API */
  CHECK(http_client_get_server(HOST, PORT, &r) == 0, "GET /server");
  if (r.body) {
    CHECK(r.status == 200, "Status 200");
    CHECK(r.body_len == strlen(r.body), "body_len konsistent");
    http_response_free(&r);
  }
  CHECK(http_client_get(HOST, PORT, "/gibt-es-nicht", &r) == 0, "GET unbekannte Route");
  CHECK(r.status == 404 || r.status == 400, "Fehlerstatus fuer unbekannte Route");
  http_response_free(&r);

  /* Container-API */
  OBJ *req = create_http_request_container(HOST, PORT, "GET", "/server", NULL, 2000);
  CHECK(req != NULL, "create_http_request_container");
  if (req) {
    CHECK(dispatch_http_request_container(req, &r) == 0, "dispatch_http_request_container");
    OBJ *resp = create_http_response_container(&r);
    CHECK(resp != NULL, "create_http_response_container");
    if (resp) destroy_core_((CORE **)&resp);
    http_response_free(&r);
    destroy_core_((CORE **)&req);
  }
  CHECK(dispatch_http_request_container(NULL, &r) == HTTP_CLIENT_PARAM_ERROR, "dispatch mit NULL -> PARAM_ERROR");

  /* Quit */
  CHECK(http_client_quit(HOST, PORT) == 0, "GET /quit");

  int st = 0;
  waitpid(pid, &st, 0);
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "Server beendet sich sauber");

  printf(failed ? "\n%d Test(s) FEHLGESCHLAGEN\n" : "\nAlle Tests bestanden\n", failed);
  return failed ? 1 : 0;
}
