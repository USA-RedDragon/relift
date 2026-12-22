#ifndef RELIFT_MOD_SAVE_INTERNAL_H
#define RELIFT_MOD_SAVE_INTERNAL_H

#include <stdbool.h>

#include <relift/mod_save.h>

bool rl_save_events_enabled(void);
typedef struct rl_save_parent rl_save_parent;
bool rl_save_relative_valid(const char *relative);
rl_save_parent *rl_save_parent_open(const char *mount, const char *relative);
void rl_save_parent_retain(rl_save_parent *parent);
void rl_save_parent_release(rl_save_parent *parent);
rl_save_parent *rl_save_event_parent(const rl_mod_save_file *file);
bool rl_save_event_init(rl_mod_save_file *out, const uint64_t user[2], const char *mount, const char *relative);
void rl_save_event_read(const rl_mod_save_file *file, rl_save_parent *parent);
uint64_t rl_save_event_generation(void);
void rl_save_event_committed(const rl_mod_save_file *file, rl_save_parent *parent);

#endif
