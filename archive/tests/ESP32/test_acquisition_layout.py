"""Architectural invariants in addition to production C integration tests."""
import re
import unittest
from pathlib import Path
ROOT=Path(__file__).resolve().parents[3] / 'ESP32'
class AcquisitionOwnershipTests(unittest.TestCase):
    def test_single_producer_and_no_control_queue_feedback(self):
        control=(ROOT/'src/ControlTask.c').read_text()
        sensor=(ROOT/'src/SensorTask.c').read_text()
        queues=(ROOT/'src/TaskQueues.c').read_text()
        self.assertNotRegex(control,r'xQueuePeek\(\s*pitot_samples')
        self.assertEqual(len(re.findall(r'xQueueOverwrite\(pitot_samples',control)),1)
        self.assertNotIn('PressureSensors_PitotStep',sensor)
        self.assertNotIn('PressureSensors_Init',sensor)
        self.assertNotIn('pitot_samples',sensor)
        self.assertIn('xQueueOverwrite(pressure_taps',sensor)
        # One-element latest-value queues from static storage (P3-02).
        self.assertIn('#define LATEST TASK_QUEUE_LATEST_VALUE_LENGTH',queues)
        self.assertIn('#define TASK_QUEUE_LATEST_VALUE_LENGTH 1u',
                      (ROOT/'include/TaskQueues.h').read_text())
        self.assertRegex(queues,r'pitot_samples = xQueueCreateStatic\(LATEST, sizeof\(PitotSample\)')
        self.assertRegex(queues,
                         r'pressure_taps = xQueueCreateStatic\(LATEST, sizeof\(PressureTapSample\)')
        self.assertNotIn('xQueueCreate(',queues)
        # Changes to timer phases require their own timing analysis.
        self.assertIn('sensor_phase ? sensor_task_handle : control_task_handle',control)
        loop=control[control.index('void ControlTask('):]
        self.assertLess(loop.index('Control_ProcessCommands'),loop.index('Control_AcquirePitot'))
        self.assertLess(loop.index('Control_AcquirePitot'),loop.index('Control_UpdateController'))

class ModbusOwnershipTests(unittest.TestCase):
    def test_control_uses_mailbox_and_uart_has_one_owner(self):
        control=(ROOT/'src/ControlTask.c').read_text()
        owner=(ROOT/'src/ModbusTask.c').read_text()
        self.assertNotIn('V20Modbus_',control)
        self.assertNotIn('xQueueOverwrite(motor_status',control)
        self.assertIn('xQueueOverwrite(motor_status',owner)
        self.assertIn('V20Modbus_Service(&request, safe)',owner)
        self.assertIn('SafetyIO_StopPending()',owner)
        self.assertNotIn('SafetyIO_Stop()',owner)
        self.assertNotIn('printf(',owner)
        self.assertIn('CONFIG_FREERTOS_HZ=1000',(ROOT/'sdkconfig.defaults').read_text())

if __name__=='__main__':unittest.main()
