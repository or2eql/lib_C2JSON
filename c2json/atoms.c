//
// Created by oreql on 16.12.25.
//

#include "atoms.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>


void rem_atom(ATOM **atom) {
  if (atom == NULL || *atom == NULL) return;
  
  ATOM *ptr_atom = *atom;
  if (ptr_atom->elmt != NULL) {
    if (ptr_atom->type_data == 1 && ptr_atom->elmt->head != NULL && ptr_atom->elmt->head->data != NULL) {
      free(ptr_atom->elmt->head->data);
      ptr_atom->elmt->head->data = NULL;
    }
    ptr_atom->elmt->Ldestr_list(&(ptr_atom->elmt));
  }
  free(ptr_atom);
  *atom = NULL;
}

//atom->typ_data = 1 !! SS
int set_atom(ATOM *atom,int token,char *str_key,void *ptr_data) {
  if (atom == NULL || ptr_data == NULL || str_key == NULL) {
    return -1;
  }
  if (token <= 0 || token > 4) {
    return -5;
  }
  atom->type_data = 1;
  //JSON Variable Name wird hinterlegt in '..elmt->name_value'
  //JSON ID für Typsicherheit wird hinterlegt in 'head'
  //JSON Variable Wert wird hinterlegt in 'tail'

  if (atom->elmt == NULL) {
    if (init_list(&atom->elmt) != 0) return -2;
  }

  if (atom->elmt->head == NULL) {
    if (atom->elmt->Lins_node_next(&atom->elmt, NULL, NULL) != 0) {
      return -2;
    }
  }
  // Ein zweiter Knoten für den Tail (Wert) wird benötigt:
  if (atom->elmt->head == atom->elmt->tail || atom->elmt->tail == NULL) {
    if (atom->elmt->Lins_node_next(&atom->elmt, atom->elmt->tail, NULL) != 0) {
      return -2;
    }
  }

  if (atom->elmt->head->data == NULL) {
    if ((atom->elmt->head->data = malloc(sizeof(int))) == NULL) {
      return -3;
    }
  }
  //JSON Name
  if (atom->elmt->name_value == NULL) {
    if ((atom->elmt->Lstr_id(&atom->elmt, str_key)) != 0) {
      return -4;
    }
  } else if (str_key[0] != '\0' && strcmp(atom->elmt->name_value, str_key) != 0) {
    char *new_key = strdup(str_key);
    if (new_key == NULL) {
      return -4;
    }
    free(atom->elmt->name_value);
    atom->elmt->name_value = new_key;
  }

  //TYP - ID
  *((int*)atom->elmt->head->data) = token;

  // WICHTIG: Keine Sonderbehandlung mehr für ID_GEN! 
  // Egal ob String, Float oder unser GEN_FP-Struct, der Pointer wird einfach zugewiesen.
  atom->elmt->tail->data = (void *)ptr_data;  
  
  return 0;
}

ATOM *init_atom(void) {
  ATOM *atom = NULL;
  if ((atom = malloc(sizeof(ATOM))) == NULL) {
    return NULL;
  }
  memset(atom,0,sizeof(ATOM));
  init_list(&atom->elmt);
  if (atom->elmt == NULL) {
    rem_atom(&atom);
    return NULL;
  }
  atom->type_data = 0;
  atom->ID = 0;
  atom->next = NULL;
  atom->prev = NULL;
  atom->SETF_ATOM = set_atom;
  atom->REM_ATOM = rem_atom;
  return atom;
}

