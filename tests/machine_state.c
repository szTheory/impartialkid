/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IK_TEST_FRAME_BUDGET UINT64_C(100000)

static int fail(const char *message)
{
    fprintf(stderr, "ASSERT_FAIL: %s\n", message);
    return 0;
}

typedef struct guest_program {
    uint8_t bytes[IK_CHANNEL_F_FIRMWARE_SIZE];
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

/* A generated guest that reads the controller every iteration and writes an
 * input-dependent VRAM cell, so a per-frame input change changes the picture.
 * It also keeps an original-profile tone active so audio is non-zero. */
static int build_state_program(guest_program *program)
{
    memset(program, 0, sizeof(*program));
    if (!emit(program, 0xa1u) ||           /* IN port 1 -> A */
        !emit_outs(program, 4u) ||         /* input mask selects the column */
        !emit_li(program, 0x35u) ||        /* row 10 (active-low pins) */
        !emit_outs(program, 5u) ||
        !emit_li(program, 0x80u) ||        /* active-low color 1 pins */
        !emit_outs(program, 1u) ||
        !emit_li(program, 0x20u) ||        /* RAM WRT strobe */
        !emit_outs(program, 0u) ||
        !emit_li(program, 0x00u) ||        /* release the strobe */
        !emit_outs(program, 0u) ||
        !emit_li(program, 0x40u) ||        /* row 0x3f plus tone selector 1 */
        !emit_outs(program, 5u)) {
        return 0;
    }
    return emit(program, 0x29u) && emit(program, 0x00u) && emit(program, 0x00u);
}

static int create_original_machine(const uint8_t *program, size_t size,
                                   ik_machine **out_machine)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    ik_channel_f_media media;
    ik_status status;

    if (out_machine == NULL || program == NULL || size > sizeof(psu1)) {
        return fail("invalid generated program extent");
    }
    memset(psu1, 0, sizeof(psu1));
    memcpy(psu1, program, size);
    memset(psu2, 0, sizeof(psu2));
    media.psu1.data = psu1;
    media.psu1.size = sizeof(psu1);
    media.psu2.data = psu2;
    media.psu2.size = sizeof(psu2);
    media.cart.data = NULL;
    media.cart.size = 0u;

    status = ik_machine_create(out_machine, (ik_allocator){0});
    if (status == IK_STATUS_OK) {
        status = ik_machine_load_channel_f(*out_machine, &media);
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_cold_reset(*out_machine);
    }
    if (status != IK_STATUS_OK) {
        ik_machine_destroy(*out_machine);
        *out_machine = NULL;
        return fail("original-profile state fixture setup failed");
    }
    return 1;
}

static int set_original_input(ik_machine *machine, uint8_t mask)
{
    ik_channel_f_input input;

    input.panel_pressed = (uint8_t)(mask & 0x0fu);
    input.right_hand_pressed = mask;
    input.left_hand_pressed = (uint8_t)(mask ^ 0x3fu);
    return ik_machine_set_channel_f_input(machine, &input) == IK_STATUS_OK;
}

static int run_frame(ik_machine *machine, ik_run_result *result,
                     uint8_t *video, ik_video_info *video_info,
                     int16_t *audio, ik_audio_info *audio_info)
{
    if (ik_machine_run(machine, IK_TEST_FRAME_BUDGET, result) != IK_STATUS_OK ||
        !result->frame_completed ||
        ik_machine_video(machine, video, IK_VIDEO_BUFFER_SIZE, video_info) !=
            IK_STATUS_OK ||
        ik_machine_audio(machine, audio, IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                         audio_info) != IK_STATUS_OK) {
        return 0;
    }
    return 1;
}

