# Needs no console: make -C tests/info
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
OUT := /tmp/ps5-app-dumper-info$(SAN)$(NAME)
SRC := test.c $(addprefix $(ROOT)/source/,dump_store.c utils.c sums.c selflist.c sha256.c)

test: $(SRC) names.c $(ROOT)/source/fpkg.c
	rm -rf $(OUT) && mkdir -p $(OUT)/inc/sys && echo '#include <aio.h>' > $(OUT)/inc/sys/aio.h
	$(CC) -g -O1 -D_GNU_SOURCE -include stdint.h -Wall -Wno-format-truncation -Wno-unused $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -pthread \
	    -I$(OUT)/inc -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include -o $(OUT)/t $(SRC)
	$(CC) -g -O1 -D_GNU_SOURCE -include stdint.h -Wall -Wno-format-truncation -Wno-unused $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -pthread \
	    -I$(OUT)/inc -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include -o $(OUT)/names names.c $(ROOT)/source/dump_store.c
	cd $(OUT) && timeout 60 ./t && timeout 60 ./names
.PHONY: test
