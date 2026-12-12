//
// Created by oreql on 16.12.25.
//

#ifndef C2JSON_B_DLLIST_H
#define C2JSON_B_DLLIST_H

typedef struct dnode DNODE;
typedef struct dlist DLIST;

typedef int (*add_destroy_dlist) (DLIST**);
typedef int (*add_rem_lelmt) (DLIST**,DNODE*,void **);
typedef int (*add_ins_next) (DLIST**,DNODE*,void*);
typedef int (*add_ins_prev) (DLIST**,DNODE*,void*);
typedef int (*add_dlStr_ID) (DNODE **,const char*);

struct dnode {
    DNODE *next;
    DNODE *prev;
    int ID;
    char *name_value;
    void *data;
};

struct dlist {
    DNODE *head;
    DNODE *tail;
    int size;
    //Methods
    add_destroy_dlist  destroy_dlist;
    add_ins_next ins_next;
    add_ins_prev ins_prev;
    add_rem_lelmt rem_dlelmt;
    add_dlStr_ID DLstr_id;
};

int init_dlist(DLIST **dlist);
int remove_dlelmt(DLIST **dlist,DNODE *dnode,void **data);
int ins_next_node(DLIST **dlist,DNODE *dnode,void *data);
int ins_prev_node(DLIST **dlist,DNODE *dnode,void *data);
int destroy_dlist(DLIST **dlist);
int DLstring_id(DNODE **dnode,const char *data);
#endif //C2JSON_B_DLLIST_H
