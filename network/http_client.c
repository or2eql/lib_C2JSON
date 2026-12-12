#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "http_client.h"
#include "http_buf.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* ============================================================================
 * Interne Helfer
 * ========================================================================== */

static int has_ctl_or_space(const char *s) {
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    if (c <= 0x20 || c == 0x7F) return 1;
  }
  return 0;
}

static int valid_method(const char *m) {
  if (!m || !*m) return 0;
  for (; *m; m++) {
    if (!((*m >= 'A' && *m <= 'Z') || (*m >= 'a' && *m <= 'z'))) return 0;
  }
  return 1;
}

static int looks_like_ipv4_literal(const char *s) {
  for (; *s; s++) {
    if (!((*s >= '0' && *s <= '9') || *s == '.')) return 0;
  }
  return 1;
}

static int resolve_and_connect(const char *host, int port, int timeout_ms,
                               int *out_fd) {
  *out_fd = -1;

  char clean_host[256];
  size_t hlen = strlen(host);
  if (hlen >= sizeof(clean_host)) return -2;
  if (hlen >= 2 && host[0] == '[' && host[hlen - 1] == ']') {
    memcpy(clean_host, host + 1, hlen - 2);
    clean_host[hlen - 2] = '\0';
  } else {
    memcpy(clean_host, host, hlen + 1);
  }

  /* Kaputtes IPv4-Literal wie "999.1.1.1" sofort abweisen, ohne DNS */
  struct in_addr a4;
  if (looks_like_ipv4_literal(clean_host) &&
      inet_pton(AF_INET, clean_host, &a4) != 1) {
    return -2;
  }

  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%d", port);

  struct addrinfo hints;
  struct addrinfo *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  if (getaddrinfo(clean_host, port_str, &hints, &res) != 0 || res == NULL) {
    return -2;
  }

  int fd = -1;
  for (struct addrinfo *p = res; p != NULL; p = p->ai_next) {
    fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
    if (fd < 0) continue;
    http_set_cloexec(fd);
    http_set_socket_timeouts(fd, timeout_ms);

    int rc;
    do {
      rc = connect(fd, p->ai_addr, p->ai_addrlen);
    } while (rc < 0 && errno == EINTR);
    if (rc == 0) break;

    close(fd);
    fd = -1;
  }

  freeaddrinfo(res);
  if (fd < 0) return -3;
  *out_fd = fd;
  return 0;
}

static char *dup_range(const char *v, size_t vlen) {
  char *out = malloc(vlen + 1);
  if (!out) return NULL;
  if (vlen > 0) memcpy(out, v, vlen);
  out[vlen] = '\0';
  return out;
}

static int map_buf_err(int rc) {
  switch (rc) {
  case HTTP_BUF_ERR_TIMEOUT: return -6;
  case HTTP_BUF_ERR_OOM:     return -8;
  case HTTP_BUF_ERR_TOOBIG:  return -9;
  default:                   return -7;
  }
}

/* Parst Statuszeile + Header in buf[0..hdr_end). Rueckgabe 0 oder -7/-8/-9. */
static int parse_head(const char *buf, size_t hdr_end, int *status,
                      long *content_length, char **content_type,
                      int *chunked) {
  const char *line_end = memchr(buf, '\n', hdr_end);
  if (!line_end) return -7;

  if (hdr_end < 12 || strncmp(buf, "HTTP/1.", 7) != 0 ||
      (buf[7] != '0' && buf[7] != '1') || buf[8] != ' ') {
    return -7;
  }
  char *endp = NULL;
  long code = strtol(buf + 9, &endp, 10);
  if (endp == buf + 9 || code < 100 || code > 599) return -7;
  *status = (int)code;

  *content_length = -1;
  *content_type = NULL;
  *chunked = 0;

  const char *v = NULL;
  size_t vl = 0;

  if (http_header_get(buf, hdr_end, "Content-Type", &v, &vl)) {
    *content_type = dup_range(v, vl);
    if (!*content_type) return -8;
  }

  if (http_header_get(buf, hdr_end, "Transfer-Encoding", &v, &vl)) {
    if (http_contains_token_ci(v, vl, "chunked")) {
      *chunked = 1;
    } else if (!http_contains_token_ci(v, vl, "identity")) {
      *chunked = 1;
    }
  }

  if (!*chunked && http_header_get(buf, hdr_end, "Content-Length", &v, &vl)) {
    size_t cl = 0;
    int cl_rc = http_parse_content_length(v, vl, HTTP_CLIENT_MAX_RESPONSE, &cl);
    if (cl_rc == HTTP_BUF_ERR_TOOBIG) {
      free(*content_type);
      *content_type = NULL;
      return -9;
    }
    if (cl_rc != HTTP_BUF_ERR_OK) {
      free(*content_type);
      *content_type = NULL;
      return -7;
    }
    *content_length = (long)cl;
  }

  return 0;
}

