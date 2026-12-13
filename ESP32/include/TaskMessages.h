///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * TaskMessages.h
 *
 * Message and telemetry structures exchanged between tasks through the queues
 * in TaskQueues.h. Types only: no handles and no storage.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "DigitalOutputs.h"
#include "FrequencyModel.h"
#include "PiProtocol.h"
#include "SafetyIO.h"
#include "StateMachine.h"

///////////////////////////////////////////////////////////////////////////////
// Public data structures

/* Outcome of ONE Pitot acquisition attempt. This is not sensor health: a
 * failed attempt leaves the last valid measurement in place until it ages out. */
typedef enum
{
    PITOT_ACQ_NONE = 0,          /* No attempt yet. */
    PITOT_ACQ_OK,                /* Valid, calibrated measurement accepted. */
    PITOT_ACQ_CALIBRATING,       /* Valid read consumed by the boot zero calibration. */
    PITOT_ACQ_I2C_BUSY,          /* Bus mutex held by another device transaction. */
    PITOT_ACQ_I2C_NACK,          /* Address or data not acknowledged. */
    PITOT_ACQ_I2C_TIMEOUT,       /* Driver transaction timeout. */
    PITOT_ACQ_I2C_DRIVER,        /* Other driver error / bus not ready. */
    PITOT_ACQ_STATUS_STALE,      /* Sensor status bits 0b10: no new conversion. */
    PITOT_ACQ_STATUS_DIAGNOSTIC, /* Sensor status bits 0b01/0b11: not normal operation. */
    PITOT_ACQ_INVALID_PRESSURE,  /* Count outside the type A 10..90 % band, or non-finite. */
    PITOT_ACQ_COUNT
} PitotAcquisitionResult;

typedef struct
{
    /* Last valid measurement; retained (never zeroed) when an attempt fails. */
    float value, pressure_pa, temperature_c;
    uint32_t acquisition_us;
    uint32_t errors, sequence;
    TickType_t tick;         /* Time of the last valid measurement, not of this attempt. */
    TickType_t attempt_tick; /* Time of this acquisition attempt. */
    uint32_t consecutive_failures, max_consecutive_failures;
    uint32_t result_counts[PITOT_ACQ_COUNT]; /* Lifetime attempt outcomes. */
    PitotAcquisitionResult result;           /* Outcome of this attempt. */
    PitotAcquisitionResult invalidated_by;   /* Why no measurement is held (valid == false). */
    uint8_t status_bits;                     /* Latest sensor status bits; 255 = no reply. */
    bool acquisition_ok;                     /* This attempt produced a new valid measurement. */
    bool valid;                              /* A valid measurement is held; consumers check age. */
} PitotSample;

/* Independent producer: SensorTask; each channel has its own acquisition age. */
typedef struct
{
    float taps[16];
    uint16_t taps_valid, updated_mask;
    TickType_t tap_ticks[16];
    uint32_t errors, sequence;
    TickType_t tick;
} PressureTapSample;
typedef struct
{
    float output;
    TickType_t tick;
    bool run, permissive, coast;
    uint32_t epoch;
} MotorRequest;
typedef struct
{
    uint32_t id, type, start_ms, deadline_ms, completed_ms;
    uint32_t first_rx_ms, last_rx_ms, rtt_us, max_rtt_us, enqueue_us, max_service_gap_us;
    uint32_t deadline_lateness_us, uart_error_flags, discarded_before_tx;
    uint32_t first_rx_latency_us;
    uint16_t pdu_address, register_count;
    uint8_t tx_bytes, rx_bytes, expected_rx_bytes, result;
    bool pending, write_unconfirmed;
    uint8_t tx_frame[32], rx_frame[32];
} ModbusTransactionDiagnostics;

/* UART-observed timing, not physical bus timestamps. Lifetime counters. */
typedef struct
{
    uint32_t transactions, tx_bytes, rx_bytes, wire_load_permille, transactions_per_minute;
    uint32_t write_cycle_us, status_cycle_us, max_status_cycle_us;
    uint32_t max_write_jitter_us, write_deadline_misses, max_transaction_us;
    uint32_t last_idle_us, min_idle_us, max_idle_us, max_service_gap_us;
    uint32_t task_service_us, task_service_max_us, task_service_gap_us, task_service_gap_max_us;
    uint32_t task_jitter_max_us, task_overruns, task_stack_free_bytes, task_published_ms;
    uint32_t task_reset_generation;
    uint32_t write_lateness_us, max_write_lateness_us, write_late_over_tick;
    uint32_t last_write_blockers, write_busy_delays, write_recovery_delays, write_silence_delays;
    uint32_t max_first_rx_latency_us;
    uint32_t uart_error_flags; /* OR of FIFO overflow, buffer full, parity, framing. */
} ModbusBusDiagnostics;

