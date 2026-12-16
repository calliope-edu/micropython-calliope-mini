/*
 * This file is part of the MicroPython project, http://micropython.org/
 *
 * The MIT License (MIT)
 *
 * Copyright (c) 2026 The Calliope mini MicroPython authors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

// Built-in analog microphone of the Calliope mini v1/v2 (P0_3 = AIN4).
//
// The level is the peak-to-peak swing of the raw 10-bit ADC value divided by 4
// (0..255), the same measure pxt-calliope uses on these boards. Measured on a
// mini: silence ~1, talking well below 64, a clap ~125-250, blowing saturates.
//
// API follows the Calliope mini V3 / micro:bit V2 MicroPython port:
//   microphone.sound_level(), set_threshold(), current_event(), is_event(),
//   was_event(), get_events(), SoundEvent.LOUD / QUIET / CLAP.
// sound_level_db() is not provided: this microphone is not calibrated.
//
// Events need continuous sampling. It starts with the first use of an event
// function and runs in the 6 ms ticker: a short burst per tick, evaluated over
// a ~100 ms window.

extern "C" {

#include "nrf.h"
#include "py/runtime.h"
#include "microbit/modmicrobit.h"

#define SOUND_EVENT_QUIET (0)
#define SOUND_EVENT_LOUD (1)
#define SOUND_EVENT_CLAP (2)

#define EVENT_HISTORY_SIZE (8)

#define LEVEL_BURST_SAMPLES (256)   // sound_level(): ~17 ms of audio
#define TICK_SAMPLES (4)            // background: samples per 6 ms tick
#define WINDOW_TICKS (16)           // background: ~100 ms per level value
#define CLAP_MAX_WINDOWS (2)        // LOUD lasting at most ~200 ms = clap

#define DEFAULT_THRESHOLD_LOUD (64)
#define DEFAULT_THRESHOLD_QUIET (32)

/****************************************************************/
// SoundEvent

typedef struct _microbit_soundevent_obj_t {
    mp_obj_base_t base;
    qstr name;
} microbit_soundevent_obj_t;

STATIC void microbit_soundevent_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind) {
    (void)kind;
    microbit_soundevent_obj_t *self = (microbit_soundevent_obj_t*)self_in;
    mp_printf(print, "SoundEvent('%q')", self->name);
}

extern const microbit_soundevent_obj_t microbit_soundevent_quiet_obj;
extern const microbit_soundevent_obj_t microbit_soundevent_loud_obj;
extern const microbit_soundevent_obj_t microbit_soundevent_clap_obj;

STATIC const mp_map_elem_t microbit_soundevent_locals_dict_table[] = {
    { MP_OBJ_NEW_QSTR(MP_QSTR_LOUD), (mp_obj_t)&microbit_soundevent_loud_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_QUIET), (mp_obj_t)&microbit_soundevent_quiet_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_CLAP), (mp_obj_t)&microbit_soundevent_clap_obj },
};
STATIC MP_DEFINE_CONST_DICT(microbit_soundevent_locals_dict, microbit_soundevent_locals_dict_table);

const mp_obj_type_t microbit_soundevent_type = {
    { &mp_type_type },
    .name = MP_QSTR_MicroBitSoundEvent,
    .print = microbit_soundevent_print,
    .make_new = NULL,
    .call = NULL,
    .unary_op = NULL,
    .binary_op = NULL,
    .attr = NULL,
    .subscr = NULL,
    .getiter = NULL,
    .iternext = NULL,
    .buffer_p = {NULL},
    .protocol = NULL,
    .parent = NULL,
    .locals_dict = (mp_obj_dict_t*)&microbit_soundevent_locals_dict,
};

const microbit_soundevent_obj_t microbit_soundevent_quiet_obj = {{&microbit_soundevent_type}, MP_QSTR_quiet};
const microbit_soundevent_obj_t microbit_soundevent_loud_obj = {{&microbit_soundevent_type}, MP_QSTR_loud};
const microbit_soundevent_obj_t microbit_soundevent_clap_obj = {{&microbit_soundevent_type}, MP_QSTR_clap};

STATIC const microbit_soundevent_obj_t *const sound_event_obj_map[] = {
    [SOUND_EVENT_QUIET] = &microbit_soundevent_quiet_obj,
    [SOUND_EVENT_LOUD] = &microbit_soundevent_loud_obj,
    [SOUND_EVENT_CLAP] = &microbit_soundevent_clap_obj,
};

STATIC uint8_t sound_event_from_obj(mp_obj_t sound) {
    for (uint8_t i = 0; i < MP_ARRAY_SIZE(sound_event_obj_map); ++i) {
        if (sound == (mp_obj_t)sound_event_obj_map[i]) {
            return i;
        }
    }
    mp_raise_ValueError("invalid sound");
}

