/*****************************************************************************
 * test-all-cases.c  --  Funktionsabdeckung ueber die gesamte Bibliothek
 *
 *   llist | dllist | atoms | c2json (CORE/OBJ/ARY/GEN, Copies, JSON-Parser)
 *   hotplugging (Registry) | state-machine (CLIST, Scheduler, eval_ast_step)
 *   network: http_eval (alle Routen, in-process via socketpair),
 *            http_client (Fehlerpfade + End-to-End gegen geforkten Server)
 *
 * Kein assert(): Alle Pruefungen werden gezaehlt, damit ein Lauf IMMER alle
 * Abschnitte durchlaeuft und am Ende einen vollstaendigen Report liefert.
 * Exit-Code != 0, sobald eine Pruefung fehlschlaegt.
 *
 * Linken mit -rdynamic -ldl (Hook-Funktionen werden per dlsym(NULL) gefunden).
 ****************************************************************************/
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "atoms.h"
#include "c2json.h"
#include "cllist.h"
#include "dllist.h"
#include "hotplug.h"
#include "http.h"
#include "http_client.h"
#include "http_client_container.h"
#include "llist.h"
#include "state_machine.h"

/*************************
 * Mini-Test-Framework   *
 ************************/
static int g_checks = 0;
static int g_failed = 0;
static int g_section = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    g_checks++;                                                              \
    if (!(cond)) {                                                           \
      g_failed++;                                                            \
      fprintf(stderr, "  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
    }                                                                        \
  } while (0)

#define SECTION(title)                                                       \
  do {                                                                       \
    printf("[%02d] %s\n", ++g_section, title);                               \
    fflush(stdout);                                                          \
  } while (0)

static int contains(const char *hay, const char *needle) {
  return hay && needle && strstr(hay, needle) != NULL;
}

/***************************************************************
 * Hook-Funktionen (werden vom GEN-Mechanismus aufgerufen)     *
 * Muessen exportiert sein -> kein static, Link mit -rdynamic  *
 **************************************************************/
static int g_int_calls = 0, g_str_calls = 0, g_flt_calls = 0;
static int g_flaky_calls = 0, g_http_hook_calls = 0;
static int g_hook_fd = -1; /* Pipe zum Elternprozess (nur im geforkten Server) */

int *test_int_hook(GEN *g) {
  (void)g;
  static int v = 218;
  g_int_calls++;
  return &v;
}

char **test_str_hook(GEN *g) {
  (void)g;
  static char *s = "hello-gen";
  g_str_calls++;
  return &s;
}

float *test_flt_hook(GEN *g) {
  (void)g;
  static float f = 2.5f;
  g_flt_calls++;
  return &f;
}

int *test_flaky_hook(GEN *g) { /* 1. Aufruf: Fehler -> Rollback, 2. Aufruf: OK */
  (void)g;
  static int v = 77;
  g_flaky_calls++;
  return (g_flaky_calls == 1) ? NULL : &v;
}

char **http_test_hook(GEN *g) { /* wird ueber POST /task per dlsym(NULL) geladen */
  (void)g;
  static char *msg = "hook-ok";
  g_http_hook_calls++;
  if (g_hook_fd >= 0) {
    ssize_t r = write(g_hook_fd, "H", 1);
    (void)r;
  }
  return &msg;
}

/*************************
 * Baukasten             *
 ************************/
static ATOM *mk_str(CORE *own, const char *key, const char *val) {
  ATOM *a = init_atom();
  char *s = strdup(val);
  if (!a || !s) { free(s); return a; }
  register_in_sphere(own, s);
  a->SETF_ATOM(a, ID_STR, (char *)key, s);
  return a;
}

static ATOM *mk_int(CORE *own, const char *key, int val) {
  ATOM *a = init_atom();
  int *p = malloc(sizeof(int));
  if (!a || !p) { free(p); return a; }
  *p = val;
  register_in_sphere(own, p);
  a->SETF_ATOM(a, ID_INT, (char *)key, p);
  return a;
}

static ATOM *mk_flt(CORE *own, const char *key, float val) {
  ATOM *a = init_atom();
  float *p = malloc(sizeof(float));
  if (!a || !p) { free(p); return a; }
  *p = val;
  register_in_sphere(own, p);
  a->SETF_ATOM(a, ID_FLT, (char *)key, p);
  return a;
}

#define PERSON_JSON                                                          \
  "{\"name\": \"Alice\", \"age\": 30, \"score\": 1.500000, "                 \
  "\"address\": {\"city\": \"Berlin\"}, \"nums\": [1, 2, 3]}"

static OBJ *build_person(void) {
  OBJ *o = NULL;
  if (init_obj(&o, "person") != 0) return NULL;
  atom_ins_next(o, o->tail, mk_str((CORE *)o, "name", "Alice"));
  atom_ins_next(o, o->tail, mk_int((CORE *)o, "age", 30));
  atom_ins_next(o, o->tail, mk_flt((CORE *)o, "score", 1.5f));

  OBJ *addr = NULL;
  init_obj(&addr, "address");
  atom_ins_next(addr, addr->tail, mk_str((CORE *)addr, "city", "Berlin"));
  obj_ins_obj_next(o, o->tail, addr);
  o->tail->elmt->Lstr_id(&o->tail->elmt, "address");

  ARY *nums = NULL;
  init_array(&nums, "nums");
  for (int i = 1; i <= 3; i++) {
    atom_ins_next(nums, nums->tail, mk_int((CORE *)nums, "@ary_el", i));
  }
  array_ins_obj_next(o, o->tail, nums);
  o->tail->elmt->Lstr_id(&o->tail->elmt, "nums");
  return o;
}

static GEN *new_gen(CORE *owner, const char *name, void *fn, int ret_type) {
  GEN *g = NULL;
  if (init_obj((OBJ **)&g, "gen_cmd") != 0) return NULL;
  ATOM *sig = mk_str(owner, "@name", name);
  atom_ins_next((OBJ *)g, g->tail, sig);
  if (init_gen((OBJ **)&g) != 0) return NULL;
  Cmethod *m = g->member[TYP_GEN].Instance.Igen->gen_method;
  m->name_value = strdup(name);
  m->func = (GENFUNC *)fn;
  m->typ_return = ret_type;
  return g;
}

static void *gen_ret_value(GEN *g) {
  ATOM *r = g->member[TYP_GEN].Instance.Igen->ret;
  return (r && r->elmt && r->elmt->tail) ? r->elmt->tail->data : NULL;
}

/***************************************************************************
 * 1) llist
 **************************************************************************/
static void test_llist(void) {
  SECTION("llist: init / ins / rem / Lstr_id / destroy");
  LIST *l = NULL;
  int a = 1, b = 2, c = 3;

  CHECK(init_list(NULL) == -1);
  CHECK(init_list(&l) == 0 && l != NULL);
  CHECK(init_list(&l) == -1); /* bereits initialisiert */
  CHECK(l->size == 0 && l->head == NULL && l->tail == NULL);

  CHECK(l->Lins_node_next(&l, NULL, &a) == 0);       /* [a]       */
  CHECK(l->head == l->tail && l->head->data == &a);
  CHECK(l->Lins_node_next(&l, l->tail, &b) == 0);    /* [a b]     */
  CHECK(l->tail->data == &b);
  CHECK(l->Lins_node_next(&l, l->head, &c) == 0);    /* [a c b]   */
  CHECK(l->size == 3 && l->head->next->data == &c && l->tail->data == &b);
  CHECK(ins_node_next(NULL, NULL, &a) == -1);

  CHECK(l->Lstr_id(&l, "meine-liste") == 0);
  CHECK(l->name_value && strcmp(l->name_value, "meine-liste") == 0);
  CHECK(l->Lstr_id(&l, "zweiter-name") == -2);       /* nur einmal setzbar */
  CHECK(Lstr_ID(NULL, "x") == -1);

  void *d = NULL;
  CHECK(l->Lrem_next_elmt(&l, NULL, &d) == 0 && d == &a);       /* Head   */
  CHECK(l->Lrem_next_elmt(&l, l->head, &d) == 0 && d == &b);    /* hinter c = b */
  CHECK(l->size == 1 && l->head == l->tail && l->tail->data == &c);
  CHECK(l->Lrem_next_elmt(&l, l->tail, &d) == -2);              /* nichts dahinter */
  CHECK(l->Lrem_next_elmt(&l, NULL, &d) == 0 && d == &c);
  CHECK(l->size == 0 && l->head == NULL && l->tail == NULL);
  CHECK(l->Lrem_next_elmt(&l, NULL, &d) == -1);                 /* leer   */

  CHECK(l->Lins_node_next(&l, NULL, &a) == 0);
  CHECK(l->Ldestr_list(&l) == 0 && l == NULL);
  CHECK(destroy_list(&l) == -1);
  CHECK(destroy_list(NULL) == -1);

  LIST *e = NULL;
  init_list(&e);
  CHECK(e->Lstr_id(&e, "") == -2);                   /* leerer Name verboten */
  CHECK(e->Lstr_id(&e, NULL) == -2);
  destroy_list(&e);
}

/***************************************************************************
 * 2) dllist
 **************************************************************************/
static void test_dllist(void) {
  SECTION("dllist: init / ins_next / ins_prev / remove / DLstr_id / destroy");
  DLIST *d = NULL;
  int a = 1, b = 2, c = 3, x = 9;
  void *out = NULL;

  CHECK(init_dlist(NULL) == -1);
  CHECK(init_dlist(&d) == 0 && d != NULL);
  CHECK(init_dlist(&d) == -1);

  CHECK(d->ins_next(&d, NULL, &a) == 0);          /* [a]     */
  CHECK(d->ins_next(&d, d->tail, &c) == 0);       /* [a c]   */
  CHECK(d->ins_prev(&d, d->tail, &b) == 0);       /* [a b c] */
  CHECK(d->size == 3);
  CHECK(d->head->data == &a && d->head->next->data == &b && d->tail->data == &c);
  CHECK(d->tail->prev->data == &b && d->head->prev == NULL && d->tail->next == NULL);
  CHECK(d->ins_next(&d, NULL, &x) == -1);         /* nicht leer + node NULL */
  CHECK(d->ins_prev(&d, NULL, &x) == -1);
  CHECK(ins_next_node(NULL, NULL, &x) == -1);

  CHECK(d->DLstr_id(&d->head, "first") == 0);
  CHECK(strcmp(d->head->name_value, "first") == 0);
  CHECK(d->DLstr_id(&d->head, "again") == -2);
  CHECK(d->DLstr_id(&d->tail, "") == -2);
  CHECK(DLstring_id(NULL, "x") == -1);

  CHECK(d->rem_dlelmt(&d, d->head->next, &out) == 0 && out == &b);   /* Mitte */
  CHECK(d->size == 2 && d->head->next == d->tail && d->tail->prev == d->head);
  CHECK(d->rem_dlelmt(&d, NULL, &out) == -2);
  CHECK(d->rem_dlelmt(&d, d->tail, &out) == 0 && out == &c);         /* Tail  */
  CHECK(d->rem_dlelmt(&d, d->head, &out) == 0 && out == &a);         /* letzter */
  CHECK(d->size == 0 && d->head == NULL && d->tail == NULL);
  CHECK(d->rem_dlelmt(&d, NULL, &out) == -2);                        /* leer  */

  for (int i = 0; i < 5; i++) d->ins_next(&d, d->tail, &a);
  CHECK(d->size == 5);
  CHECK(d->destroy_dlist(&d) == 0 && d == NULL);
  CHECK(destroy_dlist(&d) == -1);
}

