/* Real UART owner + driver, deterministic virtual time; no hardware claims. */
#define main existing_driver_suite
#include "test_v20.c"
#undef main
#include "../../../ESP32/src/ModbusTask.c"

static Queue request_queue, status_queue, safety_queue;
QueueHandle_t motor_requests = &request_queue, motor_status = &status_queue,
              safety_status = &safety_queue;
static bool stop_pending;
static FaultReason safety_fault;
static MotorRequest latest;
static SafetySnapshot physical;

int xQueuePeek(QueueHandle_t queue, void *out, TickType_t wait)
{
    assert(wait == 0);
    if (!queue->count)
        return pdFALSE;
    memcpy(out, queue->data, queue->size);
    return pdTRUE;
}
int xQueueOverwrite(QueueHandle_t queue, const void *value)
{
    memcpy(queue->data, value, queue->size);
    queue->count = 1;
    return pdTRUE;
}
int esp_task_wdt_add(void *arg)
{
    (void)arg;
    return ESP_OK;
}
int esp_task_wdt_reset(void)
{
    return ESP_OK;
}
void vTaskDelayUntil(TickType_t *wake, TickType_t period)
{
    *wake += period;
}
unsigned uxTaskGetStackHighWaterMark(TaskHandle_t task)
{
    (void)task;
    return 2048;
}
FaultReason SafetyIO_Fault(void)
{
    return safety_fault;
}
bool SafetyIO_StopPending(void)
{
    return stop_pending;
}

