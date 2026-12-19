/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"
#include "channel_f_media.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *message)
{
    fprintf(stderr, "ASSERT_FAIL: %s\n", message);
    return 0;
}

static const char *expected_reason(unsigned board)
{
    if (board == IK_CF_BOARD_RAM) return "RAM board";
    if (board == IK_CF_BOARD_BANKED) return "banked board";
    return NULL;
}

/* Keep every file-static helper in channel_f_media.h referenced so this
 * translation unit stays clean under -Wunused-function with -Werror. */
static int static_helpers_are_live(void)
{
    static const ik_cf_identity overlap_a[] = {
        {2048u, UINT32_C(0x0badf00d), "overlap-a", IK_CF_BOARD_ROM_ONLY}
    };
    static const ik_cf_identity overlap_b[] = {
        {2048u, UINT32_C(0x0badf00d), "overlap-b", IK_CF_BOARD_ROM_ONLY}
    };
    static const ik_cf_identity disjoint[] = {
        {4096u, UINT32_C(0x0badf00e), "disjoint", IK_CF_BOARD_ROM_ONLY}
    };
    static const uint8_t container[] = {'P', 'K', 0x03u, 0x04u};

    if (ik_cf_crc32_self_check() != 1) {
        return fail("CRC-32 self check did not match the known vector");
    }
    if (ik_cf_firmware_crc_allowed(0u, UINT32_C(0x04694ed9)) != 1) {
        return fail("the production PSU 1 CRC was not allowed");
    }
    if (ik_cf_firmware_crc_allowed(0u, UINT32_C(0x0badf00d)) != 0) {
        return fail("an unlisted firmware CRC was allowed");
    }
    if (ik_cf_classify_cart(NULL, 0u) != IK_CF_CART_MALFORMED) {
        return fail("a null cart was not malformed");
    }
    if (ik_cf_classify_cart(container, sizeof(container)) != IK_CF_CART_MALFORMED) {
        return fail("a PK container was not malformed");
    }
    if (ik_cf_identity_sets_overlap(overlap_a, 1u, overlap_b, 1u) != 1) {
        return fail("a one-entry overlap was not detected");
    }
    if (ik_cf_identity_sets_overlap(overlap_a, 1u, disjoint, 1u) != 0) {
        return fail("a disjoint identity pair was reported as overlapping");
    }
    if (ik_cf_identity_decision(0, 2048u, UINT32_C(0xff4768b0)) !=
        IK_CF_CART_INTERNAL_FAULT) {
        return fail("a non-disjoint table did not map to an internal fault");
    }
    return 1;
}

static int standard_sweep(unsigned expected_standard)
{
    size_t i;
    size_t count;
    char message[160];

    if (IK_CF_STANDARD_CART_COUNT != expected_standard) {
        snprintf(message, sizeof(message),
                 "standard cart count does not match the literal %u",
                 expected_standard);
        return fail(message);
    }
    count = IK_CF_STANDARD_CART_COUNT;
    for (i = 0u; i < count; ++i) {
        const ik_cf_identity *entry = &ik_cf_standard_carts[i];
        if (entry->board != IK_CF_BOARD_ROM_ONLY) {
            snprintf(message, sizeof(message),
                     "%s: standard entry board is not ROM-only", entry->name);
            return fail(message);
        }
        if (ik_cf_classify_identity(entry->size, entry->crc32) !=
            IK_CF_CART_SUPPORTED) {
            snprintf(message, sizeof(message),
                     "%s: standard identity was not admitted", entry->name);
            return fail(message);
        }
        if (ik_cf_identity_board_reason(entry->size, entry->crc32) != NULL) {
            snprintf(message, sizeof(message),
                     "%s: standard identity reported a board reason",
                     entry->name);
            return fail(message);
        }
    }
    return 1;
}

