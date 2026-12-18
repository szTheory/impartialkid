/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef struct opcode_witness {
    uint8_t legal;
    uint8_t bytes;
    uint8_t phi;
    uint8_t flags_written;
} opcode_witness;

/* Transcribed independently from the Fairchild F8 User's Guide, Tables 1-2
 * through 1-5 and Table 2-7, and Guide to Programming, Appendix D.
 * S = 4 Phi, L = 6 Phi. The cycle values are
 * literal expected Phi counts, not production decoder metadata. Conditional
 * entries below are for W=0x1f and ISARL=0. */
static const opcode_witness opcode_table[256] = {
    { 1, 1, 4, 0x00u }, /* 00 */
    { 1, 1, 4, 0x00u }, /* 01 */
    { 1, 1, 4, 0x00u }, /* 02 */
    { 1, 1, 4, 0x00u }, /* 03 */
    { 1, 1, 4, 0x00u }, /* 04 */
    { 1, 1, 4, 0x00u }, /* 05 */
    { 1, 1, 4, 0x00u }, /* 06 */
    { 1, 1, 4, 0x00u }, /* 07 */
    { 1, 1, 16, 0x00u }, /* 08 */
    { 1, 1, 16, 0x00u }, /* 09 */
    { 1, 1, 4, 0x00u }, /* 0a */
    { 1, 1, 4, 0x00u }, /* 0b */
    { 1, 1, 16, 0x00u }, /* 0c */
    { 1, 1, 16, 0x00u }, /* 0d */
    { 1, 1, 16, 0x00u }, /* 0e */
    { 1, 1, 16, 0x00u }, /* 0f */
    { 1, 1, 16, 0x00u }, /* 10 */
    { 1, 1, 16, 0x00u }, /* 11 */
    { 1, 1, 4, 0x0fu }, /* 12 */
    { 1, 1, 4, 0x0fu }, /* 13 */
    { 1, 1, 4, 0x0fu }, /* 14 */
    { 1, 1, 4, 0x0fu }, /* 15 */
    { 1, 1, 10, 0x00u }, /* 16 */
    { 1, 1, 10, 0x00u }, /* 17 */
    { 1, 1, 4, 0x0fu }, /* 18 */
    { 1, 1, 4, 0x0fu }, /* 19 */
    { 1, 1, 8, 0x10u }, /* 1a */
    { 1, 1, 8, 0x10u }, /* 1b */
    { 1, 1, 8, 0x00u }, /* 1c */
    { 1, 1, 8, 0x1fu }, /* 1d */
    { 1, 1, 4, 0x00u }, /* 1e */
    { 1, 1, 4, 0x0fu }, /* 1f */
    { 1, 2, 10, 0x00u }, /* 20 */
    { 1, 2, 10, 0x0fu }, /* 21 */
    { 1, 2, 10, 0x0fu }, /* 22 */
    { 1, 2, 10, 0x0fu }, /* 23 */
    { 1, 2, 10, 0x0fu }, /* 24 */
    { 1, 2, 10, 0x0fu }, /* 25 */
    { 1, 2, 16, 0x0fu }, /* 26 */
    { 1, 2, 16, 0x00u }, /* 27 */
    { 1, 3, 26, 0x00u }, /* 28 */
    { 1, 3, 22, 0x00u }, /* 29 */
    { 1, 3, 24, 0x00u }, /* 2a */
    { 1, 1, 4, 0x00u }, /* 2b */
    { 1, 1, 8, 0x00u }, /* 2c */
    { 0, 1, 0, 0x00u }, /* 2d */
    { 0, 1, 0, 0x00u }, /* 2e */
    { 0, 1, 0, 0x00u }, /* 2f */
    { 1, 1, 6, 0x0fu }, /* 30 */
    { 1, 1, 6, 0x0fu }, /* 31 */
    { 1, 1, 6, 0x0fu }, /* 32 */
    { 1, 1, 6, 0x0fu }, /* 33 */
    { 1, 1, 6, 0x0fu }, /* 34 */
    { 1, 1, 6, 0x0fu }, /* 35 */
    { 1, 1, 6, 0x0fu }, /* 36 */
    { 1, 1, 6, 0x0fu }, /* 37 */
    { 1, 1, 6, 0x0fu }, /* 38 */
    { 1, 1, 6, 0x0fu }, /* 39 */
    { 1, 1, 6, 0x0fu }, /* 3a */
    { 1, 1, 6, 0x0fu }, /* 3b */
    { 1, 1, 6, 0x0fu }, /* 3c */
    { 1, 1, 6, 0x0fu }, /* 3d */
    { 1, 1, 6, 0x0fu }, /* 3e */
    { 0, 1, 0, 0x00u }, /* 3f */
    { 1, 1, 4, 0x00u }, /* 40 */
    { 1, 1, 4, 0x00u }, /* 41 */
    { 1, 1, 4, 0x00u }, /* 42 */
    { 1, 1, 4, 0x00u }, /* 43 */
    { 1, 1, 4, 0x00u }, /* 44 */
    { 1, 1, 4, 0x00u }, /* 45 */
    { 1, 1, 4, 0x00u }, /* 46 */
    { 1, 1, 4, 0x00u }, /* 47 */
    { 1, 1, 4, 0x00u }, /* 48 */
    { 1, 1, 4, 0x00u }, /* 49 */
    { 1, 1, 4, 0x00u }, /* 4a */
    { 1, 1, 4, 0x00u }, /* 4b */
    { 1, 1, 4, 0x00u }, /* 4c */
    { 1, 1, 4, 0x00u }, /* 4d */
    { 1, 1, 4, 0x00u }, /* 4e */
    { 0, 1, 0, 0x00u }, /* 4f */
    { 1, 1, 4, 0x00u }, /* 50 */
    { 1, 1, 4, 0x00u }, /* 51 */
    { 1, 1, 4, 0x00u }, /* 52 */
    { 1, 1, 4, 0x00u }, /* 53 */
    { 1, 1, 4, 0x00u }, /* 54 */
    { 1, 1, 4, 0x00u }, /* 55 */
    { 1, 1, 4, 0x00u }, /* 56 */
    { 1, 1, 4, 0x00u }, /* 57 */
    { 1, 1, 4, 0x00u }, /* 58 */
    { 1, 1, 4, 0x00u }, /* 59 */
    { 1, 1, 4, 0x00u }, /* 5a */
    { 1, 1, 4, 0x00u }, /* 5b */
    { 1, 1, 4, 0x00u }, /* 5c */
    { 1, 1, 4, 0x00u }, /* 5d */
    { 1, 1, 4, 0x00u }, /* 5e */
    { 0, 1, 0, 0x00u }, /* 5f */
    { 1, 1, 4, 0x00u }, /* 60 */
    { 1, 1, 4, 0x00u }, /* 61 */
    { 1, 1, 4, 0x00u }, /* 62 */
    { 1, 1, 4, 0x00u }, /* 63 */
    { 1, 1, 4, 0x00u }, /* 64 */
    { 1, 1, 4, 0x00u }, /* 65 */
    { 1, 1, 4, 0x00u }, /* 66 */
    { 1, 1, 4, 0x00u }, /* 67 */
    { 1, 1, 4, 0x00u }, /* 68 */
    { 1, 1, 4, 0x00u }, /* 69 */
    { 1, 1, 4, 0x00u }, /* 6a */
    { 1, 1, 4, 0x00u }, /* 6b */
    { 1, 1, 4, 0x00u }, /* 6c */
    { 1, 1, 4, 0x00u }, /* 6d */
    { 1, 1, 4, 0x00u }, /* 6e */
    { 1, 1, 4, 0x00u }, /* 6f */
    { 1, 1, 4, 0x00u }, /* 70 */
    { 1, 1, 4, 0x00u }, /* 71 */
    { 1, 1, 4, 0x00u }, /* 72 */
    { 1, 1, 4, 0x00u }, /* 73 */
    { 1, 1, 4, 0x00u }, /* 74 */
    { 1, 1, 4, 0x00u }, /* 75 */
    { 1, 1, 4, 0x00u }, /* 76 */
    { 1, 1, 4, 0x00u }, /* 77 */
    { 1, 1, 4, 0x00u }, /* 78 */
    { 1, 1, 4, 0x00u }, /* 79 */
    { 1, 1, 4, 0x00u }, /* 7a */
    { 1, 1, 4, 0x00u }, /* 7b */
    { 1, 1, 4, 0x00u }, /* 7c */
    { 1, 1, 4, 0x00u }, /* 7d */
    { 1, 1, 4, 0x00u }, /* 7e */
    { 1, 1, 4, 0x00u }, /* 7f */
    { 1, 2, 12, 0x00u }, /* 80 */
    { 1, 2, 14, 0x00u }, /* 81 */
    { 1, 2, 14, 0x00u }, /* 82 */
    { 1, 2, 14, 0x00u }, /* 83 */
    { 1, 2, 14, 0x00u }, /* 84 */
    { 1, 2, 14, 0x00u }, /* 85 */
    { 1, 2, 14, 0x00u }, /* 86 */
    { 1, 2, 14, 0x00u }, /* 87 */
    { 1, 1, 10, 0x0fu }, /* 88 */
    { 1, 1, 10, 0x0fu }, /* 89 */
    { 1, 1, 10, 0x0fu }, /* 8a */
    { 1, 1, 10, 0x0fu }, /* 8b */
    { 1, 1, 10, 0x0fu }, /* 8c */
    { 1, 1, 10, 0x0fu }, /* 8d */
    { 1, 1, 10, 0x00u }, /* 8e */
    { 1, 2, 10, 0x00u }, /* 8f */
    { 1, 2, 14, 0x00u }, /* 90 */
    { 1, 2, 12, 0x00u }, /* 91 */
    { 1, 2, 12, 0x00u }, /* 92 */
    { 1, 2, 12, 0x00u }, /* 93 */
    { 1, 2, 12, 0x00u }, /* 94 */
    { 1, 2, 12, 0x00u }, /* 95 */
    { 1, 2, 12, 0x00u }, /* 96 */
    { 1, 2, 12, 0x00u }, /* 97 */
    { 1, 2, 12, 0x00u }, /* 98 */
    { 1, 2, 12, 0x00u }, /* 99 */
    { 1, 2, 12, 0x00u }, /* 9a */
    { 1, 2, 12, 0x00u }, /* 9b */
    { 1, 2, 12, 0x00u }, /* 9c */
    { 1, 2, 12, 0x00u }, /* 9d */
    { 1, 2, 12, 0x00u }, /* 9e */
    { 1, 2, 12, 0x00u }, /* 9f */
    { 1, 1, 8, 0x0fu }, /* a0 */
    { 1, 1, 8, 0x0fu }, /* a1 */
    { 1, 1, 16, 0x0fu }, /* a2 */
    { 1, 1, 16, 0x0fu }, /* a3 */
    { 1, 1, 16, 0x0fu }, /* a4 */
    { 1, 1, 16, 0x0fu }, /* a5 */
    { 1, 1, 16, 0x0fu }, /* a6 */
    { 1, 1, 16, 0x0fu }, /* a7 */
    { 1, 1, 16, 0x0fu }, /* a8 */
    { 1, 1, 16, 0x0fu }, /* a9 */
    { 1, 1, 16, 0x0fu }, /* aa */
    { 1, 1, 16, 0x0fu }, /* ab */
    { 1, 1, 16, 0x0fu }, /* ac */
    { 1, 1, 16, 0x0fu }, /* ad */
    { 1, 1, 16, 0x0fu }, /* ae */
    { 1, 1, 16, 0x0fu }, /* af */
    { 1, 1, 8, 0x00u }, /* b0 */
    { 1, 1, 8, 0x00u }, /* b1 */
    { 1, 1, 16, 0x00u }, /* b2 */
    { 1, 1, 16, 0x00u }, /* b3 */
    { 1, 1, 16, 0x00u }, /* b4 */
    { 1, 1, 16, 0x00u }, /* b5 */
    { 1, 1, 16, 0x00u }, /* b6 */
    { 1, 1, 16, 0x00u }, /* b7 */
    { 1, 1, 16, 0x00u }, /* b8 */
    { 1, 1, 16, 0x00u }, /* b9 */
    { 1, 1, 16, 0x00u }, /* ba */
    { 1, 1, 16, 0x00u }, /* bb */
    { 1, 1, 16, 0x00u }, /* bc */
    { 1, 1, 16, 0x00u }, /* bd */
    { 1, 1, 16, 0x00u }, /* be */
    { 1, 1, 16, 0x00u }, /* bf */
    { 1, 1, 4, 0x0fu }, /* c0 */
    { 1, 1, 4, 0x0fu }, /* c1 */
    { 1, 1, 4, 0x0fu }, /* c2 */
    { 1, 1, 4, 0x0fu }, /* c3 */
    { 1, 1, 4, 0x0fu }, /* c4 */
    { 1, 1, 4, 0x0fu }, /* c5 */
    { 1, 1, 4, 0x0fu }, /* c6 */
    { 1, 1, 4, 0x0fu }, /* c7 */
    { 1, 1, 4, 0x0fu }, /* c8 */
    { 1, 1, 4, 0x0fu }, /* c9 */
    { 1, 1, 4, 0x0fu }, /* ca */
    { 1, 1, 4, 0x0fu }, /* cb */
    { 1, 1, 4, 0x0fu }, /* cc */
    { 1, 1, 4, 0x0fu }, /* cd */
    { 1, 1, 4, 0x0fu }, /* ce */
    { 0, 1, 0, 0x00u }, /* cf */
    { 1, 1, 8, 0x0fu }, /* d0 */
    { 1, 1, 8, 0x0fu }, /* d1 */
    { 1, 1, 8, 0x0fu }, /* d2 */
    { 1, 1, 8, 0x0fu }, /* d3 */
    { 1, 1, 8, 0x0fu }, /* d4 */
    { 1, 1, 8, 0x0fu }, /* d5 */
    { 1, 1, 8, 0x0fu }, /* d6 */
    { 1, 1, 8, 0x0fu }, /* d7 */
    { 1, 1, 8, 0x0fu }, /* d8 */
    { 1, 1, 8, 0x0fu }, /* d9 */
    { 1, 1, 8, 0x0fu }, /* da */
    { 1, 1, 8, 0x0fu }, /* db */
    { 1, 1, 8, 0x0fu }, /* dc */
    { 1, 1, 8, 0x0fu }, /* dd */
    { 1, 1, 8, 0x0fu }, /* de */
    { 0, 1, 0, 0x00u }, /* df */
    { 1, 1, 4, 0x0fu }, /* e0 */
    { 1, 1, 4, 0x0fu }, /* e1 */
    { 1, 1, 4, 0x0fu }, /* e2 */
    { 1, 1, 4, 0x0fu }, /* e3 */
    { 1, 1, 4, 0x0fu }, /* e4 */
    { 1, 1, 4, 0x0fu }, /* e5 */
    { 1, 1, 4, 0x0fu }, /* e6 */
    { 1, 1, 4, 0x0fu }, /* e7 */
    { 1, 1, 4, 0x0fu }, /* e8 */
    { 1, 1, 4, 0x0fu }, /* e9 */
    { 1, 1, 4, 0x0fu }, /* ea */
    { 1, 1, 4, 0x0fu }, /* eb */
    { 1, 1, 4, 0x0fu }, /* ec */
    { 1, 1, 4, 0x0fu }, /* ed */
    { 1, 1, 4, 0x0fu }, /* ee */
    { 0, 1, 0, 0x00u }, /* ef */
    { 1, 1, 4, 0x0fu }, /* f0 */
    { 1, 1, 4, 0x0fu }, /* f1 */
    { 1, 1, 4, 0x0fu }, /* f2 */
    { 1, 1, 4, 0x0fu }, /* f3 */
    { 1, 1, 4, 0x0fu }, /* f4 */
    { 1, 1, 4, 0x0fu }, /* f5 */
    { 1, 1, 4, 0x0fu }, /* f6 */
    { 1, 1, 4, 0x0fu }, /* f7 */
    { 1, 1, 4, 0x0fu }, /* f8 */
    { 1, 1, 4, 0x0fu }, /* f9 */
    { 1, 1, 4, 0x0fu }, /* fa */
    { 1, 1, 4, 0x0fu }, /* fb */
    { 1, 1, 4, 0x0fu }, /* fc */
    { 1, 1, 4, 0x0fu }, /* fd */
    { 1, 1, 4, 0x0fu }, /* fe */
    { 0, 1, 0, 0x00u }, /* ff */
};

