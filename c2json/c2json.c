
#include "./c2json.h"
#include "atoms.h"
#include "policy.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <dlfcn.h>

static const char SYM_SCOPE[]   = "S";
static const char SYM_COMPLEX[] = "#";

/********************
 ***   C O R E   ***
 *******************/
static const CORE_VTABLE global_core_vtable = {
  .destroy_core    = destroy_core,
  .create_deep_copy     = create_deep_copy,
  .create_flat_copy     = create_flat_copy,
  .downcast_core = downcast_core_,
  .upcast_core   = upcast_core_,
  .json_string2obj   = json_string_to_obj,
  .obj2json_string   = obj_to_json_string,
  .update_atom   = update_atom_value
};

CORE *init_core(void) {
  // calloc füllt alles automatisch mit 0 und NULL!
  CORE *core = calloc(1, sizeof(CORE));
  if (core == NULL) {
    return NULL;
  }
  
  core->typ = TYP_CORE;
  core->contain[TYP_CORE].Method.Mcore = &global_core_vtable;
  
  core->member[TYP_CORE].Instance.Icore = calloc(1, sizeof(CORE_INSTANCE));
  if (core->member[TYP_CORE].Instance.Icore == NULL) {
    free(core); 
    return NULL;
  }
  
  // Kurzreferenz für sauberen, lesbaren Code
  CORE_INSTANCE *inst = core->member[TYP_CORE].Instance.Icore;
  inst->signature = 0xAAAAAAAA;
  inst->sphere = NULL; 
  if (pthread_mutex_init(&inst->lock, NULL) != 0) {
    free(inst);
    free(core);
    return NULL;
  }
  inst->lock_initialized = 1;
  
  // Zwingend & (Adresse) übergeben, keinen Pointer-Cast!
  if (init_list(&inst->deep_copy) != 0 || init_list(&inst->flat_copy) != 0) {
    // Teardown bei Fehler
    if (inst->deep_copy != NULL) destroy_list(&inst->deep_copy);
    if (inst->flat_copy != NULL) destroy_list(&inst->flat_copy);
    pthread_mutex_destroy(&inst->lock);
    free(inst);
    free(core);
    return NULL;
  }
  
  return core;
}
/*******************************************************
 * SPHERE GC: Registriert einen Pointer in der Sphäre  *
 ******************************************************/
int register_in_sphere(CORE *parent, void *ptr) {
    if (!parent || !ptr) return -1;

    CORE_INSTANCE *inst = parent->member[TYP_CORE].Instance.Icore;
    if (!inst) return -1;

    // LAZY INIT: Sphäre mit init_obj sauber erzeugen, falls noch nicht vorhanden
    if (inst->sphere == NULL) {
        if (init_obj(&inst->sphere, "@sphere") != 0) {
            return -2;
        }
    }

    // Schutz vor doppelter Registrierung desselben Zeigers
    ATOM *cur = inst->sphere->head;
    while (cur != NULL) {
        if (cur->elmt && cur->elmt->tail && cur->elmt->tail->data == ptr) {
            return 0; // Bereits registriert
        }
        cur = cur->next;
    }

    ATOM *ticket = init_atom();
    if (!ticket) return -3;
    // Typ 4 (ID_GEN) reicht völlig, da free() nur den void* braucht!
    if (ticket->SETF_ATOM(ticket, 4, "@gc_ptr", ptr) != 0 ||
        atom_ins_next(inst->sphere, inst->sphere->tail, ticket) <= 0) {
        ticket->REM_ATOM(&ticket);
        return -4;
    }
    return 0;
}
/*******************************************************
 * SPHERE GC: Kollabiert die Sphäre und gibt RAM frei  *
 ******************************************************/
void collapse_sphere(OBJ **sphere) {
    if (!sphere || !(*sphere)) return;

    // 1. Nur die registrierten Payloads zerstören
    ATOM *current = (*sphere)->head;
    while (current != NULL) {
        if (current->elmt && current->elmt->tail && current->elmt->tail->data) {
            void *p = current->elmt->tail->data;
            free(p);
            current->elmt->tail->data = NULL; // Schutz vor Double-Free
            ATOM *other = current->next;
            while (other != NULL) {
                if (other->elmt && other->elmt->tail && other->elmt->tail->data == p) {
                    other->elmt->tail->data = NULL;
                }
                other = other->next;
            }
        }
        current = current->next;
    }
    
    // 2. Die komplette restliche Zerstörung (inkl. Tickets und OBJ_INSTANCE) 
    // übernimmt unsere kugelssichere destroy_core_!
    destroy_core_(sphere);
}
int destroy_core_meth_inst(CORE **core) {
  if (core == NULL || (*core) == NULL) {
    return -1;
  }

  CORE *ptr_core = *core;
  /**********************************
   * Free the variables and methods *
   *********************************/
  ptr_core->contain[TYP_CORE].Method.Mcore = NULL;
  if (ptr_core->member[TYP_CORE].Instance.Icore != NULL) {
    CORE_INSTANCE *inst = ptr_core->member[TYP_CORE].Instance.Icore;
    if (inst->lock_initialized) {
      pthread_mutex_destroy(&inst->lock);
      inst->lock_initialized = 0;
    }
    free(inst);
    ptr_core->member[TYP_CORE].Instance.Icore = NULL;
  }

  *core = ptr_core;
  return 0;
}

void c2json_core_lock(CORE *core) {
  if (!core) return;
  CORE_INSTANCE *inst = core->member[TYP_CORE].Instance.Icore;
  if (inst && inst->lock_initialized) pthread_mutex_lock(&inst->lock);
}

void c2json_core_unlock(CORE *core) {
  if (!core) return;
  CORE_INSTANCE *inst = core->member[TYP_CORE].Instance.Icore;
  if (inst && inst->lock_initialized) pthread_mutex_unlock(&inst->lock);
}

/*************************************
 * Downcast OBJ ARY or GEN to 'CORE' *
 * 'CORE' is the base typ            *
 ************************************/
CORE *downcast_core_(void *data, int type) {
  if (data == NULL) {
    return NULL;
  }

  switch (type) {
  case 1:
    /******************************************
     * The typ is proofed with it's signature *
     *****************************************/
    if (((OBJ *)data)->member[TYP_OBJ].Instance.Iobj != NULL &&
        ((OBJ *)data)->member[TYP_OBJ].Instance.Iobj->signature == 0xBBBBBBBB) {
      /******************************************
       * The methods are pointer to the V-Table *
       *****************************************/
      ((OBJ *)data)->contain[TYP_OBJ].Method.Mobject = NULL;
      ((CORE *)data)->contain[TYP_CORE].Method.Mcore = &global_core_vtable;
      /****************************************************************
       * The instance is a container of typ 'OBJ_INSTANCE'            *
       * There are two containers at the same time                    *
       * The 'CORE' - container (base typ) and the object container   *
       * -> CORE_INSTANCE                                             *
       * -> OBJ_INSTANCE                                              *
       ***************************************************************/
      free((OBJ_INSTANCE *)((OBJ *)data)->member[TYP_OBJ].Instance.Iobj);
      ((OBJ *)data)->member[TYP_OBJ].Instance.Iobj = NULL;
      break;
    } else {
      return NULL;
    }
  case 2:
    // Signature array
    if (((ARY *)data)->member[TYP_ARY].Instance.Iary != NULL &&
        ((ARY *)data)->member[TYP_ARY].Instance.Iary->signature == 0xCCCCCCCC) {
      // Pointer to the V-Table
      ((ARY *)data)->contain[TYP_ARY].Method.Marray = NULL;
      ((CORE *)data)->contain[TYP_CORE].Method.Mcore = &global_core_vtable;
      // -> CORE_INSTANCE
      // -> ARY_INSTANCE 
      ARY_INSTANCE *iary = ((ARY *)data)->member[TYP_ARY].Instance.Iary;
      if (iary->pos != NULL) {
        free(iary->pos);
        iary->pos = NULL;
      }
      free(iary);
      ((ARY *)data)->member[TYP_ARY].Instance.Iary = NULL;
      break;
    } else {
      return NULL;
    }
  case 3:
    // Signature generic pointer
    if (((GEN *)data)->member[TYP_GEN].Instance.Igen != NULL &&
        ((GEN *)data)->member[TYP_GEN].Instance.Igen->signature == 0xDDDDDDDD) {
      // Pointer to the V-Table
      ((GEN *)data)->contain[TYP_GEN].Method.Mgen = NULL;
      ((CORE *)data)->contain[TYP_CORE].Method.Mcore = &global_core_vtable;
      // -> CORE_INSTANCE
      // -> GEN_INSTANCE
      GEN_INSTANCE *igen = ((GEN *)data)->member[TYP_GEN].Instance.Igen;
      if (igen->ret != NULL) {
        if (igen->ret->elmt && igen->ret->elmt->tail && igen->ret->elmt->tail->data) {
          free(igen->ret->elmt->tail->data);
          igen->ret->elmt->tail->data = NULL;
        }
        if (igen->ret->REM_ATOM) {
          igen->ret->REM_ATOM(&igen->ret);
        } else {
          rem_atom(&igen->ret);
        }
      }
      if (igen->gen_method != NULL) {
        if (igen->gen_method->owns_dl_handle && igen->gen_method->dl_handle) {
          dlclose(igen->gen_method->dl_handle);
          igen->gen_method->dl_handle = NULL;
          igen->gen_method->owns_dl_handle = 0;
        }
        if (igen->gen_method->name_value) {
          free(igen->gen_method->name_value);
          igen->gen_method->name_value = NULL;
        }
        if (igen->gen_method->lib_path) {
          free(igen->gen_method->lib_path);
          igen->gen_method->lib_path = NULL;
        }
        if (igen->gen_method->plugin_name) {
          free(igen->gen_method->plugin_name);
          igen->gen_method->plugin_name = NULL;
        }
        free(igen->gen_method);
        igen->gen_method = NULL;
      }
      free(igen);
      ((GEN *)data)->member[TYP_GEN].Instance.Igen = NULL;
      break;
    } else {
      return NULL;
    }
  default: return NULL;
  }
  /*****************************************************************************
  * The 'CORE' instance container is left over and the signature is customized *
  *****************************************************************************/
  if (((CORE *)data)->member[TYP_CORE].Instance.Icore != NULL) {
    ((CORE *)data)->member[TYP_CORE].Instance.Icore->signature = 0xAAAAAAAA;
  }
  ((CORE *)data)->typ = TYP_CORE;
      
  return (CORE *) data;
}
/*****************************************
 * Upcast 'CORE' to 'OBJ' 'ARY' or 'GEN' *
 ****************************************/
int upcast_core_(CORE **core, int typ, char *ID) {
  if (core == NULL || (*core) == NULL || ID == NULL) {
    return -1;
  }

  CORE *ptr_core = *core;
  /*********************************
   * Is the oject no more 'CORE' ? *
   * -> exit the method            *
   ********************************/
  if (ptr_core->typ != TYP_CORE) {
    return -2;
  }

  int res = 0;
  switch (typ) {
  case 0: return -3; // Cast 'CORE' to 'CORE is forbidden
  case 1:
    res = init_obj(&ptr_core, ID);
    break;
  case 2:
    res = init_array(&ptr_core, ID);
    break;
  
  default:
    return -3;
  }

  *core = ptr_core;
  return res;
}
/******************************************
 * Destroys a object by cast it to 'CORE' *
 * The object is NULL then                *
 *****************************************/
