#include "hotplug.h"

static void secure_memzero(void *ptr, size_t size) {
  void *(*volatile const volatile_memset)(void *, int, size_t) = memset;
  volatile_memset(ptr, 0, size);
}

static unsigned int hash_string(const char *str) {
  unsigned long hash = 5381;
  unsigned int c;
  while ((c = (unsigned char)*str++)) {
    hash = ((hash << 5) + hash) + c;
  }
  return hash % REGISTRY_SIZE;
}

static void free_plugin_node(PluginNode *node, int close_handle) {
  if (!node) return;
  if (close_handle && node->handle) dlclose(node->handle);
  if (node->name) {
    secure_memzero(node->name, strlen(node->name));
    free(node->name);
  }
  if (node->lib_path) {
    secure_memzero(node->lib_path, strlen(node->lib_path));
    free(node->lib_path);
  }
  secure_memzero(node, sizeof(*node));
  free(node);
}

PluginRegistry *init_registry(void) {
  PluginRegistry *reg = calloc(1, sizeof(PluginRegistry));
  if (!reg) return NULL;
  if (pthread_mutex_init(&reg->lock, NULL) != 0) {
    free(reg);
    return NULL;
  }
  reg->lock_initialized = 1;
  return reg;
}

void *request_plugin(PluginRegistry *reg, const char *name, const char *path) {
  if (!reg || !reg->lock_initialized || !name || !path) return NULL;

  unsigned int index = hash_string(name);

  /* 1. Fast-Path unter Lock */
  pthread_mutex_lock(&reg->lock);
  for (PluginNode *cur = reg->buckets[index]; cur != NULL; cur = cur->next) {
    if (strcmp(cur->name, name) == 0) {
      cur->ref_count++;
      void *h = cur->handle;
      pthread_mutex_unlock(&reg->lock);
      return h;
    }
  }
  pthread_mutex_unlock(&reg->lock);

  /* 2. Laden ausserhalb des Mutex (dlopen fuehrt ggf. .so-Konstruktoren aus) */
  void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!handle) return NULL;

  PluginNode *new_node = calloc(1, sizeof(PluginNode));
  if (!new_node) {
    dlclose(handle);
    return NULL;
  }
  new_node->name = strdup(name);
  new_node->lib_path = strdup(path);
  if (!new_node->name || !new_node->lib_path) {
    free_plugin_node(new_node, 0);
    dlclose(handle);
    return NULL;
  }
  new_node->handle = handle;
  new_node->ref_count = 1;

  /* 3. Erneut sperren und gegen paralleles Laden desselben Namens pruefen */
  pthread_mutex_lock(&reg->lock);
  for (PluginNode *cur = reg->buckets[index]; cur != NULL; cur = cur->next) {
    if (strcmp(cur->name, name) == 0) {
      cur->ref_count++;
      void *existing = cur->handle;
      pthread_mutex_unlock(&reg->lock);
      free_plugin_node(new_node, 0);
      dlclose(handle);
      return existing;
    }
  }
  new_node->next = reg->buckets[index];
  reg->buckets[index] = new_node;
  pthread_mutex_unlock(&reg->lock);

  return handle;
}

int release_plugin(PluginRegistry *reg, const char *name) {
  if (!reg || !reg->lock_initialized || !name) return -1;

  unsigned int index = hash_string(name);
  PluginNode *to_free = NULL;
  int found = 0;

  pthread_mutex_lock(&reg->lock);
  PluginNode *current = reg->buckets[index];
  PluginNode *prev = NULL;

  while (current != NULL) {
    if (strcmp(current->name, name) == 0) {
      found = 1;
      current->ref_count--;
      if (current->ref_count <= 0) {
        if (prev == NULL) reg->buckets[index] = current->next;
        else prev->next = current->next;
        current->next = NULL;
        to_free = current;
      }
      break;
    }
    prev = current;
    current = current->next;
  }
  pthread_mutex_unlock(&reg->lock);

  if (!found) return -2;
  if (to_free) free_plugin_node(to_free, 1);
  return 0;
}

void *get_plugin_symbol(PluginRegistry *reg, const char *name, const char *symbol) {
  if (!reg || !reg->lock_initialized || !name || !symbol) return NULL;

  unsigned int index = hash_string(name);
  void *func = NULL;

  pthread_mutex_lock(&reg->lock);
  for (PluginNode *cur = reg->buckets[index]; cur != NULL; cur = cur->next) {
    if (strcmp(cur->name, name) == 0) {
      if (cur->handle) {
        dlerror();
        void *sym = dlsym(cur->handle, symbol);
        if (dlerror() == NULL) func = sym;
      }
      break;
    }
  }
  pthread_mutex_unlock(&reg->lock);

  return func;
}

void destroy_registry(PluginRegistry **reg) {
  if (reg == NULL || *reg == NULL) return;
  PluginRegistry *r = *reg;

  PluginNode *head = NULL;
  if (r->lock_initialized) pthread_mutex_lock(&r->lock);
  for (int i = 0; i < REGISTRY_SIZE; i++) {
    PluginNode *curr = r->buckets[i];
    while (curr != NULL) {
      PluginNode *next = curr->next;
      curr->next = head;
      head = curr;
      curr = next;
    }
    r->buckets[i] = NULL;
  }
  if (r->lock_initialized) {
    r->lock_initialized = 0;
    pthread_mutex_unlock(&r->lock);
    pthread_mutex_destroy(&r->lock);
  }

  while (head != NULL) {
    PluginNode *next = head->next;
    head->next = NULL;
    free_plugin_node(head, 1);
    head = next;
  }

  free(r);
  *reg = NULL;
}
