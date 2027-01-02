PS5_HOST ?= ps5
PS5_PORT ?= 9021

# The dumper is a web homebrew like any other: the web server, the page kit,
# the build stamp, the icon and the two-stage build that lets the web UI store
# the payload in pldmgr are webhb's - a project of its own, installed as the
# release webhb.lock pins (tools/webhb-dir.mk says where it is looked for).
# What is written here is what the dumper is made of.
include tools/webhb-dir.mk
WHB_ROOT    := $(WEBHB_DIR)
WHB_APP     := ps5-app-dumper
WHB_PAGE    := web/index.html
WHB_ICON    := assets/tile/icon0.png
WHB_CFLAGS  := -Iinclude
# make DETAILS=1 logs every step of the 14.xx decryption, for tests
DEC_FLAGS   := $(if $(DETAILS),,-DDEC_QUIET -s)
WHB_CFLAGS  += $(DEC_FLAGS)
# dumps to a PC or a NAS
include tools/smb.mk
WHB_CFLAGS  += $(SMB_CFLAGS)
# A build for testers - a day, a firmware, a list of consoles - is webhb's.
# The values live in test-build.mk (not in git; test-build.mk.example shows
# the lines) and are read for `make test-build` only, which puts the ELF into
# dist/ under a name that says what it is. Or by hand, without the file:
# make TEST_EXPIRES=2026-09-27 TEST_FIRMWARE=12.00 TEST_CONSOLES=id1,id2
ifneq ($(filter test-build,$(MAKECMDGOALS)),)
-include test-build.mk
endif
# files earlier Makefiles generated into source/ may still lie around
WHB_SOURCES := $(filter-out source/web_assets.c source/tile_assets.c source/self_elf.c source/self_elf_none.c, \
                            $(wildcard source/*.c))
# the 14.xx decryption helper, a payload of its own that source/gpudec.c starts
WHB_SOURCES += build/gpudec_elf.c
# Dump Forge's PS4 package writer, a payload of its own that source/fpkg.c starts
WHB_SOURCES += build/fpkg_elf.c
# asks the console for the entitlement keys of a game's DLC, started by source/dlc_keys.c
WHB_SOURCES += build/dlckeys_elf.c
WHB_SOURCES += $(SMB_LIBS)
# the dumper's pretend console is harness/, which fakes titles and drives too
WHB_NO_SIM  := 1

include $(WHB_ROOT)/webhb/webhb.mk

build/gpudec.elf: $(wildcard tools/selfprobe/*.c tools/selfprobe/*.h) source/selfpager.c include/selfpager.h include/gpudec.h
	@mkdir -p build
	$(CC) -O2 -Wall -Werror -Wno-unused-function $(DEC_FLAGS) -Iinclude $(WHB_INC) -o $@ tools/selfprobe/gpuall.c

build/gpudec_elf.c: build/gpudec.elf
	$(WHB_ROOT)/tools/bin2c.sh $< gpudec_elf > $@

build/dlckeys.elf: tools/dlckeys/dlckeys.c include/dlc_keys.h include/gpudec.h
	@mkdir -p build
	$(CC) -O2 -Wall -Werror $(DEC_FLAGS) -Iinclude $(WHB_INC) -o $@ $< -lSceSysmodule

build/dlckeys_elf.c: build/dlckeys.elf
	$(WHB_ROOT)/tools/bin2c.sh $< dlckeys_elf > $@

# Built in ps5-dump-forge: ps5/build-helper.sh there, then copied here (assets/fpkg/README.md).
build/fpkg_elf.c: assets/fpkg/ps4-fpkg-helper.elf
	@mkdir -p build
	$(WHB_ROOT)/tools/bin2c.sh $< fpkg_elf > $@

clean: clean-legacy
clean-legacy:
	rm -f ps5-app-dumper.stage1.elf source/web_assets.c source/web_assets.c.html source/tile_assets.c source/self_elf.c

comma := ,
TEST_ELF := dist/$(WHB_APP)_v$(shell sed -n 's/.*DUMPER_VERSION "\(.*\)"/\1/p' include/version.h)-test$(if $(TEST_EXPIRES),-until-$(TEST_EXPIRES))$(if $(TEST_FIRMWARE),-fw$(subst $(comma),+,$(TEST_FIRMWARE)))$(if $(TEST_CONSOLES),-$(subst $(comma),+,$(TEST_CONSOLES))).elf
test-build:
	@test -n "$(TEST_EXPIRES)$(TEST_FIRMWARE)$(TEST_CONSOLES)" || { echo "test-build: nothing set - copy test-build.mk.example to test-build.mk" >&2; false; }
	$(MAKE) clean
	$(MAKE) TEST_EXPIRES=$(TEST_EXPIRES) TEST_FIRMWARE=$(TEST_FIRMWARE) TEST_CONSOLES=$(TEST_CONSOLES)
	@mkdir -p dist && cp $(WHB_APP).elf $(TEST_ELF) && echo "test-build: $(TEST_ELF)"

test: $(WHB_APP).elf
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $^

.PHONY: clean-legacy test test-build