static int fail(const char *message, unsigned opcode)
{
    fprintf(stderr, "ASSERT_FAIL: %s opcode=%02x\n", message, opcode);
    return 0;
}

static int create_machine(const uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE],
                          ik_machine **out_machine)
{
    static uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    ik_channel_f_media media;
    ik_allocator allocator = {0};
    ik_status status;

    memset(psu2, 0, sizeof(psu2));
    media.psu1.data = psu1;
    media.psu1.size = IK_CHANNEL_F_FIRMWARE_SIZE;
    media.psu2.data = psu2;
    media.psu2.size = sizeof(psu2);
    media.cart.data = NULL;
    media.cart.size = 0u;

    status = ik_machine_create(out_machine, allocator);
    if (status != IK_STATUS_OK) return fail("machine creation failed", 0u);
    status = ik_machine_load_channel_f(*out_machine, &media);
    if (status == IK_STATUS_OK) status = ik_machine_cold_reset(*out_machine);
    if (status != IK_STATUS_OK) {
        ik_machine_destroy(*out_machine);
        *out_machine = NULL;
        return fail("original-profile fixture setup failed", 0u);
    }
    return 1;
}

static int make_machine_operands(uint8_t opcode, uint8_t first, uint8_t second,
                                 ik_machine **out_machine)
{
    static uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    memset(psu1, 0, sizeof(psu1));
    psu1[0] = 0x20u;
    psu1[1] = 0x1fu;
    psu1[2] = 0x59u;
    psu1[3] = 0x1du;
    psu1[4] = opcode;
    psu1[5] = first;
    psu1[6] = second;
    return create_machine(psu1, out_machine);
}

