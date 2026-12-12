#ifndef LIB_C2JSON_HTTP_ROUTES_H
#define LIB_C2JSON_HTTP_ROUTES_H

#include "http_server.h"

extern const ABSTRACT_STATE_INTERFACE http_eval_vtable;

char *server_to_c2json_string(HTTP_SERV *srv);
int   update_server_from_c2json(HTTP_SERV *srv, const char *json_body);
int   http_eval(HTTP_SERV *srv, int client_fd, char *raw_request);

#endif /* LIB_C2JSON_HTTP_ROUTES_H */
