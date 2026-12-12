#ifndef LIB_C2JSON_HTTP_SERVER_H
#define LIB_C2JSON_HTTP_SERVER_H

#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <sys/socket.h>

#include "../c2json/c2json.h"
#include "../c2json/policy.h"
#include "../hotplugging/hotplug.h"
#include "../state-machine/state_machine.h"
#include "http_buf.h"

#define MAX_SWARM_NODES        32
#define HTTP_MAX_CLIENTS       128
#define HTTP_MAX_CLIENTS_LIMIT 4096
#define HTTP_IDLE_TIMEOUT_MS   1000000
#define HTTP_REQUEST_TIMEOUT_MS 5000
#define HTTP_DEFAULT_WORKERS   4
#define HTTP_DEFAULT_BIND_IP   "127.0.0.1"

/* ============================================================================
 * HTTP_SETUP (Server-Konfiguration, auch opak fuer SBCL/CFFI)
 * ========================================================================== */
#define HTTP_SETUP_OWN_NAME   (1u << 0)
#define HTTP_SETUP_OWN_IP     (1u << 1)
#define HTTP_SETUP_OWN_COOKIE (1u << 2)
#define HTTP_SETUP_OWN_HWADDR (1u << 3)
#define HTTP_SETUP_OWN_MASK   (1u << 4)
#define HTTP_SETUP_OWN_IFR    (1u << 5)

typedef struct setup {
  char        *name_socket;
  char        *ip_address;
  unsigned int port;
  unsigned int addresstyp;
  unsigned int addressfamily;

  unsigned int sa_family;
  char        *hwaddr;
  char        *netmask;
  char        *ifrname;
  char        *cookie;        /* gemeinsames Geheimnis (>= 16 Zeichen); NULL = Loopback-only */
  int          max_clients;   /* 0 = HTTP_MAX_CLIENTS */
  unsigned int _owned_mask;   /* intern: welche String-Felder per strdup allokiert wurden */
} HTTP_SETUP;

int         http_setup_init(HTTP_SETUP *cfg);
void        http_setup_destroy(HTTP_SETUP *cfg);
HTTP_SETUP *http_setup_create(void);
void        http_setup_free(HTTP_SETUP **cfg);
int         http_setup_set_name(HTTP_SETUP *cfg, const char *name);
int         http_setup_set_ip(HTTP_SETUP *cfg, const char *ip);
int         http_setup_set_cookie(HTTP_SETUP *cfg, const char *cookie);
int         http_setup_set_port(HTTP_SETUP *cfg, unsigned int port);
int         http_setup_set_address_family(HTTP_SETUP *cfg, unsigned int af);
int         http_setup_set_max_clients(HTTP_SETUP *cfg, int max_clients);

/* ============================================================================
 * HTTP_DATA_CLIENT (Verbundener Client-Knoten inkl. Non-Blocking-RX-Status)
 * ========================================================================== */
typedef struct data_client {
  int                     poll_ID;
  int                     fd_client_sock;
  int                     sport_client;
  struct sockaddr_in      client_addr;
  struct sockaddr_storage client_storage;
  socklen_t               client_addr_len;
  struct data_client     *next;
  pthread_mutex_t         lock;
  int                     initialized;

  HTTP_BUF                rx_buf;
  size_t                  expected_total;
  size_t                  scan_from;
  int                     headers_done;
  int                     parse_err;
  long long               last_activity_ms;
} HTTP_DATA_CLIENT;

int  http_data_client_init(HTTP_DATA_CLIENT **client, int fd,
                           const struct sockaddr_in *addr, int poll_id);
int  http_data_client_init_addr(HTTP_DATA_CLIENT **client, int fd,
                                const struct sockaddr *addr,
                                socklen_t addrlen, int poll_id);
void http_data_client_destroy(HTTP_DATA_CLIENT **client);

/* ============================================================================
 * HTTP_SERV (Thread-sicherer HTTP-Server-Knoten, IPv4 & IPv6)
 * ========================================================================== */
typedef struct http_serv HTTP_SERV;

typedef struct vtable_http VTABLE_http;
struct vtable_http {
  void (*start)(void *self);
  int  (*add_create_socket)(void *self, struct setup config);
  int  (*add_bind_connect)(void *self, struct data_client *new_client);
  int  (*add_send_receive)(void *self, char **msg);
  void (*close)(void *self);
};

struct http_serv {
  VTABLE_http            *server_methods;
  CLIST                  *scheduler_pipeline;
  PluginRegistry         *plugin_registry;
  c2json_policy          *policy;
  int                     owns_policy;
  char                   *name_sock;
  char                   *ip_address;
  char                   *cookie;        /* NULL = offen (nur Loopback), sonst X-C2JSON-Cookie Pflicht */
  int                     dport;
  int                     fd_create_sock;
  struct sockaddr_in      addr;
  struct sockaddr_storage bind_addr;
  socklen_t               bind_addr_len;
  struct ifreq            ifr;

