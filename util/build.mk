#
# util/build.mk - objects making up the shared utility routines
#

obj-y += doprintf.o intmath.o langs.o memmove.o string.o nls.o \
	 setjmp.o cookie.o miscutil.o
obj-y += krandom.o krandom_blake2s.o krandom_chacha20.o
obj-$(CONF_WITH_LWIP_LOOPBACK_TEST) += krandom_kat.o
obj-$(ARCH_M68K) += miscasm.o pexec.o
obj-$(ARCH_ARM) += miscasm.o
obj-$(CONF_WITH_NATIVE_ABI) += string_helpers.o

# the shell a kernel without one of its own looks for
ifneq ($(CONF_WITH_CLI)$(CONF_EXTERNAL_DESK),)
obj-y += shells.o
endif

ifneq ($(filter y,$(CONF_WITH_VIRTIO) $(CONF_WITH_PCI_PC)),)
obj-y += virtio.o
endif
obj-$(CONF_WITH_VIRTIO) += virtio_mmio.o
obj-$(CONF_WITH_PCI_PC) += virtio_pci.o

obj-$(ARCH_M68K) += memset.o stringasm.o

# Atari DSP loader GEMDOS bindings.
obj-$(CONF_ATARI_HIGHER_HALF) += gemdos.o
