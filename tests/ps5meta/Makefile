# Needs no console: make -C tests/ps5meta
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
OUT := /tmp/ps5-app-dumper-ps5meta$(SAN)$(NAME)
SRC := test.c $(addprefix $(ROOT)/source/,utils.c sums.c selflist.c sha256.c)

# the console's own folders, relative
test: $(SRC) $(ROOT)/source/ps5_dumper.c
	rm -rf $(OUT) && mkdir -p $(OUT)/inc/sys && echo '#include <aio.h>' > $(OUT)/inc/sys/aio.h
	sed -e 's#"/user/#"user/#g' -e 's#"/system_data/#"system_data/#g' $(ROOT)/source/ps5_dumper.c > $(OUT)/ps5_dumper.c
	$(CC) -g -O1 -D_GNU_SOURCE -include stdint.h -Wall -Wno-format-truncation -Wno-unused $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -pthread \
	    -I$(OUT)/inc -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include -o $(OUT)/t $(SRC) $(OUT)/ps5_dumper.c
	cd $(OUT) && timeout 60 ./t
.PHONY: test
