/* Encrypted user storage (storage.c, PLAN.md M3.3). lockdir holds storage.key and device.key. */
#ifndef TANTRAOS_STORAGE_H
#define TANTRAOS_STORAGE_H
int storage_setup(const char *lockdir);                                     /* boot: make the key and folders */
int storage_unlock(const char *lockdir, const char *pin);                   /* first unlock: key into the kernel */
int storage_rewrap(const char *lockdir, const char *old_pin, const char *new_pin); /* PIN set, changed, removed */
int storage_lock(const char *lockdir);                                      /* take the key out again (root) */
const char *storage_state(const char *lockdir);                             /* "none", "locked", "unlocked" */
#endif
