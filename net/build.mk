# The port compiles just the required core, IPv4/IPv6 and Ethernet sources.
LWIP_SOURCES := core/def.c core/init.c core/inet_chksum.c core/ip.c \
                core/mem.c core/memp.c core/netif.c core/pbuf.c core/raw.c \
                core/stats.c core/tcp.c core/tcp_in.c core/tcp_out.c core/timeouts.c core/udp.c \
                core/ipv4/etharp.c core/ipv4/icmp.c core/ipv4/igmp.c \
                core/ipv4/ip4.c core/ipv4/ip4_addr.c \
                core/ipv6/ethip6.c core/ipv6/icmp6.c core/ipv6/inet6.c \
                core/ipv6/ip6.c core/ipv6/ip6_addr.c core/ipv6/mld6.c core/ipv6/nd6.c \
                netif/ethernet.c
LWIP_OBJECTS := $(addprefix lwip_src_,$(notdir $(LWIP_SOURCES:.c=.o)))
obj-y += lwip_core.o lwip_commands.o lwip_udp.o lwip_tcp.o lwip_random.o \
         xif_registry.o xif_buf.o xif_ethernet.o lwip_xif.o $(LWIP_OBJECTS)
obj-$(CONF_WITH_LWIP_LOOPBACK_TEST) += lwip_probe.o xif_dummyeth.o xif_probe.o lwip_xif_probe.o
ifneq ($(filter y,$(CONF_WITH_VIRTIO) $(CONF_WITH_PCI_PC)),)
obj-y += virtio_net.o
obj-$(CONF_WITH_LWIP_LOOPBACK_TEST) += virtio_net_probe.o
endif

ifeq ($(CONF_WITH_PCI_PC),y)
obj-$(CONF_WITH_LWIP_LOOPBACK_TEST) += xif_rtl8139.o xif_rtl8139_probe.o
endif
