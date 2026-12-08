from pathlib import Path
r=Path(r'C:\Software\AEM_windtunnel2026\output\V20_Diagnostics')
def edit(path,old,new,count=1):
 p=r/path;s=p.read_text();assert old in s,(path,old[:70]);p.write_text(s.replace(old,new,count))
b='components/esp-modbus/'
edit(b+'CMakeLists.txt','PRIV_REQUIRES ${priv_requires}','PRIV_REQUIRES ${priv_requires} mbdiag')
paths=['modbus/mb_ports/serial/port_serial.c','modbus/mb_transports/rtu/rtu_master.c','modbus/mb_objects/mb_master.c','modbus/mb_ports/common/port_event.c','modbus/mb_objects/functions/mbfuncholding_master.c']
for path in paths:
 p=r/b/path;s=p.read_text();p.write_text('#include "mbdiag.h"\n'+s)
p=b+'modbus/mb_ports/serial/port_serial.c'
edit(p,'    uint32_t flags;','    uint32_t flags;\n    uint8_t diag_discard[256]; /* bounded capture by the existing flush consumer */')
edit(p,'        BaseType_t status = xQueueReset(port_obj->uart_queue);','''        /* Preserve bytes that the original port is about to discard. This is
         * the existing flush path, not another UART task or queue consumer. */
        if (size) {
            mbdiag_flush(size);
            int take = uart_read_bytes(port_obj->ser_opts.port, port_obj->diag_discard,
                                      size < sizeof(port_obj->diag_discard) ? size : sizeof(port_obj->diag_discard), 0);
            if (take > 0) mbdiag_rx(port_obj->diag_discard, (size_t)take, true);
        }
        BaseType_t status = xQueueReset(port_obj->uart_queue);''')
