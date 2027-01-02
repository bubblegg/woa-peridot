#pragma once
#include <wdf.h>
VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...);
VOID zap_init(VOID);
#define ZAP_NUMBER 13u
#define VIDEO_NUMBER 9u
NTSTATUS zap_load(ULONG number, PCWSTR path);
NTSTATUS zap_stop(ULONG number);
NTSTATUS video_call(const ULONG64* in, ULONG64* out); /* 11 values, 4 back */
NTSTATUS cache_start(WDFDEVICE dev);
VOID cache_stop(VOID);
VOID cache_wake(VOID);
NTSTATUS wifi_start(WDFDEVICE dev);
VOID wifi_stop(VOID);
VOID wifi_loaded(VOID); /* the Wi-Fi processor has started */
VOID wifi_look(VOID);   /* something is wrong with it: has it crashed? */
