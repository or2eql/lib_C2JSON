#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "http_internal.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const ABSTRACT_STATE_INTERFACE http_eval_vtable = { .execute_state = eval_ast_step };

static void c2json_add_str(OBJ *obj, const char *key, const char *val) {
  ATOM *a = init_atom();
  if (!a) return;
  char *val_copy = strdup(val ? val : "");
  if (!val_copy) {
    a->REM_ATOM(&a);
    return;
  }
  if (register_in_sphere((CORE *)obj, val_copy) != 0) {
    free(val_copy);
    a->REM_ATOM(&a);
    return;
  }
  if (a->SETF_ATOM(a, ID_STR, (char *)key, val_copy) != 0 ||
      obj->contain[TYP_OBJ].Method.Mobject->atom_next(obj, obj->tail, a) <= 0) {
    a->REM_ATOM(&a);
  }
}

static void c2json_add_int(OBJ *obj, const char *key, int val) {
  ATOM *a = init_atom();
  if (!a) return;
  int *val_ptr = malloc(sizeof(int));
  if (!val_ptr) {
    a->REM_ATOM(&a);
    return;
  }
  *val_ptr = val;
  if (register_in_sphere((CORE *)obj, val_ptr) != 0) {
    free(val_ptr);
    a->REM_ATOM(&a);
    return;
  }
  if (a->SETF_ATOM(a, ID_INT, (char *)key, val_ptr) != 0 ||
      obj->contain[TYP_OBJ].Method.Mobject->atom_next(obj, obj->tail, a) <= 0) {
    a->REM_ATOM(&a);
  }
}

char *server_to_c2json_string(HTTP_SERV *srv) {
  if (!srv) return NULL;

  pthread_mutex_lock(&srv->state_lock);
  char *name_copy = strdup(srv->name_sock ? srv->name_sock : "unnamed");
  char *ip_copy = strdup(srv->ip_address ? srv->ip_address : "0.0.0.0");
  int dport = srv->dport;
  int fd_sock = srv->fd_create_sock;
  int running = srv->running;
  int poll_count = srv->poll_count;
  int poll_capacity = srv->poll_capacity;
  pthread_mutex_unlock(&srv->state_lock);

  if (!name_copy || !ip_copy) {
    free(name_copy);
    free(ip_copy);
    return NULL;
  }

  OBJ *srv_obj = NULL;
  if (init_obj(&srv_obj, "HTTP_SERVER") != 0) {
    free(name_copy);
    free(ip_copy);
    return NULL;
  }

  c2json_add_str(srv_obj, "name_sock", name_copy);
  c2json_add_str(srv_obj, "ip_address", ip_copy);
  c2json_add_int(srv_obj, "dport", dport);
  c2json_add_int(srv_obj, "fd_create_sock", fd_sock);
  c2json_add_int(srv_obj, "running", running);
  c2json_add_int(srv_obj, "poll_count", poll_count);
  c2json_add_int(srv_obj, "poll_capacity", poll_capacity);

  char *json_output = obj_to_json_string(srv_obj);
  destroy_core_((CORE **)&srv_obj);
  free(name_copy);
  free(ip_copy);
  return json_output;
}

int update_server_from_c2json(HTTP_SERV *srv, const char *json_body) {
  if (!srv || !json_body) return -1;

  cJSON *root = http_cjson_parse(json_body);
  if (!root) return -2;
  if (!cJSON_IsObject(root)) {
    http_cjson_delete(root);
    return -2;
  }

  int has_port = 0;
  int new_port = 0;
  const cJSON *dport = cJSON_GetObjectItemCaseSensitive(root, "dport");
  if (cJSON_IsNumber(dport) && dport->valuedouble == (double)(int)dport->valuedouble) {
    int port = (int)dport->valuedouble;
    if (port > 0 && port <= 65535) {
      has_port = 1;
      new_port = port;
    }
  }

  char *new_name = NULL;
  const cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name_sock");
  if (cJSON_IsString(name) && name->valuestring) {
    new_name = strdup(name->valuestring);
    if (!new_name) {
      http_cjson_delete(root);
      return -3;
    }
  }

  char *old_name = NULL;
  pthread_mutex_lock(&srv->state_lock);
  if (has_port) srv->dport = new_port;
  if (new_name) {
    old_name = srv->name_sock;
    srv->name_sock = new_name;
  }
  pthread_mutex_unlock(&srv->state_lock);

  free(old_name);
  http_cjson_delete(root);
  return 0;
}

static int copy_active_cookie(HTTP_SERV *srv, char *buf, size_t size) {
  if (!srv || !buf || size < C2JSON_COOKIE_MAX_LEN + 1) return 0;
  int has_cookie = 0;

  pthread_mutex_lock(&srv->state_lock);
  if (srv->policy &&
      c2json_cookie_copy(c2json_policy_cookie(srv->policy), buf, size) == 0) {
    has_cookie = 1;
  } else if (srv->cookie && *srv->cookie) {
    size_t len = strlen(srv->cookie);
    if (len < size) {
      memcpy(buf, srv->cookie, len + 1);
      has_cookie = 1;
    }
  }
  pthread_mutex_unlock(&srv->state_lock);

  return has_cookie;
}

