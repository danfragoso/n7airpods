/* aap_install.h: puts the AirPods add-on into the installed /Library/resident.hbapp.
 *
 * The resident is the part of NanoApps that keeps running behind the apps; other apps (Themer, Layouts) add to the
 * same file. So the AirPods app never replaces it: it appends its own add-on and becomes the first thing the file
 * runs, and every byte that belongs to NanoApps or to another add-on stays as it was. */
#ifndef AAP_INSTALL_H
#define AAP_INSTALL_H

#include <stdint.h>

typedef enum {
    AAP_INST_NONE = 0,      /* the add-on is running: nothing to set up                          */
    AAP_INST_READY,         /* can be added                                                      */
    AAP_INST_UPDATE,        /* an older add-on can be replaced                                   */
    AAP_INST_WORKING,       /* being written (shown by the page while the write blocks it)       */
    AAP_INST_RESTART,       /* the file has this version; it runs after a restart                */
    AAP_INST_NEWER,         /* the file has a newer add-on than this app                         */
    AAP_INST_BUILT_IN,      /* the resident carries an AirPods version this app cannot replace   */
    AAP_INST_MISSING,       /* no resident file                                                  */
    AAP_INST_DAMAGED,       /* not a resident this can read, or its checksum is wrong            */
    AAP_INST_TOO_BIG,       /* no room left under the loader's limit                             */
    AAP_INST_NO_MEMORY,
    AAP_INST_WRITE_FAILED,  /* could not write; the resident is as it was                        */
    AAP_INST_BROKEN         /* could not write, nor put the old file back: do not restart        */
} aap_install_t;

#define AAP_RESIDENT_PATH "/Library/resident.hbapp"
#define AAP_RESIDENT_BACKUP_PATH "/Library/resident.hbapp.airpods.bak"

/* What the installed file needs. Reads it, writes nothing. */
aap_install_t aap_install_check(void);
/* Do it. Returns AAP_INST_RESTART when the new file is written and verified. Blocks for a moment. */
aap_install_t aap_install_run(void);
/* The pure part. Works out the new resident for `old` with the add-on `ext` (a packed .hbapp). With out == 0 it only
 * reports the status and, for READY and UPDATE, the size in *out_n. `old` is used as scratch space and is changed. */
aap_install_t aap_install_compose(uint8_t *old, uint32_t old_n, const uint8_t *ext, uint32_t ext_n,
                                  uint8_t *out, uint32_t *out_n);

#endif
