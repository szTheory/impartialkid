/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IK_CLI_MAX_GUEST_CYCLES UINT64_C(10000000)

static const uint8_t diagnostic_firmware[IK_FIRMWARE_WINDOW_SIZE] = {
    0x28u, 0x08u, 0x00u /* PI 0x0800: save return 0x0003, enter cartridge. */
};

static const uint8_t diagnostic_cartridge[IK_CARTRIDGE_WINDOW_SIZE] = {
    [0x000u] = 0x20u, [0x001u] = 0xa5u, /* LI 0xa5 */
    [0x002u] = 0x64u,                   /* LISU 4 */
    [0x003u] = 0x6du,                   /* LISL 5 */
    [0x004u] = 0x5du,                   /* LR ISAR+,A: [25]=a5; ISAR=26 */
    [0x005u] = 0x6du,                   /* LISL 5 */
    [0x006u] = 0x4cu,                   /* LR A,ISAR: read [25] */
    [0x007u] = 0x2au, [0x008u] = 0x09u, [0x009u] = 0x00u, /* DCI 0900 */
    [0x00au] = 0x16u,                   /* LM: A=cart[0900], DC0=0901 */
    [0x00bu] = 0x64u, [0x00cu] = 0x6fu, /* LISU 4; LISL 7 */
    [0x00du] = 0x20u, [0x00eu] = 0xc3u, /* LI c3 */
    [0x00fu] = 0x5du,                   /* LR ISAR+,A: [27]=c3, ISAR wraps to 20 */
    [0x010u] = 0x20u, [0x011u] = 0x7du, /* port 4 column latch: ~0x7d = 2 */
    [0x012u] = 0xb4u,                   /* OUTS 4 */
    [0x013u] = 0x20u, [0x014u] = 0x3cu, /* port 5 row latch: ~0x3c = 3 */
    [0x015u] = 0xb5u,                   /* OUTS 5, tone mode 0 */
    [0x016u] = 0x20u, [0x017u] = 0x80u, /* WRITE DATA1/0 pins encode color 1 */
    [0x018u] = 0xb1u,                   /* OUTS 1 */
    [0x019u] = 0x20u, [0x01au] = 0x00u,
    [0x01bu] = 0xb0u,                   /* OUTS 0: ARM WRT inactive */
    [0x01cu] = 0x20u, [0x01du] = 0x20u,
    [0x01eu] = 0xb0u,                   /* OUTS 0: ARM WRT writes cell (2,3) */
    [0x01fu] = 0x20u, [0x020u] = 0x00u,
    [0x021u] = 0xb0u,                   /* OUTS 0: disarm writes */
    [0x022u] = 0x20u, [0x023u] = 0x00u, [0x024u] = 0xb4u, /* column 127 */
    [0x025u] = 0x20u, [0x026u] = 0x00u, [0x027u] = 0xb5u, /* row 63, tone off */
    [0x028u] = 0x20u, [0x029u] = 0x00u, [0x02au] = 0xb1u, /* color 3 */
    [0x02bu] = 0x20u, [0x02cu] = 0x20u, [0x02du] = 0xb0u, /* edge write */
    [0x02eu] = 0x20u, [0x02fu] = 0x00u, [0x030u] = 0xb0u, /* disarm writes */
    [0x031u] = 0x20u, [0x032u] = 0x75u, [0x033u] = 0xb4u, /* column 10 */
    [0x034u] = 0x20u, [0x035u] = 0x35u, [0x036u] = 0xb5u, /* row 10 */
    [0x037u] = 0x20u, [0x038u] = 0x00u, [0x039u] = 0xb1u, /* clear port-1 input latch */
    [0x03au] = 0xa1u,                   /* INS 1: six digital controller pins */
    [0x03bu] = 0x21u, [0x03cu] = 0x01u, /* NI 01 */
    [0x03du] = 0x13u, [0x03eu] = 0x13u, [0x03fu] = 0x13u,
    [0x040u] = 0x13u, [0x041u] = 0x13u, [0x042u] = 0x13u, /* shift to color bit 6 */
    [0x043u] = 0xb1u,                   /* OUTS 1: input-dependent color */
    [0x044u] = 0x20u, [0x045u] = 0x20u, [0x046u] = 0xb0u, /* write dynamic pixel */
    [0x047u] = 0x20u, [0x048u] = 0x75u, [0x049u] = 0xb5u, /* row 10, tone mode 1 */
    [0x04au] = 0x29u, [0x04bu] = 0x08u, [0x04cu] = 0x4au, /* idle at 084a */
    [0x100u] = 0x5au                 /* independent DCI/LM data witness at 0900 */
};

