#ifndef C2JSON_B_HTTP_CLIENT_H
#define C2JSON_B_HTTP_CLIENT_H

#include <pthread.h>
#include <stddef.h>
#include "../c2json/policy.h"

/*****************************************************************
 * H T T P - C L I E N T                                         *
 *                                                               *
 * Thread-sicherer, blockierender HTTP/1.1-Client (IPv4) mit     *
 * POSIX-Lebenszyklus (init/destroy) fuer HTTP_CLIENT und        *
 * HTTP_RESPONSE.  Keine Abhaengigkeit zu c2json, state-machine  *
 * oder hotplugging -> http_client.c + http_buf.c + policy.c.    *
 *                                                               *
 * Rueckgabewerte von http_client_request() & Co.:               *
 *    0  Erfolg (HTTP-Status steht in resp->status)              *
 *   -1  ungueltige Argumente                                    *
 *   -2  Host nicht aufloesbar / keine gueltige IPv4             *
 *   -3  Verbindungsaufbau fehlgeschlagen (oder Timeout)         *
 *   -4  Request zu gross / OOM beim Aufbau                      *
 *   -5  Senden fehlgeschlagen                                   *
 *   -6  Timeout beim Lesen der Antwort                          *
 *   -7  Antwort ist kein gueltiges HTTP/1.x                     *
 *   -8  OOM beim Lesen der Antwort                              *
 *   -9  Antwort groesser als HTTP_CLIENT_MAX_RESPONSE           *
 ****************************************************************/

#define HTTP_CLIENT_DEFAULT_TIMEOUT_MS 5000
#define HTTP_CLIENT_MAX_HEADER_LEN     (64u * 1024u)
#define HTTP_CLIENT_MAX_RESPONSE       (16u * 1024u * 1024u) /* 16 MiB */

typedef struct http_response {
  int    status;            /* z. B. 200, 400, 401, 403, 404, 500             */
  char  *body;              /* malloc(), immer NUL-terminiert ("" falls leer) */
  size_t body_len;          /* Laenge ohne abschliessendes NUL                */
  char  *content_type;      /* malloc() oder NULL, wenn der Header fehlt      */
  char  *headers;           /* malloc(), Statuszeile + Header inkl. \r\n\r\n  */
  size_t headers_len;       /* Laenge ohne abschliessendes NUL                */
} HTTP_RESPONSE;

typedef struct http_client_config {
  const char          *host;        /* optionaler Default-Host               */
  int                  port;        /* optionaler Default-Port (0 = keiner)  */
  int                  timeout_ms;  /* <= 0 -> HTTP_CLIENT_DEFAULT_TIMEOUT_MS*/
  const c2json_cookie *cookie;      /* optionales Cookie (geborgt)           */
} HTTP_CLIENT_CONFIG;

typedef struct http_client {
  pthread_mutex_t      lock;
  int                  lock_initialized;
  char                *default_host;
  int                  default_port;
  int                  timeout_ms;
  c2json_cookie       *owned_cookie;
  const c2json_cookie *cookie_ref;
} HTTP_CLIENT;

/* ---- Response-Lebenszyklus & CFFI-Zugriffe ---- */
int            http_response_init(HTTP_RESPONSE *resp);
void           http_response_destroy(HTTP_RESPONSE *resp);
void           http_response_free(HTTP_RESPONSE *resp);
HTTP_RESPONSE *http_response_create(void);
void           http_response_delete(HTTP_RESPONSE **resp);
int            http_response_status(const HTTP_RESPONSE *resp);
const char    *http_response_body(const HTTP_RESPONSE *resp, size_t *out_len);
const char    *http_response_content_type(const HTTP_RESPONSE *resp);
const char    *http_response_headers(const HTTP_RESPONSE *resp, size_t *out_len);

/* ---- Thread-sicheres Client-Objekt (POSIX init/destroy & opakes CFFI-Handle) ---- */
int          http_client_init(HTTP_CLIENT **client, const HTTP_CLIENT_CONFIG *config);
HTTP_CLIENT *http_client_create(const char *host, int port, int timeout_ms,
                                const c2json_cookie *cookie);
void         http_client_destroy(HTTP_CLIENT **client);
int  http_client_set_cookie(HTTP_CLIENT *client, const c2json_cookie *cookie);
int  http_client_set_cookie_string(HTTP_CLIENT *client, const char *secret);
int  http_client_set_timeout(HTTP_CLIENT *client, int timeout_ms);
int  http_client_set_target(HTTP_CLIENT *client, const char *host, int port);

int  http_client_send(HTTP_CLIENT *client, const char *method,
                      const char *host, int port, const char *path,
                      const char *body, int timeout_ms, HTTP_RESPONSE *resp);
int  http_client_send_get(HTTP_CLIENT *client, const char *path, HTTP_RESPONSE *resp);
int  http_client_send_post(HTTP_CLIENT *client, const char *path,
                           const char *json_body, HTTP_RESPONSE *resp);
int  http_client_send_get_server(HTTP_CLIENT *client, HTTP_RESPONSE *resp);
int  http_client_send_post_server_config(HTTP_CLIENT *client,
                                         const char *json_body, HTTP_RESPONSE *resp);
int  http_client_send_post_task(HTTP_CLIENT *client, const char *json_body,
                                HTTP_RESPONSE *resp);
int  http_client_send_quit(HTTP_CLIENT *client);
int  http_client_send_wait(HTTP_CLIENT *client, int timeout_ms);

/* ---- Zustandslose Request-Funktionen (alle thread-sicher) ---- */
int http_client_request_with_cookie(const char *method, const char *host, int port,
                                    const char *path, const char *body,
                                    int timeout_ms, const c2json_cookie *cookie,
                                    HTTP_RESPONSE *resp);
int http_client_request(const char *method, const char *host, int port,
                        const char *path, const char *body, int timeout_ms,
                        HTTP_RESPONSE *resp);

int http_client_get(const char *host, int port, const char *path,
                    HTTP_RESPONSE *resp);
int http_client_post(const char *host, int port, const char *path,
                     const char *json_body, HTTP_RESPONSE *resp);

/* Komfort-Funktionen fuer die Routen des c2json-Servers */
int http_client_get_server(const char *host, int port, HTTP_RESPONSE *resp);
int http_client_post_server_config(const char *host, int port,
                                   const char *json_body, HTTP_RESPONSE *resp);
int http_client_post_task(const char *host, int port,
                          const char *json_body, HTTP_RESPONSE *resp);
int http_client_quit(const char *host, int port);
int http_client_quit_with_cookie(const char *host, int port,
                                 const c2json_cookie *cookie);

/* Pollt GET /server bis der Server antwortet (0) oder timeout_ms ablaeuft (-1). */
int http_client_wait_for_server(const char *host, int port, int timeout_ms);
int http_client_wait_for_server_with_cookie(const char *host, int port,
                                            int timeout_ms,
                                            const c2json_cookie *cookie);

/* Einfache Textsuche im Body (strstr): Zeiger auf Fundstelle oder NULL. */
const char *http_response_find(const HTTP_RESPONSE *resp, const char *needle);

#endif /* C2JSON_B_HTTP_CLIENT_H */
