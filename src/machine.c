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

struct ik_machine {
    ik_allocator allocator;
    uint8_t image[IK_IMAGE_SIZE];
    uint8_t channel_f_firmware[2u * IK_CHANNEL_F_FIRMWARE_SIZE];
    uint8_t channel_f_cart[IK_CHANNEL_F_MAX_CART_SIZE];
    size_t channel_f_cart_size;
    int original_profile;
    int image_loaded;
    int reset_complete;
    uint8_t accumulator;
    uint8_t w;
    uint8_t isar;
    uint8_t scratchpad[IK_SCRATCHPAD_SIZE];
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
    int tone_enabled;
    uint8_t tone_selector;
    uint16_t channel_f_tone_phase;
    uint64_t tone_envelope_remaining;
    uint64_t frame_phase_scaled;
    uint64_t channel_f_frame_cycles;
    uint64_t audio_clock_phase;
    uint64_t audio_frame_remainder;
    uint8_t audio_wave_phase;
    uint8_t video[IK_VIDEO_BUFFER_SIZE];
    int16_t audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    size_t audio_count;
    int16_t pending_audio[IK_AUDIO_MAX_SAMPLES_PER_FRAME];
    size_t pending_audio_count;
    int has_completed_frame;
};

typedef struct ik_execution {
    ik_machine *machine;
    ik_run_result *result;
} ik_execution;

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
    {
        int32_t signed_displacement = displacement < 0x80u ?
            (int32_t)displacement : (int32_t)displacement - 256;
        machine->pc0 = (uint16_t)((int32_t)address + signed_displacement);
    }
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
            machine->tone_envelope_remaining = machine->tone_enabled ?
                IK_CHANNEL_F_TONE_DECAY_PHI : 0u;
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
        }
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
        {0u, 0u, 0u}, {192u, 192u, 192u},
        {96u, 192u, 255u}, {128u, 255u, 128u}
    };
    static const uint8_t channel_f_foreground[4][3] = {
        {0u, 0u, 0u}, {0u, 0u, 255u}, {255u, 0u, 0u}, {0u, 255u, 0u}
    };
    size_t i;

    if (machine->original_profile) {
        uint32_t y;
        for (y = 0u; y < IK_CHANNEL_F_VIDEO_HEIGHT; ++y) {
            size_t row = (size_t)(y + IK_CHANNEL_F_VIDEO_Y) * IK_VIDEO_WIDTH;
            uint8_t background_mode = (uint8_t)((machine->vram[row + 125u] & 0x01u) |
                ((machine->vram[row + 126u] & 0x01u) << 1u));
            uint32_t x;
            for (x = 0u; x < IK_CHANNEL_F_VIDEO_WIDTH; ++x) {
                uint8_t color = machine->vram[(size_t)(y + IK_CHANNEL_F_VIDEO_Y) *
                    IK_VIDEO_WIDTH + x + IK_CHANNEL_F_VIDEO_X];
                size_t pixel = ((size_t)y * IK_CHANNEL_F_VIDEO_WIDTH + x) *
                               IK_VIDEO_BYTES_PER_PIXEL;
                const uint8_t *rgb = color == 0u ? channel_f_background[background_mode] :
                                                   channel_f_foreground[color];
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
    F8_W_ICB = 0x01u,
    F8_W_OVERFLOW = 0x02u,
    F8_W_ZERO = 0x04u,
    F8_W_CARRY = 0x08u,
    F8_W_SIGN = 0x10u,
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
    unsigned wide = (unsigned)left + (unsigned)right;
    unsigned carry6 = (((unsigned)left & 0x7fu) +
                       ((unsigned)right & 0x7fu)) >> 7u;
    uint8_t raw = (uint8_t)wide;
    uint8_t result = raw;
    uint8_t flags;
    unsigned shift;

    /* AMD and ASD expect the documented AI H'66' pre-adjust. Their decimal
     * correction subtracts six from each result digit that exceeded nine. */
    for (shift = 0u; shift <= 4u; shift += 4u) {
        uint8_t digit = (uint8_t)((result >> shift) & 0x0fu);
        if (digit > 9u) {
            result = (uint8_t)((result & (uint8_t)~(0x0fu << shift)) |
                               ((uint8_t)(digit - 6u) << shift));
        }
    }
    flags = f8_result_flags(raw, carry6, wide >> 8u);
    flags = (uint8_t)((flags & (F8_W_OVERFLOW | F8_W_CARRY)) |
                      (result == 0u ? F8_W_ZERO : 0u) |
                      ((result & 0x80u) == 0u ? F8_W_SIGN : 0u));
    machine->w = (uint8_t)((machine->w & (uint8_t)~F8_W_ALU) | flags);
    return result;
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
          (opcode >= 0xc0u && opcode <= 0xffu)))) {
        return 0u;
    }
    if (opcode == 0x16u || opcode == 0x17u) return 10u;
    if (opcode <= 0x07u || opcode == 0x0au || opcode == 0x0bu ||
        (opcode >= 0x12u && opcode <= 0x1fu) ||
        (opcode >= 0x40u && opcode <= 0x5eu) ||
        (opcode >= 0x60u && opcode <= 0x7fu) || opcode == 0x2bu ||
        (opcode >= 0xc0u && opcode <= 0xceu) ||
        (opcode >= 0xe0u && opcode <= 0xeeu) ||
        (opcode >= 0xf0u && opcode <= 0xfeu)) {
        return 12u;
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
    if (opcode == 0x2cu) return 8u;
    if (opcode >= 0x30u && opcode <= 0x3eu) return 18u;
    if (opcode >= 0x80u && opcode <= 0x87u) {
        uint8_t tests = (uint8_t)(opcode & 0x07u);
        uint8_t selected = (uint8_t)(((tests & 0x01u) != 0u ? F8_W_SIGN : 0u) |
                                     ((tests & 0x02u) != 0u ? F8_W_CARRY : 0u) |
                                     ((tests & 0x04u) != 0u ? F8_W_ZERO : 0u));
        return (machine->w & selected) != 0u ? 14u : 12u;
    }
    if (opcode == 0x8fu) return (machine->isar & 0x07u) == 7u ? 8u : 10u;
    if (opcode >= 0x90u && opcode <= 0x9fu) {
        uint8_t tests = (uint8_t)(opcode & 0x0fu);
        uint8_t selected = (uint8_t)(((tests & 0x01u) != 0u ? F8_W_SIGN : 0u) |
                                     ((tests & 0x02u) != 0u ? F8_W_CARRY : 0u) |
                                     ((tests & 0x04u) != 0u ? F8_W_ZERO : 0u) |
                                     ((tests & 0x08u) != 0u ? F8_W_OVERFLOW : 0u));
        return (machine->w & selected) == 0u ? 14u : 12u;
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

    if (opcode <= 0x07u) {
        switch (opcode) {
        case 0x00u: machine->accumulator = (uint8_t)(machine->pc1 >> 8u); break;
        case 0x01u: machine->accumulator = (uint8_t)machine->pc1; break;
        case 0x02u: machine->accumulator = (uint8_t)(machine->dc0 >> 8u); break;
        case 0x03u: machine->accumulator = (uint8_t)machine->dc0; break;
        case 0x04u: machine->pc1 = (uint16_t)((machine->pc1 & 0x00ffu) |
                                               ((uint16_t)machine->accumulator << 8u)); break;
        case 0x05u: machine->pc1 = (uint16_t)((machine->pc1 & 0xff00u) |
                                               machine->accumulator); break;
        case 0x06u: machine->dc0 = (uint16_t)((machine->dc0 & 0x00ffu) |
                                               ((uint16_t)machine->accumulator << 8u)); break;
        case 0x07u: machine->dc0 = (uint16_t)((machine->dc0 & 0xff00u) |
                                               machine->accumulator); break;
        }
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
        machine->pc0 = machine->dc0;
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
        if (opcode == 0x28u || opcode == 0x29u) machine->pc0 = word;
        else machine->dc0 = word;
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
        uint8_t tests = (uint8_t)(opcode & 0x07u);
        uint8_t selected = (uint8_t)(((tests & 1u) != 0u ? F8_W_SIGN : 0u) |
                                     ((tests & 2u) != 0u ? F8_W_CARRY : 0u) |
                                     ((tests & 4u) != 0u ? F8_W_ZERO : 0u));
        if ((machine->w & selected) != 0u) {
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
        machine->dc0 = (uint16_t)(machine->dc0 + machine->accumulator);
    } else if (opcode == 0x8fu) {
        if ((machine->isar & 0x07u) != 7u) {
            if (!romc_branch_add(execution)) return 0;
        } else if (!romc_fetch(execution, &operand)) {
            return 0;
        }
    } else if (opcode >= 0x90u && opcode <= 0x9fu) {
        uint8_t tests = (uint8_t)(opcode & 0x0fu);
        uint8_t selected = (uint8_t)(((tests & 1u) != 0u ? F8_W_SIGN : 0u) |
                                     ((tests & 2u) != 0u ? F8_W_CARRY : 0u) |
                                     ((tests & 4u) != 0u ? F8_W_ZERO : 0u) |
                                     ((tests & 8u) != 0u ? F8_W_OVERFLOW : 0u));
        if ((machine->w & selected) == 0u) {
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
        IK_CHANNEL_F_CPU_CLOCK_NUMERATOR : UINT64_C(60000);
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
    while (consumed < guest_cycle_budget && !frame_done) {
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

const char *ik_status_name(ik_status status)
{
    switch (status) {
    case IK_STATUS_OK: return "ok";
    case IK_STATUS_INVALID_ARGUMENT: return "invalid_argument";
    case IK_STATUS_INVALID_STATE: return "invalid_state";
    case IK_STATUS_INVALID_IMAGE: return "invalid_image";
    case IK_STATUS_OUT_OF_MEMORY: return "out_of_memory";
    case IK_STATUS_IO_ERROR: return "io_error";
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
