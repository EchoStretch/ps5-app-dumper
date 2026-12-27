# Runs on Linux, needs no console and no SMB server: make -C tests/smbfs
# SAN=address or SAN=thread for the sanitizers. The headers are libsmb2's.
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
include $(ROOT)/tools/smb.mk
OUT := /tmp/ps5-app-dumper-smbfs$(SAN)
SRC := test.c fake_smb2.c $(addprefix $(ROOT)/source/,smbfs.c utils.c sums.c selflist.c sha256.c)

test: $(SRC)
	rm -rf $(OUT) && mkdir -p $(OUT)/server/Games/sub $(OUT)/src/a/b/empty $(OUT)/src/many $(OUT)/inc/sys
	echo '#include <aio.h>' > $(OUT)/inc/sys/aio.h
	# what is wrapped inside the C library's headers would slip through at -O2 with fortify
	$(CC) -g -O1 -U_FORTIFY_SOURCE -D_GNU_SOURCE -Wall -Wno-format-truncation -Wno-unused-result $(if $(SAN),-fsanitize=$(SAN)) -pthread -DRETRY_SECS=8 -DWATCH_SECS=2 \
	    -I. -I$(OUT)/inc -I$(ROOT)/include -I$(WEBHB_DIR)/webhb/include $(SMB_CFLAGS) -o $(OUT)/t $(SRC)
	cd $(OUT) && for i in $$(seq 300); do head -c $$((i * 97)) /dev/urandom > src/many/$$i; done && \
	    head -c 30000001 /dev/urandom > src/big.bin && head -c 1048576 /dev/urandom > src/a/edge && : > src/a/b/zero && timeout 100 ./t
.PHONY: test
