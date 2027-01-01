# Diagnose missing sources only when an lwIP object is needed. A stale
# obj/auto.conf must still be loadable while Make switches configurations.
$(addprefix lib/lwip/src/,$(LWIP_SOURCES)) lib/lwip/src/include/lwip/init.h:
	@echo "lwIP submodule missing. Run git submodule update --init lib/lwip." >&2
	@false

# Explicit paths avoid collisions with ptOS objects such as ip or netif.
define lwip_source_rule
obj/lwip_src_$(notdir $(1:.c=.o)): lib/lwip/src/$(1) $(M68K_LOCAL_LABEL_FIX)
endef
$(foreach source,$(filter-out core/ipv4/ip4.c core/ipv6/ip6_addr.c core/tcp.c,$(LWIP_SOURCES)),$(eval $(call lwip_source_rule,$(source))))

# Apply the small port fix in obj/ so the pinned upstream tree stays clean.
obj/lwip_ip6_addr.c: lib/lwip/src/core/ipv6/ip6_addr.c net/lwip/ip6-format-bounds.patch | obj
	patch -f -s -F 0 -o $@.tmp $< $(word 2,$^)
	mv $@.tmp $@

obj/lwip_src_ip6_addr.o: obj/lwip_ip6_addr.c $(M68K_LOCAL_LABEL_FIX)

# Allow interface-scoped DHCP replies before an IPv4 address is installed.
obj/lwip_ip4.c: lib/lwip/src/core/ipv4/ip4.c net/lwip/ip4-local-udp.patch | obj
	patch -f -s -F 0 -o $@.tmp $< $(word 2,$^)
	mv $@.tmp $@

obj/lwip_src_ip4.o: obj/lwip_ip4.c $(M68K_LOCAL_LABEL_FIX)

# Account for dual-stack wildcard overlap in the pinned TCP bind check.
obj/lwip_tcp_bind.c: lib/lwip/src/core/tcp.c net/lwip/tcp-dual-stack-bind.patch | obj
	patch -f -s -F 0 -o $@.tmp $< $(word 2,$^)
	mv $@.tmp $@

obj/lwip_src_tcp.o: obj/lwip_tcp_bind.c $(M68K_LOCAL_LABEL_FIX)

obj/lwip_core.o obj/lwip_commands.o obj/lwip_probe.o obj/lwip_udp.o obj/lwip_tcp.o obj/lwip_random.o \
obj/lwip_xif.o obj/lwip_xif_probe.o: | lib/lwip/src/include/lwip/init.h

$(addprefix obj/,$(LWIP_OBJECTS)): CFLAGS += $(net_copts)
$(addprefix obj/,$(LWIP_OBJECTS)): | obj
	$(compile_kernel_c)
