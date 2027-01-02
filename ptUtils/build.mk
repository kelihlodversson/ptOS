# Native userspace utilities shipped with a networking-enabled ptOS build.
.PHONY: netcfg
netcfg: $(NETCFG_BIN)

obj/netcfg.o obj/dhcp4.o: obj/%.o: ptUtils/%.c $(AUTOCONF_H) $(LIBCMINI_STAMP) | obj
	$(USER_ELF_CC) $(USER_ELF_CPUFLAGS) $(CSTANDARD) $(OPTFLAGS) $(WARNFLAGS) \
	    $(if $(ARCH_ARM),-mword-relocations) -I$(LIBCMINI_INC) $(DEPFLAGS) -c $< -o $@

$(NETCFG_BIN): $(LIBCMINI_OBJDIR)/elfcrt0.o obj/netcfg.o obj/dhcp4.o $(LIBCMINI_LIB)
	$(USER_ELF_CC) $(USER_ELF_CPUFLAGS) -nostartfiles -nostdlib $(USER_ELF_LDFLAGS) $^ $(USER_ELF_LIBS) -o $@
