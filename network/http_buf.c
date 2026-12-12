#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "http_buf.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static http_log_fn     g_log_fn   = NULL;
static void           *g_log_ud   = NULL;
static HTTP_LOG_LEVEL  g_log_lvl  = HTTP_LOG_INFO;

void http_log_set_handler(http_log_fn fn, void *user_data) {
  pthread_mutex_lock(&g_log_lock);
  g_log_fn = fn;
  g_log_ud = user_data;
  pthread_mutex_unlock(&g_log_lock);
}

void http_log_set_level(HTTP_LOG_LEVEL level) {
  pthread_mutex_lock(&g_log_lock);
  g_log_lvl = level;
  pthread_mutex_unlock(&g_log_lock);
}

void http_log_emit(HTTP_LOG_LEVEL level, const char *fmt, ...) {
  if (!fmt || level == HTTP_LOG_NONE) return;

  pthread_mutex_lock(&g_log_lock);
  HTTP_LOG_LEVEL cur_lvl = g_log_lvl;
  http_log_fn fn = g_log_fn;
  void *ud = g_log_ud;
  pthread_mutex_unlock(&g_log_lock);

  if (cur_lvl == HTTP_LOG_NONE || level > cur_lvl) return;

  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);

  if (fn) {
    fn(level, msg, ud);
  } else {
    FILE *out = (level <= HTTP_LOG_WARN) ? stderr : stdout;
    fprintf(out, "%s\n", msg);
  }
}

static int buf_reserve_locked(HTTP_BUF *b, size_t extra) {
  if (extra > SIZE_MAX - b->len - 1) return -1;
  size_t need = b->len + extra + 1;
  if (need <= b->cap) return 0;

  size_t ncap = b->cap ? b->cap : 1024;
  while (ncap < need) {
    if (ncap > SIZE_MAX / 2) {
      ncap = need;
      break;
    }
    ncap *= 2;
  }

  char *np = realloc(b->p, ncap);
  if (!np) return -1;
  if (b->cap == 0) np[0] = '\0';
  b->p = np;
  b->cap = ncap;
  return 0;
}

static int buf_append_locked(HTTP_BUF *b, const char *data, size_t n) {
  if (n > 0 && !data) return -1;
  if (buf_reserve_locked(b, n) != 0) return -1;
  if (n > 0) memcpy(b->p + b->len, data, n);
  b->len += n;
  b->p[b->len] = '\0';
  return 0;
}

int http_buf_init(HTTP_BUF *buf, size_t initial_cap) {
  if (!buf) return HTTP_BUF_ERR_ARG;
  memset(buf, 0, sizeof(*buf));
  if (pthread_mutex_init(&buf->lock, NULL) != 0) return HTTP_BUF_ERR_ARG;

  if (initial_cap > 0) {
    char *mem = malloc(initial_cap);
    if (!mem) {
      pthread_mutex_destroy(&buf->lock);
      return HTTP_BUF_ERR_OOM;
    }
    mem[0] = '\0';
    buf->p = mem;
    buf->cap = initial_cap;
  }
  buf->initialized = 1;
  return HTTP_BUF_ERR_OK;
}

void http_buf_destroy(HTTP_BUF *buf) {
  if (!buf) return;
  if (buf->initialized) {
    pthread_mutex_lock(&buf->lock);
    char *mem = buf->p;
    buf->p = NULL;
    buf->len = 0;
    buf->cap = 0;
    buf->initialized = 0;
    pthread_mutex_unlock(&buf->lock);
    free(mem);
    pthread_mutex_destroy(&buf->lock);
  } else {
    free(buf->p);
  }
  memset(buf, 0, sizeof(*buf));
}

HTTP_BUF *http_buf_create(size_t initial_cap) {
  HTTP_BUF *buf = calloc(1, sizeof(*buf));
  if (!buf) return NULL;
  if (http_buf_init(buf, initial_cap) != HTTP_BUF_ERR_OK) {
    free(buf);
    return NULL;
  }
  return buf;
}

void http_buf_free(HTTP_BUF **buf) {
  if (!buf || !*buf) return;
  http_buf_destroy(*buf);
  free(*buf);
  *buf = NULL;
}

int http_buf_reserve(HTTP_BUF *buf, size_t extra) {
  if (!buf || !buf->initialized) return HTTP_BUF_ERR_ARG;
  pthread_mutex_lock(&buf->lock);
  int rc = buf_reserve_locked(buf, extra) == 0 ? HTTP_BUF_ERR_OK : HTTP_BUF_ERR_OOM;
  pthread_mutex_unlock(&buf->lock);
  return rc;
}

