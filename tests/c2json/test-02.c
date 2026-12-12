#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "c2json.h"
#include "atoms.h"

int main() {
    printf("=== C2JSON SYSTEM TEST ===\n\n");

    // 1. ROOT-OBJEKT INITIALISIEREN
    OBJ *root = NULL;
    init_obj(&root, "root_obj");

// 2. PRIMITIVE ATOME HINZUFÜGEN (String & Integer)
    ATOM *a_str = init_atom();
    char *str_val = strdup("System Engineer");
    // SOFORT REGISTRIEREN:
    register_in_sphere((CORE*)root, str_val);
    a_str->SETF_ATOM(a_str, ID_STR, "role", str_val);
    root->contain[TYP_OBJ].Method.Mobject->atom_next(root, root->tail, a_str);

    ATOM *a_int = init_atom();
    int *int_val = malloc(sizeof(int));
    *int_val = 42;
    // SOFORT REGISTRIEREN:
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
    
    // FIX 1: Richtige API nutzen, um komplexe Objekte sauber und verschachtelt einzuhängen
    root->contain[TYP_OBJ].Method.Mobject->obj_next(root, root->tail, child);
    root->tail->elmt->Lstr_id(&root->tail->elmt, "config");

    // 4. ARRAY HINZUFÜGEN
    ARY *my_ary = NULL;
    init_array(&my_ary, "test_array");

    ATOM *ary_el_1 = init_atom();
    int *val1 = malloc(sizeof(int)); *val1 = 100;
    register_in_sphere((CORE*)my_ary, val1); 
    ary_el_1->SETF_ATOM(ary_el_1, ID_INT, "@ary_el", val1);
    // FIX 2a: Das Atom tatsächlich in das Array einhängen
    atom_ins_next((OBJ*)my_ary, ((OBJ*)my_ary)->tail, ary_el_1);
    
    ATOM *ary_el_2 = init_atom();
    int *val2 = malloc(sizeof(int)); *val2 = 200;
    register_in_sphere((CORE*)my_ary, val2); 
    ary_el_2->SETF_ATOM(ary_el_2, ID_INT, "@ary_el", val2);
    // FIX 2b: Das Atom tatsächlich in das Array einhängen
    atom_ins_next((OBJ*)my_ary, ((OBJ*)my_ary)->tail, ary_el_2);

    // FIX 2c: Das Array in Root einhängen, damit destroy_core_ es automatisch findet und aufräumt
    root->contain[TYP_OBJ].Method.Mobject->array_next(root, root->tail, my_ary);
    root->tail->elmt->Lstr_id(&root->tail->elmt, "test_array");
    // 5. UPDATE-FUNKTION TESTEN
    // 5. UPDATE-FUNKTION TESTEN
    int *new_level = malloc(sizeof(int));
    register_in_sphere((CORE*)root, new_level); // Update auch registrieren!
    update_atom_value(root, "level", ID_INT, new_level);
    ATOM *search = root->head;
    while(search) {
        if(search->elmt->name_value && strcmp(search->elmt->name_value, "level") == 0) {
            *(int*)search->elmt->tail->data = 99; // Level Up
            break;
        }
        search = search->next;
    }

    // 6. JSON EXPORT
    printf("--- GENERIERTER JSON-STRING (Original) ---\n");
    char *json_str = obj_to_json_string(root);
    printf("%s\n\n", json_str);

    // 7. JSON PARSING
    printf("--- PARSER TEST ---\n");
    OBJ *parsed_obj = NULL;
    const char *parse_ptr = json_str;
    int parse_res = json_string_to_obj(&parse_ptr, &parsed_obj);
    
    if (parse_res == 0) {
        printf("Parsing erfolgreich!\n");
        char *json_str_2 = obj_to_json_string(parsed_obj);
        printf("Generiertes JSON aus dem geparsten Objekt:\n%s\n\n", json_str_2);
        free(json_str_2);
    } else {
        printf("Parsing fehlgeschlagen mit Fehlercode: %d\n\n", parse_res);
    }

    // 8. TEST: FLAT COPY
    printf("--- FLAT COPY TEST ---\n");
    OBJ *flat_copy = NULL;
    init_obj(&flat_copy,"@flat-copy");
    // Erstelle Flat Copy (Signatur entsprechend deinem Framework anpassen, falls abweichend)
    root->contain[TYP_CORE].Method.Mcore->create_flat_copy((CORE*)root,flat_copy);
    if (flat_copy) {
        printf("Flat Copy erfolgreich erstellt. (Container dupliziert, Payloads geteilt)\n\n");
    }

    // 9. TEST: DEEP COPY
    printf("--- DEEP COPY TEST ---\n");
    OBJ *deep_copy = NULL;
    init_obj(&deep_copy,"@deep-copy");
    // Erstelle Deep Copy
    root->contain[TYP_CORE].Method.Mcore->create_deep_copy(root, &deep_copy);

    root->contain[TYP_OBJ].Method.Mobject->obj_next(root, root->head,
                                                    deep_copy);
    delink_clone(root,deep_copy);
      if (deep_copy) {
        printf("Deep Copy erfolgreich erstellt.\n");
        char *json_str_deep = obj_to_json_string(deep_copy);
        printf("Generiertes JSON aus der Deep Copy:\n%s\n\n", json_str_deep);
        free(json_str_deep);
    }

    // 10. MEMORY CLEANUP (Garbage Collection über destroy_core_)
    printf("--- SPEICHER FREIGEBEN ---\n");
    
   
    printf("- Zerstöre Original Root (und restliche registrierte Kopien)...\n");
    root->contain[TYP_CORE].Method.Mcore->destroy_core((CORE**)&root);
    
    if (parsed_obj) {
        printf("- Zerstöre Parsed Object...\n");
        parsed_obj->contain[TYP_CORE].Method.Mcore->destroy_core((CORE**)&parsed_obj);
    }
    free(json_str);

    printf("Speicher sauber freigegeben. Programm beendet.\n");
    return 0;
}
