/* The record the installer (app/aap_ctl/aap_install.c) finds in a resident file. Keep the layout stable: later
 * versions of the app must be able to replace this one. The words marked * are relocated, so in the file they
 * hold offsets from the start of the resident image. */
#ifndef AIRPODS_EXTENSION_H
#define AIRPODS_EXTENSION_H

#include <stdint.h>

#define AIRPODS_EXT_MARKER  "N7AIRPODS_EXTENSION_REC"   /* 24 bytes with the terminator */
#define AIRPODS_EXT_VERSION 1                           /* raise with every change to the add-on; a plain number */

/* Answered through the service query with the address of the running add-on's record. */
#define AIRPODS_EXT_VERSION_SERVICE 0x56504141u         /* 'AAPV' */

typedef struct {
    char     marker[24];
    uint32_t version;
    uint32_t disabled;                  /* set in the file when a newer copy is appended behind other add-ons */
    uint32_t start;                     /* * first byte of the add-on                    */
    uint32_t end;                       /* * end of the add-on, with its zeroed memory   */
    uint32_t entry;                     /* * its entry                                   */
    uint32_t next_entry;                /* * the entry it took over         */
} airpods_ext_record_t;

#endif
