/* SPDX-License-Identifier: Apache-2.0 */
#include "impartialkid/machine.h"

#include <stdlib.h>
#include <string.h>

#define IK_FRAME_CLOCKS_SCALED UINT64_C(100100)
#define IK_AUDIO_CLOCK_DENOMINATOR UINT64_C(2000000)
#define IK_AUDIO_CLOCK_NUMERATOR UINT64_C(48000)
#define IK_AUDIO_AMPLITUDE INT16_C(8192)
#define IK_PORT_COUNT 6u
#define IK_CHANNEL_F_FRAME_CYCLES UINT64_C(29568)
#define IK_CHANNEL_F_CPU_CLOCK_NUMERATOR UINT64_C(3579545)
#define IK_CHANNEL_F_AUDIO_CLOCK_NUMERATOR UINT64_C(96000)
#define IK_CHANNEL_F_TONE_CYCLE_PHI UINT64_C(14560)
#define IK_CHANNEL_F_TONE_DECAY_PHI UINT64_C(89489)
/* Diagnostic-profile frame-audio denominator. The loader's validation bound
 * and complete_frame_audio's sample computation must use the same value. */
#define IK_DIAGNOSTIC_FRAME_AUDIO_DENOMINATOR UINT64_C(60000)

struct ik_machine {
    ik_allocator allocator;
    uint8_t image[IK_IMAGE_SIZE];
    uint8_t channel_f_firmware[2u * IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t channel_f_cart[IK_CHANNEL_F_MAX_CART_SIZE];
    size_t channel_f_cart_size;
    int original_profile;
    int image_loaded;
    /* Media identity for save states. Declared before `accumulator` so the
     * cold reset memset below preserves it. */
    uint32_t state_media_crc[3];
    int reset_complete;
    uint8_t accumulator;
    uint8_t w;
    uint8_t isar;
    uint8_t scratchpad[IK_SCRATCHPAD_SIZE];
    /* Named pad members make every implicit alignment hole inside the
     * serialized region explicit, so no future state field can be inserted
     * into padding without changing the region extent. See the layout
     * assertion below the field list. They are not part of the wire format. */
    uint8_t ik_state_pad_scratchpad_align[1];
    uint16_t pc0;
    uint16_t pc1;
    uint16_t dc0;
    uint16_t dc1;
    uint8_t port_latches[IK_PORT_COUNT];
    uint8_t input_pressed;
    ik_channel_f_input channel_f_input;
    uint8_t last_input_value;
    uint8_t vram[IK_VIDEO_WIDTH * IK_VIDEO_HEIGHT];
    uint8_t x_latch;
    uint8_t y_latch;
    uint8_t color_latch;
    uint8_t ik_state_pad_color_align[2];
    int tone_enabled;
    uint8_t tone_selector;
    uint8_t ik_state_pad_tone_selector_align[1];
    uint16_t channel_f_tone_phase;
    uint8_t ik_state_pad_tone_phase_align[4];
    uint64_t tone_envelope_remaining;
    uint64_t frame_phase_scaled;
    uint64_t channel_f_frame_cycles;
    uint64_t audio_clock_phase;
    uint64_t audio_frame_remainder;
    uint8_t audio_wave_phase;
    uint8_t video[IK_VIDEO_BUFFER_SIZE];
    uint8_t ik_state_pad_video_align[1];
    int16_t audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    uint8_t ik_state_pad_audio_count_align[4];
    size_t audio_count;
    int16_t pending_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    uint8_t ik_state_pad_pending_audio_count_align[6];
    size_t pending_audio_count;
    int has_completed_frame;
    /* IK_STOP_NONE until an instruction faults. */
    ik_stop_reason fault;
};

typedef struct ik_execution {
    ik_machine *machine;
    ik_run_result *result;
} ik_execution;

/* CRC-32/ISO-HDLC (reflected 0xedb88320, init and xorout 0xffffffff, check
 * value 0xcbf43926). The host media header cannot be included here because
 * cmake/libfuturo.cmake stages only machine.c and machine.h, so machine.c
 * carries its own table-driven copy. */
static const uint32_t ik_state_crc_table[256] = {
    0x00000000u, 0x77073096u, 0xee0e612cu, 0x990951bau,
    0x076dc419u, 0x706af48fu, 0xe963a535u, 0x9e6495a3u,
    0x0edb8832u, 0x79dcb8a4u, 0xe0d5e91eu, 0x97d2d988u,
    0x09b64c2bu, 0x7eb17cbdu, 0xe7b82d07u, 0x90bf1d91u,
    0x1db71064u, 0x6ab020f2u, 0xf3b97148u, 0x84be41deu,
    0x1adad47du, 0x6ddde4ebu, 0xf4d4b551u, 0x83d385c7u,
    0x136c9856u, 0x646ba8c0u, 0xfd62f97au, 0x8a65c9ecu,
    0x14015c4fu, 0x63066cd9u, 0xfa0f3d63u, 0x8d080df5u,
    0x3b6e20c8u, 0x4c69105eu, 0xd56041e4u, 0xa2677172u,
    0x3c03e4d1u, 0x4b04d447u, 0xd20d85fdu, 0xa50ab56bu,
    0x35b5a8fau, 0x42b2986cu, 0xdbbbc9d6u, 0xacbcf940u,
    0x32d86ce3u, 0x45df5c75u, 0xdcd60dcfu, 0xabd13d59u,
    0x26d930acu, 0x51de003au, 0xc8d75180u, 0xbfd06116u,
    0x21b4f4b5u, 0x56b3c423u, 0xcfba9599u, 0xb8bda50fu,
    0x2802b89eu, 0x5f058808u, 0xc60cd9b2u, 0xb10be924u,
    0x2f6f7c87u, 0x58684c11u, 0xc1611dabu, 0xb6662d3du,
    0x76dc4190u, 0x01db7106u, 0x98d220bcu, 0xefd5102au,
    0x71b18589u, 0x06b6b51fu, 0x9fbfe4a5u, 0xe8b8d433u,
    0x7807c9a2u, 0x0f00f934u, 0x9609a88eu, 0xe10e9818u,
    0x7f6a0dbbu, 0x086d3d2du, 0x91646c97u, 0xe6635c01u,
    0x6b6b51f4u, 0x1c6c6162u, 0x856530d8u, 0xf262004eu,
    0x6c0695edu, 0x1b01a57bu, 0x8208f4c1u, 0xf50fc457u,
    0x65b0d9c6u, 0x12b7e950u, 0x8bbeb8eau, 0xfcb9887cu,
    0x62dd1ddfu, 0x15da2d49u, 0x8cd37cf3u, 0xfbd44c65u,
    0x4db26158u, 0x3ab551ceu, 0xa3bc0074u, 0xd4bb30e2u,
    0x4adfa541u, 0x3dd895d7u, 0xa4d1c46du, 0xd3d6f4fbu,
    0x4369e96au, 0x346ed9fcu, 0xad678846u, 0xda60b8d0u,
    0x44042d73u, 0x33031de5u, 0xaa0a4c5fu, 0xdd0d7cc9u,
    0x5005713cu, 0x270241aau, 0xbe0b1010u, 0xc90c2086u,
    0x5768b525u, 0x206f85b3u, 0xb966d409u, 0xce61e49fu,
    0x5edef90eu, 0x29d9c998u, 0xb0d09822u, 0xc7d7a8b4u,
    0x59b33d17u, 0x2eb40d81u, 0xb7bd5c3bu, 0xc0ba6cadu,
    0xedb88320u, 0x9abfb3b6u, 0x03b6e20cu, 0x74b1d29au,
    0xead54739u, 0x9dd277afu, 0x04db2615u, 0x73dc1683u,
    0xe3630b12u, 0x94643b84u, 0x0d6d6a3eu, 0x7a6a5aa8u,
    0xe40ecf0bu, 0x9309ff9du, 0x0a00ae27u, 0x7d079eb1u,
    0xf00f9344u, 0x8708a3d2u, 0x1e01f268u, 0x6906c2feu,
    0xf762575du, 0x806567cbu, 0x196c3671u, 0x6e6b06e7u,
    0xfed41b76u, 0x89d32be0u, 0x10da7a5au, 0x67dd4accu,
    0xf9b9df6fu, 0x8ebeeff9u, 0x17b7be43u, 0x60b08ed5u,
    0xd6d6a3e8u, 0xa1d1937eu, 0x38d8c2c4u, 0x4fdff252u,
    0xd1bb67f1u, 0xa6bc5767u, 0x3fb506ddu, 0x48b2364bu,
    0xd80d2bdau, 0xaf0a1b4cu, 0x36034af6u, 0x41047a60u,
    0xdf60efc3u, 0xa867df55u, 0x316e8eefu, 0x4669be79u,
    0xcb61b38cu, 0xbc66831au, 0x256fd2a0u, 0x5268e236u,
    0xcc0c7795u, 0xbb0b4703u, 0x220216b9u, 0x5505262fu,
    0xc5ba3bbeu, 0xb2bd0b28u, 0x2bb45a92u, 0x5cb36a04u,
    0xc2d7ffa7u, 0xb5d0cf31u, 0x2cd99e8bu, 0x5bdeae1du,
    0x9b64c2b0u, 0xec63f226u, 0x756aa39cu, 0x026d930au,
    0x9c0906a9u, 0xeb0e363fu, 0x72076785u, 0x05005713u,
    0x95bf4a82u, 0xe2b87a14u, 0x7bb12baeu, 0x0cb61b38u,
    0x92d28e9bu, 0xe5d5be0du, 0x7cdcefb7u, 0x0bdbdf21u,
    0x86d3d2d4u, 0xf1d4e242u, 0x68ddb3f8u, 0x1fda836eu,
    0x81be16cdu, 0xf6b9265bu, 0x6fb077e1u, 0x18b74777u,
    0x88085ae6u, 0xff0f6a70u, 0x66063bcau, 0x11010b5cu,
    0x8f659effu, 0xf862ae69u, 0x616bffd3u, 0x166ccf45u,
    0xa00ae278u, 0xd70dd2eeu, 0x4e048354u, 0x3903b3c2u,
    0xa7672661u, 0xd06016f7u, 0x4969474du, 0x3e6e77dbu,
    0xaed16a4au, 0xd9d65adcu, 0x40df0b66u, 0x37d83bf0u,
    0xa9bcae53u, 0xdebb9ec5u, 0x47b2cf7fu, 0x30b5ffe9u,
    0xbdbdf21cu, 0xcabac28au, 0x53b39330u, 0x24b4a3a6u,
    0xbad03605u, 0xcdd70693u, 0x54de5729u, 0x23d967bfu,
    0xb3667a2eu, 0xc4614ab8u, 0x5d681b02u, 0x2a6f2b94u,
    0xb40bbe37u, 0xc30c8ea1u, 0x5a05df1bu, 0x2d02ef8du
};

static uint32_t ik_state_crc_accumulate(uint32_t crc, const uint8_t *data,
                                        size_t size)
{
    size_t index;

    for (index = 0u; index < size; ++index) {
        crc = ik_state_crc_table[(crc ^ data[index]) & 0xffu] ^ (crc >> 8u);
    }
    return crc;
}

static uint32_t ik_state_crc32(const uint8_t *data, size_t size)
{
    return ~ik_state_crc_accumulate(UINT32_C(0xffffffff), data, size);
}

static void *default_allocate(void *context, size_t size)
{
    (void)context;
    return malloc(size);
}

static void default_release(void *context, void *allocation)
{
    (void)context;
    free(allocation);
}

static int valid_image_magic(const uint8_t *image)
{
    return image[0] == (uint8_t)'I' && image[1] == (uint8_t)'K' &&
           image[2] == (uint8_t)'D' && image[3] == (uint8_t)'1';
}

static int image_read(const ik_machine *machine, uint16_t address, uint8_t *out_byte)
{
    size_t offset;

    if (machine->original_profile) {
        if (address < 2u * IK_CHANNEL_F_FIRMWARE_SIZE) {
            *out_byte = machine->channel_f_firmware[address];
        } else if ((size_t)(address - IK_CHANNEL_F_CART_BASE) <
                   machine->channel_f_cart_size) {
            *out_byte = machine->channel_f_cart[address - IK_CHANNEL_F_CART_BASE];
        } else {
            /* The F8 guide does not specify the electrical value of a
             * floating, unpopulated socket; keep the machine deterministic. */
            *out_byte = 0xffu;
        }
        return 1;
    }

    if (address < IK_FIRMWARE_WINDOW_SIZE) {
        offset = IK_IMAGE_HEADER_SIZE + (size_t)address;
    } else if (address < IK_FIRMWARE_WINDOW_SIZE + IK_CARTRIDGE_WINDOW_SIZE) {
        offset = IK_IMAGE_HEADER_SIZE + IK_FIRMWARE_WINDOW_SIZE +
                 ((size_t)address - IK_FIRMWARE_WINDOW_SIZE);
    } else {
        return 0;
    }
    *out_byte = machine->image[offset];
    return 1;
}

/* ROMC owns the fetch counter and advances it independently of instruction
 * decoding. The mapped firmware and cartridge windows are selected here. */
static int romc_fetch(ik_execution *execution, uint8_t *out_byte)
{
    ik_machine *machine = execution->machine;
    uint16_t address = machine->pc0;

    if (!image_read(machine, address, out_byte)) {
        execution->result->stop_reason = IK_STOP_UNMAPPED_FETCH;
        return 0;
    }
    machine->pc0 = (uint16_t)(machine->pc0 + 1u);
    if (!execution->result->has_fetch) {
        execution->result->first_fetch = address;
        execution->result->has_fetch = 1;
    }
    if (!execution->result->has_cartridge_fetch &&
        (machine->original_profile ? address >= IK_CHANNEL_F_CART_BASE :
         (address >= IK_FIRMWARE_WINDOW_SIZE &&
          address < IK_FIRMWARE_WINDOW_SIZE + IK_CARTRIDGE_WINDOW_SIZE))) {
        execution->result->first_cartridge_fetch = address;
        execution->result->has_cartridge_fetch = 1;
    }
    execution->result->last_fetch = address;
    return 1;
}

static int16_t signed_byte(uint8_t byte)
{
    return (int16_t)(byte < 0x80u ? (int)byte : (int)byte - 256);
}

/* ROMC 01 reads the displacement from the current PCO address and adds its
 * signed value to that same address. Unlike ROMC 03, it does not increment
 * PCO before applying the displacement. */
static int romc_branch_add(ik_execution *execution)
{
    ik_machine *machine = execution->machine;
    uint16_t address = machine->pc0;
    uint8_t displacement;

    if (!image_read(machine, address, &displacement)) {
        execution->result->stop_reason = IK_STOP_UNMAPPED_FETCH;
        return 0;
    }
    if (!execution->result->has_fetch) {
        execution->result->first_fetch = address;
        execution->result->has_fetch = 1;
    }
    if (!execution->result->has_cartridge_fetch &&
        (machine->original_profile ? address >= IK_CHANNEL_F_CART_BASE :
         (address >= IK_FIRMWARE_WINDOW_SIZE &&
          address < IK_FIRMWARE_WINDOW_SIZE + IK_CARTRIDGE_WINDOW_SIZE))) {
        execution->result->first_cartridge_fetch = address;
        execution->result->has_cartridge_fetch = 1;
    }
    execution->result->last_fetch = address;
    machine->pc0 = (uint16_t)((int32_t)address + signed_byte(displacement));
    return 1;
}

/* The PSU-style data counter is separate from CPU decode and from ROMC's PC. */
static int romc_data_read(ik_machine *machine, uint8_t *out_byte)
{
    if (!image_read(machine, machine->dc0, out_byte)) {
        return 0;
    }
    machine->dc0 = (uint16_t)(machine->dc0 + 1u);
    return 1;
}

static uint16_t fetch_word(ik_execution *execution, int *ok)
{
    uint8_t high;
    uint8_t low;

    if (!romc_fetch(execution, &high) || !romc_fetch(execution, &low)) {
        *ok = 0;
        return 0u;
    }
    *ok = 1;
    return (uint16_t)(((uint16_t)high << 8u) | low);
}

static int is_console_port(uint8_t port)
{
    return port == 0u || port == 1u || port == 4u || port == 5u;
}

static void update_device_latch(ik_machine *machine, uint8_t port, uint8_t value)
{
    uint8_t previous = machine->port_latches[port];
    machine->port_latches[port] = value;
    if (port == 0u) {
        /* ARM WRT is active low at the pin, so raw F8 bit 5 asserts it. */
        if ((value & 0x20u) != 0u &&
            (!machine->original_profile || (previous & 0x20u) == 0u)) {
            size_t index = (size_t)machine->y_latch * IK_VIDEO_WIDTH +
                           machine->x_latch;
            machine->vram[index] = (uint8_t)(machine->color_latch & 0x03u);
        }
    } else if (port == 1u) {
        /* I/O17N and I/O16N carry the two active-low write-data pins. */
        machine->color_latch = (uint8_t)(((uint8_t)~value >> 6u) & 0x03u);
    } else if (port == 4u) {
        /* PSU port 4 pins are inverted; bits 0-6 select the column. */
        machine->x_latch = (uint8_t)((uint8_t)~value & 0x7fu);
    } else if (port == 5u) {
        /* PSU port 5 bits 0-5 select the row; bits 6-7 select tone mode. */
        machine->y_latch = (uint8_t)((uint8_t)~value & 0x3fu);
        if (machine->original_profile) {
            machine->tone_selector = (uint8_t)((value >> 6u) & 0x03u);
            machine->tone_enabled = machine->tone_selector != 0u;
            /* The envelope gate distinguishes silence from any active tone. */
            if (!machine->tone_enabled) {
                machine->tone_envelope_remaining = 0u;
            } else if ((previous & 0xc0u) == 0u) {
                machine->tone_envelope_remaining = IK_CHANNEL_F_TONE_DECAY_PHI;
            }
        } else {
            machine->tone_enabled = (value & 0xc0u) != 0u;
        }
    }
}

static uint8_t isar_increment_lower(uint8_t isar)
{
    return (uint8_t)((isar & 0x38u) | ((isar + 1u) & 0x07u));
}

static uint8_t isar_decrement_lower(uint8_t isar)
{
    return (uint8_t)((isar & 0x38u) | ((isar - 1u) & 0x07u));
}

static uint8_t read_port(ik_machine *machine, uint8_t port)
{
    uint8_t external = 0u;

    if (machine->original_profile && port == 0u) {
        external = (uint8_t)(machine->channel_f_input.panel_pressed & 0x0fu);
    } else if (machine->original_profile && (port == 1u || port == 4u)) {
        if ((machine->port_latches[0] & 0x40u) == 0u) {
            external = port == 1u ? machine->channel_f_input.right_hand_pressed :
                       machine->channel_f_input.left_hand_pressed;
        } else if (port == 4u) {
            /* The gated left-hand lines leave only the column latch visible. */
            external = 0xffu;
        }
    } else if (machine->original_profile && port == 5u) {
        /* Port 5 has no controller input. Reads return the row and tone latch. */
        external = 0xffu;
    } else if (port == 1u) {
        /* Six normalized host lines feed real port-1 input pins. */
        external = machine->input_pressed;
    }
    /* F8 input data is the complemented pin level ORed with the output latch. */
    machine->last_input_value = (uint8_t)(
        (uint8_t)~external | machine->port_latches[port]);
    return machine->last_input_value;
}

static void render_frame(ik_machine *machine)
{
    static const uint8_t palette[4][3] = {
        {0u, 0u, 0u}, {0u, 0u, 255u}, {255u, 0u, 0u}, {255u, 255u, 255u}
    };
    static const uint8_t channel_f_background[4][3] = {
        {0u, 0u, 0u}, {96u, 192u, 255u},
        {192u, 192u, 192u}, {128u, 255u, 128u}
    };
    static const uint8_t channel_f_foreground[4][3] = {
        {0u, 0u, 0u}, {0u, 0u, 255u}, {255u, 0u, 0u}, {0u, 255u, 0u}
    };
    static const uint8_t white[3] = {255u, 255u, 255u};
    size_t i;

    if (machine->original_profile) {
        uint32_t y;
        for (y = 0u; y < IK_CHANNEL_F_VIDEO_HEIGHT; ++y) {
            size_t row = (size_t)(y + IK_CHANNEL_F_VIDEO_Y) * IK_VIDEO_WIDTH;
            /* The high bit of each control cell selects the line palette.
             * When both are clear, all foreground codes select white. */
            uint8_t background_mode = (uint8_t)((machine->vram[row + 125u] >> 1u) |
                (machine->vram[row + 126u] & 0x02u));
            uint32_t x;
            for (x = 0u; x < IK_CHANNEL_F_VIDEO_WIDTH; ++x) {
                uint8_t color = machine->vram[row + x + IK_CHANNEL_F_VIDEO_X];
                size_t pixel = ((size_t)y * IK_CHANNEL_F_VIDEO_WIDTH + x) *
                               IK_VIDEO_BYTES_PER_PIXEL;
                const uint8_t *rgb = color == 0u ? channel_f_background[background_mode] :
                    (background_mode == 0u ? white : channel_f_foreground[color]);
                machine->video[pixel] = rgb[0];
                machine->video[pixel + 1u] = rgb[1];
                machine->video[pixel + 2u] = rgb[2];
            }
        }
        return;
    }

    for (i = 0u; i < (size_t)IK_VIDEO_WIDTH * IK_VIDEO_HEIGHT; ++i) {
        uint8_t color = (uint8_t)(machine->vram[i] & 0x03u);
        size_t pixel = i * IK_VIDEO_BYTES_PER_PIXEL;
        machine->video[pixel] = palette[color][0];
        machine->video[pixel + 1u] = palette[color][1];
        machine->video[pixel + 2u] = palette[color][2];
    }
}

static int16_t current_audio_sample(const ik_machine *machine)
{
    if (machine->original_profile) {
        static const uint16_t period_phi[4] = {0u, 1820u, 3640u, 14560u};
        uint16_t period;
        int32_t magnitude;
        uint16_t phase;
        if (machine->tone_selector == 0u || machine->tone_envelope_remaining == 0u) {
            return 0;
        }
        period = period_phi[machine->tone_selector];
        phase = (uint16_t)(machine->channel_f_tone_phase % period);
        magnitude = (int32_t)((uint64_t)IK_AUDIO_AMPLITUDE *
                              machine->tone_envelope_remaining /
                              IK_CHANNEL_F_TONE_DECAY_PHI);
        return phase < (uint16_t)(period / 2u) ? (int16_t)magnitude :
               (int16_t)-magnitude;
    }
    return machine->tone_enabled && machine->audio_wave_phase >= 64u ?
        (int16_t)-IK_AUDIO_AMPLITUDE :
        (machine->tone_enabled ? IK_AUDIO_AMPLITUDE : 0);
}

static void advance_audio_clock(ik_machine *machine, uint32_t guest_cycles)
{
    uint32_t cycle;

    for (cycle = 0u; cycle < guest_cycles; ++cycle) {
        uint64_t denominator = machine->original_profile ?
            IK_CHANNEL_F_CPU_CLOCK_NUMERATOR : IK_AUDIO_CLOCK_DENOMINATOR;
        if (machine->original_profile) {
            machine->channel_f_tone_phase = (uint16_t)(
                (machine->channel_f_tone_phase + 1u) % IK_CHANNEL_F_TONE_CYCLE_PHI);
            if (machine->tone_envelope_remaining != 0u) {
                --machine->tone_envelope_remaining;
            }
        }
        machine->audio_clock_phase += machine->original_profile ?
            IK_CHANNEL_F_AUDIO_CLOCK_NUMERATOR : IK_AUDIO_CLOCK_NUMERATOR;
        if (machine->audio_clock_phase >= denominator) {
            int16_t sample;
            machine->audio_clock_phase -= denominator;
            sample = current_audio_sample(machine);
            if (machine->pending_audio_count < IK_AUDIO_MAX_SAMPLES_PER_FRAME) {
                machine->pending_audio[machine->pending_audio_count++] = sample;
            }
            machine->audio_wave_phase = (uint8_t)((machine->audio_wave_phase + 1u) & 0x7fu);
        }
    }
}

static uint32_t instruction_cycles(uint8_t opcode)
{
    if (opcode == 0x28u) {
        return 26u; /* PI, 6.5 four-Phi units. */
    }
    if (opcode == 0x29u) {
        return 22u; /* JMP, 5.5 units. */
    }
    if (opcode == 0x20u) {
        return 10u; /* LI, 2.5 units. */
    }
    if (opcode == 0x2au) {
        return 24u; /* DCI, six units (F3850 table). */
    }
    if (opcode == 0x16u) {
        return 10u; /* LM, 2.5 units. */
    }
    if (opcode == 0x17u) {
        return 10u; /* ST, 2.5 units. */
    }
    if ((opcode & 0xf0u) == 0xa0u || (opcode & 0xf0u) == 0xb0u) {
        uint8_t port = (uint8_t)(opcode & 0x0fu);
        if (port == 0u || port == 1u) {
            return 8u; /* INS/OUTS on the 3850 CPU ports: two Phi units. */
        }
        if (port == 4u || port == 5u) {
            return 16u; /* 3851 PSU ports use the four-unit I/O cycle. */
        }
        return 0u;
    }
    if (opcode == 0x26u || opcode == 0x27u) {
        return 16u;
    }
    if (opcode == 0x21u) {
        return 10u;
    }
    if (opcode == 0x2bu || opcode == 0x13u ||
        (opcode >= 0x60u && opcode <= 0x6fu) ||
        (opcode >= 0x40u && opcode <= 0x5eu)) {
        return 4u;
    }
    return 0u;
}

static void finish_instruction(ik_machine *machine, uint32_t cycles);
static void complete_frame_audio(ik_machine *machine);

enum {
    F8_W_SIGN = 0x01u,
    F8_W_CARRY = 0x02u,
    F8_W_ZERO = 0x04u,
    F8_W_OVERFLOW = 0x08u,
    F8_W_ICB = 0x10u,
    F8_W_ALU = F8_W_OVERFLOW | F8_W_ZERO | F8_W_CARRY | F8_W_SIGN
};

static uint8_t f8_result_flags(uint8_t result, unsigned carry6, unsigned carry7)
{
    return (uint8_t)(((carry6 ^ carry7) != 0u ? F8_W_OVERFLOW : 0u) |
                     (result == 0u ? F8_W_ZERO : 0u) |
                     (carry7 != 0u ? F8_W_CARRY : 0u) |
                     ((result & 0x80u) == 0u ? F8_W_SIGN : 0u));
}

static uint8_t f8_add(ik_machine *machine, uint8_t left, uint8_t right,
                      unsigned carry_in)
{
    unsigned wide = (unsigned)left + (unsigned)right + carry_in;
    unsigned carry6 = (((unsigned)left & 0x7fu) +
                       ((unsigned)right & 0x7fu) + carry_in) >> 7u;
    uint8_t result = (uint8_t)wide;
    uint8_t flags = f8_result_flags(result, carry6, wide >> 8u);
    machine->w = (uint8_t)((machine->w & (uint8_t)~F8_W_ALU) | flags);
    return result;
}

static void f8_logic_flags(ik_machine *machine, uint8_t result)
{
    uint8_t flags = (uint8_t)((result == 0u ? F8_W_ZERO : 0u) |
                              ((result & 0x80u) == 0u ? F8_W_SIGN : 0u));
    machine->w = (uint8_t)((machine->w & (uint8_t)~F8_W_ALU) | flags);
}

static uint8_t f8_decimal_add(ik_machine *machine, uint8_t left, uint8_t right)
{
    uint8_t raw = f8_add(machine, left, right, 0u);
    unsigned high = (unsigned)raw >> 4u;
    unsigned low = raw & 0x0fu;

    /* Fairchild §6.4 uses each digit's carry to undo the programmed
     * H'66' pre-adjust. Apply the corrections independently after the ALU
     * has recorded the binary addition's flags. */
    if ((machine->w & F8_W_CARRY) == 0u) high += 10u;
    if ((left & 0x0fu) + (right & 0x0fu) < 16u) low += 10u;
    return (uint8_t)(((high & 0x0fu) << 4u) | (low & 0x0fu));
}

static uint8_t f8_register_read(ik_machine *machine, uint8_t encoded)
{
    uint8_t reg = (uint8_t)(encoded & 0x0fu);
    uint8_t index = reg <= 0x0bu ? reg : (uint8_t)(machine->isar & 0x3fu);
    return machine->scratchpad[index];
}

static void f8_register_write(ik_machine *machine, uint8_t encoded, uint8_t value)
{
    uint8_t reg = (uint8_t)(encoded & 0x0fu);
    uint8_t index = reg <= 0x0bu ? reg : (uint8_t)(machine->isar & 0x3fu);
    machine->scratchpad[index] = value;
}

static void f8_register_advance(ik_machine *machine, uint8_t encoded)
{
    uint8_t reg = (uint8_t)(encoded & 0x0fu);
    if (reg == 0x0du) machine->isar = isar_increment_lower(machine->isar);
    if (reg == 0x0eu) machine->isar = isar_decrement_lower(machine->isar);
}

static uint32_t f8_instruction_cycles(const ik_machine *machine, uint8_t opcode)
{
    if (opcode == 0x2du || opcode == 0x2eu || opcode == 0x2fu ||
        ((opcode & 0x0fu) == 0x0fu &&
         ((opcode >= 0x30u && opcode <= 0x3fu) ||
          (opcode >= 0x40u && opcode <= 0x5fu) ||
          opcode >= 0xc0u))) {
        return 0u;
    }
    if (opcode == 0x16u || opcode == 0x17u) return 10u;
    /* Fairchild's instruction sequences use short (4 Phi) and long
     * (6 Phi) ROMC cycles. The counts include one instruction fetch. */
    if (opcode <= 0x07u || opcode == 0x0au || opcode == 0x0bu ||
        (opcode >= 0x12u && opcode <= 0x15u) || opcode == 0x18u ||
        opcode == 0x19u || opcode == 0x1eu || opcode == 0x1fu ||
        (opcode >= 0x40u && opcode <= 0x5eu) ||
        (opcode >= 0x60u && opcode <= 0x7fu) || opcode == 0x2bu ||
        (opcode >= 0xc0u && opcode <= 0xceu) ||
        (opcode >= 0xe0u && opcode <= 0xeeu) ||
        (opcode >= 0xf0u && opcode <= 0xfeu)) {
        return 4u;
    }
    if (opcode == 0x08u || opcode == 0x09u || (opcode >= 0x0cu && opcode <= 0x11u)) {
        return 16u;
    }
    if (opcode == 0x20u || (opcode >= 0x21u && opcode <= 0x25u) ||
        (opcode >= 0x88u && opcode <= 0x8eu)) {
        return 10u;
    }
    if (opcode == 0x26u || opcode == 0x27u ||
        (opcode >= 0xa2u && opcode <= 0xafu) ||
        (opcode >= 0xb2u && opcode <= 0xbfu)) {
        return 16u;
    }
    if (opcode == 0x28u) return 26u;
    if (opcode == 0x29u) return 22u;
    if (opcode == 0x2au) return 24u;
    if ((opcode >= 0x1au && opcode <= 0x1du) || opcode == 0x2cu) return 8u;
    if (opcode >= 0x30u && opcode <= 0x3eu) return 6u;
    if (opcode >= 0x80u && opcode <= 0x87u) {
        return (machine->w & opcode & 0x07u) != 0u ? 14u : 12u;
    }
    if (opcode == 0x8fu) return (machine->isar & 0x07u) == 7u ? 8u : 10u;
    if (opcode >= 0x90u && opcode <= 0x9fu) {
        return (machine->w & opcode & F8_W_ALU) == 0u ? 14u : 12u;
    }
    if (opcode == 0xa0u || opcode == 0xa1u || opcode == 0xb0u || opcode == 0xb1u) {
        return 8u;
    }
    if (opcode >= 0xd0u && opcode <= 0xdeu) return 8u;
    return 0u;
}

static uint8_t f8_read_port(ik_machine *machine, uint8_t port)
{
    if (is_console_port(port)) return read_port(machine, port);
    machine->last_input_value = 0xffu;
    return 0xffu;
}

static int f8_execute_instruction(ik_execution *execution, uint8_t opcode,
                                  uint32_t cycles, int *frame_done)
{
    ik_machine *machine = execution->machine;
    uint8_t operand;
    uint8_t output_port = 0u;
    int output_pending = 0;
    uint16_t word;
    int operand_ok;

    if (opcode <= 0x03u) {
        machine->accumulator = machine->scratchpad[12u + opcode];
    } else if (opcode <= 0x07u) {
        machine->scratchpad[12u + (opcode & 0x03u)] = machine->accumulator;
    } else if (opcode == 0x08u) {
        machine->scratchpad[12] = (uint8_t)(machine->pc1 >> 8u);
        machine->scratchpad[13] = (uint8_t)machine->pc1;
    } else if (opcode == 0x09u) {
        machine->pc1 = (uint16_t)(((uint16_t)machine->scratchpad[12] << 8u) |
                                  machine->scratchpad[13]);
    } else if (opcode == 0x0au) {
        machine->accumulator = machine->isar;
    } else if (opcode == 0x0bu) {
        machine->isar = (uint8_t)(machine->accumulator & 0x3fu);
    } else if (opcode == 0x0cu) {
        uint16_t target = (uint16_t)(((uint16_t)machine->scratchpad[12] << 8u) |
                                     machine->scratchpad[13]);
        machine->pc1 = machine->pc0;
        machine->pc0 = target;
    } else if (opcode == 0x0du) {
        machine->pc0 = (uint16_t)(((uint16_t)machine->scratchpad[14] << 8u) |
                                  machine->scratchpad[15]);
    } else if (opcode == 0x0eu) {
        machine->scratchpad[14] = (uint8_t)(machine->dc0 >> 8u);
        machine->scratchpad[15] = (uint8_t)machine->dc0;
    } else if (opcode == 0x0fu) {
        machine->dc0 = (uint16_t)(((uint16_t)machine->scratchpad[14] << 8u) |
                                  machine->scratchpad[15]);
    } else if (opcode == 0x10u) {
        machine->dc0 = (uint16_t)(((uint16_t)machine->scratchpad[10] << 8u) |
                                  machine->scratchpad[11]);
    } else if (opcode == 0x11u) {
        machine->scratchpad[10] = (uint8_t)(machine->dc0 >> 8u);
        machine->scratchpad[11] = (uint8_t)machine->dc0;
    } else if (opcode == 0x12u || opcode == 0x13u ||
               opcode == 0x14u || opcode == 0x15u) {
        unsigned shift = (opcode == 0x14u || opcode == 0x15u) ? 4u : 1u;
        if (opcode == 0x12u || opcode == 0x14u) {
            machine->accumulator = (uint8_t)(machine->accumulator >> shift);
        } else {
            machine->accumulator = (uint8_t)(machine->accumulator << shift);
        }
        f8_logic_flags(machine, machine->accumulator);
    } else if (opcode == 0x16u) {
        if (!romc_data_read(machine, &machine->accumulator)) {
            execution->result->stop_reason = IK_STOP_UNMAPPED_DATA;
            return 0;
        }
    } else if (opcode == 0x17u) {
        machine->dc0 = (uint16_t)(machine->dc0 + 1u);
    } else if (opcode == 0x18u) {
        machine->accumulator = (uint8_t)~machine->accumulator;
        f8_logic_flags(machine, machine->accumulator);
    } else if (opcode == 0x19u) {
        machine->accumulator = f8_add(machine, machine->accumulator, 0u,
                                     (machine->w & F8_W_CARRY) != 0u);
    } else if (opcode == 0x1au) {
        machine->w = (uint8_t)(machine->w & (uint8_t)~F8_W_ICB);
    } else if (opcode == 0x1bu) {
        machine->w = (uint8_t)(machine->w | F8_W_ICB);
    } else if (opcode == 0x1cu) {
        machine->pc0 = machine->pc1;
    } else if (opcode == 0x1du) {
        machine->w = (uint8_t)(machine->scratchpad[9] & 0x1fu);
    } else if (opcode == 0x1eu) {
        machine->scratchpad[9] = machine->w;
    } else if (opcode == 0x1fu) {
        machine->accumulator = f8_add(machine, machine->accumulator, 1u, 0u);
    } else if (opcode == 0x20u) {
        if (!romc_fetch(execution, &machine->accumulator)) return 0;
    } else if (opcode >= 0x21u && opcode <= 0x25u) {
        if (!romc_fetch(execution, &operand)) return 0;
        if (opcode == 0x21u) machine->accumulator &= operand;
        else if (opcode == 0x22u) machine->accumulator |= operand;
        else if (opcode == 0x23u) machine->accumulator ^= operand;
        else if (opcode == 0x24u) machine->accumulator = f8_add(machine, machine->accumulator, operand, 0u);
        else {
            (void)f8_add(machine, operand, (uint8_t)~machine->accumulator, 1u);
        }
        if (opcode >= 0x21u && opcode <= 0x23u) f8_logic_flags(machine, machine->accumulator);
    } else if (opcode == 0x26u || opcode == 0x27u) {
        if (!romc_fetch(execution, &operand)) return 0;
        if (opcode == 0x26u) {
            machine->accumulator = f8_read_port(machine, operand);
            f8_logic_flags(machine, machine->accumulator);
        } else {
            output_port = operand;
            output_pending = 1;
        }
    } else if (opcode == 0x28u || opcode == 0x29u || opcode == 0x2au) {
        word = fetch_word(execution, &operand_ok);
        if (!operand_ok) return 0;
        if (opcode == 0x28u) machine->pc1 = machine->pc0;
        if (opcode == 0x2au) {
            machine->dc0 = word;
        } else {
            machine->accumulator = (uint8_t)(word >> 8u);
            machine->pc0 = word;
        }
    } else if (opcode == 0x2bu) {
        /* NOP */
    } else if (opcode == 0x2cu) {
        uint16_t swap = machine->dc0;
        machine->dc0 = machine->dc1;
        machine->dc1 = swap;
    } else if (opcode >= 0x30u && opcode <= 0x3eu) {
        uint8_t value = f8_register_read(machine, opcode);
        value = f8_add(machine, value, 0xffu, 0u);
        f8_register_write(machine, opcode, value);
        f8_register_advance(machine, opcode);
    } else if (opcode >= 0x40u && opcode <= 0x4eu) {
        machine->accumulator = f8_register_read(machine, opcode);
        f8_register_advance(machine, opcode);
    } else if (opcode >= 0x50u && opcode <= 0x5eu) {
        f8_register_write(machine, opcode, machine->accumulator);
        f8_register_advance(machine, opcode);
    } else if (opcode >= 0x60u && opcode <= 0x67u) {
        machine->isar = (uint8_t)((machine->isar & 0x07u) | ((opcode & 0x07u) << 3u));
    } else if (opcode >= 0x68u && opcode <= 0x6fu) {
        machine->isar = (uint8_t)((machine->isar & 0x38u) | (opcode & 0x07u));
    } else if (opcode >= 0x70u && opcode <= 0x7fu) {
        machine->accumulator = (uint8_t)(opcode & 0x0fu);
    } else if (opcode >= 0x80u && opcode <= 0x87u) {
        if ((machine->w & opcode & 0x07u) != 0u) {
            if (!romc_branch_add(execution)) return 0;
        } else if (!romc_fetch(execution, &operand)) {
            return 0;
        }
    } else if (opcode >= 0x88u && opcode <= 0x8du) {
        if (!romc_data_read(machine, &operand)) {
            execution->result->stop_reason = IK_STOP_UNMAPPED_DATA;
            return 0;
        }
        if (opcode == 0x88u) machine->accumulator = f8_add(machine, machine->accumulator, operand, 0u);
        else if (opcode == 0x89u) machine->accumulator = f8_decimal_add(machine, machine->accumulator, operand);
        else if (opcode == 0x8au) machine->accumulator &= operand;
        else if (opcode == 0x8bu) machine->accumulator |= operand;
        else if (opcode == 0x8cu) machine->accumulator ^= operand;
        else (void)f8_add(machine, operand, (uint8_t)~machine->accumulator, 1u);
        if (opcode >= 0x8au && opcode <= 0x8cu) f8_logic_flags(machine, machine->accumulator);
    } else if (opcode == 0x8eu) {
        machine->dc0 = (uint16_t)((int32_t)machine->dc0 + signed_byte(machine->accumulator));
    } else if (opcode == 0x8fu) {
        if ((machine->isar & 0x07u) != 7u) {
            if (!romc_branch_add(execution)) return 0;
        } else if (!romc_fetch(execution, &operand)) {
            return 0;
        }
    } else if (opcode >= 0x90u && opcode <= 0x9fu) {
        if ((machine->w & opcode & F8_W_ALU) == 0u) {
            if (!romc_branch_add(execution)) return 0;
        } else if (!romc_fetch(execution, &operand)) {
            return 0;
        }
    } else if (opcode >= 0xa0u && opcode <= 0xafu) {
        machine->accumulator = f8_read_port(machine, (uint8_t)(opcode & 0x0fu));
        f8_logic_flags(machine, machine->accumulator);
    } else if (opcode >= 0xb0u && opcode <= 0xbfu) {
        output_port = (uint8_t)(opcode & 0x0fu);
        output_pending = 1;
    } else if (opcode >= 0xc0u && opcode <= 0xceu) {
        uint8_t value = f8_register_read(machine, opcode);
        machine->accumulator = f8_add(machine, machine->accumulator, value, 0u);
        f8_register_advance(machine, opcode);
    } else if (opcode >= 0xd0u && opcode <= 0xdeu) {
        uint8_t value = f8_register_read(machine, opcode);
        machine->accumulator = f8_decimal_add(machine, machine->accumulator, value);
        f8_register_advance(machine, opcode);
    } else if (opcode >= 0xe0u && opcode <= 0xeeu) {
        machine->accumulator ^= f8_register_read(machine, opcode);
        f8_logic_flags(machine, machine->accumulator);
        f8_register_advance(machine, opcode);
    } else if (opcode >= 0xf0u && opcode <= 0xfeu) {
        machine->accumulator &= f8_register_read(machine, opcode);
        f8_logic_flags(machine, machine->accumulator);
        f8_register_advance(machine, opcode);
    } else {
        execution->result->stop_reason = IK_STOP_ILLEGAL_OPCODE;
        return 0;
    }

    finish_instruction(machine, cycles);
    /* The external write latch changes at the I/O instruction's retirement
     * boundary. Earlier Phi periods still observe the previous device state. */
    if (output_pending && is_console_port(output_port)) {
        update_device_latch(machine, output_port, machine->accumulator);
    }
    machine->channel_f_frame_cycles += cycles;
    if (machine->channel_f_frame_cycles >= IK_CHANNEL_F_FRAME_CYCLES) {
        machine->channel_f_frame_cycles -= IK_CHANNEL_F_FRAME_CYCLES;
        render_frame(machine);
        complete_frame_audio(machine);
        machine->has_completed_frame = 1;
        *frame_done = 1;
    }
    return 1;
}

static void finish_instruction(ik_machine *machine, uint32_t cycles)
{
    if (!machine->original_profile) {
        machine->frame_phase_scaled += (uint64_t)cycles * 3u;
    }
    advance_audio_clock(machine, cycles);
}

static void complete_frame_audio(ik_machine *machine)
{
    uint64_t denominator = machine->original_profile ?
        IK_CHANNEL_F_CPU_CLOCK_NUMERATOR : IK_DIAGNOSTIC_FRAME_AUDIO_DENOMINATOR;
    uint64_t samples_per_frame_numerator = machine->original_profile ?
        IK_CHANNEL_F_AUDIO_CLOCK_NUMERATOR * IK_CHANNEL_F_FRAME_CYCLES :
        UINT64_C(48000) * UINT64_C(1001);
    uint64_t numerator = machine->audio_frame_remainder + samples_per_frame_numerator;
    size_t expected_count = (size_t)(numerator / denominator);
    size_t actual_count = machine->pending_audio_count;

    machine->audio_frame_remainder = numerator % denominator;
    if (actual_count > expected_count) {
        machine->audio_wave_phase = (uint8_t)((machine->audio_wave_phase + 128u -
            ((actual_count - expected_count) & 0x7fu)) & 0x7fu);
        actual_count = expected_count;
    } else {
        while (actual_count < expected_count) {
            int16_t sample = current_audio_sample(machine);
            machine->pending_audio[actual_count++] = sample;
            machine->audio_wave_phase = (uint8_t)((machine->audio_wave_phase + 1u) & 0x7fu);
        }
    }
    memcpy(machine->audio, machine->pending_audio,
           actual_count * sizeof(machine->audio[0]));
    machine->audio_count = actual_count;
    machine->pending_audio_count = 0u;
}

static int execute_instruction(ik_execution *execution, uint8_t opcode, int *frame_done)
{
    ik_machine *machine = execution->machine;
    uint8_t operand;
    uint16_t word;
    uint32_t cycles = instruction_cycles(opcode);
    int operand_ok;

    if (opcode == 0x28u || opcode == 0x29u) {
        word = fetch_word(execution, &operand_ok);
        if (!operand_ok) {
            return 0;
        }
        if (opcode == 0x28u) {
            machine->pc1 = machine->pc0;
        }
        machine->pc0 = word;
    } else if (opcode == 0x20u) {
        if (!romc_fetch(execution, &machine->accumulator)) {
            return 0;
        }
    } else if (opcode == 0x2au) {
        machine->dc0 = fetch_word(execution, &operand_ok);
        if (!operand_ok) {
            return 0;
        }
    } else if (opcode == 0x16u) {
        if (!romc_data_read(machine, &machine->accumulator)) {
            execution->result->stop_reason = IK_STOP_UNMAPPED_DATA;
            return 0;
        }
    } else if (opcode == 0x17u) {
        if (!machine->original_profile &&
            machine->dc0 >= IK_FIRMWARE_WINDOW_SIZE + IK_CARTRIDGE_WINDOW_SIZE) {
            execution->result->stop_reason = IK_STOP_UNMAPPED_DATA;
            return 0;
        }
        /* The ROMC store advances the counter. ROM does not latch the data. */
        machine->dc0 = (uint16_t)(machine->dc0 + 1u);
    } else if ((opcode & 0xf0u) == 0xa0u) {
        uint8_t port = (uint8_t)(opcode & 0x0fu);
        if (!is_console_port(port)) {
            execution->result->stop_reason = IK_STOP_ILLEGAL_OPCODE;
            return 0;
        }
        machine->accumulator = read_port(machine, port);
    } else if ((opcode & 0xf0u) == 0xb0u) {
        uint8_t port = (uint8_t)(opcode & 0x0fu);
        if (!is_console_port(port)) {
            execution->result->stop_reason = IK_STOP_ILLEGAL_OPCODE;
            return 0;
        }
        update_device_latch(machine, port, machine->accumulator);
    } else if (opcode == 0x26u || opcode == 0x27u) {
        if (!romc_fetch(execution, &operand)) {
            return 0;
        }
        if (opcode == 0x26u) {
            if (!is_console_port(operand)) {
                execution->result->stop_reason = IK_STOP_ILLEGAL_OPCODE;
                return 0;
            }
            machine->accumulator = read_port(machine, operand);
        } else if (is_console_port(operand)) {
            update_device_latch(machine, operand, machine->accumulator);
        } else {
            execution->result->stop_reason = IK_STOP_ILLEGAL_OPCODE;
            return 0;
        }
    } else if (opcode >= 0x60u && opcode <= 0x67u) {
        machine->isar = (uint8_t)((machine->isar & 0x07u) |
                                  ((opcode & 0x07u) << 3u));
    } else if (opcode >= 0x68u && opcode <= 0x6fu) {
        machine->isar = (uint8_t)((machine->isar & 0x38u) | (opcode & 0x07u));
    } else if (opcode >= 0x40u && opcode <= 0x4bu) {
        machine->accumulator = machine->scratchpad[opcode & 0x0fu];
    } else if (opcode == 0x4cu) {
        machine->accumulator = machine->scratchpad[machine->isar & 0x3fu];
    } else if (opcode == 0x4du) {
        machine->accumulator = machine->scratchpad[machine->isar & 0x3fu];
        machine->isar = isar_increment_lower(machine->isar);
    } else if (opcode == 0x4eu) {
        machine->accumulator = machine->scratchpad[machine->isar & 0x3fu];
        machine->isar = isar_decrement_lower(machine->isar);
    } else if (opcode >= 0x50u && opcode <= 0x5bu) {
        machine->scratchpad[opcode & 0x0fu] = machine->accumulator;
    } else if (opcode == 0x5cu) {
        machine->scratchpad[machine->isar & 0x3fu] = machine->accumulator;
    } else if (opcode == 0x5du) {
        machine->scratchpad[machine->isar & 0x3fu] = machine->accumulator;
        machine->isar = isar_increment_lower(machine->isar);
    } else if (opcode == 0x5eu) {
        machine->scratchpad[machine->isar & 0x3fu] = machine->accumulator;
        machine->isar = isar_decrement_lower(machine->isar);
    } else if (opcode == 0x21u) {
        if (!romc_fetch(execution, &operand)) {
            return 0;
        }
        machine->accumulator = (uint8_t)(machine->accumulator & operand);
    } else if (opcode == 0x13u) {
        machine->accumulator = (uint8_t)(machine->accumulator << 1u);
    } else if (opcode == 0x2bu) {
        /* NOP */
    } else {
        execution->result->stop_reason = IK_STOP_ILLEGAL_OPCODE;
        return 0;
    }

    finish_instruction(machine, cycles);
    if (!machine->original_profile &&
        machine->frame_phase_scaled >= IK_FRAME_CLOCKS_SCALED) {
        machine->frame_phase_scaled -= IK_FRAME_CLOCKS_SCALED;
        render_frame(machine);
        complete_frame_audio(machine);
        machine->has_completed_frame = 1;
        *frame_done = 1;
    }
    if (machine->original_profile) {
        machine->channel_f_frame_cycles += cycles;
        if (machine->channel_f_frame_cycles >= IK_CHANNEL_F_FRAME_CYCLES) {
            machine->channel_f_frame_cycles -= IK_CHANNEL_F_FRAME_CYCLES;
            render_frame(machine);
            complete_frame_audio(machine);
            machine->has_completed_frame = 1;
            *frame_done = 1;
        }
    }
    return 1;
}

ik_status ik_machine_create(ik_machine **out_machine, ik_allocator allocator)
{
    ik_machine *machine;

    if (out_machine == NULL) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    *out_machine = NULL;
    if ((allocator.allocate == NULL) != (allocator.release == NULL)) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (allocator.allocate == NULL) {
        allocator.allocate = default_allocate;
        allocator.release = default_release;
        allocator.context = NULL;
    }
    machine = (ik_machine *)allocator.allocate(allocator.context, sizeof(*machine));
    if (machine == NULL) {
        return IK_STATUS_OUT_OF_MEMORY;
    }
    memset(machine, 0, sizeof(*machine));
    machine->allocator = allocator;
    *out_machine = machine;
    return IK_STATUS_OK;
}

void ik_machine_destroy(ik_machine *machine)
{
    ik_allocator allocator;

    if (machine == NULL) {
        return;
    }
    allocator = machine->allocator;
    allocator.release(allocator.context, machine);
}

ik_status ik_machine_load(ik_machine *machine, const uint8_t *image, size_t image_size)
{
    if (machine == NULL || image == NULL) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (image_size != IK_IMAGE_SIZE || !valid_image_magic(image)) {
        return IK_STATUS_INVALID_IMAGE;
    }
    memcpy(machine->image, image, IK_IMAGE_SIZE);
    machine->original_profile = 0;
    machine->channel_f_cart_size = 0u;
    /* Media identity is derived only after the copy, so a refused load
     * leaves it untouched. */
    machine->state_media_crc[0] = ik_state_crc32(machine->image, IK_IMAGE_SIZE);
    machine->state_media_crc[1] = 0u;
    machine->state_media_crc[2] = 0u;
    machine->image_loaded = 1;
    machine->reset_complete = 0;
    machine->has_completed_frame = 0;
    return IK_STATUS_OK;
}

ik_status ik_machine_load_channel_f(ik_machine *machine,
                                    const ik_channel_f_media *media)
{
    if (machine == NULL || media == NULL || media->psu1.data == NULL ||
        media->psu2.data == NULL || media->psu1.size != IK_CHANNEL_F_FIRMWARE_SIZE ||
        media->psu2.size != IK_CHANNEL_F_FIRMWARE_SIZE ||
        (media->cart.size != 0u && media->cart.data == NULL) ||
        media->cart.size > IK_CHANNEL_F_MAX_CART_SIZE) {
        return IK_STATUS_INVALID_IMAGE;
    }
    memcpy(machine->channel_f_firmware, media->psu1.data, IK_CHANNEL_F_FIRMWARE_SIZE);
    memcpy(machine->channel_f_firmware + IK_CHANNEL_F_FIRMWARE_SIZE,
           media->psu2.data, IK_CHANNEL_F_FIRMWARE_SIZE);
    memset(machine->channel_f_cart, 0xff, sizeof(machine->channel_f_cart));
    if (media->cart.size != 0u) {
        memcpy(machine->channel_f_cart, media->cart.data, media->cart.size);
    }
    machine->channel_f_cart_size = media->cart.size;
    machine->original_profile = 1;
    /* Media identity is derived only after the copies, so a refused load
     * leaves it untouched. An empty socket is valid media with size 0. */
    machine->state_media_crc[0] = ik_state_crc32(machine->channel_f_firmware,
                                                 IK_CHANNEL_F_FIRMWARE_SIZE);
    machine->state_media_crc[1] = ik_state_crc32(
        machine->channel_f_firmware + IK_CHANNEL_F_FIRMWARE_SIZE,
        IK_CHANNEL_F_FIRMWARE_SIZE);
    machine->state_media_crc[2] = machine->channel_f_cart_size != 0u ?
        ik_state_crc32(machine->channel_f_cart, machine->channel_f_cart_size) : 0u;
    machine->image_loaded = 1;
    machine->reset_complete = 0;
    machine->has_completed_frame = 0;
    return IK_STATUS_OK;
}

ik_status ik_machine_cold_reset(ik_machine *machine)
{
    if (machine == NULL) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->image_loaded) {
        return IK_STATUS_INVALID_STATE;
    }
    memset(&machine->accumulator, 0,
           sizeof(*machine) - offsetof(struct ik_machine, accumulator));
    /* PSU port latches have no hardware reset value; choose a deterministic
     * diagnostic baseline and have the guest initialize them before use. */
    machine->reset_complete = 1;
    return IK_STATUS_OK;
}