/* ============================================================================
 * HTTP_RESPONSE Lebenszyklus
 * ========================================================================== */

int http_response_init(HTTP_RESPONSE *resp) {
  if (!resp) return -1;
  memset(resp, 0, sizeof(*resp));
  return 0;
}

void http_response_destroy(HTTP_RESPONSE *resp) {
  if (!resp) return;
  free(resp->headers);
  free(resp->body);
  free(resp->content_type);
  memset(resp, 0, sizeof(*resp));
}

void http_response_free(HTTP_RESPONSE *resp) {
  http_response_destroy(resp);
}

HTTP_RESPONSE *http_response_create(void) {
  HTTP_RESPONSE *r = calloc(1, sizeof(*r));
  if (!r) return NULL;
  http_response_init(r);
  return r;
}

void http_response_delete(HTTP_RESPONSE **resp) {
  if (!resp || !*resp) return;
  http_response_destroy(*resp);
  free(*resp);
  *resp = NULL;
}

int http_response_status(const HTTP_RESPONSE *resp) {
  return resp ? resp->status : 0;
}

const char *http_response_body(const HTTP_RESPONSE *resp, size_t *out_len) {
  if (out_len) *out_len = resp ? resp->body_len : 0;
  return resp ? resp->body : NULL;
}

const char *http_response_content_type(const HTTP_RESPONSE *resp) {
  return resp ? resp->content_type : NULL;
}

const char *http_response_headers(const HTTP_RESPONSE *resp, size_t *out_len) {
  if (out_len) *out_len = resp ? resp->headers_len : 0;
  return resp ? resp->headers : NULL;
}

const char *http_response_find(const HTTP_RESPONSE *resp, const char *needle) {
  if (!resp || !resp->body || !needle) return NULL;
  return strstr(resp->body, needle);
}

/* ============================================================================
 * HTTP_CLIENT Lebenszyklus & Konfiguration (POSIX / Thread-sicher)
 * ========================================================================== */

int http_client_init(HTTP_CLIENT **client, const HTTP_CLIENT_CONFIG *config) {
  if (!client || *client != NULL) return -1;

  HTTP_CLIENT *c = calloc(1, sizeof(*c));
  if (!c) return -1;

  if (pthread_mutex_init(&c->lock, NULL) != 0) {
    free(c);
    return -1;
  }
  c->lock_initialized = 1;
  c->timeout_ms = HTTP_CLIENT_DEFAULT_TIMEOUT_MS;

  if (config) {
    if (config->host && *config->host) {
      if (has_ctl_or_space(config->host)) {
        http_client_destroy(&c);
        return -1;
      }
      c->default_host = strdup(config->host);
      if (!c->default_host) {
        http_client_destroy(&c);
        return -1;
      }
    }
    if (config->port > 0 && config->port <= 65535) {
      c->default_port = config->port;
    } else if (config->port != 0) {
      http_client_destroy(&c);
      return -1;
    }
    if (config->timeout_ms > 0) c->timeout_ms = config->timeout_ms;
    c->cookie_ref = config->cookie;
  }

  *client = c;
  return 0;
}

HTTP_CLIENT *http_client_create(const char *host, int port, int timeout_ms,
                                const c2json_cookie *cookie) {
  HTTP_CLIENT_CONFIG cfg = {
    .host = host,
    .port = port,
    .timeout_ms = timeout_ms,
    .cookie = cookie
  };
  HTTP_CLIENT *c = NULL;
  if (http_client_init(&c, &cfg) != 0) return NULL;
  return c;
}

void http_client_destroy(HTTP_CLIENT **client) {
  if (!client || !*client) return;
  HTTP_CLIENT *c = *client;

  if (c->lock_initialized) pthread_mutex_lock(&c->lock);
  free(c->default_host);
  c->default_host = NULL;
  c->cookie_ref = NULL;
  if (c->owned_cookie) c2json_cookie_destroy(&c->owned_cookie);
  if (c->lock_initialized) {
    c->lock_initialized = 0;
    pthread_mutex_unlock(&c->lock);
    pthread_mutex_destroy(&c->lock);
  }

  explicit_bzero(c, sizeof(*c));
  free(c);
  *client = NULL;
}

