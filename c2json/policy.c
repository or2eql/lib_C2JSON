#define _GNU_SOURCE
#include "policy.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <stdio.h>

#define MAX_SYMBOL_LEN 128


/*****************************************************************************
 * Hilfen
 ****************************************************************************/
static int valid_identifier(const char *s) {
  if (!s || !*s) return 0;
  size_t n = strlen(s);
  if (n > MAX_SYMBOL_LEN) return 0;
  if (!((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z') || s[0] == '_')) return 0;
  for (size_t i = 1; i < n; i++) {
    char c = s[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
      return 0;
  }
  return 1;
}

static int has_dotdot_component(const char *p) {
  const char *s = p;
  while (*s) {
    const char *e = strchr(s, '/');
    size_t len = e ? (size_t)(e - s) : strlen(s);
    if (len == 2 && s[0] == '.' && s[1] == '.') return 1;
    if (!e) break;
    s = e + 1;
  }
  return 0;
}

static int ends_with_so(const char *p) {
  size_t n = strlen(p);
  return n > 3 && strcmp(p + n - 3, ".so") == 0;
}

/*****************************************************************************
 * Lebenszyklus
 ****************************************************************************/
#define LOCK(obj)   pthread_mutex_lock((pthread_mutex_t *)&(obj)->lock)
#define UNLOCK(obj) pthread_mutex_unlock((pthread_mutex_t *)&(obj)->lock)

c2json_cookie *c2json_cookie_init(void) {
  c2json_cookie *c = calloc(1, sizeof(*c));
  if (!c) return NULL;
  if (pthread_mutex_init(&c->lock, NULL) != 0) {
    free(c);
    return NULL;
  }
  return c;
}

void c2json_cookie_destroy(c2json_cookie **cookie) {
  if (!cookie || !*cookie) return;
  c2json_cookie *c = *cookie;
  explicit_bzero(c->value, sizeof(c->value));
  pthread_mutex_destroy(&c->lock);
  free(c);
  *cookie = NULL;
}

c2json_policy *c2json_policy_init(const char *id) {
  c2json_policy *p = calloc(1, sizeof(*p));
  if (!p) return NULL;
  if (pthread_mutex_init(&p->lock, NULL) != 0) {
    free(p);
    return NULL;
  }
  p->cookie = c2json_cookie_init();
  if (!p->cookie || (id && !(p->ID = strdup(id)))) {
    c2json_cookie_destroy(&p->cookie);
    pthread_mutex_destroy(&p->lock);
    free(p);
    return NULL;
  }
  p->refcount = 1;
  return p;
}

c2json_policy *c2json_policy_retain(c2json_policy *policy) {
  if (!policy) return NULL;
  LOCK(policy);
  policy->refcount++;
  UNLOCK(policy);
  return policy;
}

static void policy_clear_locked(c2json_policy *p) {
  p->unrestricted = 0;
  free(p->plugin_dir);
  p->plugin_dir = NULL;
  for (int i = 0; i < p->symbol_count; i++) {
    free(p->symbols[i]);
    p->symbols[i] = NULL;
  }
  p->symbol_count = 0;
}

void c2json_policy_destroy(c2json_policy **policy) {
  if (!policy || !*policy) return;
  c2json_policy *p = *policy;
  *policy = NULL;

  int should_free = 0;
  LOCK(p);
  p->refcount--;
  should_free = (p->refcount <= 0);
  UNLOCK(p);
  if (!should_free) return;

  policy_clear_locked(p);
  free(p->ID);
  c2json_cookie_destroy(&p->cookie);
  pthread_mutex_destroy(&p->lock);
  free(p);
}

/*****************************************************************************
 * Konfiguration
 ****************************************************************************/
void c2json_policy_set_unrestricted(c2json_policy *policy, int on) {
  if (!policy) return;
  LOCK(policy);
  policy->unrestricted = on ? 1 : 0;
  UNLOCK(policy);
}

int c2json_policy_is_unrestricted(const c2json_policy *policy) {
  if (!policy) return 0;
  LOCK(policy);
  int v = policy->unrestricted;
  UNLOCK(policy);
  return v;
}

c2json_cookie *c2json_policy_cookie(const c2json_policy *policy) {
  return policy ? policy->cookie : NULL;   /* Zeiger ist nach init unveraenderlich */
}

int c2json_policy_set_plugin_dir(c2json_policy *policy, const char *dir) {
  if (!policy) return -1;
  if (!dir || !*dir) {
    LOCK(policy);
    free(policy->plugin_dir);
    policy->plugin_dir = NULL;
    UNLOCK(policy);
    return 0;
  }
  char *real = realpath(dir, NULL);
  if (!real) return -1;
  struct stat st;
  if (stat(real, &st) != 0 || !S_ISDIR(st.st_mode) || (st.st_mode & S_IWOTH)) {
    free(real);
    return -1;
  }
  LOCK(policy);
  free(policy->plugin_dir);
  policy->plugin_dir = real;
  UNLOCK(policy);
  return 0;
}

int c2json_policy_allow_symbol(c2json_policy *policy, const char *name) {
  if (!policy || !valid_identifier(name)) return -1;
  int rc = 0;
  LOCK(policy);
  for (int i = 0; i < policy->symbol_count; i++) {
    if (strcmp(policy->symbols[i], name) == 0) goto out;
  }
  if (policy->symbol_count >= MAX_ALLOWED_SYMBOLS) { rc = -1; goto out; }
  char *dup = strdup(name);
  if (!dup) { rc = -1; goto out; }
  policy->symbols[policy->symbol_count++] = dup;
out:
  UNLOCK(policy);
  return rc;
}

void c2json_policy_reset(c2json_policy *policy) {
  if (!policy) return;
  LOCK(policy);
  policy_clear_locked(policy);
  UNLOCK(policy);
  c2json_cookie_set(policy->cookie, NULL);
}

/*****************************************************************************
 * Pruefungen
 ****************************************************************************/
char *c2json_policy_resolve_lib(const c2json_policy *policy, const char *lib) {
  if (!lib || !*lib || !policy) return NULL;

  /* Nur kurz unter Lock: Zustand kopieren. Dateisystem-Zugriffe laufen danach
   * ohne Lock auf der privaten Kopie. */
  LOCK(policy);
  int unrestricted = policy->unrestricted;
  char *plugin_dir = policy->plugin_dir ? strdup(policy->plugin_dir) : NULL;
  int oom = policy->plugin_dir && !plugin_dir;
  UNLOCK(policy);

  if (unrestricted) { free(plugin_dir); return strdup(lib); }
  if (!plugin_dir || oom) return NULL;

  char *result = NULL;
  if (strlen(lib) >= PATH_MAX || has_dotdot_component(lib) || !ends_with_so(lib)) goto out;

  /* Nur ein Dateiname -> im Plugin-Verzeichnis; sonst muss es schon ein
   * absoluter Pfad sein (Idempotenz fuer bereits aufgeloeste Pfade). */
  char candidate[PATH_MAX];
  if (strchr(lib, '/') == NULL) {
    if (snprintf(candidate, sizeof(candidate), "%s/%s", plugin_dir, lib) >= (int)sizeof(candidate))
      goto out;
  } else if (lib[0] == '/') {
    snprintf(candidate, sizeof(candidate), "%s", lib);
  } else {
    goto out;
  }

  char *real = realpath(candidate, NULL);
  if (!real) goto out;

  /* Muss direkt im Plugin-Verzeichnis liegen (faengt Symlinks nach draussen ab). */
  size_t dlen = strlen(plugin_dir);
  int inside = strncmp(real, plugin_dir, dlen) == 0 && real[dlen] == '/' &&
               strchr(real + dlen + 1, '/') == NULL && real[dlen + 1] != '\0';
  struct stat st;
  if (!inside || stat(real, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & S_IWOTH)) {
    free(real);
    goto out;
  }
  result = real;
out:
  free(plugin_dir);
  return result;
}

int c2json_policy_check_symbol(const c2json_policy *policy, const char *name, int from_plugin) {
  if (!policy) return 0;                       /* NULL = strikt */
  LOCK(policy);
  int ok = 0;
  if (policy->unrestricted) {
    ok = name != NULL && *name;
  } else if (valid_identifier(name)) {
    if (from_plugin) {
      ok = 1;
    } else {
      for (int i = 0; i < policy->symbol_count; i++) {
        if (strcmp(policy->symbols[i], name) == 0) { ok = 1; break; }
      }
    }
  }
  UNLOCK(policy);
  return ok;
}

/*****************************************************************************
 * Cookie
 ****************************************************************************/
int c2json_cookie_valid(const char *cookie) {
  if (!cookie) return 0;
  size_t n = strlen(cookie);
  if (n < C2JSON_COOKIE_MIN_LEN || n > C2JSON_COOKIE_MAX_LEN) return 0;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)cookie[i];
    if (c < 0x21 || c > 0x7e) return 0;
  }
  return 1;
}

int c2json_cookie_equal(const char *a, const char *b) {
  if (!a || !b) return 0;
  size_t la = strlen(a), lb = strlen(b);
  size_t max = la > lb ? la : lb;
  unsigned char diff = (unsigned char)(la != lb);
  for (size_t i = 0; i < max; i++) {
    unsigned char ca = i < la ? (unsigned char)a[i] : 0;
    unsigned char cb = i < lb ? (unsigned char)b[i] : 0;
    diff |= (unsigned char)(ca ^ cb);
  }
  return diff == 0;
}

int c2json_cookie_set(c2json_cookie *cookie, const char *value) {
  if (!cookie) return -1;
  if (value && !c2json_cookie_valid(value)) return -1;
  LOCK(cookie);
  if (!value) {
    explicit_bzero(cookie->value, sizeof(cookie->value));
    cookie->set = 0;
  } else {
    snprintf(cookie->value, sizeof(cookie->value), "%s", value);
    cookie->set = 1;
  }
  UNLOCK(cookie);
  return 0;
}

int c2json_cookie_copy(const c2json_cookie *cookie, char *buf, size_t size) {
  if (!cookie || !buf || size < C2JSON_COOKIE_MAX_LEN + 1) return -1;
  int rc = -1;
  LOCK(cookie);
  if (cookie->set) {
    memcpy(buf, cookie->value, sizeof(cookie->value));
    rc = 0;
  }
  UNLOCK(cookie);
  return rc;
}
