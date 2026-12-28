/* Freestanding lwIP compiler port. GPL version 2 or later. */
#ifndef PTOS_LWIP_CC_H
#define PTOS_LWIP_CC_H

#include "emutos.h"
#include "biosext.h"

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define BYTE_ORDER BIG_ENDIAN
#else
#define BYTE_ORDER LITTLE_ENDIAN
#endif

#define LWIP_NO_CTYPE_H 1
#define LWIP_NO_INTTYPES_H 1
#define LWIP_NO_UNISTD_H 1
#define X8_F "02x"
#define U16_F "u"
#define S16_F "d"
#define X16_F "x"
#if ARCH_ARM
#define SZT_F "u"
#define U32_F "lu"
#define S32_F "ld"
#define X32_F "lx"
#else
#define SZT_F "lu"
#define U32_F "u"
#define S32_F "d"
#define X32_F "x"
#endif

#define LWIP_PLATFORM_DIAG(args) kprintf args
#define LWIP_PLATFORM_ASSERT(message) panic("lwIP: %s (%s:%d)", message, __FILE__, __LINE__)

void ptos_lwip_assert_core(void);
uint32_t ptos_lwip_test_rand(void);
int ptos_lwip_netif_number(const char *text);

#define LWIP_ASSERT_CORE_LOCKED() ptos_lwip_assert_core()
#define LWIP_RAND() ptos_lwip_test_rand()
/* netif_find() only parses the decimal suffix of a two-letter netif name. */
#define atoi ptos_lwip_netif_number

#endif
