# Needs no console, runs on a Mac and (not tried yet) on Linux: make -C tests/playgo
ROOT := ../..
include $(ROOT)/tools/webhb-dir.mk
OUT := /tmp/ps5-app-dumper-playgo$(SAN)$(NAME)
SRC := test.c $(addprefix $(ROOT)/source/,ps4_dumper.c ps4_pkg.c decrypt.c pfs.c spelling.c selflist.c sums.c sha256.c utils.c)

test: $(SRC) $(ROOT)/source/ps4_parts.c $(ROOT)/source/gpudec.c
	rm -rf $(OUT) && mkdir -p $(OUT)/inc/sys
	[ "$$(uname)" = Darwin ] || echo '#include <aio.h>' > $(OUT)/inc/sys/aio.h
	echo '#include "elf.h"' > $(OUT)/inc/sys/elf64.h
	$(CC) -g -O1 -D_GNU_SOURCE -DGPUDEC_TEST -Dpread=watched_pread -Wall -Wno-unknown-warning-option -Wno-format-truncation -Wno-unused \
	    $(if $(filter-out Darwin,$(shell uname)),-Dd_namlen=d_reclen) $(if $(SAN),-fsanitize=$(SAN)) $(MORE) -pthread \
	    -I$(OUT)/inc -I$(ROOT)/include -I$(ROOT)/harness/compat -I$(WEBHB_DIR)/webhb/include -o $(OUT)/t $(SRC)
	cd $(OUT) && ./t
.PHONY: test