ik_status ik_machine_set_input(ik_machine *machine, uint8_t pressed_mask)
{
    if (machine == NULL || (pressed_mask & (uint8_t)~IK_INPUT_BUTTON_MASK) != 0u) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->reset_complete) {
        return IK_STATUS_INVALID_STATE;
    }
    machine->input_pressed = pressed_mask;
    if (machine->original_profile) {
        machine->channel_f_input.right_hand_pressed = pressed_mask;
    }
    return IK_STATUS_OK;
}

ik_status ik_machine_set_channel_f_input(ik_machine *machine,
                                         const ik_channel_f_input *input)
{
    if (machine == NULL || input == NULL ||
        (input->panel_pressed & (uint8_t)~IK_CHANNEL_F_PANEL_BUTTON_MASK) != 0u) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->reset_complete) return IK_STATUS_INVALID_STATE;
    machine->channel_f_input = *input;
    machine->input_pressed = (uint8_t)(input->right_hand_pressed & IK_INPUT_BUTTON_MASK);
    return IK_STATUS_OK;
}

ik_status ik_machine_run(ik_machine *machine, uint64_t guest_cycle_budget,
                         ik_run_result *out_result)
{
    ik_run_result result;
    ik_execution execution;
    uint64_t consumed = 0u;
    int frame_done = 0;

    if (machine == NULL || out_result == NULL) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    memset(&result, 0, sizeof(result));
    result.status = IK_STATUS_OK;
    if (!machine->reset_complete) {
        result.status = IK_STATUS_INVALID_STATE;
        *out_result = result;
        return result.status;
    }
    execution.machine = machine;
    execution.result = &result;
    result.stop_reason = machine->fault;
    while (result.stop_reason == IK_STOP_NONE &&
           consumed < guest_cycle_budget && !frame_done) {
        uint8_t opcode;
        uint8_t peek;
        uint32_t cycles;

        if (!image_read(machine, machine->pc0, &peek)) {
            result.stop_reason = IK_STOP_UNMAPPED_FETCH;
            break;
        }
        cycles = machine->original_profile ?
            f8_instruction_cycles(machine, peek) : instruction_cycles(peek);
        if (cycles == 0u) {
            if (romc_fetch(&execution, &opcode)) {
                result.last_opcode = opcode;
                result.stop_reason = IK_STOP_ILLEGAL_OPCODE;
            }
            break;
        }
        if ((uint64_t)cycles > guest_cycle_budget - consumed) {
            result.stop_reason = IK_STOP_BUDGET;
            break;
        }
        if (!romc_fetch(&execution, &opcode)) {
            break;
        }
        result.last_opcode = opcode;
        if (machine->original_profile ?
            !f8_execute_instruction(&execution, opcode, cycles, &frame_done) :
            !execute_instruction(&execution, opcode, &frame_done)) {
            if (result.stop_reason == IK_STOP_NONE) {
                result.stop_reason = IK_STOP_ILLEGAL_OPCODE;
            }
            break;
        }
        consumed += cycles;
    }
    if (frame_done) {
        result.stop_reason = IK_STOP_FRAME;
        result.frame_completed = 1;
    } else if (result.stop_reason == IK_STOP_NONE) {
        result.stop_reason = IK_STOP_BUDGET;
    } else if (result.stop_reason != IK_STOP_BUDGET) {
        machine->fault = result.stop_reason;
    }
    result.guest_cycles = consumed;
    result.pc0 = machine->pc0;
    result.pc1 = machine->pc1;
    result.dc0 = machine->dc0;
    result.dc1 = machine->dc1;
    *out_result = result;
    return IK_STATUS_OK;
}