static MotorStatus task_status(void)
{
    MotorStatus result;
    ModbusTask_GetStatus(&result);
    return result;
}
static void owner_tick(unsigned elapsed_us, bool refresh_request, bool refresh_safety)
{
    now_us += elapsed_us;
    if (refresh_request)
    {
        latest.tick = xTaskGetTickCount();
        xQueueOverwrite(motor_requests, &latest);
    }
    if (refresh_safety)
    {
        physical.tick_ms = (uint32_t)(now_us / 1000);
        xQueueOverwrite(safety_status, &physical);
    }
    ModbusTask_Cycle();
}
static void owner_pump(unsigned count)
{
    for (unsigned n = 0; n < count; ++n)
        owner_tick(1000, true, true);
}
static void owner_boot(void)
{
    reset_mock();
    actions = (ModbusActions){0};
    feedback = (ModbusFeedback){0};
    driver_initialized = command_fault = execution_fault = inhibit_seen = false;
    previous_service_us = last_stack_sample_us = 0;
    last_init_attempt_us = -1000000;
    max_service_us = max_service_gap_us = max_jitter_us = overruns = 0;
    request_queue = (Queue){.size = sizeof(MotorRequest)};
    status_queue = (Queue){.size = sizeof(MotorStatus)};
    safety_queue = (Queue){.size = sizeof(SafetySnapshot)};
    physical = (SafetySnapshot){
        .valid = true, .commissioned = true, .relay_ok = true, .stop_ok = true, .outputs_ok = true};
    safety_fault = FAULT_NONE;
    stop_pending = false;
    latest = request(false, 0);
    latest.epoch = 1;
    owner_pump(250);
    assert(ModbusTask_IsReady() && task_status().ready && fake.run_commands == 0);
}
static void owner_start(void)
{
    assert(ModbusTask_Arm(2));
    owner_pump(3); /* Old stopped request cannot consume the new ARM. */
    assert(fake.run_commands == 0 && actions.arm);
    latest.run = latest.permissive = true;
    latest.output = 30;
    latest.epoch = 2;
    fake.status = 0x0237;
    owner_pump(300);
    assert(task_status().run_authorized && task_status().operation_enabled);
    assert(!actions.arm && !task_status().run_locked);
}
static void test_owner_mailbox_and_safety(void)
{
    owner_boot();
    owner_start();
    assert(!ModbusTask_StartConfirmed(now_us));
    int64_t entered = 1000000;
    (void)ModbusTask_StartConfirmed(entered);
    owner_pump(1);
    assert(ModbusTask_StartConfirmed(entered));
    /* Latest value wins even when many controller updates precede one send. */
    while (task_status().transaction.pending)
        owner_pump(1);
    unsigned writes = fake.run_commands;
    latest.output = 40;
    xQueueOverwrite(motor_requests, &latest);
    latest.output = 55;
    xQueueOverwrite(motor_requests, &latest);
    latest.output = 60;
    xQueueOverwrite(motor_requests, &latest);
    while (fake.run_commands == writes)
        owner_pump(1);
    assert(fake.hsw == 9830 && request_queue.count == 1);
    /* STOP overrides an old RUN mailbox. No destructive latch consumption. */
    stop_pending = true;
    writes = fake.run_commands;
    owner_pump(120);
    assert(stop_pending && fake.run_commands == writes && fake.stw == 0x047e);
    stop_pending = false;
    physical.stop_ok = true;
    owner_pump(150);
    assert(fake.run_commands == writes && !task_status().run_authorized);
    /* Cancel an ARM and submit STOP before its matching request arrives. */
    latest.run = false;
    owner_pump(120);
    assert(ModbusTask_Arm(3));
    ModbusTask_Disarm();
    latest.epoch = 3;
    latest.run = true;
    owner_pump(120);
    assert(fake.run_commands == writes && !actions.arm);

    owner_boot();
    owner_start();
    writes = fake.run_commands;
    safety_fault = FAULT_EMERGENCY_STOP;
    owner_pump(120);
    assert(fake.run_commands == writes && !task_status().run_authorized);
    safety_fault = FAULT_NONE;
    owner_pump(120);
    assert(fake.run_commands == writes);

    owner_boot();
    owner_start();
    writes = fake.run_commands;
    for (unsigned n = 0; n < 100; n++)
        owner_tick(1000, false, true);
    assert(fake.run_commands <= writes + 1 && !task_status().run_authorized);
    writes = fake.run_commands;
    owner_pump(150);
    assert(fake.run_commands == writes);

    owner_boot();
    owner_start();
    writes = fake.run_commands;
    now_us += CONTROL_CLOCK_TIMEOUT_MS * 1000;
    assert(!task_status().communication_ok && task_status().run_locked);
    assert(!ModbusTask_StartConfirmed(entered) && !ModbusTask_Arm(4));
    (void)writes;
    puts("PASS sole UART owner, latest setpoint, epoch-bound ARM, STOP latch preserved, "
         "emergency/no restart, stale demand/status");
}
static void test_single_transaction_and_timing(void)
{
    const unsigned delay[] = {8000, 30000, 70000};
    for (unsigned c = 0; c < 3; c++)
    {
        owner_boot();
        owner_start();
        fake.response_delay_us = delay[c];
        owner_pump(1000);
        unsigned writes = fake.run_commands, reads = fake.reads;
        unsigned max_gap = 0, max_read_gap = 0;
        int64_t last_write = 0, last_read = 0;
        for (unsigned n = 0; n < 10000; n++)
        {
            MotorStatus before = task_status();
            unsigned previous_writes = fake.run_commands, previous_reads = fake.reads;
            owner_tick(1000, n % 10 == 0,
                       true); /* Real 100 Hz request publisher, 1 kHz UART service. */
            if (before.transaction.pending)
            {
                assert(fake.run_commands == previous_writes && fake.reads == previous_reads);
            }
            if (fake.run_commands != previous_writes)
            {
                if (last_write && now_us - last_write > max_gap)
                    max_gap = (unsigned)(now_us - last_write);
                last_write = now_us;
            }
            if (fake.reads != previous_reads)
            {
                if (last_read && now_us - last_read > max_read_gap)
                    max_read_gap = (unsigned)(now_us - last_read);
                last_read = now_us;
            }
            assert(!task_status().run_locked && task_status().status_valid);
        }
        MotorStatus measured = task_status();
        printf(
            "period_ms=%u delay_us=%u writes_hz=%.2f reads_hz=%.2f max_write_us=%u max_read_us=%u"
            " gap_max_us=%u jitter_max_us=%u first_rx_us=%u rtt_us=%u misses=%u late_max_us=%u "
            "blockers=%u\n",
            V20_COMMAND_PERIOD_MS, delay[c], (fake.run_commands - writes) / 10.0,
            (fake.reads - reads) / 10.0, max_gap, max_read_gap,
            measured.bus.task_service_gap_max_us, measured.bus.task_jitter_max_us,
            measured.bus.max_first_rx_latency_us, measured.transaction.max_rtt_us,
            measured.bus.write_deadline_misses, measured.bus.max_write_lateness_us,
            measured.bus.last_write_blockers);
        assert(max_gap < 450000 && max_read_gap < 450000);
        assert(measured.bus.task_service_gap_max_us == 1000 &&
               measured.bus.task_jitter_max_us == 0);
        assert(fake.reads >
               reads + 30); /* 40 ms writes must not starve status reads at 70 ms RTT. */
        if (c == 0)
            assert(max_gap <= V20_COMMAND_PERIOD_MS * 1000 + 12000);
    }
}
static void test_stop_behind_read_and_fault_reset(void)
{
    owner_boot();
    owner_start();
    fake.response_delay_us = 70000;
    while (!(task_status().transaction.pending &&
             task_status().transaction.type == V20_OP_READ_STATUS))
        owner_pump(1);
    unsigned writes = fake.commands, runs = fake.run_commands;
    const int64_t stop_us = now_us;
    stop_pending = true;
    while (fake.commands == writes)
        owner_pump(1);
    assert(fake.stw == 0x047e && fake.run_commands == runs);
    printf("STOP behind 70 ms status read: off1_tx_delay_us=%u\n", (unsigned)(now_us - stop_us));
    assert(now_us - stop_us <= 83000);

    owner_boot();
    owner_start();
    latest.output = 60;
    writes = fake.run_commands;
    while (fake.run_commands == writes)
        owner_pump(1);
    fake.rx_size = fake.rx_offset = 0;
    /* One lost ACK is tolerated inside the comm-loss window; a link that
     * stays dead latches when the window expires. */
    owner_pump(81);
    assert(!task_status().run_locked && task_status().communication_ok);
    fake.fail_read = true;
    for (unsigned n = 0; n < V20_COMM_LOSS_TIMEOUT_MS + 10u && !task_status().run_locked; ++n)
        owner_pump(1);
    fake.fail_read = false;
    assert(task_status().run_locked && !ModbusTask_Arm(3));
    runs = fake.run_commands;
    owner_pump(500);
    assert(fake.run_commands == runs);
    latest.run = false;
    latest.output = 0;
    fake.status = 0x0231;
    ModbusTask_RequestRecheck();
    owner_pump(500);
    assert(!task_status().run_locked && fake.run_commands == runs);
    latest.run = true;
    latest.permissive = true;
    latest.output = 30;
    latest.epoch = 3;
    owner_pump(200);
    assert(fake.run_commands == runs); /* RESET is not START. */
    assert(ModbusTask_Arm(3));
    fake.status = 0x0237;
    owner_pump(300);
    assert(fake.run_commands > runs && task_status().run_authorized);
    puts("PASS STOP outranks polling, real fault stays latched, explicit RESET then separate "
         "epoch-bound START");
}

