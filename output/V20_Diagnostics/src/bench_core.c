/* Standalone test policy. No dependency on the application's controller or UART driver. */
#include "bench_core.h"
#include "AppConfig.h"
#include <math.h>
#include <string.h>
static bool active_state(const Bench *b) { return b->state!=BENCH_FAULT; }
static bool fresh(const Bench *b,uint32_t now) { return b->status_valid && now-b->status_reply_ms<TEST_STATUS_STALE_MS; }
static bool stopped(const Bench *b) { return !(b->status_word&4u) && fabsf(b->actual_hz)<=0.1f; }
/* OFF1 (0x047e) may report 0xeb31 before ON: bit 0 ready, bit 1
 * not yet ready-to-run, bit 2 not running. Require OFF2/OFF3 released,
 * control requested and no fault/on-inhibit in both phases. */
static bool ready_to_start(const Bench *b) { return (b->status_word&0x231u)==0x231u && !(b->status_word&0x48u); }
static bool ready_to_run(const Bench *b) { return (b->status_word&0x233u)==0x233u && !(b->status_word&0x48u); }
static void enter(Bench *b,BenchState s,uint32_t now) { if(b->state!=s){b->state=s;b->entered_ms=now;b->generation++;} }
const char *Bench_StateName(BenchState s) { static const char *names[]={"FAULT","PREPARE","READY","STARTING","RUNNING","STOPPING"};return names[s]; }
const char *Bench_OpName(BenchOp op) { static const char *names[]={"STATUS","REFERENCE","STOP","RUN","FAULT_ACK"};return names[op]; }
void Bench_Init(Bench *b,uint32_t now) { *b=(Bench){.state=BENCH_FAULT,.reason="BOOT_RESET_REQUIRED",.entered_ms=now,.read_only=true,.period_ms=100}; }
void Bench_Fault(Bench *b,const char *reason,uint32_t now) {
    if(b->state!=BENCH_FAULT || !strcmp(reason,"EMERGENCY_STOP") || !strcmp(b->reason,"BOOT_RESET_REQUIRED") || !strcmp(b->reason,"READ_ONLY")) b->reason=reason;
    if(b->state!=BENCH_FAULT) b->stop_attempts=0;
    enter(b,BENCH_FAULT,now);b->relay=false;
}
void Bench_Stop(Bench *b,uint32_t now) {
    if(b->state==BENCH_RUNNING || b->state==BENCH_STARTING){enter(b,BENCH_STOPPING,now);b->stop_ack=false;}
}
bool Bench_SetHz(Bench *b,float hz) { if(!isfinite(hz)||hz<0||hz>50) return false;b->target_hz=hz;return true; }
bool Bench_SetPeriod(Bench *b,uint32_t ms) { if((ms!=40&&ms!=100)||b->state==BENCH_STARTING||b->state==BENCH_RUNNING||b->state==BENCH_STOPPING)return false;b->period_ms=ms;return true; }
void Bench_SetReadOnly(Bench *b,bool value,uint32_t now) { b->read_only=value;Bench_Fault(b,value?"READ_ONLY":"BOOT_RESET_REQUIRED",now);b->reason=value?"READ_ONLY":"BOOT_RESET_REQUIRED";b->generation++; }
void Bench_Step(Bench *b,const BenchInputs *i,uint32_t now) {
    if(i->estop) Bench_Fault(b,"EMERGENCY_STOP",now);
    else if(!i->healthy) Bench_Fault(b,"SAFETY_OR_OUTPUTS",now);
    if(b->pending && !b->expired && now-b->active.queued_ms>TEST_RESPONSE_MS){
        b->expired=true;Bench_Fault(b,"TRANSACTION_DEADLINE",now);
    }
    if(i->stop) Bench_Stop(b,now);
    if(i->reset_edge && i->healthy && !i->estop && !i->stop && !b->read_only && !b->pending && b->state==BENCH_FAULT){
        b->ack_phase=TEST_FAULT_ACK_VERIFIED && b->status_valid && (b->status_word&8u)?1u:0u;
        b->reference_valid=b->status_valid=b->stop_ack=b->run_ack=false;b->stop_attempts=0;b->reason="NONE";
        enter(b,BENCH_PREPARE,now);
    }
    if(!active_state(b)) return;
    if(b->state!=BENCH_PREPARE && !fresh(b,now)) Bench_Fault(b,"STALE_DRIVE_STATUS",now);
    if(b->state==BENCH_PREPARE){
        if(now-b->entered_ms>=TEST_PREPARE_TIMEOUT_MS) Bench_Fault(b,"PREPARE_TIMEOUT",now);
        else if(b->stop_ack && fresh(b,now) && b->status_request_ms>b->last_stop_ack_ms && stopped(b)) {
            b->relay=true;
            if(i->relay_ack && ready_to_start(b)) enter(b,BENCH_READY,now);
        }
    } else if(b->state==BENCH_READY){
        if(i->start_edge && i->healthy && !i->stop && i->relay_ack && b->reference_valid && ready_to_start(b) && stopped(b)){
            enter(b,BENCH_STARTING,now);b->run_ack=false;b->last_write_ms=0;
        }
    } else if(b->state==BENCH_STARTING){
        if(now-b->entered_ms>=TEST_START_TIMEOUT_MS) Bench_Fault(b,"START_TIMEOUT",now);
        else if(b->run_ack && b->status_request_ms>b->last_run_ack_ms && fresh(b,now) && ready_to_run(b) && (b->status_word&4u)) enter(b,BENCH_RUNNING,now);
    } else if(b->state==BENCH_RUNNING){
        if(!ready_to_run(b)||!(b->status_word&4u)) Bench_Fault(b,"DRIVE_DISABLED",now);
    } else if(b->state==BENCH_STOPPING){
        if(now-b->entered_ms>=TEST_STOP_TIMEOUT_MS) Bench_Fault(b,"STOP_TIMEOUT",now);
        else if(b->stop_ack && b->status_request_ms>b->last_stop_ack_ms && fresh(b,now) && stopped(b) && !i->stop) enter(b,BENCH_READY,now);
    }
}
bool Bench_Next(Bench *b,uint32_t now,BenchJob *job) {
    if(b->pending || now-b->last_done_ms<2u || (int32_t)(now-b->quarantine_until_ms)<0) return false;
    BenchOp op;
    if(b->state==BENCH_FAULT){
        if(!b->read_only && b->stop_attempts<3) op=OP_STOP;
        else if(!b->reference_valid && now-b->last_ref_ms>=1000) op=OP_REFERENCE;
        else if(now-b->last_read_ms>=250) op=OP_STATUS;
        else return false;
    } else if(b->state==BENCH_PREPARE && !b->reference_valid) op=OP_REFERENCE;
    else if(b->state==BENCH_PREPARE && b->ack_phase==1) op=OP_ACK;
    else if((b->state==BENCH_PREPARE || b->state==BENCH_STOPPING) && (!b->stop_ack || b->ack_phase==2)) op=OP_STOP;
    else {
        bool reading_due=now-b->last_read_ms>=100;
        bool writing_due=now-b->last_write_ms>=b->period_ms;
        bool running=b->state==BENCH_STARTING||b->state==BENCH_RUNNING;
        if(reading_due && b->last_op!=OP_STATUS && b->last_op!=OP_REFERENCE) op=OP_STATUS;
        else if(writing_due) op=running?OP_RUN:OP_STOP;
        else if(reading_due) op=OP_STATUS;
        else return false;
    }
    *job=(BenchJob){.id=++b->sequence,.generation=b->generation,.queued_ms=now,.op=op};
    if(op==OP_RUN){job->stw=0x047f;job->hsw=b->state==BENCH_RUNNING?(uint16_t)lroundf(b->target_hz*16384.0f/50.0f):0;}
    else if(op==OP_STOP||op==OP_ACK)job->stw=op==OP_ACK?0x04fe:0x047e;
    if(op==OP_RUN||op==OP_STOP||op==OP_ACK){
        uint32_t gap=now-b->last_write_ms;
        if(op==OP_RUN && b->last_write_ms){if(gap>b->max_write_gap_ms)b->max_write_gap_ms=gap;if(gap>b->period_ms)b->deadline_misses++;}
        b->last_write_ms=now;
        if(b->state==BENCH_FAULT && op==OP_STOP)b->stop_attempts++;
    } else if(op==OP_STATUS)b->last_read_ms=now;else b->last_ref_ms=now;
    b->active=*job;b->pending=true;b->expired=false;b->tx_count++;return true;
}
void Bench_Complete(Bench *b,const BenchResult *r) {
    if(!b->pending || r->job.id!=b->active.id){Bench_Fault(b,"INTERNAL_SEQUENCE",r->completed_ms);return;}
    b->pending=false;b->last_done_ms=r->completed_ms;b->last_op=r->job.op;
    if(r->cancelled){b->cancelled++;return;}
    if(r->error || b->expired || r->duration_us>TEST_RESPONSE_MS*1000u){
        b->errors++;if(r->timeout||b->expired)b->timeouts++;
        Bench_Fault(b,"MODBUS_ERROR",r->completed_ms);b->quarantine_until_ms=r->completed_ms+TEST_QUARANTINE_MS;return;
    }
    b->rx_count++;if(r->duration_us>b->max_rtt_us)b->max_rtt_us=r->duration_us;
    if(r->job.op==OP_REFERENCE){b->reference_valid=r->words[0]==5000;if(!b->reference_valid)Bench_Fault(b,"REFERENCE_NOT_50HZ",r->completed_ms);}
    else if(r->job.op==OP_STATUS){
        b->status_word=r->words[0];b->actual_hz=(float)(int16_t)r->words[1]*50.0f/16384.0f;
        b->status_valid=true;b->status_reply_ms=r->completed_ms;b->status_request_ms=r->job.queued_ms;
        if((b->status_word&8u) && !b->ack_phase)Bench_Fault(b,"V20_FAULT",r->completed_ms);
    } else if(r->job.op==OP_ACK){b->ack_phase=2;}
    else if(r->job.op==OP_STOP){b->stop_ack=true;b->last_stop_ack_ms=r->completed_ms;if(b->ack_phase==2)b->ack_phase=0;}
    else if(r->job.op==OP_RUN && r->job.generation==b->generation && (b->state==BENCH_STARTING||b->state==BENCH_RUNNING)){
        b->run_ack=true;if(!b->last_run_ack_ms||b->last_run_ack_ms<b->entered_ms)b->last_run_ack_ms=r->completed_ms;
    }
}

