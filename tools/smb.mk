# SMB shares as dump destinations: source/smbfs.c on top of libsmb2, which is
# expected where the SDK's homebrew libraries live (pacbrew: libsmb2).
SMB_PREFIX ?= $(PS5_PAYLOAD_SDK)/target/user/homebrew

# the calls source/smbfs.c looks at before the system gets them
SMB_WRAP := open close read write pread pwrite lseek fstat fsync ftruncate \
            stat lstat statfs access mkdir rmdir unlink rename \
            opendir readdir closedir fopen fclose mmap munmap msync \
            aio_read aio_write aio_error aio_return aio_suspend aio_cancel \
            target_scan target_is_known

smb_comma := ,
SMB_CFLAGS := -I$(SMB_PREFIX)/include $(addprefix -Wl$(smb_comma)--wrap=,$(SMB_WRAP))
SMB_LIBS   := $(SMB_PREFIX)/lib/libsmb2.a

ifdef PS5_PAYLOAD_SDK
ifeq ($(wildcard $(SMB_LIBS)),)
$(error $(SMB_LIBS) is missing - install libsmb2 for the PS5 SDK, for example from pacbrew-repo)
endif
endif