static void test_timeout_resolution_and_budget(void)
{
    owner_boot();
    owner_start();
    unsigned writes = fake.run_commands;
    while (fake.run_commands == writes)
        owner_pump(1);
    fake.rx_size = fake.rx_offset = 0;
    while (task_status().transaction.pending)
        owner_pump(1);
    assert(task_status().recovery.write_ack_timeouts == 1);
    assert(task_status().recovery.original_write.deadline_lateness_us == 0);
    assert(task_status().write_verification_pending);
    writes = fake.run_commands;
    while (task_status().write_verification_pending)
    {
        owner_pump(1);
        assert(fake.run_commands == writes);
    }
    assert(task_status().recovery.write_readback_recovered == 1);
    /* Scheduling jitter remains observable as lateness. Misses count only
     * beyond V20_WRITE_MISS_TOLERANCE_US (see test_v20_recovery). */
    owner_boot();
    owner_start();
    for (unsigned n = 0; n < 1000; n++)
        owner_tick(n % 2 ? 1200 : 800, n % 10 == 0, true);
    assert(task_status().bus.task_jitter_max_us == 200);
    assert(task_status().bus.max_write_lateness_us > 0);
    assert((task_status().bus.max_write_lateness_us > V20_WRITE_MISS_TOLERANCE_US) ==
           (task_status().bus.write_deadline_misses > 0));
    /* Driver execution budget is unchanged and now independently enforced. */
    fake.enqueue_delay_us = 6000;
    writes = fake.run_commands;
    while (fake.run_commands == writes)
        owner_pump(1);
    assert(task_status().modbus_timing_fault && task_status().run_locked);
    assert(task_status().bus.task_overruns > 0);
    /* The latch gates communication_ok, but the raw link stays visible so a
     * timing fault is not misread as a V20 communication failure. */
    assert(!task_status().communication_ok && task_status().link_ok);
    assert(task_status().errors == 0 && task_status().timeouts == 0);
    fake.enqueue_delay_us = 0;
    latest.run = false;
    latest.output = 0;
    fake.status = 0x0231;
    ModbusTask_RequestRecheck();
    assert(!task_status().modbus_timing_fault && task_status().run_locked);
    owner_pump(500);
    assert(!task_status().modbus_timing_fault && !task_status().run_locked);
    assert(!task_status().run_authorized);
    puts("PASS 1 ms deadline observation, bounded read-back/no RUN, jitter counters and unchanged "
         "5 ms execution budget");
}
int main(void)
{
    test_owner_mailbox_and_safety();
    test_single_transaction_and_timing();
    test_stop_behind_read_and_fault_reset();
    test_timeout_resolution_and_budget();
    return 0;
}
