# VecMap artifact: top-level entry points. See README.md.
#
#   make figures          draw Figures 11 to 14 from your measurements (ae/run.sh)
#   make sources          download LLVM and Linux, copy the workloads into src/
#   make compiler         build LLVM with the pass, and the user library
#   make workloads        build all programs into build/bin/
#   make runtime          build libvmap.a, the runtime below the user library of the pass
#   make kernel           build the VecMap kernel and its module into build/kernel/
#   make module           build only the module, for the running VecMap kernel
#
# The Python environment is created with uv (https://docs.astral.sh/uv/), which
# downloads the interpreter itself, or without uv by python3 (3.10 or newer, with venv).

UV        ?= uv
VENV      := .venv
PY        := $(VENV)/bin/python
SCRIPTS   := figures/src/scripts
REQ       := $(SCRIPTS)/requirements.txt

.PHONY: all figures sources compiler workloads runtime kernel module help

all: figures

help:
	@sed -n '3,9p' Makefile

$(VENV)/ready: $(REQ)
	@if command -v $(UV) >/dev/null; then \
	  $(UV) venv --quiet --allow-existing --python 3.10 $(VENV) && \
	  $(UV) pip install --quiet --python $(PY) -r $(REQ); \
	else \
	  python3 -m venv --clear $(VENV) && \
	  $(PY) -m pip install --quiet --disable-pip-version-check -r $(REQ); \
	fi
	@touch $@

figures: $(VENV)/ready
	$(PY) $(SCRIPTS)/make_figures.py

sources:
	scripts/fetch_sources.sh

compiler:
	compiler/build.sh

workloads:
	ae/build.sh

runtime:
	$(MAKE) -C runtime/vmap-ul

# The source tree in kernel/ stays clean: everything is built in build/kernel/.
kernel:
	mkdir -p build/kernel
	test -e build/kernel/.config || $(MAKE) -C kernel O=$(CURDIR)/build/kernel vecmap_defconfig
	$(MAKE) -C kernel O=$(CURDIR)/build/kernel

KDIR ?= /lib/modules/$(shell uname -r)/build
module:
	mkdir -p build/module
	$(MAKE) -C $(KDIR) M=$(CURDIR)/kernel/drivers/misc/vecmap MO=$(CURDIR)/build/module CONFIG_VECMAP=m modules