static int nonstandard_sweep(unsigned expected_nonstandard)
{
    size_t i;
    size_t count;
    char message[160];

    if (IK_CF_NONSTANDARD_CART_COUNT != expected_nonstandard) {
        snprintf(message, sizeof(message),
                 "non-standard cart count does not match the literal %u",
                 expected_nonstandard);
        return fail(message);
    }
    count = IK_CF_NONSTANDARD_CART_COUNT;
    for (i = 0u; i < count; ++i) {
        const ik_cf_identity *entry = &ik_cf_nonstandard_carts[i];
        const char *reason =
            ik_cf_identity_board_reason(entry->size, entry->crc32);
        const char *expected = expected_reason(entry->board);
        if (ik_cf_classify_identity(entry->size, entry->crc32) !=
            IK_CF_CART_UNSUPPORTED_BOARD) {
            snprintf(message, sizeof(message),
                     "%s: non-standard identity was not refused", entry->name);
            return fail(message);
        }
        if (reason == NULL || expected == NULL || strcmp(reason, expected) != 0) {
            snprintf(message, sizeof(message),
                     "%s: non-standard identity reported the wrong board reason",
                     entry->name);
            return fail(message);
        }
    }
    return 1;
}

static int legacy_and_disjoint(void)
{
    if (!ik_cf_tables_are_disjoint()) {
        return fail("the standard and non-standard identity tables overlap");
    }
    if (!ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                2048u, UINT32_C(0xff4768b0))) {
        return fail("Videocart 1 (2048/ff4768b0) is missing from the standard table");
    }
    if (!ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                2048u, UINT32_C(0x1570934b))) {
        return fail("Videocart 2 (2048/1570934b) is missing from the standard table");
    }
    if (!ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                3072u, UINT32_C(0x65fdfe49))) {
        return fail("Video Whizball (3072/65fdfe49) is missing from the standard table");
    }
    if (!ik_cf_identity_matches(ik_cf_standard_carts, IK_CF_STANDARD_CART_COUNT,
                                4096u, UINT32_C(0xa1ae99be))) {
        return fail("Pro Football (4096/a1ae99be) is missing from the standard table");
    }
    if (!ik_cf_identity_matches(ik_cf_nonstandard_carts,
                                IK_CF_NONSTANDARD_CART_COUNT,
                                3072u, UINT32_C(0x87752425))) {
        return fail("Rat' Mal (3072/87752425) is missing from the non-standard table");
    }
    return 1;
}

static int legacy_mutation_is_unknown(void)
{
    if (ik_cf_classify_identity(2049u, UINT32_C(0xff4768b0)) !=
        IK_CF_CART_UNKNOWN_BOARD) {
        return fail("a one-byte legacy identity mutation was not unknown");
    }
    return 1;
}

int main(void)
{
    unsigned expected_standard = 35u;
    unsigned expected_nonstandard = 8u;
    int failed = 0;

    if (!static_helpers_are_live()) return EXIT_FAILURE;

    puts("TAP version 13");
    puts("1..4");
    if (standard_sweep(expected_standard)) {
        puts("ok 1 - all 35 standard identities are admitted by exact size and CRC");
    } else {
        puts("not ok 1 - all 35 standard identities are admitted by exact size and CRC");
        failed = 1;
    }
    if (nonstandard_sweep(expected_nonstandard)) {
        puts("ok 2 - all 8 non-standard identities are refused with their board reason");
    } else {
        puts("not ok 2 - all 8 non-standard identities are refused with their board reason");
        failed = 1;
    }
    if (legacy_and_disjoint()) {
        puts("ok 3 - the identity tables are disjoint and the legacy identities are present");
    } else {
        puts("not ok 3 - the identity tables are disjoint and the legacy identities are present");
        failed = 1;
    }
    if (legacy_mutation_is_unknown()) {
        puts("ok 4 - a one-byte legacy identity mutation is unknown");
    } else {
        puts("not ok 4 - a one-byte legacy identity mutation is unknown");
        failed = 1;
    }
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
