#include "mbdiag.h"
#include "mbdiag_config.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static MdStore store;
static MdRecord current;
static bool active;
static uint32_t totals[6],orphan_events,begin_max_us,commit_max_us;
static esp_timer_handle_t pulse_timer;
static bool trigger_ready;
static int trigger_init_error;
static int64_t pulse_rise,pulse_fall;
static uint32_t pulse_id;
static void pulse_low(void *arg){
    (void)arg;
    gpio_set_level(MB_DIAG_TRIGGER_GPIO,0);
    portENTER_CRITICAL(&lock);pulse_fall=esp_timer_get_time();portEXIT_CRITICAL(&lock);
}
void mbdiag_init(void){
    md_store_init(&store);
    if(MB_DIAG_TRIGGER_ENABLE){
        if(!GPIO_IS_VALID_OUTPUT_GPIO(MB_DIAG_TRIGGER_GPIO)){trigger_init_error=ESP_ERR_INVALID_ARG;return;}
        gpio_config_t c={.pin_bit_mask=1ULL<<((unsigned)MB_DIAG_TRIGGER_GPIO & 63u),.mode=GPIO_MODE_OUTPUT};
        trigger_init_error=gpio_config(&c);
        if(trigger_init_error==ESP_OK)trigger_init_error=gpio_set_level(MB_DIAG_TRIGGER_GPIO,0);
        const esp_timer_create_args_t t={.callback=pulse_low,.name="mbdiag_pulse"};
        if(trigger_init_error==ESP_OK)trigger_init_error=esp_timer_create(&t,&pulse_timer);
        trigger_ready=trigger_init_error==ESP_OK;
    }
}
void mbdiag_begin(uint32_t id,const char *op,uint8_t slave,uint8_t function,uint16_t reg,uint16_t quantity){
    int64_t t=esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    current=(MdRecord){.id=id,.op=op,.slave=slave,.function=function,.reg=reg,.quantity=quantity,
        .expected=function==16?8:(uint16_t)(5+2*quantity),.reason="NONE",.start_us=esp_timer_get_time()};
    active=true;uint32_t us=(uint32_t)(esp_timer_get_time()-t);if(us>begin_max_us)begin_max_us=us;portEXIT_CRITICAL(&lock);
}
static void cost(int64_t start){
    uint32_t us=(uint32_t)(esp_timer_get_time()-start);
    if(us>current.hook_max_us)current.hook_max_us=us;
}
void mbdiag_end(int result){
    portENTER_CRITICAL(&lock);
    current.result=result;current.end_us=esp_timer_get_time();
    if(result && !current.error_us)current.error_us=current.end_us;
    int64_t t=esp_timer_get_time();
    md_store_commit(&store,&current);active=false;
    uint32_t us=(uint32_t)(esp_timer_get_time()-t);if(us>commit_max_us)commit_max_us=us;
    portEXIT_CRITICAL(&lock);
}
void mbdiag_tx(const uint8_t *data,size_t length){
    int64_t t=esp_timer_get_time();portENTER_CRITICAL(&lock);
    if(active){current.tx_start_us=t;current.tx_actual=(uint16_t)length;
        current.tx_len=(uint16_t)(length>MD_FRAME?MD_FRAME:length);
        memcpy(current.tx,data,current.tx_len);cost(t);}
    portEXIT_CRITICAL(&lock);
}
void mbdiag_tx_done(int count,int status){
    int64_t t=esp_timer_get_time();portENTER_CRITICAL(&lock);
    if(active){current.tx_done_us=t;current.tx_count=count;current.tx_result=status;cost(t);}
    portEXIT_CRITICAL(&lock);
}
void mbdiag_rx(const uint8_t *data,size_t length,bool discarded){
    int64_t t=esp_timer_get_time();portENTER_CRITICAL(&lock);
    if(active){
        current.rx_actual+=(uint32_t)length;
        if(discarded)current.unexpected_bytes+=(uint32_t)length;
        else if(length>current.expected)current.unexpected_bytes+=(uint32_t)(length-current.expected);
        if(current.segment_count<MD_SEGMENTS){
            size_t n=length>MD_RX-current.rx_len?MD_RX-current.rx_len:length;
            MdSegment *s=&current.segments[current.segment_count++];
            *s=(MdSegment){.offset=current.rx_len,.captured=(uint16_t)n,.actual=(uint16_t)length,.discarded=discarded,.observed_us=t};
            if(n)memcpy(current.rx+current.rx_len,data,n);
            current.rx_len+=(uint16_t)n;
        }else current.segment_drops++;
        cost(t);
    }else orphan_events++;
    portEXIT_CRITICAL(&lock);
}
void mbdiag_uart(int event,size_t length,bool timeout){
    int64_t t=esp_timer_get_time();int index=-1;
    switch(event){
        case UART_PARITY_ERR:index=0;break;case UART_FRAME_ERR:index=1;break;
        case UART_FIFO_OVF:index=2;break;case UART_BUFFER_FULL:index=3;break;
        case UART_BREAK:index=4;break;default:break;
    }
    portENTER_CRITICAL(&lock);
    if(index>=0)totals[index]++;
    if(active){
        if(index>=0)current.uart[index]++;
        if(event==UART_DATA){current.data_events++;current.data_event_bytes+=(uint32_t)length;
            if(!current.first_event_us)current.first_event_us=t;
            current.last_event_us=t;if(timeout)current.frame_us=t;}
        cost(t);
    }else orphan_events++;
    portEXIT_CRITICAL(&lock);
}
void mbdiag_flush(size_t bytes){
    portENTER_CRITICAL(&lock);if(active)current.flush_bytes+=(uint32_t)bytes;portEXIT_CRITICAL(&lock);
}
void mbdiag_frame(void){portENTER_CRITICAL(&lock);if(active)current.frame_us=esp_timer_get_time();portEXIT_CRITICAL(&lock);}
void mbdiag_validate(const char *reason,int code){
    portENTER_CRITICAL(&lock);
    if(active){current.validation_us=esp_timer_get_time();
        if(reason && !strcmp(current.reason,"NONE")){current.reason=reason;current.validation_code=code;}}
    portEXIT_CRITICAL(&lock);
}
void mbdiag_invalid(int internal_code){
    /* Called at the precise wait-result branch, before the controller's error log. */
    int64_t t=esp_timer_get_time();uint32_t id=0;
    portENTER_CRITICAL(&lock);
    if(active){current.invalid_response=true;current.error_us=t;current.internal_code=internal_code;id=current.id;}
    portEXIT_CRITICAL(&lock);
    if(trigger_ready){
        /* Repeated pulse requests are not stretched or delayed with sleeps. */
        gpio_set_level(MB_DIAG_TRIGGER_GPIO,1);
        esp_err_t e=esp_timer_start_once(pulse_timer,1000);
        if(e!=ESP_OK){gpio_set_level(MB_DIAG_TRIGGER_GPIO,0);}
        portENTER_CRITICAL(&lock);
        if(e==ESP_OK){current.trigger_us=esp_timer_get_time();pulse_rise=current.trigger_us;pulse_fall=0;pulse_id=id;}
        portEXIT_CRITICAL(&lock);
    }
}
static void hexline(char *out,size_t cap,const char *label,unsigned offset,const uint8_t *data,unsigned n){
    int start=snprintf(out,cap,"%s offset=%u:",label,offset);
    size_t pos=start>0?(size_t)start:0;
    for(unsigned i=0;i<n && pos+4<cap;i++)pos+=(size_t)snprintf(out+pos,cap-pos," %02X",data[i]);
}
bool mbdiag_export_line(char *out,size_t cap){
    static unsigned index,phase,offset,segment;
    const MdRecord *r;
    portENTER_CRITICAL(&lock);r=md_store_get(&store,index);portEXIT_CRITICAL(&lock);
    if(!r)return false;
    if(phase==0){
        uint32_t drops,orphans,begin_cost,commit_cost;portENTER_CRITICAL(&lock);drops=store.snapshot_drops;orphans=orphan_events;begin_cost=begin_max_us;commit_cost=commit_max_us;portEXIT_CRITICAL(&lock);
        snprintf(out,cap,"========== MODBUS ERROR SNAPSHOT ========== lost_snapshots=%"PRIu32" orphan_observations=%"PRIu32" begin_max_us=%"PRIu32" commit_max_us=%"PRIu32,drops,orphans,begin_cost,commit_cost);phase=12;return true;
    }
    if(phase==12){
        uint32_t v[6];portENTER_CRITICAL(&lock);memcpy(v,totals,sizeof(v));portEXIT_CRITICAL(&lock);
        snprintf(out,cap,"UART_TOTAL parity=%"PRIu32" framing=%"PRIu32" FIFO_overflow=%"PRIu32" RX_overflow=%"PRIu32" break=%"PRIu32"; framing_interrupt=ENABLED collision=UNAVAILABLE_HALF_DUPLEX",v[0],v[1],v[2],v[3],v[4]);phase=1;return true;
    }
    if(phase==1){
        snprintf(out,cap,"HISTORY id=%"PRIu32" op=%s result=0x%x start_us=%"PRId64" rtt_us=%"PRId64" reason=%s validation_code=%d internal_result=%d",r->id,r->op,r->result,r->start_us,r->end_us-r->start_us,r->reason,r->validation_code,r->internal_code);
        phase=2;
    }else if(phase==2){
        snprintf(out,cap,"FRAME id=%"PRIu32" expected_slave=%u expected_fc=%u expected_rx=%u TX_actual=%u TX_captured=%u RX_observed=%"PRIu32" RX_captured=%u discarded_pending=%"PRIu32" segment_drops=%"PRIu32" unexpected_bytes=%"PRIu32,r->id,r->slave,r->function,r->expected,r->tx_actual,r->tx_len,r->rx_actual,r->rx_len,r->flush_bytes,r->segment_drops,r->unexpected_bytes);phase++;
    }else if(phase==3){
        snprintf(out,cap,"TIMESTAMPS id=%"PRIu32" request=%"PRId64" tx_call=%"PRId64" tx_wait_return=%"PRId64" uart_first_event=%"PRId64" uart_last_event=%"PRId64,r->id,r->start_us,r->tx_start_us,r->tx_done_us,r->first_event_us,r->last_event_us);phase++;
    }else if(phase==4){
        snprintf(out,cap,"TIMESTAMPS frame_event=%"PRId64" validation=%"PRId64" error=%"PRId64" end=%"PRId64" tx_API_us=%"PRId64" hook_max_us=%"PRIu32,r->frame_us,r->validation_us,r->error_us,r->end_us,r->tx_done_us&&r->tx_start_us?r->tx_done_us-r->tx_start_us:-1,r->hook_max_us);phase++;
    }else if(phase==5){
        snprintf(out,cap,"WIRE_TIMING first/last_byte=UNAVAILABLE DE_edge=UNAVAILABLE turnaround=UNAVAILABLE RX_duration=UNAVAILABLE max_interbyte_gap=UNAVAILABLE; timestamps above are task observations, 0=not observed");phase++;
    }else if(phase==6){
        snprintf(out,cap,"UART id=%"PRIu32" parity=%"PRIu32" framing=%"PRIu32" FIFO_overflow=%"PRIu32" RX_overflow=%"PRIu32" break=%"PRIu32" collision=UNAVAILABLE_HALF_DUPLEX data_events=%"PRIu32" bytes_in_events=%"PRIu32" tx_accepted=%d tx_wait_status=0x%x",r->id,r->uart[0],r->uart[1],r->uart[2],r->uart[3],r->uart[4],r->data_events,r->data_event_bytes,r->tx_count,r->tx_result);phase++;offset=0;
    }else if(phase==7){
        unsigned n=r->tx_len-offset;if(n>16)n=16;
        if(r->tx_len)hexline(out,cap,"TX RAW",offset,r->tx+offset,n);
        else snprintf(out,cap,"TX RAW: UNAVAILABLE (no UART write observed)");
        offset+=n;
        if(offset>=r->tx_len){phase=8;segment=0;}
    }else if(phase==8){
        if(segment<r->segment_count){
            const MdSegment *s=&r->segments[segment];MdAnalysis a=md_analyze(r,s);
            char slave[16]="UNAVAILABLE",function[16]="UNAVAILABLE",received[16]="UNAVAILABLE",calculated[16]="UNAVAILABLE",valid[16]="UNAVAILABLE",code[16]="NONE";
            if(s->captured>0)snprintf(slave,sizeof(slave),"%u",a.slave);
            if(s->captured>1)snprintf(function,sizeof(function),"%u",a.function);
            if(a.crc_available){snprintf(received,sizeof(received),"0x%04x",a.crc_received);snprintf(calculated,sizeof(calculated),"0x%04x",a.crc_calculated);snprintf(valid,sizeof(valid),"%s",a.crc_ok?"YES":"NO");}
            if(a.exception)snprintf(code,sizeof(code),s->captured>=5?"%u":"UNAVAILABLE",a.exception_code);
            snprintf(out,cap,"RX segment=%u actual=%u captured=%u discarded=%u read_observed_us=%"PRId64" slave=%s fc=%s analysis=%s CRC_received=%s CRC_calculated=%s CRC_valid=%s exception=%u code=%s",segment,s->actual,s->captured,s->discarded,s->observed_us,slave,function,a.independent,received,calculated,valid,a.exception,code);
            phase=9;offset=0;
        }else{snprintf(out,cap,"RX RAW complete; no segment means no bytes available to port capture");phase=10;}
    }else if(phase==9){
        const MdSegment *s=&r->segments[segment];unsigned n=s->captured-offset;if(n>16)n=16;
        hexline(out,cap,"RX RAW",offset,r->rx+s->offset+offset,n);offset+=n;
        if(offset>=s->captured){segment++;phase=8;}
    }else if(phase==10){
        int64_t rise,fall;uint32_t id;portENTER_CRITICAL(&lock);rise=pulse_rise;fall=pulse_fall;id=pulse_id;portEXIT_CRITICAL(&lock);
        snprintf(out,cap,"TRIGGER id=%"PRIu32" generated=%s rise_us=%"PRId64" measured_width_us=%"PRId64" enabled=%u gpio=%d init_error=0x%x invalid_response=%u",r->id,r->trigger_us?"YES":"NO",r->trigger_us,id==r->id&&fall?fall-rise:-1,MB_DIAG_TRIGGER_ENABLE,MB_DIAG_TRIGGER_GPIO,trigger_init_error,r->invalid_response);phase=11;
    }else{
        index++;
        portENTER_CRITICAL(&lock);bool more=md_store_get(&store,index)!=NULL;
        if(!more)md_store_release(&store);
        portEXIT_CRITICAL(&lock);
        if(more){phase=1;return mbdiag_export_line(out,cap);}
        index=phase=0;snprintf(out,cap,"========== END MODBUS ERROR SNAPSHOT ==========");
    }
    return true;
}
