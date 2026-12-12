#include "state_machine.h"
#include "../c2json/c2json.h" // Wichtig für ATOM, GEN und TYP-Makros
#include "../hotplugging/hotplug.h"
#include "../c2json/policy.h"
#include <stdlib.h>

extern int eval_ast_step(void *state_machine_inst);
int init_state_machine(StateMachine **machine, void *container, int size_container, size_t container_elmt_size, void *local) {
    if (machine == NULL || *machine != NULL || container == NULL || size_container < 0) return -1;

    StateMachine *ptr_machine = malloc(sizeof(StateMachine));
    if (ptr_machine == NULL) return -3;

    ptr_machine->clist = NULL;
    init_clist(&ptr_machine->clist);
    if (ptr_machine->clist == NULL) {
        free(ptr_machine);
        return -4;
    }

    // === HIER WIEDER EINGEHÄNGT: V-Table für eval_ast_step ===
    static const ABSTRACT_STATE_INTERFACE eval_vtable = { .execute_state = eval_ast_step };
    ptr_machine->clist->vtable = (void *)&eval_vtable;
    // =========================================================

    ptr_machine->container = container;
    ptr_machine->size_container = size_container;
    ptr_machine->container_elmt_size = container_elmt_size;
    ptr_machine->local = local;
    ptr_machine->policy = NULL;
    ptr_machine->active_checkpoint = NULL;

    CNODE *tail = NULL;
    for (int i = 0; i < size_container; i++) {
        if (ptr_machine->clist->base_list->tail) {
            tail = ptr_machine->clist->base_list->tail->data;
        }
        if (ptr_machine->clist->ins_next(&ptr_machine->clist, tail, NULL) < 0) {
            ptr_machine->clist->destroy_clist(&ptr_machine->clist);
            free(ptr_machine);
            return -5;
        }

        CNODE *node = ptr_machine->clist->base_list->tail->data;
        if (container_elmt_size > 0) {
            node->inst->data = malloc(container_elmt_size);
            if (node->inst->data == NULL) {
                ptr_machine->clist->destroy_clist(&ptr_machine->clist);
                free(ptr_machine);
                return -5;
            }
            node->inst->owns_data = 1;
            memcpy(node->inst->data, (char*)container + i * container_elmt_size, container_elmt_size);
        }
    }

    *machine = ptr_machine;
    return 0;
}

void destroy_state_machine(StateMachine **machine) {
    if (machine == NULL || *machine == NULL) return;
    if ((*machine)->clist != NULL) {
        (*machine)->clist->destroy_clist(&((*machine)->clist));
    }
    free(*machine);
    *machine = NULL;
}

void state_machine_set_policy(StateMachine *machine, const c2json_policy *policy) {
    if (!machine) return;
    machine->policy = policy;
}