int destroy_core(CORE **core) {
  if (!core || !*core) return -1;
  
  // WICHTIG: Immer erst prüfen, ob der String überhaupt existiert!
  if ((*core)->str_ID != NULL) {
      if (strcmp((*core)->str_ID, "@flat-copy") == 0 ||
          strcmp((*core)->str_ID, "@deep-copy") == 0) {
        return -2;
      }
  }

  return destroy_core_(core);
}
int destroy_core_(CORE **core) {
  if (!core || !(*core)) {
    return -1;
  }

  // 1. Direkt klären: Sind wir das Original oder eine Kopie?
  int is_flat_copy = 0;
  if ((*core)->str_ID) {
    is_flat_copy = (strcmp((*core)->str_ID, "@flat-copy") == 0);
  }

  // =========================================================================
  // PHASE 1: DEPENDENCIES ZUERST ZERSTÖREN (Registry aufräumen)
  // =========================================================================
  
  // FIX: JEDES Objekt (auch Flat Copies) muss seine eigenen Registry-Listen abräumen!
  if ((*core)->member[TYP_CORE].Instance.Icore != NULL) {
      
      // A) Flat Copies abräumen
      if ((*core)->member[TYP_CORE].Instance.Icore->flat_copy != NULL) {
        LIST *flat_list = (*core)->member[TYP_CORE].Instance.Icore->flat_copy;
        NODE *ptr_node = flat_list->head;
        while (ptr_node != NULL) {
          NODE *next_node = ptr_node->next; 
          CORE *flat_copy_obj = (CORE *)ptr_node->data;
          if (flat_copy_obj != NULL) {
              destroy_core_(&flat_copy_obj);
          }
          ptr_node = next_node;
        }
        flat_list->Ldestr_list(&flat_list);
        (*core)->member[TYP_CORE].Instance.Icore->flat_copy = NULL;
      }

      // B) Deep Copies abräumen
      if ((*core)->member[TYP_CORE].Instance.Icore->deep_copy != NULL) {
        LIST *deep_list = (*core)->member[TYP_CORE].Instance.Icore->deep_copy;
        NODE *ptr_node = deep_list->head;
        while (ptr_node != NULL) {
          NODE *next_node = ptr_node->next;
          CORE *deep_copy_obj = (CORE *)ptr_node->data;
          if (deep_copy_obj != NULL) {
              destroy_core_(&deep_copy_obj);
          }
          ptr_node = next_node;
        }
        deep_list->Ldestr_list(&deep_list);
        (*core)->member[TYP_CORE].Instance.Icore->deep_copy = NULL;
      }
  }

  // =========================================================================
  // PHASE 2: DIE EIGENEN DATEN / ROOT-LISTE ZERSTÖREN (auch wenn str_ID == NULL!)
  // =========================================================================
  ATOM *current_elmt = (*core)->head;
  while (current_elmt != NULL) {
    ATOM *next_elmt = current_elmt->next; 

    // WICHTIG: NUR das Original darf in die Tiefe gehen und echte Kinder abräumen!
    if (!is_flat_copy && current_elmt->type_data != 1 && current_elmt->elmt && current_elmt->elmt->head) {
      CORE *child_elmt = (CORE *)current_elmt->elmt->head->data;
      if (child_elmt) {
        if (child_elmt->typ != TYP_CORE && child_elmt->contain[TYP_CORE].Method.Mcore != NULL) {
          child_elmt->contain[TYP_CORE].Method.Mcore->downcast_core(child_elmt, child_elmt->typ);
        }
        destroy_core_(&child_elmt);
      }
    }

    ATOM *rem_elmt = current_elmt;
    
    // SCHUTZ: Flat Copies entkoppeln NUR die geliehenen Payloads (Nutzdaten)
    if (is_flat_copy && rem_elmt->elmt && rem_elmt->elmt->tail) {
        rem_elmt->elmt->tail->data = NULL; 
    }
    
    // FIX: JEDES Atom (auch in Flat Copies) besitzt einen Typ-Indikator, der befreit werden muss!
    if (rem_elmt->type_data == 1 && rem_elmt->elmt && rem_elmt->elmt->head && rem_elmt->elmt->head->data) {
        free(rem_elmt->elmt->head->data); 
        rem_elmt->elmt->head->data = NULL; 
    }
    
    // Den Knoten sauber durch die API-Funktion zerstören lassen
    if (rem_elmt->REM_ATOM) {
        rem_elmt->REM_ATOM(&rem_elmt);
    } else {
        rem_atom(&rem_elmt);
    }
    
    current_elmt = next_elmt;
  }

  // Wir prüfen den tatsächlichen Typ. Ist es nicht TYP_CORE (0), 
  // dann IST es ein Objekt, Array oder Gen und muss zwingend downgecastet werden!
  if ((*core)->typ != TYP_CORE && (*core)->contain[TYP_CORE].Method.Mcore != NULL) {
    (*core)->contain[TYP_CORE].Method.Mcore->downcast_core(*core, (*core)->typ);
  }

  // FIX: Jedes Objekt darf seine eigene Sphere kollabieren
  if ((*core)->member[TYP_CORE].Instance.Icore != NULL &&
      (*core)->member[TYP_CORE].Instance.Icore->sphere != NULL) {
    collapse_sphere(&(*core)->member[TYP_CORE].Instance.Icore->sphere);
  }

  // Die Instanz-Methodenstruktur abräumen
  destroy_core_meth_inst(core);

  if ((*core)->str_ID) {
    free((*core)->str_ID);
    (*core)->str_ID = NULL;
  }
  free(*core);
  *core = NULL;
  return 0;
}
/****************************************
 * Copy a primitive atom                *
 * Help Function for 'create_deep_copy' *
 * Returns the new element              *
 ***************************************/
ATOM *deep_copy_primitive_atom(ATOM *current_elmt, OBJ *sphere) {
  if (current_elmt == NULL || current_elmt->elmt == NULL || 
      current_elmt->elmt->head == NULL || current_elmt->elmt->tail == NULL) {
        return NULL;
    }

    /********************
     * alocate new atom *
     *******************/
    ATOM *new_elmt = init_atom();
    if (new_elmt == NULL) {
        return NULL;
    }

    new_elmt->ID = current_elmt->ID;
    new_elmt->type_data = current_elmt->type_data;
    
    if (current_elmt->elmt->name_value) {
        new_elmt->elmt->Lstr_id(
            &new_elmt->elmt,
            current_elmt->elmt->name_value
        );
    }
    /*********************************************************************
     * create two empty nodes for the new list from the primitive layout *
     ********************************************************************/
    new_elmt->elmt->Lins_node_next(&new_elmt->elmt, new_elmt->elmt->tail, NULL); // first node is head
    new_elmt->elmt->Lins_node_next(&new_elmt->elmt, new_elmt->elmt->tail, NULL); // second node is tail

    if (new_elmt->elmt->head == NULL || new_elmt->elmt->tail == NULL) {
        new_elmt->REM_ATOM(&new_elmt);
        return NULL;
    }

    
    if (current_elmt->elmt->head->data == NULL) {
        new_elmt->REM_ATOM(&new_elmt);
        return NULL;
    }
    int type_data_primv = *(int*)current_elmt->elmt->head->data;
    /************************************************
     * allocate memory for the new typ-node (head)  *
     ***********************************************/
    new_elmt->elmt->head->data = malloc(sizeof(int));
    if (new_elmt->elmt->head->data == NULL) {   
        new_elmt->REM_ATOM(&new_elmt);
        return NULL;
    }
    *(int*)new_elmt->elmt->head->data = type_data_primv;
    /*******************************************
     * copy the value in tail based on the typ *
     ******************************************/
    switch (type_data_primv) {
    case 1: // String-Typ
      if (current_elmt->elmt->tail->data != NULL) {
	new_elmt->elmt->tail->data = strdup((char *)current_elmt->elmt->tail->data);
	if (new_elmt->elmt->tail->data == NULL) {
	  new_elmt->REM_ATOM(&new_elmt);
	  return NULL;
	}
	register_in_sphere(sphere, (char *)new_elmt->elmt->tail->data);
      }
      break;

    case 2: // Integer-Typ
      if (current_elmt->elmt->tail->data != NULL) {
	new_elmt->elmt->tail->data = malloc(sizeof(int));
	if (new_elmt->elmt->tail->data == NULL) {
	  new_elmt->REM_ATOM(&new_elmt);
	  return NULL;
	}
	// FIX: Den NEUEN Pointer in der Sphere der Kopie registrieren
	register_in_sphere(sphere, new_elmt->elmt->tail->data);
	// FIX: Den Wert aus dem AKTUELLEN (current_elmt) in den NEUEN kopieren
	*(int*)new_elmt->elmt->tail->data = *(int*)current_elmt->elmt->tail->data;
      }
      break;

    case 3: // Float-Typ
      if (current_elmt->elmt->tail->data != NULL) {
	new_elmt->elmt->tail->data = malloc(sizeof(float));
	if (new_elmt->elmt->tail->data == NULL) {
	  new_elmt->REM_ATOM(&new_elmt);
	  return NULL;
	}
	// FIX: Den NEUEN Pointer registrieren
	register_in_sphere(sphere, new_elmt->elmt->tail->data);
	// FIX: Den Wert aus dem AKTUELLEN (current_elmt) in den NEUEN kopieren
	*(float*)new_elmt->elmt->tail->data = *(float*)current_elmt->elmt->tail->data;
      }
      break;

    case 4: // Generic Pointer-Typ (flat copy)
      new_elmt->elmt->tail->data = current_elmt->elmt->tail->data; // void ist nicht void (*void)
	  
      break;

    default:
      new_elmt->REM_ATOM(&new_elmt);
      return NULL;
    }

    return new_elmt;
}

/*******************************************
 * copy a not primitive atom               *
 * Help function for 'create_deep_copy'    *
 * Returns the new element                 *
 ******************************************/
ATOM *deep_copy_atom(ATOM *current_elmt) {
  if(!current_elmt || !current_elmt->elmt) {
    return NULL;
  }

  /*******************************
   * initialize new atom element *
   ******************************/
  ATOM *new_elmt = init_atom();
  if (!new_elmt) {
    return NULL;
  }

  /************************
   * copy identifications *
   ***********************/
  new_elmt->ID = current_elmt->ID;
  new_elmt->type_data = current_elmt->type_data;

  /**************************************
   * copy string ID or name of the list *
   *************************************/
  if (current_elmt->elmt->name_value) {
    new_elmt->elmt->Lstr_id(&new_elmt->elmt, current_elmt->elmt->name_value);
  }
  if (current_elmt->elmt->head == NULL || current_elmt->elmt->head->data == NULL) {
    new_elmt->REM_ATOM(&new_elmt);
    return NULL;
  }

  /************************************
   * init core container and chain it *
   ***********************************/
  CORE *new_cont = init_core();
  if (!new_cont) {
    new_elmt->REM_ATOM(&new_elmt);
    return NULL;
  }
  // upcast the 'CORE' object
  CORE *child_core = (CORE*)current_elmt->elmt->head->data;
  
  // Kind-Container dürfen niemals "@deep-copy" oder "@flat-copy" als ID erben,
  // sonst registriert create_deep_copy sie doppelt im Original-Kind (Double-Free!)
  char *safe_id = "@deep-child";
  if (child_core->str_ID != NULL &&
      strcmp(child_core->str_ID, "@deep-copy") != 0 &&
      strcmp(child_core->str_ID, "@flat-copy") != 0) {
    safe_id = child_core->str_ID;
  }
  int target_typ = (child_core->typ == TYP_ARY) ? TYP_ARY : TYP_OBJ;
  if (new_cont->contain[TYP_CORE].Method.Mcore->upcast_core(
          &new_cont, target_typ, safe_id) != 0) {
    destroy_core_(&new_cont);
    new_elmt->REM_ATOM(&new_elmt);
    return NULL;
  }

  
  if (new_elmt->elmt->Lins_node_next(&new_elmt->elmt, new_elmt->elmt->head, new_cont) != 0) {
    destroy_core_(&new_cont);
    new_elmt->REM_ATOM(&new_elmt);
    return NULL;
  }
 
  return new_elmt;
}
int delink_clone(CORE *orig, CORE *clone) {
    if (!orig || !clone || !orig->member[TYP_CORE].Instance.Icore) return -1;

    LIST *registry = orig->member[TYP_CORE].Instance.Icore->deep_copy;
    if (!registry) return -2;

    NODE *curr = registry->head;
    NODE *prev = NULL;
    
    // 1. Klon in der Registry suchen
    while (curr != NULL) {
        if (curr->data == clone) {
            
            // 2. Klon aus der Überwachungsliste rausschneiden
            void *extracted_data = NULL;
            registry->Lrem_next_elmt(&registry, prev, &extracted_data);
            
            // 3. Dem Klon seine Eigenständigkeit geben (str_ID ändern)
            if (clone->str_ID && strcmp(clone->str_ID, "@deep-copy") == 0) {
                char *new_id = strdup("freed_clone");
                if (new_id) {
                    free(clone->str_ID);
                    clone->str_ID = new_id;
                }
            }
            
            return 0; // Abgenabelt!
        }
        prev = curr;
        curr = curr->next;
    }
    
    return -3; // Klon nicht in der Liste gefunden
}
/***************
 * Deep - Copy *
 **************/
void create_deep_copy(CORE *orig, CORE **copy) {
    if (orig == NULL || copy == NULL) return;
    
    CORE *ptr_copy = *copy;
    if (ptr_copy == NULL) {
        ptr_copy = init_core();
        if (ptr_copy == NULL) return;
    }        
    *copy = ptr_copy;

    ATOM *current_elmt = orig->head;
    while (current_elmt != NULL) {
        CORE *child_core = NULL;
        if (current_elmt->elmt && current_elmt->elmt->head) {
            child_core = (CORE*)current_elmt->elmt->head->data;
        }

        ATOM *new_atom = (current_elmt->type_data == 1) ? 
	  deep_copy_primitive_atom(current_elmt,ptr_copy) : deep_copy_atom(current_elmt);

        if (new_atom == NULL) {
            current_elmt = current_elmt->next;
            continue;
        }

        /*****************************
         * Chain doubble linked list *
	 ****************************/
        if (ptr_copy->head == NULL) {
            ptr_copy->head = new_atom;
            ptr_copy->tail = new_atom;
            new_atom->next = NULL;
            new_atom->prev = NULL;
        } else {
            ptr_copy->tail->next = new_atom;
            new_atom->prev = ptr_copy->tail;
            ptr_copy->tail = new_atom;
            new_atom->next = NULL;
        }

        /******************
         * Recursive Call *
	 *****************/
        if (current_elmt->type_data != 1 && child_core && new_atom->elmt && new_atom->elmt->head) {
            CORE *new_child_core = (CORE*)new_atom->elmt->head->data;
            if (new_child_core) {
                create_deep_copy(child_core, &new_child_core);
            }
        }

        ptr_copy->size++;
        current_elmt = current_elmt->next;
    }

    ptr_copy->typ = orig->typ;

    // Registry the deep copy - JETZT MIT NULL-CHECK!
    if (ptr_copy->str_ID != NULL && !strcmp(ptr_copy->str_ID,"@deep-copy")) { // SS
      
      LIST *registry_deep_copy = NULL;
      if (orig->member[TYP_CORE].Instance.Icore != NULL) {
	registry_deep_copy = orig->member[TYP_CORE].Instance.Icore->deep_copy;
      }
    
      if (registry_deep_copy == NULL ||
	  (registry_deep_copy->Lins_node_next(
					      &registry_deep_copy, registry_deep_copy->tail, ptr_copy)) != 0) {
	destroy_core_(&ptr_copy);
	ptr_copy = NULL;
      }
    }
    *copy = ptr_copy;    
}

