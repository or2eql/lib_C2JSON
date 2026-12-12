#ifndef C2JSON_HTTP_01_H
#define C2JSON_HTTP_01_H

#include <cjson/cJSON.h>

#include "http_buf.h"
#include "http_client.h"
#include "http_routes.h"
#include "http_server.h"

/*****************************************************
 * H T T P  C L I E N T  (cJSON-Kompatibilitaets-API)
 ****************************************************/
#define HTTP01_MAX_HEADER_LEN HTTP_CLIENT_MAX_HEADER_LEN
#define HTTP01_MAX_BODY_LEN   HTTP_CLIENT_MAX_RESPONSE
#define HTTP01_TIMEOUT_SEC    5

const char *http_c2json_version(void);

typedef struct {
  int    status;       /* HTTP-Statuscode (z.B. 200) */
  char  *headers;      /* Statuszeile + Header inkl. abschliessendem \r\n\r\n */
  size_t headers_len;
  char  *body;         /* dekodierter Body, immer NUL-terminiert */
  size_t body_len;
  cJSON *json;         /* geparster Body oder NULL, falls kein gueltiges JSON */
} HTTP01_RESPONSE;

int  http01_response_init(HTTP01_RESPONSE *res);
void http01_response_destroy(HTTP01_RESPONSE *res);
void http01_response_free(HTTP01_RESPONSE *res);

/* Rueckgabe: 0 = ok, <0 = Fehler
 *  -1 ungueltige Argumente   -2 ungueltige IP     -3 connect fehlgeschlagen
 *  -4 Request/Cookie ungueltig oder kein Speicher -5 Senden fehlgeschlagen
 *  -6 kein Speicher (Response)  -7 Lesefehler/Timeout/vorzeitiges Ende
 *  -8 Response-Header ungueltig/zu lang           -9 Payload kein gueltiges JSON
 * -10 Response-Body zu gross */
int http01_post(const char *ip, int port, const char *endpoint,
                const char *json_payload, HTTP01_RESPONSE *res);
int http01_post_with_cookie(const char *ip, int port, const char *endpoint,
                            const char *json_payload, const c2json_cookie *cookie,
                            HTTP01_RESPONSE *res);

int http01_post_cjson(const char *ip, int port, const char *endpoint,
                      const cJSON *payload, HTTP01_RESPONSE *res);
int http01_post_cjson_with_cookie(const char *ip, int port, const char *endpoint,
                                  const cJSON *payload, const c2json_cookie *cookie,
                                  HTTP01_RESPONSE *res);

/* Legacy-kompatibel: schreibt Header + Body (gekuerzt auf buffer_size-1) in
 * response_buffer. Rueckgabecodes wie bei http01_post(). */
int http_post_task(const char *ip, int port, const char *endpoint,
                   const char *json_payload, char *response_buffer,
                   size_t buffer_size);
int http_post_task_with_cookie(const char *ip, int port, const char *endpoint,
                               const char *json_payload,
                               const c2json_cookie *cookie,
                               char *response_buffer, size_t buffer_size);
#define http_post_task_01 http_post_task

#endif /* C2JSON_HTTP_01_H */
