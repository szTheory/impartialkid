/* SPDX-License-Identifier: Apache-2.0 */
#ifndef IMPARTIALKID_CHANNEL_F_MEDIA_H
#define IMPARTIALKID_CHANNEL_F_MEDIA_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "impartialkid/machine.h"

#define IK_CF_SCAN_LIMIT 262144u

typedef enum ik_cf_cart_result {
    IK_CF_CART_SUPPORTED = 0,
    IK_CF_CART_UNSUPPORTED_BOARD,
    IK_CF_CART_UNKNOWN_BOARD,
    IK_CF_CART_MALFORMED,
    IK_CF_CART_TOO_LARGE,
    IK_CF_CART_INTERNAL_FAULT
} ik_cf_cart_result;

typedef enum ik_cf_board {
    IK_CF_BOARD_ROM_ONLY = 0,
    IK_CF_BOARD_RAM,
    IK_CF_BOARD_BANKED
} ik_cf_board;

typedef struct ik_cf_identity {
    size_t size;
    uint32_t crc32;
    const char *name;
    unsigned board;
} ik_cf_identity;

static uint32_t ik_cf_crc32(const uint8_t *data, size_t size)
{
    uint32_t crc = UINT32_C(0xffffffff);
    size_t i;
    for (i = 0u; i < size; ++i) {
        unsigned bit;
        crc ^= data[i];
        for (bit = 0u; bit < 8u; ++bit) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1u) ^ (UINT32_C(0xedb88320) & mask);
        }
    }
    return ~crc;
}

static int ik_cf_crc32_self_check(void)
{
    static const uint8_t check[] = {'1','2','3','4','5','6','7','8','9'};
    return ik_cf_crc32(check, sizeof(check)) == UINT32_C(0xcbf43926);
}

static int ik_cf_firmware_crc_allowed(unsigned role, uint32_t crc)
{
    static const uint32_t production[2] = {
        UINT32_C(0x04694ed9), UINT32_C(0x9c047ba3)
    };
#ifdef IK_CHANNEL_F_TEST_IDENTITIES
    static const uint32_t test_psu1[] = {
        UINT32_C(0x45d25c4c), UINT32_C(0xc9706456),
        UINT32_C(0xe5b4ff71)
    };
    static const uint32_t test_psu2[] = {
        UINT32_C(0xea366a6b), UINT32_C(0xb2330740)
    };
    size_t i;
    if (role == 0u) {
        for (i = 0u; i < sizeof(test_psu1) / sizeof(test_psu1[0]); ++i) {
            if (crc == test_psu1[i]) return 1;
        }
    } else {
        for (i = 0u; i < sizeof(test_psu2) / sizeof(test_psu2[0]); ++i) {
            if (crc == test_psu2[i]) return 1;
        }
    }
#endif
    return role < 2u && crc == production[role];
}

#define IMPARTIALKID_CHANNEL_F_IDENTITY_TYPES
#include "channel_f_catalog.h"

#ifdef IK_CHANNEL_F_TEST_IDENTITIES
static const ik_cf_identity ik_cf_test_carts[] = {
    {64u, UINT32_C(0xd710605a), "test", IK_CF_BOARD_ROM_ONLY}
};
#endif

static int ik_cf_identity_matches(const ik_cf_identity *table, size_t count,
                                  size_t size, uint32_t crc)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        if (table[i].size == size && table[i].crc32 == crc) return 1;
    }
    return 0;
}

static int ik_cf_identity_sets_overlap(const ik_cf_identity *a, size_t a_count,
                                       const ik_cf_identity *b, size_t b_count)
{
    size_t i;
    for (i = 0u; i < a_count; ++i) {
        if (ik_cf_identity_matches(b, b_count, a[i].size, a[i].crc32)) return 1;
    }
    return 0;
}

