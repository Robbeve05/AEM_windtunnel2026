#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define MD_HISTORY 32
#define MD_FRAME 256
#define MD_RX 512
#define MD_SEGMENTS 8
typedef struct {
    uint16_t offset, captured, actual;
    bool discarded;
    int64_t observed_us;
} MdSegment;
typedef struct {
    uint32_t id; const char *op; int result, internal_code, validation_code;
    const char *reason; uint8_t slave, function; uint16_t reg, quantity, expected;
    uint16_t tx_len, tx_actual, rx_len, segment_count;
    uint32_t rx_actual, segment_drops, flush_bytes, unexpected_bytes;
    uint8_t tx[MD_FRAME], rx[MD_RX]; MdSegment segments[MD_SEGMENTS];
    uint32_t uart[6], data_events, data_event_bytes;
    int64_t start_us, tx_start_us, tx_done_us, first_event_us, last_event_us;
    int64_t frame_us, validation_us, error_us, end_us, trigger_us;
    uint32_t hook_max_us; int tx_count, tx_result;
    bool invalid_response;
} MdRecord;
typedef struct { MdRecord records[MD_HISTORY]; unsigned next, count; } MdBank;
typedef struct { MdBank bank[2]; unsigned active; int frozen; uint32_t snapshot_drops; } MdStore;
typedef struct {
    bool available, crc_available, crc_ok, exception;
    uint8_t slave, function, exception_code;
    uint16_t crc_received, crc_calculated;
    const char *independent;
} MdAnalysis;
uint16_t md_crc16(const uint8_t *bytes,size_t n);
MdAnalysis md_analyze(const MdRecord *r,const MdSegment *segment);
void md_store_init(MdStore *s);
void md_store_commit(MdStore *s,const MdRecord *r);
const MdRecord *md_store_get(const MdStore *s,unsigned index);
void md_store_release(MdStore *s);
