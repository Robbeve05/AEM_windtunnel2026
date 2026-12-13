///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * PiCommunicationTask.c
 *
 * Exchanges commands, heartbeat and telemetry with the Raspberry Pi.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include "esp_err.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "ApplicationTasks.h"
#include "DigitalOutputs.h"
#include "Ethernet.h"
#include "I2CBus.h"
#include "FanCalibration.h"
#include "FaultRecorder.h"
#include "PiProtocol.h"
#include "PressureSensors.h"
#include "SafetyIO.h"
#include "StatusOutput.h"
#include "TaskData.h"
#include "TaskQueues.h"
#include "V20Modbus.h"

///////////////////////////////////////////////////////////////////////////////
// File-local definitions

/* [mm/s] Half the 0.001 m/s SETPOINT wire resolution, for the range check. */
#define SETPOINT_RANGE_TOLERANCE_MMPS 0.5f

///////////////////////////////////////////////////////////////////////////////
// File-local variables

static int client = -1;
static PiHeartbeat connection;
///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static void disconnect_client(void);
static void reply(const char *text);
static void process(const char *line);
static const char *run_phase_name(RunPhase phase);
static const char *tracking_source_name(FrequencyTrackingSource source);

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// tracking_source_name()

static const char *tracking_source_name(FrequencyTrackingSource source)
{
    static const char *const names[] = {"NONE", "ACTUAL", "COMMAND"};
    return (unsigned)source < sizeof(names) / sizeof(names[0]) ? names[source] : "UNKNOWN";
}

///////////////////////////////////////////////////////////////////////////////
// run_phase_name()

static const char *run_phase_name(RunPhase phase)
{
    static const char *const names[] = {"STOPPED", "STARTING_RUN_ACK", "STARTING_RAMP",
                                        "RUNNING", "STOPPING"};
    return (unsigned)phase < sizeof(names) / sizeof(names[0]) ? names[phase] : "UNKNOWN";
}

///////////////////////////////////////////////////////////////////////////////
// disconnect_client()

static void disconnect_client(void)
{
    if (client >= 0)
    {
        ESP_LOGW("PiCommunication", "TCP client disconnected");
        shutdown(client, SHUT_RDWR);
        close(client);
        client = -1;
    }
    connection.disconnect_sequence++;
    connection.connected = false;
    connection.tcp_connected = false;
    xQueueOverwrite(pi_heartbeat, &connection);
    xEventGroupSetBits(events, STOP_REQUEST);
    xQueueReset(commands);
}

///////////////////////////////////////////////////////////////////////////////
// reply()

static void reply(const char *text)
{
    size_t remaining = strlen(text);
    const TickType_t started = xTaskGetTickCount();
    while (remaining && client >= 0)
    {
        /* Bound the complete reply, including repeated partial sends. */
        if ((TickType_t)(xTaskGetTickCount() - started) >= pdMS_TO_TICKS(100))
        {
            disconnect_client();
            return;
        }
        int n = send(client, text, remaining, 0);
        if (n <= 0)
        {
            disconnect_client();
            return;
        }
        remaining -= n;
        text += n;
    }
}

///////////////////////////////////////////////////////////////////////////////
// process()

