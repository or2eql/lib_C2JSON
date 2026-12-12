#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "http_internal.h"

#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t g_cjson_lock = PTHREAD_MUTEX_INITIALIZER;

const char *http_c2json_version(void) {
  return "2.0.0-posix";
}

cJSON *http_cjson_parse(const char *value) {
  if (!value) return NULL;
  pthread_mutex_lock(&g_cjson_lock);
  cJSON *res = cJSON_Parse(value);
  pthread_mutex_unlock(&g_cjson_lock);
  return res;
}

cJSON *http_cjson_parse_len(const char *value, size_t buffer_length) {
  if (!value) return NULL;
  pthread_mutex_lock(&g_cjson_lock);
  cJSON *res = cJSON_ParseWithLength(value, buffer_length);
  pthread_mutex_unlock(&g_cjson_lock);
  return res;
}

char *http_cjson_print_unformatted(const cJSON *item) {
  if (!item) return NULL;
  pthread_mutex_lock(&g_cjson_lock);
  char *res = cJSON_PrintUnformatted(item);
  pthread_mutex_unlock(&g_cjson_lock);
  return res;
}

void http_cjson_delete(cJSON *item) {
  if (!item) return;
  pthread_mutex_lock(&g_cjson_lock);
  cJSON_Delete(item);
  pthread_mutex_unlock(&g_cjson_lock);
}

int http01_response_init(HTTP01_RESPONSE *res) {
  if (!res) return -1;
  memset(res, 0, sizeof(*res));
  return 0;
}

void http01_response_destroy(HTTP01_RESPONSE *res) {
  if (!res) return;
  free(res->headers);
  free(res->body);
  if (res->json) cJSON_Delete(res->json);
  memset(res, 0, sizeof(*res));
}

void http01_response_free(HTTP01_RESPONSE *res) {
  http01_response_destroy(res);
}

static int map_client_err_to_http01(int rc) {
  switch (rc) {
  case -6: return -7;  /* Timeout beim Lesen */
  case -7: return -8;  /* Ungueltige HTTP-Antwort / vorzeitiges Ende */
  case -8: return -6;  /* OOM beim Lesen */
  case -9: return -10; /* Response-Body zu gross */
  default: return rc;
  }
}

int http01_post_cjson_with_cookie(const char *ip, int port, const char *endpoint,
                                  const cJSON *payload,
                                  const c2json_cookie *cookie,
                                  HTTP01_RESPONSE *res) {
  if (!res) return -1;
  http01_response_init(res);
  if (!ip || !endpoint || !payload || port <= 0 || port > 65535) return -1;

  struct in_addr dummy;
  if (inet_pton(AF_INET, ip, &dummy) != 1) return -2;

  char *body = http_cjson_print_unformatted(payload);
  if (!body) return -4;

  HTTP_RESPONSE hr;
  http_response_init(&hr);
  int rc = http_client_request_with_cookie("POST", ip, port, endpoint, body,
                                           HTTP01_TIMEOUT_SEC * 1000, cookie, &hr);
  cJSON_free(body);

  if (rc != 0) return map_client_err_to_http01(rc);

  res->status = hr.status;
  res->headers = hr.headers;
  res->headers_len = hr.headers_len;
  res->body = hr.body;
  res->body_len = hr.body_len;
  hr.headers = NULL;
  hr.body = NULL;
  http_response_destroy(&hr);

  if (res->body && res->body_len > 0) {
    res->json = http_cjson_parse_len(res->body, res->body_len);
  }
  return 0;
}

int http01_post_cjson(const char *ip, int port, const char *endpoint,
                      const cJSON *payload, HTTP01_RESPONSE *res) {
  return http01_post_cjson_with_cookie(ip, port, endpoint, payload, NULL, res);
}

int http01_post_with_cookie(const char *ip, int port, const char *endpoint,
                            const char *json_payload, const c2json_cookie *cookie,
                            HTTP01_RESPONSE *res) {
  if (!res) return -1;
  http01_response_init(res);
  if (!ip || !endpoint || !json_payload) return -1;

  cJSON *payload = http_cjson_parse(json_payload);
  if (!payload) return -9;

  int rc = http01_post_cjson_with_cookie(ip, port, endpoint, payload, cookie, res);
  http_cjson_delete(payload);
  return rc;
}

int http01_post(const char *ip, int port, const char *endpoint,
                const char *json_payload, HTTP01_RESPONSE *res) {
  return http01_post_with_cookie(ip, port, endpoint, json_payload, NULL, res);
}

int http_post_task_with_cookie(const char *ip, int port, const char *endpoint,
                               const char *json_payload,
                               const c2json_cookie *cookie,
                               char *response_buffer, size_t buffer_size) {
  if (!ip || !endpoint || !json_payload || !response_buffer || buffer_size == 0)
    return -1;
  response_buffer[0] = '\0';

  HTTP01_RESPONSE res;
  int rc = http01_post_with_cookie(ip, port, endpoint, json_payload, cookie, &res);
  if (rc != 0) return rc;

  size_t room = buffer_size - 1;
  size_t h = res.headers_len < room ? res.headers_len : room;
  if (res.headers && h > 0) memcpy(response_buffer, res.headers, h);
  size_t b = res.body_len < room - h ? res.body_len : room - h;
  if (res.body && b > 0) memcpy(response_buffer + h, res.body, b);
  response_buffer[h + b] = '\0';

  http01_response_destroy(&res);
  return 0;
}

int http_post_task(const char *ip, int port, const char *endpoint,
                   const char *json_payload, char *response_buffer,
                   size_t buffer_size) {
  return http_post_task_with_cookie(ip, port, endpoint, json_payload, NULL,
                                    response_buffer, buffer_size);
}
