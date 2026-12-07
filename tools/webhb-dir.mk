# Where webhb is - for the Makefile and for harness/Makefile, which sets REPO.
# WEBHB_DIR overrides discovery. Otherwise validate an existing installation
# against the lock. Only use a sibling checkout when nothing is installed.
REPO ?= .
ifndef WEBHB_DIR
  WEBHB_VERSION_FILE := $(wildcard $(REPO)/ext/webhb/VERSION)
  WEBHB_INSTALLED := $(if $(WEBHB_VERSION_FILE),$(shell tr -d '\r\n' < "$(WEBHB_VERSION_FILE)"))
  WEBHB_PINNED := $(shell sed -n -e 's/^version=//p' -e 's/^fallback_version=//p' "$(REPO)/webhb.lock" | tr -d '\r')
  ifneq ($(filter $(WEBHB_PINNED),$(WEBHB_INSTALLED)),)
    WEBHB_DIR := $(REPO)/ext/webhb
  else ifeq ($(WEBHB_VERSION_FILE)$(wildcard $(REPO)/../webhb/webhb/webhb.mk),$(REPO)/../webhb/webhb/webhb.mk)
    WEBHB_DIR := $(REPO)/../webhb
    $(info webhb: using the checkout $(abspath $(WEBHB_DIR)) - no release is installed in ext/webhb)
  else
    WEBHB_DIR := $(REPO)/ext/webhb
    $(info webhb: installing the release webhb.lock names)
    ifneq ($(shell cd "$(REPO)" && sh tools/get-webhb.sh webhb.lock ext/webhb >&2 && printf ok),ok)
      $(error webhb install failed; see output above)
    endif
  endif
endif