/***************************************************************************
 * 3) atoms
 **************************************************************************/
static void test_atoms(void) {
  SECTION("atoms: init_atom / set_atom / SETF_ATOM / rem_atom");
  ATOM *a = init_atom();
  int v = 5;
  float f = 2.5f;

  CHECK(a != NULL && a->elmt != NULL && a->type_data == 0);
  CHECK(a->SETF_ATOM == set_atom && a->REM_ATOM == rem_atom);

  CHECK(set_atom(NULL, ID_INT, "k", &v) == -1);
  CHECK(set_atom(a, ID_INT, NULL, &v) == -1);
  CHECK(set_atom(a, ID_INT, "k", NULL) == -1);
  CHECK(set_atom(a, 0, "k", &v) == -5);
  CHECK(set_atom(a, 5, "k", &v) == -5);

  CHECK(a->SETF_ATOM(a, ID_INT, "k", &v) == 0);
  CHECK(a->type_data == 1);
  CHECK(strcmp(a->elmt->name_value, "k") == 0);
  CHECK(*(int *)a->elmt->head->data == ID_INT && a->elmt->tail->data == &v);

  CHECK(a->SETF_ATOM(a, ID_INT, "k2", &v) == 0);       /* umbenennen */
  CHECK(strcmp(a->elmt->name_value, "k2") == 0);
  CHECK(a->SETF_ATOM(a, ID_FLT, "k2", &f) == 0);       /* Typ wechseln */
  CHECK(*(int *)a->elmt->head->data == ID_FLT && a->elmt->tail->data == &f);

  a->REM_ATOM(&a);
  CHECK(a == NULL);
  rem_atom(&a);                                        /* NULL-sicher */
  rem_atom(NULL);
  CHECK(1);
}

/***************************************************************************
 * 4) CORE / OBJ
 **************************************************************************/
static void test_obj(void) {
  SECTION("OBJ: init_obj / atom_ins_* / rem_atom_ / obj_ins_* / create__ID / update_atom_value / destroy");
  OBJ *o = NULL;

  CHECK(init_obj(NULL, "x") == -1);
  CHECK(init_obj(&o, NULL) == -1);
  CHECK(init_obj(&o, "root") == 0 && o != NULL);
  CHECK(o->typ == TYP_OBJ && strcmp(o->str_ID, "root") == 0 && o->size == 0);
  CHECK(init_obj(&o, "again") == -2);                  /* ist schon OBJ (typ != CORE) */

  CHECK(atom_ins_next(NULL, NULL, NULL) == -1);
  CHECK(atom_ins_next(o, NULL, NULL) == 0);            /* NULL-Atom */
  CHECK(atom_ins_next(o, o->tail, mk_int((CORE *)o, "b", 2)) > 0);   /* [b]     */
  CHECK(atom_ins_next(o, o->tail, mk_int((CORE *)o, "c", 3)) > 0);   /* [b c]   */
  CHECK(atom_ins_prev(o, o->head, mk_int((CORE *)o, "a", 1)) > 0);   /* [a b c] */
  CHECK(o->size == 3);
  CHECK(strcmp(o->head->elmt->name_value, "a") == 0 &&
        strcmp(o->tail->elmt->name_value, "c") == 0);
  CHECK(o->head->prev == NULL && o->tail->next == NULL);

  /* ueber V-Table */
  const OBJ_VTABLE *vt = o->contain[TYP_OBJ].Method.Mobject;
  CHECK(vt != NULL);
  CHECK(vt->atom_next(o, o->tail, mk_int((CORE *)o, "d", 4)) > 0);   /* [a b c d] */
  CHECK(vt->atom_prev(o, o->head, mk_int((CORE *)o, "z", 0)) > 0);   /* [z a b c d] */
  CHECK(o->size == 5);

  /* rem_atom_ */
  CHECK(rem_atom_(NULL, o->head) == -2);
  CHECK(rem_atom_(o, NULL) == -1);
  CHECK(rem_atom_(o, o->head) == 0);                   /* z weg  */
  CHECK(vt->rem_atom(o, o->tail) == 0);                /* d weg  */
  CHECK(o->size == 3 && strcmp(o->head->elmt->name_value, "a") == 0);

  /* Kinder-Objekte */
  OBJ *k1 = NULL, *k2 = NULL;
  init_obj(&k1, "k1");
  init_obj(&k2, "k2");
  atom_ins_next(k1, k1->tail, mk_str((CORE *)k1, "v", "eins"));
  atom_ins_next(k2, k2->tail, mk_str((CORE *)k2, "v", "zwei"));
  CHECK(obj_ins_obj_next(o, o->tail, k1) == o && o->tail->type_data == 2);
  o->tail->elmt->Lstr_id(&o->tail->elmt, "k1");
  CHECK(obj_ins_obj_prev(o, o->head, k2) == o && o->head->type_data == 2);
  o->head->elmt->Lstr_id(&o->head->elmt, "k2");
  CHECK(obj_ins_obj_next(NULL, NULL, k1) == NULL);
  CHECK(obj_ins_obj_next(o, NULL, k1) == NULL);        /* node fehlt, nicht leer */
  CHECK(obj_ins_obj_prev(o, o->head, NULL) == NULL);
  CHECK(o->size == 5);

  char *json = obj_to_json_string(o);
  CHECK(json && strcmp(json,
        "{\"k2\": {\"v\": \"zwei\"}, \"a\": 1, \"b\": 2, \"c\": 3, \"k1\": {\"v\": \"eins\"}}") == 0);
  free(json);

  /* Selbst-Einfuegen (object == data) darf keinen Zyklus erzeugen */
  CHECK(obj_ins_obj_next(k1, k1->tail, k1) == k1);
  json = obj_to_json_string(k1);
  CHECK(json != NULL);   /* terminiert -> kein Zyklus */
  free(json);

  /* create__ID */
  CHECK(create__ID(NULL, "x") == -1 && create__ID(o, NULL) == -1);
  CHECK(create__ID(o, "renamed") == 0 && strcmp(o->str_ID, "renamed") == 0);

  /* update_atom_value */
  int *nv = malloc(sizeof(int));
  *nv = 99;
  CHECK(update_atom_value(o, "a", ID_INT, nv) == 0);   /* bestehend -> 0  */
  int got = 0;
  CHECK(getf_obj(o, "S%$%i", &got) == 666 && got == 0);   /* erstes Feld ist ein Objekt -> Strukturfehler */
  int *nv2 = malloc(sizeof(int));
  *nv2 = 5;
  CHECK(update_atom_value(o, "neu", ID_INT, nv2) == 1);/* neu angehaengt  */
  CHECK(update_atom_value(NULL, "a", ID_INT, nv2) == -1);
  CHECK(update_atom_value(o, NULL, ID_INT, nv2) == -1);
  CHECK(update_atom_value(o, "a", 0, nv2) == -2);
  CHECK(update_atom_value(o, "a", 9, nv2) == -2);
  json = obj_to_json_string(o);
  CHECK(contains(json, "\"a\": 99") && contains(json, "\"neu\": 5"));
  free(json);

  CHECK(destroy_core(NULL) == -1);
  CHECK(destroy_core_(NULL) == -1);
  CHECK(destroy_core_((CORE **)&o) == 0 && o == NULL);
}

/***************************************************************************
 * 5) getf_obj / setf_array / symlist / flatlist
 **************************************************************************/
static void test_getf_symlist(void) {
  SECTION("getf_obj / create_symlist / create_flatlist");
  OBJ *p = build_person();
  CHECK(p != NULL && p->size == 5);

  char *name = NULL;
  int age = 0;
  float score = 0.0f;
  CHECK(getf_obj(p, "S%s%i%f", &name, &age, &score) == 0);
  CHECK(name && strcmp(name, "Alice") == 0 && age == 30 && fabsf(score - 1.5f) < 1e-6f);
  free(name);

  int only_age = 0;
  CHECK(getf_obj(p, "S%$%i", &only_age) == 0 && only_age == 30);

  int wrong = 0;
  CHECK(getf_obj(p, "S%i", &wrong) == -5);             /* erstes Feld ist String */
  CHECK(getf_obj(p, "S%x", &wrong) == -6);               /* unbekannter Formatspezifizierer */
  CHECK(getf_obj(p, "S%", &wrong) == -6);
  CHECK(getf_obj(NULL, "S%i", &wrong) == -1);
  CHECK(getf_obj(p, NULL) == -1);

  LIST *sym = NULL;
  init_list(&sym);
  create_symlist(p, &sym);
  CHECK(sym->size == 19);   /* S + 3 Paare + (#,S,1 Paar) + (#,S,3 Paare) */
  sym->Ldestr_list(&sym);

  LIST *flat = NULL;
  init_list(&flat);
  create_flatlist((CORE *)p, &flat);
  CHECK(flat->size == 10);  /* S + 3 Werte + (S,1) + (S,3) */
  flat->Ldestr_list(&flat);

  create_symlist(NULL, &sym);                          /* NULL-sicher */
  create_flatlist(NULL, &flat);
  CHECK(1);

  destroy_core_((CORE **)&p);
}

/***************************************************************************
 * 6) ARRAY
 **************************************************************************/