static int make_machine(uint8_t opcode, ik_machine **out_machine)
{
    return make_machine_operands(opcode, 0u, 0u, out_machine);
}

static int make_program_machine(const uint8_t *program, size_t size,
                                uint16_t data_address, uint8_t data_byte,
                                ik_machine **out_machine)
{
    static uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    if (program == NULL || size > sizeof(psu1) || data_address >= sizeof(psu1)) {
        return fail("invalid generated program extent", 0u);
    }
    memset(psu1, 0, sizeof(psu1));
    memcpy(psu1, program, size);
    psu1[data_address] = data_byte;
    return create_machine(psu1, out_machine);
}

static int run_exact(ik_machine *machine, uint64_t budget, ik_run_result *result)
{
    return ik_machine_run(machine, budget, result) == IK_STATUS_OK;
}

static int run_opcode_witnesses(void)
{
    unsigned opcode;

    for (opcode = 0u; opcode < 256u; ++opcode) {
        const opcode_witness *expected = &opcode_table[opcode];
        ik_machine *machine = NULL;
        ik_run_result result;
        ik_snapshot before;
        ik_snapshot after;
        int ok = 1;

        if (!make_machine((uint8_t)opcode, &machine)) return 0;
        if (!run_exact(machine, 10u, &result) || result.guest_cycles != 10u ||
            !run_exact(machine, 4u, &result) || result.guest_cycles != 4u ||
            !run_exact(machine, 8u, &result) || result.guest_cycles != 8u ||
            ik_machine_snapshot(machine, &before) != IK_STATUS_OK) {
            ik_machine_destroy(machine);
            return fail("could not seed opcode witness", opcode);
        }

        if (!expected->legal) {
            if (!run_exact(machine, 32u, &result) ||
                result.stop_reason != IK_STOP_ILLEGAL_OPCODE ||
                result.guest_cycles != 0u || result.last_opcode != opcode) {
                ok = fail("reserved encoding did not trap before retirement", opcode);
            }
            ik_machine_destroy(machine);
            if (!ok) return 0;
            continue;
        }

        if (!run_exact(machine, expected->phi - 1u, &result) ||
            result.guest_cycles != 0u || result.stop_reason != IK_STOP_BUDGET ||
            result.has_fetch || ik_machine_snapshot(machine, &after) != IK_STATUS_OK ||
            memcmp(&before, &after, sizeof(before)) != 0) {
            ik_machine_destroy(machine);
            return fail("instruction started with one Phi missing", opcode);
        }
        if (!run_exact(machine, expected->phi, &result) ||
            result.guest_cycles != expected->phi ||
            result.last_opcode != opcode ||
            result.stop_reason != IK_STOP_BUDGET) {
            ik_machine_destroy(machine);
            return fail("legal encoding did not retire at its source-derived Phi boundary",
                        opcode);
        }
        if (opcode != 0x0cu && opcode != 0x0du && opcode != 0x1cu &&
            opcode != 0x28u && opcode != 0x29u &&
            !(opcode >= 0x80u && opcode <= 0x87u) &&
            !(opcode >= 0x8fu && opcode <= 0x9fu) &&
            result.pc0 != (uint16_t)(4u + expected->bytes)) {
            ik_machine_destroy(machine);
            return fail("instruction consumed a different number of operand bytes", opcode);
        }
        if (!run_exact(machine, 0u, &result) || result.guest_cycles != 0u ||
            ik_machine_snapshot(machine, &after) != IK_STATUS_OK) {
            ik_machine_destroy(machine);
            return fail("zero-budget observation failed", opcode);
        }
        if (((before.w ^ after.w) & (uint8_t)~expected->flags_written) != 0u) {
            ik_machine_destroy(machine);
            return fail("instruction changed an undocumented W flag", opcode);
        }
        ik_machine_destroy(machine);
    }
    return 1;
}

static int test_budget_atomicity(void)
{
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot before;
    ik_snapshot after;

    if (!make_machine(0x2au, &machine)) return 0;
    if (!run_exact(machine, 10u, &result) || result.guest_cycles != 10u ||
        !run_exact(machine, 4u, &result) || result.guest_cycles != 4u ||
        !run_exact(machine, 8u, &result) || result.guest_cycles != 8u ||
        ik_machine_snapshot(machine, &before) != IK_STATUS_OK) {
        ik_machine_destroy(machine);
        return fail("opcode setup failed", 0x2au);
    }
    if (!run_exact(machine, 23u, &result) || result.guest_cycles != 0u ||
        result.stop_reason != IK_STOP_BUDGET ||
        ik_machine_snapshot(machine, &after) != IK_STATUS_OK ||
        memcmp(&before, &after, sizeof(before)) != 0) {
        ik_machine_destroy(machine);
        return fail("one-Phi-short DCI budget changed machine state", 0x2au);
    }
    if (!run_exact(machine, 24u, &result) || result.guest_cycles != 24u ||
        result.last_opcode != 0x2au || result.dc0 != 0u) {
        ik_machine_destroy(machine);
        return fail("DCI did not retire at its independent 24-Phi boundary", 0x2au);
    }
    ik_machine_destroy(machine);
    return 1;
}

static int test_branches_and_call_stack(void)
{
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    const uint8_t call_program[] = {0x20u, 0xffu, 0x28u, 0x01u, 0x06u};
    const uint8_t jump_program[] = {0x20u, 0xffu, 0x29u, 0x01u, 0x06u};

    if (!make_machine_operands(0x81u, 0xfeu, 0u, &machine) ||
        !run_exact(machine, 22u, &result) || !run_exact(machine, 14u, &result) ||
        result.guest_cycles != 14u || result.pc0 != 3u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("ROMC 01 did not add a signed offset to the displacement address", 0x81u);
    }
    ik_machine_destroy(machine);

    if (!make_machine_operands(0x80u, 0x7fu, 0u, &machine) ||
        !run_exact(machine, 22u, &result) || !run_exact(machine, 12u, &result) ||
        result.guest_cycles != 12u || result.pc0 != 6u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("untaken BT did not skip its displacement in three S cycles", 0x80u);
    }
    ik_machine_destroy(machine);

    if (!make_machine_operands(0x91u, 0xfeu, 0u, &machine) ||
        !run_exact(machine, 22u, &result) || !run_exact(machine, 12u, &result) ||
        result.guest_cycles != 12u || result.pc0 != 6u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("untaken BF did not preserve the fallthrough address", 0x91u);
    }
    ik_machine_destroy(machine);

    if (!make_machine_operands(0x90u, 0x7fu, 0u, &machine) ||
        !run_exact(machine, 22u, &result) || !run_exact(machine, 14u, &result) ||
        result.guest_cycles != 14u || result.pc0 != 0x0084u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("empty BF condition did not take its signed forward displacement", 0x90u);
    }
    ik_machine_destroy(machine);

    if (!make_program_machine(call_program, sizeof(call_program), 0x0106u, 0x1cu, &machine) ||
        !run_exact(machine, 36u, &result) || result.pc0 != 0x0106u || result.pc1 != 5u ||
        !run_exact(machine, 8u, &result) || result.pc0 != 5u ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK || snapshot.pc1 != 5u ||
        snapshot.accumulator != 1u || snapshot.w != 0u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("PI and POP did not preserve the return counter", 0x28u);
    }
    ik_machine_destroy(machine);

    if (!make_program_machine(jump_program, sizeof(jump_program), 0x03ffu, 0u, &machine) ||
        !run_exact(machine, 32u, &result) || result.pc0 != 0x0106u || result.pc1 != 0u ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.accumulator != 1u || snapshot.w != 0u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("JMP did not leave the target high byte in A", 0x29u);
    }
    ik_machine_destroy(machine);
    return 1;
}

