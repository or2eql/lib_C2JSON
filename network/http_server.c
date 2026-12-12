#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "http_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define LOCK_BIT_STATE  (1 << 0)
#define LOCK_BIT_PLUGIN (1 << 1)

#define POOL_BIT_MUTEX  (1 << 0)
#define POOL_BIT_EMPTY  (1 << 1)
#define POOL_BIT_FULL   (1 << 2)

enum {
  CLIENT_RX_MORE  = 0,
  CLIENT_RX_READY = 1,
  CLIENT_RX_CLOSE = 2
};

/* ============================================================================
 * Interne Helfer
 * ========================================================================== */

static long long monotonic_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static void drain_pipe(int fd) {
  if (fd < 0) return;
  char tmp[128];
  for (;;) {
    ssize_t n = read(fd, tmp, sizeof(tmp));
    if (n <= 0) {
      if (n < 0 && errno == EINTR) continue;
      break;
    }
  }
}

static void notify_pipe(int fd) {
  if (fd < 0) return;
  char b = 1;
  ssize_t r;
  do {
    r = write(fd, &b, 1);
  } while (r < 0 && errno == EINTR);
  (void)r;
}

static int create_wake_pipe(int p[2]) {
  p[0] = -1;
  p[1] = -1;
  if (pipe(p) != 0) return -1;
  if (http_set_nonblock(p[0]) != 0 || http_set_nonblock(p[1]) != 0 ||
      http_set_cloexec(p[0]) != 0 || http_set_cloexec(p[1]) != 0) {
    close(p[0]);
    close(p[1]);
    p[0] = -1;
    p[1] = -1;
    return -1;
  }
  return 0;
}

static void close_wake_pipe(int p[2]) {
  if (p[0] >= 0) {
    close(p[0]);
    p[0] = -1;
  }
  if (p[1] >= 0) {
    close(p[1]);
    p[1] = -1;
  }
}

void http_server_set_logger(HTTP_SERV *srv, http_log_fn fn,
                            void *user_data, HTTP_LOG_LEVEL level) {
  if (!srv) return;
  pthread_mutex_lock(&srv->state_lock);
  srv->log_fn = fn;
  srv->log_user_data = user_data;
  srv->log_level = level;
  pthread_mutex_unlock(&srv->state_lock);
}

static void server_log_v(HTTP_SERV *srv, int already_locked,
                         HTTP_LOG_LEVEL level, const char *fmt, va_list ap) {
  if (!fmt || level == HTTP_LOG_NONE) return;

  http_log_fn fn = NULL;
  void *ud = NULL;
  HTTP_LOG_LEVEL srv_lvl = HTTP_LOG_INFO;

  if (srv && (srv->locks_initialized & LOCK_BIT_STATE)) {
    if (!already_locked) pthread_mutex_lock(&srv->state_lock);
    fn = srv->log_fn;
    ud = srv->log_user_data;
    srv_lvl = srv->log_level;
    if (!already_locked) pthread_mutex_unlock(&srv->state_lock);
  }

  char msg[1024];
  vsnprintf(msg, sizeof(msg), fmt, ap);

  if (fn) {
    if (srv_lvl == HTTP_LOG_NONE || level > srv_lvl) return;
    fn(level, msg, ud);
  } else {
    if (srv && srv_lvl == HTTP_LOG_NONE) return;
    http_log_emit(level, "%s", msg);
  }
}

void http_server_log(HTTP_SERV *srv, HTTP_LOG_LEVEL level, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  server_log_v(srv, 0, level, fmt, ap);
  va_end(ap);
}

static void server_log_locked(HTTP_SERV *srv, HTTP_LOG_LEVEL level, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  server_log_v(srv, 1, level, fmt, ap);
  va_end(ap);
}

static HTTP_DATA_CLIENT *detach_client_locked(HTTP_SERV *srv, int client_fd) {
  for (int j = 1; j < srv->poll_count; j++) {
    if (srv->poll_array[j].fd == client_fd) {
      srv->poll_array[j] = srv->poll_array[srv->poll_count - 1];
      srv->poll_array[srv->poll_count - 1].fd = -1;
      srv->poll_array[srv->poll_count - 1].events = 0;
      srv->poll_array[srv->poll_count - 1].revents = 0;
      srv->poll_count--;
      break;
    }
  }

  HTTP_DATA_CLIENT *prev = NULL;
  HTTP_DATA_CLIENT *curr = srv->client_head;
  while (curr) {
    if (curr->fd_client_sock == client_fd) {
      if (prev) prev->next = curr->next;
      else srv->client_head = curr->next;
      curr->next = NULL;
      return curr;
    }
    prev = curr;
    curr = curr->next;
  }
  return NULL;
}

static void remove_client_locked(HTTP_SERV *srv, int client_fd) {
  HTTP_DATA_CLIENT *dc = detach_client_locked(srv, client_fd);
  if (dc) {
    http_data_client_destroy(&dc);
  } else if (client_fd >= 0) {
    close(client_fd);
  }
}

static int grow_poll_array_locked(HTTP_SERV *srv) {
  if (srv->poll_count < srv->poll_capacity) return 0;
  int max_cap = srv->max_clients + 1;
  if (srv->poll_capacity >= max_cap) return -1;

  int new_cap = srv->poll_capacity * 2;
  if (new_cap < 32) new_cap = 32;
  if (new_cap > max_cap) new_cap = max_cap;

  struct pollfd *np = realloc(srv->poll_array, (size_t)new_cap * sizeof(*np));
  if (!np) return -1;
  for (int i = srv->poll_capacity; i < new_cap; i++) {
    np[i].fd = -1;
    np[i].events = 0;
    np[i].revents = 0;
  }
  srv->poll_array = np;
  srv->poll_capacity = new_cap;
  return 0;
}

static void close_server_sockets_locked(HTTP_SERV *srv) {
  int listen_fd = srv->fd_create_sock;
  if (listen_fd >= 0) {
    close(listen_fd);
    srv->fd_create_sock = -1;
  }

  if (srv->poll_array && srv->poll_count > 0) {
    if (srv->poll_array[0].fd == listen_fd) srv->poll_array[0].fd = -1;
  }

  while (srv->client_head) {
    HTTP_DATA_CLIENT *next = srv->client_head->next;
    int cfd = srv->client_head->fd_client_sock;
    if (srv->poll_array) {
      for (int j = 0; j < srv->poll_count; j++) {
        if (srv->poll_array[j].fd == cfd) srv->poll_array[j].fd = -1;
      }
    }
    srv->client_head->next = NULL;
    http_data_client_destroy(&srv->client_head);
    srv->client_head = next;
  }

  if (srv->poll_array) {
    for (int j = 0; j < srv->poll_count; j++) {
      if (srv->poll_array[j].fd >= 0 && srv->poll_array[j].fd != listen_fd) {
        close(srv->poll_array[j].fd);
      }
      srv->poll_array[j].fd = -1;
      srv->poll_array[j].events = 0;
      srv->poll_array[j].revents = 0;
    }
  }
  srv->poll_count = 0;
}

/* ============================================================================
 * HTTP_SETUP
 * ========================================================================== */

int http_setup_init(HTTP_SETUP *cfg) {
  if (!cfg) return -1;
  memset(cfg, 0, sizeof(*cfg));
  cfg->port = 8080;
  cfg->addressfamily = AF_INET;
  cfg->max_clients = HTTP_MAX_CLIENTS;
  return 0;
}

void http_setup_destroy(HTTP_SETUP *cfg) {
  if (!cfg) return;
  if (cfg->_owned_mask & HTTP_SETUP_OWN_NAME) free(cfg->name_socket);
  if (cfg->_owned_mask & HTTP_SETUP_OWN_IP) free(cfg->ip_address);
  if ((cfg->_owned_mask & HTTP_SETUP_OWN_COOKIE) && cfg->cookie) {
    explicit_bzero(cfg->cookie, strlen(cfg->cookie));
    free(cfg->cookie);
  }
  if (cfg->_owned_mask & HTTP_SETUP_OWN_HWADDR) free(cfg->hwaddr);
  if (cfg->_owned_mask & HTTP_SETUP_OWN_MASK) free(cfg->netmask);
  if (cfg->_owned_mask & HTTP_SETUP_OWN_IFR) free(cfg->ifrname);
  memset(cfg, 0, sizeof(*cfg));
}

