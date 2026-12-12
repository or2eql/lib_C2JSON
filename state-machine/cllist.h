#ifndef CLLIST_H
#define CLLIST_H


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../dllist/dllist.h"
#include <setjmp.h>
#include "../c2json/c2json.h"
//#include "http_sheduler-2.h"
typedef struct cnode CNODE;
typedef struct clist CLIST;
typedef int (*add_cdl_ins_next)(CLIST **, CNODE *, void *);
typedef int (*add_cdl_ins_prev)(CLIST** ,CNODE*, void *);
typedef CNODE *(*add_next_step)(CLIST *, CNODE *);
typedef CNODE *(*add_prev_step)(CLIST *, CNODE *);
typedef CLIST *(*add_remove_current_step)(CLIST *, CNODE *);
typedef void (*add_destroy_clist)(CLIST **);

struct inst_cnode {
  void *data;
  int owns_data;
  int progress;
  jmp_buf checkpoint;   // DER UNSTERBLICHE SAFE-POINT FÜR DIESEN SCHRITT!
};

struct cnode {
  struct dnode *base_node;
  struct inst_cnode *inst;
};

struct clist {
  void *vtable;
  jmp_buf *current_active_checkpoint;
  struct dlist *base_list;
  add_cdl_ins_next ins_next;
  add_cdl_ins_prev ins_prev;
     
  add_next_step next_step;
  add_prev_step prev_step;
  //----------------------------------------  
  add_remove_current_step remove_current_step;
  add_destroy_clist destroy_clist;
};


void init_clist(CLIST **clist);
//  static int update_progress(CLIST *clist);
int cdl_ins_next(CLIST **clist, CNODE *cnode, void *data);
int cdl_ins_prev(CLIST **clist, CNODE *cnode, void *data);
CNODE *next_step(CLIST *clist, CNODE *cnode);
CNODE *prev_step(CLIST *clist, CNODE *cnode);
CLIST *remove_current_step(CLIST *clist, CNODE *cnode);
void destroy_clist(CLIST **clist);
void run_state_machine(CLIST *clist);
#endif