int http_buf_append(HTTP_BUF *buf, const char *data, size_t n) {
  if (!buf || !buf->initialized) return HTTP_BUF_ERR_ARG;
  if (n > 0 && !data) return HTTP_BUF_ERR_ARG;
  pthread_mutex_lock(&buf->lock);
  int rc = buf_append_locked(buf, data, n) == 0 ? HTTP_BUF_ERR_OK : HTTP_BUF_ERR_OOM;
  pthread_mutex_unlock(&buf->lock);
  return rc;
}

void http_buf_reset(HTTP_BUF *buf) {
  if (!buf || !buf->initialized) return;
  pthread_mutex_lock(&buf->lock);
  buf->len = 0;
  if (buf->p) buf->p[0] = '\0';
  pthread_mutex_unlock(&buf->lock);
}

void http_buf_secure_zero(HTTP_BUF *buf) {
  if (!buf || !buf->initialized) return;
  pthread_mutex_lock(&buf->lock);
  if (buf->p && buf->cap > 0) explicit_bzero(buf->p, buf->cap);
  buf->len = 0;
  pthread_mutex_unlock(&buf->lock);
}

size_t http_buf_len(HTTP_BUF *buf) {
  if (!buf || !buf->initialized) return 0;
  pthread_mutex_lock(&buf->lock);
  size_t n = buf->len;
  pthread_mutex_unlock(&buf->lock);
  return n;
}

int http_buf_copy(HTTP_BUF *buf, char **out_ptr, size_t *out_len) {
  if (!buf || !buf->initialized || !out_ptr) return HTTP_BUF_ERR_ARG;
  *out_ptr = NULL;
  if (out_len) *out_len = 0;

  pthread_mutex_lock(&buf->lock);
  size_t len = buf->len;
  char *copy = malloc(len + 1);
  if (copy) {
    if (len > 0 && buf->p) memcpy(copy, buf->p, len);
    copy[len] = '\0';
  }
  pthread_mutex_unlock(&buf->lock);

  if (!copy) return HTTP_BUF_ERR_OOM;
  *out_ptr = copy;
  if (out_len) *out_len = len;
  return HTTP_BUF_ERR_OK;
}

int http_buf_detach(HTTP_BUF *buf, char **out_ptr, size_t *out_len) {
  if (!buf || !buf->initialized || !out_ptr) return HTTP_BUF_ERR_ARG;
  *out_ptr = NULL;
  if (out_len) *out_len = 0;

  pthread_mutex_lock(&buf->lock);
  if (!buf->p) {
    if (buf_reserve_locked(buf, 0) != 0) {
      pthread_mutex_unlock(&buf->lock);
      return HTTP_BUF_ERR_OOM;
    }
  }
  buf->p[buf->len] = '\0';
  *out_ptr = buf->p;
  if (out_len) *out_len = buf->len;
  buf->p = NULL;
  buf->len = 0;
  buf->cap = 0;
  pthread_mutex_unlock(&buf->lock);
  return HTTP_BUF_ERR_OK;
}

int http_buf_recv_more(int sock, HTTP_BUF *buf) {
  if (sock < 0 || !buf || !buf->initialized) return HTTP_BUF_ERR_ARG;
  char tmp[4096];
  for (;;) {
    ssize_t n = recv(sock, tmp, sizeof(tmp), 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) return HTTP_BUF_ERR_TIMEOUT;
      return HTTP_BUF_ERR_IO;
    }
    if (n == 0) return HTTP_BUF_ERR_IO;
    return http_buf_append(buf, tmp, (size_t)n);
  }
}

int http_buf_recv_until_eof(int sock, HTTP_BUF *buf) {
  if (sock < 0 || !buf || !buf->initialized) return HTTP_BUF_ERR_ARG;
  char tmp[4096];
  for (;;) {
    ssize_t n = recv(sock, tmp, sizeof(tmp), 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) return HTTP_BUF_ERR_TIMEOUT;
      return HTTP_BUF_ERR_IO;
    }
    if (n == 0) return 1;
    return http_buf_append(buf, tmp, (size_t)n);
  }
}

/* Boyer-Moore-Horspool, laengenbasiert (binaersicher, kein NUL noetig). */
const char *http_find_pattern(const char *hay, size_t hlen,
                              const char *needle, size_t nlen) {
  if (nlen == 0) return hay;
  if (!hay || !needle || nlen > hlen) return NULL;

  size_t skip[256];
  for (int i = 0; i < 256; i++) skip[i] = nlen;
  for (size_t i = 0; i + 1 < nlen; i++)
    skip[(unsigned char)needle[i]] = nlen - 1 - i;

  size_t pos = 0, last = hlen - nlen;
  while (pos <= last) {
    size_t i = nlen;
    while (i > 0 && hay[pos + i - 1] == needle[i - 1]) i--;
    if (i == 0) return hay + pos;
    pos += skip[(unsigned char)hay[pos + nlen - 1]];
  }
  return NULL;
}