HTTP_SETUP *http_setup_create(void) {
  HTTP_SETUP *cfg = malloc(sizeof(*cfg));
  if (!cfg) return NULL;
  http_setup_init(cfg);
  return cfg;
}

void http_setup_free(HTTP_SETUP **cfg) {
  if (!cfg || !*cfg) return;
  http_setup_destroy(*cfg);
  free(*cfg);
  *cfg = NULL;
}

static int setup_set_str(char **field, unsigned int *mask, unsigned int bit,
                         const char *val, int wipe_old) {
  char *dup = NULL;
  if (val) {
    dup = strdup(val);
    if (!dup) return -1;
  }
  if ((*mask & bit) && *field) {
    if (wipe_old) explicit_bzero(*field, strlen(*field));
    free(*field);
  }
  *field = dup;
  if (dup) *mask |= bit;
  else *mask &= ~bit;
  return 0;
}

int http_setup_set_name(HTTP_SETUP *cfg, const char *name) {
  if (!cfg) return -1;
  return setup_set_str(&cfg->name_socket, &cfg->_owned_mask, HTTP_SETUP_OWN_NAME, name, 0);
}

int http_setup_set_ip(HTTP_SETUP *cfg, const char *ip) {
  if (!cfg) return -1;
  return setup_set_str(&cfg->ip_address, &cfg->_owned_mask, HTTP_SETUP_OWN_IP, ip, 0);
}

int http_setup_set_cookie(HTTP_SETUP *cfg, const char *cookie) {
  if (!cfg) return -1;
  return setup_set_str(&cfg->cookie, &cfg->_owned_mask, HTTP_SETUP_OWN_COOKIE, cookie, 1);
}

int http_setup_set_port(HTTP_SETUP *cfg, unsigned int port) {
  if (!cfg || port > 65535) return -1;
  cfg->port = port;
  return 0;
}

int http_setup_set_address_family(HTTP_SETUP *cfg, unsigned int af) {
  if (!cfg) return -1;
  cfg->addressfamily = af;
  return 0;
}

int http_setup_set_max_clients(HTTP_SETUP *cfg, int max_clients) {
  if (!cfg || max_clients < 0 || max_clients > HTTP_MAX_CLIENTS_LIMIT) return -1;
  cfg->max_clients = max_clients;
  return 0;
}

/* ============================================================================
 * HTTP_DATA_CLIENT
 * ========================================================================== */

int http_data_client_init_addr(HTTP_DATA_CLIENT **client, int fd,
                               const struct sockaddr *addr,
                               socklen_t addrlen, int poll_id) {
  if (!client || *client != NULL) return -1;
  HTTP_DATA_CLIENT *dc = calloc(1, sizeof(*dc));
  if (!dc) return -1;

  if (pthread_mutex_init(&dc->lock, NULL) != 0) {
    free(dc);
    return -1;
  }
  if (http_buf_init(&dc->rx_buf, 0) != HTTP_BUF_ERR_OK) {
    pthread_mutex_destroy(&dc->lock);
    free(dc);
    return -1;
  }

  dc->initialized = 1;
  dc->fd_client_sock = fd;
  dc->poll_ID = poll_id;
  dc->last_activity_ms = monotonic_ms();

  if (addr && addrlen > 0 && addrlen <= (socklen_t)sizeof(dc->client_storage)) {
    memcpy(&dc->client_storage, addr, addrlen);
    dc->client_addr_len = addrlen;
    if (addr->sa_family == AF_INET && addrlen >= (socklen_t)sizeof(struct sockaddr_in)) {
      const struct sockaddr_in *sin = (const struct sockaddr_in *)addr;
      dc->client_addr = *sin;
      dc->sport_client = (int)ntohs(sin->sin_port);
    } else if (addr->sa_family == AF_INET6 &&
               addrlen >= (socklen_t)sizeof(struct sockaddr_in6)) {
      const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)addr;
      dc->sport_client = (int)ntohs(sin6->sin6_port);
    }
  }

  *client = dc;
  return 0;
}

int http_data_client_init(HTTP_DATA_CLIENT **client, int fd,
                          const struct sockaddr_in *addr, int poll_id) {
  return http_data_client_init_addr(client, fd,
                                    (const struct sockaddr *)addr,
                                    addr ? (socklen_t)sizeof(*addr) : 0,
                                    poll_id);
}

void http_data_client_destroy(HTTP_DATA_CLIENT **client) {
  if (!client || !*client) return;
  HTTP_DATA_CLIENT *dc = *client;

  if (dc->initialized) {
    pthread_mutex_lock(&dc->lock);
    int fd = dc->fd_client_sock;
    dc->fd_client_sock = -1;
    dc->initialized = 0;
    pthread_mutex_unlock(&dc->lock);
    if (fd >= 0) close(fd);
    http_buf_secure_zero(&dc->rx_buf);
    http_buf_destroy(&dc->rx_buf);
    pthread_mutex_destroy(&dc->lock);
  } else {
    if (dc->fd_client_sock >= 0) close(dc->fd_client_sock);
    http_buf_destroy(&dc->rx_buf);
  }

  free(dc);
  *client = NULL;
}

/* ============================================================================
 * HTTP_SERV Initialisierung & Teardown
 * ========================================================================== */

static int apply_setup(const struct setup *config, HTTP_SERV *http) {
  if (!config || !http) return 0;

  if (config->name_socket && *config->name_socket) {
    http->name_sock = strdup(config->name_socket);
    if (!http->name_sock) return -1;
  }
  if (config->ip_address && *config->ip_address) {
    http->ip_address = strdup(config->ip_address);
    if (!http->ip_address) return -1;
  }
  if (config->cookie && *config->cookie) {
    http->cookie = strdup(config->cookie);
    if (!http->cookie) return -1;
  }
  if (config->addresstyp != 0)
    http->addr.sin_addr.s_addr = config->addresstyp;
  if (config->port != 0)
    http->dport = (int)config->port;
  if (config->addressfamily != 0)
    http->addr.sin_family = (sa_family_t)config->addressfamily;

  if (config->ifrname && *config->ifrname) {
    strncpy(http->ifr.ifr_name, config->ifrname, IFNAMSIZ - 1);
    http->ifr.ifr_name[IFNAMSIZ - 1] = '\0';
  }
  if (config->sa_family != 0)
    http->ifr.ifr_hwaddr.sa_family = (sa_family_t)config->sa_family;

  if (config->hwaddr && http->ifr.ifr_hwaddr.sa_family != 0) {
    unsigned char mac[6];
    int valid_mac = 0;
    if (sscanf(config->hwaddr, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx",
               &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5]) == 6) {
      valid_mac = 1;
    } else if (strnlen(config->hwaddr, 6) == 6) {
      memcpy(mac, config->hwaddr, 6);
      valid_mac = 1;
    }
    if (valid_mac) {
      int sock = socket(AF_INET, SOCK_DGRAM, 0);
      if (sock >= 0) {
        http_set_cloexec(sock);
        memcpy(http->ifr.ifr_hwaddr.sa_data, mac, 6);
        if (ioctl(sock, SIOCSIFHWADDR, &http->ifr) < 0)
          http_server_log(http, HTTP_LOG_WARN, "ioctl(SIOCSIFHWADDR): %s", strerror(errno));
        close(sock);
      }
    }
  }

  if (config->netmask && *config->netmask && *http->ifr.ifr_name && http->addr.sin_family != 0) {
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock >= 0) {
      http_set_cloexec(sock);
      struct sockaddr_in *addr = (struct sockaddr_in *)&http->ifr.ifr_netmask;
      addr->sin_family = AF_INET;
      if (inet_pton(AF_INET, config->netmask, &addr->sin_addr) == 1) {
        if (ioctl(sock, SIOCSIFNETMASK, &http->ifr) < 0)
          http_server_log(http, HTTP_LOG_WARN, "ioctl(SIOCSIFNETMASK): %s", strerror(errno));
      }
      close(sock);
    }
  }
  return 0;
}

