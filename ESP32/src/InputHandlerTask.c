///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * InputHandlerTask.c
 *
 * Physical input validation and indicator-lamp output updates.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include "esp_err.h"
#include "esp_log.h"
#include "esp_task_wdt.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "ApplicationTasks.h"
#include "I2CBus.h"
#include "SafetyIO.h"
#include "StatusOutput.h"
#include "TaskData.h"
#include "TaskQueues.h"

///////////////////////////////////////////////////////////////////////////////
// File-local data structures

typedef struct
{
    bool initialized, start_raw, start_stable, reset_raw, reset_stable, start_armed, reset_armed,
        reset_candidate;
    uint32_t start_changed, reset_changed;
} Buttons;

///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static void Buttons_Update(Buttons *b, SafetySnapshot *s, uint32_t now);

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// Buttons_Update()

/*
 * Debounces START on press and RESET on release. Preserves the existing
 * arming, validity and emergency inhibition conditions and event timestamps.
 */
static void Buttons_Update(Buttons *b, SafetySnapshot *s, uint32_t now)
{
    if (!b->initialized)
    {
        *b = (Buttons){.initialized = true,
                       .start_raw = s->start_pressed,
                       .start_stable = s->start_pressed,
                       .reset_raw = s->reset_pressed,
                       .reset_stable = s->reset_pressed,
                       .start_changed = now,
                       .reset_changed = now};
        return;
    }
    if (!s->valid || s->estop_pressed)
    {
        b->reset_armed = false;
        b->reset_candidate = false;
        b->start_armed = false;
    }
    if (s->start_pressed != b->start_raw)
    {
        b->start_raw = s->start_pressed;
        b->start_changed = now;
    }
    if (s->reset_pressed != b->reset_raw)
    {
        b->reset_raw = s->reset_pressed;
        b->reset_changed = now;
    }
    if (now - b->start_changed >= BUTTON_DEBOUNCE_MS)
    {
        if (!b->start_raw)
            b->start_armed = true;
        if (b->start_raw && !b->start_stable && b->start_armed && s->valid && !s->estop_pressed &&
            !s->reset_pressed)
        {
            s->start_sequence++;
            s->start_ms = now;
            b->start_armed = false;
        }
        b->start_stable = b->start_raw;
    }
    if (now - b->reset_changed >= BUTTON_DEBOUNCE_MS)
    {
        if (b->reset_raw && !b->reset_stable && b->reset_armed && s->valid && !s->estop_pressed)
        {
            b->reset_candidate = true;
            b->reset_armed = false;
        }
        if (!b->reset_raw && b->reset_stable && b->reset_candidate && !s->estop_pressed && s->valid)
        {
            s->reset_sequence++;
            s->reset_ms = now;
            b->reset_candidate = false;
        }
        if (!b->reset_raw && !s->estop_pressed && s->valid)
            b->reset_armed = true;
        b->reset_stable = b->reset_raw;
    }
}

///////////////////////////////////////////////////////////////////////////////
// InputHandlerTask()

/*
 * Owns button validation and indicator-lamp output updates. Publishes notifications
 * only after the matching sequence and timestamp are visible in safety_status.
 */
void InputHandlerTask(void *argument)
{
    (void)argument;
    Buttons buttons = {0};
    SafetySnapshot previous = {0};
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    TickType_t wake = xTaskGetTickCount();
    bool initialized = false;
    bool init_failure_reported = false;
    bool previous_output_written = true;
    uint32_t last_init_retry_ms = 0;
    for (;;)
    {
        SafetySnapshot s = SafetyIO_Read();
        s.start_sequence = previous.start_sequence;
        s.reset_sequence = previous.reset_sequence;
        s.start_ms = previous.start_ms;
        s.reset_ms = previous.reset_ms;
        Buttons_Update(&buttons, &s, s.tick_ms);
        /* Private to this single task. Telemetry includes large fault snapshots;
         * keep the full queue-sized destination in BSS, leaving stack for the
         * I2C driver and startup/error logging call chains. A failed peek is
         * ignored by StatusOutput_Get through telemetry_available. */
        static Telemetry current;
        bool telemetry_available = xQueuePeek(telemetry, &current, 0) == pdTRUE;
        StatusIndicator indicators = StatusOutput_Get(&current, telemetry_available, s.tick_ms);
        /* Retry only the inactive initialization path until the module is ready. */
        DigitalOutputStatus output_state = {0};
        DigitalOutputs_GetStatus(&output_state);
        if (!output_state.initialized && s.tick_ms - last_init_retry_ms >= 1000u)
        {
            last_init_retry_ms = s.tick_ms;
            (void)I2CBus_Init();
        }
        /* Changed images write immediately; unchanged images use an ACK heartbeat. */
        const bool output_written = DigitalOutputs_Set(indicators);
        /* The expander drives indicator lamps only (DO1/relay 11K3 removed,
         * owner 2026-12-14). A missing output ACK never makes the safety
         * snapshot unhealthy; only the first successful output initialization
         * is required. The failure stays visible as a warning and in the
         * output diagnostics. */
        s.outputs_ok = initialized || output_written;
        if (initialized && output_written != previous_output_written)
        {
            if (output_written)
                ESP_LOGW("InputHandler", "Output ACK restored");
            else
                ESP_LOGW("InputHandler", "Output ACK missing (indicator lamps)");
        }
        previous_output_written = output_written;
        s.snapshot_sequence = previous.snapshot_sequence + 1u;
        xQueueOverwrite(safety_status, &s);
        SafetyIO_PublishButtonEvents(&s, &previous);
        previous = s;
        if (!initialized)
        {
            /* Only a successful first output initialization pass publishes readiness.
             */
            if (output_written)
            {
                initialized = true;
                ESP_LOGD("InputHandler",
                         "Input/output task initialized; initial output write successful");
                xEventGroupSetBits(handle_ThreadEventGroup, EVT_INPUT_TASK_READY);
            }
            else if (!init_failure_reported)
            {
                init_failure_reported = true;
                ESP_LOGE("InputHandler", "Output initialization failed; startup remains inhibited");
            }
        }
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(10));
    }
}