/* Prueft X-C2JSON-Cookie im Header-Teil in konstanter Zeit via http_header_get(). */
static int request_has_cookie(const char *raw, const char *cookie) {
  const char *hdr_end = strstr(raw, "\r\n\r\n");
  size_t hlen = hdr_end ? (size_t)(hdr_end - raw) : strlen(raw);
  const char *v = NULL;
  size_t vl = 0;

  if (!http_header_get(raw, hlen, C2JSON_COOKIE_HEADER, &v, &vl)) return 0;
  if (vl == 0 || vl > C2JSON_COOKIE_MAX_LEN) return 0;

  char buf[C2JSON_COOKIE_MAX_LEN + 1];
  memcpy(buf, v, vl);
  buf[vl] = '\0';
  int ok = c2json_cookie_equal(buf, cookie);
  explicit_bzero(buf, sizeof(buf));
  return ok;
}

static int handle_tcp_quit(HTTP_SERV *srv, int client_fd,
                           const char *raw, int has_cookie, const char *cookie) {
  if (has_cookie) {
    const char *a = raw + 4;
    while (*a == ' ') a++;
    char tok[C2JSON_COOKIE_MAX_LEN + 1];
    size_t n = 0;
    while (a[n] && a[n] != ' ' && a[n] != '\r' && a[n] != '\n' &&
           n < C2JSON_COOKIE_MAX_LEN) {
      n++;
    }
    memcpy(tok, a, n);
    tok[n] = '\0';
    int ok = n > 0 && c2json_cookie_equal(tok, cookie);
    explicit_bzero(tok, sizeof(tok));
    if (!ok) {
      http_server_log(srv, HTTP_LOG_WARN, "[-] Auth fehlgeschlagen (TCP quit)");
      http_send_response(client_fd, 401, "application/json", "{\"error\":\"unauthorized\"}");
      return HTTP_ACTION_ERR;
    }
  }
  http_server_log(srv, HTTP_LOG_INFO, "[!] Remote Shutdown (TCP) empfangen. Trigger Exit...");
  http_send_response(client_fd, 200, "text/plain", "Shutting down...\n");
  http_server_stop(srv);
  return HTTP_ACTION_SHUTDOWN;
}

static int handle_post_task(HTTP_SERV *srv, int client_fd, const char *body) {
  if (!body) {
    http_send_response(client_fd, 400, "application/json", "{\"error\":\"missing_body\"}");
    return HTTP_ACTION_ERR;
  }

  OBJ *task_ast = NULL;
  const char *ptr = body;
  if (json_string_to_obj(&ptr, &task_ast) != 0 || task_ast == NULL) {
    if (task_ast) destroy_core_((CORE **)&task_ast);
    http_send_response(client_fd, 400, "application/json", "{\"error\":\"json_parse_error\"}");
    return HTTP_ACTION_ERR;
  }

  pthread_mutex_lock(&srv->state_lock);
  c2json_policy *policy = c2json_policy_retain(srv->policy);
  pthread_mutex_unlock(&srv->state_lock);

  /* God-Mode: Befehls-Container in GEN umwandeln und gegen Server-Policy pruefen */
  int quarantine_failed = 0;
  for (ATOM *cmd_atom = task_ast->head; cmd_atom != NULL; cmd_atom = cmd_atom->next) {
    if ((cmd_atom->type_data == C2JSON_ATOM_OBJ || cmd_atom->type_data == C2JSON_ATOM_ARY) &&
        cmd_atom->elmt && cmd_atom->elmt->head) {
      CORE *cmd_core = (CORE *)cmd_atom->elmt->head->data;
      if (cmd_core && init_gen((OBJ **)&cmd_core) == 0) {
        cmd_atom->type_data = C2JSON_ATOM_GEN;
        cmd_atom->elmt->head->data = cmd_core;
        c2json_gen_set_policy((GEN *)cmd_core, policy);
        if (bind_gen_payload((GEN *)cmd_core) != 0 ||
            objectivate_gen((GEN **)&cmd_core) != 0) {
          http_server_log(srv, HTTP_LOG_WARN,
                          "[-] Fehler: God-Mode Payload Quarantaene abgelehnt!");
          quarantine_failed = 1;
        } else {
          http_server_log(srv, HTTP_LOG_INFO, "[+] God Mode: Sub-Payload live geladen!");
        }
      }
      cmd_atom->elmt->head->data = cmd_core;
    }
  }
  if (quarantine_failed) {
    c2json_policy_destroy(&policy);
    destroy_core_((CORE **)&task_ast);
    http_send_response(client_fd, 403, "application/json", "{\"error\":\"quarantine_rejected\"}");
    return HTTP_ACTION_ERR;
  }

  CLIST *task_clist = NULL;
  init_clist(&task_clist);
  StateMachine *machine = calloc(1, sizeof(StateMachine));
  if (!task_clist || !machine) {
    if (task_clist) task_clist->destroy_clist(&task_clist);
    free(machine);
    c2json_policy_destroy(&policy);
    destroy_core_((CORE **)&task_ast);
    http_send_response(client_fd, 500, "application/json", "{\"error\":\"oom\"}");
    return HTTP_ACTION_ERR;
  }
  task_clist->vtable = (void *)&http_eval_vtable;
  machine->clist = task_clist;
  machine->container = task_ast->head;
  machine->local = srv->plugin_registry;
  state_machine_set_policy(machine, policy);
  task_clist->ins_next(&task_clist, NULL, machine);

  pthread_mutex_lock(&srv->plugin_lock);
  execute_sheduler(&task_clist);
  release_ast_plugins(srv->plugin_registry, (CORE *)task_ast);
  pthread_mutex_unlock(&srv->plugin_lock);

  char *result_json = obj_to_json_string(task_ast);
  if (result_json) {
    http_send_response(client_fd, 200, "application/json", result_json);
    free(result_json);
  } else {
    http_send_response(client_fd, 500, "application/json", "{\"error\":\"serialization_failed\"}");
  }

  c2json_policy_destroy(&policy);
  destroy_core_((CORE **)&task_ast);
  task_clist->destroy_clist(&task_clist);
  free(machine);
  return HTTP_ACTION_OK;
}

