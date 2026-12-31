/* f6vid: what programs and the driver of the video unit agree on. One open handle = one stream (session).
 * The program speaks the unit's own command set (packets as on Android, "HFI" second generation); the driver fills in the session number and the addresses
 * of buffers, checks sizes and lets only commands of a session through. */
#pragma once
#define F6VID_IOCTL(n) ((0x8635u << 16) | (1u << 14) | ((0x800u + (n)) << 2)) /* buffered; a handle opened for reading is enough, sandboxed programs get no other */
#define VID_INFO F6VID_IOCTL(0)  /* in: u32, 1 = start the unit for it, 2 = only connect the memory unit; out: vid_info_t */
#define VID_OPEN F6VID_IOCTL(1)  /* in: vid_open_t; the unit starts when needed */
#define VID_ALLOC F6VID_IOCTL(2) /* in: vid_alloc_t, out: vid_buffer_t */
#define VID_FREE F6VID_IOCTL(3)  /* in: u32 number of the buffer */
#define VID_SEND F6VID_IOCTL(4)  /* in: one or more vid_item_t, each followed by its data */
#define VID_EVENT F6VID_IOCTL(5) /* out: vid_packet_t with data, one or more; waits until there is one. Ends with an error when the unit failed */
#define VID_SPEED F6VID_IOCTL(6) /* in: u32 0 (533 MHz) ... 4 (240 MHz); the fastest wish of all sessions counts */

#define F6VID_NAME L"\\\\.\\f6vid" /* name of the device for programs that may not look for device interfaces */
/* {6B2F0E57-3C0A-4D5E-9A51-8F2C6D1E7A35} */
#define F6VID_GUID { 0x6b2f0e57, 0x3c0a, 0x4d5e, { 0x9a, 0x51, 0x8f, 0x2c, 0x6d, 0x1e, 0x7a, 0x35 } }

typedef struct { unsigned int api, running, sessions, starts, failures, power, faults, start_us; char firmware[128]; } vid_info_t;
typedef struct { unsigned int codec, speed; } vid_open_t; /* codec as in the command set: 1 AVC, 2 AVC encoder, 3 HEVC, 4 HEVC encoder, 5 VP9, 7 AV1 */
#define VID_NO_CPU 1u   /* only for the unit, not visible to the program */
#define VID_UNCACHED 2u
typedef struct { unsigned int size, flags; } vid_alloc_t;
typedef struct { unsigned int id, size; unsigned long long address; } vid_buffer_t; /* address in the program that asked, 0 with VID_NO_CPU */
typedef struct { unsigned int type, flags, port, payload_info, size; } vid_item_t; /* data follows, filled up to whole 4 bytes */

typedef struct { unsigned int size, session, id, reserved[4], packets; } hfi_header_t;
typedef struct { unsigned int size, type, flags, payload_info, port, id, reserved[2]; } vid_packet_t;
typedef struct {
    unsigned int type, index;
    unsigned long long address; /* program: number of the buffer; the driver puts the unit's address there */
    unsigned int offset, size, data_offset, data_size;
    unsigned long long timestamp;
    unsigned int flags, reserved[5];
} hfi_buffer_t;

#define CMD_INIT 0x01000001u
#define CMD_POWER_COLLAPSE 0x01000002u
#define CMD_OPEN 0x01000003u
#define CMD_CLOSE 0x01000004u
#define CMD_START 0x01000005u
#define CMD_STOP 0x01000006u
#define CMD_DRAIN 0x01000007u
#define CMD_RESUME 0x01000008u
#define CMD_BUFFER 0x01000009u
#define CMD_SUBSCRIBE_MODE 0x0100000Bu
#define CMD_SETTINGS_CHANGE 0x0100000Cu
#define CMD_PAUSE 0x01000011u
#define PROP_IMAGE_VERSION 0x03000001u
#define PROP_IFPC 0x03000002u
#define PROP_UBWC_FIRST 0x03000003u /* seven of them */
#define PROP_CODEC 0x03000100u
#define PROP_SECURE 0x03000102u
#define PROP_LAST 0x03FFFFFFu
#define HOST_INTR_REQUIRED 1u
#define HOST_RESPONSE_REQUIRED 2u
#define HOST_NON_DISCARDABLE 4u
#define HOST_GET_PROPERTY 8u
#define FW_SUCCESS 1u
#define FW_INFORMATION 2u
#define FW_SESSION_ERROR 4u
#define FW_SYSTEM_ERROR 8u
#define PAYLOAD_NONE 0u
#define PAYLOAD_U32 1u
#define PAYLOAD_STRUCTURE 5u
#define PAYLOAD_U32_ENUM 9u
#define BUF_HOST_RELEASE 1u
#define BUF_HOST_NON_SECURE 0x200u
#define BUF_FW_READONLY 0x10u