/* Sucht einen Header (case-insensitive); ueberspringt die erste Zeile. */
int http_header_get(const char *h, size_t hlen, const char *name,
                    const char **val, size_t *vlen) {
  if (!h || !name || !val || !vlen) return 0;
  size_t nl = strlen(name);
  const char *end = h + hlen;
  const char *p = memchr(h, '\n', hlen);
  while (p && p + 1 < end) {
    p++;
    const char *e = memchr(p, '\n', (size_t)(end - p));
    if (!e) e = end;
    if ((size_t)(e - p) > nl && p[nl] == ':' && strncasecmp(p, name, nl) == 0) {
      const char *v = p + nl + 1;
      while (v < e && (*v == ' ' || *v == '\t')) v++;
      const char *ve = e;
      while (ve > v && (ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t')) ve--;
      *val = v;
      *vlen = (size_t)(ve - v);
      return 1;
    }
    p = e;
  }
  return 0;
}

int http_contains_token_ci(const char *v, size_t vlen, const char *token) {
  if (!v || !token) return 0;
  size_t tl = strlen(token);
  if (tl == 0 || tl > vlen) return 0;
  for (size_t i = 0; i + tl <= vlen; i++) {
    if (strncasecmp(v + i, token, tl) == 0) return 1;
  }
  return 0;
}

int http_hex_val(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

int http_parse_content_length(const char *val, size_t vlen,
                              size_t max_len, size_t *out_len) {
  if (!val || vlen == 0 || !out_len) return HTTP_BUF_ERR_PROTO;
  size_t cl = 0;
  for (size_t i = 0; i < vlen; i++) {
    if (val[i] < '0' || val[i] > '9') return HTTP_BUF_ERR_PROTO;
    size_t d = (size_t)(val[i] - '0');
    if (cl > (max_len - d) / 10) return HTTP_BUF_ERR_TOOBIG;
    cl = cl * 10 + d;
  }
  *out_len = cl;
  return HTTP_BUF_ERR_OK;
}

int http_read_chunked(int sock, HTTP_BUF *raw, size_t pos,
                      HTTP_BUF *body, size_t max_body_len) {
  if (sock < 0 || !raw || !raw->initialized || !body || !body->initialized)
    return HTTP_BUF_ERR_ARG;

  for (;;) {
    size_t line_len = 0;
    for (;;) {
      pthread_mutex_lock(&raw->lock);
      const char *le = NULL;
      if (raw->p && pos <= raw->len) {
        le = http_find_pattern(raw->p + pos, raw->len - pos, "\r\n", 2);
      }
      if (le) {
        line_len = (size_t)(le - (raw->p + pos));
        pthread_mutex_unlock(&raw->lock);
        break;
      }
      size_t cur_len = raw->len;
      pthread_mutex_unlock(&raw->lock);

      if (cur_len > pos && cur_len - pos > 1024) return HTTP_BUF_ERR_PROTO;
      int rc = http_buf_recv_more(sock, raw);
      if (rc != 0) return rc;
    }

    size_t size = 0;
    size_t i = 0;
    int proto_err = 0;

    pthread_mutex_lock(&raw->lock);
    for (; i < line_len; i++) {
      int hv = http_hex_val(raw->p[pos + i]);
      if (hv < 0) break;
      if (size > (SIZE_MAX >> 4)) {
        proto_err = 1;
        break;
      }
      size = (size << 4) | (size_t)hv;
    }
    if (!proto_err && (i == 0 ||
        (i < line_len && raw->p[pos + i] != ';' && raw->p[pos + i] != ' '))) {
      proto_err = 1;
    }
    pthread_mutex_unlock(&raw->lock);

    if (proto_err) return HTTP_BUF_ERR_PROTO;

    size_t data = pos + line_len + 2;
    if (size == 0) return HTTP_BUF_ERR_OK;

    size_t blen = http_buf_len(body);
    if (size > max_body_len || blen > max_body_len - size) return HTTP_BUF_ERR_TOOBIG;
    if (data > SIZE_MAX - size - 2) return HTTP_BUF_ERR_PROTO;

    while (http_buf_len(raw) < data + size + 2) {
      int rc = http_buf_recv_more(sock, raw);
      if (rc != 0) return rc;
    }

    pthread_mutex_lock(&raw->lock);
    int bad_crlf = (!raw->p || raw->len < data + size + 2 ||
                    raw->p[data + size] != '\r' || raw->p[data + size + 1] != '\n');
    pthread_mutex_unlock(&raw->lock);
    if (bad_crlf) return HTTP_BUF_ERR_PROTO;

    /* Lock-freie Kopie in kleinen Stack-Bloecken vermeidet verschachtelte Mutexe */
    size_t copied = 0;
    while (copied < size) {
      char slice[4096];
      size_t chunk = size - copied;
      if (chunk > sizeof(slice)) chunk = sizeof(slice);

      pthread_mutex_lock(&raw->lock);
      memcpy(slice, raw->p + data + copied, chunk);
      pthread_mutex_unlock(&raw->lock);

      if (http_buf_append(body, slice, chunk) != 0) return HTTP_BUF_ERR_OOM;
      copied += chunk;
    }
    pos = data + size + 2;
  }
}

int http_send_all(int sock, const char *buf, size_t len) {
  if (sock < 0 || (len > 0 && !buf)) return -1;
  size_t sent = 0;
  int use_write = 0;
  while (sent < len) {
    ssize_t n;
    if (!use_write) {
      n = send(sock, buf + sent, len - sent, MSG_NOSIGNAL);
      if (n < 0 && errno == ENOTSOCK) {
        use_write = 1;
        continue;
      }
    } else {
      n = write(sock, buf + sent, len - sent);
    }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      int fl = fcntl(sock, F_GETFL);
      if (fl >= 0 && (fl & O_NONBLOCK)) {
        struct pollfd pfd = { .fd = sock, .events = POLLOUT, .revents = 0 };
        int pr = poll(&pfd, 1, 5000);
        if (pr > 0) continue;
      }
      return -1;
    }
    if (n <= 0) return -1;
    sent += (size_t)n;
  }
  return 0;
}

void http_write_all(int fd, const char *buf, size_t len) {
  (void)http_send_all(fd, buf, len);
}

int http_set_socket_timeouts(int fd, int timeout_ms) {
  if (fd < 0 || timeout_ms <= 0) return -1;
  struct timeval tv;
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) return -1;
  if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0) return -1;
  return 0;
}