/**************************************************
 * Flat - Copy eines primitiven Atoms             *
 * Erstellt neuen Knoten, aber teilt die Pointer  *
 *************************************************/
ATOM *flat_copy_atom(ATOM *current_elmt) {
    if (current_elmt == NULL || current_elmt->elmt == NULL || 
        current_elmt->elmt->head == NULL || current_elmt->elmt->tail == NULL) {
        return NULL;
    }

    ATOM *new_elmt = init_atom();
    if (new_elmt == NULL) {
        return NULL;
    }

    new_elmt->ID = current_elmt->ID;
    new_elmt->type_data = current_elmt->type_data;
    
    if (current_elmt->elmt->name_value) {
        new_elmt->elmt->Lstr_id(&new_elmt->elmt, current_elmt->elmt->name_value);
    }

    // Zwei leere Nodes für das innere Element erzeugen
    new_elmt->elmt->Lins_node_next(&new_elmt->elmt, new_elmt->elmt->tail, NULL); // head
    new_elmt->elmt->Lins_node_next(&new_elmt->elmt, new_elmt->elmt->tail, NULL); // tail

    if (new_elmt->elmt->head == NULL || new_elmt->elmt->tail == NULL) {
        new_elmt->REM_ATOM(&new_elmt);
        return NULL;
    }
    
    if (current_elmt->elmt->head->data == NULL) {
        new_elmt->REM_ATOM(&new_elmt);
        return NULL;
    }

    // Typ-Indikator tief kopieren (ein int braucht echten neuen Speicher)
    int type_data_primv = *(int*)current_elmt->elmt->head->data;
    new_elmt->elmt->head->data = malloc(sizeof(int));
    if (new_elmt->elmt->head->data == NULL) {   
        new_elmt->REM_ATOM(&new_elmt);
        return NULL;
    }
    *(int*)new_elmt->elmt->head->data = type_data_primv;

    // HIER IST DER HACKER-MOVE (SHALLOW COPY):
    // Kein malloc, kein strdup. Wir kopieren einfach exakt die Speicheradresse
    // der Nutzdaten (String, Float, Int) aus dem Original in die Kopie.
    new_elmt->elmt->tail->data = current_elmt->elmt->tail->data;

    return new_elmt;
}

/********************************************
 * a flat copy is a capsularing of a object *
 *******************************************/
void create_flat_copy(CORE *orig, CORE *copy) {
  if (orig == NULL || copy == NULL) {
    return;
  }
  if (orig->str_ID != NULL && strcmp(orig->str_ID, "@flat-copy") == 0) {
    return;
  }
  if (copy->typ == TYP_CORE) {
    if (copy->contain[TYP_CORE].Method.Mcore == NULL ||
        copy->contain[TYP_CORE].Method.Mcore->upcast_core(&copy, TYP_OBJ, "@flat-copy") != 0) {
      return;
    }
  }
  if (copy->typ != TYP_OBJ || copy->contain[TYP_OBJ].Method.Mobject == NULL) {
    return;
  }
  if (copy->str_ID == NULL || strcmp(copy->str_ID, "@flat-copy") != 0) {
    char *id = strdup("@flat-copy");
    if (!id) return;
    free(copy->str_ID);
    copy->str_ID = id;
  }
  
  ATOM *ptr = orig->head;
  while (ptr != NULL) {
    // FIX: Den Typ der aktuellen Nutzdaten (ptr) prüfen, nicht des Root-Objekts!
    switch (ptr->type_data) {
    case 1: {
      ATOM *flat_node = flat_copy_atom(ptr);
      if (flat_node != NULL) {
        copy->contain[TYP_OBJ].Method.Mobject->atom_next(copy, copy->tail, flat_node);
      }
      break;
    }
    case 2:
      if (ptr->elmt && ptr->elmt->head && ptr->elmt->head->data) {
        if (copy->contain[TYP_OBJ].Method.Mobject->obj_next(copy, copy->tail, ptr->elmt->head->data) &&
            copy->tail && ptr->elmt->name_value) {
          copy->tail->elmt->Lstr_id(&copy->tail->elmt, ptr->elmt->name_value);
        }
      }
      break;
    case 3:
      if (ptr->elmt && ptr->elmt->head && ptr->elmt->head->data) {
        if (copy->contain[TYP_OBJ].Method.Mobject->array_next(copy, copy->tail, ptr->elmt->head->data) &&
            copy->tail && ptr->elmt->name_value) {
          copy->tail->elmt->Lstr_id(&copy->tail->elmt, ptr->elmt->name_value);
        }
      }
      break;
    case 4:
      if (ptr->elmt && ptr->elmt->head && ptr->elmt->head->data) {
        if (copy->contain[TYP_OBJ].Method.Mobject->gen_next(copy, copy->tail, ptr->elmt->head->data) &&
            copy->tail && ptr->elmt->name_value) {
          copy->tail->elmt->Lstr_id(&copy->tail->elmt, ptr->elmt->name_value);
        }
      }
      break;
    default:
      break;
    }
    ptr = ptr->next;
  }
  
  // Registry the flat copy
  LIST *registry_flat_copy = NULL;
  if (orig->member[TYP_CORE].Instance.Icore != NULL) {
    registry_flat_copy = orig->member[TYP_CORE].Instance.Icore->flat_copy;
  }
  if (registry_flat_copy == NULL || (registry_flat_copy->Lins_node_next(
                                        &registry_flat_copy, registry_flat_copy->tail, copy)) != 0) {
    destroy_core_(&copy);
    copy = NULL;
  }
}

/*****************
 ***   O B J   ***
 ****************/

static const OBJ_VTABLE global_obj_vtable = {
    .rem_atom = rem_atom_,
    .obj_next = obj_ins_obj_next,
    .obj_prev = obj_ins_obj_prev,
    .array_next = array_ins_obj_next,
    .array_prev = array_ins_obj_prev,
    .gen_next = gen_ins_obj_next,
    .gen_prev = gen_ins_obj_prev,
    .atom_next = atom_ins_next,
    .atom_prev = atom_ins_prev,
    .getf_obj = getf_obj
};


int init_obj(OBJ **object, char *ID) {
  if (object == NULL || ID == NULL) {
    return -1;
  }
  int is_new_core =  0;
  if ((*object) == NULL) {
    *object = init_core();
    if ((*object) == NULL) {
      return -1;
    }
    is_new_core = 1;
  }

  OBJ *ptr_object = *object;
  if (ptr_object->member[TYP_CORE].Instance.Icore == NULL) {
    return -3;
  }

  if (ptr_object->typ != TYP_CORE) {
    return -2;
  }

  switch (ptr_object->member[TYP_CORE].Instance.Icore->signature) {
  case 0xAAAAAAAA: break; //Typ CORE ---> T
  case 0xBBBBBBBB: return 2; //Typ OBJ ---> schon ein OBJ
  case 0xCCCCCCCC: return 3; //Typ ARY F
  case 0xDDDDDDDD: return 4; //Typ GEN F
  default :return -3;
  }

  char *new_id = strdup(ID);
  if (new_id == NULL) {
    if (is_new_core) {
      destroy_core_(&ptr_object);
      *object = NULL;
    }
    return -4;
  }

  if ((ptr_object->member[TYP_OBJ].Instance.Iobj =
           calloc(1, sizeof(OBJ_INSTANCE))) == NULL) {
    free(new_id);
    if (is_new_core) {
      destroy_core_(&ptr_object);
      *object = NULL;
    }
    return -5;
  }

  free(ptr_object->str_ID);
  ptr_object->str_ID = new_id;
    
  
  ptr_object->typ = TYP_OBJ;
  if (is_new_core) {
    ptr_object->head = NULL;
    ptr_object->tail = NULL;
    ptr_object->size = 0;
  }

  ptr_object->contain[TYP_OBJ].Method.Mobject = &global_obj_vtable; 
  ptr_object->member[TYP_OBJ].Instance.Iobj->signature = 0xBBBBBBBB;
  ptr_object->member[TYP_OBJ].Instance.Iobj->data_gen = NULL;
  *object = ptr_object;
  return 0;
}

int rem_atom_(OBJ *object, ATOM *elmt) {
  if (object) {
    if ((!object->head && !object->tail) || !elmt) 
      return -1;
  }else{
    return -2;
  }
  
  if (elmt == (ATOM*)object->head) {
    object->head = elmt->next;
    if(!object->head) {
      object->tail = NULL;
    }else{
      elmt->next->prev = NULL;
    }
  }else{
    if (elmt->prev == NULL) {
      return -3;
    }
    elmt->prev->next = elmt->next;
    if(!elmt->next) {
      object->tail = elmt->prev;
    }else{
      elmt->next->prev = elmt->prev;
    }
  }
  if (elmt->REM_ATOM) {
    elmt->REM_ATOM(&elmt);
  } else {
    rem_atom(&elmt);
  }
  object->size --;
  return 0;
}


int atom_ins_next(OBJ *object, ATOM *node, ATOM *data) { 
  if (object == NULL) { 
    return -1;
  }
    
  ATOM *new_elmt = data; 
  if (data == NULL) { 
    return 0; 
  } else { 
    new_elmt->type_data = 1; 
    if (object->size == 0) { 
      object->head = new_elmt; 
      object->tail = new_elmt; 
      object->head->prev = NULL; 
      object->tail->next = NULL; 
    } else { 
      if (node == NULL) node = object->tail;
      new_elmt->next = node->next; 
      new_elmt->prev = node; 
      if (new_elmt->next == NULL) { 
	object->tail = new_elmt; 
      } else { 
	new_elmt->next->prev = new_elmt; 
      } 
      node->next = new_elmt; 
    } 
    new_elmt->ID = object->size++; 
    return object->size;
  } 
} 

int atom_ins_prev(OBJ *object, ATOM *node, ATOM *data) {

  if (object == NULL) {
    return -1;
  }

  ATOM *new_elmt = data;
  if (data == NULL) {
    return 0;
  } else {
    new_elmt->type_data = 1;
    if (object->size == 0) {
      object->head = new_elmt;
      object->tail = new_elmt;
      object->head->prev = NULL;
      object->tail->next = NULL;
    } else {
      if (node == NULL) node = object->head;
      new_elmt->prev = node->prev;
      new_elmt->next = node;
      if (new_elmt->prev == NULL) {
	object->head = new_elmt;
      } else {
	new_elmt->prev->next = new_elmt;
      }
      node->prev = new_elmt;
    }
    new_elmt->ID = object->size++;
    return object->size;
  }
}

OBJ *obj_ins_obj_next(OBJ *object, ATOM *node, OBJ *data) {
  if (object == NULL || data == NULL || (node == NULL && object->size != 0)) {
    return NULL;
  }
  ATOM *new_elmt = init_atom();
  if (new_elmt == NULL) {
    return NULL;
  }
  OBJ *ptr_data = data;
  // wenn das Objekt auf sich selbst referenziert
  if (object == data) {
    OBJ *new_dcopy = NULL;
    if (data->typ == TYP_ARY) {
      init_array((ARY **)&new_dcopy, "@self_copy");
    } else {
      init_obj(&new_dcopy, "@self_copy");
    }
    if (new_dcopy == NULL) {
      new_elmt->REM_ATOM(&new_elmt);
      return NULL;
    }
    data->contain[TYP_CORE].Method.Mcore->create_deep_copy(data, &new_dcopy);
    ptr_data = new_dcopy;
  }
  new_elmt->elmt->Lins_node_next(&new_elmt->elmt, new_elmt->elmt->tail, ptr_data);
  new_elmt->type_data = 2;
  if (object->size == 0) {
    object->head = new_elmt;
    object->tail = new_elmt;
    object->head->prev = NULL;
    object->tail->next = NULL;
  } else {
    new_elmt->next = node->next;
    new_elmt->prev = node;
    if (new_elmt->next == NULL) {
      object->tail = new_elmt;
    } else {
      new_elmt->next->prev = new_elmt;
    }
    node->next = new_elmt;
  }
  new_elmt->ID = object->size++;
    
  return object;
}