static void test_array(void) {
  SECTION("ARRAY: init_array / def_array* / get_index / setf_array / array_ins_* / gen_ins_*");
  ARY *ary = NULL;

  CHECK(init_array(NULL, "x") == -1);
  CHECK(init_array(&ary, NULL) == -1);
  CHECK(init_array(&ary, "ints") == 0 && ary->typ == TYP_ARY);
  CHECK(init_array(&ary, "again") == -2);              /* ist schon ARY */

  CHECK(def_arrayATOM(NULL, 3, NULL) == -1);
  ATOM *tpl = mk_int((CORE *)ary, "@ary_el", 7);
  CHECK(def_arrayATOM(&ary, 0, tpl) == -1);            /* size 0 */
  CHECK(def_arrayATOM(&ary, 3, NULL) == -1);
  CHECK(def_arrayATOM(&ary, 3, tpl) == 0);
  tpl->REM_ATOM(&tpl);
  CHECK(ary->size == 3);
  CHECK(ary->member[TYP_ARY].Instance.Iary->typ_elements == 12);

  for (int i = 0; i < 3; i++) {
    ATOM *e = (ATOM *)get_index(ary, i);
    CHECK(e != NULL && *(int *)e->elmt->tail->data == 7);
  }
  CHECK(get_index(ary, 3) == NULL && get_index(ary, -1) == NULL);
  CHECK(get_index(NULL, 0) == NULL);

  char *json = obj_to_json_string(ary);
  CHECK(json && strcmp(json, "[7, 7, 7]") == 0);
  free(json);

  /* setf_array: alle drei setzen, Platzhalter, Typwechsel, Fehlerfaelle */
  CHECK(setf_array(ary, "S%i%i%i", 10, 20, 30) == 0);
  int a = 0, b = 0, c = 0;
  CHECK(getf_obj((OBJ *)ary, "S%i%i%i", &a, &b, &c) == 0 && a == 10 && b == 20 && c == 30);
  CHECK(setf_array(ary, "S%i%$%i", 100, 300) == 0);
  CHECK(getf_obj((OBJ *)ary, "S%i%i%i", &a, &b, &c) == 0 && a == 100 && b == 20 && c == 300);
  CHECK(setf_array(ary, "S%s%f%i", "text", 1.25, 5) == 0);   /* Typwechsel */
  json = obj_to_json_string(ary);
  CHECK(json && strcmp(json, "[\"text\", 1.250000, 5]") == 0);
  free(json);
  CHECK(setf_array(NULL, "S%i", 1) == -1);
  CHECK(setf_array(ary, NULL) == -1);
  CHECK(setf_array(ary, "S%", 1) == -3);
  CHECK(setf_array(ary, "S%q", 1) == -3);

  /* Array-in-Objekt: array_ins_obj_next / _prev */
  OBJ *holder = NULL;
  init_obj(&holder, "holder");
  CHECK(array_ins_obj_next(holder, NULL, ary) == holder && holder->tail->type_data == 3);
  holder->tail->elmt->Lstr_id(&holder->tail->elmt, "list");

  ARY *ary2 = NULL;
  init_array(&ary2, "second");
  atom_ins_next(ary2, ary2->tail, mk_int((CORE *)ary2, "@ary_el", 1));
  CHECK(array_ins_obj_prev(holder, holder->head, ary2) == holder && holder->head->type_data == 3);
  holder->head->elmt->Lstr_id(&holder->head->elmt, "first");
  json = obj_to_json_string(holder);
  CHECK(json && strcmp(json, "{\"first\": [1], \"list\": [\"text\", 1.250000, 5]}") == 0);
  free(json);

  OBJ *plain = NULL;
  init_obj(&plain, "plain");
  CHECK(array_ins_obj_next(holder, holder->tail, (ARY *)plain) == NULL);  /* kein ARY */
  CHECK(array_ins_obj_prev(holder, holder->head, (ARY *)plain) == NULL);
  CHECK(array_ins_obj_next(NULL, NULL, ary2) == NULL);
  CHECK(gen_ins_obj_next(holder, holder->tail, (GEN *)plain) == NULL);    /* kein GEN */
  CHECK(gen_ins_obj_prev(holder, holder->head, (GEN *)plain) == NULL);

  /* GEN in Container (phrase_gen akzeptiert Objekte ohne Signatur) */
  GEN *g1 = new_gen((CORE *)holder, "test_int_hook", (void *)test_int_hook, ID_INT);
  GEN *g2 = new_gen((CORE *)holder, "test_str_hook", (void *)test_str_hook, ID_STR);
  CHECK(g1 && g2);
  CHECK(gen_ins_obj_next(holder, holder->tail, g1) == holder && holder->tail->type_data == 4);
  CHECK(gen_ins_obj_prev(holder, holder->head, g2) == holder && holder->head->type_data == 4);
  CHECK(holder->size == 4);
  destroy_core_((CORE **)&plain);

  CHECK(destroy_core_((CORE **)&holder) == 0 && holder == NULL);   /* zerstoert ary, ary2, g1, g2 */

  /* def_arrayOBJ / def_arrayARY: Besitz geht an das Array, Template separat zerstoerbar */
  OBJ *tpl_obj = NULL;
  init_obj(&tpl_obj, "tpl_obj");
  atom_ins_next(tpl_obj, tpl_obj->tail, mk_int((CORE *)tpl_obj, "x", 7));
  ARY *ao = NULL;
  init_array(&ao, "ary_obj");
  CHECK(def_arrayOBJ(NULL, 2, tpl_obj) == -1);
  CHECK(def_arrayOBJ(&ao, 0, tpl_obj) == -1);
  CHECK(def_arrayOBJ(&ao, 2, tpl_obj) == 0);
  CHECK(ao->size == 2 && ao->member[TYP_ARY].Instance.Iary->typ_elements == TYP_OBJ);
  OBJ *el = (OBJ *)get_index(ao, 1);
  CHECK(el != NULL && el->typ == TYP_OBJ && el != tpl_obj);
  json = obj_to_json_string(ao);
  CHECK(json && strcmp(json, "[{\"x\": 7}, {\"x\": 7}]") == 0);
  free(json);
  CHECK(destroy_core_((CORE **)&tpl_obj) == 0);
  CHECK(destroy_core_((CORE **)&ao) == 0);

  ARY *tpl_ary = NULL;
  init_array(&tpl_ary, "tpl_ary");
  ATOM *t5 = mk_int((CORE *)tpl_ary, "@ary_el", 5);
  CHECK(def_arrayATOM(&tpl_ary, 2, t5) == 0);
  t5->REM_ATOM(&t5);
  ARY *aa = NULL;
  init_array(&aa, "ary_ary");
  CHECK(def_arrayARY(NULL, 2, tpl_ary) == -1);
  CHECK(def_arrayARY(&aa, 2, tpl_ary) == 0);
  CHECK(aa->member[TYP_ARY].Instance.Iary->typ_elements == TYP_ARY);
  json = obj_to_json_string(aa);
  CHECK(json && strcmp(json, "[[5, 5], [5, 5]]") == 0);
  free(json);
  CHECK(destroy_core_((CORE **)&tpl_ary) == 0);
  CHECK(destroy_core_((CORE **)&aa) == 0);
}

/***************************************************************************
 * 7) Copies
 **************************************************************************/
static void test_copies(void) {
  SECTION("Copies: deep (registriert / abgenabelt / frei), flat, create_obj/ary/atom");
  OBJ *p = build_person();
  char *orig = obj_to_json_string(p);
  CHECK(orig && strcmp(orig, PERSON_JSON) == 0);

  /* Deep Copy, in p registriert */
  OBJ *dc = NULL;
  init_obj(&dc, "@deep-copy");
  create_deep_copy((CORE *)p, (CORE **)&dc);
  CHECK(dc != NULL);
  char *j1 = obj_to_json_string(dc);
  CHECK(j1 && strcmp(j1, orig) == 0);
  free(j1);

  /* Unabhaengigkeit: Original aendern, Kopie bleibt */
  int *nv = malloc(sizeof(int));
  *nv = 31;
  CHECK(update_atom_value(p, "age", ID_INT, nv) == 0);
  char *j2 = obj_to_json_string(p);
  char *j3 = obj_to_json_string(dc);
  CHECK(contains(j2, "\"age\": 31") && contains(j3, "\"age\": 30"));
  free(j2);
  free(j3);

  /* Deep Copy ohne Registrierung (ID NULL): Aufrufer besitzt sie */
  CORE *free_clone = NULL;
  create_deep_copy((CORE *)p, &free_clone);
  CHECK(free_clone != NULL);
  CHECK(destroy_core_(&free_clone) == 0 && free_clone == NULL);

  /* Abgenabelter Klon ueberlebt das Original */
  OBJ *dc3 = NULL;
  init_obj(&dc3, "@deep-copy");
  create_deep_copy((CORE *)p, (CORE **)&dc3);
  CHECK(delink_clone((CORE *)p, (CORE *)dc3) == 0);
  CHECK(strcmp(dc3->str_ID, "freed_clone") == 0);
  CHECK(delink_clone((CORE *)p, (CORE *)dc3) == -3);   /* nicht mehr registriert */
  CHECK(delink_clone(NULL, (CORE *)dc3) == -1);
  CHECK(destroy_core_((CORE **)&dc3) == 0);

  /* create_obj / create_ary / create_atom */
  OBJ *co = create_obj(p);
  CHECK(co != NULL);
  char *jco = obj_to_json_string(co);
  CHECK(contains(jco, "\"name\": \"Alice\""));
  free(jco);
  CHECK(create_obj(NULL) == NULL && create_ary(NULL) == NULL);

  ARY *nums = (ARY *)p->tail->elmt->head->data;
  ARY *cary = create_ary(nums);
  CHECK(cary != NULL);
  char *jar = obj_to_json_string(cary);
  CHECK(jar && strcmp(jar, "[1, 2, 3]") == 0);
  free(jar);

  ATOM *ca = create_atom((CORE *)p, p->head);
  CHECK(ca != NULL && strcmp(ca->elmt->name_value, "name") == 0 &&
        strcmp((char *)ca->elmt->tail->data, "Alice") == 0);
  ca->REM_ATOM(&ca);
  CHECK(create_atom(NULL, p->head) == NULL && create_atom((CORE *)p, NULL) == NULL);

  /* Flat Copy teilt Payloads */
  OBJ *fc = NULL;
  init_obj(&fc, "@flat-copy");
  create_flat_copy((CORE *)p, fc);
  char *jfc = obj_to_json_string(fc);
  CHECK(contains(jfc, "\"name\": \"Alice\"") && contains(jfc, "\"nums\": [1, 2, 3]"));
  free(jfc);
  create_flat_copy(NULL, fc);                          /* NULL-sicher */
  create_flat_copy((CORE *)p, NULL);

  /* destroy / destroy_core Schutz der reservierten IDs */
  CHECK(destroy_core((CORE **)&dc) == -2);             /* @deep-copy geschuetzt */
  CHECK(destroy_core((CORE **)&fc) == -2);             /* @flat-copy geschuetzt */

  /* Original zerstoert alle registrierten Kopien (dc, co, cary, fc ...) mit */
  CHECK(destroy_core_((CORE **)&p) == 0 && p == NULL);
  free(orig);
}

/***************************************************************************
 * 8) JSON
 **************************************************************************/