int http_server_init(HTTP_SERV **server, const struct setup *config) {
  if (!server || *server != NULL) return -1;

  HTTP_SERV *s = calloc(1, sizeof(HTTP_SERV));
  if (!s) return -1;

  s->fd_create_sock = -1;
  s->wake_pipe[0] = -1;
  s->wake_pipe[1] = -1;
  s->log_level = HTTP_LOG_INFO;
  s->request_timeout_ms = HTTP_REQUEST_TIMEOUT_MS;

  if (pthread_mutex_init(&s->state_lock, NULL) != 0) {
    free(s);
    return -1;
  }
  s->locks_initialized |= LOCK_BIT_STATE;

  if (pthread_mutex_init(&s->plugin_lock, NULL) != 0) {
    destroy_http_server(&s);
    return -1;
  }
  s->locks_initialized |= LOCK_BIT_PLUGIN;

  if (create_wake_pipe(s->wake_pipe) != 0) {
    destroy_http_server(&s);
    return -1;
  }

  if (apply_setup(config, s) != 0) {
    destroy_http_server(&s);
    return -1;
  }

  int max_c = (config && config->max_clients > 0) ? config->max_clients : HTTP_MAX_CLIENTS;
  if (max_c > HTTP_MAX_CLIENTS_LIMIT) max_c = HTTP_MAX_CLIENTS_LIMIT;
  s->max_clients = max_c;

  s->policy = c2json_policy_init(s->name_sock);
  if (!s->policy) {
    destroy_http_server(&s);
    return -1;
  }
  s->owns_policy = 1;

  if (config && config->cookie && *config->cookie) {
    if (!s->cookie || !c2json_cookie_valid(s->cookie) ||
        c2json_cookie_set(c2json_policy_cookie(s->policy), s->cookie) != 0) {
      http_server_log(s, HTTP_LOG_ERROR,
                      "[-] Ungueltiges Cookie (%d-%d sichtbare Zeichen ohne Leerzeichen)",
                      C2JSON_COOKIE_MIN_LEN, C2JSON_COOKIE_MAX_LEN);
      destroy_http_server(&s);
      return -1;
    }
  }

  int init_cap = (s->max_clients < 32 ? s->max_clients : 32) + 1;
  s->poll_capacity = init_cap;
  s->poll_array = calloc((size_t)s->poll_capacity, sizeof(struct pollfd));
  s->plugin_registry = init_registry();
  if (!s->poll_array || !s->plugin_registry) {
    destroy_http_server(&s);
    return -1;
  }

  for (int i = 0; i < s->poll_capacity; i++) s->poll_array[i].fd = -1;
  s->running = 0;
  s->stop_requested = 0;
  *server = s;
  return 0;
}

HTTP_SERV *http_server_create(const HTTP_SETUP *config) {
  HTTP_SERV *s = NULL;
  if (http_server_init(&s, config) != 0) return NULL;
  return s;
}

void init_http_server(struct setup config, HTTP_SERV **server) {
  (void)http_server_init(server, &config);
}

void destroy_http_server(HTTP_SERV **server) {
  if (!server || !*server) return;
  HTTP_SERV *s = *server;

  if (s->locks_initialized & LOCK_BIT_STATE) pthread_mutex_lock(&s->state_lock);

  close_server_sockets_locked(s);
  close_wake_pipe(s->wake_pipe);

  free(s->poll_array);
  s->poll_array = NULL;
  s->poll_capacity = 0;

  if (s->scheduler_pipeline) {
    s->scheduler_pipeline->destroy_clist(&s->scheduler_pipeline);
    s->scheduler_pipeline = NULL;
  }

  if (s->owns_policy && s->policy) {
    c2json_policy_destroy(&s->policy);
  }
  s->policy = NULL;
  s->owns_policy = 0;

  free(s->name_sock);
  s->name_sock = NULL;
  free(s->ip_address);
  s->ip_address = NULL;
  if (s->cookie) {
    explicit_bzero(s->cookie, strlen(s->cookie));
    free(s->cookie);
    s->cookie = NULL;
  }

  if (s->locks_initialized & LOCK_BIT_STATE) pthread_mutex_unlock(&s->state_lock);

  if (s->locks_initialized & LOCK_BIT_PLUGIN) pthread_mutex_lock(&s->plugin_lock);
  if (s->plugin_registry) destroy_registry(&s->plugin_registry);
  if (s->locks_initialized & LOCK_BIT_PLUGIN) pthread_mutex_unlock(&s->plugin_lock);

  if (s->locks_initialized & LOCK_BIT_PLUGIN) pthread_mutex_destroy(&s->plugin_lock);
  if (s->locks_initialized & LOCK_BIT_STATE) pthread_mutex_destroy(&s->state_lock);
  s->locks_initialized = 0;

  explicit_bzero(s, sizeof(*s));
  free(s);
  *server = NULL;
}

void http_server_destroy(HTTP_SERV **server) {
  destroy_http_server(server);
}

/* ============================================================================
 * Thread-sichere Getter / Setter / Stop
 * ========================================================================== */

c2json_policy *http_server_policy(HTTP_SERV *srv) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return NULL;
  pthread_mutex_lock(&srv->state_lock);
  c2json_policy *pol = srv->policy;
  pthread_mutex_unlock(&srv->state_lock);
  return pol;
}

int http_server_set_policy(HTTP_SERV *srv, c2json_policy *policy) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return -1;
  pthread_mutex_lock(&srv->state_lock);
  if (srv->owns_policy && srv->policy && srv->policy != policy) {
    c2json_policy_destroy(&srv->policy);
  }
  srv->policy = policy;
  srv->owns_policy = 0;
  pthread_mutex_unlock(&srv->state_lock);
  return 0;
}

int http_server_set_cookie(HTTP_SERV *srv, const char *cookie) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return -1;
  if (cookie && !c2json_cookie_valid(cookie)) return -1;

  char *dup = NULL;
  if (cookie) {
    dup = strdup(cookie);
    if (!dup) return -1;
  }

  pthread_mutex_lock(&srv->state_lock);
  if (srv->policy && c2json_cookie_set(c2json_policy_cookie(srv->policy), cookie) != 0) {
    pthread_mutex_unlock(&srv->state_lock);
    if (dup) {
      explicit_bzero(dup, strlen(dup));
      free(dup);
    }
    return -1;
  }
  if (srv->cookie) {
    explicit_bzero(srv->cookie, strlen(srv->cookie));
    free(srv->cookie);
  }
  srv->cookie = dup;
  pthread_mutex_unlock(&srv->state_lock);
  return 0;
}

void http_server_set_request_timeout(HTTP_SERV *srv, int timeout_ms) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return;
  pthread_mutex_lock(&srv->state_lock);
  srv->request_timeout_ms = timeout_ms > 0 ? timeout_ms : HTTP_REQUEST_TIMEOUT_MS;
  pthread_mutex_unlock(&srv->state_lock);
}

int http_server_is_running(HTTP_SERV *srv) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return 0;
  pthread_mutex_lock(&srv->state_lock);
  int r = srv->running;
  pthread_mutex_unlock(&srv->state_lock);
  return r;
}

void http_server_stop(HTTP_SERV *srv) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return;
  pthread_mutex_lock(&srv->state_lock);
  srv->stop_requested = 1;
  srv->running = 0;
  int wfd = srv->wake_pipe[1];
  pthread_mutex_unlock(&srv->state_lock);
  notify_pipe(wfd);
}

int http_server_get_port(HTTP_SERV *srv) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return 0;
  pthread_mutex_lock(&srv->state_lock);
  int p = srv->dport;
  pthread_mutex_unlock(&srv->state_lock);
  return p;
}