OBJ *obj_ins_obj_prev(OBJ *object, ATOM *node, OBJ *data) {
  if (object == NULL || data == NULL || (node == NULL && object->size != 0)) {
    return NULL;
  }
  ATOM *new_elmt = init_atom();
  if (new_elmt == NULL) {
    return NULL;
  }
  OBJ *ptr_data = data;
  if (object == data) {
    OBJ *new_dcopy = NULL;
    if (data->typ == TYP_ARY) {
      init_array((ARY **)&new_dcopy, "@self_copy");
    } else {
      init_obj(&new_dcopy, "@self_copy");
    }
    if (new_dcopy == NULL) {
      new_elmt->REM_ATOM(&new_elmt);
      return NULL;
    }
    data->contain[TYP_CORE].Method.Mcore->create_deep_copy(data, &new_dcopy);
    ptr_data = new_dcopy;
  }
  new_elmt->elmt->Lins_node_next(&new_elmt->elmt, new_elmt->elmt->tail, ptr_data);
  new_elmt->type_data = 2;

  if (object->size == 0) {
    object->head = new_elmt;
    object->tail = new_elmt;
    new_elmt->prev = NULL;
    new_elmt->next = NULL;
  } else {
    new_elmt->next = node;
    new_elmt->prev = node->prev;
    if (node->prev == NULL) {
      object->head = new_elmt;
    } else {
      node->prev->next = new_elmt;
    }
    node->prev = new_elmt;
  }
  new_elmt->ID = object->size++;
  return object;
}

OBJ *array_ins_obj_next(OBJ *object, ATOM *node, ARY *data) {
  if (object == NULL || data == NULL || (node == NULL && object->size != 0)) {
    return NULL;
  }
  if (data->typ != TYP_ARY || data->member[TYP_ARY].Instance.Iary == NULL) {
    return NULL;
  }

  int was_empty = (object->size == 0);
  object = obj_ins_obj_next(object, node, (OBJ *)data);
  if (object) {
    ATOM *inserted = was_empty ? object->head : node->next;
    if (inserted) {
      inserted->type_data = 3;
    }
  }
  return object;
}

OBJ *array_ins_obj_prev(OBJ *object, ATOM *node, ARY *data) {
  if (object == NULL || data == NULL || (node == NULL && object->size != 0)) {
    return NULL;
  }
  if (data->typ != TYP_ARY || data->member[TYP_ARY].Instance.Iary == NULL) {
    return NULL;
  }

  int was_empty = (object->size == 0);
  object = obj_ins_obj_prev(object, node, (OBJ *)data);
  if (object) {
    ATOM *inserted = was_empty ? object->head : node->prev;
    if (inserted) {
      inserted->type_data = 3;
    }
  }
  return object;
}
int proof_gen_object_recursive(LIST *symlist, NODE *start) {
  if (symlist == NULL) return -1;
  if (start == NULL) return 0;

  if (start->data != (void *)SYM_SCOPE || symlist->size < 2) {
    return -2; 
  }

  NODE *typ_data = start->next;
  NODE *primitives = (typ_data != NULL) ? typ_data->next : NULL;
  
  int count_prameter = 0;
  int toggler = 0;

  while (typ_data != NULL && primitives != NULL && toggler < 2) {

    if (typ_data->data == (void *)SYM_SCOPE) {
      int ret = proof_gen_object_recursive(symlist, typ_data);
      if (ret != 0) return ret; 
      
      ++toggler;
      
      // SEGFAULT FIX: Die Child-Rekursion hat die Liste bereits geprüft.
      // Wenn wir hier den Pointer manuell weiterdrehen, kracht es.
      // Wir sind hier siegreich fertig -> Sofortiger Ausstieg!
      return 0; 
    }

    if (typ_data->data == (void *)SYM_COMPLEX) {
      primitives = primitives->next;
      typ_data = typ_data->next;
      continue; 
    }

    if (typ_data->data == NULL) return -4;

    switch (*(int*)typ_data->data) {
    case 1: 
    case 2:
    case 3:
      ++count_prameter;
      break;
    case 4:
      if (primitives->data != NULL && ((GEN_FP *)primitives->data)->signature > 4) {
        if (((GEN_FP *)primitives->data)->parameter_count != count_prameter) {
          return -3;
        }
        if (symlist->head == NULL || symlist->head->next == NULL || symlist->head->next->data == NULL) {
            return -3;
        }
        if (memcmp((void*)&((GEN_FP *)primitives->data)->return_type, symlist->head->next->data, sizeof(int))) {
          return -3;
        }
        // ERFOLG! Die Signatur ist gültig. Wir brechen hier sofort erfolgreich ab!
        return 0; 
      }
      break;
    default:
      return -4;
    }

    typ_data = typ_data->next ? typ_data->next->next : NULL;
    primitives = primitives->next ? primitives->next->next : NULL;
  }  

  return 0; 
}
int phrase_gen(OBJ *object) {
  if (object == NULL) {
    return -1;
  }
  LIST *symlist = NULL;
  if (init_list(&symlist) != 0 || symlist == NULL) {
    return -1;
  }
  create_symlist(object, &symlist);
  
  int result = proof_gen_object_recursive(symlist, symlist->head);
  
  // Transaktions-Ende: Der Besitzer der Liste räumt auf
  symlist->Ldestr_list(&symlist);
  
  return result;
}

OBJ *gen_ins_obj_next(OBJ *object, ATOM *node, GEN *data) {
  if (object == NULL || data == NULL || (node == NULL && object->size != 0)) {
    return NULL;
  }
  
  // BUGFIX: data ist jetzt ein GEN. Iobj existiert nicht mehr, wir prüfen Igen!
  if (data->typ != TYP_GEN || data->member[TYP_GEN].Instance.Igen == NULL) {
    return NULL;
  }
  
  if (phrase_gen((OBJ *)data) != 0) {
      return NULL; // Signatur ist ungültig
  }
  
  int was_empty = (object->size == 0);
  object = obj_ins_obj_next(object, node, (OBJ *)data);
  if (object) {
    ATOM *inserted = was_empty ? object->head : node->next;
    if (inserted) {
      inserted->type_data = 4;
    }
  }
  return object;
}

// Dasselbe für gen_ins_obj_prev:
OBJ *gen_ins_obj_prev(OBJ *object, ATOM *node, GEN *data) {
  if (object == NULL || data == NULL || (node == NULL && object->size != 0)) {
    return NULL;
  }
  
  if (data->typ != TYP_GEN || data->member[TYP_GEN].Instance.Igen == NULL) {
    return NULL;
  }

  if (phrase_gen((OBJ *)data) != 0) {
      return NULL; 
  }

  int was_empty = (object->size == 0);
  object = obj_ins_obj_prev(object, node, (OBJ *)data);
  if (object) {
    ATOM *inserted = was_empty ? object->head : node->prev;
    if (inserted) {
      inserted->type_data = 4;
    }
  }
  return object;
}
int create__ID(OBJ *ob,char *pattern) {
    if (!ob || !pattern)
	return -1;
    char *new_id = strdup(pattern);
    if (new_id == NULL) {
      return -2;
    }
    if (ob->str_ID != NULL) {
      free(ob->str_ID);
    }
    ob->str_ID = new_id;
    return 0;
}


/**************************
 * M E T O D S  A R R A Y *
 *************************/

static const ARY_VTABLE global_ary_vtable = {.ary_typ_ary = def_arrayARY,
                                             .ary_typ_atom = def_arrayATOM,
                                             .ary_typ_obj = def_arrayOBJ,
                                             .setf_array = setf_array,
                                             .get_by_index = get_index};


int init_array(ARY **array, char *ID) {
  if (array == NULL || ID == NULL) {
    return -1;
  }
  int is_new_core = 0;
  if ((*array) == NULL) {
    *array = init_core();
    if ((*array) == NULL) {
      return -1;
    }
    is_new_core = 1; // Wir haben die Hülle erschaffen
  }

  ARY *ptr_array = *array;
  if (ptr_array->member[TYP_CORE].Instance.Icore == NULL) {
    return -3;
  }

  if (ptr_array->typ != TYP_CORE) {
    return -2;
  }

  switch (ptr_array->member[TYP_CORE].Instance.Icore->signature) {
  case 0xAAAAAAAA: break;      // Typ CORE ---> T
  case 0xBBBBBBBB: return -2;  // Typ OBJ F
  case 0xCCCCCCCC: return 333; // Typ ARY F
  case 0xDDDDDDDD: return 444; // Typ GEN F
  default: return -3;
  }

  char *new_id = strdup(ID);
  if (new_id == NULL) {
    if (is_new_core) {
      destroy_core_(&ptr_array);
      *array = NULL;
    }
    return -4;
  }

  if ((ptr_array->member[TYP_ARY].Instance.Iary = calloc(1, sizeof(ARY_INSTANCE))) == NULL) {
    free(new_id);
    if (is_new_core) {
      destroy_core_(&ptr_array);
      *array = NULL;
    }
    return -5;
  }

  free(ptr_array->str_ID);
  ptr_array->str_ID = new_id;

  ptr_array->typ = TYP_ARY;
  if (is_new_core) {
    ptr_array->head = NULL;
    ptr_array->tail = NULL;
    ptr_array->size = 0;
  }

  ptr_array->contain[TYP_ARY].Method.Marray = &global_ary_vtable;
  ptr_array->member[TYP_ARY].Instance.Iary->signature = 0xCCCCCCCC;
  ptr_array->member[TYP_ARY].Instance.Iary->typ_elements = 0;
  ptr_array->member[TYP_ARY].Instance.Iary->pos_capacity = 0;
  
  *array = ptr_array;
  return 0;
}
ATOM *create_atom(CORE *core, ATOM *old_atom) {
  if (core == NULL || old_atom == NULL) {
    return NULL;
  }
  // FIX: deep_copy_primitive_atom erwartet das Parent-CORE für register_in_sphere!
  return deep_copy_primitive_atom(old_atom, core);
}

OBJ *create_obj(OBJ *old_obj)  {
  if (old_obj == NULL) return NULL;
  OBJ *new_obj = NULL;
  init_obj(&new_obj,"@deep-copy");
  if (new_obj == NULL) {
      return NULL;
  }
  create_deep_copy(old_obj, &new_obj);
  return new_obj;
}

ARY *create_ary(ARY *old_ary) {
  if (old_ary == NULL) return NULL;
  ARY *new_ary = NULL;
  init_array(&new_ary,"@deep-copy");
  if (new_ary == NULL) {
      return NULL;
  }
  create_deep_copy(old_ary, &new_ary);
  return new_ary;
}

//create_gen ()

int def_arrayATOM(ARY **array, int size, ATOM *data) {
    if (array == NULL || *array == NULL || size <= 0 || data == NULL) {
	return -1;
    }
    ARY *ptr_array = *array;
    if (ptr_array->member[TYP_ARY].Instance.Iary == NULL ||
        data->elmt == NULL || data->elmt->head == NULL || data->elmt->head->data == NULL) {
        return -1;
    }
    void **new_pos = calloc((size_t)size, sizeof(void*));
    if (new_pos == NULL) {
        return -2;
    }
    if (ptr_array->member[TYP_ARY].Instance.Iary->pos != NULL) {
        free(ptr_array->member[TYP_ARY].Instance.Iary->pos);
    }
    ptr_array->member[TYP_ARY].Instance.Iary->pos = new_pos;
    ptr_array->member[TYP_ARY].Instance.Iary->pos_capacity = 0;

    ATOM *temp = NULL;
    for (int s = 0; s < size; s++) {
      temp = create_atom((CORE *)ptr_array, data);
      if (temp == NULL || atom_ins_next(ptr_array, ptr_array->tail, temp) <= 0) {
            if (temp) temp->REM_ATOM(&temp);
	    return -2;
      } else {
	    ptr_array->member[TYP_ARY].Instance.Iary->pos[s] = temp;
	    ptr_array->member[TYP_ARY].Instance.Iary->pos_capacity = s + 1;
      }
    }
    switch (*(int *)data->elmt->head->data) {
    case 1:ptr_array->member[TYP_ARY].Instance.Iary->typ_elements = 11;break;
    case 2:ptr_array->member[TYP_ARY].Instance.Iary->typ_elements = 12;break;
    case 3:ptr_array->member[TYP_ARY].Instance.Iary->typ_elements = 13;break;
    case 4:ptr_array->member[TYP_ARY].Instance.Iary->typ_elements = 14;break;
    default : return -2;
    }
    
    *array = ptr_array;
    return 0;
}

int def_arrayOBJ(ARY **array, int size, OBJ *data) {
    if (array == NULL || *array == NULL || size <= 0 || data == NULL) {
	return -1;
    }
    ARY *ptr_array = *array;
    if (ptr_array->member[TYP_ARY].Instance.Iary == NULL) {
        return -1;
    }
    void **new_pos = calloc((size_t)size, sizeof(void*));
    if (new_pos == NULL) {
        return -2;
    }
    if (ptr_array->member[TYP_ARY].Instance.Iary->pos != NULL) {
        free(ptr_array->member[TYP_ARY].Instance.Iary->pos);
    }
    ptr_array->member[TYP_ARY].Instance.Iary->pos = new_pos;
    ptr_array->member[TYP_ARY].Instance.Iary->pos_capacity = 0;

    OBJ *temp = NULL;
    for (int s = 0; s < size; s++) {
        temp = create_obj(data);
        if (temp != NULL) {
            // Vom Original abnabeln: Eigentümer ist ab jetzt ptr_array (Schutz vor Double-Free)
            delink_clone((CORE *)data, (CORE *)temp);
        }
        if (temp == NULL || obj_ins_obj_next(ptr_array, ptr_array->tail, temp) == NULL) {
            if (temp) destroy_core_(&temp);
            return -2;
        } else {
	    ptr_array->member[TYP_ARY].Instance.Iary->pos[s] = temp;
	    ptr_array->member[TYP_ARY].Instance.Iary->pos_capacity = s + 1;
        }
    }
    ptr_array->member[TYP_ARY].Instance.Iary->typ_elements = TYP_OBJ;
    *array = ptr_array;
    return 0;
}

