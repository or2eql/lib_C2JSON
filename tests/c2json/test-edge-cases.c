#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "atoms.h"
#include "c2json.h"

static void test_setf_array_type_overwrite(void) {
  printf("[1] setf_array: ueberschreiben kurzer ID_STR mit %%i / %%f & Format-Edge-Cases...\n");
  ARY *ary = NULL;
  assert(init_array(&ary, "edge_ary") == 0);

  ATOM *tpl = init_atom();
  char *short_s = strdup("a"); /* nur 2 Bytes! */
  register_in_sphere((CORE *)ary, short_s);
  assert(tpl->SETF_ATOM(tpl, ID_STR, "item", short_s) == 0);

  assert(def_arrayATOM(&ary, 2, tpl) == 0);
  tpl->REM_ATOM(&tpl);

  /* Vorher: Heap-Buffer-Overflow beim Schreiben von int/float in 2-Byte-String */
  assert(setf_array(ary, "S%i%f", 123456, 3.25) == 0);

  int got_i = 0;
  float got_f = 0.0f;
  assert(getf_obj((OBJ *)ary, "S%i%f", &got_i, &got_f) == 0);
  assert(got_i == 123456);
  assert(fabsf(got_f - 3.25f) < 1e-5f);

  /* Malformed Format-Strings: trailing 'S', trailing '%', fehlendes 'S' */
  assert(setf_array(ary, "S") == 0);
  assert(setf_array(ary, "S%") == -3);
  assert(setf_array(ary, "%i", 42) == -3);
  assert(getf_obj((OBJ *)ary, "S") == 0);
  assert(getf_obj((OBJ *)ary, "S%") == -6);
  assert(getf_obj((OBJ *)ary, "%i", &got_i) == -5);

  assert(destroy_core_((CORE **)&ary) == 0);
  assert(ary == NULL);
}

static void test_def_array_obj_and_ary_ownership(void) {
  printf("[2] def_arrayOBJ & def_arrayARY: Eigentumsuebergabe ohne Double-Free...\n");
  OBJ *tpl_obj = NULL;
  assert(init_obj(&tpl_obj, "tpl_obj") == 0);
  ATOM *a = init_atom();
  int *v = malloc(sizeof(int));
  *v = 7;
  assert(register_in_sphere((CORE *)tpl_obj, v) == 0);
  assert(a->SETF_ATOM(a, ID_INT, "x", v) == 0);
  assert(atom_ins_next(tpl_obj, tpl_obj->tail, a) > 0);

  ARY *ary_of_obj = NULL;
  assert(init_array(&ary_of_obj, "ary_obj") == 0);
  assert(def_arrayOBJ(&ary_of_obj, 3, tpl_obj) == 0);

  /* Vorher: Double-Free wenn zuerst tpl_obj und danach ary_of_obj zerstoert wurde */
  assert(destroy_core_((CORE **)&tpl_obj) == 0);
  assert(destroy_core_((CORE **)&ary_of_obj) == 0);

  /* Dasselbe fuer def_arrayARY */
  ARY *tpl_ary = NULL;
  assert(init_array(&tpl_ary, "tpl_ary") == 0);
  ATOM *a2 = init_atom();
  char *s2 = strdup("hi");
  assert(register_in_sphere((CORE *)tpl_ary, s2) == 0);
  assert(a2->SETF_ATOM(a2, ID_STR, "y", s2) == 0);
  assert(def_arrayATOM(&tpl_ary, 2, a2) == 0);
  a2->REM_ATOM(&a2);

  ARY *ary_of_ary = NULL;
  assert(init_array(&ary_of_ary, "ary_ary") == 0);
  assert(def_arrayARY(&ary_of_ary, 2, tpl_ary) == 0);

  assert(destroy_core_((CORE **)&tpl_ary) == 0);
  assert(destroy_core_((CORE **)&ary_of_ary) == 0);
}

static void test_get_index_bounds(void) {
  printf("[3] get_index: Grenzenpruefung gegen pos_capacity...\n");
  ARY *ary = NULL;
  assert(init_array(&ary, "bounds_ary") == 0);

  ATOM *tpl = init_atom();
  int *v = malloc(sizeof(int));
  *v = 10;
  assert(register_in_sphere((CORE *)ary, v) == 0);
  assert(tpl->SETF_ATOM(tpl, ID_INT, "e", v) == 0);
  assert(def_arrayATOM(&ary, 2, tpl) == 0);
  tpl->REM_ATOM(&tpl);

  /* Zusaetzliches Atom manuell anhaengen -> ary->size = 3, aber pos_capacity = 2 */
  ATOM *extra = init_atom();
  int *v3 = malloc(sizeof(int));
  *v3 = 30;
  assert(register_in_sphere((CORE *)ary, v3) == 0);
  assert(extra->SETF_ATOM(extra, ID_INT, "e3", v3) == 0);
  assert(atom_ins_next((OBJ *)ary, ((OBJ *)ary)->tail, extra) > 0);

  assert(get_index(ary, 0) != NULL);
  assert(get_index(ary, 1) != NULL);
  assert(get_index(ary, 2) == NULL); /* Vorher: Heap-Buffer-Overread! */
  assert(get_index(ary, -1) == NULL);

  assert(destroy_core_((CORE **)&ary) == 0);
}