int execute_sheduler(CLIST **clist) {
    if (clist == NULL || *clist == NULL) return -1;
    CLIST *ptr_clist = *clist;

    if (ptr_clist->base_list == NULL || ptr_clist->base_list->size == 0) {
        return 0; 
    }

    ABSTRACT_STATE_INTERFACE *vtable = (ABSTRACT_STATE_INTERFACE *)ptr_clist->vtable;
    if (vtable == NULL || vtable->execute_state == NULL) {
        return -2;
    }

    while (ptr_clist->base_list->size > 0) {
        DNODE *curr_dnode = ptr_clist->base_list->head;
        int executed_any = 0;

        while (curr_dnode != NULL) {
            CNODE *cnode = (CNODE *)curr_dnode->data;
            DNODE *next_node = curr_dnode->next; 

            if (cnode != NULL && cnode->inst != NULL && cnode->inst->data != NULL) {
                executed_any = 1;
                int status = vtable->execute_state(cnode->inst->data);
                if (status == 1) {
                    ptr_clist->remove_current_step(ptr_clist, cnode);
                }
            } else if (cnode != NULL) {
                ptr_clist->remove_current_step(ptr_clist, cnode);
            }
            curr_dnode = next_node;
        }
        if (!executed_any) {
            break;
        }
    }

    return 0;
}
int eval_ast_step(void *state_machine_inst) {
    StateMachine *machine = (StateMachine *)state_machine_inst;
    if (machine == NULL || machine->container == NULL) return 1;

    // Die globale Hash-Tabelle aus dem Kontext holen
    PluginRegistry *registry = (PluginRegistry *)machine->local;

    ATOM *current_atom = (ATOM *)machine->container;
    if (current_atom == NULL) return 1;

    if ((current_atom->type_data == 2 || current_atom->type_data == 3 || current_atom->type_data == 4)
        && current_atom->elmt != NULL && current_atom->elmt->head != NULL) {
        CORE *child_core = (CORE *)current_atom->elmt->head->data;

        if (child_core != NULL && child_core->typ == TYP_GEN) {
            GEN *executable_gen = (GEN *)child_core;
            Cmethod *method = executable_gen->member[TYP_GEN].Instance.Igen ?
                              executable_gen->member[TYP_GEN].Instance.Igen->gen_method : NULL;

            if (method != NULL && method->name_value != NULL) {
                // Falls noch nicht gebunden, aus Registry anfordern
                if (method->func == NULL && registry != NULL && method->plugin_name != NULL) {
                    // SICHERHEITS-POLICY: auch hier nur geprueftes Plugin aus dem Plugin-Verzeichnis
                    const c2json_policy *policy = c2json_gen_get_policy(executable_gen);
                    if (!policy) policy = machine->policy;
                    char *safe_lib = NULL;
                    int allowed = 1;
                    if (!c2json_policy_is_unrestricted(policy)) {
                        safe_lib = method->lib_path ? c2json_policy_resolve_lib(policy, method->lib_path) : NULL;
                        allowed = safe_lib != NULL && c2json_policy_check_symbol(policy, method->name_value, 1);
                    }
                    if (allowed &&
                        request_plugin(registry, method->plugin_name,
                                       safe_lib ? safe_lib : method->lib_path) != NULL) {
                        void *func_ptr = get_plugin_symbol(registry, method->plugin_name, method->name_value);
                        if (func_ptr != NULL) {
                            method->func = (GENFUNC*)func_ptr;
                        } else {
                            // Symbol nicht gefunden -> Refcount sofort wieder abbauen
                            release_plugin(registry, method->plugin_name);
                        }
                    }
                    free(safe_lib);
                }
                
                if (method->func != NULL && executable_gen->contain[TYP_GEN].Method.Mgen != NULL) {
                    // 3. Ausführen
                    int ret = executable_gen->contain[TYP_GEN].Method.Mgen->run_gen(executable_gen, method->name_value);

                    // Rollback bei Fehler (setjmp/longjmp)
                    if (ret != 0) {
                        printf("\n[EVAL AST] Fehler %d in '%s'. Rollback...\n", ret, method->name_value);
                        if (machine->active_checkpoint != NULL) {
                            longjmp(*machine->active_checkpoint, ret);
                        } else {
                            return 1;
                        }
                    }
                }
            }
        }
    }
    machine->container = (void *)current_atom->next;
    return (machine->container == NULL) ? 1 : 0; 
}
// =========================================================================
// DER SUPERVISOR (FÄNGT RUN_GEN FEHLER VIA SETJMP AB)
// =========================================================================
int execute_state(StateMachine **machine) {
    if (machine == NULL || *machine == NULL) return -1;
    StateMachine *sm = *machine;

    if (sm->clist == NULL || sm->clist->base_list == NULL || sm->clist->base_list->size == 0) {
        return 0;
    }

    CLIST *clist = sm->clist;
    ABSTRACT_STATE_INTERFACE *vtable = (ABSTRACT_STATE_INTERFACE *)clist->vtable;
    if (vtable == NULL || vtable->execute_state == NULL) return -2;

    CNODE * volatile current_step = (CNODE *)clist->base_list->head->data;
    
    // Ausgangs-AST-Wurzel sichern für den Rollback
    void * volatile initial_ast_root = sm->container;

    while (clist->base_list->size > 0 && current_step != NULL) {

        // 1. Vorgänger im zirkulären Ring ermitteln
        CNODE * volatile prev_node = clist->prev_step(clist, current_step);
        if (prev_node == NULL || prev_node->inst == NULL) break;

        // 2. Safe-Point im instanzeigenen Checkpoint des Vorgängers aktivieren
        sm->active_checkpoint = &prev_node->inst->checkpoint;
        int status = setjmp(prev_node->inst->checkpoint);

        if (status != 0) {
            // HIER LANDEN WIR DIREKT AUS DEM RUN_GEN-FEHLER:
            printf("\n>>> [SUPERVISOR ROLLBACK] Ausfall mit Status %d abgefangen! <<<\n", status);
            printf(">>> Rollback auf Schritt %d, setze AST zurück...\n\n", prev_node->inst->progress);

            current_step = prev_node;
            sm->active_checkpoint = &prev_node->inst->checkpoint;
            sm->container = initial_ast_root; // AST wird vom sicheren Safe-Point wiederholt
            continue;
        }

        // 3. Worker (eval_ast_step) über die V-Table aufrufen
        int res = vtable->execute_state(sm);

        if (res == 1) { // 1 = STATE_DONE (Alle Atome des Knotens erledigt)
            CNODE *next_node = clist->next_step(clist, current_step);
            clist->remove_current_step(clist, current_step);

            if (clist->base_list->size == 0) {
                break;
            }
            current_step = next_node;
            continue;
        }

        current_step = clist->next_step(clist, current_step);
    }

    sm->active_checkpoint = NULL;
    return 0;
}

void release_ast_plugins(PluginRegistry *registry, CORE *ast_root) {
    if (!registry || !ast_root) return;
    
    ATOM *curr = ast_root->head;
    while (curr != NULL) {
        if (curr->type_data == 2 || curr->type_data == 3 || curr->type_data == 4) {
            if (curr->elmt && curr->elmt->head) {
                CORE *child = (CORE*)curr->elmt->head->data;
                if (child != NULL && child->typ == TYP_GEN) {
                    GEN *gen = (GEN*)child;
                    Cmethod *method = gen->member[TYP_GEN].Instance.Igen ?
                                      gen->member[TYP_GEN].Instance.Igen->gen_method : NULL;
                    if (method && method->plugin_name) {
                        release_plugin(registry, method->plugin_name);
                    }
                } else if (child != NULL) {
                    // Rekursion für verschachtelte ASTs
                    release_ast_plugins(registry, child);
                }
            }
        }
        curr = curr->next;
    }
}