  struct data_client     *client_head;
  int                     running;
  int                     stop_requested;
  int                     wake_pipe[2];
  struct pollfd          *poll_array;
  int                     poll_capacity;
  int                     poll_count;
  int                     max_clients;
  int                     request_timeout_ms;

  http_log_fn             log_fn;
  void                   *log_user_data;
  HTTP_LOG_LEVEL          log_level;

  pthread_mutex_t         state_lock;    /* schuetzt Zustand, Sockets, Poll-Array, Pipeline */
  pthread_mutex_t         plugin_lock;   /* schuetzt plugin_registry beim Laden/Ausfuehren/Freigeben */
  int                     locks_initialized;
};

/* Lebenszyklus (POSIX-Stil & opakes CFFI) */
int        http_server_init(HTTP_SERV **server, const struct setup *config);
HTTP_SERV *http_server_create(const HTTP_SETUP *config);
void       init_http_server(struct setup config, HTTP_SERV **server);
void       http_server_destroy(HTTP_SERV **server);
void       destroy_http_server(HTTP_SERV **server);

/* Thread-sichere Konfiguration & Zustand */
c2json_policy *http_server_policy(HTTP_SERV *srv);
int            http_server_set_policy(HTTP_SERV *srv, c2json_policy *policy);
int            http_server_set_cookie(HTTP_SERV *srv, const char *cookie);
void           http_server_set_request_timeout(HTTP_SERV *srv, int timeout_ms);
void           http_server_set_logger(HTTP_SERV *srv, http_log_fn fn,
                                      void *user_data, HTTP_LOG_LEVEL level);
void           http_server_log(HTTP_SERV *srv, HTTP_LOG_LEVEL level,
                               const char *fmt, ...);
int            http_server_is_running(HTTP_SERV *srv);
void           http_server_stop(HTTP_SERV *srv);
int            http_server_get_port(HTTP_SERV *srv);
int            http_server_copy_name(HTTP_SERV *srv, char *buf, size_t size);
int            http_server_copy_ip(HTTP_SERV *srv, char *buf, size_t size);

/* Netzwerk & Scheduler */
int http_create_and_listen(HTTP_SERV *srv);
int step_scheduler_pipeline(CLIST *pipeline);
int http_server_start(void *self);

/* Variadischer Schwarm-Starter (erwartet NULL als Abschluss) */
int http_server_start_all_sentinel(HTTP_SERV *first, ...);
#define http_server_start_all(...) http_server_start_all_sentinel(__VA_ARGS__, NULL)

/* ============================================================================
 * HTTP_POOL (Begrenzter POSIX-Worker-Threadpool)
 * ========================================================================== */
typedef struct http_swarm HTTP_SWARM;

typedef struct http_pool_task {
  HTTP_SERV        *srv;
  HTTP_DATA_CLIENT *client;
  HTTP_SWARM       *swarm;
} HTTP_POOL_TASK;

typedef struct http_pool {
  pthread_mutex_t lock;
  pthread_cond_t  not_empty;
  pthread_cond_t  not_full;
  pthread_t      *threads;
  int             num_threads;
  HTTP_POOL_TASK *queue;
  size_t          queue_cap;
  size_t          queue_head;
  size_t          queue_tail;
  size_t          queue_count;
  int             shutdown;
  int             sync_primitives_mask;
} HTTP_POOL;

int  http_pool_init(HTTP_POOL **pool, int num_threads, size_t queue_cap);
void http_pool_destroy(HTTP_POOL **pool);
int  http_pool_submit(HTTP_POOL *pool, const HTTP_POOL_TASK *task);
int  http_pool_try_submit(HTTP_POOL *pool, const HTTP_POOL_TASK *task);

/* ============================================================================
 * HTTP_SWARM (Thread-sicherer Non-Blocking Multiplex-Schwarm)
 * ========================================================================== */
typedef struct {
  HTTP_SERV *srv;
  int        local_idx;
} PollMap;

struct http_swarm {
  HTTP_SERV                      *servers[MAX_SWARM_NODES];
  int                             count;
  int                             total_capacity;
  struct pollfd                  *master_fds;
  PollMap                        *map;
  int                             running;
  int                             stop_requested;
  int                             num_workers;
  int                             wake_pipe[2];
  pthread_mutex_t                 lock;
  int                             lock_initialized;
  const ABSTRACT_STATE_INTERFACE *eval_vtable;
};

int         http_swarm_init(HTTP_SWARM **swarm);
HTTP_SWARM *http_swarm_create(void);
void        http_swarm_destroy(HTTP_SWARM **swarm);
int         http_swarm_add(HTTP_SWARM *swarm, HTTP_SERV *srv);
int         http_swarm_remove(HTTP_SWARM *swarm, HTTP_SERV *srv);
int         http_swarm_set_workers(HTTP_SWARM *swarm, int num_workers);
int         http_swarm_count(HTTP_SWARM *swarm);
int         http_swarm_is_running(HTTP_SWARM *swarm);
int         http_swarm_run(HTTP_SWARM *swarm);
void        http_swarm_stop(HTTP_SWARM *swarm);

#endif /* LIB_C2JSON_HTTP_SERVER_H */
