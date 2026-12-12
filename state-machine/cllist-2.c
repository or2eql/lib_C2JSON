#include "../state-machine/cllist.h"
#include <stdlib.h>
//#include "http_sheduler-2.h"

void init_clist(CLIST **clist) {
    if (clist == NULL || *clist != NULL) {
        return; // Bereits initialisiert oder ungültiger Pointer
    }

    // 1. Speicher für die CLIST allokieren (calloc nullt vtable & checkpoint)
    CLIST *new_clist = calloc(1, sizeof(CLIST));
    if (new_clist == NULL) return;

    // 2. Die zugrundeliegende DLIST initialisieren
    new_clist->base_list = NULL;
    if (init_dlist(&(new_clist->base_list)) != 0) {
        free(new_clist);
        return;
    }

    // 3. Methoden-Mapping (Funktionszeiger zuweisen)
    new_clist->ins_next = cdl_ins_next;
    new_clist->ins_prev = cdl_ins_prev;
    new_clist->next_step = next_step;
    new_clist->prev_step = prev_step;
    new_clist->remove_current_step = remove_current_step;
    new_clist->destroy_clist = destroy_clist;

    *clist = new_clist;
}


// Hilfsfunktion: Aktualisiert das 'progress'-Attribut zirkulär
static int update_progress(CLIST *clist) {
    if (clist == NULL || clist->base_list == NULL || clist->base_list->head == NULL) {
        return 0;
    }
    
    DNODE *ptr = clist->base_list->head;
    int i = 1;
    
    do {
        CNODE *current_cnode = (CNODE*)ptr->data;
        if (current_cnode != NULL && current_cnode->inst != NULL) {
            current_cnode->inst->progress = i++;
        }
        ptr = ptr->next;
    } while (ptr != NULL); // Da DLIST nicht echt zirkulär ist, laufen wir bis NULL
    
    return i - 1;
}

int cdl_ins_next(CLIST **clist, CNODE *cnode, void *data) {
    if (clist == NULL || *clist == NULL) return -1;
    CLIST *ptr_clist = *clist;

    if (ptr_clist->base_list == NULL) return -2;
    if (ptr_clist->base_list->size > 0 && (cnode == NULL || cnode->base_node == NULL)) return -2;

    CNODE *new_elmt = calloc(1, sizeof(CNODE));
    if (new_elmt == NULL) return -3;
    new_elmt->inst = calloc(1, sizeof(struct inst_cnode));
    if (new_elmt->inst == NULL) { free(new_elmt); return -5; }

    new_elmt->inst->data = data;
    new_elmt->inst->owns_data = 0;
    new_elmt->inst->progress = 0;

    int was_empty = (ptr_clist->base_list->size == 0);
    DNODE *target_node = (cnode != NULL) ? cnode->base_node : NULL;
    int pass = ptr_clist->base_list->ins_next(&(ptr_clist->base_list), target_node, (void*)new_elmt);
    if (pass < 0) { free(new_elmt->inst); free(new_elmt); return -4; }

    // SICHERER WEG: Wo ist er gelandet?
    if (was_empty) {
        new_elmt->base_node = ptr_clist->base_list->head;
    } else {
        new_elmt->base_node = target_node->next;
    }

    int total = update_progress(ptr_clist);
    return total;
}

int cdl_ins_prev(CLIST **clist, CNODE *cnode, void *data) {
    if (clist == NULL || *clist == NULL) return -1;
    CLIST *ptr_clist = *clist;

    if (ptr_clist->base_list == NULL) return -2;
    if (ptr_clist->base_list->size > 0 && (cnode == NULL || cnode->base_node == NULL)) return -2;

    CNODE *new_elmt = calloc(1, sizeof(CNODE));
    if (new_elmt == NULL) return -3;

    new_elmt->inst = calloc(1, sizeof(struct inst_cnode));
    if (new_elmt->inst == NULL) {
        free(new_elmt);
        return -5;
    }

    new_elmt->inst->data = data;
    new_elmt->inst->owns_data = 0;
    new_elmt->inst->progress = 0;

    int was_empty = (ptr_clist->base_list->size == 0);
    DNODE *target_node = (cnode != NULL) ? cnode->base_node : NULL;
    int pass = ptr_clist->base_list->ins_prev(&(ptr_clist->base_list), target_node, (void*)new_elmt);

    if (pass < 0) {
        free(new_elmt->inst);
        free(new_elmt);
        return -4;
    }

    if (was_empty) {
        new_elmt->base_node = ptr_clist->base_list->head;
    } else {
        new_elmt->base_node = target_node->prev;
    }

    int total = update_progress(ptr_clist);
    return total;
}

// 5. NAVIGATION (Zirkularität simulieren)
CNODE *next_step(CLIST *clist, CNODE *cnode) {
    if (clist == NULL || clist->base_list == NULL || cnode == NULL || cnode->base_node == NULL) {
        return NULL;
    }

    DNODE *current_dnode = cnode->base_node;
    
    // Wenn 'next' NULL ist, sind wir am Ende -> springe zum Kopf (Zirkelschluss!)
    if (current_dnode->next == NULL) {
        return clist->base_list->head ? (CNODE*)clist->base_list->head->data : NULL;
    }
    
    return (CNODE*)current_dnode->next->data;
}

CNODE *prev_step(CLIST *clist, CNODE *cnode) {
    if (clist == NULL || clist->base_list == NULL || cnode == NULL || cnode->base_node == NULL) {
        return NULL;
    }

    DNODE *current_dnode = cnode->base_node;
    
    // Wenn 'prev' NULL ist, sind wir am Anfang -> springe zum Ende (Zirkelschluss!)
    if (current_dnode->prev == NULL) {
        return clist->base_list->tail ? (CNODE*)clist->base_list->tail->data : NULL;
    }
    
    return (CNODE*)current_dnode->prev->data;
}

// 6. ELEMENT LÖSCHEN
CLIST *remove_current_step(CLIST *clist, CNODE *cnode) {
    if (!clist || !clist->base_list || !cnode || !cnode->base_node) return clist;

    void *extracted_cnode = NULL;
    
    // Da die DLIST linear ist, läuft rem_dlelmt einfach sauber durch
    if (clist->base_list->rem_dlelmt(&(clist->base_list), cnode->base_node, &extracted_cnode) != 0) {
        return clist;
    }

    if (extracted_cnode != NULL) {
        CNODE *cn = (CNODE *)extracted_cnode;
        if (cn->inst != NULL) {
            if (cn->inst->owns_data && cn->inst->data != NULL) {
                free(cn->inst->data);
                cn->inst->data = NULL;
            }
            free(cn->inst);
        }
        free(cn);
    }

    return clist;
}

// 7. GANZE LISTE ZERSTÖREN
void destroy_clist(CLIST **clist) {
    if (clist == NULL || *clist == NULL) return;
    CLIST *ptr_clist = *clist;

    if (ptr_clist->base_list != NULL) {
        // Wir leeren die Liste manuell, um die verschachtelten CNODEs freizugeben
        while (ptr_clist->base_list->size > 0 && ptr_clist->base_list->head != NULL) {
            int prev_size = ptr_clist->base_list->size;
            CNODE *cn = (CNODE*)ptr_clist->base_list->head->data;
            remove_current_step(ptr_clist, cn);
            if (ptr_clist->base_list->size >= prev_size) {
                break; // Schutz vor Endlosschleife bei korruptem Eintrag
            }
        }
        // Jetzt ist die DLIST leer, wir können sie zerstören
        ptr_clist->base_list->destroy_dlist(&(ptr_clist->base_list));
    }

    free(ptr_clist);
    *clist = NULL;
}