int http_client_set_cookie(HTTP_CLIENT *client, const c2json_cookie *cookie) {
  if (!client || !client->lock_initialized) return -1;
  pthread_mutex_lock(&client->lock);
  if (client->owned_cookie) c2json_cookie_destroy(&client->owned_cookie);
  client->cookie_ref = cookie;
  pthread_mutex_unlock(&client->lock);
  return 0;
}

int http_client_set_cookie_string(HTTP_CLIENT *client, const char *secret) {
  if (!client || !client->lock_initialized) return -1;
  if (secret && !c2json_cookie_valid(secret)) return -1;

  c2json_cookie *ck = NULL;
  if (secret) {
    ck = c2json_cookie_init();
    if (!ck) return -1;
    if (c2json_cookie_set(ck, secret) != 0) {
      c2json_cookie_destroy(&ck);
      return -1;
    }
  }

  pthread_mutex_lock(&client->lock);
  if (client->owned_cookie) c2json_cookie_destroy(&client->owned_cookie);
  client->owned_cookie = ck;
  client->cookie_ref = ck;
  pthread_mutex_unlock(&client->lock);
  return 0;
}

int http_client_set_timeout(HTTP_CLIENT *client, int timeout_ms) {
  if (!client || !client->lock_initialized) return -1;
  pthread_mutex_lock(&client->lock);
  client->timeout_ms = timeout_ms > 0 ? timeout_ms : HTTP_CLIENT_DEFAULT_TIMEOUT_MS;
  pthread_mutex_unlock(&client->lock);
  return 0;
}

int http_client_set_target(HTTP_CLIENT *client, const char *host, int port) {
  if (!client || !client->lock_initialized) return -1;
  if (host && (!*host || has_ctl_or_space(host))) return -1;
  if (port < 0 || port > 65535) return -1;

  char *dup = NULL;
  if (host) {
    dup = strdup(host);
    if (!dup) return -1;
  }

  pthread_mutex_lock(&client->lock);
  free(client->default_host);
  client->default_host = dup;
  client->default_port = port;
  pthread_mutex_unlock(&client->lock);
  return 0;
}

/* ============================================================================
 * Kern-Implementierung (ohne globalen Zustand)
 * ========================================================================== */

