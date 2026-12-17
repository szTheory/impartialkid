/* SPDX-License-Identifier: Apache-2.0 */
#ifndef IMPARTIALKID_CHANNEL_F_MEDIA_H
#define IMPARTIALKID_CHANNEL_F_MEDIA_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define IK_CF_SCAN_LIMIT 262144u

typedef enum ik_cf_cart_result {
    IK_CF_CART_SUPPORTED = 0,
    IK_CF_CART_UNSUPPORTED_BOARD,
    IK_CF_CART_UNKNOWN_BOARD,
    IK_CF_CART_MALFORMED,
    IK_CF_CART_TOO_LARGE
} ik_cf_cart_result;

typedef struct ik_cf_identity {
    size_t size;
    uint32_t crc32;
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

static const ik_cf_identity ik_cf_standard_carts[] = {
    {2048u, UINT32_C(0xff4768b0)}, /* Videocart 1 */
    {2048u, UINT32_C(0x1570934b)}, /* Videocart 2 */
    {3072u, UINT32_C(0x65fdfe49)}, /* Video Whizball */
    {4096u, UINT32_C(0xa1ae99be)}  /* Pro Football */
};

static const ik_cf_identity ik_cf_nonstandard_carts[] = {
    {2048u, UINT32_C(0x4d42b296)}, /* Maze, RAM board */
    {2048u, UINT32_C(0x0a948b61)}, /* Maze alternate dump, RAM board */
    {3072u, UINT32_C(0x9238d6ce)}, /* Hangman, RAM board */
    {3072u, UINT32_C(0x3a386e79)}, /* Ordtavling, RAM board */
    {4096u, UINT32_C(0x87752425)}, /* Rat' Mal, RAM board */
    {6144u, UINT32_C(0x04fb6dce)}, /* Chess/Schach, RAM board */
    {262144u, UINT32_C(0xa1ecbd58)}, /* multicart, banked board */
    {262144u, UINT32_C(0xad4ebe3f)}  /* earlier multicart, banked */
};

#ifdef IK_CHANNEL_F_TEST_IDENTITIES
static const ik_cf_identity ik_cf_test_carts[] = {
    {64u, UINT32_C(0xd710605a)}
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

static int ik_cf_tables_are_disjoint(void);

static ik_cf_cart_result ik_cf_classify_cart(const uint8_t *data, size_t size)
{
    uint32_t crc;
    if (data == NULL || size == 0u) return IK_CF_CART_MALFORMED;
    if (!ik_cf_tables_are_disjoint()) return IK_CF_CART_UNKNOWN_BOARD;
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
    if (ik_cf_identity_matches(ik_cf_nonstandard_carts,
        sizeof(ik_cf_nonstandard_carts) / sizeof(ik_cf_nonstandard_carts[0]), size, crc)) {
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
        sizeof(ik_cf_standard_carts) / sizeof(ik_cf_standard_carts[0]), size, crc)) {
        return IK_CF_CART_SUPPORTED;
    }
    return IK_CF_CART_UNKNOWN_BOARD;
}

static int ik_cf_tables_are_disjoint(void)
{
    size_t i;
    for (i = 0u; i < sizeof(ik_cf_standard_carts) / sizeof(ik_cf_standard_carts[0]); ++i) {
        if (ik_cf_identity_matches(ik_cf_nonstandard_carts,
            sizeof(ik_cf_nonstandard_carts) / sizeof(ik_cf_nonstandard_carts[0]),
            ik_cf_standard_carts[i].size, ik_cf_standard_carts[i].crc32)) return 0;
    }
#ifdef IK_CHANNEL_F_TEST_IDENTITIES
    for (i = 0u; i < sizeof(ik_cf_test_carts) / sizeof(ik_cf_test_carts[0]); ++i) {
        if (ik_cf_identity_matches(ik_cf_standard_carts,
                sizeof(ik_cf_standard_carts) / sizeof(ik_cf_standard_carts[0]),
                ik_cf_test_carts[i].size, ik_cf_test_carts[i].crc32) ||
            ik_cf_identity_matches(ik_cf_nonstandard_carts,
                sizeof(ik_cf_nonstandard_carts) / sizeof(ik_cf_nonstandard_carts[0]),
                ik_cf_test_carts[i].size, ik_cf_test_carts[i].crc32)) return 0;
    }
#endif
    return 1;
}

#endif
