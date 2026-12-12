//
// Created by oreql on 16.12.25.
//

#include "dllist.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int init_dlist(DLIST **dlist) {
    if (dlist == NULL || (*dlist) != NULL) {
	return -1;
    }

    if ((*dlist = malloc(sizeof(DLIST))) == NULL) {
	return -2;
    }

    (*dlist)->head = NULL;
    (*dlist)->tail = NULL;
    (*dlist)->size = 0;
    //Methoden
    (*dlist)->destroy_dlist = destroy_dlist; // löscht die ganze Liste
    (*dlist)->ins_next = ins_next_node; // sortiert den neuen Knoten als nächsten ein
    (*dlist)->ins_prev = ins_prev_node; // sortiert den neuen Knoten als vorherigen ein
    (*dlist)->rem_dlelmt = remove_dlelmt; // löscht den übergebenen Knoten
    (*dlist)->DLstr_id = DLstring_id;
  
    return 0;
}

int remove_dlelmt(DLIST **dlist, DNODE *dnode, void **data) { // löscht einen Knoten
    if (dlist == NULL || (*dlist) == NULL) {
        return -1;
    }
    DLIST *ptr_dlist = *dlist;
    if (ptr_dlist->size == 0 || dnode == NULL) {
        return -2;
    }

    if (data != NULL) {
        *data = dnode->data;
    }

    DNODE *rem_ptr = NULL;
  
    // 1. Die Liste hat nur ein Element
    if (ptr_dlist->size == 1) {
        if (dnode != ptr_dlist->head) {
            return -3;
        }
        rem_ptr = ptr_dlist->head;
        ptr_dlist->head = NULL;
        ptr_dlist->tail = NULL;
    }
    // 2. Die Liste hat mehr als ein Element
    else if (ptr_dlist->size > 1) {
        // Möglichkeit A: Der Knoten ist der Kopf der Liste   
        if (dnode == ptr_dlist->head) {
            rem_ptr = ptr_dlist->head;
            ptr_dlist->head = ptr_dlist->head->next;
        
            // SICHERHEITSSCHUTZ: Nur wenn ein Nachfolger existiert, dessen .prev auf NULL setzen!
            if (ptr_dlist->head != NULL) {
                ptr_dlist->head->prev = NULL;
            } else {
                ptr_dlist->tail = NULL;
            }
      
        } 
        // Möglichkeit B: Der Knoten ist das Ende der Liste
        else if (dnode == ptr_dlist->tail) { 
            rem_ptr = ptr_dlist->tail;
            ptr_dlist->tail = ptr_dlist->tail->prev;
            
            if (ptr_dlist->tail != NULL) {
                ptr_dlist->tail->next = NULL;
            } else {
                ptr_dlist->head = NULL;
            }
        } 
        // Möglichkeit C: Der Knoten ist an beliebiger Position
        else {
            if (dnode->prev == NULL || dnode->next == NULL) {
                return -3;
            }
            rem_ptr = dnode;
            dnode->prev->next = dnode->next;
            dnode->next->prev = dnode->prev;
        }
    }

    if (rem_ptr == NULL) {
        return -3;
    }

    if (data != NULL) {
        *data = rem_ptr->data;
    }

    if (rem_ptr->name_value) {
        free(((char*)rem_ptr->name_value));
    }
    free(rem_ptr);
    ptr_dlist->size--;

    *dlist = ptr_dlist;
    return 0;
}


int destroy_dlist(DLIST **dlist) {
    if (dlist == NULL || *dlist == NULL) return -1;
    void *ptr_data = NULL;
    while ((*dlist)->size > 0) {
        if (remove_dlelmt(dlist, (*dlist)->head, &ptr_data) != 0) {
            break;
        }
    }
    free(*dlist);
    *dlist = NULL;
    return 0;
}

int ins_next_node(DLIST **dlist,DNODE *dnode,void *data) { //ordnet einen Knoten als nächstes ein
    if (dlist == NULL || (*dlist) == NULL) {
	return -1;
    }

    if ((*dlist)->size > 0 && dnode == NULL) {
        return -1;
    }
    
    DNODE *new_elmt = NULL;
    DLIST *ptr_dlist = *dlist;
    if ((new_elmt = malloc(sizeof(DNODE))) == NULL) {
	return -2;
    }

 
    new_elmt->data = data;
   

    if (ptr_dlist->size == 0) {
	ptr_dlist->head = new_elmt;
	ptr_dlist->head->prev = NULL;
	ptr_dlist->head->next = NULL;
	ptr_dlist->tail = new_elmt;
    }else{
	new_elmt->next = dnode->next;
	new_elmt->prev = dnode;
	if (dnode->next == NULL) {
	    ptr_dlist->tail = new_elmt;
	} else {
	    new_elmt->next->prev = new_elmt;
	}
	dnode->next = new_elmt;
    }
    new_elmt->ID = ptr_dlist->size ++;
    new_elmt->name_value = NULL;
    return 0;
}

int ins_prev_node(DLIST **dlist,DNODE *dnode,void *data) { //ordnet einen Knoten als vorherigen ein
    if (dlist == NULL || (*dlist) == NULL) {
	return -1;
    }

    if ((*dlist)->size > 0 && dnode == NULL) {
        return -1;
    }
    
    DNODE *new_elmt = NULL;
    DLIST *ptr_dlist = *dlist;
    if ((new_elmt = malloc(sizeof(DNODE))) == NULL) {
	return -2;
    }

    new_elmt->data =  data;
  

    if (ptr_dlist->size == 0) {
	ptr_dlist->head = new_elmt;
	ptr_dlist->head->prev = NULL;
	ptr_dlist->head->next = NULL;
	ptr_dlist->tail = new_elmt;
    } else {
	new_elmt->prev = dnode->prev;    
	new_elmt->next = dnode;
	if (dnode->prev == NULL) {
	    ptr_dlist->head = new_elmt;
	} else {
	    new_elmt->prev->next = new_elmt;
	}
	dnode->prev = new_elmt;
    }
    new_elmt->ID = ptr_dlist->size ++;
    new_elmt->name_value = NULL;
    return 0;
}

int DLstring_id(DNODE **dnode,const char *str) {
    if (dnode == NULL || (*dnode) == NULL || str == NULL) {
	return -1;
    }

    if((*dnode)->name_value != NULL || strlen(str) == 0) {
	return -2;
    }
    if (((*dnode)->name_value = strdup(str)) == NULL) {
	return -3;
    }
    return 0;
}
    