static int request_with_cookie_str(const char *method, const char *host, int port,
                                   const char *path, const char *body,
                                   int timeout_ms, const char *cookie_str,
                                   HTTP_RESPONSE *resp) {
  if (!resp) return -1;
  http_response_init(resp);

  if (!valid_method(method) || !host || !*host || has_ctl_or_space(host) ||
      port <= 0 || port > 65535 || !path || path[0] != '/' ||
      has_ctl_or_space(path)) {
    return -1;
  }
  if (timeout_ms <= 0) timeout_ms = HTTP_CLIENT_DEFAULT_TIMEOUT_MS;

  int fd = -1;
  int conn_rc = resolve_and_connect(host, port, timeout_ms, &fd);
  if (conn_rc != 0) return conn_rc;

  size_t body_len = body ? strlen(body) : 0;
  char auth[C2JSON_COOKIE_MAX_LEN + 32] = "";
  if (cookie_str && *cookie_str) {
    snprintf(auth, sizeof(auth), C2JSON_COOKIE_HEADER ": %s\r\n", cookie_str);
  }

  int bracket_v6 = (strchr(host, ':') != NULL && host[0] != '[');
  const char *host_l = bracket_v6 ? "[" : "";
  const char *host_r = bracket_v6 ? "]" : "";

  const char *fmt_body =
      "%s %s HTTP/1.1\r\n"
      "Host: %s%s%s:%d\r\n"
      "%s"
      "Content-Type: application/json\r\n"
      "Content-Length: %zu\r\n"
      "Connection: close\r\n\r\n";
  const char *fmt_nobody =
      "%s %s HTTP/1.1\r\n"
      "Host: %s%s%s:%d\r\n"
      "%s"
      "Connection: close\r\n\r\n";

  int head_len = body
      ? snprintf(NULL, 0, fmt_body, method, path, host_l, host, host_r, port, auth, body_len)
      : snprintf(NULL, 0, fmt_nobody, method, path, host_l, host, host_r, port, auth);
  if (head_len < 0) {
    close(fd);
    explicit_bzero(auth, sizeof(auth));
    return -4;
  }

  size_t total = (size_t)head_len + body_len;
  char *request = malloc(total + 1);
  if (!request) {
    close(fd);
    explicit_bzero(auth, sizeof(auth));
    return -4;
  }
  if (body) {
    snprintf(request, (size_t)head_len + 1, fmt_body, method, path,
             host_l, host, host_r, port, auth, body_len);
    memcpy(request + head_len, body, body_len);
  } else {
    snprintf(request, (size_t)head_len + 1, fmt_nobody, method, path,
             host_l, host, host_r, port, auth);
  }
  explicit_bzero(auth, sizeof(auth));

  if (http_send_all(fd, request, total) != 0) {
    close(fd);
    explicit_bzero(request, total);
    free(request);
    return -5;
  }
  explicit_bzero(request, total);
  free(request);

  HTTP_BUF raw, body_buf;
  if (http_buf_init(&raw, 4096) != HTTP_BUF_ERR_OK) {
    close(fd);
    return -8;
  }
  if (http_buf_init(&body_buf, 0) != HTTP_BUF_ERR_OK) {
    http_buf_destroy(&raw);
    close(fd);
    return -8;
  }

  int result = 0;
  size_t hdr_end = 0, from = 0;
  int status = 0, chunked = 0;
  long content_length = -1;
  char *content_type = NULL;

  /* 1. Header bis \r\n\r\n dynamisch lesen */
  for (;;) {
    pthread_mutex_lock(&raw.lock);
    const char *sep = (raw.p && raw.len >= from)
        ? http_find_pattern(raw.p + from, raw.len - from, "\r\n\r\n", 4)
        : NULL;
    if (sep) {
      hdr_end = (size_t)(sep - raw.p);
      pthread_mutex_unlock(&raw.lock);
      break;
    }
    size_t cur_len = raw.len;
    from = cur_len >= 3 ? cur_len - 3 : 0;
    pthread_mutex_unlock(&raw.lock);

    if (cur_len > HTTP_CLIENT_MAX_HEADER_LEN) {
      result = -7;
      break;
    }
    int r = http_buf_recv_more(fd, &raw);
    if (r != 0) {
      result = map_buf_err(r);
      break;
    }
  }

  if (result == 0 && hdr_end > HTTP_CLIENT_MAX_HEADER_LEN) result = -7;

  if (result == 0) {
    pthread_mutex_lock(&raw.lock);
    result = parse_head(raw.p, hdr_end, &status, &content_length,
                        &content_type, &chunked);
    pthread_mutex_unlock(&raw.lock);
  }

  /* 2. Body lesen */
  size_t body_start = hdr_end + 4;
  if (result == 0) {
    if (chunked) {
      int r = http_read_chunked(fd, &raw, body_start, &body_buf,
                                HTTP_CLIENT_MAX_RESPONSE);
      if (r != 0) result = map_buf_err(r);
    } else if (content_length >= 0) {
      size_t need = body_start + (size_t)content_length;
      while (http_buf_len(&raw) < need) {
        int r = http_buf_recv_more(fd, &raw);
        if (r != 0) {
          result = map_buf_err(r);
          break;
        }
      }
      if (result == 0 && content_length > 0) {
        char *slice = malloc((size_t)content_length);
        if (!slice) {
          result = -8;
        } else {
          pthread_mutex_lock(&raw.lock);
          memcpy(slice, raw.p + body_start, (size_t)content_length);
          pthread_mutex_unlock(&raw.lock);
          if (http_buf_append(&body_buf, slice, (size_t)content_length) != HTTP_BUF_ERR_OK) {
            result = -8;
          }
          free(slice);
        }
      }
    } else {
      for (;;) {
        size_t cur = http_buf_len(&raw);
        if (cur >= body_start && cur - body_start > HTTP_CLIENT_MAX_RESPONSE) {
          result = -9;
          break;
        }
        int r = http_buf_recv_until_eof(fd, &raw);
        if (r == 1) break;
        if (r < 0) {
          result = map_buf_err(r);
          break;
        }
      }
      if (result == 0) {
        pthread_mutex_lock(&raw.lock);
        size_t avail = raw.len >= body_start ? raw.len - body_start : 0;
        char *copy = avail > 0 ? dup_range(raw.p + body_start, avail) : NULL;
        pthread_mutex_unlock(&raw.lock);
        if (avail > 0) {
          if (!copy || http_buf_append(&body_buf, copy, avail) != HTTP_BUF_ERR_OK) {
            result = -8;
          }
          free(copy);
        }
      }
    }
  }

  close(fd);

  if (result != 0) {
    free(content_type);
    http_buf_destroy(&raw);
    http_buf_destroy(&body_buf);
    return result;
  }

  char *headers_copy = malloc(body_start + 1);
  if (!headers_copy) {
    free(content_type);
    http_buf_destroy(&raw);
    http_buf_destroy(&body_buf);
    return -8;
  }
  pthread_mutex_lock(&raw.lock);
  memcpy(headers_copy, raw.p, body_start);
  pthread_mutex_unlock(&raw.lock);
  headers_copy[body_start] = '\0';

  char *out_body = NULL;
  size_t out_len = 0;
  if (http_buf_detach(&body_buf, &out_body, &out_len) != HTTP_BUF_ERR_OK) {
    free(headers_copy);
    free(content_type);
    http_buf_destroy(&raw);
    http_buf_destroy(&body_buf);
    return -8;
  }

  http_buf_destroy(&raw);
  http_buf_destroy(&body_buf);

  resp->status = status;
  resp->headers = headers_copy;
  resp->headers_len = body_start;
  resp->body = out_body;
  resp->body_len = out_len;
  resp->content_type = content_type;
  return 0;
}

