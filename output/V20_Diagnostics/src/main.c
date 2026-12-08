/* Standalone Waveshare V20 tester: Espressif ESP-Modbus 2.1.4.
 * Safety/output drivers are copied unchanged; no production V20Modbus,
 * ControlTask, HMI, network, sensor or PID code is linked. */
#include "AppConfig.h"
#include "bench_core.h"
#include "ApplicationTasks.h"
#include "DigitalOutputs.h"
#include "I2CBus.h"
#include "SafetyIO.h"
#include "mbcontroller.h"
#include "driver/uart.h"
#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"
#include "esp_err.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbdiag.h"
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

EventGroupHandle_t handle_ButtonEventGroup;
static QueueHandle_t jobs,results,commands,logs;
static portMUX_TYPE shared_lock=portMUX_INITIALIZER_UNLOCKED;
static bool run_permission,ack_permission,console_stop;
static uint32_t permission_generation,supervisor_ms,log_drops;
static void *master;
static bool stack_ready;
static BenchLeds shared_lamps;
static Bench bench;
typedef struct { char text[256]; } LogLine;
typedef struct { int kind; float value; } Command;
enum { CMD_HZ,CMD_PERIOD,CMD_READ,CMD_CONTROL,CMD_STATUS };
static uint32_t clock_ms(void) { return (uint32_t)(esp_timer_get_time()/1000); }
static void log_line(const char *format,...) {
    LogLine line;va_list args;va_start(args,format);vsnprintf(line.text,sizeof(line.text),format,args);va_end(args);
    if(logs && xQueueSend(logs,&line,0)!=pdTRUE){portENTER_CRITICAL(&shared_lock);log_drops++;portEXIT_CRITICAL(&shared_lock);}
}
static void print_help(void) {
    puts("\nV20 LOSSE MODBUS TEST - Espressif ESP-Modbus 2.1.4");
    printf("RS485 UART1 TX17 RX18 DE21, %d baud, 8E1, slave %d, response %u ms.\n",TEST_BAUD,TEST_SLAVE,TEST_RESPONSE_MS);
    puts("Start in READ-ONLY, relais uit. Geen software START of RESET.");
    puts("Commando's: help | status | mode read | mode control | hz 0..50 | period 100 | period 40 | stop");
    puts("Draaien: mode control, hz 5, fysieke RESET indrukken/loslaten, wacht READY, fysieke START.");
    puts("STOP: fysieke STOP of 'stop'. Noodstop en veiligheidsrelais blijven noodzakelijk.");
    puts("Sluiten van de monitor is GEEN stopcommando. Stop de motor voor flashen/herstellen.\n");
}
static void report_status(void) {
    DigitalOutputStatus output;DigitalOutputs_GetStatus(&output);
    log_line("STATE=%s reason=%s mode=%s target_hz=%.2f actual_hz=%.2f zsw=0x%04x relay_req=%u relay_ack=%u outputs_ok=%u interval_ms=%lu",
        Bench_StateName(bench.state),bench.reason,bench.read_only?"READ":"CONTROL",(double)bench.target_hz,(double)bench.actual_hz,
        bench.status_word,bench.relay,output.vfd_acknowledged,output.confirmed_valid,(unsigned long)bench.period_ms);
    uint32_t drops;portENTER_CRITICAL(&shared_lock);drops=log_drops;portEXIT_CRITICAL(&shared_lock);
    log_line("COUNTERS tx=%lu rx_ok=%lu errors=%lu timeouts=%lu cancelled=%lu rtt_max_us=%lu write_gap_max_ms=%lu late_writes=%lu log_drops=%lu",
        (unsigned long)bench.tx_count,(unsigned long)bench.rx_count,(unsigned long)bench.errors,(unsigned long)bench.timeouts,
        (unsigned long)bench.cancelled,(unsigned long)bench.max_rtt_us,(unsigned long)bench.max_write_gap_ms,
        (unsigned long)bench.deadline_misses,(unsigned long)drops);
}
static void supervisor(void *arg) {
    (void)arg;BenchButton start={0},reset={0};TickType_t wake=xTaskGetTickCount();uint32_t last_report=0;
    BenchState previous=BENCH_FAULT;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    for(;;){
        uint32_t now=clock_ms();ESP_ERROR_CHECK(esp_task_wdt_reset());
        SafetySnapshot s=SafetyIO_Read();DigitalOutputStatus out;DigitalOutputs_GetStatus(&out);
        bool reset_edge=Bench_Button(&reset,s.reset_pressed,true,s.valid&&!s.estop_pressed,now);
        bool start_edge=Bench_Button(&start,s.start_pressed,false,s.valid&&!s.estop_pressed,now);
        bool stop=SafetyIO_StopPending() || !s.stop_ok;
        portENTER_CRITICAL(&shared_lock);
        stop=stop||console_stop;console_stop=false;
        if(stop||!s.valid||s.estop_pressed||!s.relay_ok||!out.confirmed_valid)run_permission=ack_permission=false;
        portEXIT_CRITICAL(&shared_lock);
        (void)SafetyIO_Stop(); /* Consume only after cancelling queued RUN permission. */
        if(reset_edge && s.valid && s.commissioned && s.relay_ok && !s.estop_pressed && s.stop_ok && out.confirmed_valid)SafetyIO_Acknowledge();
        BenchInputs inputs={.healthy=s.valid&&s.commissioned&&s.relay_ok&&!s.estop_pressed&&out.confirmed_valid&&SafetyIO_Fault()==FAULT_NONE&&
                (!s.vfd_fault_available||!s.vfd_fault)&&(!s.contactor_available||s.contactor_ok),
            .estop=s.estop_pressed||SafetyIO_Fault()==FAULT_EMERGENCY_STOP,.stop=stop,.reset_edge=reset_edge,.start_edge=start_edge,
            .relay_ack=out.confirmed_valid&&out.vfd_acknowledged};
        /* Act on physical STOP/fault before accepting a completed transaction. */
        if(inputs.estop)Bench_Fault(&bench,"EMERGENCY_STOP",now);
        else if(!inputs.healthy)Bench_Fault(&bench,"SAFETY_OR_OUTPUTS",now);
        if(inputs.stop)Bench_Stop(&bench,now);
        BenchResult result;
        if(xQueueReceive(results,&result,0)==pdTRUE)Bench_Complete(&bench,&result);
        Command c;
        for(unsigned n=0;n<8 && xQueueReceive(commands,&c,0)==pdTRUE;n++){
            if(c.kind==CMD_HZ)log_line("hz: %s",Bench_SetHz(&bench,c.value)?"OK":"ONGELDIG (0..50 Hz)");
            else if(c.kind==CMD_PERIOD)log_line("period: %s",Bench_SetPeriod(&bench,(uint32_t)c.value)?"OK":"alleen 40/100 ms, alleen stilstaand");
            else if(c.kind==CMD_READ || c.kind==CMD_CONTROL){
                if(bench.state==BENCH_RUNNING||bench.state==BENCH_STARTING||bench.state==BENCH_STOPPING)log_line("Stop eerst; modus tijdens draaien geweigerd.");
                else Bench_SetReadOnly(&bench,c.kind==CMD_READ,now);
            } else report_status();
        }
        Bench_Step(&bench,&inputs,now);
        BenchLeds led=Bench_Indicators(&bench,now,inputs.estop);
        StatusIndicator lamps={.red=led.red,.amber=led.yellow,.green=led.green};
        bool enabled=bench.relay && inputs.healthy;
        if(!DigitalOutputs_Set(enabled,lamps))Bench_Fault(&bench,"OUTPUT_ACK_FAILED",now);
        DigitalOutputs_GetStatus(&out);
        portENTER_CRITICAL(&shared_lock);
        run_permission=(bench.state==BENCH_STARTING||bench.state==BENCH_RUNNING)&&!bench.read_only&&inputs.healthy&&!stop&&out.confirmed_valid&&out.vfd_acknowledged;
        ack_permission=bench.state==BENCH_PREPARE&&inputs.healthy&&!stop;
        shared_lamps=Bench_Indicators(&bench,now,inputs.estop);
        permission_generation=bench.generation;supervisor_ms=clock_ms();
        bool master_ready=stack_ready;
        portEXIT_CRITICAL(&shared_lock);
        BenchJob job;
        if(master_ready && Bench_Next(&bench,clock_ms(),&job) && xQueueSend(jobs,&job,0)!=pdTRUE)Bench_Fault(&bench,"REQUEST_QUEUE",now);
        if(previous!=bench.state || now-last_report>=1000){report_status();last_report=now;previous=bench.state;}
        vTaskDelayUntil(&wake,pdMS_TO_TICKS(10));
    }
}
static void worker(void *arg) {
    (void)arg;ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    mb_communication_info_t cfg={.ser_opts={.port=MODBUS_UART_PORT,.mode=MB_RTU,.baudrate=TEST_BAUD,
        .parity=UART_PARITY_EVEN,.uid=0,.response_tout_ms=TEST_RESPONSE_MS,.data_bits=UART_DATA_8_BITS,.stop_bits=UART_STOP_BITS_1}};
    ESP_ERROR_CHECK(mbc_master_create_serial(&cfg,&master));
    ESP_ERROR_CHECK(uart_set_pin(MODBUS_UART_PORT,MODBUS_TX_PIN,MODBUS_RX_PIN,MODBUS_DE_PIN,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_set_mode(MODBUS_UART_PORT,UART_MODE_RS485_HALF_DUPLEX));
    const mb_parameter_descriptor_t descriptor={.cid=0,.param_key="status",.param_units="word",.mb_slave_addr=TEST_SLAVE,
        .mb_param_type=MB_PARAM_HOLDING,.mb_reg_start=109,.mb_size=2,.param_offset=0,.param_type=PARAM_TYPE_U16,.param_size=4,.access=PAR_PERMS_READ};
    ESP_ERROR_CHECK(mbc_master_set_descriptor(master,&descriptor,1));
    ESP_ERROR_CHECK(mbc_master_start(master));
    portENTER_CRITICAL(&shared_lock);stack_ready=true;portEXIT_CRITICAL(&shared_lock);
    log_line("ESP-Modbus 2.1.4 gereed. Runtime response timeout=%u ms, V20 watchdog wordt NIET gewijzigd.",TEST_RESPONSE_MS);
    log_line("MB_DIAG v1: raw TX/RX, 32-transaction frozen history, UART error events; GPIO trigger disabled by default");
    for(;;){
        BenchJob job;ESP_ERROR_CHECK(esp_task_wdt_reset());
        if(xQueueReceive(jobs,&job,pdMS_TO_TICKS(20))!=pdTRUE)continue;
        BenchResult r={.job=job};uint32_t now=clock_ms();
        bool permitted;
        portENTER_CRITICAL(&shared_lock);
        permitted=now-supervisor_ms<50 && job.generation==permission_generation &&
            (job.op==OP_RUN?run_permission:ack_permission);
        portEXIT_CRITICAL(&shared_lock);
        if((job.op==OP_RUN||job.op==OP_ACK) && (!permitted || SafetyIO_Fault()!=FAULT_NONE || SafetyIO_StopPending()))r.cancelled=true;
        else {
            bool write=job.op==OP_RUN||job.op==OP_STOP||job.op==OP_ACK;
            mb_param_request_t request={.slave_addr=TEST_SLAVE,.command=write?16:3,
                .reg_start=write?99:job.op==OP_REFERENCE?15:109,.reg_size=job.op==OP_REFERENCE?1:2};
            r.words[0]=job.stw;r.words[1]=job.hsw;
            mbdiag_begin(job.id,Bench_OpName(job.op),TEST_SLAVE,request.command,request.reg_start,request.reg_size);
            int64_t started=esp_timer_get_time();
            r.error=mbc_master_send_request(master,&request,r.words);
            r.duration_us=(uint32_t)(esp_timer_get_time()-started);r.timeout=r.error==ESP_ERR_TIMEOUT;
        }
        r.completed_ms=clock_ms();
        /* Publish outcome before low-priority serial formatting; never retry RUN. */
        if(xQueueSend(results,&r,0)!=pdTRUE){portENTER_CRITICAL(&shared_lock);run_permission=false;portEXIT_CRITICAL(&shared_lock);abort();}
        if(!r.cancelled)mbdiag_end(r.error); /* safety result is already queued */
        log_line("MB id=%lu op=%s reg=%u stw=0x%04x hsw=%u result=%s rtt_us=%lu zsw=0x%04x raw_hz=%u",
            (unsigned long)job.id,Bench_OpName(job.op),(job.op==OP_STATUS?109:job.op==OP_REFERENCE?15:99),job.stw,job.hsw,
            r.cancelled?"CANCELLED":esp_err_to_name(r.error),(unsigned long)r.duration_us,
            job.op==OP_STATUS?r.words[0]:0,job.op==OP_STATUS?r.words[1]:0);
    }
}
static void console(void *arg) {
    (void)arg;char line[96];size_t used=0;bool overflow=false;
    int flags=fcntl(STDIN_FILENO,F_GETFL,0);if(flags>=0)(void)fcntl(STDIN_FILENO,F_SETFL,flags|O_NONBLOCK);
    print_help();
    for(;;){
        LogLine log;
        for(unsigned n=0;n<32&&xQueueReceive(logs,&log,0)==pdTRUE;n++)puts(log.text);
        char diagnostic[512];
        for(unsigned n=0;n<2 && mbdiag_export_line(diagnostic,sizeof(diagnostic));n++)puts(diagnostic);
        char ch;
        for(unsigned n=0;n<64&&read(STDIN_FILENO,&ch,1)==1;n++){
            if(ch=='\r'||ch=='\n'){
                if(used && !overflow){
                    line[used]=0;Command command={.kind=CMD_STATUS};bool recognized=true;
                    if(!strcmp(line,"help")) {print_help();recognized=false;}
                    else if(!strcmp(line,"stop")) {portENTER_CRITICAL(&shared_lock);console_stop=true;run_permission=false;portEXIT_CRITICAL(&shared_lock);recognized=false;puts("STOP aangevraagd");}
                    else if(!strcmp(line,"mode read"))command.kind=CMD_READ;
                    else if(!strcmp(line,"mode control"))command.kind=CMD_CONTROL;
                    else if(!strcmp(line,"status"))command.kind=CMD_STATUS;
                    else if(!strncmp(line,"hz ",3)||!strncmp(line,"period ",7)){
                        bool hz=line[0]=='h';char *end=NULL;char *value=line+(hz?3:7);command.value=strtof(value,&end);command.kind=hz?CMD_HZ:CMD_PERIOD;
                        if(!end||end==value||*end||!isfinite(command.value)||(!hz&&command.value!=40&&command.value!=100)){puts("Ongeldige waarde");recognized=false;}
                    } else {puts("Onbekend commando; typ help. START en RESET zijn alleen fysiek.");recognized=false;}
                    if(recognized && xQueueSend(commands,&command,0)!=pdTRUE)puts("Commandowachtrij vol");
                }
                used=0;overflow=false;
            } else if((unsigned char)ch>=32) {if(used<sizeof(line)-1)line[used++]=ch;else overflow=true;}
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
static void rgb_led(void *arg) {
    (void)arg;rmt_channel_handle_t channel=NULL;rmt_encoder_handle_t encoder=NULL;
    rmt_tx_channel_config_t cfg={.gpio_num=BOARD_HEARTBEAT_LED_GPIO,.clk_src=RMT_CLK_SRC_DEFAULT,
        .resolution_hz=10000000,.mem_block_symbols=64,.trans_queue_depth=1};
    rmt_bytes_encoder_config_t bits={.bit0={.level0=1,.duration0=4,.level1=0,.duration1=8},
        .bit1={.level0=1,.duration0=8,.level1=0,.duration1=4},.flags.msb_first=1};
    esp_err_t error=rmt_new_tx_channel(&cfg,&channel);
    if(error==ESP_OK)error=rmt_new_bytes_encoder(&bits,&encoder);
    if(error==ESP_OK)error=rmt_enable(channel);
    if(error!=ESP_OK){log_line("RGB init fout: %s",esp_err_to_name(error));vTaskDelete(NULL);return;}
    static uint8_t grb[3];const rmt_transmit_config_t tx={.loop_count=0};
    for(;;){
        BenchLeds led;uint32_t stamp;
        portENTER_CRITICAL(&shared_lock);led=shared_lamps;stamp=supervisor_ms;portEXIT_CRITICAL(&shared_lock);
        if(clock_ms()-stamp>=100)led=(BenchLeds){.red=true};
        grb[0]=led.green||led.yellow?12:0;grb[1]=led.red?25:led.yellow?12:0;grb[2]=led.blue?18:0;
        error=rmt_transmit(channel,encoder,grb,sizeof(grb),&tx);
        if(error==ESP_OK)error=rmt_tx_wait_all_done(channel,10);
        if(error!=ESP_OK){log_line("RGB update fout: %s",esp_err_to_name(error));vTaskDelete(NULL);return;}
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
void app_main(void) {
    SafetyIO_Init();
    mbdiag_init();
    bool outputs=I2CBus_Init();
    jobs=xQueueCreate(1,sizeof(BenchJob));results=xQueueCreate(1,sizeof(BenchResult));commands=xQueueCreate(8,sizeof(Command));logs=xQueueCreate(64,sizeof(LogLine));
    handle_ButtonEventGroup=xEventGroupCreate();
    ESP_ERROR_CHECK(jobs&&results&&commands&&logs&&handle_ButtonEventGroup?ESP_OK:ESP_ERR_NO_MEM);
    Bench_Init(&bench,clock_ms());
    if(!outputs)Bench_Fault(&bench,"OUTPUT_INIT_FAILED",clock_ms());
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(supervisor,"SafetyTest",6144,NULL,8,NULL,0)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(worker,"V20Espressif",6144,NULL,5,NULL,1)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(console,"TestConsole",4096,NULL,1,NULL,0)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreatePinnedToCore(rgb_led,"TestRGB",3072,NULL,1,NULL,0)==pdPASS?ESP_OK:ESP_ERR_NO_MEM);
}
