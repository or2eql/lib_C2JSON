#ifndef LIB_C2JSON_HTTP_BUF_H
#define LIB_C2JSON_HTTP_BUF_H

#include <pthread.h>
#include <stddef.h>

#define HTTP_BUF_ERR_OK       0
#define HTTP_BUF_ERR_ARG     -1
#define HTTP_BUF_ERR_OOM     -6
#define HTTP_BUF_ERR_IO      -7
#define HTTP_BUF_ERR_PROTO   -8
#define HTTP_BUF_ERR_TOOBIG  -10
#define HTTP_BUF_ERR_TIMEOUT -11

/* Thread-sicheres Logging (optional fuer SBCL/Daemon umlenkbar) */
typedef enum {
  HTTP_LOG_NONE  = 0,
  HTTP_LOG_ERROR = 1,
  HTTP_LOG_WARN  = 2,
  HTTP_LOG_INFO  = 3,
  HTTP_LOG_DEBUG = 4
} HTTP_LOG_LEVEL;

typedef void (*http_log_fn)(HTTP_LOG_LEVEL level, const char *msg, void *user_data);

void http_log_set_handler(http_log_fn fn, void *user_data);
void http_log_set_level(HTTP_LOG_LEVEL level);
void http_log_emit(HTTP_LOG_LEVEL level, const char *fmt, ...);

/* Thread-sicherer, binaersicherer, immer NUL-terminierter Puffer.
 * Lebenszyklus im POSIX-Stil:
 *   - In-place: http_buf_init(&buf, cap) / http_buf_destroy(&buf)
 *   - Heap:     http_buf_create(cap) / http_buf_free(&buf_ptr) */
typedef struct http_buf {
  char           *p;
  size_t          len;
  size_t          cap;
  pthread_mutex_t lock;
  int             initialized;
} HTTP_BUF;

/* Lebenszyklus */
int       http_buf_init(HTTP_BUF *buf, size_t initial_cap);
void      http_buf_destroy(HTTP_BUF *buf);
HTTP_BUF *http_buf_create(size_t initial_cap);
void      http_buf_free(HTTP_BUF **buf);

/* Thread-sichere Puffer-Operationen */
int    http_buf_reserve(HTTP_BUF *buf, size_t extra);
int    http_buf_append(HTTP_BUF *buf, const char *data, size_t n);
void   http_buf_reset(HTTP_BUF *buf);
void   http_buf_secure_zero(HTTP_BUF *buf);
size_t http_buf_len(HTTP_BUF *buf);
int    http_buf_copy(HTTP_BUF *buf, char **out_ptr, size_t *out_len);
int    http_buf_detach(HTTP_BUF *buf, char **out_ptr, size_t *out_len);

/* Thread-sicheres Socket-Lesen in einen HTTP_BUF (Mutex wird beim recv nicht gehalten) */
int http_buf_recv_more(int sock, HTTP_BUF *buf);
int http_buf_recv_until_eof(int sock, HTTP_BUF *buf);

/* Zustandslose Wire- und Parser-Helfer (thread-sicher) */
const char *http_find_pattern(const char *hay, size_t hlen,
                              const char *needle, size_t nlen);
int  http_header_get(const char *h, size_t hlen, const char *name,
                     const char **val, size_t *vlen);
int  http_contains_token_ci(const char *v, size_t vlen, const char *token);
int  http_hex_val(char c);
int  http_parse_content_length(const char *val, size_t vlen,
                               size_t max_len, size_t *out_len);
int  http_read_chunked(int sock, HTTP_BUF *raw, size_t pos,
                       HTTP_BUF *body, size_t max_body_len);
int  http_send_all(int sock, const char *buf, size_t len);
void http_write_all(int fd, const char *buf, size_t len);
int  http_set_socket_timeouts(int fd, int timeout_ms);
int  http_set_cloexec(int fd);
int  http_set_nonblock(int fd);
int  http_set_blocking(int fd);
void http_send_response(int fd, int status_code,
                        const char *content_type, const char *body);

#endif /* LIB_C2JSON_HTTP_BUF_H */