static int test_isar_and_data_counters(void)
{
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    const uint8_t indirect_program[] = {
        0x20u, 0xa5u, 0x64u, 0x6fu, 0x5du, 0x4eu
    };
    const uint8_t dcounter_program[] = {
        0x2au, 0x00u, 0x10u, 0x16u,
        0x2au, 0x00u, 0x10u, 0x20u, 0x00u, 0x17u,
        0x2au, 0x00u, 0x10u, 0x16u
    };
    const uint8_t exchange_program[] = {
        0x2au, 0x00u, 0x04u, 0x2cu,
        0x2au, 0x00u, 0x03u, 0x2cu
    };

    if (!make_program_machine(indirect_program, sizeof(indirect_program), 0x03ffu, 0u,
                              &machine) ||
        !run_exact(machine, 22u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.isar != 0x20u || snapshot.scratchpad[0x27] != 0xa5u ||
        !run_exact(machine, 4u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.isar != 0x27u || snapshot.accumulator != 0u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("ISAR low-bank increment/decrement did not wrap within the bank", 0x5du);
    }
    ik_machine_destroy(machine);

    if (!make_program_machine(dcounter_program, sizeof(dcounter_program), 0x10u, 0xa5u,
                              &machine) ||
        !run_exact(machine, 112u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.accumulator != 0xa5u || snapshot.dc0 != 0x0011u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("LM/ST ROMC reads, writes, or data-counter increments disagreed", 0x16u);
    }
    ik_machine_destroy(machine);

    if (!make_program_machine(exchange_program, sizeof(exchange_program), 0x03ffu, 0u,
                              &machine) ||
        !run_exact(machine, 64u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.dc0 != 0x0004u || snapshot.dc1 != 0x0003u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("XDC did not exchange the two independently loaded counters", 0x2cu);
    }
    ik_machine_destroy(machine);
    return 1;
}

static int test_flags_decimal_and_interrupt_control(void)
{
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    const uint8_t arithmetic_program[] = {
        0x20u, 0x7fu, 0x24u, 0x01u,
        0x20u, 0x80u, 0x24u, 0x80u
    };
    const uint8_t decimal_program[] = {
        0x2au, 0x00u, 0x10u, 0x20u, 0x57u,
        0x24u, 0x66u, 0x89u
    };
    const uint8_t interrupt_program[] = {0x1bu, 0x2bu, 0x1au, 0x1bu, 0x2bu};

    if (!make_program_machine(arithmetic_program, sizeof(arithmetic_program), 0x0010u,
                              0u, &machine) ||
        !run_exact(machine, 20u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.accumulator != 0x80u || snapshot.w != 0x08u ||
        !run_exact(machine, 20u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.accumulator != 0u || snapshot.w != 0x0fu) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("F3850 arithmetic overflow/carry/zero/sign flags disagreed", 0x24u);
    }
    ik_machine_destroy(machine);

    if (!make_program_machine(decimal_program, sizeof(decimal_program), 0x0010u,
                              0x60u, &machine) ||
        !run_exact(machine, 54u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.accumulator != 0x17u || (snapshot.w & 0x02u) == 0u ||
        snapshot.dc0 != 0x0011u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("AI H'66' followed by AMD did not produce decimal 17 with carry", 0x89u);
    }
    ik_machine_destroy(machine);

    if (!make_program_machine(interrupt_program, sizeof(interrupt_program), 0x03ffu,
                              0u, &machine) ||
        !run_exact(machine, 8u, &result) || result.pc0 != 1u ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK || (snapshot.w & 0x10u) == 0u ||
        !run_exact(machine, 4u, &result) || result.pc0 != 2u ||
        !run_exact(machine, 8u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK || (snapshot.w & 0x10u) != 0u ||
        !run_exact(machine, 8u, &result) || result.pc0 != 4u ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK || (snapshot.w & 0x10u) == 0u ||
        ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK || snapshot.w != 0u ||
        snapshot.pc0 != 0u || snapshot.pc1 != 0u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("DI/EI, no-source interrupt behavior, or reset state disagreed", 0x1au);
    }
    ik_machine_destroy(machine);
    return 1;
}

static int signed_value(unsigned byte)
{
    return byte < 128u ? (int)byte : (int)byte - 256;
}

/* A signed range check gives an independent overflow oracle for the
 * carry-out XOR used by the F3850 ALU. */
static unsigned binary_flags(unsigned byte, int signed_result, int carry)
{
    return (byte < 128u ? 1u : 0u) | (carry ? 2u : 0u) |
           (byte == 0u ? 4u : 0u) |
           (signed_result < -128 || signed_result > 127 ? 8u : 0u);
}

static int check_alu(unsigned opcode, unsigned left, unsigned right,
                     unsigned accumulator, unsigned flags)
{
    const unsigned icb = ((left ^ right) & 1u) << 4u;
    uint8_t program[] = {
        0x20u, (uint8_t)right, 0x50u,  /* Also prepare scratchpad R0. */
        icb ? 0x1bu : 0x1au,
        0x2au, 0x00u, 0x20u,         /* Also prepare the memory operand. */
        0x20u, (uint8_t)left, (uint8_t)opcode, (uint8_t)right
    };
    const opcode_witness *witness = &opcode_table[opcode];
    ik_machine *machine = NULL;
    ik_snapshot snapshot;
    ik_run_result result;
    int ok;

    if (!make_program_machine(program, sizeof(program), 0x0020u, (uint8_t)right,
                              &machine)) return 0;
    ok = run_exact(machine, 56u, &result) && result.guest_cycles == 56u &&
         run_exact(machine, witness->phi, &result) &&
         result.guest_cycles == witness->phi && result.pc0 == 9u + witness->bytes &&
         ik_machine_snapshot(machine, &snapshot) == IK_STATUS_OK &&
         snapshot.accumulator == accumulator && snapshot.w == (flags | icb) &&
         snapshot.dc0 == (opcode >= 0x88u && opcode <= 0x8du ? 0x21u : 0x20u) &&
         snapshot.scratchpad[0] == right;
    ik_machine_destroy(machine);
    if (ok) return 1;
    fprintf(stderr, "ALU operands A=%02x operand=%02x expected A=%02x W=%02x\n",
            left, right, accumulator, flags | icb);
    return fail("generated arithmetic/status witness disagreed", opcode);
}

static int test_binary_alu_matrix(void)
{
    unsigned left;
    unsigned right;

    for (left = 0u; left < 256u; ++left) {
        for (right = 0u; right < 256u; ++right) {
            unsigned sum = (left + right) % 256u;
            int signed_sum = signed_value(left) + signed_value(right);
            unsigned sum_flags = binary_flags(sum, signed_sum, left + right >= 256u);
            unsigned diff = (256u + right - left) % 256u;
            int signed_diff = signed_value(right) - signed_value(left);
            unsigned diff_flags = binary_flags(diff, signed_diff, right >= left);

            if (!check_alu(0x24u, left, right, sum, sum_flags) ||
                !check_alu(0x88u, left, right, sum, sum_flags) ||
                !check_alu(0xc0u, left, right, sum, sum_flags) ||
                !check_alu(0x25u, left, right, left, diff_flags) ||
                !check_alu(0x8du, left, right, left, diff_flags)) return 0;
        }
    }
    return 1;
}

static unsigned packed_decimal(unsigned value)
{
    return 16u * (value / 10u) + value % 10u;
}

static int test_decimal_alu_matrix(void)
{
    unsigned augend;
    unsigned addend;

    for (augend = 0u; augend < 100u; ++augend) {
        for (addend = 0u; addend < 100u; ++addend) {
            unsigned left = packed_decimal(augend) + 0x66u;
            unsigned right = packed_decimal(addend);
            unsigned result = packed_decimal((augend + addend) % 100u);
            unsigned flags = binary_flags((left + right) % 256u,
                                          signed_value(left) + signed_value(right),
                                          augend + addend >= 100u);
            if (!check_alu(0x89u, left, right, result, flags) ||
                !check_alu(0xd0u, left, right, result, flags)) return 0;
        }
    }
    /* Without priming, the digit correction wraps independently. */
    return check_alu(0x89u, 0u, 0u, 0xaau, 0x05u) &&
           check_alu(0xd0u, 0x0fu, 0x01u, 0xb0u, 0x01u);
}

static int check_branch(unsigned opcode, unsigned w, unsigned isar_low,
                        uint8_t displacement, uint16_t target, unsigned clocks)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE] = {
        [0] = 0x29u, 0x01u, 0x00u,
        [0x0100] = 0x20u, (uint8_t)w, 0x59u, 0x1du, 0x67u,
        (uint8_t)(0x68u + isar_low), (uint8_t)opcode, displacement
    };
    ik_machine *machine = NULL;
    ik_snapshot before;
    ik_snapshot after;
    ik_run_result result;
    int ok;

    if (!create_machine(psu1, &machine)) return 0;
    ok = run_exact(machine, 52u, &result) && result.pc0 == 0x0106u &&
         ik_machine_snapshot(machine, &before) == IK_STATUS_OK &&
         run_exact(machine, clocks - 1u, &result) && result.guest_cycles == 0u &&
         !result.has_fetch && result.stop_reason == IK_STOP_BUDGET &&
         ik_machine_snapshot(machine, &after) == IK_STATUS_OK &&
         memcmp(&before, &after, sizeof(before)) == 0 &&
         run_exact(machine, clocks, &result) && result.guest_cycles == clocks &&
         result.pc0 == target && result.stop_reason == IK_STOP_BUDGET &&
         result.first_fetch == 0x0106u && result.last_fetch == 0x0107u &&
         ik_machine_snapshot(machine, &after) == IK_STATUS_OK &&
         after.w == w && after.isar == 0x38u + isar_low && after.pc1 == before.pc1 &&
         after.accumulator == before.accumulator;
    ik_machine_destroy(machine);
    if (ok) return 1;
    fprintf(stderr, "Branch W=%02x ISARL=%u disp=%02x expected PC0=%04x Phi=%u\n",
            w, isar_low, (unsigned)displacement, (unsigned)target, clocks);
    return fail("generated branch witness disagreed", opcode);
}

static int test_branch_matrix(void)
{
    static const struct {
        uint8_t displacement;
        uint16_t target;
    } offsets[] = {
        {0x80u, 0x0087u}, {0xffu, 0x0106u}, {0x00u, 0x0107u}, {0x7fu, 0x0186u}
    };
    size_t offset;
    unsigned mask;
    unsigned w;
    unsigned low;

    for (offset = 0u; offset < sizeof(offsets) / sizeof(offsets[0]); ++offset) {
        for (w = 0u; w < 32u; ++w) {
            for (mask = 0u; mask < 16u; ++mask) {
                int overlap = (mask & w) != 0u;
                if (!check_branch(0x90u + mask, w, 0u, offsets[offset].displacement,
                                  overlap ? 0x0108u : offsets[offset].target,
                                  overlap ? 12u : 14u)) return 0;
                if (mask < 8u &&
                    !check_branch(0x80u + mask, w, 0u, offsets[offset].displacement,
                                  overlap ? offsets[offset].target : 0x0108u,
                                  overlap ? 14u : 12u)) return 0;
            }
        }
        for (low = 0u; low < 8u; ++low) {
            if (!check_branch(0x8fu, 0x1fu, low, offsets[offset].displacement,
                              low == 7u ? 0x0108u : offsets[offset].target,
                              low == 7u ? 8u : 10u)) return 0;
        }
    }
    return 1;
}

typedef struct guest_program {
    uint8_t bytes[1024];
    size_t size;
} guest_program;

static int emit(guest_program *program, uint8_t byte)
{
    if (program->size >= sizeof(program->bytes)) return 0;
    program->bytes[program->size++] = byte;
    return 1;
}

static int emit_li(guest_program *program, uint8_t value)
{
    return emit(program, 0x20u) && emit(program, value);
}

static int emit_outs(guest_program *program, uint8_t port)
{
    return emit(program, (uint8_t)(0xb0u | port));
}

static int emit_pixel(guest_program *program, uint8_t x, uint8_t y, uint8_t color)
{
    uint8_t x_pin = (uint8_t)((uint8_t)~x & 0x7fu);
    uint8_t y_pin = (uint8_t)((uint8_t)~y & 0x3fu);
    uint8_t color_pin = (uint8_t)(((uint8_t)~color & 0x03u) << 6u);
    return emit_li(program, x_pin) && emit_outs(program, 4u) &&
           emit_li(program, y_pin) && emit_outs(program, 5u) &&
           emit_li(program, color_pin) && emit_outs(program, 1u) &&
           emit_li(program, 0x20u) && emit_outs(program, 0u) &&
           emit_li(program, 0u) && emit_outs(program, 0u);
}

static int make_video_program(guest_program *program, uint8_t background_mode)
{
    size_t loop_address;
    memset(program, 0, sizeof(*program));
    if (!emit_pixel(program, 125u, 4u, (background_mode & 1u) ? 2u : 1u) ||
        !emit_pixel(program, 126u, 4u, (background_mode & 2u) ? 2u : 1u) ||
        !emit_pixel(program, 4u, 4u, 0u) ||
        !emit_pixel(program, 5u, 4u, 1u) ||
        !emit_pixel(program, 6u, 4u, 2u) ||
        !emit_pixel(program, 7u, 4u, 3u) ||
        !emit_pixel(program, 105u, 61u, 2u)) {
        return 0;
    }
    loop_address = program->size;
    return emit(program, 0x29u) && emit(program, (uint8_t)(loop_address >> 8u)) &&
           emit(program, (uint8_t)loop_address);
}

static int run_frame(ik_machine *machine, ik_run_result *result,
                     uint8_t *video, size_t video_capacity, ik_video_info *video_info,
                     int16_t *audio, size_t audio_capacity, ik_audio_info *audio_info)
{
    if (ik_machine_run(machine, UINT64_C(100000), result) != IK_STATUS_OK ||
        !result->frame_completed ||
        ik_machine_video(machine, video, video_capacity, video_info) != IK_STATUS_OK ||
        ik_machine_audio(machine, audio, audio_capacity, audio_info) != IK_STATUS_OK) {
        return 0;
    }
    return 1;
}

static int test_indirect_cart_boot_draws(void)
{
    static const uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE] = {
        0x20u, 0x08u, 0x06u,       /* QU = 08 */
        0x20u, 0x02u, 0x07u,       /* QL = 02 */
        0x2au, 0x00u, 0x41u,       /* DC is unrelated to the cart target */
        0x20u, 0xffu, 0x8eu,       /* Signed ADC moves DC back to 0040 */
        0x20u, 0x01u, 0x59u, 0x1du, /* W bit zero is sign */
        0x02u, 0x04u, 0x03u, 0x05u, /* Copy Q to K through the accumulator */
        0x0du                      /* LR P0,Q */
    };
    static const uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE] = {0};
    static const uint8_t cart[] = {
        0x2bu, 0x2bu,
        0x81u, 0x04u,             /* When sign is set, reach the drawing code. */
        0x29u, 0x08u, 0x04u,       /* Otherwise remain on a blank frame. */
        0x20u, 0x7bu, 0xb4u, 0x20u, 0x3bu, 0xb5u,
        0x20u, 0x7fu, 0xb1u, 0x20u, 0x20u, 0xb0u,
        0x29u, 0x08u, 0x13u
    };
    const ik_channel_f_media media = {
        {psu1, sizeof(psu1)}, {psu2, sizeof(psu2)}, {cart, sizeof(cart)}
    };
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    uint8_t color;
    int ok = ik_machine_create(&machine, (ik_allocator){0}) == IK_STATUS_OK &&
        ik_machine_load_channel_f(machine, &media) == IK_STATUS_OK &&
        ik_machine_cold_reset(machine) == IK_STATUS_OK &&
        run_exact(machine, UINT64_C(100000), &result) && result.frame_completed &&
        result.has_cartridge_fetch && result.first_cartridge_fetch == 0x0802u &&
        ik_machine_snapshot(machine, &snapshot) == IK_STATUS_OK &&
        snapshot.scratchpad[12] == 8u && snapshot.scratchpad[13] == 2u &&
        snapshot.dc0 == 0x0040u && snapshot.pc1 == 0u &&
        ik_machine_vram_read(machine, 4u, 4u, &color) == IK_STATUS_OK && color == 2u;
    ik_machine_destroy(machine);
    return ok || fail("firmware indirect cart entry did not draw its first-frame pixel", 0x0du);
}

static int test_media_load_and_rejected_replacement(int with_cart)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE] = {
        0x29u, 0x04u, 0x00u        /* JMP into PSU 2. */
    };
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE] = {
        0x20u, 0xa5u, 0x50u,      /* Mark PSU 2 in scratchpad register 0. */
        0x2au, 0x08u, 0x00u, 0x16u, 0x25u, 0xffu, /* Compare cart byte to idle. */
        0x84u, 0x04u,             /* If idle, branch to the PSU 2 loop. */
        0x29u, 0x08u, 0x00u,      /* Otherwise execute the cartridge. */
        0x90u, 0xffu
    };
    uint8_t cart[] = {
        0x20u, 0x5au, 0x51u,      /* Mark cart in scratchpad register 1. */
        0x90u, 0xffu
    };
    const ik_channel_f_media media = {
        {psu1, sizeof(psu1)}, {psu2, sizeof(psu2)},
        {with_cart ? cart : NULL, with_cart ? sizeof(cart) : 0u}
    };
    const ik_channel_f_media bad_replacements[] = {
        {{NULL, 0u}, media.psu2, media.cart},
        {media.psu1, {psu2, sizeof(psu2) - 1u}, media.cart},
        {media.psu1, media.psu2, {NULL, 1u}}
    };
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    size_t index;
    const char *failure = NULL;

    if (ik_machine_create(&machine, (ik_allocator){0}) != IK_STATUS_OK ||
        ik_machine_load_channel_f(machine, &media) != IK_STATUS_OK ||
        ik_machine_cold_reset(machine) != IK_STATUS_OK) {
        failure = "original-profile media setup failed";
        goto done;
    }
    memset(psu1, 0xff, sizeof(psu1));
    memset(psu2, 0xff, sizeof(psu2));
    memset(cart, 0xff, sizeof(cart));
    if (!run_exact(machine, UINT64_C(100000), &result) || !result.frame_completed ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.scratchpad[0] != 0xa5u ||
        snapshot.scratchpad[1] != (with_cart ? 0x5au : 0u)) {
        failure = "guest did not execute from its copied firmware and optional cart";
        goto done;
    }
    for (index = 0u; index < sizeof(bad_replacements) / sizeof(bad_replacements[0]); ++index) {
        if (ik_machine_load_channel_f(machine, &bad_replacements[index]) != IK_STATUS_INVALID_IMAGE) {
            failure = "malformed replacement media was accepted";
            goto done;
        }
    }
    if (!run_exact(machine, UINT64_C(100000), &result) || !result.frame_completed ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.scratchpad[0] != 0xa5u ||
        snapshot.scratchpad[1] != (with_cart ? 0x5au : 0u)) {
        failure = "rejected replacement did not preserve the running guest";
    }

done:
    ik_machine_destroy(machine);
    return failure == NULL || fail(failure, 0u);
}

