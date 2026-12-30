# Needs no console, only webhb's headers (app_scan.h has SANDBOX_PATH): make -C tests/dlc
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
OUT := /tmp/ps5-app-dumper-dlc$(SAN)$(NAME)

test: test.c $(ROOT)/source/dlc_mount.c $(ROOT)/include/dlc_mount.h
	mkdir -p $(OUT)
	$(CC) -g -O1 -Wall -Werror $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include \
	    -o $(OUT)/t test.c $(ROOT)/source/dlc_mount.c
	$(OUT)/t
.PHONY: test
