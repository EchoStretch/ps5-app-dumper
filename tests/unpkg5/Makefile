# Needs no console: make -C tests/unpkg5
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
comma := ,
OUT := /tmp/ps5-app-dumper-unpkg5$(subst $(comma),-,$(SAN))$(NAME)
SRC := test.c $(addprefix $(ROOT)/source/,ps5_pkg.c sums.c selflist.c sha256.c)

test: $(SRC)
	rm -rf $(OUT) && mkdir -p $(OUT)
	$(CC) -g -O1 -D_GNU_SOURCE -include stdint.h -Wall -Wno-format-truncation -Wno-unused $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -pthread \
	    -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include -o $(OUT)/t $(SRC)
	cd $(OUT) && timeout 60 ./t
.PHONY: test
