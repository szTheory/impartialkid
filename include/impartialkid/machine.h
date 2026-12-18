/* SPDX-License-Identifier: Apache-2.0 */
#ifndef IMPARTIALKID_MACHINE_H
#define IMPARTIALKID_MACHINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IK_FIRMWARE_WINDOW_SIZE 2048u
#define IK_CARTRIDGE_WINDOW_SIZE 2048u
#define IK_CHANNEL_F_FIRMWARE_SIZE 1024u
#define IK_CHANNEL_F_CART_BASE 0x0800u
#define IK_CHANNEL_F_CART_WINDOW_SIZE 0xf800u
#define IK_CHANNEL_F_MAX_CART_SIZE IK_CHANNEL_F_CART_WINDOW_SIZE
#define IK_CHANNEL_F_VIDEO_X 4u
#define IK_CHANNEL_F_VIDEO_Y 4u
#define IK_CHANNEL_F_VIDEO_WIDTH 102u
#define IK_CHANNEL_F_VIDEO_HEIGHT 58u
#define IK_IMAGE_HEADER_SIZE 4u
#define IK_IMAGE_SIZE (IK_IMAGE_HEADER_SIZE + IK_FIRMWARE_WINDOW_SIZE + IK_CARTRIDGE_WINDOW_SIZE)
#define IK_SCRATCHPAD_SIZE 64u
#define IK_VIDEO_WIDTH 128u
#define IK_VIDEO_HEIGHT 64u
#define IK_VIDEO_BYTES_PER_PIXEL 3u
#define IK_VIDEO_PITCH (IK_VIDEO_WIDTH * IK_VIDEO_BYTES_PER_PIXEL)
#define IK_VIDEO_BUFFER_SIZE (IK_VIDEO_PITCH * IK_VIDEO_HEIGHT)
#define IK_AUDIO_SAMPLE_RATE 48000u
#define IK_AUDIO_CHANNELS 1u
#define IK_AUDIO_MAX_SAMPLES_PER_FRAME 801u
/* Save-state wire format. One fixed size for both profiles; the format
 * version changes whenever any byte's meaning changes. The behaviour revision
 * is recorded in the header and never refused on. */
#define IK_MACHINE_STATE_FORMAT_VERSION 1u
#define IK_MACHINE_STATE_HEADER_SIZE 64u
#define IK_MACHINE_STATE_SIZE 36176u
#define IK_BEHAVIOUR_REVISION 1u
#define IK_INPUT_BUTTON_MASK 0x3fu
#define IK_CHANNEL_F_PANEL_BUTTON_MASK 0x0fu
#define IK_CHANNEL_F_HAND_BUTTON_MASK 0xffu

typedef struct ik_machine ik_machine;

typedef struct ik_byte_span {
    const uint8_t *data;
    size_t size;
} ik_byte_span;

typedef struct ik_channel_f_media {
    ik_byte_span psu1;
    ik_byte_span psu2;
    ik_byte_span cart;
} ik_channel_f_media;

/* Active-high physical inputs. Panel bits follow port 0 pins (TIME, MODE,
 * HOLD, START); hand bits follow port 1/4 pins (right, left, back, forward,
 * counter-clockwise, clockwise, pull, push). */
typedef struct ik_channel_f_input {
    uint8_t panel_pressed;
    uint8_t right_hand_pressed;
    uint8_t left_hand_pressed;
} ik_channel_f_input;

typedef void *(*ik_alloc_fn)(void *context, size_t size);
typedef void (*ik_free_fn)(void *context, void *allocation);

typedef struct ik_allocator {
    ik_alloc_fn allocate;
    ik_free_fn release;
    void *context;
} ik_allocator;

typedef enum ik_status {
    IK_STATUS_OK = 0,
    IK_STATUS_INVALID_ARGUMENT,
    IK_STATUS_INVALID_STATE,
    IK_STATUS_INVALID_IMAGE,
    IK_STATUS_OUT_OF_MEMORY,
    IK_STATUS_IO_ERROR,
    /* Append-only save-state refusals. */
    IK_STATUS_STATE_FORMAT,
    IK_STATUS_STATE_MEDIA,
    IK_STATUS_STATE_CORRUPT
} ik_status;

typedef enum ik_stop_reason {
    IK_STOP_NONE = 0,
    IK_STOP_BUDGET,
    IK_STOP_FRAME,
    IK_STOP_ILLEGAL_OPCODE,
    IK_STOP_UNMAPPED_FETCH,
    IK_STOP_UNMAPPED_DATA
} ik_stop_reason;

typedef struct ik_run_result {
    ik_status status;
    ik_stop_reason stop_reason;
    uint64_t guest_cycles;
    /* With no fetch, the first/last addresses and last opcode are absent. */
    int has_fetch;
    int has_cartridge_fetch;
    uint16_t first_fetch;
    uint16_t first_cartridge_fetch;
    uint16_t last_fetch;
    uint8_t last_opcode;
    int frame_completed;
    uint16_t pc0;
    uint16_t pc1;
    uint16_t dc0;
    uint16_t dc1;
} ik_run_result;