int http_server_copy_name(HTTP_SERV *srv, char *buf, size_t size) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE) || !buf || size == 0) return -1;
  pthread_mutex_lock(&srv->state_lock);
  const char *src = srv->name_sock ? srv->name_sock : "";
  size_t len = strlen(src);
  int rc = (len < size) ? 0 : -1;
  if (rc == 0) memcpy(buf, src, len + 1);
  pthread_mutex_unlock(&srv->state_lock);
  return rc;
}

int http_server_copy_ip(HTTP_SERV *srv, char *buf, size_t size) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE) || !buf || size == 0) return -1;
  pthread_mutex_lock(&srv->state_lock);
  const char *src = srv->ip_address ? srv->ip_address : "";
  size_t len = strlen(src);
  int rc = (len < size) ? 0 : -1;
  if (rc == 0) memcpy(buf, src, len + 1);
  pthread_mutex_unlock(&srv->state_lock);
  return rc;
}

/* ============================================================================
 * Socket & Non-Blocking Request-Verarbeitung (IPv4 + IPv6)
 * ========================================================================== */

static int bind_is_loopback_locked(const HTTP_SERV *srv) {
  if (!srv->ip_address || !*srv->ip_address) return 0;
  struct in_addr a4;
  if (inet_pton(AF_INET, srv->ip_address, &a4) == 1) {
    return (ntohl(a4.s_addr) >> 24) == 127;
  }
  struct in6_addr a6;
  if (inet_pton(AF_INET6, srv->ip_address, &a6) == 1) {
    return IN6_IS_ADDR_LOOPBACK(&a6);
  }
  return 0;
}

static int server_has_cookie_locked(const HTTP_SERV *srv) {
  char ck[C2JSON_COOKIE_MAX_LEN + 1];
  if (srv->policy && c2json_cookie_copy(c2json_policy_cookie(srv->policy), ck, sizeof(ck)) == 0) {
    explicit_bzero(ck, sizeof(ck));
    return 1;
  }
  return srv->cookie != NULL && *srv->cookie != '\0';
}

static int http_create_and_listen_locked(HTTP_SERV *srv) {
  if (!srv || !srv->poll_array || srv->poll_capacity < 1) return -1;
  if (srv->fd_create_sock >= 0) return -1;

  if (!server_has_cookie_locked(srv) && !bind_is_loopback_locked(srv)) {
    server_log_locked(srv, HTTP_LOG_ERROR,
                      "[-] Abgelehnt: Bind auf '%s' ohne Cookie. Setze ein Cookie "
                      "oder binde an 127.0.0.1 / ::1.",
                      (srv->ip_address && *srv->ip_address) ? srv->ip_address : "0.0.0.0");
    return -7;
  }

  int use_v6 = (srv->addr.sin_family == AF_INET6) ||
               (srv->ip_address && strchr(srv->ip_address, ':') != NULL);
  int family = use_v6 ? AF_INET6 : AF_INET;
  uint16_t port = (uint16_t)(srv->dport ? srv->dport : 8080);

  int fd = socket(family, SOCK_STREAM, 0);
  if (fd < 0) {
    server_log_locked(srv, HTTP_LOG_ERROR, "socket: %s", strerror(errno));
    return -2;
  }
  http_set_cloexec(fd);

  int opt = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
    server_log_locked(srv, HTTP_LOG_ERROR, "setsockopt(SO_REUSEADDR): %s", strerror(errno));
    close(fd);
    return -3;
  }

  memset(&srv->bind_addr, 0, sizeof(srv->bind_addr));
  if (use_v6) {
    struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)&srv->bind_addr;
    sin6->sin6_family = AF_INET6;
    sin6->sin6_port = htons(port);
    if (srv->ip_address && *srv->ip_address) {
      if (inet_pton(AF_INET6, srv->ip_address, &sin6->sin6_addr) != 1) {
        server_log_locked(srv, HTTP_LOG_ERROR, "[-] Ungueltige IPv6-Adresse: %s", srv->ip_address);
        close(fd);
        return -6;
      }
    } else {
      int v6only = 0;
      (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
      sin6->sin6_addr = in6addr_any;
    }
    srv->bind_addr_len = (socklen_t)sizeof(*sin6);
  } else {
    memset(&srv->addr, 0, sizeof(srv->addr));
    srv->addr.sin_family = AF_INET;
    srv->addr.sin_port = htons(port);
    if (srv->ip_address && *srv->ip_address) {
      if (inet_pton(AF_INET, srv->ip_address, &srv->addr.sin_addr) != 1) {
        server_log_locked(srv, HTTP_LOG_ERROR, "[-] Ungueltige IP-Adresse: %s", srv->ip_address);
        close(fd);
        return -6;
      }
    } else {
      srv->addr.sin_addr.s_addr = INADDR_ANY;
    }
    memcpy(&srv->bind_addr, &srv->addr, sizeof(srv->addr));
    srv->bind_addr_len = (socklen_t)sizeof(srv->addr);
  }

  if (bind(fd, (struct sockaddr *)&srv->bind_addr, srv->bind_addr_len) < 0) {
    server_log_locked(srv, HTTP_LOG_ERROR, "bind: %s", strerror(errno));
    close(fd);
    return -4;
  }

  int backlog = srv->max_clients > 0 ? srv->max_clients : HTTP_MAX_CLIENTS;
  if (listen(fd, backlog) < 0) {
    server_log_locked(srv, HTTP_LOG_ERROR, "listen: %s", strerror(errno));
    close(fd);
    return -5;
  }

  srv->fd_create_sock = fd;
  srv->poll_array[0].fd = fd;
  srv->poll_array[0].events = POLLIN;
  srv->poll_array[0].revents = 0;
  srv->poll_count = 1;
  return 0;
}

int http_create_and_listen(HTTP_SERV *srv) {
  if (!srv || !(srv->locks_initialized & LOCK_BIT_STATE)) return -1;
  pthread_mutex_lock(&srv->state_lock);
  int rc = http_create_and_listen_locked(srv);
  pthread_mutex_unlock(&srv->state_lock);
  return rc;
}

