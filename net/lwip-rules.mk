# Explicit paths avoid collisions with ptOS objects such as ip or netif.
ifeq ($(wildcard lib/lwip/src/include/lwip/init.h),)
$(error lwIP submodule missing. Run git submodule update --init lib/lwip)
endif

define lwip_source_rule
obj/lwip_src_$(notdir $(1:.c=.o)): lib/lwip/src/$(1) $(M68K_LOCAL_LABEL_FIX)
endef
$(foreach source,$(LWIP_SOURCES),$(eval $(call lwip_source_rule,$(source))))

$(addprefix obj/,$(LWIP_OBJECTS)): CFLAGS += $(net_copts)
$(addprefix obj/,$(LWIP_OBJECTS)): | obj
	$(compile_kernel_c)
