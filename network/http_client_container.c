#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "http_client_container.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*****************************************************************************
 * Interne Helfer
 ****************************************************************************/
/* Atom (String) bauen und in den Container einhaengen; Speicher gehoert dem
 * Container (Sphere).  0 = ok, -1 = Fehler (nichts leakt). */
static int add_str(OBJ *own, const char *key, const char *val) {
  ATOM *a = init_atom();
  char *s = strdup(val ? val : "");
  if (!a || !s) {
    free(s);
    if (a) a->REM_ATOM(&a);
    return -1;
  }
  if (register_in_sphere((CORE *)own, s) != 0) {
    free(s);
    a->REM_ATOM(&a);
    return -1;
  }
  if (a->SETF_ATOM(a, ID_STR, (char *)key, s) != 0 || atom_ins_next(own, own->tail, a) <= 0) {
    a->REM_ATOM(&a);
    return -1;
  }
  return 0;
}

static int add_int(OBJ *own, const char *key, int val) {
  ATOM *a = init_atom();
  int *p = malloc(sizeof(int));
  if (!a || !p) {
    free(p);
    if (a) a->REM_ATOM(&a);
    return -1;
  }
  *p = val;
  if (register_in_sphere((CORE *)own, p) != 0) {
    free(p);
    a->REM_ATOM(&a);
    return -1;
  }
  if (a->SETF_ATOM(a, ID_INT, (char *)key, p) != 0 || atom_ins_next(own, own->tail, a) <= 0) {
    a->REM_ATOM(&a);
    return -1;
  }
  return 0;
}

/*****************************************************************************
 * Ergebnis-Slot pro GEN (keine globalen/statischen Variablen)
 *
 * Die char**-/int*-Aktionen muessen einen Zeiger zurueckgeben, der nach dem
 * Return noch lebt.  Dieser Speicher gehoert dem GEN-Container selbst: der Slot
 * haengt als eigenes Ticket ("@http_result") in der Sphaere des GEN und wird mit
 * destroy_core_() freigegeben.  Jeder weitere Aufruf auf demselben GEN ersetzt
 * den Slot (wie bisher: Zeiger gilt bis zum naechsten Aufruf).  Verschiedene
 * GENs teilen sich nichts -> Aufrufe auf unterschiedlichen GENs sind unabhaengig.
 *
 * Ohne GEN (NULL) bzw. bei OOM liefern die Aktionen Zeiger auf konstante,
 * schreibgeschuetzte Fehler-Slots (kein veraenderlicher Zustand).
 ****************************************************************************/
#define SLOT_TICKET "@http_result"

typedef struct {
  char *text;       /* MUSS erstes Feld sein: char** == &slot->text            */
  int code;         /* int*-Aktionen: &slot->code                              */
  int http_status;  /* HTTP-Status der letzten Aktion, 0 = keine Antwort       */
  /* bei dynamischen Slots folgt direkt dahinter der Text (text -> slot + 1)   */
} HTTP_CLIENT_SLOT;

static const HTTP_CLIENT_SLOT SLOT_PARAM     = {(char *)"{\"error\": \"invalid_parameters\"}", HTTP_CLIENT_PARAM_ERROR, 0};
static const HTTP_CLIENT_SLOT SLOT_OOM       = {(char *)"{\"error\": \"out_of_memory\"}", -8, 0};

static ATOM *find_slot_ticket(CORE *core) {
  CORE_INSTANCE *inst = core->member[TYP_CORE].Instance.Icore;
  if (inst == NULL || inst->sphere == NULL) return NULL;
  for (ATOM *t = inst->sphere->head; t != NULL; t = t->next) {
    if (t->elmt && t->elmt->name_value && t->elmt->tail && t->elmt->tail->data &&
        strcmp(t->elmt->name_value, SLOT_TICKET) == 0)
      return t;
  }
  return NULL;
}

/* Legt den Slot im GEN ab (ersetzt den alten). NULL bei Fehler. */
static HTTP_CLIENT_SLOT *slot_put(GEN *gen, const char *text, int code, int http_status) {
  if (gen == NULL) return NULL;
  CORE *core = (CORE *)gen;
  CORE_INSTANCE *inst = core->member[TYP_CORE].Instance.Icore;
  if (inst == NULL) return NULL;

  if (text == NULL) text = "";
  size_t n = strlen(text);
  HTTP_CLIENT_SLOT *s = malloc(sizeof(*s) + n + 1);
  if (s == NULL) return NULL;
  s->text = (char *)(s + 1);
  memcpy(s->text, text, n + 1);
  s->code = code;
  s->http_status = http_status;

  ATOM *t = find_slot_ticket(core);
  if (t != NULL) {                       /* vorhandenen Slot ersetzen */
    free(t->elmt->tail->data);
    t->elmt->tail->data = s;
    return s;
  }

  if (inst->sphere == NULL && init_obj(&inst->sphere, "@sphere") != 0) {
    free(s);
    return NULL;
  }
  t = init_atom();
  if (t == NULL) {
    free(s);
    return NULL;
  }
  if (t->SETF_ATOM(t, 4, SLOT_TICKET, s) != 0 ||
      atom_ins_next(inst->sphere, inst->sphere->tail, t) <= 0) {
    t->REM_ATOM(&t);
    free(s);
    return NULL;
  }
  return s;
}