ik_status ik_machine_snapshot(const ik_machine *machine, ik_snapshot *out_snapshot)
{
    if (machine == NULL || out_snapshot == NULL) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    memset(out_snapshot, 0, sizeof(*out_snapshot));
    out_snapshot->image_loaded = machine->image_loaded;
    out_snapshot->reset_complete = machine->reset_complete;
    out_snapshot->accumulator = machine->accumulator;
    out_snapshot->w = machine->w;
    out_snapshot->isar = machine->isar;
    memcpy(out_snapshot->scratchpad, machine->scratchpad,
           sizeof(out_snapshot->scratchpad));
    out_snapshot->pc0 = machine->pc0;
    out_snapshot->pc1 = machine->pc1;
    out_snapshot->dc0 = machine->dc0;
    out_snapshot->dc1 = machine->dc1;
    out_snapshot->last_input_value = machine->last_input_value;
    out_snapshot->input_pressed = machine->input_pressed;
    out_snapshot->panel_pressed = machine->channel_f_input.panel_pressed;
    out_snapshot->right_hand_pressed = machine->channel_f_input.right_hand_pressed;
    out_snapshot->left_hand_pressed = machine->channel_f_input.left_hand_pressed;
    out_snapshot->tone_enabled = machine->tone_enabled;
    out_snapshot->tone_selector = machine->tone_selector;
    out_snapshot->completed_frame_available = machine->has_completed_frame;
    return IK_STATUS_OK;
}