static int read_client_nonblocking(HTTP_DATA_CLIENT *dc) {
  if (!dc || dc->fd_client_sock < 0) return CLIENT_RX_CLOSE;

  char tmp[4096];
  size_t read_budget = 64u * 1024u;
  int got_eof = 0;

  while (read_budget > 0) {
    ssize_t n = recv(dc->fd_client_sock, tmp, sizeof(tmp), 0);
    if (n > 0) {
      dc->last_activity_ms = monotonic_ms();
      if (http_buf_append(&dc->rx_buf, tmp, (size_t)n) != HTTP_BUF_ERR_OK) {
        dc->parse_err = -4;
        explicit_bzero(tmp, sizeof(tmp));
        return CLIENT_RX_READY;
      }
      read_budget -= (size_t)n;

      pthread_mutex_lock(&dc->rx_buf.lock);
      if (!dc->headers_done && dc->rx_buf.len >= 4 &&
          strncmp(dc->rx_buf.p, "quit", 4) == 0) {
        int quit_done = (dc->rx_buf.len == 4 ||
                         dc->rx_buf.p[4] == '\r' ||
                         dc->rx_buf.p[4] == '\n' ||
                         memchr(dc->rx_buf.p, '\n', dc->rx_buf.len) != NULL);
        pthread_mutex_unlock(&dc->rx_buf.lock);
        if (quit_done) {
          explicit_bzero(tmp, sizeof(tmp));
          return CLIENT_RX_READY;
        }
        continue;
      }

      if (!dc->headers_done) {
        const char *f = http_find_pattern(dc->rx_buf.p + dc->scan_from,
                                          dc->rx_buf.len - dc->scan_from,
                                          "\r\n\r\n", 4);
        if (f) {
          dc->headers_done = 1;
          size_t hdr_len = (size_t)(f - dc->rx_buf.p) + 4;
          if (hdr_len > HTTP01_MAX_HEADER_LEN) {
            dc->parse_err = -2;
          } else {
            size_t content_len = 0;
            const char *v = NULL;
            size_t vl = 0;
            if (http_header_get(dc->rx_buf.p, hdr_len, "Transfer-Encoding", &v, &vl) &&
                !http_contains_token_ci(v, vl, "identity")) {
              dc->parse_err = -6;
            } else if (http_header_get(dc->rx_buf.p, hdr_len, "Content-Length", &v, &vl)) {
              int cl_rc = http_parse_content_length(v, vl, HTTP01_MAX_BODY_LEN, &content_len);
              if (cl_rc == HTTP_BUF_ERR_TOOBIG) dc->parse_err = -3;
              else if (cl_rc != HTTP_BUF_ERR_OK) dc->parse_err = -5;
            }
            dc->expected_total = hdr_len + content_len;
          }
        } else {
          dc->scan_from = dc->rx_buf.len >= 3 ? dc->rx_buf.len - 3 : 0;
          if (dc->rx_buf.len > HTTP01_MAX_HEADER_LEN) dc->parse_err = -2;
        }
      }

      int ready = (dc->parse_err != 0) ||
                  (dc->headers_done && dc->rx_buf.len >= dc->expected_total);
      pthread_mutex_unlock(&dc->rx_buf.lock);

      if (ready) {
        explicit_bzero(tmp, sizeof(tmp));
        return CLIENT_RX_READY;
      }
      if ((size_t)n < sizeof(tmp)) break;
    } else if (n == 0) {
      got_eof = 1;
      break;
    } else {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      explicit_bzero(tmp, sizeof(tmp));
      return CLIENT_RX_CLOSE;
    }
  }

  explicit_bzero(tmp, sizeof(tmp));

  if (got_eof) {
    size_t cur_len = http_buf_len(&dc->rx_buf);
    if (cur_len == 0) return CLIENT_RX_CLOSE;
    pthread_mutex_lock(&dc->rx_buf.lock);
    int is_quit = (cur_len >= 4 && strncmp(dc->rx_buf.p, "quit", 4) == 0);
    pthread_mutex_unlock(&dc->rx_buf.lock);
    if (is_quit || dc->headers_done) return CLIENT_RX_READY;
    return CLIENT_RX_CLOSE;
  }

  return CLIENT_RX_MORE;
}

static int process_client_request(HTTP_SERV *srv, HTTP_DATA_CLIENT *dc, HTTP_SWARM *swarm) {
  if (!srv || !dc) {
    http_data_client_destroy(&dc);
    return HTTP_ACTION_OK;
  }

  int fd = dc->fd_client_sock;
  if (fd >= 0) {
    (void)http_set_blocking(fd);
    (void)http_set_socket_timeouts(fd, HTTP01_TIMEOUT_SEC * 1000);
  }

  int res = HTTP_ACTION_OK;
  if (dc->parse_err == -2) {
    http_send_response(fd, 431, "application/json", "{\"error\":\"header_too_large\"}");
  } else if (dc->parse_err == -3) {
    http_send_response(fd, 413, "application/json", "{\"error\":\"body_too_large\"}");
  } else if (dc->parse_err == -5) {
    http_send_response(fd, 400, "application/json", "{\"error\":\"invalid_content_length\"}");
  } else if (dc->parse_err == -6) {
    http_send_response(fd, 501, "application/json", "{\"error\":\"chunked_request_unsupported\"}");
  } else if (dc->parse_err == -4) {
    http_send_response(fd, 500, "application/json", "{\"error\":\"oom\"}");
  } else {
    char *req = NULL;
    size_t req_len = 0;
    if (http_buf_detach(&dc->rx_buf, &req, &req_len) == HTTP_BUF_ERR_OK && req_len > 0) {
      res = http_eval(srv, fd, req);
    }
    if (req) {
      explicit_bzero(req, req_len);
      free(req);
    }
  }

  if (res == HTTP_ACTION_SHUTDOWN && swarm) {
    http_swarm_stop(swarm);
  }

  http_data_client_destroy(&dc);
  return res;
}

int step_scheduler_pipeline(CLIST *pipeline) {
  if (!pipeline || !pipeline->base_list || pipeline->base_list->size == 0)
    return 0;

  DNODE *curr = pipeline->base_list->head;
  ABSTRACT_STATE_INTERFACE *vtable = (ABSTRACT_STATE_INTERFACE *)pipeline->vtable;

  while (curr != NULL) {
    CNODE *cnode = (CNODE *)curr->data;
    DNODE *next = curr->next;
    if (cnode && cnode->inst && cnode->inst->data && vtable && vtable->execute_state) {
      if (vtable->execute_state(cnode->inst->data) == 1)
        pipeline->remove_current_step(pipeline, cnode);
    }
    curr = next;
  }
  return pipeline->base_list->size;
}

/* ============================================================================
 * HTTP_POOL (Begrenzter POSIX-Worker-Threadpool)
 * ========================================================================== */

static void *pool_worker_fn(void *arg) {
  HTTP_POOL *pool = (HTTP_POOL *)arg;

  for (;;) {
    pthread_mutex_lock(&pool->lock);
    while (pool->queue_count == 0 && !pool->shutdown) {
      pthread_cond_wait(&pool->not_empty, &pool->lock);
    }
    if (pool->queue_count == 0 && pool->shutdown) {
      pthread_mutex_unlock(&pool->lock);
      break;
    }

    HTTP_POOL_TASK task = pool->queue[pool->queue_head];
    pool->queue_head = (pool->queue_head + 1) % pool->queue_cap;
    pool->queue_count--;
    pthread_cond_signal(&pool->not_full);
    pthread_mutex_unlock(&pool->lock);

    (void)process_client_request(task.srv, task.client, task.swarm);
  }
  return NULL;
}

int http_pool_init(HTTP_POOL **pool, int num_threads, size_t queue_cap) {
  if (!pool || *pool != NULL || num_threads <= 0 || queue_cap == 0) return -1;

  HTTP_POOL *p = calloc(1, sizeof(*p));
  if (!p) return -1;

  if (pthread_mutex_init(&p->lock, NULL) != 0) {
    free(p);
    return -1;
  }
  p->sync_primitives_mask |= POOL_BIT_MUTEX;

  if (pthread_cond_init(&p->not_empty, NULL) != 0) {
    http_pool_destroy(&p);
    return -1;
  }
  p->sync_primitives_mask |= POOL_BIT_EMPTY;

  if (pthread_cond_init(&p->not_full, NULL) != 0) {
    http_pool_destroy(&p);
    return -1;
  }
  p->sync_primitives_mask |= POOL_BIT_FULL;

  p->queue = calloc(queue_cap, sizeof(*p->queue));
  p->threads = calloc((size_t)num_threads, sizeof(*p->threads));
  if (!p->queue || !p->threads) {
    http_pool_destroy(&p);
    return -1;
  }
  p->queue_cap = queue_cap;

  for (int i = 0; i < num_threads; i++) {
    if (pthread_create(&p->threads[i], NULL, pool_worker_fn, p) != 0) {
      p->num_threads = i;
      http_pool_destroy(&p);
      return -1;
    }
  }
  p->num_threads = num_threads;
  *pool = p;
  return 0;
}

