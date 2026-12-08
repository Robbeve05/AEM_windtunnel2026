#include "bench_core.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
static uint32_t now_ms;
static BenchInputs safe={.healthy=true};
static BenchJob next(Bench *b) {
    BenchJob job;
    for(unsigned n=0;n<2000;n++){now_ms+=2;Bench_Step(b,&safe,now_ms);if(Bench_Next(b,now_ms,&job))return job;}
    assert(!"No request");return (BenchJob){0};
}
static void done(Bench *b,BenchJob job,uint16_t word0,uint16_t word1) {
    BenchResult r={.job=job,.completed_ms=now_ms+5,.duration_us=5000,.words={word0,word1}};
    now_ms+=5;Bench_Complete(b,&r);Bench_Step(b,&safe,now_ms);
}
static void prepare(Bench *b) {
    now_ms=1000;safe=(BenchInputs){.healthy=true};Bench_Init(b,now_ms);
    safe.reset_edge=true;Bench_Step(b,&safe,now_ms);assert(b->state==BENCH_FAULT);safe.reset_edge=false;
    Bench_SetReadOnly(b,false,now_ms);
    safe.reset_edge=true;Bench_Step(b,&safe,now_ms);safe.reset_edge=false;
    assert(b->state==BENCH_PREPARE && !b->relay);
    BenchJob job=next(b);assert(job.op==OP_REFERENCE);done(b,job,5000,0);
    job=next(b);assert(job.op==OP_STOP && job.stw==0x047e && job.hsw==0);done(b,job,0,0);
    job=next(b);assert(job.op==OP_STATUS);done(b,job,0x0221,0);
    assert(b->relay && b->state==BENCH_PREPARE);
    safe.relay_ack=true;
    for(unsigned n=0;n<20 && b->state!=BENCH_READY;n++){
        job=next(b);done(b,job,job.op==OP_STATUS?0xeb31:0,0);
    }
    assert(b->state==BENCH_READY);
}
static void start(Bench *b) {
    safe.start_edge=true;Bench_Step(b,&safe,++now_ms);safe.start_edge=false;
    assert(b->state==BENCH_STARTING);
    for(unsigned n=0;n<20 && b->state!=BENCH_RUNNING;n++) {
        BenchJob job=next(b);
        if(job.op==OP_RUN)assert(job.stw==0x047f && job.hsw==0);
        done(b,job,job.op==OP_STATUS?0x0237:0,0);
    }
    assert(b->state==BENCH_RUNNING);
}
int main(void) {
    BenchButton reset={0};
    assert(!Bench_Button(&reset,true,true,true,0));
    assert(!Bench_Button(&reset,false,true,true,40));
    assert(!Bench_Button(&reset,false,true,true,80)); /* held RESET at boot is not accepted */
    assert(!Bench_Button(&reset,true,true,false,100));
    assert(!Bench_Button(&reset,true,true,false,140));
    assert(!Bench_Button(&reset,false,true,true,160));
    assert(!Bench_Button(&reset,false,true,true,200)); /* press during E-stop does not count */
    assert(!Bench_Button(&reset,true,true,true,220));
    assert(!Bench_Button(&reset,true,true,true,260));
    assert(!Bench_Button(&reset,false,true,true,280));
    assert(Bench_Button(&reset,false,true,true,320));
    puts("PASS debounced RESET release, held button at boot, new safe press required after E-stop");
    Bench b;Bench_Init(&b,0);
    BenchLeds led=Bench_Indicators(&b,100,false);assert(led.yellow&&led.blue&&!led.green);
    b.state=BENCH_READY;led=Bench_Indicators(&b,100,false);assert(led.green&&!led.red);
    led=Bench_Indicators(&b,600,false);assert(!led.green);
    b.state=BENCH_RUNNING;led=Bench_Indicators(&b,600,false);assert(led.green&&!led.red);
    b.state=BENCH_STOPPING;led=Bench_Indicators(&b,600,false);assert(led.yellow&&!led.green);
    b.state=BENCH_FAULT;b.reason="MODBUS_ERROR";led=Bench_Indicators(&b,100,false);assert(led.red&&!led.green);
    led=Bench_Indicators(&b,600,true);assert(led.red);
    puts("PASS external/RGB LED policy: read-only, ready blink, running green, stopping yellow, fault and emergency red");
    /* Regression: real V20 OFF1 reply has bit 1 and bit 2 clear. */
    prepare(&b);assert(b.status_word==0xeb31);
    safe.start_edge=false;Bench_Step(&b,&safe,++now_ms);
    assert(b.state==BENCH_READY); /* No automatic RUN at 40 Hz. */
    assert(Bench_SetHz(&b,40));
    safe.start_edge=true;Bench_Step(&b,&safe,++now_ms);safe.start_edge=false;
    assert(b.state==BENCH_STARTING);
    BenchJob first;
    do {first=next(&b);if(first.op!=OP_RUN)done(&b,first,0xeb31,0);}while(first.op!=OP_RUN);
    assert(first.hsw==0);done(&b,first,0,0);
    b.status_word=0xeb31;Bench_Step(&b,&safe,++now_ms);
    assert(b.state==BENCH_STARTING); /* ACK alone does not release 40 Hz. */
    for(unsigned n=0;n<20 && b.state!=BENCH_RUNNING;n++){
        first=next(&b);if(first.op==OP_RUN)assert(first.hsw==0);
        done(&b,first,first.op==OP_STATUS?0xeb37:0,0);
    }
    assert(b.state==BENCH_RUNNING);
    do {first=next(&b);if(first.op!=OP_RUN)done(&b,first,0xeb37,0);}while(first.op!=OP_RUN);
    assert(first.hsw==13107);done(&b,first,0,0);
    b.status_word=0xeb35;Bench_Step(&b,&safe,++now_ms);
    assert(b.state==BENCH_FAULT&&!b.relay); /* Bit 1 still required while running. */
    puts("PASS real 0xeb31 READY, physical START, zero-Hz handshake, 40 Hz only after 0xeb37, running bit-1 loss faults");
    const uint16_t blocked[]={0xeb30,0xeb21,0xeb11,0xe931,0xeb39,0xeb71};
    for(unsigned n=0;n<sizeof(blocked)/sizeof(blocked[0]);n++){
        prepare(&b);b.state=BENCH_PREPARE;b.entered_ms=now_ms;
        b.status_word=blocked[n];b.last_stop_ack_ms=now_ms-2;
        b.status_request_ms=now_ms-1;b.status_reply_ms=now_ms;
        Bench_Step(&b,&safe,++now_ms);assert(b.state!=BENCH_READY);
        b.state=BENCH_READY;safe.start_edge=true;
        Bench_Step(&b,&safe,++now_ms);safe.start_edge=false;
        assert(b.state!=BENCH_STARTING);
    }
    puts("PASS not-ready, OFF2/OFF3, no control request, fault and on-inhibit still block READY and START");
    prepare(&b);assert(Bench_SetHz(&b,15));start(&b);
    assert(!Bench_SetHz(&b,NAN)&&!Bench_SetHz(&b,51)&&!Bench_SetHz(&b,-1));
    assert(!Bench_SetPeriod(&b,40));
    BenchJob job;
    do {job=next(&b);if(job.op!=OP_RUN)done(&b,job,0x0237,0);}while(job.op!=OP_RUN);
    assert(job.hsw==4915);done(&b,job,0,0);
    safe.stop=true;Bench_Step(&b,&safe,++now_ms);assert(b.state==BENCH_STOPPING);
    job=next(&b);assert(job.op==OP_STOP);done(&b,job,0,0);
    safe.stop=false;
    for(unsigned n=0;n<20 && b.state!=BENCH_READY;n++){job=next(&b);assert(job.op!=OP_RUN);done(&b,job,job.op==OP_STATUS?0xeb31:0,0);}
    assert(b.state==BENCH_READY);Bench_Step(&b,&safe,++now_ms);assert(b.state==BENCH_READY);
    assert(Bench_SetPeriod(&b,40));
    puts("PASS physical RESET/START, zero-Hz first RUN, frequency scaling, STOP confirmation, no automatic restart");
    /* First START timeout, changed HSW timeout and unchanged heartbeat all fail closed. */
    for(unsigned scenario=0;scenario<3;scenario++) {
        prepare(&b);
        if(scenario) {start(&b);Bench_SetHz(&b,scenario==1?30.0f:0.0f);}
        else {safe.start_edge=true;Bench_Step(&b,&safe,++now_ms);safe.start_edge=false;}
        do {job=next(&b);if(job.op!=OP_RUN)done(&b,job,0x0237,0);}while(job.op!=OP_RUN);
        BenchJob ignored;assert(!Bench_Next(&b,now_ms+10,&ignored));
        now_ms=job.queued_ms+81;Bench_Step(&b,&safe,now_ms);assert(b.state==BENCH_FAULT&&!b.relay&&b.pending);
        BenchResult r={.job=job,.completed_ms=now_ms,.duration_us=81000,.timeout=true,.error=1};Bench_Complete(&b,&r);
        assert(b.errors==1&&b.timeouts==1);
        assert(!Bench_Next(&b,now_ms+100,&ignored));
        for(unsigned n=0;n<20;n++){job=next(&b);assert(job.op!=OP_RUN);done(&b,job,job.op==OP_STATUS?0x0233:5000,0);}
        assert(b.state==BENCH_FAULT && b.stop_attempts==3);
    }
    puts("PASS timeout latch, 160 ms quarantine, one active request, bounded OFF1, no RUN retries");
    for(unsigned fault=0;fault<4;fault++) {
        prepare(&b);start(&b);
        if(fault==0)safe.estop=true;
        if(fault==1)safe.healthy=false;
        if(fault==2){b.status_word=0x0233;}
        if(fault==3){now_ms=b.status_reply_ms+600;}
        Bench_Step(&b,&safe,++now_ms);assert(b.state==BENCH_FAULT&&!b.relay);
        safe.healthy=true;safe.estop=false;Bench_Step(&b,&safe,++now_ms);assert(b.state==BENCH_FAULT);
    }
    prepare(&b);job=next(&b);
    BenchResult crc={.job=job,.completed_ms=now_ms+5,.duration_us=5000,.error=1};Bench_Complete(&b,&crc);
    assert(b.state==BENCH_FAULT && b.errors==1 && !b.relay);
    prepare(&b);job=next(&b);while(job.op!=OP_STATUS){done(&b,job,0,0);job=next(&b);}done(&b,job,0x023b,0);
    assert(b.state==BENCH_FAULT&&!b.relay);
    puts("PASS emergency, permissive/output loss, disabled drive, stale status, CRC/exception API error and genuine V20 fault");
    Bench_Init(&b,1000);now_ms=1000;
    for(unsigned n=0;n<10;n++){job=next(&b);assert(job.op==OP_STATUS||job.op==OP_REFERENCE);done(&b,job,job.op==OP_REFERENCE?5000:0x0233,0);}
    assert(b.read_only&&!b.relay);
    puts("PASS read-only never writes and never enables relay");
    return 0;
}