ik_status ik_machine_video(const ik_machine *machine, uint8_t *pixels,
                           size_t capacity, ik_video_info *out_info)
{
    ik_video_info info;

    if (machine == NULL || pixels == NULL || out_info == NULL) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->reset_complete || !machine->has_completed_frame) {
        return IK_STATUS_INVALID_STATE;
    }
    if (capacity < (machine->original_profile ?
        (size_t)IK_CHANNEL_F_VIDEO_WIDTH * IK_CHANNEL_F_VIDEO_HEIGHT *
            IK_VIDEO_BYTES_PER_PIXEL : IK_VIDEO_BUFFER_SIZE)) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    memset(&info, 0, sizeof(info));
    info.format = IK_PIXEL_FORMAT_RGB24;
    info.width = machine->original_profile ? IK_CHANNEL_F_VIDEO_WIDTH : IK_VIDEO_WIDTH;
    info.height = machine->original_profile ? IK_CHANNEL_F_VIDEO_HEIGHT : IK_VIDEO_HEIGHT;
    info.pitch = (size_t)info.width * IK_VIDEO_BYTES_PER_PIXEL;
    info.byte_count = info.pitch * info.height;
    memcpy(pixels, machine->video, info.byte_count);
    *out_info = info;
    return IK_STATUS_OK;
}

