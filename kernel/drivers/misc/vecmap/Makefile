# SPDX-License-Identifier: GPL-2.0-only
obj-$(CONFIG_VECMAP) += vmapk_driver.o

# The driver keeps its request arrays on the stack (about 4 KB of the 16 KB
# kernel stack), as in the evaluated version.
CFLAGS_vmapk_driver.o := -Wframe-larger-than=4608
