# Needs no console: make -C tests/dlcnames
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
comma := ,
OUT := /tmp/ps5-app-dumper-dlcnames$(subst $(comma),-,$(SAN))$(NAME)
SRC := test.c $(ROOT)/source/dlc_installed.c $(ROOT)/source/dlc_mount.c

test: $(SRC) $(ROOT)/source/fpkg.c
	rm -rf $(OUT) && mkdir -p $(OUT)
	$(CC) -g -O1 -D_GNU_SOURCE -Wall -Wno-format-truncation -DADDCONT_ROOTS='"none"' -DGPUDEC_WORK='"helper"' -DENTITLEMENTS='"list"' $(if $(SAN),-fsanitize=$(SAN)) $(MORE) \
	    -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include -o $(OUT)/t $(SRC)
	cd $(OUT) && ./t
.PHONY: test