ik_status ik_machine_audio(const ik_machine *machine, int16_t *samples,
                           size_t capacity, ik_audio_info *out_info)
{
    ik_audio_info info;

    if (machine == NULL || samples == NULL || out_info == NULL) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->reset_complete || !machine->has_completed_frame) {
        return IK_STATUS_INVALID_STATE;
    }
    if (capacity < machine->audio_count) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    memset(&info, 0, sizeof(info));
    info.sample_rate = IK_AUDIO_SAMPLE_RATE;
    info.channels = IK_AUDIO_CHANNELS;
    info.sample_count = machine->audio_count;
    memcpy(samples, machine->audio, machine->audio_count * sizeof(*samples));
    *out_info = info;
    return IK_STATUS_OK;
}

ik_status ik_machine_vram_read(const ik_machine *machine, uint8_t x, uint8_t y,
                               uint8_t *out_color)
{
    if (machine == NULL || out_color == NULL || x >= IK_VIDEO_WIDTH ||
        y >= IK_VIDEO_HEIGHT) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->reset_complete) {
        return IK_STATUS_INVALID_STATE;
    }
    *out_color = machine->vram[(size_t)y * IK_VIDEO_WIDTH + x];
    return IK_STATUS_OK;
}

/* ---- native save-state codec ---------------------------------------- */