/* ============================================================================
 * Oeffentliche Client-Funktionen
 * ========================================================================== */

int http_client_request_with_cookie(const char *method, const char *host, int port,
                                    const char *path, const char *body,
                                    int timeout_ms, const c2json_cookie *cookie,
                                    HTTP_RESPONSE *resp) {
  char ck_buf[C2JSON_COOKIE_MAX_LEN + 1];
  const char *ck_ptr = NULL;
  if (cookie && c2json_cookie_copy(cookie, ck_buf, sizeof(ck_buf)) == 0) {
    ck_ptr = ck_buf;
  }
  int rc = request_with_cookie_str(method, host, port, path, body,
                                   timeout_ms, ck_ptr, resp);
  explicit_bzero(ck_buf, sizeof(ck_buf));
  return rc;
}

int http_client_request(const char *method, const char *host, int port,
                        const char *path, const char *body, int timeout_ms,
                        HTTP_RESPONSE *resp) {
  return http_client_request_with_cookie(method, host, port, path, body,
                                         timeout_ms, NULL, resp);
}

int http_client_send(HTTP_CLIENT *client, const char *method,
                     const char *host, int port, const char *path,
                     const char *body, int timeout_ms, HTTP_RESPONSE *resp) {
  if (!client || !client->lock_initialized || !resp) return -1;

  char *host_copy = NULL;
  char ck_buf[C2JSON_COOKIE_MAX_LEN + 1];
  const char *ck_ptr = NULL;

  pthread_mutex_lock(&client->lock);
  const char *eff_host = host ? host : client->default_host;
  int eff_port = port > 0 ? port : client->default_port;
  int eff_timeout = timeout_ms > 0 ? timeout_ms : client->timeout_ms;
  const c2json_cookie *ck = client->cookie_ref;
  if (eff_host) host_copy = strdup(eff_host);
  if (ck && c2json_cookie_copy(ck, ck_buf, sizeof(ck_buf)) == 0) {
    ck_ptr = ck_buf;
  }
  pthread_mutex_unlock(&client->lock);

  if (eff_host && !host_copy) {
    explicit_bzero(ck_buf, sizeof(ck_buf));
    return -4;
  }

  int rc = request_with_cookie_str(method, host_copy, eff_port, path, body,
                                   eff_timeout, ck_ptr, resp);
  explicit_bzero(ck_buf, sizeof(ck_buf));
  free(host_copy);
  return rc;
}

int http_client_send_get(HTTP_CLIENT *client, const char *path, HTTP_RESPONSE *resp) {
  return http_client_send(client, "GET", NULL, 0, path, NULL, 0, resp);
}

int http_client_send_post(HTTP_CLIENT *client, const char *path,
                          const char *json_body, HTTP_RESPONSE *resp) {
  if (!json_body) return -1;
  return http_client_send(client, "POST", NULL, 0, path, json_body, 0, resp);
}

int http_client_send_get_server(HTTP_CLIENT *client, HTTP_RESPONSE *resp) {
  return http_client_send_get(client, "/server", resp);
}

