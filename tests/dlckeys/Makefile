# Needs no console, only webhb's headers and python3: make -C tests/dlckeys
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
comma := ,
OUT := /tmp/ps5-app-dumper-dlckeys$(subst $(comma),-,$(SAN))$(NAME)
SRC := $(ROOT)/source/dlc_keys.c $(ROOT)/source/dlc_owned.c

test: test.c db.py $(SRC) $(ROOT)/include/dlc_keys.h $(ROOT)/include/dlc_owned.h
	mkdir -p $(OUT)
	python3 db.py $(OUT)/entitlement4.db
	$(CC) -g -O1 -Wall -Werror $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include \
	    -DOUT='"$(OUT)"' -DGPUDEC_WORK='"$(OUT)/work"' -DDLC_KEYS_LICENCES='"$(OUT)/licences"' -DENTITLEMENTS='"$(OUT)/entitlement4.db"' \
	    -o $(OUT)/t test.c $(SRC) -lpthread
	$(OUT)/t
.PHONY: test
