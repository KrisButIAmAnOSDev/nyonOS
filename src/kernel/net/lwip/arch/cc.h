#ifndef LWIP_ARCH_CC_H
#define LWIP_ARCH_CC_H

#include <stdint.h>
#include <stddef.h>

#define LWIP_PLATFORM_DIAG(x) do { } while (0)
#define LWIP_PLATFORM_ASSERT(x) do { } while (0)

uint64_t lwip_port_rand64(void);
#define LWIP_RAND() ((uint32_t)lwip_port_rand64())

#endif
