#ifndef HOTPLUG_H
#define HOTPLUG_H

#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define REGISTRY_SIZE 64 // Empfehlung: 64 Buckets reichen für hunderte Plugins

typedef struct PluginNode {
    char *name;
    char *lib_path;
    void *handle;
    int ref_count;
    struct PluginNode *next; // NEU: Für Hash-Kollisionen (Chaining)
} PluginNode;

typedef struct {
    PluginNode *buckets[REGISTRY_SIZE];
    pthread_mutex_t lock;
    int lock_initialized;
} PluginRegistry;

PluginRegistry *init_registry(void);
void *request_plugin(PluginRegistry *reg, const char *name, const char *path);
int release_plugin(PluginRegistry *reg, const char *name);

// NEU: Die Funktion, um den Funktionspointer via dlsym zu holen
void *get_plugin_symbol(PluginRegistry *reg, const char *name, const char *symbol);
void destroy_registry(PluginRegistry **reg);

#endif