int def_arrayARY(ARY **array, int size, ARY *data) {
    if (array == NULL || *array == NULL || size <= 0 || data == NULL) {
	return -1;
    }
    ARY *ptr_array = *array;
    if (ptr_array->member[TYP_ARY].Instance.Iary == NULL) {
        return -1;
    }
    void **new_pos = calloc((size_t)size, sizeof(void*));
    if (new_pos == NULL) {
        return -2;
    }
    if (ptr_array->member[TYP_ARY].Instance.Iary->pos != NULL) {
        free(ptr_array->member[TYP_ARY].Instance.Iary->pos);
    }
    ptr_array->member[TYP_ARY].Instance.Iary->pos = new_pos;
    ptr_array->member[TYP_ARY].Instance.Iary->pos_capacity = 0;

    ARY *temp = NULL;
    for (int s = 0; s < size; s++) {
        temp = create_ary(data);
        if (temp != NULL) {
            // Vom Original abnabeln: Eigentümer ist ab jetzt ptr_array (Schutz vor Double-Free)
            delink_clone((CORE *)data, (CORE *)temp);
        }
        if (temp == NULL || array_ins_obj_next(ptr_array, ptr_array->tail, temp) == NULL) {
            if (temp) destroy_core_(&temp);
            return -2;
        } else {
	    ptr_array->member[TYP_ARY].Instance.Iary->pos[s] = temp;
	    ptr_array->member[TYP_ARY].Instance.Iary->pos_capacity = s + 1;
        }
    }
    ptr_array->member[TYP_ARY].Instance.Iary->typ_elements = TYP_ARY; 
    *array = ptr_array;
    return 0;
}

// def_genARY () 

void *get_index(ARY *array, int index) {
  if (array == NULL || array->size == 0 || array->typ != TYP_ARY ||
      array->member[TYP_ARY].Instance.Iary == NULL ||
      array->member[TYP_ARY].Instance.Iary->pos == NULL) {
      return NULL;
  }
  ARY_INSTANCE *iary = array->member[TYP_ARY].Instance.Iary;
  int TYP = iary->typ_elements;
  
  if (index < 0 || index >= array->size || index >= iary->pos_capacity)
    return NULL;
  if (TYP > 10) {
    switch (TYP) {
    case 11:return (char **)iary->pos[index];
    case 12:return (int*)iary->pos[index];
    case 13:return (float*)iary->pos[index];
    case 14:return (void*)iary->pos[index]; // SS gen!!!
    }
  }
  switch (TYP) {
  case 0:
    return (CORE *)iary->pos[index];
  case 1:
    return (OBJ *)iary->pos[index];
  case 2:
    return (ARY *)iary->pos[index];
  default:
    return NULL;
    
  }
    
}

/*************************************************************
 * setf_array() :
 * S -> start primitivs
 * $ -> platzhalter d. h. Wert wird nicht verändert
 * %i -> intenger; %f -> float; %s -> string / char %g -> gen
 ************************************************************/

void create_flatlist(CORE *core, LIST **flatlist) {
  if (core == NULL || flatlist == NULL || *flatlist == NULL) return;

  ATOM *current_elmt = core->head;
  // Signalisiere den Beginn eines neuen Scopes / Containers (statischer Marker -> kein Leak)
  (*flatlist)->Lins_node_next(flatlist, (*flatlist)->tail, (void *)SYM_SCOPE);

  while (current_elmt != NULL) {
    if (current_elmt->type_data == 1) { 
      // Primitiv: Schreibe den echten Wert direkt in die flache Liste
      if (current_elmt->elmt && current_elmt->elmt->tail) {
	(*flatlist)->Lins_node_next(flatlist, (*flatlist)->tail, current_elmt->elmt->tail->data);
      }
    } else if (current_elmt->elmt && current_elmt->elmt->head) {
      // Komplexes Objekt/Array (type_data > 1): Rekursiv abtauchen
      CORE *child_core = (CORE*)current_elmt->elmt->head->data;
      if (child_core) {
	create_flatlist(child_core, flatlist);
      }
    }
    current_elmt = current_elmt->next;
  }
}

void create_symlist(OBJ *obj, LIST **symlist) {
  if (obj == NULL || symlist == NULL || *symlist == NULL) {
    return;
  }

  ATOM *current_elmt = obj->head;
  (*symlist)->Lins_node_next(symlist, (*symlist)->tail, (void *)SYM_SCOPE);

  while (current_elmt != NULL) {
    if (current_elmt->type_data == 1) {
      if (current_elmt->elmt && current_elmt->elmt->tail &&
          current_elmt->elmt->head) {
        (*symlist)->Lins_node_next(symlist, (*symlist)->tail,
                                   current_elmt->elmt->head->data);
        (*symlist)->Lins_node_next(symlist, (*symlist)->tail,
                                   current_elmt->elmt->tail->data);
      }
    } 
    // HACKER-SCHUTZ FIX: Wir lassen jetzt OBJ (2) UND ARY (3) in die Rekursion!
    else if (current_elmt->type_data == 2 || current_elmt->type_data == 3) {
      if (current_elmt->elmt != NULL && current_elmt->elmt->head != NULL) {
          CORE *child_core = (CORE *)current_elmt->elmt->head->data;
          if (child_core) {
            (*symlist)->Lins_node_next(symlist, (*symlist)->tail, (void *)SYM_COMPLEX);
            create_symlist(child_core, symlist); 
          }
      }
    }
    current_elmt = current_elmt->next;
  } 
}

/* Interne Symlist-Variante für setf_array: speichert den echten tail-NODE*, damit Mutationen im AST ankommen */
static void create_symlist_mutable(OBJ *obj, LIST **symlist) {
  if (obj == NULL || symlist == NULL || *symlist == NULL) {
    return;
  }

  ATOM *current_elmt = obj->head;
  (*symlist)->Lins_node_next(symlist, (*symlist)->tail, (void *)SYM_SCOPE);

  while (current_elmt != NULL) {
    if (current_elmt->type_data == 1) {
      if (current_elmt->elmt && current_elmt->elmt->tail &&
          current_elmt->elmt->head) {
        (*symlist)->Lins_node_next(symlist, (*symlist)->tail,
                                   current_elmt->elmt->head->data);
        (*symlist)->Lins_node_next(symlist, (*symlist)->tail,
                                   current_elmt->elmt->tail);
      }
    } else if (current_elmt->type_data == 2 || current_elmt->type_data == 3) {
      if (current_elmt->elmt != NULL && current_elmt->elmt->head != NULL) {
          CORE *child_core = (CORE *)current_elmt->elmt->head->data;
          if (child_core) {
            (*symlist)->Lins_node_next(symlist, (*symlist)->tail, (void *)SYM_COMPLEX);
            create_symlist_mutable(child_core, symlist);
          }
      }
    }
    current_elmt = current_elmt->next;
  }
}

/* int setf_obj(OBJ *obj, char *format_str, void *format, ...) {}  wird nicht benötigt !!*/

// HACKER-SCHUTZ 1: Keine void-Pointer als Platzhalter in der Signatur!
int setf_array(ARY *array, char *format_str, ...) {

  if (array == NULL || format_str == NULL) {
    return -1;
  }

  LIST *symlist = NULL;
  if (init_list(&symlist) != 0 || symlist == NULL) {
    return -2;
  }
  create_symlist_mutable((OBJ*)array, &symlist);
  if (symlist->head == NULL && symlist->tail == NULL) {
    symlist->Ldestr_list(&symlist);
    return -2;
  }
  
  int size_args = symlist->size, counter = 0;
  char *ptr_format = format_str;
  NODE *ptr_symlist = symlist->head;
  
  // HACKER-SCHUTZ 2: Saubere Initialisierung der variadischen Liste
  va_list args;
  va_start(args, format_str);

  for (; *ptr_format != '\0' && counter < size_args; ptr_format++, counter++) {
    while (ptr_symlist != NULL) {
      if (ptr_symlist->data == (void *)SYM_COMPLEX) {
        ptr_symlist = ptr_symlist->next;
        continue;
      }
      if (*ptr_format == 'S') {
        ++ptr_format;
        if (ptr_symlist->data == (void *)SYM_SCOPE) {
          ptr_symlist = ptr_symlist->next;
          continue;
        } else {
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return 666;
        }
      }
      break;
    }

    // Sicherheitscheck: Formatende oder Listenende erreicht? (verhindert OOB durch for-Inkrement)
    if (*ptr_format == '\0' || ptr_symlist == NULL || ptr_symlist->next == NULL) break;

    if (*ptr_format == '%') {
      ++ptr_format;
      if (*ptr_format == '\0') {
        va_end(args);
        symlist->Ldestr_list(&symlist);
        return -3;
      }
      if (*ptr_format == '$') {
        // Platzhalter überspringen: Wir müssen Typ UND Wert überspringen (2 Nodes)
        if (ptr_symlist->data == (void *)SYM_SCOPE || ptr_symlist->data == (void *)SYM_COMPLEX) {
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return 666;
        }
        ptr_symlist = ptr_symlist->next->next; 
        continue;
      }
      
      // Zur besseren Lesbarkeit: Typ und echten Wert-Knoten trennen
      NODE *node_type = ptr_symlist;
      NODE *node_value = ptr_symlist->next;
      NODE *real_tail = (NODE *)node_value->data;
      if (node_type->data == NULL ||
          node_type->data == (void *)SYM_SCOPE ||
          node_type->data == (void *)SYM_COMPLEX ||
          real_tail == NULL) {
        va_end(args);
        symlist->Ldestr_list(&symlist);
        return -3;
      }

      switch (*ptr_format) {
      case 'i': {
        int val = va_arg(args, int);
        if (*(int *)node_type->data != ID_INT || real_tail->data == NULL) {
          int *p = malloc(sizeof(int));
          if (!p) { va_end(args); symlist->Ldestr_list(&symlist); return -4; }
          register_in_sphere((CORE *)array, p);
          real_tail->data = p;
        }
        *((int *)node_type->data) = ID_INT;
        *((int *)real_tail->data) = val;
        break;
      }
        
      case 'f': {
        float val = (float)va_arg(args, double);
        if (*(int *)node_type->data != ID_FLT || real_tail->data == NULL) {
          float *p = malloc(sizeof(float));
          if (!p) { va_end(args); symlist->Ldestr_list(&symlist); return -4; }
          register_in_sphere((CORE *)array, p);
          real_tail->data = p;
        }
        *((int *)node_type->data) = ID_FLT;
        *((float *)real_tail->data) = val;
        break;
      }
        
      case 'g':
      case 's': {
        if (*(int*)node_type->data != ID_GEN) {
          *((int *)node_type->data) = ID_STR;
        }
        char *str_val = va_arg(args, char*);
        char *dup = str_val ? strdup(str_val) : NULL;
        if (str_val && !dup) {
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return -4;
        }
        if (dup) {
          register_in_sphere((CORE *)array, dup);
        }
        // Alten Zeiger NICHT direkt free()en, da er über die Sphere verwaltet wird (Schutz vor Double-Free)
        real_tail->data = dup;
        break;
      }
        
      default:
        va_end(args);
        symlist->Ldestr_list(&symlist);
        return -3;
      }
      
      // Da wir Typ und Wert abgearbeitet haben, springen wir 2 Knoten weiter
      ptr_symlist = node_value->next; 
    } else if (*ptr_format == '$' || *ptr_format == '#') {
      // Wenn wir im Formatstring Platzhalter ignorieren, müssen wir sie auch vom va_args Stack räumen!
      (void)va_arg(args, void*);
    }
  }
  
  va_end(args);
  symlist->Ldestr_list(&symlist);
  return 0;
}
// Signatur anpassen: Keine expliziten void* Pointer mehr!
int getf_obj(OBJ *obj, char *format_str, ...) {
  if (obj == NULL || format_str == NULL) {
    return -1;
  }

  LIST *symlist = NULL;
  if (init_list(&symlist) != 0 || symlist == NULL) {
    return -2;
  }
  create_symlist(obj, &symlist); 
  
  if (symlist->head == NULL && symlist->tail == NULL) {
    symlist->Ldestr_list(&symlist);
    return -2;
  }
  
  int size_args = symlist->size, counter = 0;
  char *ptr_format = format_str;
  NODE *ptr_symlist = symlist->head;
  
  va_list args;
  va_start(args, format_str);

  int val_format_str = 0; 
  
  for (; *ptr_format != '\0' && counter < size_args; ptr_format++, counter++) {
    while (ptr_symlist != NULL) {
      
      // BUGFIX: ZUERST nach '#' suchen und überspringen!
      if (ptr_symlist->data == (void *)SYM_COMPLEX) {
        ptr_symlist = ptr_symlist->next;
        continue;
      }

      // DANN erst das 'S' abgleichen
      if (*ptr_format == 'S') {
        ++ptr_format;
        if (ptr_symlist->data == (void *)SYM_SCOPE) {
          ptr_symlist = ptr_symlist->next;
          continue;
        } else {
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return 666;
        }
      }
      
      break;
    }
	
    // Sicherheitscheck für Formatende oder Listenende
    if (*ptr_format == '\0' || ptr_symlist == NULL || ptr_symlist->next == NULL) break;

    if (*ptr_format == '%') {
      ++ptr_format;
      if (*ptr_format == '\0') {
        va_end(args);
        symlist->Ldestr_list(&symlist);
        return -6;
      }
      if (*ptr_format == '$') {
        // Platzhalter: Wir überspringen in der Liste Typ UND Wert (2 Nodes)
        if (ptr_symlist->data == (void *)SYM_SCOPE || ptr_symlist->data == (void *)SYM_COMPLEX) {
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return 666;
        }
        ptr_symlist = ptr_symlist->next->next;
        continue;
      }
      
      NODE *node_type = ptr_symlist;
      NODE *node_value = ptr_symlist->next;
      if (node_type->data == NULL ||
          node_type->data == (void *)SYM_SCOPE ||
          node_type->data == (void *)SYM_COMPLEX) {
        va_end(args);
        symlist->Ldestr_list(&symlist);
        return -5;
      }

      switch (*ptr_format) {
      case 'g':
      case 's':
        val_format_str = ID_STR;
        if (val_format_str != *(int *)node_type->data) {
          // HACKER-SCHUTZ: Format-String niemals überschreiben! Abbruch.
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return -5; 
        } else {
          char **target = va_arg(args, char **);
          if (target != NULL) {
            if (*target != NULL) {
              free(*target);
              *target = NULL;
            }
            *target = node_value->data ? strdup((char*)node_value->data) : NULL;
          }
        }
        break;
        
      case 'i':
        val_format_str = ID_INT;
        if (val_format_str != *(int *)node_type->data || node_value->data == NULL) {
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return -5;
        } else {
          // Wir holen uns die ZIELADRESSE vom Stack und schreiben dort rein
          int *target = va_arg(args, int *);
          if (target != NULL) *target = *((int*)node_value->data);
        }
        break;
        
      case 'f':
        val_format_str = ID_FLT;
        if (val_format_str != *(int *)node_type->data || node_value->data == NULL) {
          va_end(args);
          symlist->Ldestr_list(&symlist);
          return -5;
        } else {
          float *target = va_arg(args, float *);
          if (target != NULL) *target = *((float *)node_value->data);
        }
        break;
        
      default:
        va_end(args);
        symlist->Ldestr_list(&symlist);
        return -6;
      }
      ptr_symlist = node_value->next;
      
    } else if (*ptr_format == '$' || *ptr_format == '#') {
      // Unbenutzte Parameter sicher vom Stack ignorieren
      (void)va_arg(args, void*);
    }
  }
  
  va_end(args);
  symlist->Ldestr_list(&symlist);
  return 0;
}

