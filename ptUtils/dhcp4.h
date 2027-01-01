/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PTUTILS_DHCP4_H
#define PTUTILS_DHCP4_H

#include "../include/ip_interface_abi.h"

int netcfg_dhcp4(long fd, const PTOS_IP_IF_CONFIG *initial, const char *name);

#endif
