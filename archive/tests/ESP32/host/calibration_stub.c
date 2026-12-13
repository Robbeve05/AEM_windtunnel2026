/* Host-only calibration boundary; storage/CRC/validation are covered by the
 * fan_calibration and gain_schedule suites, which link FanCalibration.c. */
#include <stdbool.h>
#include "FanCalibration.h"
bool FanCalibration_IsValid(void)
{
    return false;
}
float FanCalibration_GetBaseFrequency(float reference, float fallback)
{
    (void)reference;
    return fallback;
}
bool FanCalibration_Validate(const FanCalibrationData *data)
{
    return data && data->count >= 2;
}