static void test_json(void) {
  SECTION("JSON: Parser (gueltig/ungueltig/Tiefe), Serializer, Hilfsfunktionen");

  /* Hilfsfunktionen */
  const char *ws = "  \t\n x";
  skip_whitespace(&ws);
  CHECK(*ws == 'x');

  const char *js = "  \"a\\tb\\\"c\" rest";
  char *s = parse_json_string(&js);
  CHECK(s && strcmp(s, "a\tb\"c") == 0 && strcmp(js, " rest") == 0);
  free(s);
  const char *bad1 = "\"unterminated";
  CHECK(parse_json_string(&bad1) == NULL);
  const char *bad2 = "\"trailing\\";
  CHECK(parse_json_string(&bad2) == NULL);
  const char *bad3 = "nostring";
  CHECK(parse_json_string(&bad3) == NULL);

  char *buf = NULL;
  size_t sz = 0;
  append_to_string(&buf, &sz, "foo");
  append_to_string(&buf, &sz, "bar");
  append_to_string(&buf, &sz, "");
  CHECK(buf && strcmp(buf, "foobar") == 0);
  append_to_string(NULL, &sz, "x");
  append_to_string(&buf, &sz, NULL);
  CHECK(strcmp(buf, "foobar") == 0);
  free(buf);

  /* Gueltige Dokumente + Roundtrip */
  const char *valid[] = {
      "{}",
      "[]",
      "{\"a\":1}",
      "  {\n \"a\" : 1 ,\t\"b\":[ ]  }",
      "{\"s\":\"he\\\"llo\\nworld\\\\!\",\"i\":-42,\"f\":3.25,\"sci\":1.5e2,\"neg\":-0.5,\"zero\":0}",
      "{\"o\":{\"p\":{\"q\":[1,2,{\"r\":\"deep\"}]}},\"e\":{},\"l\":[]}",
      "[[1,2],[3],[]]"
  };
  size_t nvalid = sizeof(valid) / sizeof(valid[0]);
  for (size_t i = 0; i < nvalid; i++) {
    OBJ *o = NULL;
    const char *ptr = valid[i];
    int rc = json_string_to_obj(&ptr, &o);
    CHECK(rc == 0 && o != NULL);
    if (rc != 0 || !o) continue;
    char *d1 = obj_to_json_string(o);
    OBJ *o2 = NULL;
    const char *p2 = d1;
    CHECK(json_string_to_obj(&p2, &o2) == 0 && o2 != NULL);
    char *d2 = o2 ? obj_to_json_string(o2) : NULL;
    CHECK(d1 && d2 && strcmp(d1, d2) == 0);
    free(d1);
    free(d2);
    if (o2) destroy_core_((CORE **)&o2);
    destroy_core_((CORE **)&o);
  }

  /* Konkreter Inhalt */
  {
    OBJ *o = NULL;
    const char *ptr = valid[4];
    CHECK(json_string_to_obj(&ptr, &o) == 0);
    char *d = obj_to_json_string(o);
    CHECK(contains(d, "\"s\": \"he\\\"llo\\nworld\\\\!\""));
    CHECK(contains(d, "\"i\": -42") && contains(d, "\"f\": 3.250000") &&
          contains(d, "\"sci\": 150.000000") && contains(d, "\"neg\": -0.500000"));
    free(d);
    char *str = NULL;
    int iv = 0;
    CHECK(getf_obj(o, "S%s%i", &str, &iv) == 0);
    CHECK(str && strcmp(str, "he\"llo\nworld\\!") == 0 && iv == -42);
    free(str);
    destroy_core_((CORE **)&o);
  }

  /* Parser stoppt nach dem Dokument */
  {
    OBJ *o = NULL;
    const char *ptr = "{\"a\":1} tail";
    CHECK(json_string_to_obj(&ptr, &o) == 0 && strcmp(ptr, " tail") == 0);
    destroy_core_((CORE **)&o);
  }

  /* Ungueltige Dokumente: sauber abgelehnt, kein Leak */
  const char *invalid[] = {
      "", "   ", "not_json", "{", "[", "{\"a\"}", "{\"a\" 1}", "{\"a\":}",
      "{\"a\":1,}", "[1,2,]", "{\"a\":1", "[1,2", "{\"a\":\"unterminated",
      "{\"n\":-}", "{\"n\":--1}", "{\"n\":01}", "{\"n\":1.}", "{\"n\":1.2.3}",
      "{\"n\":1e}", "{\"n\":1e+}", "{a:1}", "{\"a\":1 \"b\":2}", "[1 2]",
      "{\"a\":true}", "{\"a\":null}", "[false]"
  };
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
    OBJ *o = NULL;
    const char *ptr = invalid[i];
    int rc = json_string_to_obj(&ptr, &o);
    if (rc == 0) fprintf(stderr, "  [info] unerwartet akzeptiert: %s\n", invalid[i]);
    CHECK(rc != 0);
    if (o) destroy_core_((CORE **)&o);
  }

  /* Argumente */
  CHECK(json_string_to_obj(NULL, NULL) == -1);
  OBJ *no = NULL;
  CHECK(json_string_to_obj(NULL, &no) == -1);

  /* Tiefenlimit: 300 Ebenen duerfen nicht zum Stack-Overflow fuehren */
  {
    char deep[700];
    int n = 300;
    memset(deep, '[', (size_t)n);
    memset(deep + n, ']', (size_t)n);
    deep[2 * n] = '\0';
    OBJ *o = NULL;
    const char *ptr = deep;
    CHECK(json_string_to_obj(&ptr, &o) != 0);
    if (o) destroy_core_((CORE **)&o);
  }

  /* Serializer: NULL-Objekt und Escapes */
  char *jn = obj_to_json_string(NULL);
  CHECK(jn && strcmp(jn, "null") == 0);
  free(jn);

  OBJ *o = NULL;
  init_obj(&o, "esc");
  atom_ins_next(o, o->tail, mk_str((CORE *)o, "k\"ey", "line1\nline2\t\"q\"\\"));
  char *je = obj_to_json_string(o);
  CHECK(je && strcmp(je, "{\"k\\\"ey\": \"line1\\nline2\\t\\\"q\\\"\\\\\"}") == 0);
  free(je);
  destroy_core_((CORE **)&o);

  /* Core-V-Table: json_string2obj / obj2json_string / update_atom */
  CORE *core = init_core();
  CHECK(core != NULL);
  CHECK(upcast_core_(&core, TYP_OBJ, "via_vtable") == 0 && core->typ == TYP_OBJ);
  const CORE_VTABLE *cv = core->contain[TYP_CORE].Method.Mcore;
  CHECK(cv && cv->json_string2obj && cv->obj2json_string && cv->update_atom);
  {
    const char *ptr = "{\"v\":1}";
    OBJ *vo = (OBJ *)core;
    CHECK(cv->json_string2obj(&ptr, &vo) == 0);
    char *vj = cv->obj2json_string(vo);
    CHECK(vj && strcmp(vj, "{\"v\": 1}") == 0);
    free(vj);
  }
  destroy_core_(&core);
}

/***************************************************************************
 * 9) CORE up/downcast
 **************************************************************************/
static void test_casts(void) {
  SECTION("CORE: init_core / upcast_core_ / downcast_core_ / Roundtrip");
  CORE *c = init_core();
  CHECK(c && c->typ == TYP_CORE);

  CHECK(upcast_core_(NULL, TYP_OBJ, "x") == -1);
  CHECK(upcast_core_(&c, TYP_OBJ, NULL) == -1);
  CHECK(upcast_core_(&c, TYP_CORE, "x") == -3);        /* CORE->CORE verboten */
  CHECK(upcast_core_(&c, 7, "x") == -3);
  CHECK(upcast_core_(&c, TYP_OBJ, "obj") == 0 && c->typ == TYP_OBJ);
  CHECK(upcast_core_(&c, TYP_ARY, "ary") == -2);       /* ist kein CORE mehr */

  atom_ins_next(c, c->tail, mk_int(c, "keep", 1));
  CHECK(downcast_core_(c, TYP_OBJ) == c && c->typ == TYP_CORE);
  CHECK(downcast_core_(c, TYP_OBJ) == NULL);           /* schon CORE */
  CHECK(downcast_core_(c, 42) == NULL);
  CHECK(upcast_core_(&c, TYP_ARY, "ary") == 0 && c->typ == TYP_ARY && c->size == 1);

  CHECK(destroy_core_(&c) == 0 && c == NULL);

  CORE *e = init_core();
  CHECK(destroy_core_(&e) == 0);                       /* nackter CORE */
}

/***************************************************************************
 * 10) GEN
 **************************************************************************/
static void test_gen(void) {
  SECTION("GEN: init_gen / run_gen (INT/STR/FLT) / load_gen / bind_gen_payload / objectivate_gen");
  OBJ *root = NULL;
  init_obj(&root, "gen_root");

  /* init_gen Fehlerpfade */
  CHECK(init_gen(NULL) == -1);
  OBJ *empty = NULL;
  init_obj(&empty, "empty");
  CHECK(init_gen(&empty) == -2);                       /* keine Atome */
  destroy_core_((CORE **)&empty);

  GEN *gi = new_gen((CORE *)root, "test_int_hook", (void *)test_int_hook, ID_INT);
  GEN *gs = new_gen((CORE *)root, "test_str_hook", (void *)test_str_hook, ID_STR);
  GEN *gf = new_gen((CORE *)root, "test_flt_hook", (void *)test_flt_hook, ID_FLT);
  CHECK(gi && gs && gf && gi->typ == TYP_GEN);

  CHECK(run_gen(NULL, "x") == -1 && run_gen(gi, NULL) == -1);
  CHECK(run_gen(gi, "falscher_name") == -4);

  g_int_calls = g_str_calls = g_flt_calls = 0;
  CHECK(run_gen(gi, "test_int_hook") == 0 && g_int_calls == 1);
  CHECK(gen_ret_value(gi) && *(int *)gen_ret_value(gi) == 218);
  CHECK(run_gen(gi, "test_int_hook") == 0 && g_int_calls == 2);   /* Ret-Atom ueberschreibbar */

  CHECK(run_gen(gs, "test_str_hook") == 0 && g_str_calls == 1);
  CHECK(gen_ret_value(gs) && strcmp((char *)gen_ret_value(gs), "hello-gen") == 0);

  CHECK(run_gen(gf, "test_flt_hook") == 0 && g_flt_calls == 1);
  CHECK(gen_ret_value(gf) && fabsf(*(float *)gen_ret_value(gf) - 2.5f) < 1e-6f);

  /* kein func gebunden / unbekannter Rueckgabetyp */
  GEN *gn = new_gen((CORE *)root, "nofunc", NULL, ID_INT);
  CHECK(run_gen(gn, "nofunc") == -3);
  GEN *gb = new_gen((CORE *)root, "test_int_hook", (void *)test_int_hook, 99);
  CHECK(run_gen(gb, "test_int_hook") == -8);

  /* Funktion liefert NULL -> -6 */
  g_flaky_calls = 0;
  GEN *gk = new_gen((CORE *)root, "test_flaky_hook", (void *)test_flaky_hook, ID_INT);
  CHECK(run_gen(gk, "test_flaky_hook") == -6);
  CHECK(run_gen(gk, "test_flaky_hook") == 0 && *(int *)gen_ret_value(gk) == 77);

  /* load_gen: Symbol aus dem Hauptprogramm (dlopen(NULL)) */
  c2json_policy *gen_pol = c2json_policy_init("test-gen");
  c2json_policy *unrestr_pol = c2json_policy_init("test-gen-unrestricted");
  CHECK(gen_pol != NULL && unrestr_pol != NULL);
  CHECK(c2json_policy_allow_symbol(gen_pol, "http_test_hook") == 0);
  c2json_policy_set_unrestricted(unrestr_pol, 1);

  GEN *gl = new_gen((CORE *)root, "http_test_hook", NULL, ID_STR);
  CHECK(load_gen(NULL) == -1);
  CHECK(load_gen(&gl) == -8);                          /* ohne Policy -> strikt abgelehnt */
  c2json_gen_set_policy(gl, gen_pol);
  CHECK(load_gen(&gl) == 0);
  CHECK(gl->member[TYP_GEN].Instance.Igen->gen_method->func == (GENFUNC *)http_test_hook);
  g_http_hook_calls = 0;
  CHECK(run_gen(gl, "http_test_hook") == 0 && g_http_hook_calls == 1);

  GEN *gx = new_gen((CORE *)root, "gibt_es_nicht_xyz", NULL, ID_STR);
  c2json_gen_set_policy(gx, unrestr_pol);
  CHECK(load_gen(&gx) == -7);                          /* dlsym schlaegt fehl */
  GEN *gy = new_gen((CORE *)root, "http_test_hook", NULL, ID_STR);
  atom_ins_next(gy, gy->tail, mk_str((CORE *)root, "@lib", "./gibt_es_nicht.so"));
  c2json_gen_set_policy(gy, unrestr_pol);
  CHECK(load_gen(&gy) == -6);                          /* dlopen schlaegt fehl */

  /* objectivate_gen / bind_gen_payload Argumentpruefung */
  CHECK(objectivate_gen(NULL) == -1);
  CHECK(bind_gen_payload(NULL) == -1);
  OBJ *plain = NULL;
  init_obj(&plain, "plain");
  atom_ins_next(plain, plain->tail, mk_int((CORE *)plain, "x", 1));
  CHECK(objectivate_gen((GEN **)&plain) == -2);        /* kein GEN */
  destroy_core_((CORE **)&plain);

  /* GEN-Objekte im AST: JSON-Ausgabe und sauberes Zerstoeren */
  obj_ins_obj_next(root, root->tail, (OBJ *)gi);
  root->tail->elmt->Lstr_id(&root->tail->elmt, "gi");
  char *j = obj_to_json_string(root);
  CHECK(contains(j, "\"gi\": {\"@name\": \"test_int_hook\"}"));
  free(j);

  /* Nicht eingehaengte GENs separat zerstoeren (CORE-V-Table downcastet automatisch) */
  destroy_core_((CORE **)&gs);
  destroy_core_((CORE **)&gf);
  destroy_core_((CORE **)&gn);
  destroy_core_((CORE **)&gb);
  destroy_core_((CORE **)&gk);
  destroy_core_((CORE **)&gl);
  destroy_core_((CORE **)&gx);
  destroy_core_((CORE **)&gy);
  CHECK(destroy_core_((CORE **)&root) == 0);
  c2json_policy_destroy(&gen_pol);
  c2json_policy_destroy(&unrestr_pol);
}