edit(p,'            switch (event.type) {','            mbdiag_uart(event.type, event.size, event.timeout_flag);\n            switch (event.type) {')
edit(p,'                    // New frame is received, send an event','                    mbdiag_frame();\n                    // New frame is received, send an event')
edit(p,'        // Store the timestamp of received frame','        if (counter) mbdiag_rx(*ser_frame, counter, false);\n        // Store the timestamp of received frame')
edit(p,'        count = uart_write_bytes','        mbdiag_tx(p_ser_frame, ser_length);\n        count = uart_write_bytes')
edit(p,'        ESP_LOGD(TAG, "%s, tx buffer sent:', '        mbdiag_tx_done(count, status);\n        ESP_LOGD(TAG, "%s, tx buffer sent:')
p=b+'modbus/mb_transports/rtu/rtu_master.c'
edit(p,'        *buf_len = 0;\n        return MB_EPORTERR;','        mbdiag_validate("RTU_PORT_RECEIVE_FAILED", MB_EPORTERR);\n        *buf_len = 0;\n        return MB_EPORTERR;')
edit(p,'    /* Check length and CRC checksum */','    mbdiag_validate(NULL, 0);\n    /* Check length and CRC checksum */')
edit(p,'    } else {\n        status = MB_EIO;\n    }\n    return status;','    } else {\n        mbdiag_validate(length < MB_RTU_SER_PDU_SIZE_MIN ? "RTU_TOO_SHORT" : "RTU_CRC_REJECTED", MB_EIO);\n        status = MB_EIO;\n    }\n    return status;')
p=b+'modbus/mb_objects/mb_master.c'
edit(p,'            return MB_EX_ILLEGAL_DATA_VALUE;','            mbdiag_validate("TRUNCATED_EXCEPTION_PDU", MB_EX_ILLEGAL_DATA_VALUE);\n            return MB_EX_ILLEGAL_DATA_VALUE;')
edit(p,'        exception = (mb_exception_t)buf[MB_PDU_DATA_OFF];','        exception = (mb_exception_t)buf[MB_PDU_DATA_OFF];\n        mbdiag_validate("MODBUS_EXCEPTION_PDU", exception);')
edit(p,'                        ESP_LOGE(TAG, MB_OBJ_FMT", drop incorrect frame,','                        mbdiag_validate("MASTER_FUNCTION_MISMATCH", EV_ERROR_RECEIVE_DATA);\n                        ESP_LOGE(TAG, MB_OBJ_FMT", drop incorrect frame,')
edit(p,'                } else {\n                    mb_port_event_set_err_type(MB_OBJ(inst->port_obj), EV_ERROR_RECEIVE_DATA);','                } else {\n                    mbdiag_validate(status != MB_ENOERR ? "TRANSPORT_RECEIVE_FAILED" : "MASTER_SLAVE_MISMATCH", status);\n                    mb_port_event_set_err_type(MB_OBJ(inst->port_obj), EV_ERROR_RECEIVE_DATA);')
edit(p,'                // Ignore the `EV_FRAME_RECEIVED` event','                mbdiag_validate("RECEIVE_EVENT_OUTSIDE_TRANSACTION", 0);\n                // Ignore the `EV_FRAME_RECEIVED` event')
edit(p,'                if (exception != MB_EX_NONE) {','                if (exception != MB_EX_NONE) {\n                    mbdiag_validate("FUNCTION_HANDLER_EXCEPTION", exception);')
edit(p,'            } else {\n                mb_port_event_set_err_type(MB_OBJ(inst->port_obj), EV_ERROR_EXECUTE_FUNCTION);','            } else {\n                mbdiag_validate("EXECUTE_EVENT_EXPIRED", EV_ERROR_EXECUTE_FUNCTION);\n                mb_port_event_set_err_type(MB_OBJ(inst->port_obj), EV_ERROR_EXECUTE_FUNCTION);')
edit(p,'            case EV_ERROR_RESPOND_TIMEOUT:\n','            case EV_ERROR_RESPOND_TIMEOUT:\n                mbdiag_validate("RESPONSE_TIMER_EXPIRED", EV_ERROR_RESPOND_TIMEOUT);\n')
p=b+'modbus/mb_ports/common/port_event.c'
edit(p,'            err_status = MB_ERECVDATA;','            mbdiag_invalid(MB_ERECVDATA);\n            err_status = MB_ERECVDATA;')
edit(p,'            err_status = MB_EILLFUNC;','            mbdiag_invalid(MB_EILLFUNC);\n            err_status = MB_EILLFUNC;')
p=b+'modbus/mb_objects/functions/mbfuncholding_master.c'
# These diagnostic labels cover every rejection in the FC03/FC16 handlers;
# they deliberately do not change or strengthen the existing validation.
s=(r/p).read_text()
start=s.index('mb_exception_t mbm_fn_write_multi_holding_reg(');end=s.index('#endif',start)
part=s[start:end]
part=part.replace('            status = MB_EX_ILLEGAL_DATA_VALUE;','            mbdiag_validate("FC16_REQUEST_BYTECOUNT_MISMATCH", MB_EX_ILLEGAL_DATA_VALUE);\n            status = MB_EX_ILLEGAL_DATA_VALUE;')
part=part.replace('        status = MB_EX_ILLEGAL_DATA_VALUE;\n    }','        mbdiag_validate("FC16_RESPONSE_PDU_LENGTH", MB_EX_ILLEGAL_DATA_VALUE);\n        status = MB_EX_ILLEGAL_DATA_VALUE;\n    }')
part=part.replace('                status = mb_error_to_exception(reg_status);','                mbdiag_validate("FC16_REGISTER_CALLBACK_FAILED", reg_status);\n                status = mb_error_to_exception(reg_status);')
s=s[:start]+part+s[end:]
start=s.index('mb_exception_t mbm_fn_read_holding_reg(');end=s.index('#endif',start)
part=s[start:end]
part=part.replace('            status = MB_EX_ILLEGAL_DATA_VALUE;','            mbdiag_validate("FC03_RESPONSE_BYTECOUNT_MISMATCH", MB_EX_ILLEGAL_DATA_VALUE);\n            status = MB_EX_ILLEGAL_DATA_VALUE;')
part=part.replace('        status = MB_EX_ILLEGAL_DATA_VALUE;\n    }','        mbdiag_validate("FC03_RESPONSE_PDU_LENGTH", MB_EX_ILLEGAL_DATA_VALUE);\n        status = MB_EX_ILLEGAL_DATA_VALUE;\n    }')
part=part.replace('                status = mb_error_to_exception(reg_status);','                mbdiag_validate("FC03_REGISTER_CALLBACK_FAILED", reg_status);\n                status = mb_error_to_exception(reg_status);')
s=s[:start]+part+s[end:];(r/p).write_text(s)
edit('src/CMakeLists.txt','esp_system esp-modbus','esp_system esp-modbus mbdiag')
edit('src/main.c','#include <fcntl.h>','#include "mbdiag.h"\n#include <fcntl.h>')
edit('src/main.c','            int64_t started=esp_timer_get_time();','            mbdiag_begin(job.id,Bench_OpName(job.op),TEST_SLAVE,request.command,request.reg_start,request.reg_size);\n            int64_t started=esp_timer_get_time();')
edit('src/main.c','        log_line("MB id=', '        if(!r.cancelled)mbdiag_end(r.error); /* safety result is already queued */\n        log_line("MB id=')
edit('src/main.c','        char ch;','        char diagnostic[512];\n        for(unsigned n=0;n<2 && mbdiag_export_line(diagnostic,sizeof(diagnostic));n++)puts(diagnostic);\n        char ch;')
edit('src/main.c','    SafetyIO_Init();','    SafetyIO_Init();\n    mbdiag_init();')
edit('components/mbdiag/mbdiag.c','1ULL<<MB_DIAG_TRIGGER_GPIO','1ULL<<((unsigned)MB_DIAG_TRIGGER_GPIO & 63u)')
edit('components/mbdiag/mbdiag.c','phase=r->result?2:11;','phase=2;')
# Preserve proof that control/safety policy and settings did not change.
import hashlib,json
files=['src/bench_core.c','src/SafetyIO.c','src/DigitalOutputs.c','src/I2CBus.c','include/AppConfig.h','include/MachinePins.h','sdkconfig.defaults','sdkconfig.waveshare_s3']
(r/'diagnostic_baseline.json').write_text(json.dumps({f:hashlib.sha256((r/f).read_bytes()).hexdigest() for f in files},indent=2))
print('Instrumented original consumer, RTU/master validation, result mapping and low-priority export; state machine untouched')
