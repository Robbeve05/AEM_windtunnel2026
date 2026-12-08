#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef enum { BENCH_FAULT, BENCH_PREPARE, BENCH_READY, BENCH_STARTING, BENCH_RUNNING, BENCH_STOPPING } BenchState;
typedef enum { OP_STATUS, OP_REFERENCE, OP_STOP, OP_RUN, OP_ACK } BenchOp;
typedef struct { uint32_t id,generation,queued_ms; BenchOp op; uint16_t stw,hsw; } BenchJob;
typedef struct { BenchJob job; uint32_t completed_ms,duration_us; int error; bool timeout,cancelled; uint16_t words[2]; } BenchResult;
typedef struct { bool healthy,estop,stop,reset_edge,start_edge,relay_ack; } BenchInputs;
typedef struct {
    BenchState state; const char *reason; uint32_t entered_ms,generation,sequence;
    bool read_only,relay,pending,expired,reference_valid,status_valid,stop_ack,run_ack;
    unsigned ack_phase,stop_attempts; uint16_t status_word; float actual_hz,target_hz;
    uint32_t period_ms,quarantine_until_ms,last_done_ms,last_write_ms,last_read_ms,last_ref_ms;
    uint32_t status_request_ms,status_reply_ms,last_stop_ack_ms,last_run_ack_ms;
    uint32_t tx_count,rx_count,errors,timeouts,cancelled,max_rtt_us,max_write_gap_ms,deadline_misses;
    BenchJob active; BenchOp last_op;
} Bench;
void Bench_Init(Bench *b,uint32_t now_ms);
void Bench_Fault(Bench *b,const char *reason,uint32_t now_ms);
void Bench_Stop(Bench *b,uint32_t now_ms);
void Bench_Step(Bench *b,const BenchInputs *i,uint32_t now_ms);
bool Bench_Next(Bench *b,uint32_t now_ms,BenchJob *job);
void Bench_Complete(Bench *b,const BenchResult *result);
bool Bench_SetHz(Bench *b,float hz);
bool Bench_SetPeriod(Bench *b,uint32_t ms);
void Bench_SetReadOnly(Bench *b,bool read_only,uint32_t now_ms);
const char *Bench_StateName(BenchState state);
const char *Bench_OpName(BenchOp op);

typedef struct { bool initialized,raw,stable,armed;uint32_t changed; } BenchButton;
bool Bench_Button(BenchButton *b,bool pressed,bool release_event,bool allowed,uint32_t now);

typedef struct { bool red,yellow,green,blue; } BenchLeds;
BenchLeds Bench_Indicators(const Bench *b,uint32_t now_ms,bool estop_pressed);
