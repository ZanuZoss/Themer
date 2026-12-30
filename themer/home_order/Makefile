# The Home Screen add-on that Themer appends to /Library/resident.hbapp. "make" also refreshes
# ../home_order_extension.h, the copy built into the app.
APP_NAME := home_order
SRCS     := home_order.c home_layout.c app_cleanup.c
RELOC    := 1
SDK_DIR  := ../../build-support/sdk
REPO_DIR := ../../build-support
SDK_SRCS_ONLY := $(addprefix $(SDK_DIR)/,hb_fs.c hb_heap.c hb_reloc.c hb_silver_res.c)
EXTRA_CFLAGS += -Wl,-u,home_order_record -Wl,-z,max-page-size=16

all: ../home_order_extension.h
include $(SDK_DIR)/hb_app.mk

../home_order_extension.h: $(BUILD)/$(APP_NAME).hbapp embed.py
	$(PYTHON) embed.py $< $@