int http_set_cloexec(int fd) {
  if (fd < 0) return -1;
  int flags = fcntl(fd, F_GETFD);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

int http_set_nonblock(int fd) {
  if (fd < 0) return -1;
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int http_set_blocking(int fd) {
  if (fd < 0) return -1;
  int flags = fcntl(fd, F_GETFL);
  if (flags < 0) return -1;
  return fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
}

static const char *http_status_text(int status_code) {
  switch (status_code) {
  case 200: return "OK";
  case 400: return "Bad Request";
  case 401: return "Unauthorized";
  case 403: return "Forbidden";
  case 404: return "Not Found";
  case 408: return "Request Timeout";
  case 413: return "Payload Too Large";
  case 431: return "Request Header Fields Too Large";
  case 500: return "Internal Server Error";
  case 501: return "Not Implemented";
  case 503: return "Service Unavailable";
  default:  return "OK";
  }
}

void http_send_response(int fd, int status_code,
                        const char *content_type, const char *body) {
  if (fd < 0) return;
  char header[512];
  size_t body_len = body ? strlen(body) : 0;
  size_t total_body_len = body_len ? (body_len + 1) : 0;
  const char *ct = content_type ? content_type : "text/plain";
  const char *st_text = http_status_text(status_code);
  const char *fmt =
      "HTTP/1.1 %d %s\r\n"
      "Content-Type: %s\r\n"
      "Content-Length: %zu\r\n"
      "Connection: close\r\n\r\n";

  int hlen = snprintf(header, sizeof(header), fmt,
                      status_code, st_text, ct, total_body_len);

  if (hlen > 0 && (size_t)hlen < sizeof(header)) {
    http_write_all(fd, header, (size_t)hlen);
  } else if (hlen >= (int)sizeof(header)) {
    char *dyn = malloc((size_t)hlen + 1);
    if (dyn) {
      int dlen = snprintf(dyn, (size_t)hlen + 1, fmt,
                          status_code, st_text, ct, total_body_len);
      if (dlen > 0) http_write_all(fd, dyn, (size_t)dlen);
      free(dyn);
    } else {
      http_write_all(fd, header, sizeof(header) - 1);
    }
  }
  if (body_len > 0) {
    http_write_all(fd, body, body_len);
    http_write_all(fd, "\n", 1);
  }
  shutdown(fd, SHUT_WR);
}