static int test_video_palette_crop_and_write_strobe(void)
{
    static const uint8_t white[3] = {255u, 255u, 255u};
    static const uint8_t backgrounds[4][3] = {
        {0u, 0u, 0u}, {96u, 192u, 255u},
        {192u, 192u, 192u}, {128u, 255u, 128u}
    };
    static const uint8_t foreground[3][3] = {
        {0u, 0u, 255u}, {255u, 0u, 0u}, {0u, 255u, 0u}
    };
    uint8_t video[IK_CHANNEL_F_VIDEO_WIDTH * IK_CHANNEL_F_VIDEO_HEIGHT * 3u];
    int16_t audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info video_info;
    ik_audio_info audio_info;
    ik_run_result result;
    unsigned mode;

    for (mode = 0u; mode < 4u; ++mode) {
        guest_program program;
        ik_machine *machine = NULL;
        size_t bg_pixel = 0u;
        size_t pixel1 = 3u;
        size_t pixel2 = 6u;
        size_t pixel3 = 9u;
        size_t edge = ((size_t)57u * IK_CHANNEL_F_VIDEO_WIDTH + 101u) * 3u;
        if (!make_video_program(&program, (uint8_t)mode) ||
            !make_program_machine(program.bytes, program.size, 0x03ffu, 0u, &machine) ||
            !run_frame(machine, &result, video, sizeof(video), &video_info,
                       audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME, &audio_info)) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("generated VRAM writes did not complete a cropped frame", mode);
        }
        if (video_info.width != IK_CHANNEL_F_VIDEO_WIDTH ||
            video_info.height != IK_CHANNEL_F_VIDEO_HEIGHT ||
            video_info.pitch != IK_CHANNEL_F_VIDEO_WIDTH * 3u ||
            memcmp(video + bg_pixel, backgrounds[mode], 3u) != 0 ||
            memcmp(video + pixel1, mode == 0u ? white : foreground[0], 3u) != 0 ||
            memcmp(video + pixel2, mode == 0u ? white : foreground[1], 3u) != 0 ||
            memcmp(video + pixel3, mode == 0u ? white : foreground[2], 3u) != 0 ||
            memcmp(video + edge, white, 3u) != 0) {
            ik_machine_destroy(machine);
            return fail("two-cell line palette, foreground RGB, or crop edge disagreed", mode);
        }
        ik_machine_destroy(machine);
    }

    {
        static const uint8_t unstroked[] = {
            0x20u, 0x7bu, 0xb4u, 0x20u, 0x3bu, 0xb5u,
            0x20u, 0x00u, 0xb1u, 0x29u, 0x00u, 0x09u
        };
        ik_machine *machine = NULL;
        uint8_t color = 0xffu;
        if (!make_program_machine(unstroked, sizeof(unstroked), 0x03ffu, 0u, &machine) ||
            !run_frame(machine, &result, video, sizeof(video), &video_info,
                       audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME, &audio_info)) {
            fprintf(stderr, "unstroked run status=%s stop=%s cycles=%llu PC0=%04x opcode=%02x frame=%d\n",
                    machine == NULL ? "no-machine" : "ok",
                    machine == NULL ? "n/a" : ik_stop_reason_name(result.stop_reason),
                    (unsigned long long)result.guest_cycles, result.pc0, result.last_opcode,
                    result.frame_completed);
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("unstroked fixture did not complete its frame", 0x00u);
        }
        if (ik_machine_vram_read(machine, 4u, 4u, &color) != IK_STATUS_OK || color != 0u) {
            fprintf(stderr, "unstroked VRAM raw=%u PC0=%04x DC0=%04x opcode=%02x\n",
                    (unsigned)color, result.pc0, result.dc0, result.last_opcode);
            ik_machine_destroy(machine);
            return fail("VRAM changed without the RAM WRT strobe", 0x00u);
        }
        ik_machine_destroy(machine);
    }
    return 1;
}