/***************************************************************************
 * 11) hotplug Registry
 **************************************************************************/
static void test_registry(void) {
  SECTION("hotplug: init_registry / request / get_plugin_symbol / release / destroy");
  PluginRegistry *reg = init_registry();
  CHECK(reg != NULL);

  CHECK(request_plugin(NULL, "m", "./plugin_sensor.so") == NULL);
  CHECK(request_plugin(reg, NULL, "./plugin_sensor.so") == NULL);
  CHECK(request_plugin(reg, "m", NULL) == NULL);
  CHECK(request_plugin(reg, "m", "./gibt_es_nicht.so") == NULL);

  void *h1 = request_plugin(reg, "mod", "./plugin_sensor.so");
  void *h2 = request_plugin(reg, "mod", "./plugin_sensor.so");      /* refcount 2 */
  CHECK(h1 != NULL && h1 == h2);

  int *(*fn)(void *) = (int *(*)(void *))get_plugin_symbol(reg, "mod", "read_sensor");
  CHECK(fn != NULL);
  if (fn) {
    int *r = fn(NULL);
    CHECK(r && *r == 425);
  }
  CHECK(get_plugin_symbol(reg, "mod", "gibt_es_nicht") == NULL);
  CHECK(get_plugin_symbol(reg, "unbekannt", "read_sensor") == NULL);
  CHECK(get_plugin_symbol(NULL, "mod", "read_sensor") == NULL);

  CHECK(release_plugin(reg, "mod") == 0);                           /* 2 -> 1 */
  CHECK(get_plugin_symbol(reg, "mod", "read_sensor") != NULL);      /* lebt noch */
  CHECK(release_plugin(reg, "mod") == 0);                           /* 1 -> 0 -> entladen */
  CHECK(get_plugin_symbol(reg, "mod", "read_sensor") == NULL);
  CHECK(release_plugin(reg, "mod") == -2);
  CHECK(release_plugin(NULL, "mod") == -1 && release_plugin(reg, NULL) == -1);

  /* destroy_registry raeumt noch geladene Plugins mit auf */
  CHECK(request_plugin(reg, "a", "./plugin_sensor.so") != NULL);
  CHECK(request_plugin(reg, "b", "./plugin_sensor.so") != NULL);
  destroy_registry(&reg);
  CHECK(reg == NULL);
  destroy_registry(&reg);
  destroy_registry(NULL);
}

/***************************************************************************
 * 12) CLIST & Scheduler
 **************************************************************************/
static int step_fn(void *d) {
  int *c = (int *)d;
  (*c)++;
  return *c >= 3;
}

static void test_clist_scheduler(void) {
  SECTION("state-machine: CLIST (ins/next/prev/remove/destroy) + Scheduler + step_scheduler_pipeline");
  CLIST *cl = NULL;
  int d1 = 1, d2 = 2, d3 = 3;

  CHECK(cl == NULL);
  init_clist(&cl);
  CHECK(cl && cl->base_list && cl->vtable == NULL && cl->current_active_checkpoint == NULL);
  CLIST *same = cl;
  init_clist(&cl);                                     /* No-Op bei bereits init */
  CHECK(cl == same);
  init_clist(NULL);

  CHECK(cl->ins_next(&cl, NULL, &d1) == 1);
  CNODE *n1 = (CNODE *)cl->base_list->head->data;
  CHECK(cl->ins_next(&cl, n1, &d2) == 2);              /* d1 d2    */
  CNODE *n2 = (CNODE *)cl->base_list->tail->data;
  CHECK(cl->ins_prev(&cl, n1, &d3) == 3);              /* d3 d1 d2 */
  CNODE *n3 = (CNODE *)cl->base_list->head->data;
  CHECK(n3->inst->data == &d3 && n1->inst->data == &d1 && n2->inst->data == &d2);
  CHECK(n3->inst->progress == 1 && n1->inst->progress == 2 && n2->inst->progress == 3);

  CHECK(cl->next_step(cl, n3) == n1 && cl->next_step(cl, n1) == n2);
  CHECK(cl->next_step(cl, n2) == n3);                  /* zirkulaer */
  CHECK(cl->prev_step(cl, n1) == n3 && cl->prev_step(cl, n3) == n2);
  CHECK(cl->next_step(NULL, n1) == NULL && cl->prev_step(cl, NULL) == NULL);

  CHECK(cl->ins_next(&cl, NULL, &d1) == -2);           /* nicht leer, cnode fehlt */
  CHECK(cdl_ins_next(NULL, NULL, &d1) == -1 && cdl_ins_prev(NULL, NULL, &d1) == -1);

  cl->remove_current_step(cl, n1);
  CHECK(cl->base_list->size == 2);
  CHECK(remove_current_step(NULL, n1) == NULL);

  cl->destroy_clist(&cl);
  CHECK(cl == NULL);
  destroy_clist(&cl);

  /* Scheduler */
  CHECK(execute_sheduler(NULL) == -1);
  init_clist(&cl);
  CHECK(execute_sheduler(&cl) == 0);                   /* leer */
  cl->vtable = NULL;
  int cnt[3] = {0, 0, 0};
  static ABSTRACT_STATE_INTERFACE vt = {.execute_state = step_fn};
  cl->vtable = &vt;
  CNODE *tail = NULL;
  for (int i = 0; i < 3; i++) {
    CHECK(cl->ins_next(&cl, tail, &cnt[i]) == i + 1);
    tail = (CNODE *)cl->base_list->tail->data;
  }
  CHECK(execute_sheduler(&cl) == 0);
  CHECK(cl->base_list->size == 0 && cnt[0] == 3 && cnt[1] == 3 && cnt[2] == 3);
  cl->destroy_clist(&cl);

  /* step_scheduler_pipeline: Takt fuer Takt */
  init_clist(&cl);
  cl->vtable = &vt;
  int pc[2] = {0, 0};
  tail = NULL;
  for (int i = 0; i < 2; i++) {
    cl->ins_next(&cl, tail, &pc[i]);
    tail = (CNODE *)cl->base_list->tail->data;
  }
  CHECK(step_scheduler_pipeline(cl) == 2 && pc[0] == 1 && pc[1] == 1);
  CHECK(step_scheduler_pipeline(cl) == 2 && pc[0] == 2);
  CHECK(step_scheduler_pipeline(cl) == 0 && pc[0] == 3 && pc[1] == 3);
  CHECK(step_scheduler_pipeline(cl) == 0);             /* leer */
  CHECK(step_scheduler_pipeline(NULL) == 0);
  cl->destroy_clist(&cl);
}

/***************************************************************************
 * 13) StateMachine + eval_ast_step + Plugins
 **************************************************************************/