static void process(const char *line)
{
    connection.last_message_tick = xTaskGetTickCount();
    xQueueOverwrite(pi_heartbeat, &connection);
#if SIMULATION_MODE
    char name[32], extra;
    int active;
    if (sscanf(line, "SIM %31s %d %c", name, &active, &extra) == 2 && (active == 0 || active == 1))
    {
        reply((SafetyIO_Simulate(name, active != 0) || V20Modbus_Simulate(name, active != 0))
                  ? "OK SIM\n"
                  : "ERR SIM\n");
        return;
    }
#endif
    if (!strncmp(line, "CAL_", 4))
    {
        Telemetry t = {0};
        MotorStatus m = {0};
        char response[256];
        bool ready = xQueuePeek(telemetry, &t, 0) == pdTRUE && t.state == STATE_READY;
        bool stopped =
            xQueuePeek(motor_status, &m, 0) == pdTRUE && m.ready && m.ok &&
            (TickType_t)(xTaskGetTickCount() - m.tick) < pdMS_TO_TICKS(SENSOR_TIMEOUT_MS) &&
            fabsf(m.actual_hz) <= CALIBRATION_STOPPED_HZ;
        FanCalibration_HandleCommand(line, ready, stopped, response, sizeof(response));
        reply(response);
        return;
    }
    PiCommand c;
    if (!PiProtocol_Parse(line, &c))
    {
        reply("ERR SYNTAX\n");
        return;
    }
    if (c.type == CMD_PING)
    {
        connection.connected = true;
        connection.tick = xTaskGetTickCount();
        xQueueOverwrite(pi_heartbeat, &connection);
        reply("OK PING\n");
        return;
    }
#if !ALLOW_REMOTE_START
    if (c.type == CMD_START)
    {
        reply("ERR PHYSICAL_START_REQUIRED\n");
        return;
    }
#endif
    if ((c.type == CMD_SETPOINT && (c.values[0] < 0 || c.values[0] > MAX_SETPOINT)) ||
        (c.type == CMD_PID && (c.values[0] < 0 || c.values[0] > 1000 || c.values[1] < 0 ||
                               c.values[1] > 1000 || c.values[2] < 0 || c.values[2] > 1000)))
    {
        reply("ERR RANGE\n");
        return;
    }
    if (c.type == CMD_MODE || c.type == CMD_FREQ || c.type == CMD_FILTER)
    {
        Telemetry current = {0};
        if (xQueuePeek(telemetry, &current, 0) != pdTRUE ||
            !PiProtocol_StateAllowsCommand(c.type,
                                           current.state == STATE_STARTING ||
                                               current.state == STATE_RUNNING ||
                                               current.state == STATE_STOP,
                                           current.mode))
        {
            reply("ERR MODE_OR_STATE\n");
            return;
        }
    }
#if CONTROL_TYPE == CONTROL_FREQUENCY_PI
    if (c.type == CMD_SETPOINT && c.values[0] > 0)
    {
        /* Steady AUTO targets must lie in the identified range of the active
         * gain schedule (ControlTask limits again; this gives the HMI a reason). */
        FanCalibrationStatus schedule;
        FanCalibration_GetStatus(&schedule);
        const float setpoint_mmps = c.values[0] * 1000.0f;
        if (schedule.schedule_valid &&
            (setpoint_mmps + SETPOINT_RANGE_TOLERANCE_MMPS < (float)schedule.range_min_mmps ||
             setpoint_mmps - SETPOINT_RANGE_TOLERANCE_MMPS > (float)schedule.range_max_mmps))
        {
            reply("ERR SCHEDULE_RANGE\n");
            return;
        }
    }
#endif
    if (c.type == CMD_FILTER)
    {
        if (c.values[0] < 0.1f || c.values[0] > 10.0f)
        {
            reply("ERR RANGE\n");
            return;
        }
        PressureSensors_SetFilter(c.values[0]);
        reply("OK FILTER\n");
        return;
    }
    if (c.type == CMD_STOP)
    {
        xEventGroupSetBits(events, STOP_REQUEST);
        reply("OK STOP_REQUESTED\n");
        xEventGroupSetBits(handle_SystemEventGroup, EVT_NEW_COMMAND);
    }
    else if (xQueueSend(commands, &c, 0) == pdTRUE)
    {
        xEventGroupSetBits(handle_SystemEventGroup, EVT_NEW_COMMAND);
        reply("OK QUEUED\n");
    }
    else
        reply("ERR BUSY\n");
}

///////////////////////////////////////////////////////////////////////////////
// PiCommunicationTask()

/*
 * Announces readiness after Ethernet and the listening socket initialize.
 * Does not wait for a Pi connection; heartbeat health remains independent.
 */