static int test_original_video_port_readback(void)
{
    static const uint8_t program[] = {
        0xa5u, 0x52u,                 /* Save port 5's reset latch. */
        0x20u, 0x40u, 0xb0u,          /* Gate the left hand during drawing. */
        0x20u, 0xfau, 0xb4u,          /* Set column 5. */
        0x20u, 0xf9u, 0xb5u,          /* Set row 6. */
        0xa4u, 0x50u, 0xa5u, 0x51u,   /* Save both coordinate latches. */
        0x26u, 0x05u, 0x53u,          /* Long IN reads the same row latch. */
        0x20u, 0x40u, 0xb1u,          /* Set raw pixel value 2. */
        0x40u, 0xb4u, 0x41u, 0xb5u,   /* Restore column and row. */
        0x20u, 0x60u, 0xb0u, 0x90u, 0xffu
    };
    const ik_channel_f_input input = {0u, 0u, 0xffu};
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    uint8_t pixel;
    int ok;

    if (!make_program_machine(program, sizeof(program), 0x03ffu, 0u, &machine)) {
        return 0;
    }
    ok = ik_machine_set_channel_f_input(machine, &input) == IK_STATUS_OK &&
        run_exact(machine, UINT64_C(100000), &result) && result.frame_completed &&
        ik_machine_snapshot(machine, &snapshot) == IK_STATUS_OK &&
        snapshot.scratchpad[0] == 0xfau && snapshot.scratchpad[1] == 0xf9u &&
        snapshot.scratchpad[2] == 0u && snapshot.scratchpad[3] == 0xf9u &&
        ik_machine_vram_read(machine, 5u, 6u, &pixel) == IK_STATUS_OK && pixel == 2u;
    ik_machine_destroy(machine);
    return ok || fail("video coordinate readback did not preserve the plotted cell", 0xa5u);
}