static int write_fixture(const char *path)
{
    uint8_t image[IK_IMAGE_SIZE] = {0};
    FILE *stream;
    size_t written;
    int close_status;

    image[0] = (uint8_t)'I';
    image[1] = (uint8_t)'K';
    image[2] = (uint8_t)'D';
    image[3] = (uint8_t)'1';
    memcpy(image + IK_IMAGE_HEADER_SIZE, diagnostic_firmware, sizeof(diagnostic_firmware));
    memcpy(image + IK_IMAGE_HEADER_SIZE + IK_FIRMWARE_WINDOW_SIZE,
           diagnostic_cartridge, sizeof(diagnostic_cartridge));
    stream = fopen(path, "wb");
    if (stream == NULL) {
        fprintf(stderr, "error=io operation=create-fixture path=%s detail=%s\n",
                path, strerror(errno));
        return 2;
    }
    written = fwrite(image, 1u, sizeof(image), stream);
    close_status = fclose(stream);
    if (written != sizeof(image) || close_status != 0) {
        fprintf(stderr, "error=io operation=write-fixture path=%s\n", path);
        return 2;
    }
    return 0;
}

static int read_image(const char *path, uint8_t image[IK_IMAGE_SIZE])
{
    FILE *stream = fopen(path, "rb");
    long extent;
    size_t read_count;
    int read_error;
    int close_status;

    if (stream == NULL) {
        fprintf(stderr, "error=io operation=open-image path=%s detail=%s\n",
                path, strerror(errno));
        return 2;
    }
    if (fseek(stream, 0L, SEEK_END) != 0 || (extent = ftell(stream)) < 0 ||
        fseek(stream, 0L, SEEK_SET) != 0) {
        fprintf(stderr, "error=io operation=measure-image path=%s\n", path);
        (void)fclose(stream);
        return 2;
    }
    if ((size_t)extent != IK_IMAGE_SIZE) {
        fprintf(stderr, "error=invalid_image expected=%u actual=%ld\n",
                (unsigned)IK_IMAGE_SIZE, extent);
        (void)fclose(stream);
        return 2;
    }
    read_count = fread(image, 1u, IK_IMAGE_SIZE, stream);
    read_error = ferror(stream);
    close_status = fclose(stream);
    if (read_count != IK_IMAGE_SIZE || read_error || close_status != 0) {
        fprintf(stderr, "error=io operation=read-image path=%s\n", path);
        return 2;
    }
    if (image[0] != (uint8_t)'I' || image[1] != (uint8_t)'K' ||
        image[2] != (uint8_t)'D' || image[3] != (uint8_t)'1') {
        fprintf(stderr, "error=invalid_image magic=expected-IKD1\n");
        return 2;
    }
    return 0;
}

static int parse_budget(const char *text, uint64_t *budget)
{
    char *end = NULL;
    unsigned long long value;

    errno = 0;
    value = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value > IK_CLI_MAX_GUEST_CYCLES) {
        return 0;
    }
    *budget = (uint64_t)value;
    return 1;
}