/****************************************************************/
// ADC access (shared with pin.read_analog(), see microbit_adc_busy)

// Set while the main thread uses the ADC; the ticker then skips its samples.
volatile bool microbit_adc_busy = false;

static inline void mic_adc_begin(void) {
    NRF_ADC->ENABLE = ADC_ENABLE_ENABLE_Enabled;
    NRF_ADC->CONFIG = (ADC_CONFIG_RES_10bit << ADC_CONFIG_RES_Pos) |
                      (ADC_CONFIG_INPSEL_AnalogInputOneThirdPrescaling << ADC_CONFIG_INPSEL_Pos) |
                      (ADC_CONFIG_REFSEL_SupplyOneThirdPrescaling << ADC_CONFIG_REFSEL_Pos) |
                      (ADC_CONFIG_PSEL_AnalogInput4 << ADC_CONFIG_PSEL_Pos) | // P0_3 microphone
                      (ADC_CONFIG_EXTREFSEL_None << ADC_CONFIG_EXTREFSEL_Pos);
}

static inline uint32_t mic_adc_sample(void) {
    NRF_ADC->TASKS_START = 1;
    while (NRF_ADC->BUSY & ADC_BUSY_BUSY_Msk) {
    }
    return NRF_ADC->RESULT;
}

static inline void mic_adc_end(void) {
    NRF_ADC->ENABLE = ADC_ENABLE_ENABLE_Disabled;
}

static inline uint8_t level_from_range(uint32_t lo, uint32_t hi) {
    uint32_t level = (hi - lo) / 4;
    return level > 255 ? 255 : level;
}

/****************************************************************/
// Background level detector (runs in the ticker)

static volatile bool detector_running = false;
static volatile uint8_t threshold_loud = DEFAULT_THRESHOLD_LOUD;
static volatile uint8_t threshold_quiet = DEFAULT_THRESHOLD_QUIET;
static uint16_t window_lo, window_hi;
static uint8_t window_ticks;
static uint8_t loud_windows;

static volatile uint8_t sound_event_current = SOUND_EVENT_QUIET;
static volatile uint8_t sound_event_active_mask = 0;
static volatile uint8_t sound_event_history_index = 0;
static volatile uint8_t sound_event_history_array[EVENT_HISTORY_SIZE];

static void window_reset(void) {
    window_lo = 1023;
    window_hi = 0;
    window_ticks = 0;
}

static void sound_event_add(uint8_t ev) {
    sound_event_current = ev;
    sound_event_active_mask |= 1 << ev;
    if (sound_event_history_index < EVENT_HISTORY_SIZE) {
        sound_event_history_array[sound_event_history_index++] = ev;
    }
}

static void detector_evaluate(uint8_t level) {
    if (level >= threshold_loud) {
        if (sound_event_current != SOUND_EVENT_LOUD && loud_windows == 0) {
            sound_event_add(SOUND_EVENT_LOUD);
        }
        if (loud_windows < 255) {
            ++loud_windows;
        }
    } else {
        if (loud_windows > 0 && loud_windows <= CLAP_MAX_WINDOWS) {
            // A short loud burst: report it as a clap as well.
            sound_event_add(SOUND_EVENT_CLAP);
        }
        loud_windows = 0;
        if (level <= threshold_quiet && sound_event_current != SOUND_EVENT_QUIET) {
            sound_event_add(SOUND_EVENT_QUIET);
        }
    }
}

void microbit_microphone_tick(void) {
    if (!detector_running || microbit_adc_busy) {
        return;
    }
    mic_adc_begin();
    for (int i = 0; i < TICK_SAMPLES; ++i) {
        uint32_t v = mic_adc_sample();
        if (v < window_lo) {
            window_lo = v;
        }
        if (v > window_hi) {
            window_hi = v;
        }
    }
    mic_adc_end();
    if (++window_ticks >= WINDOW_TICKS) {
        uint8_t level = level_from_range(window_lo, window_hi);
        window_reset();
        detector_evaluate(level);
    }
}

void microbit_microphone_init(void) {
    detector_running = false;
    threshold_loud = DEFAULT_THRESHOLD_LOUD;
    threshold_quiet = DEFAULT_THRESHOLD_QUIET;
    sound_event_current = SOUND_EVENT_QUIET;
    sound_event_active_mask = 0;
    sound_event_history_index = 0;
    loud_windows = 0;
    window_reset();
}

static void detector_start(void) {
    if (!detector_running) {
        window_reset();
        detector_running = true;
    }
}

/****************************************************************/
// microphone object

typedef struct _microbit_microphone_obj_t {
    mp_obj_base_t base;
} microbit_microphone_obj_t;