static int test_original_input_ports(void)
{
    static const uint8_t read_all[] = {
        0x20u, 0x00u, 0xb0u, 0x20u, 0x00u, 0xb1u,
        0xa1u, 0x50u, 0x20u, 0x00u, 0xb4u, 0xa4u, 0x51u,
        0xa0u, 0x52u
    };
    static const uint8_t disable_read[] = {
        0x20u, 0x40u, 0xb0u, 0x20u, 0x00u, 0xb1u, 0xa1u, 0x50u,
        0x20u, 0x00u, 0xb4u, 0xa4u, 0x51u, 0xa0u, 0x52u
    };
    ik_channel_f_input input = {0x0bu, 0xa5u, 0x5au};
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    uint8_t panel_bit;
    uint8_t button_bit;

    if (!make_program_machine(read_all, sizeof(read_all), 0x03ffu, 0u, &machine) ||
        ik_machine_set_channel_f_input(machine, &input) != IK_STATUS_OK) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("typed Channel F input setup failed", 0u);
    }
    input.panel_pressed = 0u;
    input.right_hand_pressed = 0u;
    input.left_hand_pressed = 0u;
    if (!run_exact(machine, 106u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.scratchpad[0] != 0x5au || snapshot.scratchpad[1] != 0xa5u ||
        snapshot.scratchpad[2] != 0xf4u || snapshot.right_hand_pressed != 0xa5u ||
        snapshot.left_hand_pressed != 0x5au || snapshot.panel_pressed != 0x0bu) {
        ik_machine_destroy(machine);
        return fail("right, left, and panel ports did not return independent active-low pins", 0xa1u);
    }
    ik_machine_destroy(machine);

    for (panel_bit = 0u; panel_bit < 4u; ++panel_bit) {
        input.panel_pressed = (uint8_t)(1u << panel_bit);
        input.right_hand_pressed = 0u;
        input.left_hand_pressed = 0u;
        if (!make_program_machine(read_all, sizeof(read_all), 0x03ffu, 0u, &machine) ||
            ik_machine_set_channel_f_input(machine, &input) != IK_STATUS_OK ||
            !run_exact(machine, 106u, &result) ||
            ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
            snapshot.scratchpad[2] != (uint8_t)~(1u << panel_bit) ||
            snapshot.scratchpad[0] != 0xffu || snapshot.scratchpad[1] != 0xffu) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("one-hot panel pin did not remain isolated on port 0", panel_bit);
        }
        ik_machine_destroy(machine);
        machine = NULL;
    }
    for (button_bit = 0u; button_bit < 8u; ++button_bit) {
        input.panel_pressed = 0u;
        input.right_hand_pressed = (uint8_t)(1u << button_bit);
        input.left_hand_pressed = 0u;
        if (!make_program_machine(read_all, sizeof(read_all), 0x03ffu, 0u, &machine) ||
            ik_machine_set_channel_f_input(machine, &input) != IK_STATUS_OK ||
            !run_exact(machine, 106u, &result) ||
            ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
            snapshot.scratchpad[0] != (uint8_t)~(1u << button_bit) ||
            snapshot.scratchpad[1] != 0xffu) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("one-hot right-hand button did not stay on port 1", button_bit);
        }
        ik_machine_destroy(machine);
        machine = NULL;

        input.right_hand_pressed = 0u;
        input.left_hand_pressed = (uint8_t)(1u << button_bit);
        if (!make_program_machine(read_all, sizeof(read_all), 0x03ffu, 0u, &machine) ||
            ik_machine_set_channel_f_input(machine, &input) != IK_STATUS_OK ||
            !run_exact(machine, 106u, &result) ||
            ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
            snapshot.scratchpad[1] != (uint8_t)~(1u << button_bit) ||
            snapshot.scratchpad[0] != 0xffu) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("one-hot left-hand button did not stay on port 4", button_bit);
        }
        ik_machine_destroy(machine);
        machine = NULL;
    }

    input.panel_pressed = 0u;
    input.right_hand_pressed = 0xffu;
    input.left_hand_pressed = 0xffu;
    if (!make_program_machine(disable_read, sizeof(disable_read), 0x03ffu, 0u, &machine) ||
        ik_machine_set_channel_f_input(machine, &input) != IK_STATUS_OK ||
        !run_exact(machine, 106u, &result) ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.scratchpad[0] != 0xffu || snapshot.scratchpad[1] != 0u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("gated controller reads did not preserve the port 4 latch", 0x40u);
    }
    ik_machine_destroy(machine);

    if (!make_program_machine(read_all, sizeof(read_all), 0x03ffu, 0u, &machine)) return 0;
    input.panel_pressed = 0x10u;
    if (ik_machine_set_channel_f_input(machine, &input) != IK_STATUS_INVALID_ARGUMENT) {
        ik_machine_destroy(machine);
        return fail("invalid panel mask was accepted", 0u);
    }
    if (ik_machine_set_channel_f_input(NULL, &input) != IK_STATUS_INVALID_ARGUMENT) {
        ik_machine_destroy(machine);
        return fail("null typed-input target was accepted", 0u);
    }
    ik_machine_destroy(machine);
    return 1;
}

static int build_tone_program(guest_program *program, uint8_t selector)
{
    memset(program, 0, sizeof(*program));
    /* Select the tone once, then branch back to the branch instruction. */
    return emit_li(program, (uint8_t)(selector << 6u)) && emit_outs(program, 5u) &&
           emit(program, 0x90u) && emit(program, 0xffu);
}

static int test_original_audio_and_frame_schedule(void)
{
    static const double frequency[4] = {0.0, 3579545.0 / 3640.0,
                                        3579545.0 / 7280.0,
                                        3579545.0 / 29120.0};
    uint8_t video[IK_CHANNEL_F_VIDEO_WIDTH * IK_CHANNEL_F_VIDEO_HEIGHT * 3u];
    int16_t frame_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info video_info;
    ik_audio_info audio_info;
    ik_run_result result;
    uint64_t sample_total = 0u;
    unsigned selector;
    size_t frame;

    {
        guest_program program;
        ik_machine *machine = NULL;
        if (!build_tone_program(&program, 0u) ||
            !make_program_machine(program.bytes, program.size, 0x03ffu, 0u, &machine) ||
            !run_frame(machine, &result, video, sizeof(video), &video_info,
                       frame_audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME, &audio_info)) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("silent tone selector did not produce a first frame", 0u);
        }
        for (frame = 0u; frame < audio_info.sample_count; ++frame) {
            if (frame_audio[frame] != 0) {
                ik_machine_destroy(machine);
                return fail("selector 00 was not silent", 0u);
            }
        }
        ik_machine_destroy(machine);
    }

    for (selector = 1u; selector <= 3u; ++selector) {
        guest_program program;
        ik_machine *machine = NULL;
        size_t transitions = 0u;
        size_t first = 0u;
        size_t last = 0u;
        size_t index;
        int previous_sign = 0;
        double observed;
        if (!build_tone_program(&program, (uint8_t)selector) ||
            !make_program_machine(program.bytes, program.size, 0x03ffu, 0u, &machine) ||
            !run_frame(machine, &result, video, sizeof(video), &video_info,
                       frame_audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME, &audio_info)) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("tone selector did not produce a first frame", selector);
        }
        ik_machine_destroy(machine);
        for (index = 0u; index < audio_info.sample_count; ++index) {
            int sign = frame_audio[index] > 0 ? 1 : (frame_audio[index] < 0 ? -1 : 0);
            if (sign != 0 && previous_sign != 0 && sign != previous_sign) {
                if (transitions == 0u) first = index;
                last = index;
                ++transitions;
            }
            if (sign != 0) previous_sign = sign;
        }
        if (transitions < 3u) return fail("tone selector produced too few edges", selector);
        observed = (double)(transitions - 1u) * IK_AUDIO_SAMPLE_RATE /
                   (2.0 * (double)(last - first));
        if (fabs(observed - frequency[selector]) > frequency[selector] * 0.01) {
            fprintf(stderr, "tone selector %u observed=%.4f expected=%.4f\n",
                    selector, observed, frequency[selector]);
            return fail("tone period fell outside the 1 percent derived range", selector);
        }
    }

    {
        ik_machine *machine = NULL;
        int heard_initial_tone = 0;
        int heard_after_decay = 0;
        /* Toggle the row bits repeatedly while selector 1 stays active. */
        const uint8_t alternating_rows[] = {
            0x20u, 0x40u, 0xb5u, 0x20u, 0x41u, 0xb5u, 0x29u, 0u, 0u
        };
        if (!make_program_machine(alternating_rows, sizeof(alternating_rows),
                                  0x03ffu, 0u, &machine)) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("non-retriggered tone fixture setup failed", 1u);
        }
        for (frame = 0u; frame < 5u; ++frame) {
            size_t sample;
            if (!run_frame(machine, &result, video, sizeof(video), &video_info,
                           frame_audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME, &audio_info)) {
                ik_machine_destroy(machine);
                return fail("decaying tone did not advance frame", 1u);
            }
            for (sample = 0u; sample < audio_info.sample_count; ++sample) {
                if (frame_audio[sample] == 0) continue;
                if (frame == 0u) heard_initial_tone = 1;
                if (frame == 4u) heard_after_decay = 1;
            }
        }
        ik_machine_destroy(machine);
        if (!heard_initial_tone) {
            return fail("row-only writes suppressed the initial tone", 1u);
        }
        if (heard_after_decay) {
            return fail("row-only writes kept the tone audible after the decay window", 1u);
        }
    }

    {
        guest_program program;
        ik_machine *machine = NULL;
        if (!build_tone_program(&program, 1u) ||
            !make_program_machine(program.bytes, program.size, 0x03ffu, 0u, &machine)) {
            if (machine != NULL) ik_machine_destroy(machine);
            return fail("long-run frame fixture setup failed", 1u);
        }
        sample_total = 0u;
        for (frame = 0u; frame < 600u; ++frame) {
            if (!run_frame(machine, &result, video, sizeof(video), &video_info,
                           frame_audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME, &audio_info)) {
                ik_machine_destroy(machine);
                return fail("600-frame rational sample witness stopped early", 1u);
            }
            sample_total += audio_info.sample_count;
            if (frame == 0u && audio_info.sample_count != 792u) {
                ik_machine_destroy(machine);
                return fail("first NTSC frame did not contain 792 samples", 1u);
            }
            if (frame == 1u && audio_info.sample_count != 793u) {
                ik_machine_destroy(machine);
                return fail("second NTSC frame did not contain 793 samples", 1u);
            }
        }
        {
            uint64_t expected = (UINT64_C(96000) * UINT64_C(29568) * UINT64_C(600)) /
                                UINT64_C(3579545);
            uint64_t difference = sample_total > expected ? sample_total - expected :
                                  expected - sample_total;
            if (difference > 1u) {
                ik_machine_destroy(machine);
                return fail("600-frame PCM total drifted from exact 48 kHz rational", 1u);
            }
        }
        ik_machine_destroy(machine);
    }
    return 1;
}

