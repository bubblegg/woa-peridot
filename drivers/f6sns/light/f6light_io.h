/* between the sensor driver (f6sns.sys) and its helper for the light sensor (f6light.exe). The driver knows when Windows wants light values and what the sensor says; the helper knows the picture
 * above the sensor and works out the light of the room. Only the system account may open the device. */
#pragma once
#define F6LIGHT_DEVICE L"\\\\.\\F6SnsLight"
/* gives the light of the room for the last question (or "none") and waits for the next one. No answer comes while nobody wants light values or the screen is off */
#define F6LIGHT_NEXT CTL_CODE(0x8F6u, 0x801, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define F6LIGHT_NONE 0xFFFFFFFFu
typedef struct { unsigned int size, centilux; } f6light_in;                        /* 0.01 lux */
typedef struct { unsigned int size, fresh; unsigned int value[2]; } f6light_out;   /* fresh: the first question after a pause; visible and infrared as 32 bit floats */