static int test_mid_run_equality_original(void)
{
    static const uint8_t masks[] = {0x04u, 0x08u, 0x10u, 0x20u};
    guest_program program;
    ik_machine *reference = NULL;
    ik_machine *fresh = NULL;
    uint8_t saved[IK_MACHINE_STATE_SIZE];
    uint8_t resaved[IK_MACHINE_STATE_SIZE];
    uint8_t final_reference[IK_MACHINE_STATE_SIZE];
    uint8_t final_fresh[IK_MACHINE_STATE_SIZE];
    uint8_t scratch_video[IK_VIDEO_BUFFER_SIZE];
    uint8_t reference_video[3][IK_VIDEO_BUFFER_SIZE];
    uint8_t fresh_video[IK_VIDEO_BUFFER_SIZE];
    int16_t scratch_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t reference_audio[3][IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    int16_t fresh_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info scratch_video_info;
    ik_video_info reference_video_info[3];
    ik_video_info fresh_video_info;
    ik_audio_info scratch_audio_info;
    ik_audio_info reference_audio_info[3];
    ik_audio_info fresh_audio_info;
    ik_run_result scratch_result;
    ik_run_result reference_result[3];
    ik_run_result fresh_result;
    size_t frame;
    int ok = 0;

    if (!build_state_program(&program) ||
        !create_original_machine(program.bytes, program.size, &reference) ||
        !create_original_machine(program.bytes, program.size, &fresh)) {
        goto done;
    }

    /* Frame 0 completes under the first mask; frame 1 is then left in
     * progress with pending audio and that frame's distinct mask applied. */
    if (!set_original_input(reference, masks[0]) ||
        !run_frame(reference, &scratch_result, scratch_video, &scratch_video_info,
                   scratch_audio, &scratch_audio_info) ||
        !set_original_input(reference, masks[1]) ||
        ik_machine_run(reference, 1500u, &scratch_result) != IK_STATUS_OK ||
        scratch_result.frame_completed) {
        (void)fail("could not reach the mid-frame save point");
        goto done;
    }
    if (ik_machine_state_save(reference, saved, sizeof(saved)) != IK_STATUS_OK) {
        (void)fail("mid-frame save failed");
        goto done;
    }

    /* Continue three frames. The first must use the input captured in the
     * saved state; the rest set their own distinct masks. */
    for (frame = 0u; frame < 3u; ++frame) {
        if (frame > 0u && !set_original_input(reference, masks[frame + 1u])) {
            (void)fail("reference input setup failed");
            goto done;
        }
        if (!run_frame(reference, &reference_result[frame],
                       reference_video[frame], &reference_video_info[frame],
                       reference_audio[frame], &reference_audio_info[frame])) {
            (void)fail("reference continuation did not complete a frame");
            goto done;
        }
    }
    if (memcmp(reference_video[0], reference_video[1],
               reference_video_info[0].byte_count) == 0 ||
        memcmp(reference_video[1], reference_video[2],
               reference_video_info[1].byte_count) == 0) {
        (void)fail("reference picture did not change with the input mask");
        goto done;
    }

    if (ik_machine_state_load(fresh, saved, sizeof(saved)) != IK_STATUS_OK) {
        (void)fail("mid-frame state did not load into a fresh machine");
        goto done;
    }
    if (ik_machine_state_save(fresh, resaved, sizeof(resaved)) != IK_STATUS_OK ||
        memcmp(saved, resaved, sizeof(saved)) != 0) {
        (void)fail("save after load did not reproduce the original bytes");
        goto done;
    }

    for (frame = 0u; frame < 3u; ++frame) {
        if (frame > 0u && !set_original_input(fresh, masks[frame + 1u])) {
            (void)fail("fresh-machine input setup failed");
            goto done;
        }
        if (!run_frame(fresh, &fresh_result, fresh_video, &fresh_video_info,
                       fresh_audio, &fresh_audio_info)) {
            (void)fail("fresh-machine continuation did not complete a frame");
            goto done;
        }
        if (memcmp(&fresh_result, &reference_result[frame],
                   sizeof(fresh_result)) != 0 ||
            fresh_video_info.byte_count != reference_video_info[frame].byte_count ||
            memcmp(fresh_video, reference_video[frame],
                   reference_video_info[frame].byte_count) != 0 ||
            fresh_audio_info.sample_count !=
                reference_audio_info[frame].sample_count ||
            memcmp(fresh_audio, reference_audio[frame],
                   reference_audio_info[frame].sample_count *
                       sizeof(fresh_audio[0])) != 0) {
            (void)fail("loaded continuation diverged from the reference run");
            goto done;
        }
    }
    if (ik_machine_state_save(reference, final_reference,
                              sizeof(final_reference)) != IK_STATUS_OK ||
        ik_machine_state_save(fresh, final_fresh, sizeof(final_fresh)) !=
            IK_STATUS_OK ||
        memcmp(final_reference, final_fresh, sizeof(final_reference)) != 0) {
        (void)fail("final state bytes differ after the continuation");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(reference);
    ik_machine_destroy(fresh);
    return ok;
}

static int test_save_capacity_and_tail(void)
{
    guest_program program;
    ik_machine *machine = NULL;
    ik_run_result result;
    uint8_t reference[IK_MACHINE_STATE_SIZE];
    uint8_t buffer[IK_MACHINE_STATE_SIZE + 64u];
    size_t index;
    int ok = 0;

    if (!build_state_program(&program) ||
        !create_original_machine(program.bytes, program.size, &machine)) {
        return 0;
    }
    if (ik_machine_run(machine, 1500u, &result) != IK_STATUS_OK ||
        ik_machine_state_save(machine, reference, sizeof(reference)) !=
            IK_STATUS_OK) {
        (void)fail("could not build the capacity reference state");
        goto done;
    }

    memset(buffer, 0xa5, sizeof(buffer));
    if (ik_machine_state_save(machine, buffer, sizeof(buffer)) != IK_STATUS_OK ||
        memcmp(buffer, reference, sizeof(reference)) != 0) {
        (void)fail("save into a larger buffer differed from the exact-size save");
        goto done;
    }
    for (index = IK_MACHINE_STATE_SIZE; index < sizeof(buffer); ++index) {
        if (buffer[index] != 0xa5u) {
            (void)fail("save wrote past IK_MACHINE_STATE_SIZE bytes");
            goto done;
        }
    }

    memset(buffer, 0x5a, sizeof(buffer));
    if (ik_machine_state_save(machine, buffer, IK_MACHINE_STATE_SIZE - 1u) !=
        IK_STATUS_INVALID_ARGUMENT) {
        (void)fail("a one-byte-short capacity was accepted");
        goto done;
    }
    for (index = 0u; index < sizeof(buffer); ++index) {
        if (buffer[index] != 0x5au) {
            (void)fail("a refused save modified the caller buffer");
            goto done;
        }
    }
    if (ik_machine_state_save(machine, NULL, IK_MACHINE_STATE_SIZE) !=
        IK_STATUS_INVALID_ARGUMENT) {
        (void)fail("a null save target was accepted");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

static int test_api_lifecycle(void)
{
    uint8_t psu1[IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t psu2[IK_CHANNEL_F_FIRMWARE_SIZE];
    ik_channel_f_media media;
    ik_machine *machine = NULL;
    uint8_t buffer[IK_MACHINE_STATE_SIZE];
    int ok = 0;

    if (ik_machine_state_size(NULL) != 0u) {
        return fail("state size of a null machine was not 0");
    }
    memset(psu1, 0, sizeof(psu1));
    memset(psu2, 0, sizeof(psu2));
    media.psu1.data = psu1;
    media.psu1.size = sizeof(psu1);
    media.psu2.data = psu2;
    media.psu2.size = sizeof(psu2);
    media.cart.data = NULL;
    media.cart.size = 0u;

    if (ik_machine_create(&machine, (ik_allocator){0}) != IK_STATUS_OK) {
        return fail("machine creation failed");
    }
    if (ik_machine_state_size(machine) != 0u) {
        (void)fail("state size before media load was not 0");
        goto done;
    }
    if (ik_machine_load_channel_f(machine, &media) != IK_STATUS_OK ||
        ik_machine_state_size(machine) != IK_MACHINE_STATE_SIZE) {
        (void)fail("state size after media load did not match the format");
        goto done;
    }

    memset(buffer, 0, sizeof(buffer));
    if (ik_machine_state_save(machine, buffer, sizeof(buffer)) !=
        IK_STATUS_INVALID_STATE) {
        (void)fail("save before a cold reset was accepted");
        goto done;
    }
    if (ik_machine_state_load(machine, buffer, sizeof(buffer)) !=
        IK_STATUS_INVALID_STATE) {
        (void)fail("load before a cold reset was accepted");
        goto done;
    }

    if (ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        ik_machine_state_save(machine, buffer, sizeof(buffer)) != IK_STATUS_OK ||
        ik_machine_state_load(machine, buffer, sizeof(buffer)) != IK_STATUS_OK) {
        (void)fail("save and load after a cold reset did not succeed");
        goto done;
    }
    ok = 1;

done:
    ik_machine_destroy(machine);
    return ok;
}

int main(void)
{
    int failed = 0;

    puts("TAP version 13");
    puts("1..3");
    if (test_mid_run_equality_original()) {
        puts("ok 1 - a mid-run original-profile state continues byte for byte in a fresh machine");
    } else {
        puts("not ok 1 - a mid-run original-profile state continues byte for byte in a fresh machine");
        failed = 1;
    }
    if (test_save_capacity_and_tail()) {
        puts("ok 2 - save writes exactly the state size and leaves a larger buffer's tail untouched");
    } else {
        puts("not ok 2 - save writes exactly the state size and leaves a larger buffer's tail untouched");
        failed = 1;
    }
    if (test_api_lifecycle()) {
        puts("ok 3 - state size is 0 before media and save and load require a cold reset");
    } else {
        puts("not ok 3 - state size is 0 before media and save and load require a cold reset");
        failed = 1;
    }
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
