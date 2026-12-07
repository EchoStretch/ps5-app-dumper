# Host harness: the payload's web server, job, queue and dump store, built for
# this machine against a pretend console. Needs a C compiler and Python 3 -
# no PS5 SDK. See README.md.

ROOT := ..
REPO := ..
include $(ROOT)/tools/webhb-dir.mk
WEBHB := $(WEBHB_DIR)
OUT  := out
RUN  := $(OUT)/run
PORT ?= 8099
CC   ?= cc

# the payload's own sources that run unchanged on the host; the tile, the
# process list, the start-up and the drives are PS5 business and faked in mock_console.c
REAL := $(filter-out %/tile.c %/instance.c %/drives.c %/start.c,$(shell ls $(WEBHB)/webhb/*.c)) \
        $(ROOT)/source/routes_dumper.c $(ROOT)/source/dumper_app.c $(ROOT)/source/dumper_config.c \
        $(ROOT)/source/dump_job.c $(ROOT)/source/dump_queue.c $(ROOT)/source/dump_store.c $(ROOT)/source/dump_library.c \
        $(ROOT)/source/utils.c $(ROOT)/source/elf2fself.c $(ROOT)/source/sha256.c $(ROOT)/source/eboot_only.c

GEN  := $(OUT)/web_assets.c $(OUT)/icon_assets.c

# short timeouts keep a queue run watchable; the stored-file check is pointed
# at a folder the fake Payload Manager really writes to
CFLAGS := -O1 -Wall -pthread -Icompat -I$(ROOT)/include -I$(WEBHB)/webhb/include -DWHB_HOST \
          -DMOUNT_TIMEOUT=15 -DINTERNAL_ROOT='"data"' -DSTORE_ROOT='"$(abspath $(RUN))/pstore/"'

.PHONY: sim run pldmgr snapshot render styles eboot-only-test eboot-only-unit-test ps5-eboot-unit-test webhb-installer-test elf-dynamic-normalizer-test host-test clean

sim: $(OUT)/sim

$(OUT)/web_assets.c: $(ROOT)/web/index.html $(shell ls $(WEBHB)/webhb/web/*) $(WEBHB)/tools/inline.sh $(WEBHB)/tools/bin2c.sh
	@mkdir -p $(OUT)
	$(WEBHB)/tools/inline.sh $< $(WEBHB)/webhb/web > $(OUT)/index.html
	$(WEBHB)/tools/bin2c.sh $(OUT)/index.html web_index_html > $@

$(OUT)/icon_assets.c: $(ROOT)/assets/tile/icon0.png $(WEBHB)/tools/bin2c.sh
	@mkdir -p $(OUT)
	$(WEBHB)/tools/bin2c.sh $< app_icon_png > $@

$(OUT)/sim: mock_console.c self_blob.c $(REAL) $(GEN)
	$(CC) $(CFLAGS) -o $@ $^

# serves http://127.0.0.1:$(PORT)/ until interrupted
run: $(OUT)/sim
	@mkdir -p $(RUN)/usb0
	cd $(RUN) && HARNESS_ART=$(abspath $(ROOT)/assets/tile/icon0.png) ../sim usb0 $(PORT)

# a stand-in for pldmgr on port 8084: payload list, upload, launch
pldmgr:
	@mkdir -p $(RUN)/pstore/ps5-app-dumper
	python3 fake_pldmgr.py $(abspath $(RUN)) $(abspath $(OUT)/sim)

# every route's answer, normalised, into out/snapshot.txt - diff two of them
snapshot: $(OUT)/sim
	./regress.sh $(abspath $(OUT)/sim) $(abspath $(OUT))/snapshot.txt

eboot-only-test: $(OUT)/sim
	sh ./eboot_only_regress.sh $(abspath $(OUT)/sim)

$(OUT)/eboot_only_test: eboot_only_test.c $(ROOT)/source/eboot_only.c $(ROOT)/include/eboot_only.h
	@mkdir -p $(OUT)
	$(CC) -std=c11 -Wall -Wextra -Werror -pedantic -I$(ROOT)/include -o $@ eboot_only_test.c $(ROOT)/source/eboot_only.c

eboot-only-unit-test: $(OUT)/eboot_only_test
	./$(OUT)/eboot_only_test

# Dynamic segment repair is separately exercised with synthetic ELF fixtures.
elf-dynamic-normalizer-test:
	python3 ./elf_dynamic_normalizer_test.py

webhb-installer-test:
	sh ./webhb_installer_test.sh

$(OUT)/ps5_eboot_test: ps5_eboot_test.c $(ROOT)/source/ps5_dumper.c $(ROOT)/source/eboot_only.c $(ROOT)/include/ps5_dumper.h $(ROOT)/include/eboot_only.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -O0 -Werror -Wno-format-truncation -ffunction-sections -fdata-sections -o $@ ps5_eboot_test.c $(ROOT)/source/ps5_dumper.c $(ROOT)/source/eboot_only.c -Wl,--gc-sections

ps5-eboot-unit-test: $(OUT)/ps5_eboot_test
	./$(OUT)/ps5_eboot_test

host-test: sim webhb-installer-test eboot-only-unit-test ps5-eboot-unit-test elf-dynamic-normalizer-test eboot-only-test snapshot


# what a browser makes of the page: run `make run` in another terminal first
render:
	./domcheck.sh http://127.0.0.1:$(PORT)/

# the computed style of every element in every view - see README.md
styles:
	node --experimental-websocket stylecheck.js http://127.0.0.1:$(PORT)/ $(OUT)/styles.json

clean:
	rm -rf $(OUT)