static int test_original_reset_replay(void)
{
    guest_program program;
    ik_machine *machine = NULL;
    ik_channel_f_input input = {IK_CHANNEL_F_PANEL_BUTTON_MASK,
                                IK_CHANNEL_F_HAND_BUTTON_MASK,
                                IK_CHANNEL_F_HAND_BUTTON_MASK};
    ik_run_result result;
    ik_snapshot snapshot;
    uint8_t first_video[IK_CHANNEL_F_VIDEO_WIDTH * IK_CHANNEL_F_VIDEO_HEIGHT * 3u];
    uint8_t replay_video[sizeof(first_video)];
    int16_t first_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t replay_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info first_video_info, replay_video_info;
    ik_audio_info first_audio_info, replay_audio_info;
    size_t sample;
    int audible = 0;
    size_t loop_address;

    memset(&program, 0, sizeof(program));
    if (!emit_li(&program, 0x80u) || !emit_outs(&program, 1u) ||
        !emit_li(&program, 0x7bu) || !emit_outs(&program, 4u) ||
        !emit_li(&program, 0x7bu) || !emit_outs(&program, 5u) ||
        !emit_li(&program, 0x20u) || !emit_outs(&program, 0u) ||
        !emit_li(&program, 0u) || !emit_outs(&program, 0u)) {
        return fail("replay guest could not be assembled", 0u);
    }
    loop_address = program.size;
    if (!emit(&program, 0x29u) || !emit(&program, (uint8_t)(loop_address >> 8u)) ||
        !emit(&program, (uint8_t)loop_address) ||
        !make_program_machine(program.bytes, program.size, 0x03ffu, 0u, &machine) ||
        !run_frame(machine, &result, first_video, sizeof(first_video),
                   &first_video_info, first_audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                   &first_audio_info) ||
        first_video_info.width != IK_CHANNEL_F_VIDEO_WIDTH ||
        first_video_info.height != IK_CHANNEL_F_VIDEO_HEIGHT ||
        first_video[0] != 255u || first_video[1] != 255u || first_video[2] != 255u) {
        if (machine != NULL) ik_machine_destroy(machine);
        return fail("generated palette/tone replay guest did not produce its first frame", 0u);
    }
    for (sample = 0u; sample < first_audio_info.sample_count; ++sample) {
        if (first_audio[sample] != 0) audible = 1;
    }
    if (!audible || ik_machine_set_channel_f_input(machine, &input) != IK_STATUS_OK ||
        ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        ik_machine_snapshot(machine, &snapshot) != IK_STATUS_OK ||
        snapshot.panel_pressed != 0u || snapshot.right_hand_pressed != 0u ||
        snapshot.left_hand_pressed != 0u || snapshot.tone_enabled ||
        snapshot.pc0 != 0u ||
        !run_frame(machine, &result, replay_video, sizeof(replay_video),
                   &replay_video_info, replay_audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                   &replay_audio_info) ||
        first_video_info.byte_count != replay_video_info.byte_count ||
        first_audio_info.sample_count != replay_audio_info.sample_count ||
        memcmp(first_video, replay_video, first_video_info.byte_count) != 0 ||
        memcmp(first_audio, replay_audio,
               first_audio_info.sample_count * sizeof(first_audio[0])) != 0) {
        ik_machine_destroy(machine);
        return fail("dirty-state cold reset did not reproduce the original A/V frame", 0u);
    }
    ik_machine_destroy(machine);
    return 1;
}

static int test_fault_latch(void)
{
    /* LI, a reserved encoding, then a legal LI that must never execute. */
    const uint8_t program[] = {0x20u, 0x11u, 0x2du, 0x20u, 0x22u};
    static const uint64_t budgets[] = {100000u, 4u, 0u};
    uint8_t psu[IK_CHANNEL_F_FIRMWARE_SIZE];
    ik_channel_f_media media;
    ik_machine *machine = NULL;
    ik_run_result fault;
    ik_run_result again;
    ik_snapshot before;
    ik_snapshot after;
    size_t i;
    int ok = 0;

    if (!make_program_machine(program, sizeof(program), 512u, 0u, &machine)) return 0;
    if (!run_exact(machine, 100000u, &fault) ||
        fault.stop_reason != IK_STOP_ILLEGAL_OPCODE ||
        ik_machine_snapshot(machine, &before) != IK_STATUS_OK) {
        (void)fail("reserved encoding did not stop", 0x2du);
        goto done;
    }
    for (i = 0u; i < sizeof(budgets) / sizeof(budgets[0]); ++i) {
        if (!run_exact(machine, budgets[i], &again) ||
            again.stop_reason != fault.stop_reason || again.pc0 != fault.pc0 ||
            again.guest_cycles != 0u || again.has_fetch || again.frame_completed ||
            ik_machine_snapshot(machine, &after) != IK_STATUS_OK ||
            memcmp(&before, &after, sizeof(before)) != 0) {
            (void)fail("fault stop did not stay stopped", 0x2du);
            goto done;
        }
    }
    if (ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        !run_exact(machine, 10u, &again) || again.guest_cycles != 10u ||
        again.stop_reason != IK_STOP_BUDGET || !run_exact(machine, 10u, &again) ||
        again.stop_reason != IK_STOP_ILLEGAL_OPCODE) {
        (void)fail("cold reset did not clear the fault stop", 0x2du);
        goto done;
    }
    memset(psu, 0x2b, sizeof(psu));
    media.psu1.data = psu;
    media.psu1.size = sizeof(psu);
    media.psu2 = media.psu1;
    media.cart.data = NULL;
    media.cart.size = 0u;
    if (ik_machine_load_channel_f(machine, &media) != IK_STATUS_OK ||
        ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        !run_exact(machine, 8u, &again) || again.guest_cycles != 8u ||
        again.stop_reason != IK_STOP_BUDGET) {
        (void)fail("reload did not clear the fault stop", 0x2du);
        goto done;
    }
    ok = 1;
done:
    ik_machine_destroy(machine);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--cart-startup") == 0) {
        return test_indirect_cart_boot_draws() ? EXIT_SUCCESS : EXIT_FAILURE;
    }
    if (argc == 2 && strcmp(argv[1], "--devices") == 0) {
        if (!test_original_video_port_readback() ||
            !test_video_palette_crop_and_write_strobe() ||
            !test_original_input_ports() ||
            !test_original_audio_and_frame_schedule() ||
            !test_original_reset_replay() ||
            !test_media_load_and_rejected_replacement(0) ||
            !test_media_load_and_rejected_replacement(1)) return EXIT_FAILURE;
        puts("ok 1 - VRAM strobe, two-cell line palette, RGB foreground, and active crop match witnesses");
        puts("ok 2 - controller gating and coordinate latch readback match literal witnesses");
        puts("ok 3 - tone selectors, row-write decay, and 600-frame PCM schedule match derived bounds");
        puts("ok 4 - cold reset from dirty state reproduces the same original A/V frame");
        puts("ok 5 - the native load owns both firmware slots and the optional cart, and refusal preserves play");
        return EXIT_SUCCESS;
    }
    if (argc != 1 || !test_indirect_cart_boot_draws() ||
        !run_opcode_witnesses() || !test_budget_atomicity() ||
        !test_branches_and_call_stack() || !test_isar_and_data_counters() ||
        !test_flags_decimal_and_interrupt_control() ||
        !test_binary_alu_matrix() || !test_decimal_alu_matrix() ||
        !test_branch_matrix() || !test_fault_latch()) return EXIT_FAILURE;
    puts("ok 1 - all documented and reserved F3850 encodings match independent opcode witnesses");
    puts("ok 2 - original DCI exact and one-Phi-short budgets preserve atomic retirement");
    puts("ok 3 - ROMC 01 branches and PI/POP preserve source-derived PC0/PC1 behavior");
    puts("ok 4 - ROMC memory, DCO exchange and ISAR low-bank wrap match literal witnesses");
    puts("ok 5 - arithmetic/decimal flags and DI/EI/reset follow the original F8 guide");
    puts("ok 6 - generated binary, BCD and branch matrices match independent expectations");
    puts("ok 7 - a fault stop stays stopped until cold reset or reload");
    return EXIT_SUCCESS;
}