STATIC mp_obj_t microbit_microphone_sound_level(mp_obj_t self_in) {
    (void)self_in;
    uint32_t lo = 1023, hi = 0;
    microbit_adc_busy = true;
    mic_adc_begin();
    for (int i = 0; i < LEVEL_BURST_SAMPLES; ++i) {
        uint32_t v = mic_adc_sample();
        if (v < lo) {
            lo = v;
        }
        if (v > hi) {
            hi = v;
        }
    }
    mic_adc_end();
    microbit_adc_busy = false;
    return MP_OBJ_NEW_SMALL_INT(level_from_range(lo, hi));
}
MP_DEFINE_CONST_FUN_OBJ_1(microbit_microphone_sound_level_obj, microbit_microphone_sound_level);

STATIC mp_obj_t microbit_microphone_set_threshold(mp_obj_t self_in, mp_obj_t sound_in, mp_obj_t value_in) {
    (void)self_in;
    uint8_t sound = sound_event_from_obj(sound_in);
    mp_int_t value = mp_obj_get_int(value_in);
    if (value < 0) {
        value = 0;
    } else if (value > 255) {
        value = 255;
    }
    if (sound == SOUND_EVENT_LOUD) {
        threshold_loud = value;
    } else if (sound == SOUND_EVENT_QUIET) {
        threshold_quiet = value;
    } else {
        mp_raise_ValueError("invalid sound");
    }
    detector_start();
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_3(microbit_microphone_set_threshold_obj, microbit_microphone_set_threshold);

STATIC mp_obj_t microbit_microphone_current_event(mp_obj_t self_in) {
    (void)self_in;
    detector_start();
    return (mp_obj_t)sound_event_obj_map[sound_event_current];
}
MP_DEFINE_CONST_FUN_OBJ_1(microbit_microphone_current_event_obj, microbit_microphone_current_event);

STATIC mp_obj_t microbit_microphone_is_event(mp_obj_t self_in, mp_obj_t sound_in) {
    (void)self_in;
    detector_start();
    uint8_t sound = sound_event_from_obj(sound_in);
    return mp_obj_new_bool(sound == sound_event_current);
}
MP_DEFINE_CONST_FUN_OBJ_2(microbit_microphone_is_event_obj, microbit_microphone_is_event);

STATIC mp_obj_t microbit_microphone_was_event(mp_obj_t self_in, mp_obj_t sound_in) {
    (void)self_in;
    detector_start();
    uint8_t sound = sound_event_from_obj(sound_in);
    mp_obj_t result = mp_obj_new_bool(sound_event_active_mask & (1 << sound));
    sound_event_active_mask &= ~(1 << sound);
    sound_event_history_index = 0;
    return result;
}
MP_DEFINE_CONST_FUN_OBJ_2(microbit_microphone_was_event_obj, microbit_microphone_was_event);

STATIC mp_obj_t microbit_microphone_get_events(mp_obj_t self_in) {
    (void)self_in;
    detector_start();
    uint8_t n = sound_event_history_index;
    if (n == 0) {
        return mp_const_empty_tuple;
    }
    mp_obj_tuple_t *o = (mp_obj_tuple_t*)mp_obj_new_tuple(n, NULL);
    for (uint8_t i = 0; i < n; ++i) {
        o->items[i] = (mp_obj_t)sound_event_obj_map[sound_event_history_array[i]];
    }
    sound_event_history_index = 0;
    return o;
}
MP_DEFINE_CONST_FUN_OBJ_1(microbit_microphone_get_events_obj, microbit_microphone_get_events);

STATIC const mp_map_elem_t microbit_microphone_locals_dict_table[] = {
    { MP_OBJ_NEW_QSTR(MP_QSTR_sound_level), (mp_obj_t)&microbit_microphone_sound_level_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_set_threshold), (mp_obj_t)&microbit_microphone_set_threshold_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_current_event), (mp_obj_t)&microbit_microphone_current_event_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_is_event), (mp_obj_t)&microbit_microphone_is_event_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_was_event), (mp_obj_t)&microbit_microphone_was_event_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_get_events), (mp_obj_t)&microbit_microphone_get_events_obj },
};
STATIC MP_DEFINE_CONST_DICT(microbit_microphone_locals_dict, microbit_microphone_locals_dict_table);

const mp_obj_type_t microbit_microphone_type = {
    { &mp_type_type },
    .name = MP_QSTR_MicroBitMicrophone,
    .print = NULL,
    .make_new = NULL,
    .call = NULL,
    .unary_op = NULL,
    .binary_op = NULL,
    .attr = NULL,
    .subscr = NULL,
    .getiter = NULL,
    .iternext = NULL,
    .buffer_p = {NULL},
    .protocol = NULL,
    .parent = NULL,
    .locals_dict = (mp_obj_dict_t*)&microbit_microphone_locals_dict,
};

const microbit_microphone_obj_t microbit_microphone_obj = {
    {&microbit_microphone_type},
};

}
