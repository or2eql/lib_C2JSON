/* Exit-Pfad-Test: Bibliothek ist gelinkt (bleibt bis Prozessende geladen), die
 * Aktion liefert ein Ergebnis, main() kehrt ohne Cleanup zurueck. Es gibt
 * keinen globalen Puffer/atexit-Hook mehr -> valgrind darf nichts melden. */
#include <stdio.h>
#include <string.h>
#include "http_client_container.h"

int main(void) {
  printf("--- Exit-Pfad Test ---\n");
  char **r = action_http_client_get(NULL);
  int ok = r && *r && strstr(*r, "invalid_parameters");
  printf("  [%s]   Aktion liefert Ergebnis\n", ok ? "ok" : "FAIL");
  printf(ok ? "\nAlle Tests bestanden\n" : "\nTest FEHLGESCHLAGEN\n");
  return ok ? 0 : 1;
}