// ====================================================================
// ===================== AB HIER WIRD ES KRASS ========================
// ====================================================================

void append_to_string(char **dest, size_t *current_size, const char *src) {
    if (!dest || !current_size || !src) return;
    size_t src_len = strlen(src);
    size_t dest_len = *dest ? strlen(*dest) : 0;
    
    if (dest_len + src_len + 1 > *current_size) {
        size_t new_size = (*current_size * 2) + src_len + 1;
        char *new_dest = realloc(*dest, new_size);
        if (!new_dest) return;
        *dest = new_dest;
        *current_size = new_size;
    }
    
    if (dest_len == 0) {
        (*dest)[0] = '\0';
    }
    memcpy(*dest + dest_len, src, src_len + 1);
}

static void append_json_escaped(char **dest, size_t *current_size, const char *str) {
    append_to_string(dest, current_size, "\"");
    if (!str) {
        append_to_string(dest, current_size, "\"");
        return;
    }
    const char *p = str;
    while (*p) {
        char esc[8];
        unsigned char c = (unsigned char)*p;
        switch (c) {
        case '"':  append_to_string(dest, current_size, "\\\""); break;
        case '\\': append_to_string(dest, current_size, "\\\\"); break;
        case '\b': append_to_string(dest, current_size, "\\b"); break;
        case '\f': append_to_string(dest, current_size, "\\f"); break;
        case '\n': append_to_string(dest, current_size, "\\n"); break;
        case '\r': append_to_string(dest, current_size, "\\r"); break;
        case '\t': append_to_string(dest, current_size, "\\t"); break;
        default:
            if (c < 0x20) {
                snprintf(esc, sizeof(esc), "\\u%04x", c);
                append_to_string(dest, current_size, esc);
            } else {
                esc[0] = (char)c;
                esc[1] = '\0';
                append_to_string(dest, current_size, esc);
            }
            break;
        }
        p++;
    }
    append_to_string(dest, current_size, "\"");
}

void obj_to_json_recursive(OBJ *obj, char **buffer, size_t *buffer_size, size_t *offset) {
    if (!buffer || !buffer_size || !offset) return;
    if (obj == NULL) {
        append_to_string(buffer, buffer_size, "null");
        *offset = *buffer ? strlen(*buffer) : 0;
        return;
    }

    // 1. Array-Erkennung: Wir prüfen den echten Core-Typ
    int is_array = (obj->typ == TYP_ARY);

    // 2. Formatierung anpassen: Eckige Klammern für Arrays
    if (is_array) {
        append_to_string(buffer, buffer_size, "[");
    } else {
        append_to_string(buffer, buffer_size, "{");
    }
    *offset = *buffer ? strlen(*buffer) : 0;

    ATOM *current_atom = obj->head;
    while (current_atom != NULL) {
        
        // 3. Keys NUR drucken, wenn es KEIN Array ist
        // (verhindert, dass interne Platzhalter wie "@ary_el" im JSON landen)
        if (!is_array) {
            const char *key = (current_atom->elmt && current_atom->elmt->name_value)
                                  ? current_atom->elmt->name_value
                                  : "unknown";
            append_json_escaped(buffer, buffer_size, key);
            append_to_string(buffer, buffer_size, ": ");
        }

        if (current_atom->type_data == 1) {
            if (!current_atom->elmt || !current_atom->elmt->head ||
                !current_atom->elmt->head->data || !current_atom->elmt->tail) {
                append_to_string(buffer, buffer_size, "null");
            } else {
                int token = *(int*)current_atom->elmt->head->data;
                void *data = current_atom->elmt->tail->data;
                char temp_buffer[128];

                switch (token) {
                case ID_STR:
                    if (data != NULL) {
                        append_json_escaped(buffer, buffer_size, (const char*)data);
                    } else {
                        append_to_string(buffer, buffer_size, "null");
                    }
                    break;
                case ID_INT:
                    if (data != NULL) {
                        snprintf(temp_buffer, sizeof(temp_buffer), "%d", *(int*)data);
                        append_to_string(buffer, buffer_size, temp_buffer);
                    } else {
                        append_to_string(buffer, buffer_size, "null");
                    }
                    break;
                case ID_FLT:
                    if (data != NULL) {
                        snprintf(temp_buffer, sizeof(temp_buffer), "%f", *(float*)data);
                        append_to_string(buffer, buffer_size, temp_buffer);
                    } else {
                        append_to_string(buffer, buffer_size, "null");
                    }
                    break;
                case ID_GEN:
                    snprintf(temp_buffer, sizeof(temp_buffer), "\"native_code_ptr(%p)\"", data);
                    append_to_string(buffer, buffer_size, temp_buffer);
                    break;
                default:
                    append_to_string(buffer, buffer_size, "null");
                    break;
                }
            }
        // 4. Rekursion für Objekte (2), Arrays (3) und GEN-Objekte (4) erlauben
        } else if (current_atom->type_data == 2 || current_atom->type_data == 3 || current_atom->type_data == 4) {
            OBJ *child_obj = (current_atom->elmt && current_atom->elmt->head)
                                 ? (OBJ*)current_atom->elmt->head->data
                                 : NULL;
            obj_to_json_recursive(child_obj, buffer, buffer_size, offset);
        } else {
            append_to_string(buffer, buffer_size, "null");
        }

        current_atom = current_atom->next;
        if (current_atom != NULL) {
            append_to_string(buffer, buffer_size, ", ");
        }
    }

    // 5. Array-Klammer wieder richtig schließen
    if (is_array) {
        append_to_string(buffer, buffer_size, "]");
    } else {
        append_to_string(buffer, buffer_size, "}");
    }
    *offset = *buffer ? strlen(*buffer) : 0;
}

char* obj_to_json_string(OBJ *obj) {
    size_t buffer_size = 1024;
    char *buffer = malloc(buffer_size);
    if (!buffer) return NULL;
    buffer[0] = '\0';
    
    size_t offset = 0;
    obj_to_json_recursive(obj, &buffer, &buffer_size, &offset);
    
    return buffer; 
}


// --- SICHERER PARSER ---

// Hilfsfunktion: Überspringt NUR echte Whitespaces, keine Syntax-Zeichen!
void skip_whitespace(const char **str) {
    while (**str && isspace((unsigned char)**str)) {
        (*str)++;
    }
}

// Hilfsfunktion: Extrahiert Strings (Keys oder Werte)
char* parse_json_string(const char **str) {
    if (!str || !*str) return NULL;
    skip_whitespace(str);
    if (**str != '"') return NULL;
    (*str)++; // Überspringe öffnendes '"'
    
    const char *start = *str;
    while (**str && **str != '"') {
        if (**str == '\\') {
            if (*(*str + 1) == '\0') {
                return NULL; // Abgeschnittene Escape-Sequenz
            }
            (*str) += 2; // Escaped Zeichen (\") sicher übergehen
        } else {
            (*str)++;
        }
    }

    // Unterminierter String ohne schließendes '"' ist ein Syntaxfehler
    if (**str != '"') return NULL;
    
    size_t raw_len = (size_t)(*str - start);
    char *res = malloc(raw_len + 1);
    if (!res) return NULL;

    size_t out = 0;
    for (size_t i = 0; i < raw_len; i++) {
        if (start[i] == '\\' && (i + 1) < raw_len) {
            i++;
            switch (start[i]) {
            case '"':  res[out++] = '"'; break;
            case '\\': res[out++] = '\\'; break;
            case '/':  res[out++] = '/'; break;
            case 'b':  res[out++] = '\b'; break;
            case 'f':  res[out++] = '\f'; break;
            case 'n':  res[out++] = '\n'; break;
            case 'r':  res[out++] = '\r'; break;
            case 't':  res[out++] = '\t'; break;
            default:   res[out++] = start[i]; break;
            }
        } else {
            res[out++] = start[i];
        }
    }
    res[out] = '\0';
    
    (*str)++; // Überspringe schließendes '"'
    return res;
}

// Strenger JSON-Zahlen-Parser nach RFC 8259
static int parse_json_number(const char **str, int *is_float, int *out_int, float *out_flt) {
    const char *p = *str;
    const char *start = p;
    *is_float = 0;

    if (*p == '-') p++;
    if (!isdigit((unsigned char)*p)) return -5;

    if (*p == '0') {
        p++;
        if (isdigit((unsigned char)*p)) return -5; // Keine führenden Nullen wie 01
    } else {
        while (isdigit((unsigned char)*p)) p++;
    }

    if (*p == '.') {
        *is_float = 1;
        p++;
        if (!isdigit((unsigned char)*p)) return -5; // Nach '.' muss mind. 1 Ziffer folgen
        while (isdigit((unsigned char)*p)) p++;
    }

    if (*p == 'e' || *p == 'E') {
        *is_float = 1;
        p++;
        if (*p == '+' || *p == '-') p++;
        if (!isdigit((unsigned char)*p)) return -5; // Nach Exponent muss mind. 1 Ziffer folgen
        while (isdigit((unsigned char)*p)) p++;
    }

    // Kein weiteres Zahlen-/Punktzeichen unmittelbar angehängt (z.B. 1.2.3)
    if (*p == '.' || *p == '-' || *p == '+') return -5;

    char *endptr = NULL;
    if (*is_float) {
        *out_flt = strtof(start, &endptr);
    } else {
        *out_int = (int)strtol(start, &endptr, 10);
    }
    if (endptr != p) return -5;

    *str = p;
    return 0;
}

