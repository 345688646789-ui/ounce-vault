#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OV_KEYSCAN_PATH_MAX 512
#define OV_KEYSCAN_MAX_DEPTH 8

/* Find prod.keys: well-known paths first, then a breadth-first scan of the SD card.
   Returns an installer VFS path (/... on SD, or user:/...) or an empty string. */
bool ov_keyscan_find(char *out, size_t outn, const char *seedswap_root);
/* Same lookup for passive icon loading; avoids repeating a full scan while keys remain absent. */
bool ov_keyscan_find_passive(char *out, size_t outn, const char *seedswap_root);
/* Changes whenever MTP finishes writing, moves, or deletes a keys file. */
void ov_keyscan_notify(const char *path);
void ov_keyscan_notify_tree(void);
unsigned ov_keyscan_generation(void);

#ifdef __cplusplus
}
#endif
