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

// Built-in speaker of the Calliope mini v1/v2.
//
// The speaker hangs off the OUT2 side of the DRV8837 motor driver (shared with
// motor M1): nSLEEP = P0_28, IN1 = P0_29, IN2 = P0_30. Sound is produced like
// in pxt-calliope: nSLEEP high, IN2 high, PWM on IN1 -> OUT2 toggles H/L.
// IN2 must go low again whenever no tone is playing, otherwise IN1=0/IN2=1
// holds OUT2 high (DC through the speaker, motor M1 would turn).
//
// API follows the Calliope mini V3 / micro:bit V2 MicroPython port:
//   speaker.on(), speaker.off(), speaker.is_on(), pin_speaker, set_volume()

#include "MicroBitPin.h"

extern "C" {

#include "nrf_gpio.h"
#include "py/runtime.h"
#include "microbit/modmicrobit.h"

#define SPEAKER_PIN_SLEEP ((uint32_t)MICROBIT_PIN_MOTOR_SLEEP)
#define SPEAKER_PIN_IN1   ((uint32_t)MICROBIT_PIN_MOTOR_IN1)
#define SPEAKER_PIN_IN2   ((uint32_t)MICROBIT_PIN_MOTOR_IN2)

typedef struct _microbit_speaker_obj_t {
    mp_obj_base_t base;
} microbit_speaker_obj_t;

static bool speaker_enabled = true;
uint8_t microbit_volume = 255;

void microbit_speaker_init(void) {
    speaker_enabled = true;
    microbit_volume = 255;
    nrf_gpio_pin_clear(SPEAKER_PIN_IN2);
    nrf_gpio_pin_clear(SPEAKER_PIN_IN1);
    nrf_gpio_pin_clear(SPEAKER_PIN_SLEEP);
    nrf_gpio_cfg_output(SPEAKER_PIN_IN2);
    nrf_gpio_cfg_output(SPEAKER_PIN_IN1);
    nrf_gpio_cfg_output(SPEAKER_PIN_SLEEP);
}

// Called (also from interrupts) when a tone starts or stops on pin_speaker.
void microbit_speaker_sound(bool on) {
    if (on) {
        nrf_gpio_pin_set(SPEAKER_PIN_SLEEP);
        nrf_gpio_pin_set(SPEAKER_PIN_IN2);
    } else {
        // IN2 first: IN1=1/IN2=0 only drives OUT1, never DC on the speaker (OUT2).
        nrf_gpio_pin_clear(SPEAKER_PIN_IN2);
        nrf_gpio_pin_clear(SPEAKER_PIN_IN1);
    }
}

bool microbit_pin_is_speaker(const microbit_pin_obj_t *pin) {
    return pin == &microbit_m_in1_obj;
}

// Pin used by music/audio/speech when no pin is given: the speaker while it is
// on (default), otherwise pin0 like on the micro:bit.
const microbit_pin_obj_t *microbit_speaker_default_pin(void) {
    return speaker_enabled ? &microbit_m_in1_obj : &microbit_p0_obj;
}

STATIC mp_obj_t microbit_speaker_on(mp_obj_t self_in) {
    (void)self_in;
    speaker_enabled = true;
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(microbit_speaker_on_obj, microbit_speaker_on);

STATIC mp_obj_t microbit_speaker_off(mp_obj_t self_in) {
    (void)self_in;
    speaker_enabled = false;
    microbit_speaker_sound(false);
    nrf_gpio_pin_clear(SPEAKER_PIN_SLEEP);
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(microbit_speaker_off_obj, microbit_speaker_off);

STATIC mp_obj_t microbit_speaker_is_on(mp_obj_t self_in) {
    (void)self_in;
    return mp_obj_new_bool(speaker_enabled);
}
MP_DEFINE_CONST_FUN_OBJ_1(microbit_speaker_is_on_obj, microbit_speaker_is_on);

STATIC mp_obj_t microbit_set_volume(mp_obj_t volume_in) {
    mp_int_t volume = mp_obj_get_int(volume_in);
    if (volume < 0) {
        volume = 0;
    } else if (volume > 255) {
        volume = 255;
    }
    microbit_volume = volume;
    return mp_const_none;
}
MP_DEFINE_CONST_FUN_OBJ_1(microbit_set_volume_obj, microbit_set_volume);

STATIC const mp_map_elem_t microbit_speaker_locals_dict_table[] = {
    { MP_OBJ_NEW_QSTR(MP_QSTR_on), (mp_obj_t)&microbit_speaker_on_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_off), (mp_obj_t)&microbit_speaker_off_obj },
    { MP_OBJ_NEW_QSTR(MP_QSTR_is_on), (mp_obj_t)&microbit_speaker_is_on_obj },
};
STATIC MP_DEFINE_CONST_DICT(microbit_speaker_locals_dict, microbit_speaker_locals_dict_table);

const mp_obj_type_t microbit_speaker_type = {
    { &mp_type_type },
    .name = MP_QSTR_MicroBitSpeaker,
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
    .locals_dict = (mp_obj_dict_t*)&microbit_speaker_locals_dict,
};

const microbit_speaker_obj_t microbit_speaker_obj = {
    {&microbit_speaker_type},
};

}