#define IK_MACHINE_STATE_PAYLOAD_SIZE \
    (IK_MACHINE_STATE_SIZE - IK_MACHINE_STATE_HEADER_SIZE)
#define IK_STATE_AUDIO_GROUP_BYTES (2u + IK_AUDIO_MAX_SAMPLES_PER_FRAME * 2u)

/* Header field offsets, from the format contract. The reserve ranges are
 * 21-23 and 44-63. */
#define IK_STATE_OFF_VERSION 8u
#define IK_STATE_OFF_HEADER_SIZE 10u
#define IK_STATE_OFF_TOTAL_SIZE 12u
#define IK_STATE_OFF_BEHAVIOUR 16u
#define IK_STATE_OFF_PROFILE 20u
#define IK_STATE_OFF_CART_SIZE 24u
#define IK_STATE_OFF_MEDIA_CRC 28u
#define IK_STATE_OFF_STATE_CRC 40u
#define IK_STATE_RESERVED_FIRST 21u
#define IK_STATE_RESERVED_SECOND 44u
/* Payload offsets used by checks that span fields. */
#define IK_STATE_PAYLOAD_TONE_ENABLED 8281u
#define IK_STATE_PAYLOAD_TONE_SELECTOR 8282u

static const uint8_t ik_state_magic[8] = {
    0x8bu, (uint8_t)'I', (uint8_t)'K', (uint8_t)'S',
    0x0du, 0x0au, 0x1au, 0x00u
};

static int ik_state_clock_phase_ok(const ik_machine *machine, uint64_t value)
{
    return value < (machine->original_profile ? IK_CHANNEL_F_CPU_CLOCK_NUMERATOR
                                              : IK_AUDIO_CLOCK_DENOMINATOR);
}

static int ik_state_frame_remainder_ok(const ik_machine *machine,
                                       uint64_t value)
{
    /* The diagnostic bound must stay below 60000: a crafted remainder in
     * 60000..1999999 would let the next frame compute up to 834 samples and
     * write past pending_audio's 801 entries. */
    return value < (machine->original_profile ? IK_CHANNEL_F_CPU_CLOCK_NUMERATOR
                                              : IK_DIAGNOSTIC_FRAME_AUDIO_DENOMINATOR);
}

/* One ordered field list drives encode, decode and validation. It is split
 * at the audio groups because those are count-dependent: only `count` samples
 * are serialized and the rest of each group is zero-filled. */
#define IK_STATE_FIELDS_BEFORE_AUDIO(XS, XB) \
    XS(uint8_t, accumulator, 1u, 1, (uint64_t)machine->accumulator) \
    XS(uint8_t, w, 1u, value <= 0x1fu, (uint64_t)machine->w) \
    XS(uint8_t, isar, 1u, value <= 0x3fu, (uint64_t)machine->isar) \
    XB(uint8_t, scratchpad, IK_SCRATCHPAD_SIZE, 1) \
    XS(uint16_t, pc0, 2u, 1, (uint64_t)machine->pc0) \
    XS(uint16_t, pc1, 2u, 1, (uint64_t)machine->pc1) \
    XS(uint16_t, dc0, 2u, 1, (uint64_t)machine->dc0) \
    XS(uint16_t, dc1, 2u, 1, (uint64_t)machine->dc1) \
    XB(uint8_t, port_latches, 6u, 1) \
    XS(uint8_t, input_pressed, 1u, value <= 0x3fu, \
       (uint64_t)machine->input_pressed) \
    XS(uint8_t, channel_f_input.panel_pressed, 1u, value <= 0x0fu, \
       (uint64_t)machine->channel_f_input.panel_pressed) \
    XS(uint8_t, channel_f_input.right_hand_pressed, 1u, 1, \
       (uint64_t)machine->channel_f_input.right_hand_pressed) \
    XS(uint8_t, channel_f_input.left_hand_pressed, 1u, 1, \
       (uint64_t)machine->channel_f_input.left_hand_pressed) \
    XS(uint8_t, last_input_value, 1u, 1, (uint64_t)machine->last_input_value) \
    XB(uint8_t, vram, IK_VIDEO_WIDTH * IK_VIDEO_HEIGHT, value <= 3u) \
    XS(uint8_t, x_latch, 1u, value <= 0x7fu, (uint64_t)machine->x_latch) \
    XS(uint8_t, y_latch, 1u, value <= 0x3fu, (uint64_t)machine->y_latch) \
    XS(uint8_t, color_latch, 1u, value <= 3u, (uint64_t)machine->color_latch) \
    XS(int, tone_enabled, 1u, value <= 1u, (uint64_t)machine->tone_enabled) \
    XS(uint8_t, tone_selector, 1u, value <= 3u, \
       (uint64_t)machine->tone_selector) \
    XS(uint16_t, channel_f_tone_phase, 2u, value < IK_CHANNEL_F_TONE_CYCLE_PHI, \
       (uint64_t)machine->channel_f_tone_phase) \
    XS(uint64_t, tone_envelope_remaining, 8u, value <= IK_CHANNEL_F_TONE_DECAY_PHI, machine->tone_envelope_remaining) \
    XS(uint64_t, frame_phase_scaled, 8u, value < IK_FRAME_CLOCKS_SCALED, \
       machine->frame_phase_scaled) \
    XS(uint64_t, channel_f_frame_cycles, 8u, value < IK_CHANNEL_F_FRAME_CYCLES, \
       machine->channel_f_frame_cycles) \
    XS(uint64_t, audio_clock_phase, 8u, \
       ik_state_clock_phase_ok(machine, value), machine->audio_clock_phase) \
    XS(uint64_t, audio_frame_remainder, 8u, \
       ik_state_frame_remainder_ok(machine, value), \
       machine->audio_frame_remainder) \
    XS(uint8_t, audio_wave_phase, 1u, value <= 0x7fu, \
       (uint64_t)machine->audio_wave_phase) \
    XB(uint8_t, video, IK_VIDEO_BUFFER_SIZE, 1)

