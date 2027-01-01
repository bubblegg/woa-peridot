#pragma once
#include "driver.h"

/* Storage (UFS) as a device of the power driver, see storage_device.c. */
BOOLEAN storage_device_notify(ULONG notify, PVOID data, BOOLEAN* result);
VOID storage_device_save(VOID);   /* passive: what happened since the start, into Parameters\StorageDiag, only when it changed */
ULONG storage_device_state(VOID); /* idle state of storage as Windows told us, MAXULONG = not ours */
