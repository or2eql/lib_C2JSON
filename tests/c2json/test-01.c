#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "c2json.h"
#include "atoms.h"

// Einfügen der GC-Check-Funktion für tiefes Debugging
void check_garbage_collector(CORE *core) {
    if (!core) {
        printf("[GC-CHECK] Core is NULL.\n");
        return;
    }
    
    CORE_INSTANCE *inst = core->member[TYP_CORE].Instance.Icore;
    if (!inst) {
        printf("[GC-CHECK] Core Instance is NULL.\n");
        return;
    }
    
    if (!inst->sphere) {
        printf("[GC-CHECK] Sphere is EMPTY (No active Garbage Collector tickets).\n");
        return;
    }
    
    printf("==========================================\n");
    printf("[GC-CHECK] Active Garbage Collector Sphere\n");
    printf("==========================================\n");
    
    int ticket_count = 0;
    ATOM *curr = inst->sphere->head;
    
    while (curr != NULL) {
        ticket_count++;
        printf(" Ticket #%d:\n", ticket_count);
        
        if (!curr->elmt || !curr->elmt->head || !curr->elmt->tail) {
            printf("   [!] INVALID TICKET: Missing list nodes!\n");
            curr = curr->next;
            continue;
        }
        
        int token = *(int*)curr->elmt->head->data;
        void *payload_ptr = curr->elmt->tail->data;
        char *name = curr->elmt->name_value ? curr->elmt->name_value : "UNKNOWN";
        
        printf("   - Label : %s\n", name);
        printf("   - Token : %d ", token);
        
        switch (token) {
            case ID_STR:
                printf("(STRING)\n");
                printf("   - Value : \"%s\"\n", (char*)payload_ptr);
                break;
            case ID_INT:
                printf("(INTEGER)\n");
                printf("   - Value : %d\n", *(int*)payload_ptr);
                break;
            case ID_FLT:
                printf("(FLOAT)\n");
                printf("   - Value : %f\n", *(float*)payload_ptr);
                break;
            case ID_GEN:
                printf("(GENERIC POINTER)\n");
                printf("   - Value : %p\n", payload_ptr);
                break;
            default:
                printf("(UNKNOWN TOKEN)\n");
                break;
        }
        printf("   - Addr  : %p\n\n", payload_ptr);
        
        curr = curr->next;
    }
    
    printf("------------------------------------------\n");
    printf("[GC-CHECK] Total Tickets: %d\n", ticket_count);
    printf("==========================================\n\n");
}