bool Bench_Button(BenchButton *b,bool pressed,bool release_event,bool allowed,uint32_t now) {
    if(!b->initialized){b->initialized=true;b->raw=b->stable=pressed;b->changed=now;b->armed=allowed&&!pressed;return false;}
    if(!allowed)b->armed=false;
    else if(!pressed&&!b->stable)b->armed=true;
    if(pressed!=b->raw){b->raw=pressed;b->changed=now;}
    if(now-b->changed<BUTTON_DEBOUNCE_MS || b->stable==b->raw)return false;
    bool was=b->stable;b->stable=b->raw;
    if(!b->stable){bool event=release_event&&was&&b->armed;b->armed=allowed;return event;}
    return allowed&&!release_event&&!was&&b->armed;
}

BenchLeds Bench_Indicators(const Bench *b,uint32_t now,bool estop) {
    bool blink=(now%1000u)<500u;
    if(estop)return (BenchLeds){.red=true};
    if(b->state==BENCH_FAULT){
        if(!strcmp(b->reason,"EMERGENCY_STOP"))return (BenchLeds){.red=blink};
        if(!strcmp(b->reason,"BOOT_RESET_REQUIRED")||!strcmp(b->reason,"READ_ONLY"))return (BenchLeds){.yellow=blink,.blue=b->read_only};
        return (BenchLeds){.red=blink};
    }
    if(b->state==BENCH_READY)return (BenchLeds){.green=blink};
    if(b->state==BENCH_STARTING)return (BenchLeds){.green=blink,.yellow=true};
    if(b->state==BENCH_RUNNING)return (BenchLeds){.green=true,.blue=now%1000u<100u};
    return (BenchLeds){.yellow=true};
}
