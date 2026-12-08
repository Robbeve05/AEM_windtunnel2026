#include "mbdiag_core.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static MdStore store;
static MdRecord r;
static MdAnalysis frame(uint8_t *p,size_t n){
    uint16_t crc=md_crc16(p,n);p[n]=(uint8_t)crc;p[n+1]=(uint8_t)(crc>>8);
    memcpy(r.rx,p,n+2);r.segments[0]=(MdSegment){.captured=(uint16_t)(n+2),.actual=(uint16_t)(n+2)};
    return md_analyze(&r,&r.segments[0]);
}
int main(void){
    assert(md_crc16((const uint8_t *)"123456789",9)==0x4b37);
    const uint8_t query[]={1,3,0,0,0,10};assert(md_crc16(query,6)==0xcdc5);
    r=(MdRecord){.slave=1,.function=16,.reg=99,.quantity=2,.expected=8};
    uint8_t p[16]={1,16,0,99,0,2};MdAnalysis a=frame(p,6);
    assert(a.crc_ok&&!strcmp(a.independent,"VALID_EXPECTED_FRAME"));
    r.rx[3]^=1;a=md_analyze(&r,&r.segments[0]);assert(!a.crc_ok&&!strcmp(a.independent,"CRC_MISMATCH"));
    p[0]=2;a=frame(p,6);assert(a.crc_ok&&!strcmp(a.independent,"SLAVE_MISMATCH"));
    p[0]=1;p[1]=3;a=frame(p,6);assert(!strcmp(a.independent,"FUNCTION_MISMATCH"));
    p[1]=16;p[3]=98;a=frame(p,6);assert(!strcmp(a.independent,"WRITE_ECHO_MISMATCH"));
    p[1]=0x90;p[2]=2;a=frame(p,3);assert(a.exception&&a.exception_code==2&&a.crc_ok);
    assert(!strcmp(a.independent,"MODBUS_EXCEPTION"));
    p[1]=16;a=frame(p,4);assert(!strcmp(a.independent,"INCOMPLETE_FRAME"));
    a=frame(p,8);assert(!strcmp(a.independent,"EXTRA_BYTES"));
    r.segments[0].actual++;a=md_analyze(&r,&r.segments[0]);assert(!a.crc_available&&!strcmp(a.independent,"CAPTURE_TRUNCATED"));
    r.segments[0].actual=r.segments[0].captured=2;a=md_analyze(&r,&r.segments[0]);assert(!a.crc_available);
    r=(MdRecord){.slave=1,.function=3,.quantity=2,.expected=9};
    uint8_t data[]={1,3,4,0xeb,0x31,0,0,0,0};
    a=frame(data,7);assert(a.crc_ok&&!strcmp(a.independent,"VALID_EXPECTED_FRAME"));
    data[2]=2;a=frame(data,7);assert(!strcmp(a.independent,"READ_BYTECOUNT_MISMATCH"));
    puts("PASS independent CRC known vectors, corruption, slave/function/echo, exception, incomplete/extra/truncated frames and FC03 count");
    md_store_init(&store);r=(MdRecord){0};
    for(unsigned id=1;id<=60;id++){r.id=id;md_store_commit(&store,&r);}
    r.id=61;r.result=0x108;r.tx[0]=0x42;r.rx[0]=0x87;md_store_commit(&store,&r);
    assert(md_store_get(&store,0)->id==30&&md_store_get(&store,31)->id==61);
    assert(md_store_get(&store,31)->tx[0]==0x42&&md_store_get(&store,31)->rx[0]==0x87);
    for(unsigned id=62;id<130;id++){r.id=id;r.result=id==80?0x108:0;md_store_commit(&store,&r);}
    assert(store.snapshot_drops==1);
    assert(md_store_get(&store,0)->id==30&&md_store_get(&store,31)->id==61);
    md_store_release(&store);assert(!md_store_get(&store,0));
    r.id=130;r.result=0x108;md_store_commit(&store,&r);
    assert(md_store_get(&store,31)->id==130&&md_store_get(&store,0)->id==99);
    puts("PASS 32-record wrap, immutable failed-frame snapshot during new traffic, bounded busy snapshot accounting, and re-arm");
    printf("Preallocated store=%zu bytes, record=%zu bytes\n",sizeof(store),sizeof(r));
    return 0;
}