int main() {
    printf("=== C2JSON SYSTEM TEST MIT DEEP COPY & GC ===\n\n");

    // 1. ROOT-OBJEKT INITIALISIEREN
    OBJ *root = NULL;
    init_obj(&root, "root_obj");

    // 2. PRIMITIVE ATOME HINZUFÜGEN (String & Integer)
    ATOM *a_str = init_atom();
    char *str_val = strdup("System Engineer");
    register_in_sphere((CORE*)root, str_val);
    a_str->SETF_ATOM(a_str, ID_STR, "role", str_val);
    root->contain[TYP_OBJ].Method.Mobject->atom_next(root, root->tail, a_str);

    ATOM *a_int = init_atom();
    int *int_val = malloc(sizeof(int));
    *int_val = 42;
    register_in_sphere((CORE*)root, int_val);
    a_int->SETF_ATOM(a_int, ID_INT, "level", int_val);
    root->contain[TYP_OBJ].Method.Mobject->atom_next(root, root->tail, a_int);

    // 3. VERSCHACHTELTES OBJEKT HINZUFÜGEN
    OBJ *child = NULL;
    init_obj(&child, "child_obj");
    
    ATOM *a_child_str = init_atom();
    char *status_val = strdup("active");
    register_in_sphere((CORE*)child, status_val);
    a_child_str->SETF_ATOM(a_child_str, ID_STR, "status", status_val);
    child->contain[TYP_OBJ].Method.Mobject->atom_next(child, child->tail, a_child_str);
    
    // Child-Objekt sauber über die API einhängen! (WICHTIG für Typ 2 Erkennung)
    root->contain[TYP_OBJ].Method.Mobject->obj_next(root, root->tail, child);
    root->tail->elmt->Lstr_id(&root->tail->elmt, "config");

    // 4. ARRAY HINZUFÜGEN
    ARY *my_ary = NULL;
    init_array(&my_ary, "test_array");

    ATOM *ary_el_1 = init_atom();
    int *val1 = malloc(sizeof(int)); *val1 = 100;
    register_in_sphere((CORE*)my_ary, val1);
    ary_el_1->SETF_ATOM(ary_el_1, ID_INT, "@ary_el", val1);
    
    ATOM *ary_el_2 = init_atom();
    int *val2 = malloc(sizeof(int)); *val2 = 200;
    register_in_sphere((CORE*)my_ary, val2);
    ary_el_2->SETF_ATOM(ary_el_2, ID_INT, "@ary_el", val2);

    atom_ins_next((OBJ*)my_ary, ((OBJ*)my_ary)->tail, ary_el_1);
    atom_ins_next((OBJ*)my_ary, ((OBJ*)my_ary)->tail, ary_el_2);

    // Array sauber über die API einhängen! (WICHTIG für Typ 3 Erkennung)
    root->contain[TYP_OBJ].Method.Mobject->array_next(root, root->tail, my_ary);
    root->tail->elmt->Lstr_id(&root->tail->elmt, "numbers");

    // 5. UPDATE-FUNKTION TESTEN
    update_atom_value(root, "level", ID_INT, malloc(sizeof(int))); 
    ATOM *search = root->head;
    while(search) {
        if(search->elmt->name_value && strcmp(search->elmt->name_value, "level") == 0) {
            *(int*)search->elmt->tail->data = 99; // Level Up
            break;
        }
        search = search->next;
    }

    printf("--- GENERIERTER JSON-STRING (Original) ---\n");
    char *json_str = obj_to_json_string(root);
    printf("%s\n\n", json_str);

    // ==========================================================
    // 6. DEEP COPY TEST & GARBAGE COLLECTOR CHECK
    // ==========================================================
    printf("--- ERSTELLE DEEP COPY 1 ---\n");
    OBJ *deep_copy_1 = NULL;
    init_obj(&deep_copy_1, "@deep-copy"); // Muss zwingend so heißen für die Registry
    root->contain[TYP_CORE].Method.Mcore->create_deep_copy(root, &deep_copy_1);
    
    printf("--- ERSTELLE DEEP COPY 2 (Von der ersten Kopie!) ---\n");
    OBJ *deep_copy_2 = NULL;
    init_obj(&deep_copy_2, "@deep-copy");
    root->contain[TYP_CORE].Method.Mcore->create_deep_copy(deep_copy_1, &deep_copy_2);

    // JSON von Kopie 2 ausgeben, um zu sehen ob alle Daten da sind
    printf("--- GENERIERTER JSON-STRING (Deep Copy 2) ---\n");
    char *json_str_copy = obj_to_json_string(deep_copy_2);
    printf("%s\n\n", json_str_copy);
    free(json_str_copy);

    // MATRIX-CHECK: Wir schauen in die Garbage Collector Spheres!
    printf(">>> GARBAGE COLLECTOR CHECK: DEEP COPY 1 <<\n");
    check_garbage_collector((CORE*)deep_copy_1);

    printf(">>> GARBAGE COLLECTOR CHECK: DEEP COPY 2 <<\n");
    check_garbage_collector((CORE*)deep_copy_2);
    // ==========================================================


    // 7. MEMORY CLEANUP (Das muss jetzt ALLES rückstandsfrei abräumen)
    printf("--- SPEICHER FREIGEBEN ---\n");
    // Ein einziger destroy_core_ Aufruf auf Root muss auch die Deep Copies killen!
    root->contain[TYP_CORE].Method.Mcore->destroy_core(&root);
    free(json_str);

    printf("Speicher sauber freigegeben. Programm beendet.\n");
    return 0;
}