// HACKER-SCHUTZ: Maximales Nesting-Level definieren
#define MAX_JSON_DEPTH 128
int json_string_to_core_recursive(const char **str, CORE **target_core, int depth) {
    if (!str || !*str || !target_core) return -1;
    if (depth > MAX_JSON_DEPTH) return -99; 
    
    skip_whitespace(str);
    if (!**str) return -1;

    // ================= OBJEKT PARSEN =================
    if (**str == '{') {
        (*str)++; 
        
        OBJ *obj = (OBJ*)*target_core;
        if (obj == NULL) {
            if (init_obj(&obj, "PARSED_OBJ") != 0 || obj == NULL) return -10;
            *target_core = (CORE*)obj;
        }

        int closed = 0;
        int expect_entry = 0;
        while (**str) {
            skip_whitespace(str);
            if (**str == '}') {
                if (expect_entry) return -4; // Trailing Comma verboten
                (*str)++;
                closed = 1;
                break;
            }

            char *key = parse_json_string(str);
            if (!key) return -2;

            skip_whitespace(str);
            if (**str != ':') {
                free(key);
                return -3; 
            }
            (*str)++; 
            skip_whitespace(str);

            if (**str == '{') {
                OBJ *child_obj = NULL;
                int res = json_string_to_core_recursive(str, (CORE**)&child_obj, depth + 1);
                if (res != 0) {
                    if (child_obj) destroy_core_((CORE**)&child_obj);
                    free(key);
                    return res;
                }
                if (obj->contain[TYP_OBJ].Method.Mobject->obj_next(obj, obj->tail, child_obj) == NULL || obj->tail == NULL) {
                    destroy_core_((CORE**)&child_obj);
                    free(key);
                    return -10;
                }
                obj->tail->elmt->Lstr_id(&obj->tail->elmt, key);

            } else if (**str == '[') {
                ARY *child_ary = NULL;
                int res = json_string_to_core_recursive(str, (CORE**)&child_ary, depth + 1);
                if (res != 0) {
                    if (child_ary) destroy_core_((CORE**)&child_ary);
                    free(key);
                    return res;
                }
                if (obj->contain[TYP_OBJ].Method.Mobject->array_next(obj, obj->tail, child_ary) == NULL || obj->tail == NULL) {
                    destroy_core_((CORE**)&child_ary);
                    free(key);
                    return -10;
                }
                obj->tail->elmt->Lstr_id(&obj->tail->elmt, key);

            } else if (**str == '"') {
                char *val_str = parse_json_string(str);
                if (!val_str) { free(key); return -2; }
                ATOM *a_str = init_atom();
                if (!a_str) { free(val_str); free(key); return -10; }
                if (a_str->SETF_ATOM(a_str, ID_STR, key, val_str) != 0) {
                    a_str->REM_ATOM(&a_str);
                    free(val_str);
                    free(key);
                    return -10;
                }
                register_in_sphere(*target_core, val_str);
                if (obj->contain[TYP_OBJ].Method.Mobject->atom_next(obj, obj->tail, a_str) <= 0) {
                    a_str->REM_ATOM(&a_str);
                    free(key);
                    return -10;
                }
            } else if (isdigit((unsigned char)**str) || **str == '-') {
                int is_float = 0, parsed_int = 0;
                float parsed_flt = 0.0f;
                if (parse_json_number(str, &is_float, &parsed_int, &parsed_flt) != 0) {
                    free(key);
                    return -5;
                }
                
                ATOM *a_num = init_atom();
                if (!a_num) { free(key); return -10; }
                if (is_float) {
                    float *val_flt = malloc(sizeof(float));
                    if (!val_flt) { a_num->REM_ATOM(&a_num); free(key); return -10; }
                    *val_flt = parsed_flt;
                    if (a_num->SETF_ATOM(a_num, ID_FLT, key, val_flt) != 0) {
                        a_num->REM_ATOM(&a_num);
                        free(val_flt);
                        free(key);
                        return -10;
                    }
                    register_in_sphere(*target_core, val_flt);
                } else {
                    int *val_int = malloc(sizeof(int));
                    if (!val_int) { a_num->REM_ATOM(&a_num); free(key); return -10; }
                    *val_int = parsed_int;
                    if (a_num->SETF_ATOM(a_num, ID_INT, key, val_int) != 0) {
                        a_num->REM_ATOM(&a_num);
                        free(val_int);
                        free(key);
                        return -10;
                    }
                    register_in_sphere(*target_core, val_int);
                }
                if (obj->contain[TYP_OBJ].Method.Mobject->atom_next(obj, obj->tail, a_num) <= 0) {
                    a_num->REM_ATOM(&a_num);
                    free(key);
                    return -10;
                }
            } else {
                free(key);
                return -5;
            }
            
            free(key);
            expect_entry = 0;

            skip_whitespace(str);
            if (**str == ',') {
                (*str)++;
                expect_entry = 1;
            } else if (**str != '}') {
                return -4; 
            }
        }
        return closed ? 0 : -4;
    }
    
    // ================= ARRAY PARSEN =================
    else if (**str == '[') {
        (*str)++; 
        
        ARY *ary = (ARY*)*target_core;
        if (ary == NULL) {
            if (init_array(&ary, "PARSED_ARY") != 0 || ary == NULL) return -10;
            *target_core = (CORE*)ary;
        }

        int closed = 0;
        int expect_entry = 0;
        while (**str) {
            skip_whitespace(str);
            if (**str == ']') {
                if (expect_entry) return -4; // Trailing Comma verboten
                (*str)++;
                closed = 1;
                break;
            }

            if (**str == '{') {
                OBJ *child_obj = NULL;
                int res = json_string_to_core_recursive(str, (CORE**)&child_obj, depth + 1);
                if (res != 0) {
                    if (child_obj) destroy_core_((CORE**)&child_obj);
                    return res;
                }
                if (obj_ins_obj_next((OBJ*)ary, ((OBJ*)ary)->tail, child_obj) == NULL) {
                    destroy_core_((CORE**)&child_obj);
                    return -10;
                }

            } else if (**str == '[') {
                ARY *child_ary = NULL;
                int res = json_string_to_core_recursive(str, (CORE**)&child_ary, depth + 1);
                if (res != 0) {
                    if (child_ary) destroy_core_((CORE**)&child_ary);
                    return res;
                }
                if (array_ins_obj_next((OBJ*)ary, ((OBJ*)ary)->tail, child_ary) == NULL) {
                    destroy_core_((CORE**)&child_ary);
                    return -10;
                }

            } else if (**str == '"') {
                char *val_str = parse_json_string(str);
                if (!val_str) return -2;
                ATOM *a_str = init_atom();
                if (!a_str) { free(val_str); return -10; }
                if (a_str->SETF_ATOM(a_str, ID_STR, "@ary_el", val_str) != 0) {
                    a_str->REM_ATOM(&a_str);
                    free(val_str);
                    return -10;
                }
                register_in_sphere(*target_core, val_str);
                if (atom_ins_next((OBJ*)ary, ((OBJ*)ary)->tail, a_str) <= 0) {
                    a_str->REM_ATOM(&a_str);
                    return -10;
                }

            } else if (isdigit((unsigned char)**str) || **str == '-') {
                int is_float = 0, parsed_int = 0;
                float parsed_flt = 0.0f;
                if (parse_json_number(str, &is_float, &parsed_int, &parsed_flt) != 0) {
                    return -5;
                }
                
                ATOM *a_num = init_atom();
                if (!a_num) return -10;
                if (is_float) {
                    float *val_flt = malloc(sizeof(float));
                    if (!val_flt) { a_num->REM_ATOM(&a_num); return -10; }
                    *val_flt = parsed_flt;
                    if (a_num->SETF_ATOM(a_num, ID_FLT, "@ary_el", val_flt) != 0) {
                        a_num->REM_ATOM(&a_num);
                        free(val_flt);
                        return -10;
                    }
                    register_in_sphere(*target_core, val_flt);
                } else {
                    int *val_int = malloc(sizeof(int));
                    if (!val_int) { a_num->REM_ATOM(&a_num); return -10; }
                    *val_int = parsed_int;
                    if (a_num->SETF_ATOM(a_num, ID_INT, "@ary_el", val_int) != 0) {
                        a_num->REM_ATOM(&a_num);
                        free(val_int);
                        return -10;
                    }
                    register_in_sphere(*target_core, val_int);
                }
                if (atom_ins_next((OBJ*)ary, ((OBJ*)ary)->tail, a_num) <= 0) {
                    a_num->REM_ATOM(&a_num);
                    return -10;
                }
            } else {
                return -5;
            }

            expect_entry = 0;
            skip_whitespace(str);
            if (**str == ',') {
                (*str)++;
                expect_entry = 1;
            } else if (**str != ']') {
                return -4;
            }
        }
        return closed ? 0 : -4;
    }

    return -5; 
}

// Die offizielle API-Wrapper-Funktion
int json_string_to_obj(const char **str, OBJ **target_obj) {
    if (!str || !*str || !target_obj) return -1;
    int created = (*target_obj == NULL);
    int res = json_string_to_core_recursive(str, (CORE**)target_obj, 0);
    if (res != 0 && created && *target_obj != NULL) {
        destroy_core_((CORE**)target_obj);
    }
    return res;
}


int update_atom_value(OBJ *obj, const char *str_key, int new_token, void *new_ptr_data) {
    if (obj == NULL || str_key == NULL || new_ptr_data == NULL) return -1;
    if (new_token < 1 || new_token > 4) return -2;

    ATOM *current = obj->head;
    while (current != NULL) {
        if (current->elmt && current->elmt->name_value &&
            strcmp(current->elmt->name_value, str_key) == 0) {
            if (current->type_data == 1 && current->elmt->head &&
                current->elmt->head->data && current->elmt->tail) {
                register_in_sphere((CORE*)obj, new_ptr_data);
                *(int*)current->elmt->head->data = new_token;
                current->elmt->tail->data = new_ptr_data;
                return 0; 
            }
        }
        current = current->next;
    }
    
    // Fallback: Als neues Atom anhängen
    ATOM *new_atom = init_atom();
    if (!new_atom) return -3;
    if (new_atom->SETF_ATOM(new_atom, new_token, (char*)str_key, new_ptr_data) != 0) {
        new_atom->REM_ATOM(&new_atom);
        return -2;
    }
    if (!obj->contain[TYP_OBJ].Method.Mobject ||
        obj->contain[TYP_OBJ].Method.Mobject->atom_next(obj, obj->tail, new_atom) <= 0) {
        new_atom->REM_ATOM(&new_atom);
        return -3;
    }
    register_in_sphere((CORE*)obj, new_ptr_data);
    return 1;
}


/************************
 * M E T H O D S  G E N *
 ***********************/

// Die global definierte V-Table für GEN (Methoden-Container)
static const GEN_VTABLE global_gen_vtable = {
    .run_gen = run_gen,
    .load_gen = load_gen,
    .objectivate_gen = objectivate_gen
};

int init_gen(OBJ **genobject) {
    // 1. POINTER-SICHERHEIT: Existiert der Doppelpointer und das Objekt?
    if (genobject == NULL || *genobject == NULL) {
      return -1;
    }

    OBJ *ptr_gen = *genobject;

    // 2. STRUKTUR-CHECK: Hat das Objekt bereits Atome geladen?
    if (ptr_gen->size == 0) {
      return -2;
    } 
 
    // 3. TYP-CHECK (BUGFIX): Die Signatur liegt in der Instanz (Iobj), nicht in der Methode![cite: 1, 3]
    if (ptr_gen->member[TYP_OBJ].Instance.Iobj == NULL || 
	ptr_gen->member[TYP_OBJ].Instance.Iobj->signature != 0xBBBBBBBB) {
      return -3;
    }

    if (ptr_gen->contain[TYP_CORE].Method.Mcore == NULL) {
      return -4;
    }

    // 4. DOWNCAST ZUM CORE: Wir werfen die OBJ_INSTANCE restlos aus dem RAM.[cite: 1, 3]
    ptr_gen = (OBJ *)ptr_gen->contain[TYP_CORE].Method.Mcore->downcast_core(ptr_gen, TYP_OBJ);
    if (ptr_gen == NULL) {
      return -4;
    }

    // 5. CORE-VERIFIZIERUNG: Ist es jetzt wirklich ein sauberer CORE?[cite: 1, 3]
    if (ptr_gen->member[TYP_CORE].Instance.Icore == NULL || 
        ptr_gen->member[TYP_CORE].Instance.Icore->signature != 0xAAAAAAAA) {
      return -666;
    }

    // 6. ALLOKATION DER GEN_INSTANCE (Daten-Container)
    if ((ptr_gen->member[TYP_GEN].Instance.Igen = calloc(1, sizeof(GEN_INSTANCE))) == NULL) {
      return -5;
    }

    // 7. V-TABLE UND TYP VERKNÜPFEN
    ptr_gen->typ = TYP_GEN;
    ptr_gen->member[TYP_GEN].Instance.Igen->signature = 0xDDDDDDDD; // Zwingend 0xDDDDDDDD für downcast_core_!
    ptr_gen->contain[TYP_GEN].Method.Mgen = &global_gen_vtable;

    // 8. INTERNE VARIABLEN INITIALISIEREN (mit Rollback bei Fehler)
    ptr_gen->member[TYP_GEN].Instance.Igen->ret = init_atom();
    if (ptr_gen->member[TYP_GEN].Instance.Igen->ret == NULL) {
        free(ptr_gen->member[TYP_GEN].Instance.Igen);
        ptr_gen->member[TYP_GEN].Instance.Igen = NULL;
        ptr_gen->contain[TYP_GEN].Method.Mgen = NULL;
        ptr_gen->typ = TYP_CORE;
        return -6;
    }

    if ((ptr_gen->member[TYP_GEN].Instance.Igen->gen_method = calloc(1, sizeof(Cmethod))) == NULL) {
        // Speicher-Rollback: Ret-Atom wieder zerstören, bevor wir abbrechen
        ptr_gen->member[TYP_GEN].Instance.Igen->ret->REM_ATOM(&ptr_gen->member[TYP_GEN].Instance.Igen->ret);
        free(ptr_gen->member[TYP_GEN].Instance.Igen);
        ptr_gen->member[TYP_GEN].Instance.Igen = NULL;
        ptr_gen->contain[TYP_GEN].Method.Mgen = NULL;
        ptr_gen->typ = TYP_CORE;
        return -7;
    }

    // 9. STANDARDWERTE SETZEN
    ptr_gen->member[TYP_GEN].Instance.Igen->gen_method->size_paras = 0;
    ptr_gen->member[TYP_GEN].Instance.Igen->gen_method->typ_return = -1;
    ptr_gen->member[TYP_GEN].Instance.Igen->gen_method->name_value = NULL;
    ptr_gen->member[TYP_GEN].Instance.Igen->gen_method->func = NULL;

    *genobject = ptr_gen;
    return 0;
}

