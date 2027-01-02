#ifndef OID_MAP_H
#define OID_MAP_H

#include <stddef.h>

#include "types.h"

#define OID_EXECUTE "1.3.6.1.4.1.12284.5.1.14.0"

enum {
    EMU_COUNTER32 = 0x41,
    EMU_GAUGE32 = 0x42,
    EMU_TIMETICKS = 0x43,
    EMU_COUNTER64 = 0x46
};

typedef struct {
    uint8_t type;
    uint64_t value;
} EmuUnsigned;

int oid_get_unsigned(EmuModel *model, const char *oid, EmuUnsigned *number);
int oid_get_string(EmuModel *model, const char *oid, char *buf, size_t len);
int oid_get_int(EmuModel *model, const char *oid, int *value);
int oid_set_int(EmuModel *model, const char *oid, int value);
int oid_set_string(EmuModel *model, const char *oid, const char *value);
int oid_get_next(EmuModel *model, const char *oid, char *nextOid, size_t nextLen);

#endif /* OID_MAP_H */
