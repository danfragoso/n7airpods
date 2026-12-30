APP_NAME   := aap_ctl
# The AirPods pictures are Apple's artwork (see ../../NOTICE.md). APPLE_ART=0 builds without them: the page then
# draws plain stand-ins (./install.sh --no-apple-art also leaves out the icon art).
APPLE_ART  ?= 1
ART_SRC    := $(if $(filter 1,$(APPLE_ART)),aap_art.c,aap_art_none.c)
SRCS       := aap_ctl.c aap_ui.c aap_models.c $(ART_SRC) aap_icons.c aap_font_14.c aap_font_16.c aap_font_20.c aap_snap.c aap_present.c aap_install.c aap_extension_blob.c
LV_SURFACE := 1
# Keep the smaller pool and its LVGL objects private to this app.
override LVGL_BUILD := $(CURDIR)/build/lvgl_aap
EXTRA_CFLAGS += -include $(CURDIR)/aap_lv_conf.h
# AAP_BENCH=1: debug build that sweeps the page under several variants once after launch (B* lines in
# ./start trace). NEVER ship it on: the sweep takes ~12 s of frames, during which the app does not poll
# Bluetooth, so the AirPods connection stalls and the page looks dead (it did, 2026-11-25).
AAP_BENCH  ?= 0
ifeq ($(AAP_BENCH),1)
EXTRA_CFLAGS += -DAAP_UI_BENCH
endif
# The resident add-on this app installs (aap_install.c), carried inside the app. install-extension.sh builds without it.
EXT_DIR    := $(abspath ../../system/airpods_extension)
EXT_BLOB   := $(EXT_DIR)/build/airpods_extension.hbapp
EXTRA_CFLAGS += -I$(EXT_DIR)
ifneq ($(wildcard $(EXT_DIR)/Makefile),)
EXTRA_CFLAGS += '-DAAP_EXTENSION_FILE="$(EXT_BLOB)"'
endif
include ../../sdk/hb_app.mk

# Changing SRCS alone does not invalidate an existing link when both source
# files are older than the ELF. Keep exactly one marker for the selected art.
ART_STAMP := $(BUILD)/.art-$(ART_SRC)
$(ART_STAMP): | $(BUILD)
	@rm -f $(BUILD)/.art-aap_art.c $(BUILD)/.art-aap_art_none.c
	@touch $@
$(BUILD)/$(APP_NAME).reloc.elf: Makefile $(ART_STAMP)

ifneq ($(wildcard $(EXT_DIR)/Makefile),)
.PHONY: airpods_extension
airpods_extension:
	@$(MAKE) -s -C $(EXT_DIR)
$(EXT_BLOB): airpods_extension ;
$(BUILD)/$(APP_NAME).reloc.elf: $(EXT_BLOB) $(EXT_DIR)/airpods_extension.h
endif

$(LVGL_OBJS): aap_lv_conf.h $(SDK_DIR)/lv_conf.h
