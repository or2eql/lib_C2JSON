#ifndef HTTP_INTERNAL_H
#define HTTP_INTERNAL_H

#include "http_01.h"

enum {
  HTTP_ACTION_OK       = 0,
  HTTP_ACTION_DEFERRED = 1,
  HTTP_ACTION_ERR      = -1,
  HTTP_ACTION_SHUTDOWN = 99
};

enum {
  C2JSON_ATOM_OBJ = 2,
  C2JSON_ATOM_ARY = 3,
  C2JSON_ATOM_GEN = 4
};

/* Thread-sichere Wrapper fuer cJSON (libcjson besitzt globalen Parser-Zustand) */
cJSON *http_cjson_parse(const char *value);
cJSON *http_cjson_parse_len(const char *value, size_t buffer_length);
char  *http_cjson_print_unformatted(const cJSON *item);
void   http_cjson_delete(cJSON *item);

#endif /* HTTP_INTERNAL_H */