static int run_image(const char *path, uint64_t budget)
{
    uint8_t image[IK_IMAGE_SIZE];
    ik_machine *machine = NULL;
    ik_allocator default_allocator = {0};
    ik_run_result result;
    ik_snapshot snapshot;
    ik_status status;
    uint8_t pixels[IK_VIDEO_BUFFER_SIZE];
    int16_t audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    ik_video_info video_info;
    ik_audio_info audio_info;
    int rc = read_image(path, image);

    if (rc != 0) {
        return rc;
    }
    status = ik_machine_create(&machine, default_allocator);
    if (status != IK_STATUS_OK) {
        fprintf(stderr, "error=%s operation=create-machine\n", ik_status_name(status));
        return 2;
    }
    status = ik_machine_load(machine, image, sizeof(image));
    if (status == IK_STATUS_OK) {
        status = ik_machine_cold_reset(machine);
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_run(machine, budget, &result);
    }
    if (status == IK_STATUS_OK) {
        status = ik_machine_snapshot(machine, &snapshot);
    }
    if (status != IK_STATUS_OK) {
        fprintf(stderr, "error=%s operation=run\n", ik_status_name(status));
        ik_machine_destroy(machine);
        return 2;
    }
    printf("status=%s\n", ik_status_name(result.status));
    printf("guest_cycles=%" PRIu64 "\n", result.guest_cycles);
    printf("stop=%s\n", ik_stop_reason_name(result.stop_reason));
    if (result.has_fetch) {
        printf("first_fetch=0x%04x\n", (unsigned)result.first_fetch);
        printf("last_fetch=0x%04x\n", (unsigned)result.last_fetch);
        printf("last_opcode=0x%02x\n", (unsigned)result.last_opcode);
    } else {
        puts("first_fetch=none\nlast_fetch=none\nlast_opcode=none");
    }
    if (result.has_cartridge_fetch) {
        printf("first_cart_fetch=0x%04x\n", (unsigned)result.first_cartridge_fetch);
    } else {
        puts("first_cart_fetch=none");
    }
    printf("pc0=0x%04x\n", (unsigned)result.pc0);
    printf("pc1=0x%04x\n", (unsigned)result.pc1);
    printf("dc0=0x%04x\n", (unsigned)result.dc0);
    printf("dc1=0x%04x\n", (unsigned)result.dc1);
    printf("frame_completed=%d\n", result.frame_completed);
    printf("isar=0x%02x\n", (unsigned)snapshot.isar);
    printf("accumulator=0x%02x\n", (unsigned)snapshot.accumulator);
    printf("scratchpad_25=0x%02x\n", (unsigned)snapshot.scratchpad[0x25]);
    if (result.frame_completed) {
        status = ik_machine_video(machine, pixels, sizeof(pixels), &video_info);
        if (status == IK_STATUS_OK) {
            status = ik_machine_audio(machine, audio, sizeof(audio) / sizeof(audio[0]),
                                      &audio_info);
        }
        if (status != IK_STATUS_OK) {
            fprintf(stderr, "error=%s operation=read-frame-output\n", ik_status_name(status));
            ik_machine_destroy(machine);
            return 2;
        }
        printf("video=%ux%u rgb24 pitch=%zu bytes=%zu\n", video_info.width,
               video_info.height, video_info.pitch, video_info.byte_count);
        printf("audio=%uHz mono s16 samples=%zu\n", audio_info.sample_rate,
               audio_info.sample_count);
    }
    ik_machine_destroy(machine);
    return result.status == IK_STATUS_OK ? 0 : 2;
}

int main(int argc, char **argv)
{
    uint64_t budget;

    if (argc == 3 && strcmp(argv[1], "--write-fixture") == 0) {
        return write_fixture(argv[2]);
    }
    if (argc == 5 && strcmp(argv[1], "--run") == 0 && strcmp(argv[3], "--cycles") == 0) {
        if (!parse_budget(argv[4], &budget)) {
            fprintf(stderr, "error=invalid_argument field=cycles maximum=%" PRIu64 "\n",
                    IK_CLI_MAX_GUEST_CYCLES);
            return 2;
        }
        return run_image(argv[2], budget);
    }
    fprintf(stderr,
            "usage: impartialkid-diagnostic --write-fixture PATH\n"
            "       impartialkid-diagnostic --run PATH --cycles N\n");
    return 2;
}