int http_client_last_status(GEN *gen) {
  if (gen == NULL) return 0;
  ATOM *t = find_slot_ticket((CORE *)gen);
  return t ? ((HTTP_CLIENT_SLOT *)t->elmt->tail->data)->http_status : 0;
}

static char **ret_text(GEN *gen, const char *text, int http_status) {
  HTTP_CLIENT_SLOT *s = slot_put(gen, text, 0, http_status);
  if (s) return &s->text;
  return (char **)&(gen ? &SLOT_OOM : &SLOT_PARAM)->text;
}

static int *ret_code(GEN *gen, int code, int http_status) {
  HTTP_CLIENT_SLOT *s = slot_put(gen, "", code, http_status);
  if (s) return &s->code;
  return (int *)&(gen ? &SLOT_OOM : &SLOT_PARAM)->code;
}

static char **fail_params(GEN *gen) {
  return ret_text(gen, "{\"error\": \"invalid_parameters\"}", 0);
}

static char **fail_request(GEN *gen, int code) {
  char buf[96];
  snprintf(buf, sizeof(buf), "{\"error\": \"request_failed\", \"code\": %d}", code);
  return ret_text(gen, buf, 0);
}

static int valid_target(const char *host, int port) {
  return host != NULL && host[0] != '\0' && port > 0 && port <= 65535;
}

/* Gemeinsamer Pfad aller char**-Aktionen. Gibt host/method/path/body frei. */
static char **finish_request(GEN *gen, char *method, char *host, int port, char *path,
                             char *body, int timeout_ms) {
  char **ret;
  if (!valid_target(host, port) || method == NULL || path == NULL) {
    ret = fail_params(gen);
  } else {
    const c2json_policy *pol = c2json_gen_get_policy(gen);
    const c2json_cookie *ck = pol ? c2json_policy_cookie(pol) : NULL;
    HTTP_RESPONSE r;
    int rc = http_client_request_with_cookie(method, host, port, path, body,
                                             timeout_ms, ck, &r);
    if (rc == 0) {
      ret = ret_text(gen, r.body, r.status);
      http_response_free(&r);
    } else {
      ret = fail_request(gen, rc);
    }
  }
  free(method);
  free(host);
  free(path);
  free(body);
  return ret;
}

/*****************************************************************************
 * Request-/Response-Container
 ****************************************************************************/
OBJ *create_http_request_container(const char *host, int port, const char *method,
                                   const char *path, const char *body, int timeout_ms) {
  if (host == NULL || method == NULL || path == NULL) return NULL;

  OBJ *req = NULL;
  if (init_obj(&req, "HTTP_CLIENT_REQ") != 0) return NULL;

  if (add_str(req, "host", host) != 0 || add_int(req, "port", port) != 0 ||
      add_str(req, "method", method) != 0 || add_str(req, "path", path) != 0 ||
      add_str(req, "body", body) != 0 || add_int(req, "timeout_ms", timeout_ms) != 0) {
    destroy_core_((CORE **)&req);
    return NULL;
  }
  return req;
}

int dispatch_http_request_container_with_cookie(OBJ *req,
                                                const c2json_cookie *cookie,
                                                HTTP_RESPONSE *resp) {
  if (req == NULL || resp == NULL) return HTTP_CLIENT_PARAM_ERROR;

  char *host = NULL, *method = NULL, *path = NULL, *body = NULL;
  int port = 0, timeout_ms = 0;

  int rc = getf_obj(req, "S%s%i%s%s%s%i", &host, &port, &method, &path, &body, &timeout_ms);
  if (rc != 0 || !valid_target(host, port) || method == NULL || path == NULL) {
    rc = HTTP_CLIENT_PARAM_ERROR;
  } else {
    rc = http_client_request_with_cookie(method, host, port, path, body,
                                         timeout_ms, cookie, resp);
  }
  free(host);
  free(method);
  free(path);
  free(body);
  return rc;
}

int dispatch_http_request_container(OBJ *req, HTTP_RESPONSE *resp) {
  return dispatch_http_request_container_with_cookie(req, NULL, resp);
}