typedef struct
{
    uint32_t write_ack_timeouts, write_readback_attempts;
    uint32_t write_ack_corrupted;        /* RUN write replies with CRC/parity/framing errors. */
    uint32_t transport_errors_tolerated; /* Absorbed by V20_COMM_LOSS_TIMEOUT_MS. */
    uint32_t write_readback_recovered, write_readback_failed;
    uint32_t elapsed_ms, watchdog_budget_ms;
    const char *failure_reason;
    uint16_t status_word;
    float actual_hz;
    ModbusTransactionDiagnostics original_write;
} ModbusRecoveryDiagnostics;

typedef struct
{
    bool write_verification_pending, modbus_timing_fault;
    ModbusRecoveryDiagnostics recovery;
    bool ready, ok, initialized, response_received, status_healthy, communication_ok;
    /* Raw V20 link health from the driver, before ModbusTask applies its
     * execution/command fault gating to communication_ok. Diagnostic only;
     * never used for a machine decision. */
    bool link_ok;
    bool drive_fault_free, operational_ready, run_authorized;
    bool ready_to_switch_on, ready_to_operate, operation_enabled, off2_active, off3_active;
    bool switch_on_inhibited, control_word_requested_valid, control_word_acknowledged_valid;
    bool diagnostics_complete, status_valid, reference_valid, reference_config_valid;
    bool watchdog_valid, watchdog_config_known, watchdog_config_valid;
    bool run_locked, warning_active, fault_ack_pending, stopped_command_acknowledged;
    uint32_t stop_attempts;
    float actual_hz;
    uint16_t status, control_word_requested, control_word_acknowledged;
    uint16_t reference_value, watchdog_register_value;
    uint16_t watchdog_parameter_expected_value;
    uint16_t last_error_register, last_error_expected, last_error_actual;
    uint32_t errors, timeouts, last_success_age_ms;
    uint32_t retries, recovered_transactions, final_comm_errors;
    /* Monotonic boot timestamps; zero means no successful operation yet. */
    uint32_t last_valid_response_ms, last_valid_process_data_ms, last_process_data_tx_ms;
    uint32_t last_status_response_ms, last_status_request_ms;
    uint32_t max_process_data_gap_ms, max_response_gap_ms, max_process_data_tx_gap_ms;
    uint32_t valid_reads, valid_writes, crc_errors, invalid_frames, late_replies, exceptions;
    float requested_hz;
    ModbusBusDiagnostics bus;
    ModbusTransactionDiagnostics transaction;
    uint32_t exception_code, last_error_count;
    uint8_t last_error, last_operation;
    TickType_t tick;
} MotorStatus;
typedef struct
{
    bool connected;
    TickType_t tick;
    bool tcp_connected;
    TickType_t last_message_tick;
    uint32_t disconnect_sequence;
} PiHeartbeat;

typedef struct
{
    const char *failure_reason;
    OperatingMode mode;
    unsigned control_type;
    bool start_ready, controller_ready, calibration_valid, model_identified, model_commissioned;
    bool watchdog_mapping_required;
    /* Frequency control: active gain schedule (zero when none). */
    unsigned schedule_models;
    float schedule_min_mps, schedule_max_mps, model_lambda_s;
} ConfigurationDiagnostics;
/* AUTO frequency-control operating point of the latest control cycle. All
 * zero (active false) outside AUTO RUNNING or for the torque controller. */
typedef struct
{
    bool active;           /* Scheduled frequency control computed this cycle. */
    bool in_range;         /* Reference inside the identified range: PI feedback on. */
    bool saturated;        /* Command limited to the state's frequency band. */
    FrequencyTrackingSource tracking_source; /* Anti-windup tracking signal source. */
    float scheduling_airspeed_mps; /* Shaped reference used for scheduling. */
    float feedforward_hz;
    float correction_hz;  /* PI correction (or faded held value), Hz. */
    float kp_hz_per_mps;  /* Active Kp, zero out of range. */
    float ki_hz_per_m;    /* Active Ki, zero out of range. */
    float ti_s;           /* Active Ti, zero out of range. */
    float error_mps;      /* v_ref - v_measured, zero out of range. */
    float proportional_hz; /* Kp e */
    float integral_hz;     /* I */
    float tracking_signal_hz;     /* f_track - f_ff of this sample (TR). */
    float tracking_error_hz;      /* Tracking signal - f_PI. */
    float tracking_rate_hz_per_s; /* Kt x tracking error (integrator input). */
    uint32_t v20_feedback_age_ms; /* Age of the actual V20 frequency used. */
} FrequencyControlStatus;

/* Start and stop progress for the HMI (derived from the machine state). */
typedef enum
{
    RUN_PHASE_STOPPED = 0,
    RUN_PHASE_STARTING_RUN_ACK, /* STARTING: waiting for the V20 RUN acknowledgement. */
    RUN_PHASE_STARTING_RAMP,    /* STARTING: V20 ramps to the minimum running frequency. */
    RUN_PHASE_RUNNING,
    RUN_PHASE_STOPPING /* STOP: V20 OFF1 ramp to standstill. */
} RunPhase;

