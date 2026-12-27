/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef ERHAI_AUDIO_OUTPUT_VOLUME_H
#define ERHAI_AUDIO_OUTPUT_VOLUME_H

#include <stdint.h>

/* Built-in speaker output shares one -42..0 dB linear-in-dB curve between
 * the IOAudio2 range map published to the HAL (0.42 dB/step) and the PCM gain
 * applied in MuyuPlayback. Raw 0 is exact silence; raw 1..100 maps -41.58..0 dB
 * as Q15 (32767 = 0 dB). */
#define ERHAI_OUTPUT_VOLUME_FLOOR_DB (-42)
#define ERHAI_OUTPUT_VOLUME_STEPS 100
#define ERHAI_OUTPUT_VOLUME_Q15_ONE 32767
/* kAudioLevelControlTranferFunction2Over1: the slider is the square of the raw value,
 * so half of the slider maps to raw ~71 (-12.2 dB on this -42..0 dB curve vs -21.0 dB linear-in-dB).
 * 待对照 muyu 实时 FDT/厂商模块核实 (exact Xiaomi Pad 7 Pro Android speaker curve midpoint). */
#define ERHAI_OUTPUT_VOLUME_TRANSFER 5

static inline int32_t erhai_output_volume_q15(int percent)
{
    static const int16_t gain[101] = {
        0, 273, 287, 301, 316, 331, 348, 365, 383, 402,
        422, 443, 465, 488, 512, 538, 564, 592, 621, 652,
        685, 719, 754, 791, 831, 872, 915, 960, 1008, 1058,
        1110, 1165, 1223, 1284, 1347, 1414, 1484, 1558, 1635, 1716,
        1801, 1890, 1984, 2082, 2185, 2293, 2407, 2526, 2651, 2783,
        2920, 3065, 3217, 3376, 3544, 3719, 3903, 4097, 4300, 4513,
        4736, 4971, 5217, 5476, 5747, 6032, 6330, 6644, 6973, 7319,
        7681, 8062, 8461, 8880, 9320, 9782, 10267, 10775, 11309, 11870,
        12458, 13075, 13723, 14402, 15116, 15865, 16651, 17476, 18342, 19250,
        20204, 21205, 22255, 23358, 24515, 25730, 27005, 28342, 29747, 31220,
        32767
    };
    if (percent <= 0)
        return 0;
    if (percent >= ERHAI_OUTPUT_VOLUME_STEPS)
        return ERHAI_OUTPUT_VOLUME_Q15_ONE;
    return gain[percent];
}

static inline int16_t erhai_output_scale_sample(int16_t sample, int32_t gain_q15)
{
    const int32_t product = (int32_t)sample * gain_q15;
    const int32_t half = ERHAI_OUTPUT_VOLUME_Q15_ONE / 2;
    return (int16_t)((product + (product < 0 ? -half : half)) / ERHAI_OUTPUT_VOLUME_Q15_ONE);
}

#ifdef __cplusplus
template <class Dictionary, class Array, class SetNumber>
static bool erhai_output_level_dictionary(Dictionary *d, uint32_t value, SetNumber number, uint32_t channels = 2)
{
    Dictionary *range = Dictionary::withCapacity(4);
    Array *map = Array::withCapacity(1);
    if (!range || !map) {
        if (range)
            range->release();
        if (map)
            map->release();
        return false;
    }
    number(range, "start int value", 0, 32);
    number(range, "start db value", uint64_t((int64_t)ERHAI_OUTPUT_VOLUME_FLOOR_DB) << 32, 64);
    number(range, "integer steps", ERHAI_OUTPUT_VOLUME_STEPS, 32);
    /* Round down to 24 fractional bits so Float32 endpoints stay <= 0 dB. */
    const uint64_t stepDb = (((uint64_t)(uint32_t)(-ERHAI_OUTPUT_VOLUME_FLOOR_DB) << 24) / ERHAI_OUTPUT_VOLUME_STEPS) << 8;
    number(range, "db per step", stepDb, 64);
    map->setObject(range);
    d->setObject("range map", map);
    range->release();
    map->release();
    number(d, "minimum value", 0, 32);
    number(d, "maximum value", ERHAI_OUTPUT_VOLUME_STEPS, 32);
    number(d, "transfer function", ERHAI_OUTPUT_VOLUME_TRANSFER, 32);
    number(d, "left value", value, 32);
    number(d, "center value", value, 32);
    number(d, "right value", value, 32);
    number(d, "left channel", 1, 32);
    number(d, "right channel", channels == 1 ? 1 : 2, 32);
    return true;
}
#endif

#endif
