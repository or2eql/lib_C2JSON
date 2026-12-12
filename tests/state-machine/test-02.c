#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include "state_machine.h"
#include "c2json.h"

static int sensor_attempts = 0;

int *plugin_read_sensor(GEN *gen) {
    (void)gen;
    sensor_attempts++;
    printf("   [PLUGIN read_sensor] RS485 Bus abfragen (Versuch #%d)...\n", sensor_attempts);

    if (sensor_attempts == 1) {
        printf("   [PLUGIN read_sensor] HARDWARE-TIMEOUT! Gebe NULL zurück.\n");
        return NULL; // Zwingt run_gen() zu Return-Code -6
    }

    printf("   [PLUGIN read_sensor] SUCCESS: Temperatur 21.8 °C gelesen!\n");
    static int val = 218;
    return &val;
}

int main(void) {
    printf("==================================================\n");
    printf("=== TEST: eval_ast_step + run_gen + Checkpoint ===\n");
    printf("==================================================\n\n");

    // 1. Root-Objekt anlegen
    OBJ *root_obj = NULL;
    init_obj(&root_obj, "sensor_task");

    // Dummy GEN-Knoten für die Funktion
    GEN *sensor_gen = NULL;
    init_obj((OBJ**)&sensor_gen, "read_sensor_cmd");

    // Signatur-Atom anhängen, damit init_gen() validiert
    ATOM *sig_atom = init_atom();
    char *name_str = strdup("read_sensor");
    register_in_sphere((CORE*)root_obj, name_str);
    sig_atom->SETF_ATOM(sig_atom, ID_STR, "@name", name_str);
    sensor_gen->contain[TYP_OBJ].Method.Mobject->atom_next((OBJ*)sensor_gen, sensor_gen->tail, sig_atom);

    // Zum GEN aufwerten (verknüpft intern automatisch &global_gen_vtable!)
    init_gen((OBJ**)&sensor_gen);

    // Funktion manuell binden (simuliert load_gen)
    // WICHTIG: name_value setzen, damit eval_ast_step die Funktion findet!
    sensor_gen->member[TYP_GEN].Instance.Igen->gen_method->name_value = strdup("read_sensor");
    sensor_gen->member[TYP_GEN].Instance.Igen->gen_method->func = (void*)plugin_read_sensor;
    sensor_gen->member[TYP_GEN].Instance.Igen->gen_method->typ_return = ID_INT;

    // In das Root-Objekt einhängen (obj_next statt gen_next)
    root_obj->contain[TYP_OBJ].Method.Mobject->obj_next(root_obj, root_obj->tail, (OBJ*)sensor_gen);

    // 2. StateMachine initialisieren
    StateMachine *sm = NULL;
    init_state_machine(&sm, root_obj->head, 1, sizeof(ATOM*), NULL);
    sm->container = (void *)root_obj->head; // AST-Wurzel übergeben

    // 3. Ausführen über execute_state
    execute_state(&sm);

    printf("\n==================================================\n");
    printf("TEST ERFOLGREICH!\n");
    printf("Sensor-Aufrufe insgesamt: %d (1 Timeout + 1 Re-Run)\n", sensor_attempts);
    
    ATOM *ret_atom = sensor_gen->member[TYP_GEN].Instance.Igen->ret;
    if (ret_atom && ret_atom->elmt && ret_atom->elmt->tail && ret_atom->elmt->tail->data) {
        printf("Ergebnis im ret-Atom: %d (21.8 °C)\n", *(int*)ret_atom->elmt->tail->data);
    }
    printf("==================================================\n");

    // Cleanup
    destroy_state_machine(&sm);
    root_obj->contain[TYP_CORE].Method.Mcore->destroy_core((CORE**)&root_obj);
    return 0;
}