void http_pool_destroy(HTTP_POOL **pool) {
  if (!pool || !*pool) return;
  HTTP_POOL *p = *pool;

  if (p->sync_primitives_mask & POOL_BIT_MUTEX) {
    pthread_mutex_lock(&p->lock);
    p->shutdown = 1;
    if (p->sync_primitives_mask & POOL_BIT_EMPTY) pthread_cond_broadcast(&p->not_empty);
    if (p->sync_primitives_mask & POOL_BIT_FULL) pthread_cond_broadcast(&p->not_full);
    pthread_mutex_unlock(&p->lock);
  }

  for (int i = 0; i < p->num_threads; i++) {
    pthread_join(p->threads[i], NULL);
  }

  /* Uebrige nicht abgearbeitete Tasks (falls Fehler beim Start) freigeben */
  while (p->queue_count > 0) {
    HTTP_POOL_TASK task = p->queue[p->queue_head];
    p->queue_head = (p->queue_head + 1) % p->queue_cap;
    p->queue_count--;
    http_data_client_destroy(&task.client);
  }

  free(p->threads);
  free(p->queue);
  if (p->sync_primitives_mask & POOL_BIT_FULL) pthread_cond_destroy(&p->not_full);
  if (p->sync_primitives_mask & POOL_BIT_EMPTY) pthread_cond_destroy(&p->not_empty);
  if (p->sync_primitives_mask & POOL_BIT_MUTEX) pthread_mutex_destroy(&p->lock);
  free(p);
  *pool = NULL;
}

int http_pool_submit(HTTP_POOL *pool, const HTTP_POOL_TASK *task) {
  if (!pool || !task || !task->srv || !task->client) return -1;

  pthread_mutex_lock(&pool->lock);
  while (pool->queue_count == pool->queue_cap && !pool->shutdown) {
    pthread_cond_wait(&pool->not_full, &pool->lock);
  }
  if (pool->shutdown) {
    pthread_mutex_unlock(&pool->lock);
    return -1;
  }
  pool->queue[pool->queue_tail] = *task;
  pool->queue_tail = (pool->queue_tail + 1) % pool->queue_cap;
  pool->queue_count++;
  pthread_cond_signal(&pool->not_empty);
  pthread_mutex_unlock(&pool->lock);
  return 0;
}

int http_pool_try_submit(HTTP_POOL *pool, const HTTP_POOL_TASK *task) {
  if (!pool || !task || !task->srv || !task->client) return -1;

  pthread_mutex_lock(&pool->lock);
  if (pool->shutdown) {
    pthread_mutex_unlock(&pool->lock);
    return -1;
  }
  if (pool->queue_count == pool->queue_cap) {
    pthread_mutex_unlock(&pool->lock);
    return -2;
  }
  pool->queue[pool->queue_tail] = *task;
  pool->queue_tail = (pool->queue_tail + 1) % pool->queue_cap;
  pool->queue_count++;
  pthread_cond_signal(&pool->not_empty);
  pthread_mutex_unlock(&pool->lock);
  return 0;
}

/* ============================================================================
 * HTTP_SWARM (Non-Blocking Multiplex-Schwarm mit POSIX-Worker-Pool)
 * ========================================================================== */

int http_swarm_init(HTTP_SWARM **swarm) {
  if (!swarm || *swarm != NULL) return -1;

  HTTP_SWARM *s = calloc(1, sizeof(*s));
  if (!s) return -1;

  s->wake_pipe[0] = -1;
  s->wake_pipe[1] = -1;
  s->num_workers = HTTP_DEFAULT_WORKERS;

  if (pthread_mutex_init(&s->lock, NULL) != 0) {
    free(s);
    return -1;
  }
  s->lock_initialized = 1;

  if (create_wake_pipe(s->wake_pipe) != 0) {
    http_swarm_destroy(&s);
    return -1;
  }

  s->eval_vtable = &http_eval_vtable;
  *swarm = s;
  return 0;
}

HTTP_SWARM *http_swarm_create(void) {
  HTTP_SWARM *s = NULL;
  if (http_swarm_init(&s) != 0) return NULL;
  return s;
}

void http_swarm_destroy(HTTP_SWARM **swarm) {
  if (!swarm || !*swarm) return;
  HTTP_SWARM *s = *swarm;

  if (s->lock_initialized) pthread_mutex_lock(&s->lock);
  close_wake_pipe(s->wake_pipe);
  free(s->master_fds);
  s->master_fds = NULL;
  free(s->map);
  s->map = NULL;
  s->total_capacity = 0;
  s->count = 0;
  s->running = 0;
  s->stop_requested = 0;
  if (s->lock_initialized) {
    s->lock_initialized = 0;
    pthread_mutex_unlock(&s->lock);
    pthread_mutex_destroy(&s->lock);
  }

  free(s);
  *swarm = NULL;
}

int http_swarm_add(HTTP_SWARM *swarm, HTTP_SERV *srv) {
  if (!swarm || !srv) return -1;

  pthread_mutex_lock(&swarm->lock);
  for (int i = 0; i < swarm->count; i++) {
    if (swarm->servers[i] == srv) {
      pthread_mutex_unlock(&swarm->lock);
      return 0;
    }
  }
  if (swarm->count >= MAX_SWARM_NODES) {
    pthread_mutex_unlock(&swarm->lock);
    return -1;
  }
  swarm->servers[swarm->count++] = srv;
  int wfd = swarm->wake_pipe[1];
  pthread_mutex_unlock(&swarm->lock);

  notify_pipe(wfd);
  return 0;
}

int http_swarm_remove(HTTP_SWARM *swarm, HTTP_SERV *srv) {
  if (!swarm || !srv) return -1;

  int removed = -1;
  pthread_mutex_lock(&swarm->lock);
  for (int i = 0; i < swarm->count; i++) {
    if (swarm->servers[i] == srv) {
      for (int j = i; j + 1 < swarm->count; j++) {
        swarm->servers[j] = swarm->servers[j + 1];
      }
      swarm->servers[--swarm->count] = NULL;
      removed = 0;
      break;
    }
  }
  int wfd = swarm->wake_pipe[1];
  pthread_mutex_unlock(&swarm->lock);

  if (removed == 0) notify_pipe(wfd);
  return removed;
}

int http_swarm_set_workers(HTTP_SWARM *swarm, int num_workers) {
  if (!swarm || num_workers < 0 || num_workers > 64) return -1;
  pthread_mutex_lock(&swarm->lock);
  if (swarm->running) {
    pthread_mutex_unlock(&swarm->lock);
    return -1;
  }
  swarm->num_workers = num_workers;
  pthread_mutex_unlock(&swarm->lock);
  return 0;
}

int http_swarm_count(HTTP_SWARM *swarm) {
  if (!swarm) return 0;
  pthread_mutex_lock(&swarm->lock);
  int c = swarm->count;
  pthread_mutex_unlock(&swarm->lock);
  return c;
}

int http_swarm_is_running(HTTP_SWARM *swarm) {
  if (!swarm) return 0;
  pthread_mutex_lock(&swarm->lock);
  int r = swarm->running;
  pthread_mutex_unlock(&swarm->lock);
  return r;
}

void http_swarm_stop(HTTP_SWARM *swarm) {
  if (!swarm) return;
  pthread_mutex_lock(&swarm->lock);
  swarm->stop_requested = 1;
  swarm->running = 0;
  int wfd = swarm->wake_pipe[1];
  pthread_mutex_unlock(&swarm->lock);
  notify_pipe(wfd);
}

static int prepare_swarm_node(HTTP_SERV *srv, int idx,
                              const ABSTRACT_STATE_INTERFACE *eval_vtable) {
  pthread_mutex_lock(&srv->state_lock);
  if (srv->fd_create_sock < 0 && http_create_and_listen_locked(srv) != 0) {
    int port = srv->dport;
    pthread_mutex_unlock(&srv->state_lock);
    http_server_log(srv, HTTP_LOG_ERROR, "[-] Binden fehlgeschlagen auf Port %d", port);
    return -2;
  }
  if (!srv->scheduler_pipeline) {
    init_clist(&srv->scheduler_pipeline);
    if (!srv->scheduler_pipeline) {
      pthread_mutex_unlock(&srv->state_lock);
      return -3;
    }
    srv->scheduler_pipeline->vtable = (void *)eval_vtable;
  }
  srv->stop_requested = 0;
  srv->running = 1;
  int port = srv->dport;
  const char *name = srv->name_sock ? srv->name_sock : "unnamed";
  server_log_locked(srv, HTTP_LOG_INFO, "[*] Schwarm-Knoten %d [%s] bereit auf Port %d",
                    idx + 1, name, port);
  pthread_mutex_unlock(&srv->state_lock);
  return 0;
}

