/* The packed add-on (system/airpods_extension), which aap_install.c appends to the resident. */
__asm__(
    ".pushsection .rodata.aap_extension_blob,\"a\"\n"
    ".balign 4\n"
    ".global aap_extension_blob\n"
    ".global aap_extension_blob_size\n"
    "aap_extension_blob:\n"
#ifdef AAP_EXTENSION_FILE
    ".incbin \"" AAP_EXTENSION_FILE "\"\n"
#endif
    "0:\n"
    ".balign 4\n"
    "aap_extension_blob_size: .word 0b - aap_extension_blob\n"
    ".popsection\n");