typedef struct ik_snapshot {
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
    uint8_t last_input_value;
    uint8_t input_pressed;
    uint8_t panel_pressed;
    uint8_t right_hand_pressed;
    uint8_t left_hand_pressed;
    int tone_enabled;
    uint8_t tone_selector;
    int completed_frame_available;
} ik_snapshot;

typedef enum ik_pixel_format {
    IK_PIXEL_FORMAT_RGB24 = 1
} ik_pixel_format;

typedef struct ik_video_info {
    ik_pixel_format format;
    uint32_t width;
    uint32_t height;
    size_t pitch;
    size_t byte_count;
} ik_video_info;

typedef struct ik_audio_info {
    uint32_t sample_rate;
    uint32_t channels;
    size_t sample_count;
} ik_audio_info;

/* Supplying neither allocator callback selects malloc/free. Supplying exactly
 * one callback is rejected. Original-profile guest cycles are F8 Phi periods;
 * IKD1 uses its legacy diagnostic timing units. Runs retire whole instructions;
 * an instruction that does not fit the remaining budget is left pending.
 * An illegal-opcode or unmapped-access stop is latched: later runs retire
 * nothing and repeat that reason and PC until a cold reset (which a load
 * requires before running). Budget and frame stops are not latched.
 * A stopped machine completes no more frames: the video and audio calls keep
 * returning those of the last completed frame, or IK_STATUS_INVALID_STATE if
 * there is none. Hosts should not replay that audio while stopped. */
ik_status ik_machine_create(ik_machine **out_machine, ik_allocator allocator);
void ik_machine_destroy(ik_machine *machine);
ik_status ik_machine_load(ik_machine *machine, const uint8_t *image, size_t image_size);
/* Loads the original-profile PSU pair and optional ROM-only cart. Unmapped
 * cart reads use the cited deterministic 0xff idle convention. */
ik_status ik_machine_load_channel_f(ik_machine *machine,
                                    const ik_channel_f_media *media);
ik_status ik_machine_cold_reset(ik_machine *machine);
/* Host input bits are active-high pressed flags. The compatibility setter
 * represents the six Phase 1 diagnostic controls (and maps their low six bits
 * to the original right hand). The typed Channel F setter represents four
 * panel buttons and eight buttons on each hand; guest IN/INS reads active-low
 * pin levels through original ports 0, 1, and 4. */
ik_status ik_machine_set_input(ik_machine *machine, uint8_t pressed_mask);
ik_status ik_machine_set_channel_f_input(ik_machine *machine,
                                         const ik_channel_f_input *input);
ik_status ik_machine_run(ik_machine *machine, uint64_t guest_cycle_budget,
                         ik_run_result *out_result);
ik_status ik_machine_snapshot(const ik_machine *machine, ik_snapshot *out_snapshot);
/* Copy the most recently completed frame to caller storage. IKD1 is RGB24,
 * 128x64 with its diagnostic palette and 60000/1001 cadence. The original
 * profile is a cropped 102x58 RGB24 view with Channel F palette selection and
 * NTSC cadence. Both profiles expose signed 16-bit mono at 48 kHz; libretro
 * duplicates original-profile samples at its stereo ABI edge. Output calls do
 * not consume a frame; data remains available until the next frame, reset, or
 * image load. An undersized buffer is rejected without partial copy. */
ik_status ik_machine_video(const ik_machine *machine, uint8_t *pixels,
                           size_t capacity, ik_video_info *out_info);
ik_status ik_machine_audio(const ik_machine *machine, int16_t *samples,
                           size_t capacity, ik_audio_info *out_info);
ik_status ik_machine_vram_read(const ik_machine *machine, uint8_t x, uint8_t y,
                               uint8_t *out_color);
/* Native save states. The caller owns the buffer; the machine allocates
 * nothing. A state is exactly IK_MACHINE_STATE_SIZE bytes on every supported
 * host (little-endian by construction) and belongs to the loaded profile and
 * media. It holds run state only: never firmware, cartridge or image bytes.
 *
 * ik_machine_state_size returns 0 before media is loaded and
 * IK_MACHINE_STATE_SIZE afterwards.
 *
 * ik_machine_state_save requires capacity >= IK_MACHINE_STATE_SIZE, writes
 * exactly that many bytes and leaves any larger buffer's tail untouched.
 * ik_machine_state_load requires exactly IK_MACHINE_STATE_SIZE bytes; a
 * shorter or longer buffer is refused. Both calls return
 * IK_STATUS_INVALID_STATE before a cold reset, never advance guest time, and
 * leave the machine byte-identical on every refusal. */
size_t ik_machine_state_size(const ik_machine *machine);
ik_status ik_machine_state_save(const ik_machine *machine, void *data,
                                size_t capacity);
ik_status ik_machine_state_load(ik_machine *machine, const void *data,
                                size_t size);

const char *ik_status_name(ik_status status);
const char *ik_stop_reason_name(ik_stop_reason reason);

#ifdef __cplusplus
}
#endif

#endif