static int ensure_swarm_buffers(HTTP_SWARM *swarm, int needed_cap) {
  if (needed_cap <= swarm->total_capacity) return 0;
  struct pollfd *nfds = realloc(swarm->master_fds, (size_t)needed_cap * sizeof(*nfds));
  if (!nfds) return -1;
  swarm->master_fds = nfds;

  PollMap *nmap = realloc(swarm->map, (size_t)needed_cap * sizeof(*nmap));
  if (!nmap) return -1;
  swarm->map = nmap;
  swarm->total_capacity = needed_cap;
  return 0;
}

static int server_pipeline_has_tasks(HTTP_SERV *srv) {
  if (!srv) return 0;
  pthread_mutex_lock(&srv->state_lock);
  CLIST *pipe = srv->scheduler_pipeline;
  pthread_mutex_unlock(&srv->state_lock);
  if (!pipe) return 0;

  pthread_mutex_lock(&srv->plugin_lock);
  int has = pipe->base_list && pipe->base_list->size > 0;
  pthread_mutex_unlock(&srv->plugin_lock);
  return has;
}

static void expire_idle_clients(HTTP_SERV *srv, long long now_ms, int *next_timeout_ms) {
  HTTP_DATA_CLIENT *expired_list = NULL;

  pthread_mutex_lock(&srv->state_lock);
  int req_timeout = srv->request_timeout_ms > 0 ? srv->request_timeout_ms : HTTP_REQUEST_TIMEOUT_MS;
  HTTP_DATA_CLIENT *curr = srv->client_head;
  while (curr) {
    HTTP_DATA_CLIENT *next = curr->next;
    long long age = now_ms - curr->last_activity_ms;
    if (age >= req_timeout) {
      HTTP_DATA_CLIENT *det = detach_client_locked(srv, curr->fd_client_sock);
      if (det) {
        det->next = expired_list;
        expired_list = det;
      }
    } else {
      int rem = (int)(req_timeout - age);
      if (rem < *next_timeout_ms) *next_timeout_ms = rem;
    }
    curr = next;
  }
  pthread_mutex_unlock(&srv->state_lock);

  while (expired_list) {
    HTTP_DATA_CLIENT *dc = expired_list;
    expired_list = dc->next;
    dc->next = NULL;
    if (dc->fd_client_sock >= 0) {
      (void)http_set_blocking(dc->fd_client_sock);
      (void)http_set_socket_timeouts(dc->fd_client_sock, 500);
      http_send_response(dc->fd_client_sock, 408, "application/json",
                         "{\"error\":\"request_timeout\"}");
    }
    http_data_client_destroy(&dc);
  }
}