#define FAULT_HISTORY_SIZE 8u
typedef struct
{
    uint32_t timestamp_ms;
    MachineState state;
    uint16_t statusword;
    bool status_valid, do1_requested, do1_acknowledged, do1_valid;
    bool tcp_connected, heartbeat_valid;
} FaultEvent;

typedef struct
{
    bool valid;
    uint32_t sequence, timestamp_ms, heartbeat_age_ms, heartbeat_timeout_ms;
    MachineState previous_state, new_state;
    FaultReason code;
    const char *source;
    bool heartbeat_valid, ethernet_link;
    PiHeartbeat heartbeat;
    ConfigurationDiagnostics configuration;
    uint32_t pi_last_message_ms;
    MotorStatus motor;
    SafetySnapshot safety;
    bool do1_requested, do1_acknowledged, do1_valid;
    uint64_t timestamp_us, interlock_decision_us, do1_shutdown_requested_us;
    uint32_t interlock_reason, safety_age_ms;
    MachineInputs triggering_inputs;
    OutputDiagnosticEvent output_event, output_unhealthy_event;
    SafetyGPIOEvent safety_gpio_event;
    FaultEvent history[FAULT_HISTORY_SIZE];
    unsigned history_count;
    /* Pitot evidence at the decision: sample, health verdict and its age. */
    PitotSample pitot;
    uint8_t pitot_reject_reason;
    uint32_t pitot_age_ms;
} FirstFaultSnapshot;
typedef struct
{
    uint32_t blocking_reasons;
    uint32_t modbus_errors, modbus_timeouts;
    uint16_t v20_status_word;
    bool estop_released, stop_ok, reset_detected, reset_accepted, reset_pending;
    bool safety_inputs_valid, safety_inputs_fresh, safety_commissioned, safety_relay_ok;
    bool safety_outputs_healthy, digital_outputs_initialized, digital_outputs_healthy;
    bool modbus_initialized, modbus_response_received, v20_status_healthy, v20_ready;
    bool drive_communication_ok, v20_run_commissioned;
    bool v20_ready_to_switch_on, v20_ready_to_operate, v20_operation_enabled;
    bool v20_off2_active, v20_off3_active, v20_switch_on_inhibited;
    bool v20_control_word_requested_valid, v20_control_word_acknowledged_valid;
    bool do1_requested, do1_acknowledged, do1_ack_valid, relay_feedback_ok;
    bool drive_fault_free, operational_ready, run_authorized, diagnostics_complete;
    bool reference_valid, reference_config_valid, watchdog_valid, watchdog_config_known;
    bool watchdog_config_valid;
    uint16_t v20_control_word_requested, v20_control_word_acknowledged;
    uint16_t reference_value, watchdog_register_value, watchdog_parameter_expected_value;
    uint8_t modbus_last_error, modbus_last_operation;
    uint16_t modbus_last_error_register, modbus_last_error_expected, modbus_last_error_actual;
    uint32_t modbus_exception_code, modbus_last_success_age_ms;
    bool pitot_communication_ok, sensor_data_valid, sensor_data_fresh, sensor_ok;
    bool ethernet_link, pi_heartbeat_received, pi_heartbeat_fresh, pi_ok;
} ReadyDiagnostics;
typedef struct
{
    float setpoint, measurement, output, control_setpoint;
    float effective_setpoint; /* Steady AUTO target after range limiting. */
    bool setpoint_limited;    /* effective_setpoint differs from setpoint. */
    OperatingMode mode;
    float manual_hz, applied_hz;
    float unlimited_hz;                     /* Controller output before the state band. */
    float frequency_min_hz, frequency_max_hz; /* Band permitted by the current state. */
    RunPhase run_phase;
    bool running, sensor_ok, motor_ok, pi_ok, reset_required;
    MachineState state, fault_from;
    FaultReason fault, last_fault;
    SafetySnapshot safety;
    const char *reason;
    float control_hz, modbus_hz;
    uint32_t pitot_acquisition_us, pitot_acquisition_max_us;
    uint32_t pitot_age_ms;       /* Age of the held measurement at the health decision. */
    uint8_t pitot_reject_reason; /* PitotRejectReason; NONE when sensor_ok. */
    uint32_t execution_us, max_jitter_us, missed_deadlines, overruns, stack_free;
    uint32_t timing_fault_execution_us, timing_fault_service_us, timing_fault_missed_ticks;
    FaultReason timing_fault_reason;
    uint32_t crc_errors, exceptions, late_replies, exception_code;
    uint32_t service_us, service_max_us, rtt_median_us, rtt_p95_us, rtt_max_us, request_id,
        transitions;
    uint32_t control_cycle_count;
    bool control_ready, control_clock_started, modbus_initialized, init_deadline_exceeded;
    ReadyDiagnostics ready_diag;
    FirstFaultSnapshot first_fault;
    ConfigurationDiagnostics configuration;
    FrequencyControlStatus frequency_control;
    /* First observed post-fault samples; not physical relay edge timestamps. */
    uint32_t fault_do1_off_observed_ms, fault_off2_observed_ms;
    uint64_t fault_do1_shutdown_requested_us;
} Telemetry;