int http_client_send_post_server_config(HTTP_CLIENT *client,
                                        const char *json_body, HTTP_RESPONSE *resp) {
  return http_client_send_post(client, "/server/config", json_body, resp);
}

int http_client_send_post_task(HTTP_CLIENT *client, const char *json_body,
                               HTTP_RESPONSE *resp) {
  return http_client_send_post(client, "/task", json_body, resp);
}

int http_client_send_quit(HTTP_CLIENT *client) {
  HTTP_RESPONSE resp;
  int rc = http_client_send_get(client, "/quit", &resp);
  if (rc != 0) return rc;
  int ok = (resp.status == 200);
  http_response_destroy(&resp);
  return ok ? 0 : -10;
}

int http_client_send_wait(HTTP_CLIENT *client, int timeout_ms) {
  if (!client || !client->lock_initialized) return -1;
  if (timeout_ms <= 0) {
    pthread_mutex_lock(&client->lock);
    timeout_ms = client->timeout_ms;
    pthread_mutex_unlock(&client->lock);
  }
  if (timeout_ms <= 0) timeout_ms = HTTP_CLIENT_DEFAULT_TIMEOUT_MS;

  struct timespec t0, now;
  clock_gettime(CLOCK_MONOTONIC, &t0);

  for (;;) {
    HTTP_RESPONSE resp;
    if (http_client_send(client, "GET", NULL, 0, "/server", NULL, 500, &resp) == 0) {
      http_response_destroy(&resp);
      return 0;
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    long elapsed_ms = (now.tv_sec - t0.tv_sec) * 1000L +
                      (now.tv_nsec - t0.tv_nsec) / 1000000L;
    if (elapsed_ms >= timeout_ms) return -1;

    struct timespec ts = {0, 50 * 1000 * 1000};
    nanosleep(&ts, NULL);
  }
}

int http_client_get(const char *host, int port, const char *path,
                    HTTP_RESPONSE *resp) {
  return http_client_request("GET", host, port, path, NULL, 0, resp);
}

int http_client_post(const char *host, int port, const char *path,
                     const char *json_body, HTTP_RESPONSE *resp) {
  if (!json_body) return -1;
  return http_client_request("POST", host, port, path, json_body, 0, resp);
}

int http_client_get_server(const char *host, int port, HTTP_RESPONSE *resp) {
  return http_client_get(host, port, "/server", resp);
}

int http_client_post_server_config(const char *host, int port,
                                   const char *json_body,
                                   HTTP_RESPONSE *resp) {
  return http_client_post(host, port, "/server/config", json_body, resp);
}

int http_client_post_task(const char *host, int port, const char *json_body,
                          HTTP_RESPONSE *resp) {
  return http_client_post(host, port, "/task", json_body, resp);
}

int http_client_quit_with_cookie(const char *host, int port,
                                 const c2json_cookie *cookie) {
  HTTP_RESPONSE resp;
  int rc = http_client_request_with_cookie("GET", host, port, "/quit", NULL, 0,
                                           cookie, &resp);
  if (rc != 0) return rc;
  int ok = (resp.status == 200);
  http_response_destroy(&resp);
  return ok ? 0 : -10;
}

int http_client_quit(const char *host, int port) {
  return http_client_quit_with_cookie(host, port, NULL);
}

int http_client_wait_for_server_with_cookie(const char *host, int port,
                                            int timeout_ms,
                                            const c2json_cookie *cookie) {
  if (timeout_ms <= 0) timeout_ms = HTTP_CLIENT_DEFAULT_TIMEOUT_MS;

  struct timespec t0, now;
  clock_gettime(CLOCK_MONOTONIC, &t0);

  for (;;) {
    HTTP_RESPONSE resp;
    if (http_client_request_with_cookie("GET", host, port, "/server", NULL,
                                        500, cookie, &resp) == 0) {
      http_response_destroy(&resp);
      return 0;
    }
    clock_gettime(CLOCK_MONOTONIC, &now);
    long elapsed_ms = (now.tv_sec - t0.tv_sec) * 1000L +
                      (now.tv_nsec - t0.tv_nsec) / 1000000L;
    if (elapsed_ms >= timeout_ms) return -1;

    struct timespec ts = {0, 50 * 1000 * 1000};
    nanosleep(&ts, NULL);
  }
}

int http_client_wait_for_server(const char *host, int port, int timeout_ms) {
  return http_client_wait_for_server_with_cookie(host, port, timeout_ms, NULL);
}
