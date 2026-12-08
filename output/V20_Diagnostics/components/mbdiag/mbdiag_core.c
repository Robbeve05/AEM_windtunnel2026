#include "mbdiag_core.h"
#include <string.h>
uint16_t md_crc16(const uint8_t *bytes,size_t n) {
    uint16_t crc=0xffff;
    for(size_t i=0;i<n;i++) {
        crc^=bytes[i];
        for(unsigned b=0;b<8;b++)crc=(uint16_t)((crc>>1)^((crc&1)?0xa001:0));
    }
    return crc;
}
MdAnalysis md_analyze(const MdRecord *r,const MdSegment *s) {
    MdAnalysis a={.independent="NO_BYTES"};
    if(!s || !s->captured)return a;
    const uint8_t *p=r->rx+s->offset;size_t n=s->captured;
    a.available=true;a.slave=p[0];
    if(n>1)a.function=p[1];
    if(s->actual!=s->captured){a.independent="CAPTURE_TRUNCATED";return a;}
    if(n<4){a.independent="SHORT_RTU";return a;}
    a.crc_available=true;a.crc_received=(uint16_t)(p[n-2]|((uint16_t)p[n-1]<<8));
    a.crc_calculated=md_crc16(p,n-2);a.crc_ok=a.crc_received==a.crc_calculated;
    a.exception=(p[1]&0x80)!=0;
    if(a.exception && n>=5)a.exception_code=p[2];
    if(!a.crc_ok)a.independent="CRC_MISMATCH";
    else if(p[0]!=r->slave)a.independent="SLAVE_MISMATCH";
    else if((p[1]&0x7f)!=r->function)a.independent="FUNCTION_MISMATCH";
    else if(a.exception)a.independent=n==5?"MODBUS_EXCEPTION":"EXCEPTION_LENGTH";
    else if(n!=r->expected)a.independent=n>r->expected?"EXTRA_BYTES":"INCOMPLETE_FRAME";
    else if(p[1]==3 && p[2]!=2*r->quantity)a.independent="READ_BYTECOUNT_MISMATCH";
    else if(p[1]==16 && ((uint16_t)(p[2]<<8|p[3])!=r->reg || (uint16_t)(p[4]<<8|p[5])!=r->quantity))a.independent="WRITE_ECHO_MISMATCH";
    else a.independent="VALID_EXPECTED_FRAME";
    return a;
}
void md_store_init(MdStore *s){memset(s,0,sizeof(*s));s->frozen=-1;}
void md_store_commit(MdStore *s,const MdRecord *r){
    MdBank *b=&s->bank[s->active];b->records[b->next]=*r;
    b->next=(b->next+1)%MD_HISTORY;if(b->count<MD_HISTORY)b->count++;
    if(r->result){
        if(s->frozen>=0){s->snapshot_drops++;return;}
        s->frozen=(int)s->active;s->active^=1;
        s->bank[s->active].count=0;s->bank[s->active].next=0;
    }
}
const MdRecord *md_store_get(const MdStore *s,unsigned index){
    if(s->frozen<0)return NULL;
    const MdBank *b=&s->bank[s->frozen];if(index>=b->count)return NULL;
    return &b->records[(b->next+MD_HISTORY-b->count+index)%MD_HISTORY];
}
void md_store_release(MdStore *s){s->frozen=-1;}