OBJ *create_http_response_container(const HTTP_RESPONSE *resp) {
  if (resp == NULL) return NULL;

  OBJ *out = NULL;
  if (init_obj(&out, "HTTP_CLIENT_RESP") != 0) return NULL;

  if (add_int(out, "status", resp->status) != 0 ||
      add_str(out, "content_type", resp->content_type) != 0 ||
      add_str(out, "body", resp->body) != 0) {
    destroy_core_((CORE **)&out);
    return NULL;
  }
  return out;
}

/*****************************************************************************
 * GEN-Aktionen   (Layout: [ret] [@name] [args])  ->  "S%$%$S..."
 ****************************************************************************/
char **action_http_client_get(GEN *gen) {
  char *host = NULL, *path = NULL;
  int port = 0;
  if (gen == NULL || getf_obj((OBJ *)gen, "S%$%$S%s%i%s", &host, &port, &path) != 0) {
    free(host);
    free(path);
    return fail_params(gen);
  }
  return finish_request(gen, strdup("GET"), host, port, path, NULL, 0);
}

char **action_http_client_post(GEN *gen) {
  char *host = NULL, *path = NULL, *body = NULL;
  int port = 0;
  if (gen == NULL || getf_obj((OBJ *)gen, "S%$%$S%s%i%s%s", &host, &port, &path, &body) != 0) {
    free(host);
    free(path);
    free(body);
    return fail_params(gen);
  }
  return finish_request(gen, strdup("POST"), host, port, path, body, 0);
}

char **action_http_client_request(GEN *gen) {
  char *host = NULL, *method = NULL, *path = NULL, *body = NULL;
  int port = 0;
  if (gen == NULL ||
      getf_obj((OBJ *)gen, "S%$%$S%s%i%s%s%s", &host, &port, &method, &path, &body) != 0) {
    free(host);
    free(method);
    free(path);
    free(body);
    return fail_params(gen);
  }
  return finish_request(gen, method, host, port, path, body, 0);
}

char **action_http_client_server_info(GEN *gen) {
  char *host = NULL;
  int port = 0;
  if (gen == NULL || getf_obj((OBJ *)gen, "S%$%$S%s%i", &host, &port) != 0) {
    free(host);
    return fail_params(gen);
  }
  return finish_request(gen, strdup("GET"), host, port, strdup("/server"), NULL, 0);
}

char **action_http_client_server_config(GEN *gen) {
  char *host = NULL, *body = NULL;
  int port = 0;
  if (gen == NULL || getf_obj((OBJ *)gen, "S%$%$S%s%i%s", &host, &port, &body) != 0) {
    free(host);
    free(body);
    return fail_params(gen);
  }
  return finish_request(gen, strdup("POST"), host, port, strdup("/server/config"), body, 0);
}

char **action_http_client_task(GEN *gen) {
  char *host = NULL, *body = NULL;
  int port = 0;
  if (gen == NULL || getf_obj((OBJ *)gen, "S%$%$S%s%i%s", &host, &port, &body) != 0) {
    free(host);
    free(body);
    return fail_params(gen);
  }
  return finish_request(gen, strdup("POST"), host, port, strdup("/task"), body, 0);
}

int *action_http_client_quit(GEN *gen) {
  char *host = NULL;
  int port = 0, status, http_status = 0;

  if (gen == NULL || getf_obj((OBJ *)gen, "S%$%$S%s%i", &host, &port) != 0 ||
      !valid_target(host, port)) {
    status = HTTP_CLIENT_PARAM_ERROR;
  } else {
    const c2json_policy *pol = c2json_gen_get_policy(gen);
    const c2json_cookie *ck = pol ? c2json_policy_cookie(pol) : NULL;
    status = http_client_quit_with_cookie(host, port, ck);
    if (status == 0) http_status = 200;
  }
  free(host);
  return ret_code(gen, status, http_status);
}

int *action_http_client_wait(GEN *gen) {
  char *host = NULL;
  int port = 0, timeout_ms = 0, status;

  if (gen == NULL || getf_obj((OBJ *)gen, "S%$%$S%s%i%i", &host, &port, &timeout_ms) != 0 ||
      !valid_target(host, port)) {
    status = HTTP_CLIENT_PARAM_ERROR;
  } else {
    const c2json_policy *pol = c2json_gen_get_policy(gen);
    const c2json_cookie *ck = pol ? c2json_policy_cookie(pol) : NULL;
    if (timeout_ms <= 0) timeout_ms = HTTP_CLIENT_DEFAULT_TIMEOUT_MS;
    status = http_client_wait_for_server_with_cookie(host, port, timeout_ms, ck);
  }
  free(host);
  return ret_code(gen, status, 0);
}
