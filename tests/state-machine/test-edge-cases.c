#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "cllist.h"
#include "state_machine.h"

int main(void) {
  printf("=== STATE-MACHINE EDGE-CASE TEST SUITE ===\n");

  /* 1. Uninitialisierte vtable in CLIST -> muss sauber -2 liefern, kein Crash/Endlosschleife */
  CLIST *cl = NULL;
  init_clist(&cl);
  assert(cl != NULL);
  assert(cl->vtable == NULL);
  assert(cl->current_active_checkpoint == NULL);

  int dummy = 42;
  assert(cl->ins_next(&cl, NULL, &dummy) == 1);
  assert(execute_sheduler(&cl) == -2);

  /* 2. vtable mit NULL execute_state -> muss sauber -2 liefern */
  ABSTRACT_STATE_INTERFACE empty_vt = { .execute_state = NULL };
  cl->vtable = &empty_vt;
  assert(execute_sheduler(&cl) == -2);

  /* 3. Sauberes Aufraeumen */
  cl->destroy_clist(&cl);
  assert(cl == NULL);

  /* 4. Leere CLIST ohne Nodes */
  init_clist(&cl);
  assert(cl != NULL);
  cl->destroy_clist(&cl);
  assert(cl == NULL);

  printf("=== ALLE STATE-MACHINE EDGE-CASE TESTS BESTANDEN ===\n");
  return 0;
}