#define IK_STATE_FIELDS_AFTER_AUDIO(XS, XB) \
    XS(int, has_completed_frame, 1u, value <= 1u, \
       (uint64_t)machine->has_completed_frame) \
    XS(ik_stop_reason, fault, 1u, \
       (value == (uint64_t)IK_STOP_NONE || \
        value == (uint64_t)IK_STOP_ILLEGAL_OPCODE || \
        value == (uint64_t)IK_STOP_UNMAPPED_FETCH || \
        value == (uint64_t)IK_STOP_UNMAPPED_DATA), (uint64_t)machine->fault)

#define IK_STATE_FIELD_LIST(XS, XB) \
    IK_STATE_FIELDS_BEFORE_AUDIO(XS, XB) \
    IK_STATE_FIELDS_AFTER_AUDIO(XS, XB)

#define IK_STATE_SUM_FIELD(ctype, member, bytes, rule, write_expr) + (bytes)
#define IK_STATE_SUM_BLOCK(ctype, member, bytes, rule) + (bytes)
_Static_assert(IK_MACHINE_STATE_HEADER_SIZE == 64u,
               "state header size changed");
_Static_assert(IK_MACHINE_STATE_PAYLOAD_SIZE == 36112u,
               "state payload size changed: bump the format version");
_Static_assert(0 IK_STATE_FIELD_LIST(IK_STATE_SUM_FIELD, IK_STATE_SUM_BLOCK) +
                   2u * IK_STATE_AUDIO_GROUP_BYTES ==
               IK_MACHINE_STATE_PAYLOAD_SIZE,
               "state field list does not cover the pinned payload size");
#undef IK_STATE_SUM_FIELD
#undef IK_STATE_SUM_BLOCK

/* The serialized run-state region of the struct: everything from `accumulator`
 * through `fault`. The struct extent is platform-dependent because of the
 * allocator and size_t members, so pin this region rather than sizeof(struct).
 * 36152 is the LP64/LLP64 value for the project's 64-bit targets with
 * state_media_crc[3] immediately after image_loaded. A different value is a
 * format-version decision: update the codec and bump the version, never the
 * number. Every real member of this region is generated from
 * IK_STATE_FIELD_LIST (asserted below), so a field added at a new position
 * grows this extent; every alignment hole is a named ik_state_pad_* member.
 * The only fixed-size way to add a real field is to reclaim a named pad, which
 * requires editing the explicit pad list, never silently widening this
 * extent. */
#define IK_STATE_REGION_BEGIN offsetof(struct ik_machine, accumulator)
#define IK_STATE_REGION_END \
    (offsetof(struct ik_machine, fault) + \
     sizeof(((struct ik_machine *)0)->fault))
#define IK_STATE_REGION_BYTES (IK_STATE_REGION_END - IK_STATE_REGION_BEGIN)
_Static_assert(IK_STATE_REGION_BYTES == 36152u,
               "serialized region changed: update the codec and bump the format version");

/* Every listed field must live inside the serialized region. This catches a
 * list entry added for a member declared outside [accumulator, fault). */
#define IK_STATE_ASSERT_IN_REGION(ctype, member, bytes, rule, write_expr) \
    _Static_assert(offsetof(struct ik_machine, member) >= IK_STATE_REGION_BEGIN && \
                   offsetof(struct ik_machine, member) + (bytes) <= \
                       IK_STATE_REGION_END, \
                   "state field list entry lies outside the serialized region: " \
                   #member);
#define IK_STATE_ASSERT_IN_REGION_BLOCK(ctype, member, bytes, rule) \
    IK_STATE_ASSERT_IN_REGION(ctype, member, bytes, rule, 0)
IK_STATE_FIELD_LIST(IK_STATE_ASSERT_IN_REGION, IK_STATE_ASSERT_IN_REGION_BLOCK)
#undef IK_STATE_ASSERT_IN_REGION
#undef IK_STATE_ASSERT_IN_REGION_BLOCK

/* Every byte of [accumulator, fault) is accounted for by construction. Real
 * members are generated from IK_STATE_FIELD_LIST, so a field cannot be added
 * to the region without also appearing in the field list (and therefore being
 * serialized). The only hand-maintained lists are the count-dependent audio
 * groups, which the field list deliberately leaves out, and the explicit
 * ik_state_pad_* members. The sum of all three equals the region extent,
 * proving the region has no implicit padding left for an unlisted field to
 * hide in. */
#define IK_STATE_LAYOUT_SIZE(member) \
    + sizeof(((struct ik_machine *)0)->member)
/* Real members are emitted straight from the field list: there is no separate
 * hand-written list of real members to forget to update. */
#define IK_STATE_LAYOUT_FIELD(ctype, member, bytes, rule, write_expr) \
    IK_STATE_LAYOUT_SIZE(member)
#define IK_STATE_LAYOUT_BLOCK(ctype, member, bytes, rule) \
    IK_STATE_LAYOUT_SIZE(member)
/* The audio groups are count-dependent: only `count` samples are serialized,
 * so they are not individual entries in IK_STATE_FIELD_LIST. */
#define IK_STATE_AUDIO_GROUP_MEMBERS(M) \
    M(audio) \
    M(audio_count) \
    M(pending_audio) \
    M(pending_audio_count)
/* Explicit alignment pads only. Never list a serialized field here: a real
 * field must go through IK_STATE_FIELD_LIST so the codec carries it. The type
 * assert below rejects a typed field (an int, a uint16_t, ...) parked in a pad
 * slot, which is what a same-size in-place reclamation looks like. */
#define IK_STATE_PAD_MEMBERS(M) \
    M(ik_state_pad_scratchpad_align) \
    M(ik_state_pad_color_align) \
    M(ik_state_pad_tone_selector_align) \
    M(ik_state_pad_tone_phase_align) \
    M(ik_state_pad_video_align) \
    M(ik_state_pad_audio_count_align) \
    M(ik_state_pad_pending_audio_count_align)
#define IK_STATE_LAYOUT_MEMBERS(M) \
    IK_STATE_FIELD_LIST(IK_STATE_LAYOUT_FIELD, IK_STATE_LAYOUT_BLOCK) \
    IK_STATE_AUDIO_GROUP_MEMBERS(M) \
    IK_STATE_PAD_MEMBERS(M)
_Static_assert(0 IK_STATE_LAYOUT_MEMBERS(IK_STATE_LAYOUT_SIZE) ==
                   IK_STATE_REGION_BYTES,
               "serialized region has implicit padding: name it with an "
               "ik_state_pad_* member so a new field cannot hide in it");
#define IK_STATE_ASSERT_PAD_TYPE(member) \
    _Static_assert(_Generic(&((struct ik_machine *)0)->member, \
                            unsigned char (*)[sizeof(((struct ik_machine *)0)->member)]: 1, \
                            default: 0), \
                   "serialized pad member is not a byte array: a real field " \
                   "must go through IK_STATE_FIELD_LIST");
IK_STATE_PAD_MEMBERS(IK_STATE_ASSERT_PAD_TYPE)
#undef IK_STATE_ASSERT_PAD_TYPE
#undef IK_STATE_LAYOUT_MEMBERS
#undef IK_STATE_PAD_MEMBERS
#undef IK_STATE_AUDIO_GROUP_MEMBERS
#undef IK_STATE_LAYOUT_BLOCK
#undef IK_STATE_LAYOUT_FIELD
#undef IK_STATE_LAYOUT_SIZE

static void ik_state_put_le(uint8_t *out, uint64_t value, size_t bytes)
{
    size_t index;

    for (index = 0u; index < bytes; ++index) {
        out[index] = (uint8_t)(value >> (8u * index));
    }
}

static uint64_t ik_state_get_le(const uint8_t *in, size_t bytes)
{
    uint64_t value = 0u;
    size_t index;

    for (index = 0u; index < bytes; ++index) {
        value |= (uint64_t)in[index] << (8u * index);
    }
    return value;
}

static int16_t ik_state_get_sample(const uint8_t *in)
{
    uint32_t raw = (uint32_t)ik_state_get_le(in, 2u);

    return raw <= 0x7fffu ? (int16_t)raw : (int16_t)((int32_t)raw - 65536);
}

static uint32_t ik_state_checksum(const uint8_t *state)
{
    static const uint8_t zero_crc[4] = {0u, 0u, 0u, 0u};
    uint32_t crc = UINT32_C(0xffffffff);

    crc = ik_state_crc_accumulate(crc, state, IK_STATE_OFF_STATE_CRC);
    crc = ik_state_crc_accumulate(crc, zero_crc, sizeof(zero_crc));
    crc = ik_state_crc_accumulate(
        crc, state + IK_STATE_OFF_STATE_CRC + 4u,
        IK_MACHINE_STATE_SIZE - IK_STATE_OFF_STATE_CRC - 4u);
    return ~crc;
}

static void ik_state_encode_payload(uint8_t *out, const ik_machine *machine)
{
    size_t offset = 0u;
    size_t index;

#define XS(ctype, member, bytes, rule, write_expr) \
    ik_state_put_le(out + offset, (uint64_t)(write_expr), (bytes)); \
    offset += (bytes);
#define XB(ctype, member, bytes, rule) \
    memcpy(out + offset, machine->member, (bytes)); \
    offset += (bytes);
    IK_STATE_FIELDS_BEFORE_AUDIO(XS, XB)
#undef XS
#undef XB

    ik_state_put_le(out + offset, (uint64_t)machine->audio_count, 2u);
    offset += 2u;
    for (index = 0u; index < IK_AUDIO_MAX_SAMPLES_PER_FRAME; ++index) {
        int16_t sample = index < machine->audio_count ? machine->audio[index] : 0;
        ik_state_put_le(out + offset, (uint64_t)(uint16_t)sample, 2u);
        offset += 2u;
    }
    ik_state_put_le(out + offset, (uint64_t)machine->pending_audio_count, 2u);
    offset += 2u;
    for (index = 0u; index < IK_AUDIO_MAX_SAMPLES_PER_FRAME; ++index) {
        int16_t sample = index < machine->pending_audio_count ?
            machine->pending_audio[index] : 0;
        ik_state_put_le(out + offset, (uint64_t)(uint16_t)sample, 2u);
        offset += 2u;
    }

#define XS(ctype, member, bytes, rule, write_expr) \
    ik_state_put_le(out + offset, (uint64_t)(write_expr), (bytes)); \
    offset += (bytes);
#define XB(ctype, member, bytes, rule) \
    memcpy(out + offset, machine->member, (bytes)); \
    offset += (bytes);
    IK_STATE_FIELDS_AFTER_AUDIO(XS, XB)
#undef XS
#undef XB
}

static int ik_state_validate_payload(const uint8_t *payload,
                                     const ik_machine *machine)
{
    size_t offset = 0u;
    size_t count;

#define XS(ctype, member, bytes, rule, write_expr) \
    do { \
        uint64_t value = ik_state_get_le(payload + offset, (bytes)); \
        (void)value; \
        if (!(rule)) { return 0; } \
        offset += (bytes); \
    } while (0);
#define XB(ctype, member, bytes, rule) \
    do { \
        size_t index_; \
        for (index_ = 0u; index_ < (bytes); ++index_) { \
            uint64_t value = payload[offset + index_]; \
            (void)value; \
            if (!(rule)) { return 0; } \
        } \
        offset += (bytes); \
    } while (0);
    IK_STATE_FIELDS_BEFORE_AUDIO(XS, XB)
#undef XS
#undef XB

    if (machine->original_profile &&
        (ik_state_get_le(payload + IK_STATE_PAYLOAD_TONE_ENABLED, 1u) != 0u) !=
        (ik_state_get_le(payload + IK_STATE_PAYLOAD_TONE_SELECTOR, 1u) != 0u)) {
        return 0;
    }

    count = (size_t)ik_state_get_le(payload + offset, 2u);
    if (count > IK_AUDIO_MAX_SAMPLES_PER_FRAME) {
        return 0;
    }
    offset += IK_STATE_AUDIO_GROUP_BYTES;
    count = (size_t)ik_state_get_le(payload + offset, 2u);
    if (count > IK_AUDIO_MAX_SAMPLES_PER_FRAME) {
        return 0;
    }
    offset += IK_STATE_AUDIO_GROUP_BYTES;

#define XS(ctype, member, bytes, rule, write_expr) \
    do { \
        uint64_t value = ik_state_get_le(payload + offset, (bytes)); \
        (void)value; \
        if (!(rule)) { return 0; } \
        offset += (bytes); \
    } while (0);
#define XB(ctype, member, bytes, rule) \
    do { \
        size_t index_; \
        for (index_ = 0u; index_ < (bytes); ++index_) { \
            uint64_t value = payload[offset + index_]; \
            (void)value; \
            if (!(rule)) { return 0; } \
        } \
        offset += (bytes); \
    } while (0);
    IK_STATE_FIELDS_AFTER_AUDIO(XS, XB)
#undef XS
#undef XB

    /* The _Static_assert above (IK_STATE_FIELD_LIST plus the two audio
     * groups equals IK_MACHINE_STATE_PAYLOAD_SIZE) owns this invariant: the
     * assert sums the exact `bytes` values the walk advances by, so no
     * field-list edit can preserve the sum yet make this comparison fail.
     * The compare is therefore provably redundant today; it is retained
     * deliberately as a cheap safety net for changes that bypass the field
     * list entirely. */
    return offset == IK_MACHINE_STATE_PAYLOAD_SIZE;
}

static void ik_state_decode_payload(const uint8_t *payload,
                                    ik_machine *machine)
{
    size_t offset = 0u;
    size_t index;
    size_t count;

#define XS(ctype, member, bytes, rule, write_expr) \
    machine->member = (ctype)ik_state_get_le(payload + offset, (bytes)); \
    offset += (bytes);
#define XB(ctype, member, bytes, rule) \
    memcpy(machine->member, payload + offset, (bytes)); \
    offset += (bytes);
    IK_STATE_FIELDS_BEFORE_AUDIO(XS, XB)
#undef XS
#undef XB

    count = (size_t)ik_state_get_le(payload + offset, 2u);
    offset += 2u;
    for (index = 0u; index < IK_AUDIO_MAX_SAMPLES_PER_FRAME; ++index) {
        machine->audio[index] = index < count ?
            ik_state_get_sample(payload + offset) : 0;
        offset += 2u;
    }
    machine->audio_count = count;
    count = (size_t)ik_state_get_le(payload + offset, 2u);
    offset += 2u;
    for (index = 0u; index < IK_AUDIO_MAX_SAMPLES_PER_FRAME; ++index) {
        machine->pending_audio[index] = index < count ?
            ik_state_get_sample(payload + offset) : 0;
        offset += 2u;
    }
    machine->pending_audio_count = count;

#define XS(ctype, member, bytes, rule, write_expr) \
    machine->member = (ctype)ik_state_get_le(payload + offset, (bytes)); \
    offset += (bytes);
#define XB(ctype, member, bytes, rule) \
    memcpy(machine->member, payload + offset, (bytes)); \
    offset += (bytes);
    IK_STATE_FIELDS_AFTER_AUDIO(XS, XB)
#undef XS
#undef XB
}

size_t ik_machine_state_size(const ik_machine *machine)
{
    if (machine == NULL || !machine->image_loaded) {
        return 0u;
    }
    return (size_t)IK_MACHINE_STATE_SIZE;
}

ik_status ik_machine_state_save(const ik_machine *machine, void *data,
                                size_t capacity)
{
    uint8_t *out = (uint8_t *)data;
    uint32_t checksum;

    if (machine == NULL || data == NULL || capacity < IK_MACHINE_STATE_SIZE) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->reset_complete) {
        return IK_STATUS_INVALID_STATE;
    }

    /* Writes exactly IK_MACHINE_STATE_SIZE bytes: a larger caller buffer's
     * tail is untouched, and every reserved byte starts zero. */
    memset(out, 0, IK_MACHINE_STATE_SIZE);
    memcpy(out, ik_state_magic, sizeof(ik_state_magic));
    ik_state_put_le(out + IK_STATE_OFF_VERSION,
                    IK_MACHINE_STATE_FORMAT_VERSION, 2u);
    ik_state_put_le(out + IK_STATE_OFF_HEADER_SIZE,
                    IK_MACHINE_STATE_HEADER_SIZE, 2u);
    ik_state_put_le(out + IK_STATE_OFF_TOTAL_SIZE, IK_MACHINE_STATE_SIZE, 4u);
    ik_state_put_le(out + IK_STATE_OFF_BEHAVIOUR, IK_BEHAVIOUR_REVISION, 4u);
    out[IK_STATE_OFF_PROFILE] = (uint8_t)(machine->original_profile ? 1u : 0u);
    ik_state_put_le(out + IK_STATE_OFF_CART_SIZE,
                    (uint64_t)machine->channel_f_cart_size, 4u);
    ik_state_put_le(out + IK_STATE_OFF_MEDIA_CRC,
                    (uint64_t)machine->state_media_crc[0], 4u);
    ik_state_put_le(out + IK_STATE_OFF_MEDIA_CRC + 4u,
                    (uint64_t)machine->state_media_crc[1], 4u);
    ik_state_put_le(out + IK_STATE_OFF_MEDIA_CRC + 8u,
                    (uint64_t)machine->state_media_crc[2], 4u);
    ik_state_encode_payload(out + IK_MACHINE_STATE_HEADER_SIZE, machine);
    checksum = ik_state_checksum(out);
    ik_state_put_le(out + IK_STATE_OFF_STATE_CRC, (uint64_t)checksum, 4u);
    return IK_STATUS_OK;
}

