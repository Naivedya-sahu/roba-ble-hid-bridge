/* SPDX-License-Identifier: LicenseRef-Nordic-5-Clause */
#ifndef BRIDGE_SECURITY_POLICY_H
#define BRIDGE_SECURITY_POLICY_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* L4 means authenticated LE Secure Connections with a 128-bit encryption key. */
static inline bool bridge_security_ready(unsigned level, unsigned key_bytes, bool bonded)
{
    return level >= 4U && key_bytes == 16U && bonded;
}
static inline bool bridge_report_valid(uint8_t id, size_t size)
{
    return (id == 1U && size == 4U) || (id == 2U && size == 8U);
}
#endif