int http_eval(HTTP_SERV *srv, int client_fd, char *raw_request) {
  if (!srv || client_fd < 0 || !raw_request) return HTTP_ACTION_ERR;

  char cookie_buf[C2JSON_COOKIE_MAX_LEN + 1];
  int has_cookie = copy_active_cookie(srv, cookie_buf, sizeof(cookie_buf));
  int rc = HTTP_ACTION_OK;

  if (strncmp(raw_request, "quit", 4) == 0) {
    rc = handle_tcp_quit(srv, client_fd, raw_request, has_cookie, cookie_buf);
    explicit_bzero(cookie_buf, sizeof(cookie_buf));
    return rc;
  }

  char method[16] = {0};
  char path[256] = {0};
  if (sscanf(raw_request, "%15s %255s", method, path) < 2) {
    explicit_bzero(cookie_buf, sizeof(cookie_buf));
    http_send_response(client_fd, 400, "text/plain", "Bad Request");
    return HTTP_ACTION_ERR;
  }

  if (has_cookie && !request_has_cookie(raw_request, cookie_buf)) {
    explicit_bzero(cookie_buf, sizeof(cookie_buf));
    http_server_log(srv, HTTP_LOG_WARN, "[-] Auth fehlgeschlagen: %s %s", method, path);
    http_send_response(client_fd, 401, "application/json", "{\"error\":\"unauthorized\"}");
    return HTTP_ACTION_ERR;
  }
  explicit_bzero(cookie_buf, sizeof(cookie_buf));

  char *body = strstr(raw_request, "\r\n\r\n");
  if (body) body += 4;

  if (strcmp(method, "GET") == 0 && strcmp(path, "/quit") == 0) {
    http_server_log(srv, HTTP_LOG_INFO, "[!] Remote Shutdown (HTTP) empfangen. Trigger Exit...");
    http_send_response(client_fd, 200, "application/json", "{\"status\":\"shutdown\"}");
    http_server_stop(srv);
    return HTTP_ACTION_SHUTDOWN;
  }

  if (strcmp(method, "GET") == 0 && strcmp(path, "/server") == 0) {
    char *server_json = server_to_c2json_string(srv);
    if (server_json) {
      http_send_response(client_fd, 200, "application/json", server_json);
      free(server_json);
    } else {
      http_send_response(client_fd, 500, "application/json", "{\"error\":\"c2json_failed\"}");
    }
    return HTTP_ACTION_OK;
  }

  if (strcmp(method, "POST") == 0 && strcmp(path, "/server/config") == 0) {
    if (body && update_server_from_c2json(srv, body) == 0) {
      http_send_response(client_fd, 200, "application/json", "{\"status\":\"server_reconfigured\"}");
    } else {
      http_send_response(client_fd, 400, "application/json", "{\"error\":\"invalid_c2json_payload\"}");
    }
    return HTTP_ACTION_OK;
  }

  if (strcmp(method, "POST") == 0 && strcmp(path, "/task") == 0)
    return handle_post_task(srv, client_fd, body);

  http_send_response(client_fd, 404, "application/json", "{\"error\":\"not_found\"}");
  return HTTP_ACTION_OK;
}
