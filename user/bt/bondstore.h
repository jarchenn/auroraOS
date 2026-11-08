/* Bond stores (2.1c, D-2.1-5).
 *
 * Input devices (keyboards, mice) are bonded in the SYSTEM store, readable
 * by root only, so they work at the login screen before anyone logs in:
 *   /home/.system/bluetooth/bonds  (directories 0700, file 0600, root)
 * Per-user stores (BT_STORE_USER, for devices that belong to one person,
 * such as the 2.2 headsets) live in the user's home directory. The 1.3
 * accounts merge provides bt_store_user_home(); until then it returns NULL
 * and per-user stores are unavailable (nothing in 2.1 needs one). */
#ifndef AURORA_BT_BONDSTORE_H
#define AURORA_BT_BONDSTORE_H
#include "host.h"

enum bt_store_scope { BT_STORE_SYSTEM = 0, BT_STORE_USER = 1 };

#define BT_SYSTEM_STORE_DIR "/home/.system/bluetooth"

/* The store a bond belongs in: input devices always go to the system store. */
enum bt_store_scope bt_store_scope_for(const struct bt_bond *b);
/* The file of a store; NULL if that store does not exist (yet). */
const char *bt_store_path(enum bt_store_scope scope, unsigned uid, char *buf, size_t cap);
/* 1.3 merge point: the home directory of a user (NULL = unknown). */
const char *bt_store_user_home(unsigned uid);
/* Creates the store's directories with restrictive permissions. */
int bt_store_prepare(const char *path);
/* Returns the number of bonds read (malformed lines are skipped and
 * logged), or -1 if the file cannot be read. */
int bt_store_load(const char *path, struct bt_bond *out, int max);
/* Writes all valid bonds atomically (temporary file, then rename), mode 0600. */
bool bt_store_save(const char *path, const struct bt_bond *b, int n);

#endif