static void test_state_machine(void) {
  SECTION("state-machine: init/execute/destroy + eval_ast_step (nativ, Rollback, Plugin) + release_ast_plugins");

  /* Argumentpruefung */
  StateMachine *sm = NULL;
  OBJ *root = NULL;
  init_obj(&root, "sm_root");
  CHECK(init_state_machine(NULL, root, 1, sizeof(ATOM *), NULL) == -1);
  CHECK(init_state_machine(&sm, NULL, 1, sizeof(ATOM *), NULL) == -1);
  CHECK(init_state_machine(&sm, root, -1, sizeof(ATOM *), NULL) == -1);
  CHECK(execute_state(NULL) == -1);
  destroy_state_machine(&sm);                          /* NULL-sicher */
  destroy_state_machine(NULL);
  CHECK(eval_ast_step(NULL) == 1);

  /* 3 native Gens hintereinander */
  g_int_calls = g_str_calls = g_flt_calls = 0;
  GEN *gi = new_gen((CORE *)root, "test_int_hook", (void *)test_int_hook, ID_INT);
  GEN *gs = new_gen((CORE *)root, "test_str_hook", (void *)test_str_hook, ID_STR);
  GEN *gf = new_gen((CORE *)root, "test_flt_hook", (void *)test_flt_hook, ID_FLT);
  atom_ins_next(root, root->tail, mk_int((CORE *)root, "praefix", 1));   /* Primitiv wird uebersprungen */
  obj_ins_obj_next(root, root->tail, (OBJ *)gi);
  obj_ins_obj_next(root, root->tail, (OBJ *)gs);
  obj_ins_obj_next(root, root->tail, (OBJ *)gf);

  CHECK(init_state_machine(&sm, root->head, 1, sizeof(ATOM *), NULL) == 0 && sm != NULL);
  CHECK(init_state_machine(&sm, root->head, 1, sizeof(ATOM *), NULL) == -1);  /* schon belegt */
  sm->container = (void *)root->head;
  CHECK(execute_state(&sm) == 0);
  CHECK(g_int_calls == 1 && g_str_calls == 1 && g_flt_calls == 1);
  CHECK(gen_ret_value(gi) && *(int *)gen_ret_value(gi) == 218);
  CHECK(gen_ret_value(gs) && strcmp((char *)gen_ret_value(gs), "hello-gen") == 0);
  CHECK(gen_ret_value(gf) && fabsf(*(float *)gen_ret_value(gf) - 2.5f) < 1e-6f);
  destroy_state_machine(&sm);
  CHECK(sm == NULL);
  destroy_core_((CORE **)&root);

  /* Rollback: erster Aufruf scheitert, Supervisor wiederholt ueber setjmp/longjmp */
  root = NULL;
  init_obj(&root, "flaky_root");
  g_flaky_calls = 0;
  GEN *gk = new_gen((CORE *)root, "test_flaky_hook", (void *)test_flaky_hook, ID_INT);
  obj_ins_obj_next(root, root->tail, (OBJ *)gk);
  init_state_machine(&sm, root->head, 1, sizeof(ATOM *), NULL);
  sm->container = (void *)root->head;
  CHECK(execute_state(&sm) == 0);
  CHECK(g_flaky_calls == 2 && gen_ret_value(gk) && *(int *)gen_ret_value(gk) == 77);
  destroy_state_machine(&sm);
  destroy_core_((CORE **)&root);

  /* Plugin ueber Registry (dlopen), danach release_ast_plugins */
  PluginRegistry *reg = init_registry();
  c2json_policy *sm_pol = c2json_policy_init("sm-test");
  CHECK(sm_pol != NULL && c2json_policy_set_plugin_dir(sm_pol, ".") == 0);
  root = NULL;
  init_obj(&root, "plugin_root");
  GEN *gp = new_gen((CORE *)root, "read_sensor", NULL, ID_INT);
  Cmethod *m = gp->member[TYP_GEN].Instance.Igen->gen_method;
  m->plugin_name = strdup("mod_sensor");
  m->lib_path = strdup("plugin_sensor.so");
  obj_ins_obj_next(root, root->tail, (OBJ *)gp);
  init_state_machine(&sm, root->head, 1, sizeof(ATOM *), reg);
  state_machine_set_policy(sm, sm_pol);
  sm->container = (void *)root->head;
  CHECK(execute_state(&sm) == 0);
  CHECK(m->func != NULL);
  CHECK(gen_ret_value(gp) && *(int *)gen_ret_value(gp) == 425);
  CHECK(get_plugin_symbol(reg, "mod_sensor", "read_sensor") != NULL);

  release_ast_plugins(reg, (CORE *)root);              /* refcount 1 -> 0 */
  CHECK(get_plugin_symbol(reg, "mod_sensor", "read_sensor") == NULL);
  CHECK(release_plugin(reg, "mod_sensor") == -2);
  release_ast_plugins(NULL, (CORE *)root);             /* NULL-sicher */
  release_ast_plugins(reg, NULL);
  destroy_state_machine(&sm);
  destroy_core_((CORE **)&root);
  destroy_registry(&reg);

  /* Plugin mit falschem Symbol: Refcount wird sofort wieder abgebaut */
  reg = init_registry();
  root = NULL;
  init_obj(&root, "badsym_root");
  GEN *gz = new_gen((CORE *)root, "gibt_es_nicht", NULL, ID_INT);
  m = gz->member[TYP_GEN].Instance.Igen->gen_method;
  m->plugin_name = strdup("mod_bad");
  m->lib_path = strdup("plugin_sensor.so");
  obj_ins_obj_next(root, root->tail, (OBJ *)gz);
  init_state_machine(&sm, root->head, 1, sizeof(ATOM *), reg);
  state_machine_set_policy(sm, sm_pol);
  sm->container = (void *)root->head;
  CHECK(execute_state(&sm) == 0);
  CHECK(m->func == NULL);
  CHECK(release_plugin(reg, "mod_bad") == -2);         /* bereits freigegeben */
  destroy_state_machine(&sm);
  destroy_core_((CORE **)&root);
  destroy_registry(&reg);
  c2json_policy_destroy(&sm_pol);
}

/***************************************************************************
 * 14) HTTP: in-process (http_eval ueber socketpair)
 **************************************************************************/
static int eval_req(HTTP_SERV *srv, const char *req, int *status, char *body, size_t bodysz) {
  int sv[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) return -1000;
  char *copy = strdup(req);
  int rc = http_eval(srv, sv[0], copy);
  close(sv[0]);

  char buf[32768];
  size_t n = 0;
  ssize_t r;
  while (n < sizeof(buf) - 1 && (r = read(sv[1], buf + n, sizeof(buf) - 1 - n)) > 0) n += (size_t)r;
  buf[n] = '\0';
  close(sv[1]);
  free(copy);

  *status = 0;
  sscanf(buf, "HTTP/1.1 %d", status);
  char *b = strstr(buf, "\r\n\r\n");
  snprintf(body, bodysz, "%s", b ? b + 4 : "");
  return rc;
}

static void test_http_inprocess(int port_b) {
  SECTION("http (in-process): init/destroy, server_to_c2json_string, update_server_from_c2json, http_eval alle Routen");
  struct setup cfg = {.name_socket = "unit-node", .ip_address = "127.0.0.1",
                      .port = (unsigned)port_b, .addressfamily = AF_INET};
  HTTP_SERV *srv = NULL;
  init_http_server(cfg, &srv);
  CHECK(srv != NULL);
  if (!srv) return;
  CHECK(c2json_policy_allow_symbol(http_server_policy(srv), "http_test_hook") == 0);
  CHECK(srv->dport == port_b && srv->fd_create_sock == -1);
  CHECK(srv->name_sock && strcmp(srv->name_sock, "unit-node") == 0);
  CHECK(http_server_start(NULL) == -1);

  /* Server-Zustand als JSON */
  char *sj = server_to_c2json_string(srv);
  char needle[64];
  snprintf(needle, sizeof(needle), "\"dport\": %d", port_b);
  CHECK(sj && contains(sj, "\"name_sock\": \"unit-node\"") && contains(sj, needle) &&
        contains(sj, "\"running\": 0"));
  free(sj);
  CHECK(server_to_c2json_string(NULL) == NULL);

  /* Konfiguration einlesen */
  CHECK(update_server_from_c2json(NULL, "{}") == -1 && update_server_from_c2json(srv, NULL) == -1);
  CHECK(update_server_from_c2json(srv, "{\"dport\": 0}") == 0 && srv->dport == port_b);
  CHECK(update_server_from_c2json(srv, "{\"dport\": 70000}") == 0 && srv->dport == port_b);
  CHECK(update_server_from_c2json(srv, "{\"dport\": -5}") == 0 && srv->dport == port_b);
  CHECK(update_server_from_c2json(srv, "{\"dport\": \"text\"}") == 0 && srv->dport == port_b);
  CHECK(update_server_from_c2json(srv, "{kaputt") == -2);
  CHECK(update_server_from_c2json(srv, "{\"name_sock\": \"renamed\", \"dport\": 12345}") == 0);
  CHECK(srv->dport == 12345 && strcmp(srv->name_sock, "renamed") == 0);
  update_server_from_c2json(srv, "{\"dport\": 20000}");
  srv->dport = port_b;

  /* http_eval: Argumente */
  int st = 0;
  char body[8192];
  CHECK(http_eval(NULL, 0, "GET / HTTP/1.1") == -1);
  CHECK(http_eval(srv, -1, "GET / HTTP/1.1") == -1);
  CHECK(http_eval(srv, 0, NULL) == -1);

  /* Routen */
  CHECK(eval_req(srv, "GET /server HTTP/1.1\r\n\r\n", &st, body, sizeof(body)) == 0 && st == 200);
  CHECK(contains(body, "\"name_sock\": \"renamed\""));
  CHECK(eval_req(srv, "GET /quit HTTP/1.1\r\n\r\n", &st, body, sizeof(body)) == 99 && st == 200);
  CHECK(contains(body, "shutdown"));
  CHECK(eval_req(srv, "quit", &st, body, sizeof(body)) == 99 && st == 200);
  CHECK(eval_req(srv, "GARBAGE", &st, body, sizeof(body)) == -1 && st == 400);
  CHECK(eval_req(srv, "GET /nope HTTP/1.1\r\n\r\n", &st, body, sizeof(body)) == 0 && st == 404);
  CHECK(eval_req(srv, "POST /server HTTP/1.1\r\n\r\n{}", &st, body, sizeof(body)) == 0 && st == 404);
  CHECK(eval_req(srv, "GET /task HTTP/1.1\r\n\r\n", &st, body, sizeof(body)) == 0 && st == 404);

  CHECK(eval_req(srv, "POST /server/config HTTP/1.1\r\n\r\n{\"name_sock\":\"cfg\"}", &st, body, sizeof(body)) == 0 && st == 200);
  CHECK(strcmp(srv->name_sock, "cfg") == 0);
  CHECK(eval_req(srv, "POST /server/config HTTP/1.1\r\n\r\n{kaputt", &st, body, sizeof(body)) == 0 && st == 400);
  CHECK(eval_req(srv, "POST /server/config HTTP/1.1\r\n", &st, body, sizeof(body)) == 0 && st == 400); /* kein Body */

  /* /task: Fehler, einfache Daten, God-Mode (Erfolg + Quarantaene) */
  CHECK(eval_req(srv, "POST /task HTTP/1.1\r\n", &st, body, sizeof(body)) == -1 && st == 400);
  CHECK(eval_req(srv, "POST /task HTTP/1.1\r\n\r\n{\"a\":1,}", &st, body, sizeof(body)) == -1 && st == 400);
  CHECK(eval_req(srv, "POST /task HTTP/1.1\r\n\r\n{\"x\":1,\"s\":\"t\"}", &st, body, sizeof(body)) == 0 && st == 200);
  CHECK(contains(body, "\"x\": 1") && contains(body, "\"s\": \"t\""));

  g_http_hook_calls = 0;
  CHECK(eval_req(srv, "POST /task HTTP/1.1\r\n\r\n"
                      "{\"cmd\":{\"@name\":\"http_test_hook\",\"args\":{\"a\":1}}}",
                 &st, body, sizeof(body)) == 0 && st == 200);
  CHECK(g_http_hook_calls == 1 && contains(body, "http_test_hook"));

  CHECK(eval_req(srv, "POST /task HTTP/1.1\r\n\r\n"
                      "{\"cmd\":{\"@name\":\"gibt_es_nicht_xyz\",\"args\":{\"a\":1}}}",
                 &st, body, sizeof(body)) == -1 && st == 403);   /* Symbol fehlt */
  CHECK(eval_req(srv, "POST /task HTTP/1.1\r\n\r\n"
                      "{\"cmd\":{\"@name\":\"http_test_hook\"}}",
                 &st, body, sizeof(body)) == -1 && st == 403);   /* Signatur passt nicht */
  CHECK(g_http_hook_calls == 1);                                  /* abgelehnte Payloads laufen NICHT */

  /* listen: erster Server belegt den Port, zweiter scheitert sauber */
  CHECK(http_create_and_listen(NULL) == -1);
  CHECK(http_create_and_listen(srv) == 0 && srv->fd_create_sock >= 0);
  HTTP_SERV *srv2 = NULL;
  init_http_server(cfg, &srv2);
  CHECK(srv2 != NULL);
  if (srv2) {
    CHECK(http_create_and_listen(srv2) != 0);          /* Port belegt */
    destroy_http_server(&srv2);
    CHECK(srv2 == NULL);
  }

  /* Client-Timeout: der Server akzeptiert nicht -> Antwort bleibt aus */
  HTTP_RESPONSE r;
  CHECK(http_client_request("GET", "127.0.0.1", port_b, "/server", NULL, 300, &r) == -6);
  CHECK(r.body == NULL && r.status == 0);

  destroy_http_server(&srv);
  CHECK(srv == NULL);
  destroy_http_server(&srv);
  destroy_http_server(NULL);
}