void PiCommunicationTask(void *argument)
{
    (void)argument;
    Ethernet_Init();
    int server = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    ESP_ERROR_CHECK(server >= 0 ? ESP_OK : ESP_FAIL);
    int reuse = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    struct sockaddr_in address = {.sin_family = AF_INET,
                                  .sin_port = htons(PI_TCP_PORT),
                                  .sin_addr.s_addr = htonl(INADDR_ANY)};
    ESP_ERROR_CHECK(bind(server, (struct sockaddr *)&address, sizeof(address)) == 0 ? ESP_OK
                                                                                    : ESP_FAIL);
    ESP_ERROR_CHECK(listen(server, 1) == 0 ? ESP_OK : ESP_FAIL);
    ESP_LOGI("PiCommunication", "TCP listener ready on port %d", PI_TCP_PORT);
    char line[96];
    size_t used = 0;
    bool overflow = false;
    TickType_t sent = xTaskGetTickCount();
    uint32_t sent_fault_sequence = 0;
    xEventGroupSetBits(handle_ThreadEventGroup, EVT_PI_TASK_READY);
    for (;;)
    {
        if (client < 0)
        {
            client = accept(server, NULL, NULL);
            if (client < 0)
            {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            struct timeval timeout = {.tv_usec = 10000};
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            timeout.tv_usec = 100000;
            setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
            sent_fault_sequence = 0;
            connection = (PiHeartbeat){.tcp_connected = true,
                                       .disconnect_sequence = connection.disconnect_sequence};
            xQueueOverwrite(pi_heartbeat, &connection);
            used = 0;
            overflow = false;
            ESP_LOGI("PiCommunication", "TCP client connected");
            xQueueReset(commands);
            xEventGroupSetBits(events, STOP_REQUEST);
        }
        uint8_t data[64];
        int count = recv(client, data, sizeof(data), 0);
        if (count == 0 || (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK))
        {
            disconnect_client();
            continue;
        }
        for (int i = 0; i < count && client >= 0; ++i)
        {
            char c = (char)data[i];
            if (c == '\n')
            {
                if (overflow)
                    reply("ERR LINE\n");
                else
                {
                    line[used] = '\0';
                    process(line);
                }
                used = 0;
                overflow = false;
            }
            else if (c == '\r')
            { /* CRLF is accepted. */
            }
            else if ((unsigned char)c < 32 || (unsigned char)c > 126)
                overflow = true;
            else if (!overflow && used < sizeof(line) - 1)
                line[used++] = c;
            else
                overflow = true;
        }
        TickType_t now = xTaskGetTickCount();
        if ((TickType_t)(now - sent) >= pdMS_TO_TICKS(TELEMETRY_PERIOD_MS))
        {
            Telemetry t;
            if (xQueuePeek(telemetry, &t, 0) == pdTRUE)
            {
                PiHeartbeat heartbeat = {0};
                const bool heartbeat_received =
                    xQueuePeek(pi_heartbeat, &heartbeat, 0) == pdTRUE && heartbeat.connected;
                const bool heartbeat_fresh =
                    heartbeat_received && (TickType_t)(xTaskGetTickCount() - heartbeat.tick) <
                                              pdMS_TO_TICKS(COMMAND_TIMEOUT_MS);
                const bool ethernet_link = Ethernet_LinkUp();
                const bool ipv4_configured = Ethernet_HasIp();
                PitotSample sample = {0};
                PressureTapSample taps = {0};
                MotorStatus motor = {0};
                const bool pitot_available = xQueuePeek(pitot_samples, &sample, 0) == pdTRUE;
                const bool taps_available = xQueuePeek(pressure_taps, &taps, 0) == pdTRUE;
                const TickType_t sensor_now = xTaskGetTickCount();
                taps.taps_valid =
                    taps_available ? PressureSensors_TapsValidMask(&taps, sensor_now) : 0;
                xQueuePeek(motor_status, &motor, 0);
                /* Single task owns this buffer. Keep full diagnostics off the
                 * task stack; the old 1024-byte buffer could never append them. */
                static char buffer[12288];
                int length = snprintf(
                    buffer, sizeof(buffer),
                    "STATUS running=%d sensor_ok=%d motor_ok=%d sp=%.3f pv=%.3f "
                    "out=%.3f reason=%s "
                    "sim=%d sp_ramp=%.3f"
                    " mode=%s manual_hz=%.3f applied_hz=%.3f"
                    " pressure_pa=%.3f temperature_c=%.3f actual_hz=%.3f "
                    "desired_hz=%.3f "
                    "drive_status=%u drive_fault=%d"
                    " control_hz=%.2f execution_us=%lu max_jitter_us=%lu "
                    "missed_deadlines=%lu "
                    "overruns=%lu"
                    " sensor_errors=%lu modbus_errors=%lu modbus_timeouts=%lu "
                    "ethernet=%d "
                    "ethernet_link=%d ipv4_configured=%d pi_tcp_connected=1 "
                    "pi_heartbeat_received=%d pi_heartbeat_fresh=%d "
                    "stack_control=%lu stack_ethernet=%u"
                    " taps_valid=%u filter_hz=%.2f sample_seq=%lu"
                    " state=%s fault=%s last_fault=%s estop=%d relay=%d "
                    "reset_required=%d stop=%d "
                    "inputs_valid=%d pi=%d commissioned=%d"
                    " estop_pressed=%d safety_relay_ok=%d stop_button_ok=%d "
                    "pi_connected=%d "
                    "sensor_age_ms=%lu"
                    " raw_di=%lu start=%d reset=%d vfd_fault_available=%d "
                    "contactor_available=%d "
                    "contactor=%d"
                    " control_period_us=%u service_us=%lu service_max_us=%lu "
                    "rtt_median_us=%lu "
                    "rtt_p95_us=%lu rtt_max_us=%lu request_id=%lu modbus_hz=%.2f "
                    "transitions=%lu "
                    "remote_start=%d crc_errors=%lu exceptions=%lu exception_code=%lu "
                    "late_replies=%lu",
                    t.running,
                    (pitot_available && PressureSensors_PitotRejectReason(
                                            &sample, sensor_now, NULL) == PITOT_REJECT_NONE),
                    t.motor_ok, t.setpoint, sample.value, t.output, t.reason, SIMULATION_MODE,
                    t.control_setpoint, t.mode == MODE_MANUAL ? "MANUAL" : "AUTO", t.manual_hz,
                    t.applied_hz, sample.pressure_pa, sample.temperature_c, motor.actual_hz,
                    t.applied_hz, motor.status, !!(motor.status & 8), t.control_hz,
                    (unsigned long)t.execution_us, (unsigned long)t.max_jitter_us,
                    (unsigned long)t.missed_deadlines, (unsigned long)t.overruns,
                    (unsigned long)sample.errors, (unsigned long)motor.errors,
                    (unsigned long)motor.timeouts, ethernet_link, ethernet_link, ipv4_configured,
                    heartbeat_received, heartbeat_fresh, (unsigned long)t.stack_free,
                    (unsigned)uxTaskGetStackHighWaterMark(NULL), taps.taps_valid,
                    PressureSensors_FilterHz(), (unsigned long)sample.sequence,
                    StateMachine_Name(t.state), FaultReason_Name(t.fault),
                    FaultReason_Name(t.last_fault), t.safety.estop_pressed, t.safety.relay_ok,
                    t.reset_required, !t.safety.stop_ok, t.safety.valid, t.pi_ok,
                    t.safety.commissioned, t.safety.estop_pressed, t.safety.relay_ok,
                    t.safety.stop_ok, t.pi_ok,
                    (unsigned long)PressureSensors_PitotAgeMilliseconds(&sample, sensor_now),
                    (unsigned long)t.safety.raw_levels, t.safety.start_pressed,
                    t.safety.reset_pressed, t.safety.vfd_fault_available,
                    t.safety.contactor_available, t.safety.contactor_ok, CONTROL_PERIOD_US,
                    (unsigned long)t.service_us, (unsigned long)t.service_max_us,
                    (unsigned long)t.rtt_median_us, (unsigned long)t.rtt_p95_us,
                    (unsigned long)t.rtt_max_us, (unsigned long)t.request_id, t.modbus_hz,
                    (unsigned long)t.transitions, ALLOW_REMOTE_START, (unsigned long)t.crc_errors,
                    (unsigned long)t.exceptions, (unsigned long)t.exception_code,
                    (unsigned long)t.late_replies);
                if (length > 0 && length < (int)sizeof(buffer) - 256)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " taps_seq=%lu taps_age_ms=%lu taps_available=%d taps_errors=%lu "
                        "taps_updated=%u"
                        " pitot_acquisition_us=%lu pitot_acquisition_max_us=%lu",
                        (unsigned long)taps.sequence,
                        taps_available ? (unsigned long)PressureSensors_TicksToMilliseconds(
                                             (TickType_t)(sensor_now - taps.tick))
                                       : (unsigned long)UINT32_MAX,
                        taps_available, (unsigned long)taps.errors, (unsigned)taps.updated_mask,
                        (unsigned long)sample.acquisition_us,
                        (unsigned long)t.pitot_acquisition_max_us);
                PitotDiagnostics pitot;
                PressureSensors_GetPitotDiagnostics(&pitot);
                const TickType_t pitot_diagnostics_now = xTaskGetTickCount();
                if (length > 0 && length < (int)sizeof(buffer) - 1024)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " pitot_raw_count=%u pitot_status_bits=%u pitot_raw_pressure_pa=%.3f "
                        "pitot_zero_offset_pa=%.3f pitot_corrected_pressure_pa=%.3f "
                        "pitot_filtered_pressure_pa=%.3f pitot_pressure_pa=%.3f "
                        "pitot_airspeed_ms=%.3f pitot_zero_samples=%lu pitot_calibrated=%lu "
                        "pitot_sample_seq=%lu pitot_read_ok=%lu pitot_valid=%lu pitot_age_ms=%lu",
                        (unsigned)pitot.pitot_raw_count, (unsigned)pitot.pitot_status_bits,
                        pitot.pitot_raw_pressure_pa, pitot.pitot_zero_offset_pa,
                        pitot.pitot_corrected_pressure_pa, pitot.pitot_filtered_pressure_pa,
                        pitot.pitot_pressure_pa, pitot.pitot_airspeed_ms,
                        (unsigned long)pitot.pitot_zero_samples,
                        (unsigned long)pitot.pitot_calibrated,
                        (unsigned long)pitot.pitot_sample_seq, (unsigned long)pitot.pitot_read_ok,
                        (unsigned long)pitot.pitot_valid,
                        pitot.pitot_valid
                            ? (unsigned long)PressureSensors_TicksToMilliseconds(
                                  (TickType_t)(pitot_diagnostics_now - pitot.pitot_tick))
                            : (unsigned long)UINT32_MAX);
                if (length > 0 && length < (int)sizeof(buffer) - 1024)
                {
                    /* pitot_valid/pitot_age_ms above describe the held measurement;
                     * pitot_read_ok and these keys describe the latest attempt. */
                    const PitotRejectReason reject =
                        pitot_available
                            ? PressureSensors_PitotRejectReason(&sample, sensor_now, NULL)
                            : PITOT_REJECT_NO_MEASUREMENT;
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " pitot_address=0x%02x pitot_acquisition_ok=%d pitot_i2c_result=%s "
                        "pitot_acquisition_result=%s"
                        " pitot_reject_reason=%s pitot_velocity_ms=%.3f "
                        "pitot_consecutive_failures=%lu"
                        " pitot_consecutive_failures_max=%lu pitot_i2c_busy=%lu pitot_i2c_nack=%lu"
                        " pitot_i2c_timeout=%lu pitot_i2c_driver=%lu pitot_status_stale=%lu"
                        " pitot_status_diagnostic=%lu pitot_invalid_pressure=%lu",
                        (unsigned)PITOT_ADDRESS, sample.acquisition_ok,
                        PressureSensors_PitotI2CResultName(sample.result),
                        PressureSensors_PitotResultName(sample.result),
                        PressureSensors_PitotRejectName(reject), sample.value,
                        (unsigned long)sample.consecutive_failures,
                        (unsigned long)sample.max_consecutive_failures,
                        (unsigned long)sample.result_counts[PITOT_ACQ_I2C_BUSY],
                        (unsigned long)sample.result_counts[PITOT_ACQ_I2C_NACK],
                        (unsigned long)sample.result_counts[PITOT_ACQ_I2C_TIMEOUT],
                        (unsigned long)sample.result_counts[PITOT_ACQ_I2C_DRIVER],
                        (unsigned long)sample.result_counts[PITOT_ACQ_STATUS_STALE],
                        (unsigned long)sample.result_counts[PITOT_ACQ_STATUS_DIAGNOSTIC],
                        (unsigned long)sample.result_counts[PITOT_ACQ_INVALID_PRESSURE]);
                }
                if (length > 0 && length < (int)sizeof(buffer))
                {
                    const int added =
                        I2CBus_FormatDiagnostics(buffer + length, sizeof(buffer) - (size_t)length);
                    if (added < 0)
                        continue; /* Never transmit a truncated STATUS. */
                    length += added;
                }
                const StatusIndicator indication =
                    StatusOutput_Get(&t, true, (uint32_t)(now * portTICK_PERIOD_MS));
                if (length > 0 && length < (int)sizeof(buffer) - 256)
                {
                    length += snprintf(buffer + length, sizeof(buffer) - length,
                                       " led_green=%d led_yellow=%d led_red=%d status_text=",
                                       indication.green, indication.amber, indication.red);
                    // Encode spaces so the existing key=value token protocol is
                    // unchanged.
                    for (const char *p = indication.text; *p && length < (int)sizeof(buffer) - 4;
                         ++p)
                    {
                        if (*p == ' ')
                        {
                            memcpy(buffer + length, "%20", 3);
                            length += 3;
                        }
                        else
                            buffer[length++] = *p;
                    }
                    buffer[length] = 0;
                }
                DigitalOutputStatus outputs;
                DigitalOutputs_GetStatus(&outputs);
                const OutputDiagnosticEvent *output_failure = &outputs.last_unhealthy_event;
                FanCalibrationStatus cal;
                FanCalibration_GetStatus(&cal);
                if (length > 0 && length < (int)sizeof(buffer) - 256)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " output_i2c_result=%s output_i2c_raw_error=%d output_write_ack_valid=%d"
                        " output_requested_image=%u output_confirmed_image=%u "
                        "output_transaction_us=%lu",
                        I2CBus_ResultName(output_failure->valid ? output_failure->bus_result
                                                                : I2C_RESULT_COUNT),
                        output_failure->driver_error, outputs.write_ack_valid,
                        outputs.requested_image, outputs.confirmed_image,
                        (unsigned long)output_failure->duration_us);
                if (length > 0 && length < (int)sizeof(buffer) - 160)
                    length += snprintf(buffer + length, sizeof(buffer) - length,
                                       " air_density=%.4f cal_valid=%d cal_active=%d "
                                       "cal_points=%u cal_crc=%lu cal_version=%u cal_source=%s",
                                       AIR_DENSITY, cal.valid, cal.valid, cal.points,
                                       (unsigned long)cal.crc, cal.version,
                                       cal.valid ? "CALIBRATED" : "DEFAULT");
                if (length > 0 && length < (int)sizeof(buffer) - 1024)
                {
                    /* Stored configuration and the ESP32's own active
                     * frequency-control operating point (HMI shows these,
                     * never its own assumptions). _mps keys are m/s. */
                    const FrequencyControlStatus *fc = &t.frequency_control;
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " cal_models=%u cal_lambda_ms=%lu cal_range_min_mps=%.3f"
                        " cal_range_max_mps=%.3f cal_commissioned=%d cal_schedule_valid=%d"
                        " sched_active=%d sched_in_range=%d sched_airspeed_mps=%.3f"
                        " ff_hz=%.3f pi_hz=%.3f kp_hz_per_mps=%.5f ki_hz_per_m=%.5f ti_s=%.4f"
                        " cmd_saturated=%d sample_ms=%lu aw_tracking=%d"
                        " pi_active=%d sp_effective=%.3f sp_limited=%d unlimited_hz=%.3f"
                        " freq_min_hz=%.3f freq_max_hz=%.3f run_phase=%s err_mps=%.4f"
                        " p_hz=%.4f i_hz=%.4f trk_src=%s trk_sig_hz=%.4f trk_err_hz=%.4f"
                        " trk_rate_hz_s=%.4f v20_age_ms=%lu",
                        cal.models, (unsigned long)cal.lambda_ms,
                        (double)cal.range_min_mmps / 1000.0, (double)cal.range_max_mmps / 1000.0,
                        cal.commissioned, cal.schedule_valid,
                        fc->active, fc->in_range, (double)fc->scheduling_airspeed_mps,
                        (double)fc->feedforward_hz, (double)fc->correction_hz,
                        (double)fc->kp_hz_per_mps, (double)fc->ki_hz_per_m, (double)fc->ti_s,
                        fc->saturated, (unsigned long)((uint32_t)sample.tick * portTICK_PERIOD_MS),
                        fc->tracking_source != FREQUENCY_TRACKING_NONE,
                        fc->active && fc->in_range,
                        (double)t.effective_setpoint, t.setpoint_limited,
                        (double)t.unlimited_hz, (double)t.frequency_min_hz,
                        (double)t.frequency_max_hz, run_phase_name(t.run_phase),
                        (double)fc->error_mps, (double)fc->proportional_hz,
                        (double)fc->integral_hz, tracking_source_name(fc->tracking_source),
                        (double)fc->tracking_signal_hz, (double)fc->tracking_error_hz,
                        (double)fc->tracking_rate_hz_per_s,
                        (unsigned long)fc->v20_feedback_age_ms);
                }
                if (length > 0 && length < (int)sizeof(buffer) - 192)
                    length += snprintf(buffer + length, sizeof(buffer) - length,
                                       " outputs_ok=%d output_write_errors=%lu output_image=%u "
                                       "output_ack_image=%u"
                                       " output_ack_valid=%d external_leds_enabled=%d",
                                       outputs.initialized && outputs.confirmed_valid,
                                       (unsigned long)outputs.write_errors, outputs.requested_image,
                                       outputs.confirmed_image, outputs.confirmed_valid,
                                       EXTERNAL_STATUS_LEDS_ENABLED);
                if (length > 0 && length < (int)sizeof(buffer) - 224)
                    length += snprintf(buffer + length, sizeof(buffer) - length,
                                       " first_fault_valid=%d first_fault_sequence=%lu"
                                       " fault_do1_off_observed_ms=%lu fault_off2_observed_ms=%lu "
                                       "fault_do1_shutdown_requested_us=%llu",
                                       t.first_fault.valid, (unsigned long)t.first_fault.sequence,
                                       (unsigned long)t.fault_do1_off_observed_ms,
                                       (unsigned long)t.fault_off2_observed_ms,
                                       (unsigned long long)t.fault_do1_shutdown_requested_us);
                if (length > 0 && length < (int)sizeof(buffer) - 448)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " modbus_last_valid_response_ms=%lu modbus_last_valid_process_data_ms=%lu"
                        " modbus_max_process_data_gap_ms=%lu modbus_max_process_data_tx_gap_ms=%lu"
                        " modbus_max_response_gap_ms=%lu modbus_valid_reads=%lu "
                        "modbus_valid_writes=%lu"
                        " modbus_crc_errors=%lu modbus_invalid_frames=%lu modbus_late_replies=%lu "
                        "modbus_exceptions=%lu",
                        (unsigned long)motor.last_valid_response_ms,
                        (unsigned long)motor.last_valid_process_data_ms,
                        (unsigned long)motor.max_process_data_gap_ms,
                        (unsigned long)motor.max_process_data_tx_gap_ms,
                        (unsigned long)motor.max_response_gap_ms, (unsigned long)motor.valid_reads,
                        (unsigned long)motor.valid_writes, (unsigned long)motor.crc_errors,
                        (unsigned long)motor.invalid_frames, (unsigned long)motor.late_replies,
                        (unsigned long)motor.exceptions);
                if (length > 0 && length < (int)sizeof(buffer) - 240)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " configuration_failure_reason=%s configuration_start_ready=%d "
                        "control_type=%u",
                        t.configuration.failure_reason ? t.configuration.failure_reason : "NONE",
                        t.configuration.start_ready, t.configuration.control_type);
                if (length > 0 && length < (int)sizeof(buffer) - 256)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " modbus_transaction_id=%lu modbus_transaction_pending=%d modbus_rtt_us=%lu"
                        " modbus_rtt_max_us=%lu modbus_enqueue_us=%lu modbus_rx_bytes=%u "
                        "modbus_expected_rx_bytes=%u",
                        (unsigned long)motor.transaction.id, motor.transaction.pending,
                        (unsigned long)motor.transaction.rtt_us,
                        (unsigned long)motor.transaction.max_rtt_us,
                        (unsigned long)motor.transaction.enqueue_us, motor.transaction.rx_bytes,
                        motor.transaction.expected_rx_bytes);
                if (length > 0 && length < (int)sizeof(buffer) - 1024)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " modbus_wire_load_permille=%lu modbus_transactions_per_minute=%lu"
                        " modbus_write_cycle_us=%lu modbus_status_cycle_us=%lu"
                        " modbus_status_cycle_max_us=%lu modbus_write_jitter_max_us=%lu"
                        " modbus_write_deadline_misses=%lu modbus_transaction_max_us=%lu"
                        " modbus_idle_us=%lu modbus_idle_min_us=%lu modbus_idle_max_us=%lu"
                        " modbus_service_gap_max_us=%lu modbus_retries=%lu"
                        " modbus_recovered_transactions=%lu modbus_final_comm_errors=%lu",
                        (unsigned long)motor.bus.wire_load_permille,
                        (unsigned long)motor.bus.transactions_per_minute,
                        (unsigned long)motor.bus.write_cycle_us,
                        (unsigned long)motor.bus.status_cycle_us,
                        (unsigned long)motor.bus.max_status_cycle_us,
                        (unsigned long)motor.bus.max_write_jitter_us,
                        (unsigned long)motor.bus.write_deadline_misses,
                        (unsigned long)motor.bus.max_transaction_us,
                        (unsigned long)motor.bus.last_idle_us, (unsigned long)motor.bus.min_idle_us,
                        (unsigned long)motor.bus.max_idle_us,
                        (unsigned long)motor.bus.max_service_gap_us, (unsigned long)motor.retries,
                        (unsigned long)motor.recovered_transactions,
                        (unsigned long)motor.final_comm_errors);
                const ReadyDiagnostics *diag = &t.ready_diag;
                if (length > 0 && length < (int)sizeof(buffer) - 3072)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " diag_blockers=%lu diag_estop_released=%d diag_stop_ok=%d"
                        " diag_reset_detected=%d diag_reset_accepted=%d "
                        "diag_reset_pending=%d"
                        " diag_safety_inputs_valid=%d diag_safety_inputs_fresh=%d"
                        " diag_safety_commissioned=%d diag_safety_relay_ok=%d"
                        " diag_safety_outputs_healthy=%d"
                        " diag_digital_outputs_initialized=%d "
                        "diag_digital_outputs_healthy=%d"
                        " diag_do1_requested=%d diag_do1_acknowledged=%d"
                        " diag_do1_ack_valid=%d diag_11k3_feedback_ok=%d"
                        " diag_modbus_initialized=%d diag_modbus_response_received=%d"
                        " diag_v20_status_word=%u diag_v20_status_healthy=%d "
                        "diag_v20_ready=%d"
                        " diag_v20_ready_to_switch_on=%d diag_v20_ready_to_operate=%d"
                        " diag_v20_operation_enabled=%d"
                        " diag_v20_off2_active=%d diag_v20_off3_active=%d"
                        " diag_v20_switch_on_inhibited=%d"
                        " diag_v20_control_word_requested=%u"
                        " diag_v20_control_word_requested_valid=%d"
                        " diag_v20_control_word_acknowledged=%u"
                        " diag_v20_control_word_acknowledged_valid=%d"
                        " diag_drive_communication_ok=%d diag_modbus_errors=%lu"
                        " diag_modbus_timeouts=%lu diag_v20_run_commissioned=%d"
                        " diag_drive_fault_free=%d diag_operational_ready=%d "
                        "diag_run_authorized=%d"
                        " diag_v20_diagnostics_complete=%d diag_v20_reference_valid=%d"
                        " diag_v20_reference_config_valid=%d diag_v20_reference_value=%u"
                        " diag_v20_watchdog_valid=%d diag_v20_watchdog_config_known=%d"
                        " diag_v20_watchdog_config_valid=%d "
                        "diag_v20_watchdog_register_value=%u"
                        " diag_v20_watchdog_parameter_expected_value=%u"
                        " diag_v20_last_error=%u diag_v20_last_operation=%u"
                        " diag_v20_last_error_register=%u diag_v20_last_error_expected=%u"
                        " diag_v20_last_error_actual=%u diag_v20_exception_code=%lu"
                        " diag_v20_last_success_age_ms=%lu init_deadline_exceeded=%d"
                        " diag_pitot_communication_ok=%d diag_sensor_data_valid=%d"
                        " diag_sensor_data_fresh=%d diag_sensor_ok=%d"
                        " diag_ethernet_link=%d diag_pi_heartbeat_received=%d"
                        " diag_pi_heartbeat_fresh=%d diag_pi_ok=%d",
                        (unsigned long)diag->blocking_reasons, diag->estop_released, diag->stop_ok,
                        diag->reset_detected, diag->reset_accepted, diag->reset_pending,
                        diag->safety_inputs_valid, diag->safety_inputs_fresh,
                        diag->safety_commissioned, diag->safety_relay_ok,
                        diag->safety_outputs_healthy, outputs.initialized,
                        outputs.initialized && outputs.confirmed_valid, diag->do1_requested,
                        diag->do1_acknowledged, diag->do1_ack_valid, diag->relay_feedback_ok,
                        diag->modbus_initialized, diag->modbus_response_received,
                        diag->v20_status_word, diag->v20_status_healthy, diag->v20_ready,
                        diag->v20_ready_to_switch_on, diag->v20_ready_to_operate,
                        diag->v20_operation_enabled, diag->v20_off2_active, diag->v20_off3_active,
                        diag->v20_switch_on_inhibited, diag->v20_control_word_requested,
                        diag->v20_control_word_requested_valid, diag->v20_control_word_acknowledged,
                        diag->v20_control_word_acknowledged_valid, diag->drive_communication_ok,
                        (unsigned long)diag->modbus_errors, (unsigned long)diag->modbus_timeouts,
                        diag->v20_run_commissioned, diag->drive_fault_free, diag->operational_ready,
                        diag->run_authorized, diag->diagnostics_complete, diag->reference_valid,
                        diag->reference_config_valid, diag->reference_value, diag->watchdog_valid,
                        diag->watchdog_config_known, diag->watchdog_config_valid,
                        diag->watchdog_register_value, diag->watchdog_parameter_expected_value,
                        diag->modbus_last_error, diag->modbus_last_operation,
                        diag->modbus_last_error_register, diag->modbus_last_error_expected,
                        diag->modbus_last_error_actual, (unsigned long)diag->modbus_exception_code,
                        (unsigned long)diag->modbus_last_success_age_ms, t.init_deadline_exceeded,
                        diag->pitot_communication_ok, diag->sensor_data_valid,
                        diag->sensor_data_fresh, diag->sensor_ok, ethernet_link, heartbeat_received,
                        heartbeat_fresh, diag->pi_ok);
                if (length > 0 && length < (int)sizeof(buffer) - 180)
                    length += snprintf(
                        buffer + length, sizeof(buffer) - length,
                        " diag_v20_run_locked=%d diag_v20_warning=%d diag_v20_fault_ack_pending=%d"
                        " diag_v20_stop_attempts=%lu",
                        motor.run_locked, motor.warning_active, motor.fault_ack_pending,
                        (unsigned long)motor.stop_attempts);
                for (int tap = 0; tap < 16 && length > 0 && length < (int)sizeof(buffer) - 80;
                     tap++)
                    length += snprintf(buffer + length, sizeof(buffer) - length,
                                       " p%d=%.3f tap_age%d_ms=%lu", tap,
                                       (taps.taps_valid & (1u << tap)) ? taps.taps[tap] : 0.0f, tap,
                                       taps_available && (taps.taps_valid & (1u << tap))
                                           ? (unsigned long)((sensor_now - taps.tap_ticks[tap]) *
                                                             portTICK_PERIOD_MS)
                                           : (unsigned long)UINT32_MAX);
                if (length <= 0 || length >= (int)sizeof(buffer) - 2)
                {
                    ESP_LOGE("PiCommunication", "STATUS frame exceeded buffer; frame discarded");
                    continue;
                }
                if (length > 0 && length < (int)sizeof(buffer) - 2)
                {
                    buffer[length++] = '\n';
                    buffer[length] = 0;
                }
                reply(buffer);
                FaultRecord record;
                uint32_t lost;
                for (unsigned i = 0; client >= 0 && i < FAULT_RECORD_CAPACITY &&
                                     FaultRecorder_ReadAfter(sent_fault_sequence, &record, &lost);
                     ++i)
                {
                    int n = FaultRecorder_Format(&record, buffer, sizeof(buffer));
                    if (n < 0)
                        break;
                    reply(buffer);
                    if (client >= 0)
                        sent_fault_sequence = record.sequence;
                }
            }
            sent = now;
        }
    }
}
