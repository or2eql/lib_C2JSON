/* dlopen/dlclose-Test fuer die Client-Bibliothek (Szenario: Einbindung per
 * CFFI aus SBCL). Die Bibliothek hat keinen globalen Zustand und keinen
 * atexit-Hook mehr: Ergebnisse gehoeren dem uebergebenen GEN und werden mit
 * destroy_core_() freigegeben. Geprueft wird wiederholtes Laden/Entladen und
 * dass ein kopierter Ergebnis-String nach dlclose gueltig bleibt. Lecks zeigt
 * valgrind. */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "c2json.h"

#define LIB "./libc2json_client.so"

static int failed = 0;
#define CHECK(cond, msg) do { \
  if (cond) printf("  [ok]   %s\n", msg); \
  else { printf("  [FAIL] %s\n", msg); failed++; } \
} while (0)

typedef char **(*action_fn)(GEN *);
typedef int (*status_fn)(GEN *);

static void *load(action_fn *act, status_fn *st) {
  void *h = dlopen(LIB, RTLD_NOW | RTLD_LOCAL);
  if (!h) { printf("  dlopen: %s\n", dlerror()); return NULL; }
  *act = (action_fn)dlsym(h, "action_http_client_get");
  *st = (status_fn)dlsym(h, "http_client_last_status");
  return h;
}

int main(void) {
  action_fn act; status_fn st;
  void *h;

  printf("--- dlopen/dlclose Test ---\n");

  /* 1) Ohne GEN: konstanter Fehler-Slot, nichts zu bereinigen */
  h = load(&act, &st);
  CHECK(h && act && st, "dlopen + dlsym (Zyklus 1)");
  if (!h) return 1;
  char **r = act(NULL);
  CHECK(r && *r && strstr(*r, "invalid_parameters"), "Aktion liefert Ergebnis (gen == NULL)");
  CHECK(st(NULL) == 0, "last_status(NULL) == 0");
  char *copy = strdup(*r);                    /* so macht es SBCL: kopieren */
  CHECK(dlclose(h) == 0, "dlclose ohne Cleanup-Aufruf");
  CHECK(copy && strstr(copy, "invalid_parameters"), "kopierter String bleibt gueltig");
  free(copy);

  /* 2) Mehrfaches Laden/Entladen hintereinander */
  for (int i = 0; i < 5; i++) {
    h = load(&act, &st);
    if (!h) { failed++; break; }
    r = act(NULL);
    if (!(r && *r)) failed++;
    dlclose(h);
  }
  CHECK(1, "5x dlopen/Aktion/dlclose ohne Absturz");

  printf(failed ? "\n%d Test(s) FEHLGESCHLAGEN\n" : "\nAlle Tests bestanden\n", failed);
  return failed ? 1 : 0;
}
