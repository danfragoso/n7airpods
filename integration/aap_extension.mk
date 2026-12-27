APP_NAME := aap_extension
SRCS := aap_extension.c aap_transport.c aap_le.c aes128.c btlog.c did_spoof.c
RELOC := 1
include ../../sdk/hb_app.mk