int load_gen(GEN **genobject) {
    if (genobject == NULL || *genobject == NULL) return -1;
    GEN *ptr_gen = *genobject;

    if (ptr_gen->member[TYP_GEN].Instance.Igen == NULL || 
        ptr_gen->member[TYP_GEN].Instance.Igen->gen_method == NULL) {
        return -2;
    }

    Cmethod *method = ptr_gen->member[TYP_GEN].Instance.Igen->gen_method;

    // 1. AST nach Konfiguration absuchen
    ATOM *curr = ptr_gen->head;
    while (curr != NULL) {
        if (curr->type_data == 1 && curr->elmt && curr->elmt->name_value &&
            curr->elmt->tail && curr->elmt->tail->data) {
            if (strcmp(curr->elmt->name_value, "@name") == 0) {
                char *dup = strdup((char*)curr->elmt->tail->data);
                if (!dup) return -3;
                if (method->name_value) free(method->name_value);
                method->name_value = dup;
            } else if (strcmp(curr->elmt->name_value, "@lib") == 0) {
                char *dup = strdup((char*)curr->elmt->tail->data);
                if (!dup) return -3;
                if (method->lib_path) free(method->lib_path);
                method->lib_path = dup;
            } else if (strcmp(curr->elmt->name_value, "@plugin") == 0) {
                char *dup = strdup((char*)curr->elmt->tail->data);
                if (!dup) return -3;
                if (method->plugin_name) free(method->plugin_name);
                method->plugin_name = dup;
            }
        }
        curr = curr->next;
    }

    if (!method->name_value) return -5; // Ohne Funktionsnamen geht nichts

    // 1b. SICHERHEITS-POLICY: Daten aus dem Netz duerfen nicht beliebigen Code laden.
    const c2json_policy *policy = ptr_gen->member[TYP_GEN].Instance.Igen->policy;
    int has_lib = method->lib_path != NULL && strlen(method->lib_path) > 0;
    if (!c2json_policy_check_symbol(policy, method->name_value, has_lib)) {
        fprintf(stderr, "[load_gen] Policy: Symbol '%s' nicht erlaubt\n", method->name_value);
        return -8;
    }
    if (has_lib) {
        char *safe_path = c2json_policy_resolve_lib(policy, method->lib_path);
        if (!safe_path) {
            fprintf(stderr, "[load_gen] Policy: Bibliothek '%s' nicht erlaubt\n", method->lib_path);
            return -9;
        }
        free(method->lib_path);
        method->lib_path = safe_path; // ab jetzt der aufgeloeste, gepruefte Pfad
    }
    
    // 2. Das "alte manuelle" Laden über dlopen / dlsym
    void *handle = NULL;
    
    if (method->lib_path != NULL && strlen(method->lib_path) > 0) {
        // Externe .so Datei laden
        handle = dlopen(method->lib_path, RTLD_LAZY);
        if (!handle) {
            fprintf(stderr, "[load_gen] Error dlopen (%s): %s\n", method->lib_path, dlerror());
            return -6;
        }
    } else {
        // Suche im eigenen Hauptprogramm (erfordert -rdynamic Flag beim gcc)
        handle = dlopen(NULL, RTLD_LAZY);
        if (!handle) {
            fprintf(stderr, "[load_gen] Error dlopen (Main Program): %s\n", dlerror());
            return -6;
        }
    }

    // 3. Den Pointer zur Funktion über dlsym binden
    dlerror(); // Fehler-Buffer löschen
    method->func = (void*)dlsym(handle, method->name_value);
    
    char *err = dlerror();
    if (err != NULL) {
        fprintf(stderr, "[load_gen] Error dlsym (%s): %s\n", method->name_value, err);
        method->func = NULL;
        dlclose(handle);
        return -7;
    }

    if (method->owns_dl_handle && method->dl_handle) {
        dlclose(method->dl_handle);
    }
    method->dl_handle = handle;
    method->owns_dl_handle = 1;

    return 0; // Erfolgreich geladen und gebunden!
}

int run_gen(GEN *gen, const char *name) {
    // 1. HARTER SICHERHEITSCHECK
    if (gen == NULL || name == NULL) {
        return -1;
    }
    
    if (gen->member[TYP_GEN].Instance.Igen == NULL || 
        gen->member[TYP_GEN].Instance.Igen->signature != 0xDDDDDDDD) {
        return -2;
    }

    Cmethod *genM = gen->member[TYP_GEN].Instance.Igen->gen_method;
    if (genM == NULL || genM->func == NULL) {
        return -3; // Keine Waffe geladen
    }

    // 2. IDENTITÄTS-PRÜFUNG: Soll wirklich diese Funktion ausgeführt werden?
    if (genM->name_value == NULL || strcmp(genM->name_value, name) != 0) {
        return -4; // Namens-Mismatch (Schutz vor fehlerhaftem Aufruf)
    }

    ATOM *ptr_ret = gen->member[TYP_GEN].Instance.Igen->ret;
    if (ptr_ret == NULL || ptr_ret->SETF_ATOM == NULL) {
        return -5;
    }

    char *name_value = "return-value";
    void *old_ret = (ptr_ret->elmt && ptr_ret->elmt->tail) ? ptr_ret->elmt->tail->data : NULL;

    // 3. EXECUTION & ISOLATION (Der Cast und die Speichersicherheit)
    switch (genM->typ_return) {
        
        case ID_STR: { // Eigener Scope für Variablen-Deklaration
            char **(*func_str)(GEN *) = (char ** (*)(GEN *)) genM->func;
            char **raw_result = func_str(gen);
            
            if (!raw_result || !*raw_result) return -6;
            
            // strdup rettet den String auf den Heap, entkoppelt von der .so Library
            char *safe_str = strdup(*raw_result);
            if (!safe_str) return -7;
            int rc = ptr_ret->SETF_ATOM(ptr_ret, ID_STR, name_value, safe_str);
            if (rc != 0) {
                free(safe_str);
                return rc;
            }
            if (old_ret) free(old_ret);
            return 0;
        }
        
        case ID_INT: {
            int *(*func_int)(GEN *) = (int *(*)(GEN *)) genM->func;
            int *raw_result = func_int(gen);
            
            if (!raw_result) return -6;
            
            // Frischer Heap-Speicher für den Garbage Collector
            int *safe_int = malloc(sizeof(int));
            if (!safe_int) return -7;
            *safe_int = *raw_result;
            
            int rc = ptr_ret->SETF_ATOM(ptr_ret, ID_INT, name_value, safe_int);
            if (rc != 0) {
                free(safe_int);
                return rc;
            }
            if (old_ret) free(old_ret);
            return 0;
        }
        
        case ID_FLT: {
            float *(*func_float)(GEN *) = (float *(*)(GEN *)) genM->func;
            float *raw_result = func_float(gen);
            
            if (!raw_result) return -6;
            
            // Frischer Heap-Speicher
            float *safe_flt = malloc(sizeof(float));
            if (!safe_flt) return -7;
            *safe_flt = *raw_result;
            
            int rc = ptr_ret->SETF_ATOM(ptr_ret, ID_FLT, name_value, safe_flt);
            if (rc != 0) {
                free(safe_flt);
                return rc;
            }
            if (old_ret) free(old_ret);
            return 0;
        }
        
        default:
            return -8; // Unbekannter Return-Typ
    }
}

int objectivate_gen(GEN **genobject) {
    if (genobject == NULL || *genobject == NULL) {
        return -1;
    }

    GEN *ptr_gen = *genobject;

    // 1. SIGNATUR-CHECK DER HÜLLE
    if (ptr_gen->member[TYP_GEN].Instance.Igen == NULL || 
        ptr_gen->member[TYP_GEN].Instance.Igen->signature != 0xDDDDDDDD) {
        return -2; // Das ist kein gültiges GEN-Objekt
    }

    // 2. DER QUARANTÄNE-CHECK (Homoikonizität)
    if (phrase_gen((OBJ *)ptr_gen) != 0) {
        return -3; // Payload ist fehlerhaft oder bösartig -> Abbruch!
    }

    // 3. DYNAMISCHES LADEN DER FUNKTION
    if (ptr_gen->contain[TYP_GEN].Method.Mgen == NULL ||
        ptr_gen->contain[TYP_GEN].Method.Mgen->load_gen == NULL ||
        ptr_gen->contain[TYP_GEN].Method.Mgen->load_gen(genobject) != 0) {
        return -4; // Wrapper-Funktion konnte in der .so nicht gefunden werden
    }

    // Das System ist jetzt scharfgeschaltet.
    return 0;
}

int bind_gen_payload(GEN *payload) {
    if (!payload || !payload->member[TYP_GEN].Instance.Igen ||
        !payload->member[TYP_GEN].Instance.Igen->gen_method) return -1;
    if (payload->head == NULL || payload->head->type_data != 1 ||
        payload->head->elmt == NULL || payload->head->elmt->head == NULL ||
        payload->head->elmt->head->data == NULL) return -2;

    int expected_return_type = *(int*)payload->head->elmt->head->data;
    
    int param_count = 0;
    ATOM *curr = payload->head;
    
    while (curr != NULL) {
      // HACKER-SCHUTZ: Wir akzeptieren Parameter-Container jetzt als Objekt (2) ODER Array (3)
      if ((curr->type_data == 2 || curr->type_data == 3) && curr->elmt && curr->elmt->head) {
	OBJ *args_obj = (OBJ*)curr->elmt->head->data;
	if (args_obj) {
	  ATOM *arg_atom = args_obj->head;
	  while (arg_atom != NULL) {
	    if (arg_atom->type_data == 1 && arg_atom->elmt &&
	        arg_atom->elmt->head && arg_atom->elmt->head->data) {
	      int token = *(int*)arg_atom->elmt->head->data;
	      if (token == 1 || token == 2 || token == 3) param_count++;
	    }
	    arg_atom = arg_atom->next;
	  }
	}
      }
      curr = curr->next;
    }

    payload->member[TYP_GEN].Instance.Igen->gen_method->size_paras = param_count;
    payload->member[TYP_GEN].Instance.Igen->gen_method->typ_return = expected_return_type;

    // SICHERHEIT: calloc nullt den gesamten Speicher, es gibt keinen "Garbage" mehr!
    GEN_FP *fp_meta = calloc(1, sizeof(GEN_FP));
    if (!fp_meta) return -3;
    fp_meta->signature = 5; 
    fp_meta->parameter_count = param_count;
    fp_meta->return_type = expected_return_type;

    ATOM *fp_atom = init_atom();
    if (!fp_atom) {
        free(fp_meta);
        return -3;
    }
    
    // Wir prüfen jetzt den Rückgabewert! Wenn es fehlschlägt, hängen wir nichts ein.
    if (fp_atom->SETF_ATOM(fp_atom, 4, "@gen_signature", fp_meta) != 0) {
        free(fp_meta);
        fp_atom->REM_ATOM(&fp_atom);
        return -3; 
    }
    
    // fp_meta in Sphere registrieren, damit es beim Destroy freigegeben wird
    register_in_sphere((CORE*)payload, fp_meta);

    // fp_atom ist jetzt 100% gesund und bereit.
    if (atom_ins_next((OBJ*)payload, payload->tail, fp_atom) <= 0) {
        fp_atom->REM_ATOM(&fp_atom);
        return -3;
    }

    return 0;
}

void c2json_gen_set_policy(GEN *gen, const c2json_policy *policy) {
    if (!gen || gen->typ != TYP_GEN) return;
    GEN_INSTANCE *igen = gen->member[TYP_GEN].Instance.Igen;
    if (!igen || igen->signature != 0xDDDDDDDD) return;
    igen->policy = policy;
}

const c2json_policy *c2json_gen_get_policy(const GEN *gen) {
    if (!gen || gen->typ != TYP_GEN) return NULL;
    GEN_INSTANCE *igen = gen->member[TYP_GEN].Instance.Igen;
    if (!igen || igen->signature != 0xDDDDDDDD) return NULL;
    return igen->policy;
}
