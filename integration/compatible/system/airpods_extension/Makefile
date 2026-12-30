# The AirPods add-on: the same transport, volume, handoff and ear-detection sources as the integrated resident,
# as a relocatable image the AirPods app appends to whatever /Library/resident.hbapp is installed.
APP_NAME := airpods_extension
RES      := ../silver_resident
SRCS     := airpods_extension.c $(RES)/aap_transport.c $(RES)/aap_le.c $(RES)/aes128.c $(RES)/btlog.c \
            $(RES)/did_spoof.c $(RES)/airpods_volume_sync.c
RELOC    := 1
EXTRA_CFLAGS += -DAAP_EXTENSION -I$(RES)
include ../../sdk/hb_app.mk