ik_status ik_machine_state_load(ik_machine *machine, const void *data,
                                size_t size)
{
    const uint8_t *in = (const uint8_t *)data;
    size_t index;

    if (machine == NULL || data == NULL || size != IK_MACHINE_STATE_SIZE) {
        return IK_STATUS_INVALID_ARGUMENT;
    }
    if (!machine->reset_complete) {
        return IK_STATUS_INVALID_STATE;
    }

    /* Format checks: magic, format version, header size, total size and the
     * two reserved ranges. The behaviour revision is recorded, not refused. */
    if (memcmp(in, ik_state_magic, sizeof(ik_state_magic)) != 0 ||
        ik_state_get_le(in + IK_STATE_OFF_VERSION, 2u) !=
            IK_MACHINE_STATE_FORMAT_VERSION ||
        ik_state_get_le(in + IK_STATE_OFF_HEADER_SIZE, 2u) !=
            IK_MACHINE_STATE_HEADER_SIZE ||
        ik_state_get_le(in + IK_STATE_OFF_TOTAL_SIZE, 4u) !=
            IK_MACHINE_STATE_SIZE) {
        return IK_STATUS_STATE_FORMAT;
    }
    for (index = IK_STATE_RESERVED_FIRST; index < 24u; ++index) {
        if (in[index] != 0u) {
            return IK_STATUS_STATE_FORMAT;
        }
    }
    for (index = IK_STATE_RESERVED_SECOND;
         index < IK_MACHINE_STATE_HEADER_SIZE; ++index) {
        if (in[index] != 0u) {
            return IK_STATUS_STATE_FORMAT;
        }
    }

    /* Media identity: profile, cart size and the three CRC-32 words. */
    if (in[IK_STATE_OFF_PROFILE] !=
            (uint8_t)(machine->original_profile ? 1u : 0u) ||
        ik_state_get_le(in + IK_STATE_OFF_CART_SIZE, 4u) !=
            (uint64_t)machine->channel_f_cart_size ||
        ik_state_get_le(in + IK_STATE_OFF_MEDIA_CRC, 4u) !=
            (uint64_t)machine->state_media_crc[0] ||
        ik_state_get_le(in + IK_STATE_OFF_MEDIA_CRC + 4u, 4u) !=
            (uint64_t)machine->state_media_crc[1] ||
        ik_state_get_le(in + IK_STATE_OFF_MEDIA_CRC + 8u, 4u) !=
            (uint64_t)machine->state_media_crc[2]) {
        return IK_STATUS_STATE_MEDIA;
    }

    if (ik_state_get_le(in + IK_STATE_OFF_STATE_CRC, 4u) !=
        (uint64_t)ik_state_checksum(in)) {
        return IK_STATUS_STATE_CORRUPT;
    }

    /* Validate every ranged field before the first mutation so a refusal
     * leaves the machine byte-identical. */
    if (!ik_state_validate_payload(in + IK_MACHINE_STATE_HEADER_SIZE,
                                   machine)) {
        return IK_STATUS_STATE_CORRUPT;
    }

    ik_state_decode_payload(in + IK_MACHINE_STATE_HEADER_SIZE, machine);
    return IK_STATUS_OK;
}

const char *ik_status_name(ik_status status)
{
    switch (status) {
    case IK_STATUS_OK: return "ok";
    case IK_STATUS_INVALID_ARGUMENT: return "invalid_argument";
    case IK_STATUS_INVALID_STATE: return "invalid_state";
    case IK_STATUS_INVALID_IMAGE: return "invalid_image";
    case IK_STATUS_OUT_OF_MEMORY: return "out_of_memory";
    case IK_STATUS_IO_ERROR: return "io_error";
    case IK_STATUS_STATE_FORMAT: return "state_format";
    case IK_STATUS_STATE_MEDIA: return "state_media";
    case IK_STATUS_STATE_CORRUPT: return "state_corrupt";
    default: return "unknown_status";
    }
}

const char *ik_stop_reason_name(ik_stop_reason reason)
{
    switch (reason) {
    case IK_STOP_NONE: return "none";
    case IK_STOP_BUDGET: return "budget";
    case IK_STOP_FRAME: return "frame";
    case IK_STOP_ILLEGAL_OPCODE: return "illegal_opcode";
    case IK_STOP_UNMAPPED_FETCH: return "unmapped_fetch";
    case IK_STOP_UNMAPPED_DATA: return "unmapped_data";
    default: return "unknown_stop";
    }
}
