APP_NAME := browser
APP_SRCS := browser.c web.c layout.c
APP_PXI  := browser.pxi
PXE_RING := 3
SDK_DIR  ?= ../../sdk

include $(SDK_DIR)/pxe_app.mk

$(APP_OBJS): web.h
