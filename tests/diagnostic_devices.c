/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAP_FAILURE_ISAR_WRAP 41
#define FRAME_BUDGET UINT64_C(100000)
#define EXPECTED_TONE_AMPLITUDE INT16_C(8192)

typedef struct diagnostic_capture {
    ik_run_result result;
    ik_snapshot snapshot;
    ik_video_info video_info;
    ik_audio_info audio_info;
    uint8_t pixels[IK_VIDEO_BUFFER_SIZE];
    int16_t samples[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
} diagnostic_capture;

static int read_fixture(const char *path, uint8_t image[IK_IMAGE_SIZE])
{
    FILE *stream = fopen(path, "rb");
    long extent;
    size_t count;

    if (stream == NULL || fseek(stream, 0L, SEEK_END) != 0 ||
        (extent = ftell(stream)) < 0 || fseek(stream, 0L, SEEK_SET) != 0) {
        if (stream != NULL) {
            (void)fclose(stream);
        }
        fprintf(stderr, "ASSERT_FAIL: fixture path could not be read\n");
        return 0;
    }
    if ((size_t)extent != IK_IMAGE_SIZE) {
        (void)fclose(stream);
        fprintf(stderr, "ASSERT_FAIL: fixture extent expected %u got %ld\n",
                (unsigned)IK_IMAGE_SIZE, extent);
        return 0;
    }
    count = fread(image, 1u, IK_IMAGE_SIZE, stream);
    if (ferror(stream) || fclose(stream) != 0 || count != IK_IMAGE_SIZE) {
        fprintf(stderr, "ASSERT_FAIL: fixture read was incomplete\n");
        return 0;
    }
    if (memcmp(image, "IKD1", IK_IMAGE_HEADER_SIZE) != 0) {
        fprintf(stderr, "ASSERT_FAIL: fixture magic expected IKD1\n");
        return 0;
    }
    return 1;
}

static ik_status make_loaded_machine(ik_machine **out_machine,
                                     const uint8_t image[IK_IMAGE_SIZE])
{
    ik_allocator allocator = {0};
    ik_status status = ik_machine_create(out_machine, allocator);

    if (status == IK_STATUS_OK) {
        status = ik_machine_load(*out_machine, image, IK_IMAGE_SIZE);
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_cold_reset(*out_machine);
    }
    if (status != IK_STATUS_OK && *out_machine != NULL) {
        ik_machine_destroy(*out_machine);
        *out_machine = NULL;
    }
    return status;
}

static int assert_isar_wrap(ik_machine *machine)
{
    ik_run_result result;
    ik_snapshot snapshot;
    ik_status status = ik_machine_run(machine, 112u, &result);

    if (status != IK_STATUS_OK || result.stop_reason != IK_STOP_BUDGET ||
        result.guest_cycles != 112u || result.pc1 != 0x0003u ||
        result.dc0 != 0x0901u || result.last_opcode != 0x5du) {
        fprintf(stderr,
                "ASSERT_FAIL: ISAR wrap fixture execution expected 112 Phi, PC1=0003, DC0=0901, opcode=5d; status=%s cycles=%llu PC1=%04x DC0=%04x opcode=%02x\n",
                ik_status_name(status), (unsigned long long)result.guest_cycles,
                (unsigned)result.pc1, (unsigned)result.dc0,
                (unsigned)result.last_opcode);
        return TAP_FAILURE_ISAR_WRAP;
    }
    status = ik_machine_snapshot(machine, &snapshot);
    if (status != IK_STATUS_OK || snapshot.isar != 0x20u ||
        snapshot.scratchpad[0x27] != 0xc3u ||
        snapshot.scratchpad[0x25] != 0xa5u || snapshot.accumulator != 0xc3u) {
        fprintf(stderr,
                "ASSERT_FAIL: ISAR wrap expected 0x27=c3 and ISAR=0x20 with upper digit 4 preserved; status=%s ISAR=%02x scratch27=%02x scratch25=%02x A=%02x\n",
                ik_status_name(status), (unsigned)snapshot.isar,
                (unsigned)snapshot.scratchpad[0x27],
                (unsigned)snapshot.scratchpad[0x25],
                (unsigned)snapshot.accumulator);
        return TAP_FAILURE_ISAR_WRAP;
    }
    return 0;
}

static int run_isar_mode(const uint8_t image[IK_IMAGE_SIZE])
{
    ik_machine *machine = NULL;
    ik_status status = make_loaded_machine(&machine, image);
    int result;

    puts("TAP version 13");
    puts("1..1");
    if (status != IK_STATUS_OK) {
        fprintf(stderr, "ASSERT_FAIL: machine creation/load status=%s\n",
                ik_status_name(status));
        puts("not ok 1 - ISAR upper digit is preserved while lower digit wraps");
        return TAP_FAILURE_ISAR_WRAP;
    }
    result = assert_isar_wrap(machine);
    ik_machine_destroy(machine);
    if (result != 0) {
        puts("not ok 1 - ISAR upper digit is preserved while lower digit wraps");
        return TAP_FAILURE_ISAR_WRAP;
    }
    puts("ok 1 - ISAR upper digit is preserved while lower digit wraps");
    return 0;
}

static int capture_frame(ik_machine *machine, uint8_t pressed,
                         diagnostic_capture *capture)
{
    ik_status status;

    memset(capture, 0, sizeof(*capture));
    status = ik_machine_set_input(machine, pressed);
    if (status == IK_STATUS_OK) {
        status = ik_machine_run(machine, FRAME_BUDGET, &capture->result);
    }
    if (status == IK_STATUS_OK && capture->result.stop_reason == IK_STOP_FRAME) {
        status = ik_machine_snapshot(machine, &capture->snapshot);
    } else if (status == IK_STATUS_OK) {
        fprintf(stderr, "ASSERT_FAIL: run expected frame, got %s after %llu Phi\n",
                ik_stop_reason_name(capture->result.stop_reason),
                (unsigned long long)capture->result.guest_cycles);
        return 0;
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_video(machine, capture->pixels,
                                  sizeof(capture->pixels), &capture->video_info);
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_audio(machine, capture->samples,
                                  IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                                  &capture->audio_info);
    }
    if (status != IK_STATUS_OK) {
        fprintf(stderr, "ASSERT_FAIL: frame capture status=%s\n", ik_status_name(status));
        return 0;
    }
    return 1;
}

static const uint8_t *pixel_at(const diagnostic_capture *capture, uint8_t x, uint8_t y)
{
    size_t offset = (size_t)y * capture->video_info.pitch +
                    (size_t)x * IK_VIDEO_BYTES_PER_PIXEL;
    return capture->pixels + offset;
}

static int check_pre_strobe(const uint8_t image[IK_IMAGE_SIZE])
{
    ik_machine *machine = NULL;
    ik_run_result result;
    uint8_t color = 0xffu;
    ik_status status = make_loaded_machine(&machine, image);

    if (status != IK_STATUS_OK) {
        fprintf(stderr, "ASSERT_FAIL: pre-strobe setup status=%s\n", ik_status_name(status));
        return 0;
    }
    status = ik_machine_run(machine, 182u, &result);
    if (status == IK_STATUS_OK) {
        status = ik_machine_vram_read(machine, 2u, 3u, &color);
    }
    if (status != IK_STATUS_OK || result.stop_reason != IK_STOP_BUDGET ||
        result.guest_cycles != 182u || color != 0u) {
        fprintf(stderr,
                "ASSERT_FAIL: ARM WRT should be idle before port 0 bit 5: status=%s stop=%s cycles=%llu color=%u\n",
                ik_status_name(status), ik_stop_reason_name(result.stop_reason),
                (unsigned long long)result.guest_cycles, (unsigned)color);
        ik_machine_destroy(machine);
        return 0;
    }
    status = ik_machine_run(machine, 36u, &result);
    if (status == IK_STATUS_OK) {
        status = ik_machine_vram_read(machine, 2u, 3u, &color);
    }
    ik_machine_destroy(machine);
    if (status != IK_STATUS_OK || result.guest_cycles != 36u || color != 1u) {
        fprintf(stderr,
                "ASSERT_FAIL: port 0 bit 5 did not commit cell (2,3): status=%s cycles=%llu color=%u\n",
                ik_status_name(status), (unsigned long long)result.guest_cycles,
                (unsigned)color);
        return 0;
    }
    return 1;
}

static int check_invalid_port_read(const uint8_t image[IK_IMAGE_SIZE])
{
    uint8_t invalid_port_image[IK_IMAGE_SIZE];
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_status status;

    memcpy(invalid_port_image, image, sizeof(invalid_port_image));
    invalid_port_image[IK_IMAGE_HEADER_SIZE + IK_FIRMWARE_WINDOW_SIZE] = 0x26u;
    invalid_port_image[IK_IMAGE_HEADER_SIZE + IK_FIRMWARE_WINDOW_SIZE + 1u] = 0x08u;
    status = make_loaded_machine(&machine, invalid_port_image);
    if (status == IK_STATUS_OK) {
        status = ik_machine_run(machine, 42u, &result);
    }
    ik_machine_destroy(machine);
    if (status != IK_STATUS_OK || result.stop_reason != IK_STOP_ILLEGAL_OPCODE ||
        result.guest_cycles != 26u || result.last_opcode != 0x26u) {
        fprintf(stderr,
                "ASSERT_FAIL: out-of-range IN port was not rejected: status=%s stop=%s cycles=%llu opcode=%02x\n",
                ik_status_name(status), ik_stop_reason_name(result.stop_reason),
                (unsigned long long)result.guest_cycles, (unsigned)result.last_opcode);
        return 0;
    }
    return 1;
}

static int check_program_rom_is_read_only(const uint8_t image[IK_IMAGE_SIZE])
{
    static const uint8_t program[] = {
        0x2au, 0x09u, 0x00u, /* DCI 0900 */
        0x20u, 0xa5u,        /* LI A5 */
        0x17u,               /* ST */
        0x16u,               /* LM from the next address */
        0x2au, 0x09u, 0x00u, /* DCI 0900 */
        0x16u,               /* LM from the original address */
    };
    uint8_t rom[IK_IMAGE_SIZE];
    ik_machine *machine = NULL;
    ik_run_result result;
    ik_snapshot snapshot;
    int ok;

    memcpy(rom, image, sizeof(rom));
    memcpy(rom + IK_IMAGE_HEADER_SIZE + IK_FIRMWARE_WINDOW_SIZE,
           program, sizeof(program));
    rom[IK_IMAGE_HEADER_SIZE + 0x0900u] = 0x5au;
    rom[IK_IMAGE_HEADER_SIZE + 0x0901u] = 0x6bu;
    ok = make_loaded_machine(&machine, rom) == IK_STATUS_OK &&
         ik_machine_run(machine, 80u, &result) == IK_STATUS_OK &&
         result.stop_reason == IK_STOP_BUDGET && result.guest_cycles == 80u &&
         ik_machine_snapshot(machine, &snapshot) == IK_STATUS_OK &&
         snapshot.accumulator == 0x6bu && snapshot.dc0 == 0x0902u &&
         ik_machine_run(machine, 34u, &result) == IK_STATUS_OK &&
         result.stop_reason == IK_STOP_BUDGET && result.guest_cycles == 34u &&
         ik_machine_snapshot(machine, &snapshot) == IK_STATUS_OK &&
         snapshot.accumulator == 0x5au && snapshot.dc0 == 0x0901u &&
         ik_machine_cold_reset(machine) == IK_STATUS_OK &&
         ik_machine_run(machine, 114u, &result) == IK_STATUS_OK &&
         result.guest_cycles == 114u &&
         ik_machine_snapshot(machine, &snapshot) == IK_STATUS_OK &&
         snapshot.accumulator == 0x5au;
    ik_machine_destroy(machine);
    return ok;
}

static int check_unloaded_machine_rejects_run(void)
{
    ik_machine *machine = NULL;
    ik_allocator allocator = {0};
    ik_run_result result;
    ik_status status = ik_machine_create(&machine, allocator);

    if (status == IK_STATUS_OK) {
        status = ik_machine_run(machine, 1u, &result);
    }
    ik_machine_destroy(machine);
    if (status != IK_STATUS_INVALID_STATE || result.status != IK_STATUS_INVALID_STATE) {
        fprintf(stderr, "ASSERT_FAIL: unloaded machine run status=%s\n", ik_status_name(status));
        return 0;
    }
    return 1;
}

static int check_output_capacity(ik_machine *machine,
                                 const diagnostic_capture *capture)
{
    uint8_t pixels[IK_VIDEO_BUFFER_SIZE];
    int16_t samples[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info video_info = {IK_PIXEL_FORMAT_RGB24, 0x1234u, 0x5678u, 77u, 99u};
    ik_audio_info audio_info = {123u, 7u, 456u};
    ik_status video_status;
    ik_status audio_status;

    memset(pixels, 0xa5, sizeof(pixels));
    memset(samples, 0x5a, sizeof(samples));
    video_status = ik_machine_video(machine, pixels, sizeof(pixels) - 1u, &video_info);
    audio_status = ik_machine_audio(machine, samples,
                                    capture->audio_info.sample_count - 1u,
                                    &audio_info);
    if (video_status != IK_STATUS_INVALID_ARGUMENT ||
        audio_status != IK_STATUS_INVALID_ARGUMENT || pixels[0] != 0xa5u ||
        pixels[IK_VIDEO_BUFFER_SIZE - 1u] != 0xa5u || samples[0] != INT16_C(0x5a5a) ||
        video_info.width != 0x1234u || video_info.height != 0x5678u ||
        audio_info.sample_rate != 123u || audio_info.sample_count != 456u) {
        fprintf(stderr, "ASSERT_FAIL: undersized output buffer partially changed data or info\n");
        return 0;
    }
    return 1;
}

static int check_fault_stays_stopped(const uint8_t image[IK_IMAGE_SIZE])
{
    /* Each program faults on a different path; the trailing NOPs would run
     * if a later call resumed past the fault. */
    static const struct {
        uint8_t program[5];
        ik_stop_reason reason;
    } cases[] = {
        {{0x2du, 0x2bu, 0x2bu, 0x2bu, 0x2bu}, IK_STOP_ILLEGAL_OPCODE},
        {{0x26u, 0x08u, 0x2bu, 0x2bu, 0x2bu}, IK_STOP_ILLEGAL_OPCODE},
        {{0x2au, 0x10u, 0x00u, 0x16u, 0x2bu}, IK_STOP_UNMAPPED_DATA},
        {{0x29u, 0x10u, 0x00u, 0x2bu, 0x2bu}, IK_STOP_UNMAPPED_FETCH}
    };
    uint8_t faulting[IK_IMAGE_SIZE];
    size_t i;

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        ik_machine *machine = NULL;
        ik_run_result fault;
        ik_run_result again;
        int ok;

        memcpy(faulting, image, sizeof(faulting));
        memcpy(faulting + IK_IMAGE_HEADER_SIZE, cases[i].program,
               sizeof(cases[i].program));
        ok = make_loaded_machine(&machine, faulting) == IK_STATUS_OK &&
             ik_machine_run(machine, 1000u, &fault) == IK_STATUS_OK &&
             fault.stop_reason == cases[i].reason &&
             ik_machine_run(machine, 1000u, &again) == IK_STATUS_OK &&
             again.stop_reason == fault.stop_reason && again.pc0 == fault.pc0 &&
             again.guest_cycles == 0u && !again.has_fetch &&
             ik_machine_cold_reset(machine) == IK_STATUS_OK &&
             ik_machine_run(machine, 1000u, &again) == IK_STATUS_OK &&
             again.stop_reason == fault.stop_reason && again.pc0 == fault.pc0 &&
             again.has_fetch &&
             ik_machine_load(machine, image, IK_IMAGE_SIZE) == IK_STATUS_OK &&
             ik_machine_cold_reset(machine) == IK_STATUS_OK &&
             ik_machine_run(machine, 42u, &again) == IK_STATUS_OK &&
             again.stop_reason == IK_STOP_BUDGET && again.guest_cycles != 0u;
        ik_machine_destroy(machine);
        if (!ok) {
            fprintf(stderr, "ASSERT_FAIL: fault stop did not stay stopped, case %u\n",
                    (unsigned)i);
            return 0;
        }
    }
    return 1;
}

/* A stopped machine keeps reporting its last completed frame, unchanged. */
static int check_stopped_output(const uint8_t image[IK_IMAGE_SIZE])
{
    /* White pixel with the tone on, then 16-Phi port reads off the end. */
    static const uint8_t setup[] = {0x20u, 0x00u, 0xb1u, 0x20u, 0xc0u, 0xb5u,
                                    0x20u, 0x20u, 0xb0u};
    static uint8_t stopping[IK_IMAGE_SIZE];
    static uint8_t video[2][IK_VIDEO_BUFFER_SIZE];
    static int16_t audio[2][IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info video_info;
    ik_audio_info audio_info[2];
    ik_machine *machine = NULL;
    ik_run_result result;
    int ok;

    memcpy(stopping, image, sizeof(stopping));
    memset(stopping + IK_IMAGE_HEADER_SIZE, 0xa4,
           sizeof(stopping) - IK_IMAGE_HEADER_SIZE);
    memcpy(stopping + IK_IMAGE_HEADER_SIZE, setup, sizeof(setup));
    ok = make_loaded_machine(&machine, stopping) == IK_STATUS_OK &&
         ik_machine_run(machine, 100000u, &result) == IK_STATUS_OK &&
         result.stop_reason == IK_STOP_FRAME &&
         ik_machine_video(machine, video[0], sizeof(video[0]), &video_info) == IK_STATUS_OK &&
         ik_machine_audio(machine, audio[0], IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                          &audio_info[0]) == IK_STATUS_OK &&
         ik_machine_run(machine, 100000u, &result) == IK_STATUS_OK &&
         result.stop_reason == IK_STOP_UNMAPPED_FETCH &&
         ik_machine_run(machine, 100000u, &result) == IK_STATUS_OK &&
         ik_machine_video(machine, video[1], sizeof(video[1]), &video_info) == IK_STATUS_OK &&
         ik_machine_audio(machine, audio[1], IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                          &audio_info[1]) == IK_STATUS_OK &&
         memcmp(video[0], video[1], sizeof(video[0])) == 0 &&
         audio_info[0].sample_count == audio_info[1].sample_count &&
         memcmp(audio[0], audio[1],
                audio_info[0].sample_count * sizeof(audio[0][0])) == 0;
    ik_machine_destroy(machine);
    if (!ok) fputs("ASSERT_FAIL: stopped machine changed its reported output\n", stderr);
    return ok;
}

static int run_device_mode(const uint8_t image[IK_IMAGE_SIZE])
{
    ik_machine *machine = NULL;
    diagnostic_capture released;
    ik_run_result result;
    ik_status status;
    uint8_t color;
    uint8_t invalid_image[IK_IMAGE_SIZE];
    int test_number = 1;
    int ok = 1;
    static const size_t frame_samples[5] = {800u, 801u, 801u, 801u, 801u};
    size_t observed_samples[5] = {0u, 0u, 0u, 0u, 0u};
    size_t total_samples = 0u;
    size_t i;
    int all_ok = 1;

    puts("TAP version 13");
    puts("1..9");

    status = ik_machine_run(NULL, 1u, &result);
    if (status != IK_STATUS_INVALID_ARGUMENT || !check_invalid_port_read(image) ||
        !check_unloaded_machine_rejects_run() || !check_fault_stays_stopped(image) ||
        !check_stopped_output(image)) {
        ok = 0;
        if (status != IK_STATUS_INVALID_ARGUMENT) {
            fprintf(stderr, "ASSERT_FAIL: null machine run status=%s\n", ik_status_name(status));
        }
    }
    puts(ok ? "ok 1 - invalid lifecycle call is rejected" :
            "not ok 1 - invalid lifecycle call is rejected");
    all_ok = all_ok && ok;
    ++test_number;

    status = make_loaded_machine(&machine, image);
    if (status == IK_STATUS_OK) {
        status = ik_machine_set_input(machine, 0x40u);
    }
    if (status != IK_STATUS_INVALID_ARGUMENT) {
        ok = 0;
        fprintf(stderr, "ASSERT_FAIL: out-of-range logical input mask was accepted\n");
    } else {
        ok = 1;
    }
    memset(invalid_image, 0, sizeof(invalid_image));
    memcpy(invalid_image, "BAD!", 4u);
    {
        ik_run_result before_result;
        ik_snapshot before_snapshot;
        ik_snapshot after_snapshot;
        memset(&before_snapshot, 0, sizeof(before_snapshot));
        memset(&after_snapshot, 0, sizeof(after_snapshot));
        if (ik_machine_run(machine, 52u, &before_result) != IK_STATUS_OK ||
            before_result.stop_reason != IK_STOP_BUDGET ||
            ik_machine_snapshot(machine, &before_snapshot) != IK_STATUS_OK ||
            ik_machine_load(machine, image, IK_IMAGE_SIZE - 1u) != IK_STATUS_INVALID_IMAGE) {
            ok = 0;
        }
        status = ik_machine_load(machine, invalid_image, sizeof(invalid_image));
        if (status != IK_STATUS_INVALID_IMAGE ||
            ik_machine_snapshot(machine, &after_snapshot) != IK_STATUS_OK ||
            memcmp(&before_snapshot, &after_snapshot, sizeof(before_snapshot)) != 0) {
            ok = 0;
        }
    }
    if (!ok) {
        fprintf(stderr, "ASSERT_FAIL: invalid replacement did not preserve active guest state\n");
    }
    if (ik_machine_cold_reset(machine) != IK_STATUS_OK ||
        ik_machine_set_input(machine, 0u) != IK_STATUS_OK) {
        ok = 0;
    }
    if (!ok) {
        fprintf(stderr, "ASSERT_FAIL: image refusal did not preserve active fixture\n");
    }
    puts(ok ? "ok 2 - invalid media and input preserve the active machine" :
            "not ok 2 - invalid media and input preserve the active machine");
    all_ok = all_ok && ok;
    ++test_number;

    status = ik_machine_run(machine, 0u, &result);
    if (status != IK_STATUS_OK || result.stop_reason != IK_STOP_BUDGET ||
        result.guest_cycles != 0u || result.pc0 != 0u ||
        result.has_fetch || result.has_cartridge_fetch) {
        ok = 0;
        fprintf(stderr, "ASSERT_FAIL: zero budget advanced guest state\n");
    } else {
        ok = 1;
    }
    status = ik_machine_run(machine, 55u, &result);
    if (status != IK_STATUS_OK || result.stop_reason != IK_STOP_BUDGET ||
        result.guest_cycles != 52u || result.pc0 != 0x0806u) {
        ok = 0;
        fprintf(stderr, "ASSERT_FAIL: short budget did not preserve pending whole instruction\n");
    }
    puts(ok ? "ok 3 - zero and short budgets stop at whole instruction boundaries" :
            "not ok 3 - zero and short budgets stop at whole instruction boundaries");
    all_ok = all_ok && ok;
    ++test_number;

    if (!check_pre_strobe(image)) {
        ok = 0;
    } else {
        ok = 1;
    }
    status = ik_machine_cold_reset(machine);
    if (status != IK_STATUS_OK || !capture_frame(machine, 0u, &released)) {
        ok = 0;
    }
    if (ok && (released.result.stop_reason != IK_STOP_FRAME ||
               released.result.frame_completed != 1 || released.result.pc1 != 0x0003u ||
               released.result.dc0 != 0x0901u || released.snapshot.isar != 0x20u ||
               released.snapshot.scratchpad[0x27] != 0xc3u ||
               released.snapshot.scratchpad[0x25] != 0xa5u ||
               released.snapshot.last_input_value != 0xffu ||
               released.snapshot.tone_enabled != 1)) {
        ok = 0;
        fprintf(stderr,
                "ASSERT_FAIL: shared fixture CPU/device oracle failed PC1=%04x DC0=%04x ISAR=%02x scratch27=%02x A=%02x input=%02x tone=%d\n",
                (unsigned)released.result.pc1, (unsigned)released.result.dc0,
                (unsigned)released.snapshot.isar,
                (unsigned)released.snapshot.scratchpad[0x27],
                (unsigned)released.snapshot.accumulator,
                (unsigned)released.snapshot.last_input_value,
                released.snapshot.tone_enabled);
    }
    puts(ok ? "ok 4 - generated fixture confirms DCI 2A, LM, PI and ISAR wrap" :
            "not ok 4 - generated fixture confirms DCI 2A, LM, PI and ISAR wrap");
    all_ok = all_ok && ok;
    ++test_number;

    if (ok) {
        status = ik_machine_vram_read(machine, 2u, 3u, &color);
        ok = status == IK_STATUS_OK && color == 1u;
        status = ik_machine_vram_read(machine, 3u, 3u, &color);
        ok = ok && status == IK_STATUS_OK && color == 0u;
        status = ik_machine_vram_read(machine, 127u, 63u, &color);
        ok = ok && status == IK_STATUS_OK && color == 3u;
        status = ik_machine_vram_read(machine, 128u, 63u, &color);
        ok = ok && status == IK_STATUS_INVALID_ARGUMENT;
    }
    if (!ok) {
        fprintf(stderr, "ASSERT_FAIL: raw VRAM target, untouched neighbor or edge mismatch\n");
    }
    puts(ok ? "ok 5 - strobe commits raw cells and checks untouched and edge cells" :
            "not ok 5 - strobe commits raw cells and checks untouched and edge cells");
    all_ok = all_ok && ok;
    ++test_number;

    if (ok) {
        const uint8_t *target = pixel_at(&released, 2u, 3u);
        const uint8_t *neighbor = pixel_at(&released, 3u, 3u);
        const uint8_t *edge = pixel_at(&released, 127u, 63u);
        ok = released.video_info.format == IK_PIXEL_FORMAT_RGB24 &&
             released.video_info.width == 128u && released.video_info.height == 64u &&
             released.video_info.pitch == 384u && released.video_info.byte_count == 24576u &&
             target[0] == 0u && target[1] == 0u && target[2] == 255u &&
             neighbor[0] == 0u && neighbor[1] == 0u && neighbor[2] == 0u &&
             edge[0] == 255u && edge[1] == 255u && edge[2] == 255u;
        {
            const uint8_t *dynamic = pixel_at(&released, 10u, 10u);
            ok = ok && dynamic[0] == 255u && dynamic[1] == 0u && dynamic[2] == 0u;
        }
    }
    if (!ok) {
        fprintf(stderr, "ASSERT_FAIL: RGB24 literal palette or input pixel mismatch\n");
    }
    puts(ok ? "ok 6 - frame pixels match fixed RGB24 palette and released input" :
            "not ok 6 - frame pixels match fixed RGB24 palette and released input");
    all_ok = all_ok && ok;
    ++test_number;

    if (ok) {
        observed_samples[0] = released.audio_info.sample_count;
        for (i = 1u; i < 5u; ++i) {
            ik_audio_info current_audio_info;
            int16_t current_samples[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
            status = ik_machine_run(machine, FRAME_BUDGET, &result);
            if (status != IK_STATUS_OK || result.stop_reason != IK_STOP_FRAME ||
                ik_machine_audio(machine, current_samples,
                                 IK_AUDIO_MAX_SAMPLES_PER_FRAME,
                                 &current_audio_info) != IK_STATUS_OK) {
                ok = 0;
                break;
            }
            observed_samples[i] = current_audio_info.sample_count;
        }
    }
    if (ok) {
        for (i = 0u; i < 5u; ++i) {
            total_samples += observed_samples[i];
            if (observed_samples[i] != frame_samples[i]) {
                ok = 0;
            }
        }
        ok = ok && total_samples == 4004u && released.audio_info.sample_rate == 48000u &&
             released.audio_info.channels == 1u;
        {
            int16_t frame_samples_buffer[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
            ik_audio_info first_audio_info;
            diagnostic_capture fresh;
            status = ik_machine_cold_reset(machine);
            if (status == IK_STATUS_OK && capture_frame(machine, 0u, &fresh)) {
                memcpy(frame_samples_buffer, fresh.samples,
                       fresh.audio_info.sample_count * sizeof(frame_samples_buffer[0]));
                first_audio_info = fresh.audio_info;
                {
                    int waveform_ok = first_audio_info.sample_count == 800u &&
                        frame_samples_buffer[0] == 0 && frame_samples_buffer[9] == 0 &&
                        frame_samples_buffer[10] == 0 &&
                        frame_samples_buffer[11] == EXPECTED_TONE_AMPLITUDE &&
                        frame_samples_buffer[63] == EXPECTED_TONE_AMPLITUDE &&
                        frame_samples_buffer[64] == -EXPECTED_TONE_AMPLITUDE &&
                        frame_samples_buffer[139] == EXPECTED_TONE_AMPLITUDE;
                    if (!waveform_ok) {
                        fprintf(stderr,
                                "ASSERT_FAIL: PCM witnesses count=%zu samples=[%d,%d,%d,%d,%d,%d,%d]\n",
                                first_audio_info.sample_count,
                                (int)frame_samples_buffer[0], (int)frame_samples_buffer[9],
                                (int)frame_samples_buffer[10], (int)frame_samples_buffer[11],
                                (int)frame_samples_buffer[63], (int)frame_samples_buffer[64],
                                (int)frame_samples_buffer[139]);
                    }
                    ok = ok && waveform_ok;
                }
            } else {
                ok = 0;
            }
        }
    }
    if (!ok) {
        fprintf(stderr,
                "ASSERT_FAIL: expected sample counts 800,801,801,801,801 (4004 total) and 375 Hz signed PCM witnesses; got %zu,%zu,%zu,%zu,%zu total=%zu\n",
                observed_samples[0], observed_samples[1], observed_samples[2],
                observed_samples[3], observed_samples[4], total_samples);
    }
    puts(ok ? "ok 7 - rational frame audio counts and signed tone waveform are literal" :
            "not ok 7 - rational frame audio counts and signed tone waveform are literal");
    all_ok = all_ok && ok;
    ++test_number;

    if (ok) {
        ok = check_output_capacity(machine, &released);
    }
    if (!ok) {
        fprintf(stderr, "ASSERT_FAIL: bounded output capacity contract mismatch\n");
    }
    puts(ok ? "ok 8 - undersized frame buffers are refused without partial output" :
            "not ok 8 - undersized frame buffers are refused without partial output");
    all_ok = all_ok && ok;

    ok = check_program_rom_is_read_only(image);
    puts(ok ? "ok 9 - ROM stores advance the data counter and preserve the image" :
            "not ok 9 - ROM stores advance the data counter and preserve the image");
    all_ok = all_ok && ok;

    ik_machine_destroy(machine);
    (void)test_number;
    return all_ok ? 0 : 1;
}

static int run_replay_mode(const uint8_t image[IK_IMAGE_SIZE])
{
    ik_machine *machine = NULL;
    diagnostic_capture first;
    diagnostic_capture replay;
    ik_run_result dirty_result;
    ik_status status = make_loaded_machine(&machine, image);
    int ok = 1;

    puts("TAP version 13");
    puts("1..2");
    if (status != IK_STATUS_OK || !capture_frame(machine, 1u, &first)) {
        ok = 0;
    }
    if (ok) {
        const uint8_t *pixel = pixel_at(&first, 10u, 10u);
        ok = first.snapshot.last_input_value == 0xfeu && pixel[0] == 255u &&
             pixel[1] == 255u && pixel[2] == 255u;
    }
    puts(ok ? "ok 1 - active-low button readback selects the pressed pixel" :
            "not ok 1 - active-low button readback selects the pressed pixel");
    if (!ok) {
        fprintf(stderr, "ASSERT_FAIL: pressed input expected readback fe and white pixel\n");
    }

    if (ok) {
        /* Dirty host, scratchpad, VRAM, tone and frame state before cold replay. */
        (void)ik_machine_set_input(machine, 0u);
        (void)ik_machine_run(machine, FRAME_BUDGET, &dirty_result);
        if (ik_machine_cold_reset(machine) != IK_STATUS_OK ||
            !capture_frame(machine, 1u, &replay)) {
            ok = 0;
        }
    }
    if (ok) {
        ok = memcmp(&first.result, &replay.result, sizeof(first.result)) == 0 &&
             memcmp(&first.snapshot, &replay.snapshot, sizeof(first.snapshot)) == 0 &&
             memcmp(&first.video_info, &replay.video_info, sizeof(first.video_info)) == 0 &&
             memcmp(&first.audio_info, &replay.audio_info, sizeof(first.audio_info)) == 0 &&
             memcmp(first.pixels, replay.pixels, sizeof(first.pixels)) == 0 &&
             memcmp(first.samples, replay.samples, sizeof(first.samples)) == 0;
    }
    puts(ok ? "ok 2 - cold replay after dirty devices reproduces complete frame and PCM" :
            "not ok 2 - cold replay after dirty devices reproduces complete frame and PCM");
    if (!ok) {
        fprintf(stderr, "ASSERT_FAIL: cold reset replay changed guest or output observations\n");
    }
    ik_machine_destroy(machine);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    uint8_t image[IK_IMAGE_SIZE];

    if (argc != 3 || !read_fixture(argv[2], image)) {
        fprintf(stderr, "usage: diagnostic_devices --device|--replay|--isar-wrap FIXTURE\n");
        return 2;
    }
    if (strcmp(argv[1], "--device") == 0) {
        return run_device_mode(image);
    }
    if (strcmp(argv[1], "--replay") == 0) {
        return run_replay_mode(image);
    }
    if (strcmp(argv[1], "--isar-wrap") == 0) {
        return run_isar_mode(image);
    }
    fprintf(stderr, "usage: diagnostic_devices --device|--replay|--isar-wrap FIXTURE\n");
    return 2;
}
