# Runs on Linux, needs no console: make -C tests/merge
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
OUT := /tmp/ps5-app-dumper-merge$(SAN)$(NAME)
SRC := test.c $(addprefix $(ROOT)/source/,spelling.c pfs.c utils.c sums.c selflist.c sha256.c)

test: $(SRC) $(ROOT)/source/gpudec.c
	rm -rf $(OUT) && mkdir -p $(OUT)/d $(OUT)/inc/sys && echo '#include <aio.h>' > $(OUT)/inc/sys/aio.h
	$(CC) -g -O1 -D_GNU_SOURCE -DGPUDEC_TEST -Wall -Wno-format-truncation -Wno-unused $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -pthread \
	    -I$(OUT)/inc -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include -o $(OUT)/t $(SRC)
	cd $(OUT) && timeout 60 ./t
.PHONY: test
