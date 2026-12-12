
#ifndef C2JSON_B_STATE_MACHINE_H
#define C2JSON_B_STATE_MACHINE_H

#include "cllist.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../hotplugging/hotplug.h"
#include "../c2json/policy.h"
typedef struct state_machine StateMachine;

struct state_machine {
    void *container;
    int size_container;
    size_t container_elmt_size;

    CLIST *clist;
  jmp_buf *active_checkpoint; // Typisierter Zeiger auf den aktuellen Safe-Point
    void *local;
    const c2json_policy *policy;
};
int execute_state(StateMachine **machine);
int init_state_machine(StateMachine **machine, void *container,int size_container, size_t container_elmt_size, void *local);
void destroy_state_machine(StateMachine **machine);
void state_machine_set_policy(StateMachine *machine, const c2json_policy *policy);
int execute_sheduler(CLIST **clist);
int eval_ast_step(void *state_machine_inst);
void release_ast_plugins(PluginRegistry *registry, CORE *ast_root);
typedef struct {
    int (*execute_state)(void *state_machine_inst);
} ABSTRACT_STATE_INTERFACE;

typedef struct test_container TestContainer;


#endif // C2JSON_B_STATE_MACHINE_H