/***************************************************************************
 * 15) HTTP-Client: Fehlerpfade (ohne Server)
 **************************************************************************/
static void test_http_client_errors(void) {
  SECTION("http_client: Argument-/Fehlerpfade ohne Server");
  HTTP_RESPONSE r;

  CHECK(http_client_request("GET", "127.0.0.1", 80, "/", NULL, 100, NULL) == -1);
  CHECK(http_client_request(NULL, "127.0.0.1", 80, "/", NULL, 100, &r) == -1);
  CHECK(http_client_request("G ET", "127.0.0.1", 80, "/", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", NULL, 80, "/", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "", 80, "/", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "127.0.0.1\r\nX: y", 80, "/", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "127.0.0.1", 0, "/", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "127.0.0.1", 70000, "/", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "127.0.0.1", 80, NULL, NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "127.0.0.1", 80, "kein-slash", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "127.0.0.1", 80, "/a b", NULL, 100, &r) == -1);
  CHECK(http_client_request("GET", "127.0.0.1", 80, "/x\r\nInjected: 1", NULL, 100, &r) == -1);
  CHECK(http_client_post("127.0.0.1", 80, "/", NULL, &r) == -1);

  CHECK(http_client_request("GET", "999.1.1.1", 80, "/", NULL, 100, &r) == -2);  /* kaputte IPv4 */
  CHECK(http_client_request("GET", "127.0.0.1", 1, "/", NULL, 500, &r) == -3);   /* Port zu */
  CHECK(http_client_get_server("127.0.0.1", 1, &r) == -3);
  CHECK(http_client_post_task("127.0.0.1", 1, "{}", &r) == -3);
  CHECK(http_client_post_server_config("127.0.0.1", 1, "{}", &r) == -3);
  CHECK(http_client_quit("127.0.0.1", 1) == -3);
  CHECK(http_client_wait_for_server("127.0.0.1", 1, 200) == -1);

  http_response_free(NULL);
  HTTP_RESPONSE z;
  memset(&z, 0, sizeof(z));
  http_response_free(&z);
  CHECK(http_response_find(NULL, "x") == NULL && http_response_find(&z, "x") == NULL);
}

/***************************************************************************
 * 15b) HTTP-Client als Container-/GEN-Funktionen (http_client_container.c)
 **************************************************************************/
/* Parameter-Container: Spec "sis" = String, Int, String (Schluessel p0, p1, ..) */
static OBJ *mk_args(const char *spec, ...) {
  OBJ *a = NULL;
  if (init_obj(&a, "args") != 0) return NULL;
  va_list ap;
  va_start(ap, spec);
  for (int i = 0; spec[i]; i++) {
    char key[16];
    snprintf(key, sizeof(key), "p%d", i);
    ATOM *at = NULL;
    if (spec[i] == 's') at = mk_str((CORE *)a, key, va_arg(ap, const char *));
    else at = mk_int((CORE *)a, key, va_arg(ap, int));
    atom_ins_next(a, a->tail, at);
  }
  va_end(ap);
  return a;
}

/* GEN-Layout wie bei test3_wrapper: [ret] [@name] [args]; args == NULL -> ohne Container */
static OBJ *mk_cmd(const char *name, OBJ *args) {
  OBJ *cmd = NULL;
  if (init_obj(&cmd, "cmd") != 0) return NULL;
  atom_ins_next(cmd, cmd->tail, mk_int((CORE *)cmd, "ret", ID_STR));
  atom_ins_next(cmd, cmd->tail, mk_str((CORE *)cmd, "@name", name));
  if (args) {
    obj_ins_obj_next(cmd, cmd->tail, args);
    cmd->tail->elmt->Lstr_id(&cmd->tail->elmt, "args");
  }
  return cmd;
}

static void test_http_client_container(void) {
  SECTION("http_client_container: Request-/Response-Container + GEN-Aktionen (Fehlerpfade ohne Server)");

  /* Request-Container */
  CHECK(create_http_request_container(NULL, 80, "GET", "/", NULL, 0) == NULL);
  CHECK(create_http_request_container("h", 80, NULL, "/", NULL, 0) == NULL);
  CHECK(create_http_request_container("h", 80, "GET", NULL, NULL, 0) == NULL);
  OBJ *req = create_http_request_container("127.0.0.1", 1, "POST", "/task", NULL, 0);
  CHECK(req != NULL && req->size == 6);
  char *js = req ? obj_to_json_string(req) : NULL;
  CHECK(js && contains(js, "\"host\": \"127.0.0.1\"") && contains(js, "\"port\": 1") &&
        contains(js, "\"method\": \"POST\"") && contains(js, "\"path\": \"/task\"") &&
        contains(js, "\"body\": \"\""));
  free(js);

  HTTP_RESPONSE resp;
  CHECK(dispatch_http_request_container(NULL, &resp) == HTTP_CLIENT_PARAM_ERROR);
  CHECK(dispatch_http_request_container(req, NULL) == HTTP_CLIENT_PARAM_ERROR);
  CHECK(dispatch_http_request_container(req, &resp) == -3);          /* Port 1: niemand lauscht */
  destroy_core_((CORE **)&req);

  OBJ *bad = create_http_request_container("127.0.0.1", 0, "GET", "/", NULL, 0);
  CHECK(bad && dispatch_http_request_container(bad, &resp) == HTTP_CLIENT_PARAM_ERROR);
  destroy_core_((CORE **)&bad);
  OBJ *junk = NULL;
  init_obj(&junk, "junk");
  CHECK(dispatch_http_request_container(junk, &resp) == HTTP_CLIENT_PARAM_ERROR);   /* leer */
  destroy_core_((CORE **)&junk);

  /* Response-Container */
  CHECK(create_http_response_container(NULL) == NULL);
  HTTP_RESPONSE fake = {
    .status = 201,
    .body = strdup("{\"k\": 1}"),
    .body_len = 8,
    .content_type = strdup("application/json")
  };
  OBJ *ro = create_http_response_container(&fake);
  js = ro ? obj_to_json_string(ro) : NULL;
  CHECK(js && contains(js, "\"status\": 201") && contains(js, "\"content_type\": \"application/json\"") &&
        contains(js, "\"body\": \"{"));
  free(js);
  destroy_core_((CORE **)&ro);
  free(fake.body);
  free(fake.content_type);
  HTTP_RESPONSE nulls = {.status = 200, .body = NULL, .body_len = 0, .content_type = NULL};
  ro = create_http_response_container(&nulls);
  CHECK(ro != NULL && ro->size == 3);
  destroy_core_((CORE **)&ro);

  /* GEN-Aktionen: ungueltige Parameter */
  char **(*sacts[])(GEN *) = {action_http_client_get,           action_http_client_post,
                              action_http_client_request,       action_http_client_server_info,
                              action_http_client_server_config, action_http_client_task};
  for (size_t i = 0; i < sizeof(sacts) / sizeof(sacts[0]); i++) {
    char **r = sacts[i](NULL);
    CHECK(r && *r && contains(*r, "invalid_parameters") && http_client_last_status(NULL) == 0);
    OBJ *noargs = mk_cmd("x", NULL);                                 /* kein args-Container */
    r = sacts[i]((GEN *)noargs);
    CHECK(r && *r && contains(*r, "invalid_parameters"));
    destroy_core_((CORE **)&noargs);
  }
  OBJ *c = mk_cmd("get", mk_args("sis", "", 80, "/"));                 /* leerer Host */
  CHECK(contains(*action_http_client_get((GEN *)c), "invalid_parameters"));
  destroy_core_((CORE **)&c);
  c = mk_cmd("get", mk_args("sis", "127.0.0.1", 70000, "/"));          /* Port ausser Bereich */
  CHECK(contains(*action_http_client_get((GEN *)c), "invalid_parameters"));
  destroy_core_((CORE **)&c);

  /* Kein globaler Zustand: Ergebnis liegt im jeweiligen GEN */
  {
    OBJ *g1 = mk_cmd("get", mk_args("sis", "127.0.0.1", 1, "/a"));   /* Netzwerkfehler */
    OBJ *g2 = mk_cmd("get", mk_args("sis", "", 80, "/b"));           /* ungueltig      */
    char **r1 = action_http_client_get((GEN *)g1);
    char **r2 = action_http_client_get((GEN *)g2);
    CHECK(r1 && r2 && r1 != r2 && contains(*r1, "request_failed") && contains(*r2, "invalid_parameters"));
    char **r1b = action_http_client_get((GEN *)g1);                  /* ersetzt den Slot von g1 */
    CHECK(r1b == r1 || contains(*r1b, "request_failed"));
    CHECK(contains(*r2, "invalid_parameters"));                       /* g2 unberuehrt */
    int *q1 = action_http_client_quit((GEN *)g1);
    int *q2 = action_http_client_quit((GEN *)g2);
    CHECK(q1 && q2 && q1 != q2 && *q1 == -3 && *q2 == HTTP_CLIENT_PARAM_ERROR);
    destroy_core_((CORE **)&g1);
    destroy_core_((CORE **)&g2);
    CHECK(*action_http_client_get(NULL) != NULL);                      /* konstanter Fehler-Slot */
  }

  /* GEN-Aktionen: Netzwerkfehler -> JSON-Fehlerobjekt mit Code */
  c = mk_cmd("get", mk_args("sis", "127.0.0.1", 1, "/server"));
  char **r = action_http_client_get((GEN *)c);
  CHECK(r && *r && contains(*r, "request_failed") && contains(*r, "\"code\": -3"));
  CHECK(http_client_last_status((GEN *)c) == 0);
  destroy_core_((CORE **)&c);
  c = mk_cmd("post", mk_args("siss", "nirgendwo.invalid.", 80, "/", "{}"));
  CHECK(contains(*action_http_client_post((GEN *)c), "request_failed"));
  destroy_core_((CORE **)&c);
  c = mk_cmd("req", mk_args("sisss", "127.0.0.1", 1, "GET", "/", ""));
  CHECK(contains(*action_http_client_request((GEN *)c), "\"code\": -3"));
  destroy_core_((CORE **)&c);

  /* int*-Aktionen */
  CHECK(*action_http_client_quit(NULL) == HTTP_CLIENT_PARAM_ERROR);
  CHECK(*action_http_client_wait(NULL) == HTTP_CLIENT_PARAM_ERROR);
  c = mk_cmd("quit", mk_args("si", "127.0.0.1", 1));
  CHECK(*action_http_client_quit((GEN *)c) == -3);
  destroy_core_((CORE **)&c);
  c = mk_cmd("wait", mk_args("sii", "127.0.0.1", 1, 200));
  CHECK(*action_http_client_wait((GEN *)c) == -1);
  destroy_core_((CORE **)&c);
}

/* Online-Teil: laeuft innerhalb von test_http_e2e gegen den echten Server */
static void check_container_actions_online(const char *host, int port) {
  OBJ *c = mk_cmd("info", mk_args("si", host, port));
  char **r = action_http_client_server_info((GEN *)c);
  CHECK(r && *r && contains(*r, "\"name_sock\"") && http_client_last_status((GEN *)c) == 200);
  destroy_core_((CORE **)&c);

  c = mk_cmd("get", mk_args("sis", host, port, "/gibt-es-nicht"));
  r = action_http_client_get((GEN *)c);
  CHECK(r && *r && http_client_last_status((GEN *)c) == 404);
  destroy_core_((CORE **)&c);

  c = mk_cmd("cfg", mk_args("sis", host, port, "{\"name_sock\":\"via-container\"}"));
  r = action_http_client_server_config((GEN *)c);
  CHECK(r && *r && contains(*r, "server_reconfigured") && http_client_last_status((GEN *)c) == 200);
  destroy_core_((CORE **)&c);

  c = mk_cmd("info", mk_args("si", host, port));
  CHECK(contains(*action_http_client_server_info((GEN *)c), "\"name_sock\": \"via-container\""));
  destroy_core_((CORE **)&c);

  c = mk_cmd("task", mk_args("sis", host, port, "{\"x\":7}"));
  r = action_http_client_task((GEN *)c);
  CHECK(r && *r && contains(*r, "\"x\": 7") && http_client_last_status((GEN *)c) == 200);
  destroy_core_((CORE **)&c);
  c = mk_cmd("task", mk_args("sis", host, port, "{\"x\":7,}"));
  r = action_http_client_task((GEN *)c);
  CHECK(r && *r && contains(*r, "json_parse_error") && http_client_last_status((GEN *)c) == 400);
  destroy_core_((CORE **)&c);

  c = mk_cmd("post", mk_args("siss", host, port, "/server/config", "{\"name_sock\":\"post-act\"}"));
  CHECK(contains(*action_http_client_post((GEN *)c), "server_reconfigured"));
  destroy_core_((CORE **)&c);

  c = mk_cmd("req", mk_args("sisss", host, port, "GET", "/server", ""));
  CHECK(contains(*action_http_client_request((GEN *)c), "\"name_sock\": \"post-act\""));
  destroy_core_((CORE **)&c);

  c = mk_cmd("wait", mk_args("sii", host, port, 3000));
  CHECK(*action_http_client_wait((GEN *)c) == 0);
  destroy_core_((CORE **)&c);

  /* Container-Roundtrip: Request-Container -> Server -> Response-Container */
  OBJ *req = create_http_request_container(host, port, "GET", "/server", NULL, 3000);
  HTTP_RESPONSE resp;
  CHECK(req && dispatch_http_request_container(req, &resp) == 0 && resp.status == 200);
  OBJ *ro = create_http_response_container(&resp);
  char *js = ro ? obj_to_json_string(ro) : NULL;
  CHECK(js && contains(js, "\"status\": 200") && contains(js, "post-act"));
  free(js);
  destroy_core_((CORE **)&ro);
  http_response_free(&resp);
  destroy_core_((CORE **)&req);
}

/***************************************************************************
 * 16) HTTP End-to-End: Client <-> geforkter Server
 **************************************************************************/
static void test_http_e2e(int port) {
  SECTION("http End-to-End: http_client <-> geforkter c2json-Server (alle Routen, God-Mode, Shutdown)");
  const char *host = "127.0.0.1";

  int pfd[2];
  CHECK(pipe(pfd) == 0);
  fflush(stdout);
  fflush(stderr);

  pid_t pid = fork();
  if (pid == 0) {
    close(pfd[0]);
    g_hook_fd = pfd[1];
    struct setup cfg = {.name_socket = "e2e-node", .ip_address = "127.0.0.1",
                        .port = (unsigned)port, .addressfamily = AF_INET};
    HTTP_SERV *s = NULL;
    init_http_server(cfg, &s);
    if (!s) _exit(2);
    c2json_policy_allow_symbol(http_server_policy(s), "http_test_hook");
    http_server_start_all(s);
    destroy_http_server(&s);
    fflush(stdout);
    exit(0);
  }
  CHECK(pid > 0);
  close(pfd[1]);
  fcntl(pfd[0], F_SETFL, O_NONBLOCK);

  CHECK(http_client_wait_for_server(host, port, 20000) == 0);

  HTTP_RESPONSE r;
  char needle[64];

  /* GET /server */
  CHECK(http_client_get_server(host, port, &r) == 0 && r.status == 200);
  snprintf(needle, sizeof(needle), "\"dport\": %d", port);
  CHECK(contains(r.body, "\"name_sock\": \"e2e-node\"") && contains(r.body, needle));
  CHECK(r.content_type && strcmp(r.content_type, "application/json") == 0);
  CHECK(r.body_len == strlen(r.body));
  http_response_free(&r);
  CHECK(r.body == NULL && r.content_type == NULL && r.status == 0);

  /* POST /server/config + Gegenprobe */
  CHECK(http_client_post_server_config(host, port, "{\"name_sock\":\"renamed-e2e\"}", &r) == 0 && r.status == 200);
  CHECK(contains(r.body, "server_reconfigured"));
  http_response_free(&r);
  CHECK(http_client_get_server(host, port, &r) == 0 && contains(r.body, "\"name_sock\": \"renamed-e2e\""));
  http_response_free(&r);
  CHECK(http_client_post_server_config(host, port, "{kaputt", &r) == 0 && r.status == 400);
  CHECK(contains(r.body, "invalid_c2json_payload"));
  http_response_free(&r);

  /* Generische Requests & Routing */
  CHECK(http_client_get(host, port, "/gibt-es-nicht", &r) == 0 && r.status == 404);
  http_response_free(&r);
  CHECK(http_client_post(host, port, "/server", "{}", &r) == 0 && r.status == 404);
  http_response_free(&r);
  CHECK(http_client_request("GET", host, port, "/server", NULL, 3000, &r) == 0 && r.status == 200);
  http_response_free(&r);

  /* POST /task */
  CHECK(http_client_post_task(host, port, "{\"a\":1,}", &r) == 0 && r.status == 400);
  CHECK(contains(r.body, "json_parse_error"));
  http_response_free(&r);
  CHECK(http_client_post_task(host, port, "{\"x\":42}", &r) == 0 && r.status == 200);
  CHECK(contains(r.body, "\"x\": 42"));
  http_response_free(&r);

  /* God-Mode: Hook laeuft im Server-Prozess und meldet sich ueber die Pipe */
  CHECK(http_client_post_task(host, port,
        "{\"cmd\":{\"@name\":\"http_test_hook\",\"args\":{\"a\":1}}}", &r) == 0 && r.status == 200);
  http_response_free(&r);
  char mark = 0;
  CHECK(read(pfd[0], &mark, 1) == 1 && mark == 'H');
  CHECK(read(pfd[0], &mark, 1) < 0);                   /* genau ein Aufruf */

  CHECK(http_client_post_task(host, port,
        "{\"cmd\":{\"@name\":\"gibt_es_nicht_xyz\",\"args\":{\"a\":1}}}", &r) == 0 && r.status == 403);
  CHECK(contains(r.body, "quarantine_rejected"));
  http_response_free(&r);
  CHECK(read(pfd[0], &mark, 1) < 0);                   /* abgelehnt -> kein Hook-Lauf */

  /* mittelgrosser Body (~2 KB) kommt vollstaendig an */
  {
    char big[2600];
    size_t off = (size_t)snprintf(big, sizeof(big), "{\"name_sock\":\"");
    for (int i = 0; i < 2000; i++) big[off++] = 'N';
    off += (size_t)snprintf(big + off, sizeof(big) - off, "\"}");
    CHECK(http_client_post_server_config(host, port, big, &r) == 0 && r.status == 200);
    http_response_free(&r);
    CHECK(http_client_get_server(host, port, &r) == 0 && contains(r.body, "NNNNNNNNNN"));
    CHECK(r.body_len > 2000);
    http_response_free(&r);
  }

  /* Ueberlanger Request (> Server-Puffer): Server muss danach weiterleben */
  {
    size_t n = 20000;
    char *huge = malloc(n + 64);
    size_t off = (size_t)sprintf(huge, "{\"name_sock\":\"");
    memset(huge + off, 'H', n);
    off += n;
    strcpy(huge + off, "\"}");
    int rc = http_client_post_server_config(host, port, huge, &r);
    if (rc == 0) http_response_free(&r);
    free(huge);
    CHECK(http_client_get_server(host, port, &r) == 0 && r.status == 200);   /* lebt noch */
    http_response_free(&r);
  }

  /* Legacy-API aus http.c */
  {
    char raw[8192];
    CHECK(http_post_task(host, port, "/server/config", "{\"name_sock\":\"legacy\"}", raw, sizeof(raw)) == 0);
    CHECK(contains(raw, "200 OK") && contains(raw, "server_reconfigured"));
    CHECK(http_post_task(NULL, port, "/x", "{}", raw, sizeof(raw)) == -1);
    CHECK(http_post_task("999.1.1.1", port, "/x", "{}", raw, sizeof(raw)) == -2);
    CHECK(http_post_task(host, 1, "/x", "{}", raw, sizeof(raw)) == -3);
  }

  /* Shutdown */
  check_container_actions_online(host, port);

  /* Shutdown ueber die GEN-Aktion (ruft intern http_client_quit) */
  OBJ *qcmd = mk_cmd("quit", mk_args("si", host, port));
  CHECK(*action_http_client_quit((GEN *)qcmd) == 0 && http_client_last_status((GEN *)qcmd) == 200);
  destroy_core_((CORE **)&qcmd);
  int status = 0;
  pid_t w = waitpid(pid, &status, 0);
  CHECK(w == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
    fprintf(stderr, "  [info] Server-Prozess: exited=%d status=%d signaled=%d sig=%d\n",
            WIFEXITED(status), WIFEXITED(status) ? WEXITSTATUS(status) : -1,
            WIFSIGNALED(status), WIFSIGNALED(status) ? WTERMSIG(status) : 0);
  }
  CHECK(http_client_get_server(host, port, &r) == -3);              /* Server ist weg */
  close(pfd[0]);
}

/***************************************************************************/
int main(void) {
  signal(SIGPIPE, SIG_IGN);
  setvbuf(stdout, NULL, _IOLBF, 0);

  int port = 20000 + (int)(getpid() % 20000);
  printf("=== C2JSON TEST-ALL-CASES (Ports %d/%d) ===\n", port, port + 1);

  test_llist();
  test_dllist();
  test_atoms();
  test_obj();
  test_getf_symlist();
  test_array();
  test_copies();
  test_json();
  test_casts();
  test_gen();
  test_registry();
  test_clist_scheduler();
  test_state_machine();
  test_http_inprocess(port + 1);
  test_http_client_errors();
  test_http_client_container();
  test_http_e2e(port);

  printf("\n=== ERGEBNIS: %d Pruefungen, %d fehlgeschlagen ===\n", g_checks, g_failed);
  return g_failed ? 1 : 0;
}
