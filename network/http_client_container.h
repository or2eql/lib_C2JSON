#ifndef C2JSON_B_HTTP_CLIENT_CONTAINER_H
#define C2JSON_B_HTTP_CLIENT_CONTAINER_H

#include "c2json.h"
#include "http_client.h"

/*****************************************************************************
 * H T T P - C L I E N T   als c2json-Container / GEN-Funktionen
 *
 * Gleicher Stil wie containerfunc.c/.h: Die Parameter liegen in einem
 * c2json-Container und werden per getf_obj() typsicher herausgeholt.
 * Die Funktionen koennen 1:1 in containerfunc.h/.c uebernommen werden
 * (einzige Abhaengigkeit: http_client.h/.c + c2json).
 *
 * GEN-Layout (wie bei test3_wrapper):   [ret] [@name] [ args-Container ]
 *   Format fuer getf_obj:   "S%$%$S" + Argumentformat
 *
 *   action_http_client_get             args: host(s) port(i) path(s)
 *   action_http_client_post            args: host(s) port(i) path(s) body(s)
 *   action_http_client_request         args: host(s) port(i) method(s) path(s) body(s)
 *   action_http_client_server_info     args: host(s) port(i)              GET  /server
 *   action_http_client_server_config   args: host(s) port(i) body(s)      POST /server/config
 *   action_http_client_task            args: host(s) port(i) body(s)      POST /task
 *   action_http_client_quit            args: host(s) port(i)              GET  /quit
 *   action_http_client_wait            args: host(s) port(i) timeout_ms(i)   (<= 0 -> Default)
 *
 * Keine globalen/statischen Variablen: Das Ergebnis liegt im uebergebenen GEN
 * selbst (Ticket in dessen Sphaere) und wird mit destroy_core_(gen) freigegeben.
 *
 * char**-Aktionen liefern den Response-Body.  Der Puffer gehoert dem GEN und
 * bleibt bis zum naechsten Aufruf auf DEMSELBEN GEN gueltig - NICHT
 * freigeben.  Bei Fehlern (ungueltige Parameter, Netzwerk) steht dort
 *   {"error": "invalid_parameters"}                        bzw.
 *   {"error": "request_failed", "code": <http_client-Code>}
 * Der HTTP-Status der letzten Aktion auf einem GEN: http_client_last_status(gen).
 * int*-Aktionen liefern 0 = Erfolg, sonst den http_client-Fehlercode
 * (-100 = ungueltige Parameter). Gleiche Lebensdauer wie bei char**.
 * Mit gen == NULL liefern die Aktionen konstante Fehler-Ergebnisse (read-only,
 * nicht freigeben).
 *
 * Threads: Aufrufe auf verschiedenen GENs sind voneinander unabhaengig; ein
 * einzelnes GEN darf nicht gleichzeitig aus mehreren Threads benutzt werden.
 ****************************************************************************/

#define HTTP_CLIENT_PARAM_ERROR (-100)

/* ---- Request-Container: {host, port, method, path, body, timeout_ms} ---- */
/* body darf NULL sein (-> ""); timeout_ms <= 0 -> Default.  NULL bei Fehler. */
OBJ *create_http_request_container(const char *host, int port, const char *method,
                                   const char *path, const char *body, int timeout_ms);

/* Fuehrt den Container aus. Rueckgabe wie http_client_request()
 * (HTTP_CLIENT_PARAM_ERROR bei kaputtem Container); bei 0 muss
 * http_response_free(resp) aufgerufen werden. */
int dispatch_http_request_container(OBJ *req, HTTP_RESPONSE *resp);
int dispatch_http_request_container_with_cookie(OBJ *req,
                                                const c2json_cookie *cookie,
                                                HTTP_RESPONSE *resp);

/* Response als Container {status, content_type, body}. NULL bei Fehler.
 * Freigabe mit destroy_core_((CORE **)&obj). */
OBJ *create_http_response_container(const HTTP_RESPONSE *resp);

/* HTTP-Status der letzten char**-/int*-Aktion auf diesem GEN
 * (0 = keine Antwort erhalten bzw. gen == NULL). */
int http_client_last_status(GEN *gen);

/* ---- GEN-Aktionen (Signatur: GEN* -> Rueckgabe) ---- */
char **action_http_client_get(GEN *gen);
char **action_http_client_post(GEN *gen);
char **action_http_client_request(GEN *gen);
char **action_http_client_server_info(GEN *gen);
char **action_http_client_server_config(GEN *gen);
char **action_http_client_task(GEN *gen);
int *action_http_client_quit(GEN *gen);
int *action_http_client_wait(GEN *gen);

#endif /* C2JSON_B_HTTP_CLIENT_CONTAINER_H */
