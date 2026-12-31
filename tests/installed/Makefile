# Needs no console: make -C tests/installed
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
OUT := /tmp/ps5-app-dumper-installed$(SAN)$(NAME)

test: test.c $(ROOT)/source/dlc_installed.c $(ROOT)/source/dlc_mount.c $(ROOT)/include/dlc_installed.h
	rm -rf $(OUT) && mkdir -p $(OUT)
	$(CC) -g -O1 -D_GNU_SOURCE -Wall -Werror -DADDCONT_ROOTS='"one","two"' $(if $(SAN),-fsanitize=$(SAN)) $(MORE) \
	    -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include -o $(OUT)/t test.c $(ROOT)/source/dlc_installed.c $(ROOT)/source/dlc_mount.c
	cd $(OUT) && ./t
.PHONY: test