static int ik_cf_tables_are_disjoint(void)
{
    if (ik_cf_identity_sets_overlap(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
            ik_cf_nonstandard_carts, IK_CF_NONSTANDARD_CART_COUNT)) return 0;
#ifdef IK_CHANNEL_F_TEST_IDENTITIES
    if (ik_cf_identity_sets_overlap(ik_cf_test_carts,
            sizeof(ik_cf_test_carts) / sizeof(ik_cf_test_carts[0]),
            ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT) ||
        ik_cf_identity_sets_overlap(ik_cf_test_carts,
            sizeof(ik_cf_test_carts) / sizeof(ik_cf_test_carts[0]),
            ik_cf_nonstandard_carts, IK_CF_NONSTANDARD_CART_COUNT)) return 0;
#endif
    return 1;
}

static ik_cf_cart_result ik_cf_identity_decision(int tables_disjoint, size_t size,
                                                 uint32_t crc)
{
    if (size == 0u) return IK_CF_CART_MALFORMED;
    if (!tables_disjoint) return IK_CF_CART_INTERNAL_FAULT;
    if (ik_cf_identity_matches(ik_cf_nonstandard_carts,
            IK_CF_NONSTANDARD_CART_COUNT, size, crc)) {
        return IK_CF_CART_UNSUPPORTED_BOARD;
    }
#ifdef IK_CHANNEL_F_TEST_IDENTITIES
    if (ik_cf_identity_matches(ik_cf_test_carts,
            sizeof(ik_cf_test_carts) / sizeof(ik_cf_test_carts[0]), size, crc)) {
        return IK_CF_CART_SUPPORTED;
    }
#endif
    if (size > IK_CHANNEL_F_MAX_CART_SIZE) return IK_CF_CART_TOO_LARGE;
    if (ik_cf_identity_matches(ik_cf_standard_carts,
            IK_CF_STANDARD_CART_COUNT, size, crc)) {
        return IK_CF_CART_SUPPORTED;
    }
    return IK_CF_CART_UNKNOWN_BOARD;
}

static ik_cf_cart_result ik_cf_classify_identity(size_t size, uint32_t crc)
{
    return ik_cf_identity_decision(ik_cf_tables_are_disjoint(), size, crc);
}

static const char *ik_cf_identity_board_reason(size_t size, uint32_t crc)
{
    size_t i;
    for (i = 0u; i < IK_CF_NONSTANDARD_CART_COUNT; ++i) {
        if (ik_cf_nonstandard_carts[i].size != size ||
            ik_cf_nonstandard_carts[i].crc32 != crc) continue;
        if (ik_cf_nonstandard_carts[i].board == IK_CF_BOARD_RAM) return "RAM board";
        if (ik_cf_nonstandard_carts[i].board == IK_CF_BOARD_BANKED) return "banked board";
        return NULL;
    }
    return NULL;
}

static ik_cf_cart_result ik_cf_classify_cart(const uint8_t *data, size_t size)
{
    uint32_t crc;
    if (data == NULL || size == 0u) return IK_CF_CART_MALFORMED;
    if (size >= 4u && ((data[0] == 'P' && data[1] == 'K') ||
        (data[0] == 'N' && data[1] == 'E' && data[2] == 'S' && data[3] == 0x1a) ||
        (data[0] == '7' && data[1] == 'z' && data[2] == 0xbc && data[3] == 0xaf) ||
        (data[0] == 'R' && data[1] == 'a' && data[2] == 'r' && data[3] == '!') ||
        (data[0] == 'M' && data[1] == 'C' && data[2] == 'o' && data[3] == 'm') ||
        (data[0] == 0x1fu && data[1] == 0x8bu))) {
        return IK_CF_CART_MALFORMED;
    }
    if (size > IK_CF_SCAN_LIMIT) return IK_CF_CART_TOO_LARGE;
    crc = ik_cf_crc32(data, size);
    return ik_cf_classify_identity(size, crc);
}

#endif