static void test_deep_copy_nested_reserved_id(void) {
  printf("[4] deep_copy: Verschachteltes Kind mit @deep-copy / NULL str_ID...\n");
  OBJ *root = NULL;
  assert(init_obj(&root, "root") == 0);

  OBJ *child1 = NULL;
  assert(init_obj(&child1, "@deep-copy") == 0);
  ATOM *c1a = init_atom();
  char *c1s = strdup("nested_val");
  assert(register_in_sphere((CORE *)child1, c1s) == 0);
  assert(c1a->SETF_ATOM(c1a, ID_STR, "k", c1s) == 0);
  assert(atom_ins_next(child1, child1->tail, c1a) > 0);
  assert(obj_ins_obj_next(root, root->tail, child1) != NULL);
  root->tail->elmt->Lstr_id(&root->tail->elmt, "c1");

  OBJ *child2 = NULL;
  assert(init_obj(&child2, "tmp_id") == 0);
  free(child2->str_ID);
  child2->str_ID = NULL;
  assert(obj_ins_obj_next(root, root->tail, child2) != NULL);
  root->tail->elmt->Lstr_id(&root->tail->elmt, "c2");

  /* Fall A: Registrierte Deep Copy ("@deep-copy") -> wird mit root abgeraeumt */
  CORE *reg_clone = NULL;
  assert(init_obj(&reg_clone, "@deep-copy") == 0);
  create_deep_copy((CORE *)root, &reg_clone);
  assert(reg_clone != NULL);

  /* Fall B: Unregistrierte Deep Copy (NULL) -> Aufrufer raeumt sie selbst auf */
  CORE *free_clone = NULL;
  create_deep_copy((CORE *)root, &free_clone);
  assert(free_clone != NULL);
  assert(destroy_core_(&free_clone) == 0);

  /* Zerstoeren von root zerstoert automatisch reg_clone ohne Double-Free der Kinder */
  assert(destroy_core_((CORE **)&root) == 0);
}

static void test_upcast_preserves_existing_elements(void) {
  printf("[5] downcast_core_ + upcast_core_: Existierende Elemente bleiben erhalten...\n");
  OBJ *obj = NULL;
  assert(init_obj(&obj, "preserve_obj") == 0);

  ATOM *a = init_atom();
  int *v = malloc(sizeof(int));
  *v = 55;
  assert(register_in_sphere((CORE *)obj, v) == 0);
  assert(a->SETF_ATOM(a, ID_INT, "keep", v) == 0);
  assert(atom_ins_next(obj, obj->tail, a) > 0);

  assert(downcast_core_(obj, TYP_OBJ) == (CORE *)obj);
  assert(upcast_core_((CORE **)&obj, TYP_ARY, "now_ary") == 0);
  assert(obj->size == 1);
  assert(obj->head != NULL);

  assert(destroy_core_((CORE **)&obj) == 0);
}

static void test_json_parser_strictness_and_roundtrip(void) {
  printf("[6] JSON-Parser: Strenge RFC-8259-Pruefung & Roundtrip...\n");
  const char *invalid_cases[] = {
      "{\"n\": -}",
      "{\"n\": --1}",
      "{\"n\": 01}",
      "{\"n\": 1.}",
      "{\"n\": 1.2.3}",
      "{\"n\": 1e}",
      "{\"n\": 1e+}",
      "{\"a\": 1,}",
      "[1, 2,]",
      "{\"a\": \"unterminated",
      "{\"a\": 1",
      "[1, 2",
      "{\"a\" 1}",
      "not_json"
  };

  size_t count = sizeof(invalid_cases) / sizeof(invalid_cases[0]);
  for (size_t i = 0; i < count; i++) {
    OBJ *obj = NULL;
    const char *p = invalid_cases[i];
    int rc = json_string_to_obj(&p, &obj);
    assert(rc != 0);
    if (obj != NULL) {
      destroy_core_((CORE **)&obj);
    }
  }

  /* Gueltige Edge-Cases: Escapes, Scientific Notation, leere Container */
  const char *valid_json =
      "{\"msg\":\"he\\\"llo\\nworld\\\\!\",\"sci\":1.5e2,\"neg\":-0.5,\"zero\":0,\"empty_obj\":{},\"empty_ary\":[]}";
  OBJ *parsed = NULL;
  const char *vp = valid_json;
  assert(json_string_to_obj(&vp, &parsed) == 0);
  assert(parsed != NULL);

  char *dumped = obj_to_json_string(parsed);
  assert(dumped != NULL);

  OBJ *reparsed = NULL;
  const char *rp = dumped;
  assert(json_string_to_obj(&rp, &reparsed) == 0);
  assert(reparsed != NULL);

  char *dumped2 = obj_to_json_string(reparsed);
  assert(dumped2 != NULL);
  assert(strcmp(dumped, dumped2) == 0);

  free(dumped);
  free(dumped2);
  assert(destroy_core_((CORE **)&parsed) == 0);
  assert(destroy_core_((CORE **)&reparsed) == 0);
}

int main(void) {
  printf("=== C2JSON EDGE-CASE TEST SUITE ===\n");
  test_setf_array_type_overwrite();
  test_def_array_obj_and_ary_ownership();
  test_get_index_bounds();
  test_deep_copy_nested_reserved_id();
  test_upcast_preserves_existing_elements();
  test_json_parser_strictness_and_roundtrip();
  printf("=== ALLE C2JSON EDGE-CASE TESTS BESTANDEN ===\n");
  return 0;
}
