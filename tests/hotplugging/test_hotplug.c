#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "state_machine.h"
#include "hotplug.h"
#include "c2json.h"

int main(void) {
    printf("=== HOTPLUG & REGISTRY TEST ===\n\n");

    PluginRegistry *global_reg = init_registry();

    OBJ *root_obj = NULL;
    init_obj(&root_obj, "sensor_task");

    GEN *sensor_gen = NULL;
    init_obj((OBJ**)&sensor_gen, "sensor_cmd");

    // Signatur-Atom für die interne Validierung
    ATOM *sig_atom = init_atom();
    char *name_str = strdup("read_sensor");
    register_in_sphere((CORE*)root_obj, name_str);
    sig_atom->SETF_ATOM(sig_atom, ID_STR, "@name", name_str);
    sensor_gen->contain[TYP_OBJ].Method.Mobject->atom_next((OBJ*)sensor_gen, sensor_gen->tail, sig_atom);

    init_gen((OBJ**)&sensor_gen);

    // Konfiguration für die Hash-Registry setzen
    Cmethod *method = sensor_gen->member[TYP_GEN].Instance.Igen->gen_method;
    method->name_value  = strdup("read_sensor");
    method->lib_path    = strdup("plugin_sensor.so");
    method->plugin_name = strdup("mod_sensor");
    method->typ_return  = ID_INT;

    root_obj->contain[TYP_OBJ].Method.Mobject->obj_next(root_obj, root_obj->tail, (OBJ*)sensor_gen);

    c2json_policy *pol = c2json_policy_init("hotplug-test");
    if (c2json_policy_set_plugin_dir(pol, ".") != 0) {
        fprintf(stderr, "Konnte Plugin-Verzeichnis nicht setzen\n");
        return 1;
    }

    // State Machine mit der Registry als "local"-Pointer starten
    StateMachine *sm = NULL;
    init_state_machine(&sm, root_obj->head, 1, sizeof(ATOM*), global_reg);
    state_machine_set_policy(sm, pol);

    printf("[MAIN] Starte State Machine...\n");
    execute_state(&sm);
    
    printf("[MAIN] Gebe Plugin wieder frei (Test auf Double-Free & Nulling)...\n");
    release_plugin(global_reg, "mod_sensor");

    // Cleanup
    destroy_state_machine(&sm);
    root_obj->contain[TYP_CORE].Method.Mcore->destroy_core((CORE**)&root_obj);
    destroy_registry(&global_reg);
    c2json_policy_destroy(&pol);
    
    printf("=== TEST ERFOLGREICH BEENDET ===\n");
    return 0;
}