int http_swarm_run(HTTP_SWARM *swarm) {
  if (!swarm) return -1;

  HTTP_SERV *local_servers[MAX_SWARM_NODES];
  int local_count = 0;

  pthread_mutex_lock(&swarm->lock);
  if (swarm->running || swarm->count <= 0) {
    pthread_mutex_unlock(&swarm->lock);
    return -1;
  }
  swarm->running = 1;
  swarm->stop_requested = 0;
  local_count = swarm->count;
  for (int i = 0; i < local_count; i++) local_servers[i] = swarm->servers[i];
  const ABSTRACT_STATE_INTERFACE *eval_vtable =
      swarm->eval_vtable ? swarm->eval_vtable : &http_eval_vtable;
  int swarm_wake_r = swarm->wake_pipe[0];
  int num_workers = swarm->num_workers;
  pthread_mutex_unlock(&swarm->lock);

  for (int i = 0; i < local_count; i++) {
    if (!local_servers[i]) continue;
    int rc = prepare_swarm_node(local_servers[i], i, eval_vtable);
    if (rc != 0) {
      for (int k = 0; k < i; k++) {
        if (!local_servers[k]) continue;
        pthread_mutex_lock(&local_servers[k]->state_lock);
        close_server_sockets_locked(local_servers[k]);
        local_servers[k]->running = 0;
        pthread_mutex_unlock(&local_servers[k]->state_lock);
      }
      pthread_mutex_lock(&swarm->lock);
      swarm->running = 0;
      pthread_mutex_unlock(&swarm->lock);
      return rc;
    }
  }

  HTTP_POOL *pool = NULL;
  if (num_workers > 0) {
    if (http_pool_init(&pool, num_workers, 256) != 0) {
      for (int k = 0; k < local_count; k++) {
        if (!local_servers[k]) continue;
        pthread_mutex_lock(&local_servers[k]->state_lock);
        close_server_sockets_locked(local_servers[k]);
        local_servers[k]->running = 0;
        pthread_mutex_unlock(&local_servers[k]->state_lock);
      }
      pthread_mutex_lock(&swarm->lock);
      swarm->running = 0;
      pthread_mutex_unlock(&swarm->lock);
      return -3;
    }
  }

  int idle_time_ms = 0;

  for (;;) {
    pthread_mutex_lock(&swarm->lock);
    int stop_swarm = swarm->stop_requested;
    local_count = swarm->count;
    for (int i = 0; i < local_count; i++) local_servers[i] = swarm->servers[i];
    pthread_mutex_unlock(&swarm->lock);

    if (stop_swarm) break;

    long long now_ms = monotonic_ms();
    int timeout = 250;
    int has_tasks = 0;
    int active_nodes = 0;
    int needed_cap = 1;

    for (int i = 0; i < local_count; i++) {
      HTTP_SERV *srv = local_servers[i];
      if (!srv) continue;

      expire_idle_clients(srv, now_ms, &timeout);

      pthread_mutex_lock(&srv->state_lock);
      if (!srv->running && !srv->stop_requested && srv->fd_create_sock < 0) {
        pthread_mutex_unlock(&srv->state_lock);
        if (prepare_swarm_node(srv, i, eval_vtable) != 0) continue;
        pthread_mutex_lock(&srv->state_lock);
      }
      if (srv->running && !srv->stop_requested) {
        active_nodes++;
        needed_cap += 1 + srv->poll_count;
      }
      pthread_mutex_unlock(&srv->state_lock);
      if (server_pipeline_has_tasks(srv)) has_tasks = 1;
    }

    if (active_nodes == 0) break;
    if (has_tasks && timeout > 10) timeout = 10;
    if (timeout < 10) timeout = 10;

    if (ensure_swarm_buffers(swarm, needed_cap) != 0) break;
    struct pollfd *master_fds = swarm->master_fds;
    PollMap *map = swarm->map;

    int total_fds = 0;
    if (swarm_wake_r >= 0) {
      master_fds[total_fds].fd = swarm_wake_r;
      master_fds[total_fds].events = POLLIN;
      master_fds[total_fds].revents = 0;
      map[total_fds].srv = NULL;
      map[total_fds].local_idx = -1;
      total_fds++;
    }

    for (int s_idx = 0; s_idx < local_count; s_idx++) {
      HTTP_SERV *srv = local_servers[s_idx];
      if (!srv) continue;

      pthread_mutex_lock(&srv->state_lock);
      if (srv->running && !srv->stop_requested) {
        if (srv->wake_pipe[0] >= 0 && total_fds < swarm->total_capacity) {
          master_fds[total_fds].fd = srv->wake_pipe[0];
          master_fds[total_fds].events = POLLIN;
          master_fds[total_fds].revents = 0;
          map[total_fds].srv = srv;
          map[total_fds].local_idx = -2;
          total_fds++;
        }
        for (int l_idx = 0; l_idx < srv->poll_count; l_idx++) {
          if (total_fds < swarm->total_capacity) {
            master_fds[total_fds] = srv->poll_array[l_idx];
            master_fds[total_fds].revents = 0;
            map[total_fds].srv = srv;
            map[total_fds].local_idx = l_idx;
            total_fds++;
          }
        }
      }
      pthread_mutex_unlock(&srv->state_lock);
    }

    int ready = poll(master_fds, (nfds_t)total_fds, timeout);
    if (ready < 0) {
      if (errno == EINTR) continue;
      http_log_emit(HTTP_LOG_ERROR, "poll: %s", strerror(errno));
      break;
    }

    if (ready == 0) {
      if (!has_tasks) {
        idle_time_ms += timeout;
        if (idle_time_ms >= HTTP_IDLE_TIMEOUT_MS) {
          http_log_emit(HTTP_LOG_INFO, "[*] Idle-Timeout erreicht (%d ms). Breche ab...",
                        HTTP_IDLE_TIMEOUT_MS);
          break;
        }
      } else {
        idle_time_ms = 0;
      }
    } else {
      idle_time_ms = 0;
      int trigger_shutdown = 0;

      for (int i = 0; i < total_fds; i++) {
        if (master_fds[i].revents == 0) continue;

        HTTP_SERV *srv = map[i].srv;
        int l_idx = map[i].local_idx;

        if (l_idx == -1) {
          drain_pipe(master_fds[i].fd);
          pthread_mutex_lock(&swarm->lock);
          if (swarm->stop_requested) trigger_shutdown = 1;
          pthread_mutex_unlock(&swarm->lock);
          if (trigger_shutdown) break;
          continue;
        }

        if (l_idx == -2) {
          drain_pipe(master_fds[i].fd);
          pthread_mutex_lock(&srv->state_lock);
          if (srv->stop_requested) {
            close_server_sockets_locked(srv);
            srv->running = 0;
          }
          pthread_mutex_unlock(&srv->state_lock);
          continue;
        }

        if (l_idx == 0) {
          if (master_fds[i].revents & POLLIN) {
            pthread_mutex_lock(&srv->state_lock);
            int listen_fd = srv->fd_create_sock;
            pthread_mutex_unlock(&srv->state_lock);

            if (listen_fd >= 0) {
              for (;;) {
                struct sockaddr_storage client_addr;
                socklen_t len = sizeof(client_addr);
                int client_fd = accept(listen_fd, (struct sockaddr *)&client_addr, &len);
                if (client_fd < 0) {
                  if (errno == EINTR) continue;
                  break;
                }
                (void)http_set_cloexec(client_fd);
                (void)http_set_nonblock(client_fd);

                pthread_mutex_lock(&srv->state_lock);
                int added = 0;
                if (srv->running && !srv->stop_requested &&
                    grow_poll_array_locked(srv) == 0) {
                  HTTP_DATA_CLIENT *dc = NULL;
                  if (http_data_client_init_addr(&dc, client_fd,
                                                 (const struct sockaddr *)&client_addr,
                                                 len, srv->poll_count) == 0) {
                    dc->next = srv->client_head;
                    srv->client_head = dc;
                    srv->poll_array[srv->poll_count].fd = client_fd;
                    srv->poll_array[srv->poll_count].events = POLLIN;
                    srv->poll_array[srv->poll_count].revents = 0;
                    srv->poll_count++;
                    added = 1;
                  }
                }
                pthread_mutex_unlock(&srv->state_lock);
                if (!added) close(client_fd);
                break;
              }
            }
          }
        } else if (master_fds[i].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)) {
          int client_fd = master_fds[i].fd;

          pthread_mutex_lock(&srv->state_lock);
          HTTP_DATA_CLIENT *dc = srv->client_head;
          while (dc && dc->fd_client_sock != client_fd) dc = dc->next;
          pthread_mutex_unlock(&srv->state_lock);

          if (!dc) {
            pthread_mutex_lock(&srv->state_lock);
            remove_client_locked(srv, client_fd);
            pthread_mutex_unlock(&srv->state_lock);
            continue;
          }

          int rx_state = CLIENT_RX_CLOSE;
          if (master_fds[i].revents & POLLIN) {
            rx_state = read_client_nonblocking(dc);
          }

          if (rx_state == CLIENT_RX_READY) {
            pthread_mutex_lock(&srv->state_lock);
            HTTP_DATA_CLIENT *detached = detach_client_locked(srv, client_fd);
            pthread_mutex_unlock(&srv->state_lock);

            if (detached) {
              if (pool) {
                HTTP_POOL_TASK task = {
                  .srv = srv,
                  .client = detached,
                  .swarm = swarm
                };
                int sub_rc = http_pool_try_submit(pool, &task);
                if (sub_rc != 0) {
                  if (sub_rc == -2 && detached->fd_client_sock >= 0) {
                    (void)http_set_blocking(detached->fd_client_sock);
                    (void)http_set_socket_timeouts(detached->fd_client_sock, 500);
                    http_send_response(detached->fd_client_sock, 503,
                                       "application/json", "{\"error\":\"server_busy\"}");
                  }
                  http_data_client_destroy(&detached);
                }
              } else {
                if (process_client_request(srv, detached, swarm) == HTTP_ACTION_SHUTDOWN) {
                  trigger_shutdown = 1;
                }
              }
            }
          } else if (rx_state == CLIENT_RX_CLOSE) {
            pthread_mutex_lock(&srv->state_lock);
            remove_client_locked(srv, client_fd);
            pthread_mutex_unlock(&srv->state_lock);
          }
        }
      }

      if (trigger_shutdown) break;
    }

    for (int s_idx = 0; s_idx < local_count; s_idx++) {
      HTTP_SERV *srv = local_servers[s_idx];
      if (!srv) continue;

      pthread_mutex_lock(&srv->state_lock);
      CLIST *pipe = srv->scheduler_pipeline;
      pthread_mutex_unlock(&srv->state_lock);

      if (pipe) {
        pthread_mutex_lock(&srv->plugin_lock);
        if (pipe->base_list && pipe->base_list->size > 0) {
          step_scheduler_pipeline(pipe);
        }
        pthread_mutex_unlock(&srv->plugin_lock);
      }
    }
  }

  http_log_emit(HTTP_LOG_INFO, "[*] Shutdown initiiert. Schwarm faehrt geordnet herunter...");

  /* Zuerst alle Worker-Threads sauber beenden, bevor Server-Zustand abgeraeumt wird */
  if (pool) http_pool_destroy(&pool);

  pthread_mutex_lock(&swarm->lock);
  local_count = swarm->count;
  for (int i = 0; i < local_count; i++) local_servers[i] = swarm->servers[i];
  pthread_mutex_unlock(&swarm->lock);

  for (int i = 0; i < local_count; i++) {
    HTTP_SERV *srv = local_servers[i];
    if (!srv) continue;

    pthread_mutex_lock(&srv->state_lock);
    close_server_sockets_locked(srv);
    if (srv->scheduler_pipeline) {
      srv->scheduler_pipeline->destroy_clist(&srv->scheduler_pipeline);
      srv->scheduler_pipeline = NULL;
    }
    srv->running = 0;
    drain_pipe(srv->wake_pipe[0]);
    pthread_mutex_unlock(&srv->state_lock);
  }

  pthread_mutex_lock(&swarm->lock);
  swarm->running = 0;
  drain_pipe(swarm->wake_pipe[0]);
  pthread_mutex_unlock(&swarm->lock);

  http_log_emit(HTTP_LOG_INFO, "[+] C.Y.C.L.O.N.I.C. Engine erfolgreich beendet.");
  return 0;
}

int http_server_start(void *self) {
  if (!self) return -1;
  return http_server_start_all_sentinel((HTTP_SERV *)self, NULL);
}

int http_server_start_all_sentinel(HTTP_SERV *first, ...) {
  if (!first) return -1;

  HTTP_SWARM *swarm = NULL;
  if (http_swarm_init(&swarm) != 0) return -3;

  if (http_swarm_add(swarm, first) != 0) {
    http_swarm_destroy(&swarm);
    return -1;
  }

  va_list args;
  va_start(args, first);
  HTTP_SERV *next_srv;
  while ((next_srv = va_arg(args, HTTP_SERV *)) != NULL) {
    (void)http_swarm_add(swarm, next_srv);
  }
  va_end(args);

  int rc = http_swarm_run(swarm);
  http_swarm_destroy(&swarm);
  return rc;
}
