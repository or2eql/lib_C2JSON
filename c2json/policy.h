#ifndef C2JSON_POLICY_H
#define C2JSON_POLICY_H

#include <stddef.h>
#include <pthread.h>

/*****************************************************************************
 * S I C H E R H E I T S - P O L I C Y
 *
 * Alles, was ueber das Netzwerk in einen Task-AST gelangt (POST /task), darf
 * nur dann Code laden/ausfuehren, wenn die Policy es erlaubt.  Standard ist
 * STRIKT (secure by default):
 *
 *   - "@lib": nur ein Dateiname (*.so) in dem konfigurierten Plugin-Verzeichnis.
 *             Kein Pfad, kein "..", keine Symlinks aus dem Verzeichnis heraus,
 *             die Datei darf nicht fuer "others" schreibbar sein.
 *             Ohne gesetztes Plugin-Verzeichnis ist jedes "@lib" verboten.
 *   - "@name" ohne "@lib" (Lookup im Hauptprogramm per dlsym): nur Namen auf der
 *             Allowlist (c2json_policy_allow_symbol).
 *   - "@name" mit "@lib": gueltiger C-Bezeichner; die Vertrauensgrenze ist das
 *             Plugin-Verzeichnis (dlopen fuehrt Konstruktoren der .so aus!).
 *
 * Es gibt KEINEN globalen Zustand mehr: Eine Policy ist ein Objekt
 * (c2json_policy_init / c2json_policy_destroy), das der Besitzer explizit
 * weitergibt - dem Server (http_server_policy()) und den GENs
 * (c2json_gen_set_policy()).  Eine NULL-Policy verhaelt sich wie eine frisch
 * initialisierte, also strikte Policy.
 *
 * Thread-Sicherheit: Jede Policy und jedes Cookie hat einen eigenen Mutex.
 * Alle Funktionen unten duerfen von beliebigen Threads gleichzeitig auf
 * dasselbe Objekt angewendet werden.  c2json_policy_destroy() /
 * c2json_cookie_destroy() duerfen erst laufen, wenn kein anderer Thread das
 * Objekt mehr benutzt.
 *
 * Cookie (gemeinsames Geheimnis der Knoten, wie bei Erlang): Jede Policy
 * besitzt eines (c2json_policy_cookie()); die Client-Funktionen senden es als
 * Header "X-C2JSON-Cookie", wenn man es ihnen uebergibt.
 ****************************************************************************/

#define C2JSON_COOKIE_HEADER "X-C2JSON-Cookie"
#define C2JSON_COOKIE_MIN_LEN 16
#define C2JSON_COOKIE_MAX_LEN 128

#define MAX_ALLOWED_SYMBOLS 256

/*****************************************************************************
 * Cookie
 ****************************************************************************/
typedef struct c2json_cookie c2json_cookie;
struct c2json_cookie {
  pthread_mutex_t lock;
  char value[C2JSON_COOKIE_MAX_LEN + 1];
  int set;
};

/*****************************************************************************
 * Policy
 ****************************************************************************/
typedef struct c2json_policy c2json_policy;
struct c2json_policy {
  pthread_mutex_t lock;
  char *ID;                                /* Name zur Fehlersuche (optional)  */
  int unrestricted;
  char *plugin_dir;                        /* realpath() des Verzeichnisses    */
  char *symbols[MAX_ALLOWED_SYMBOLS];
  int symbol_count;
  c2json_cookie *cookie;                   /* gehoert der Policy               */
  int refcount;                            /* fuer thread-sicheres Retain/Free */
};

/* ---- Lebenszyklus ------------------------------------------------------- */

/* Neue strikte Policy (leere Allowlist, kein Plugin-Verzeichnis, kein Cookie).
 * id darf NULL sein.  NULL bei OOM. */
c2json_policy *c2json_policy_init(const char *id);

/* Erhoeht Referenzzahler thread-sicher (NULL -> NULL). */
c2json_policy *c2json_policy_retain(c2json_policy *policy);

/* Gibt Policy samt Cookie frei (Cookie wird vorher ueberschrieben). */
void c2json_policy_destroy(c2json_policy **policy);

c2json_cookie *c2json_cookie_init(void);
void c2json_cookie_destroy(c2json_cookie **cookie);

/* ---- Policy-Konfiguration ---------------------------------------------- */

/* Plugin-Verzeichnis. NULL/"" -> kein @lib erlaubt. 0 = ok, -1 = ungueltig
 * (existiert nicht, kein Verzeichnis, fuer others schreibbar). */
int c2json_policy_set_plugin_dir(c2json_policy *policy, const char *dir);

/* Symbolname fuer den Lookup im Hauptprogramm freigeben. 0 = ok, -1 = ungueltig. */
int c2json_policy_allow_symbol(c2json_policy *policy, const char *name);

/* "unrestricted" schaltet alle Pruefungen ab (nur fuer vertrauenswuerdige lokale
 * Einbettung und fuer Tests). */
void c2json_policy_set_unrestricted(c2json_policy *policy, int on);
int c2json_policy_is_unrestricted(const c2json_policy *policy);

/* Setzt die Policy auf den strikten Standard zurueck (leert Allowlist,
 * Verzeichnis und Cookie). */
void c2json_policy_reset(c2json_policy *policy);

/* Cookie der Policy (immer != NULL fuer eine initialisierte Policy). */
c2json_cookie *c2json_policy_cookie(const c2json_policy *policy);

/* ---- Pruefungen ---------------------------------------------------------- */

/* Prueft @lib. Rueckgabe: malloc()-ter absoluter Pfad (mit free() freigeben),
 * NULL = verboten.  Im unrestricted-Modus: strdup(lib).  Idempotent.
 * policy == NULL -> strikt (immer verboten). */
char *c2json_policy_resolve_lib(const c2json_policy *policy, const char *lib);

/* Prueft @name. from_plugin != 0: Symbol stammt aus einem @lib-Plugin.
 * 1 = erlaubt, 0 = verboten.  policy == NULL -> strikt. */
int c2json_policy_check_symbol(const c2json_policy *policy, const char *name, int from_plugin);

/* ---- Cookie ------------------------------------------------------------- */

/* Gueltiges Cookie: C2JSON_COOKIE_MIN_LEN..MAX_LEN sichtbare ASCII-Zeichen ohne Leerzeichen. */
int c2json_cookie_valid(const char *cookie);

/* Konstantzeit-Vergleich zweier Strings (NULL-sicher; 1 = gleich). */
int c2json_cookie_equal(const char *a, const char *b);

/* Setzt das Cookie. value == NULL loescht es.
 * 0 = ok, -1 = ungueltiges Cookie (dann bleibt der alte Wert). */
int c2json_cookie_set(c2json_cookie *cookie, const char *value);

/* Kopiert das Cookie atomar in buf (size >= C2JSON_COOKIE_MAX_LEN + 1).
 * 0 = Cookie gesetzt und kopiert, -1 = keines gesetzt / ungueltige Argumente.
 * Es gibt bewusst keinen Zeiger auf den internen Puffer (waere nicht thread-sicher). */
int c2json_cookie_copy(const c2json_cookie *cookie, char *buf, size_t size);

#endif /* C2JSON_POLICY_H */
