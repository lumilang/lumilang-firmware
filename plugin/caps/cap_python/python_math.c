/* The `math` module: CPython's names over LumiLang's own number functions, in float32. @req PLG-176 */
#include <float.h>
#include <math.h>

#include "py/runtime.h"

#include "python_lumilang_core.h"

#define FROM_DEGREES    0.017453292f
#define TO_DEGREES      57.29578f
#define NATURAL_LOG_TWO 0.6931472f
#define NATURAL_BASE    2.7182817f
#define NUMBER(function, first, second) lumilang_python_number(CAP_PYTHON_NUMBER_##function, first, second)

static void math_require(bool valid)
{
    if (!valid) mp_raise_ValueError(MP_ERROR_TEXT("math domain error"));
}

/* LumiLang holds a result past float range at +-FLT_MAX; CPython raises. */
static mp_obj_t math_result(float value)
{
    if (value >= FLT_MAX || value <= -FLT_MAX) mp_raise_msg(&mp_type_OverflowError, MP_ERROR_TEXT("math range error"));
    return mp_obj_new_float(value);
}

static mp_obj_t math_square_root(mp_obj_t value_object)
{
    float value = mp_obj_get_float(value_object);
    math_require(value >= 0.0f);
    return math_result(NUMBER(SQRT, value, 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_square_root_obj, math_square_root);   // namecheck: ok MicroPython's macro

static mp_obj_t math_log2(mp_obj_t value_object)
{
    float value = mp_obj_get_float(value_object);
    math_require(value > 0.0f);
    return math_result(NUMBER(LOG2, value, 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_log2_obj, math_log2);   // namecheck: ok MicroPython's macro

static mp_obj_t math_log10(mp_obj_t value_object)
{
    float value = mp_obj_get_float(value_object);
    math_require(value > 0.0f);
    return math_result(NUMBER(LOG10, value, 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_log10_obj, math_log10);   // namecheck: ok MicroPython's macro

/* log(x[, base]) */
static mp_obj_t math_log(size_t count, const mp_obj_t *arguments)
{
    float value = mp_obj_get_float(arguments[0]);
    math_require(value > 0.0f);
    float logarithm = NUMBER(LOG2, value, 0.0f);
    if (count == 1) return math_result(logarithm * NATURAL_LOG_TWO);
    float base = mp_obj_get_float(arguments[1]);
    math_require(base > 0.0f);
    if (base == 1.0f) mp_raise_msg(&mp_type_ZeroDivisionError, MP_ERROR_TEXT("divide by zero"));
    return math_result(logarithm / NUMBER(LOG2, base, 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(math_log_obj, 1, 2, math_log);   // namecheck: ok MicroPython's macro

static mp_obj_t math_exponential(mp_obj_t value_object)
{
    return math_result(NUMBER(POWER, NATURAL_BASE, mp_obj_get_float(value_object)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_exponential_obj, math_exponential);   // namecheck: ok MicroPython's macro

/* LumiLang's pow() makes 0 where the real result is no number; CPython raises. */
static mp_obj_t math_power(mp_obj_t base_object, mp_obj_t exponent_object)
{
    float base = mp_obj_get_float(base_object), exponent = mp_obj_get_float(exponent_object);
    math_require(!(base == 0.0f && exponent < 0.0f) && !(base < 0.0f && NUMBER(FLOOR, exponent, 0.0f) != exponent));
    return math_result(NUMBER(POWER, base, exponent));
}
static MP_DEFINE_CONST_FUN_OBJ_2(math_power_obj, math_power);   // namecheck: ok MicroPython's macro

/* LumiLang's trig runs in degrees. */
static mp_obj_t math_cos(mp_obj_t value_object)
{
    return mp_obj_new_float(NUMBER(COS, mp_obj_get_float(value_object) * TO_DEGREES, 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_cos_obj, math_cos);   // namecheck: ok MicroPython's macro

static mp_obj_t math_sin(mp_obj_t value_object)
{
    return mp_obj_new_float(NUMBER(SIN, mp_obj_get_float(value_object) * TO_DEGREES, 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_sin_obj, math_sin);   // namecheck: ok MicroPython's macro

static mp_obj_t math_tangent(mp_obj_t value_object)
{
    return mp_obj_new_float(NUMBER(TAN, mp_obj_get_float(value_object) * TO_DEGREES, 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_tangent_obj, math_tangent);   // namecheck: ok MicroPython's macro

static mp_obj_t math_arc_cosine(mp_obj_t value_object)
{
    float value = mp_obj_get_float(value_object);
    math_require(value >= -1.0f && value <= 1.0f);
    return mp_obj_new_float(NUMBER(ACOS, value, 0.0f) * FROM_DEGREES);
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_arc_cosine_obj, math_arc_cosine);   // namecheck: ok MicroPython's macro

static mp_obj_t math_arc_sine(mp_obj_t value_object)
{
    float value = mp_obj_get_float(value_object);
    math_require(value >= -1.0f && value <= 1.0f);
    return mp_obj_new_float(NUMBER(ASIN, value, 0.0f) * FROM_DEGREES);
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_arc_sine_obj, math_arc_sine);   // namecheck: ok MicroPython's macro

static mp_obj_t math_arc_tangent(mp_obj_t value_object)
{
    return mp_obj_new_float(NUMBER(ATAN2, mp_obj_get_float(value_object), 1.0f) * FROM_DEGREES);
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_arc_tangent_obj, math_arc_tangent);   // namecheck: ok MicroPython's macro

static mp_obj_t math_arc_tangent_of_ratio(mp_obj_t up_object, mp_obj_t across_object)
{
    return mp_obj_new_float(NUMBER(ATAN2, mp_obj_get_float(up_object), mp_obj_get_float(across_object)) * FROM_DEGREES);
}
static MP_DEFINE_CONST_FUN_OBJ_2(math_arc_tangent_of_ratio_obj, math_arc_tangent_of_ratio);   // namecheck: ok MicroPython's macro

static mp_obj_t math_hypotenuse(mp_obj_t first_object, mp_obj_t second_object)
{
    return math_result(NUMBER(HYPOT, mp_obj_get_float(first_object), mp_obj_get_float(second_object)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(math_hypotenuse_obj, math_hypotenuse);   // namecheck: ok MicroPython's macro

static mp_obj_t math_absolute(mp_obj_t value_object)
{
    return mp_obj_new_float(NUMBER(ABS, mp_obj_get_float(value_object), 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_absolute_obj, math_absolute);   // namecheck: ok MicroPython's macro

static mp_obj_t math_remainder(mp_obj_t dividend_object, mp_obj_t divisor_object)
{
    float divisor = mp_obj_get_float(divisor_object);
    math_require(divisor != 0.0f);
    return mp_obj_new_float(NUMBER(REMAINDER, mp_obj_get_float(dividend_object), divisor));
}
static MP_DEFINE_CONST_FUN_OBJ_2(math_remainder_obj, math_remainder);   // namecheck: ok MicroPython's macro

static mp_obj_t math_floor(mp_obj_t value_object)
{
    return mp_obj_new_int_from_float(NUMBER(FLOOR, mp_obj_get_float(value_object), 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_floor_obj, math_floor);   // namecheck: ok MicroPython's macro

static mp_obj_t math_ceil(mp_obj_t value_object)
{
    return mp_obj_new_int_from_float(NUMBER(CEIL, mp_obj_get_float(value_object), 0.0f));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_ceil_obj, math_ceil);   // namecheck: ok MicroPython's macro

/* The whole part as a float: floor above zero, ceil below. */
static float math_whole_part(float value)
{
    return lumilang_python_number(value < 0.0f ? CAP_PYTHON_NUMBER_CEIL : CAP_PYTHON_NUMBER_FLOOR, value, 0.0f);
}

static mp_obj_t math_truncate(mp_obj_t value_object)
{
    return mp_obj_new_int_from_float(math_whole_part(mp_obj_get_float(value_object)));
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_truncate_obj, math_truncate);   // namecheck: ok MicroPython's macro

static mp_obj_t math_split(mp_obj_t value_object)
{
    float value = mp_obj_get_float(value_object), whole = math_whole_part(value);
    mp_obj_t parts[2] = { mp_obj_new_float(value - whole), mp_obj_new_float(whole) };
    return mp_obj_new_tuple(2, parts);
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_split_obj, math_split);   // namecheck: ok MicroPython's macro

static mp_obj_t math_copysign(mp_obj_t magnitude_object, mp_obj_t sign_object)
{
    return mp_obj_new_float(copysignf(mp_obj_get_float(magnitude_object), mp_obj_get_float(sign_object)));
}
static MP_DEFINE_CONST_FUN_OBJ_2(math_copysign_obj, math_copysign);   // namecheck: ok MicroPython's macro

static mp_obj_t math_to_degrees(mp_obj_t value_object)
{
    return mp_obj_new_float(mp_obj_get_float(value_object) * TO_DEGREES);
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_to_degrees_obj, math_to_degrees);   // namecheck: ok MicroPython's macro

static mp_obj_t math_from_degrees(mp_obj_t value_object)
{
    return mp_obj_new_float(mp_obj_get_float(value_object) * FROM_DEGREES);
}
static MP_DEFINE_CONST_FUN_OBJ_1(math_from_degrees_obj, math_from_degrees);   // namecheck: ok MicroPython's macro

static mp_obj_t math_is_not_a_number(mp_obj_t value_object) { return mp_obj_new_bool(isnan(mp_obj_get_float(value_object))); }
static MP_DEFINE_CONST_FUN_OBJ_1(math_is_not_a_number_obj, math_is_not_a_number);   // namecheck: ok MicroPython's macro

static mp_obj_t math_is_infinite(mp_obj_t value_object) { return mp_obj_new_bool(isinf(mp_obj_get_float(value_object))); }
static MP_DEFINE_CONST_FUN_OBJ_1(math_is_infinite_obj, math_is_infinite);   // namecheck: ok MicroPython's macro

static mp_obj_t math_is_finite(mp_obj_t value_object) { return mp_obj_new_bool(isfinite(mp_obj_get_float(value_object))); }
static MP_DEFINE_CONST_FUN_OBJ_1(math_is_finite_obj, math_is_finite);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t math_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_math) },
    { MP_ROM_QSTR(MP_QSTR_e), mp_const_float_e },
    { MP_ROM_QSTR(MP_QSTR_pi), mp_const_float_pi },
    { MP_ROM_QSTR(MP_QSTR_tau), mp_const_float_tau },
    { MP_ROM_QSTR(MP_QSTR_inf), mp_const_float_inf },
    { MP_ROM_QSTR(MP_QSTR_nan), mp_const_float_nan },
    { MP_ROM_QSTR(MP_QSTR_sqrt), MP_ROM_PTR(&math_square_root_obj) },
    { MP_ROM_QSTR(MP_QSTR_pow), MP_ROM_PTR(&math_power_obj) },
    { MP_ROM_QSTR(MP_QSTR_exp), MP_ROM_PTR(&math_exponential_obj) },
    { MP_ROM_QSTR(MP_QSTR_log), MP_ROM_PTR(&math_log_obj) },
    { MP_ROM_QSTR(MP_QSTR_log2), MP_ROM_PTR(&math_log2_obj) },
    { MP_ROM_QSTR(MP_QSTR_log10), MP_ROM_PTR(&math_log10_obj) },
    { MP_ROM_QSTR(MP_QSTR_cos), MP_ROM_PTR(&math_cos_obj) },
    { MP_ROM_QSTR(MP_QSTR_sin), MP_ROM_PTR(&math_sin_obj) },
    { MP_ROM_QSTR(MP_QSTR_tan), MP_ROM_PTR(&math_tangent_obj) },
    { MP_ROM_QSTR(MP_QSTR_acos), MP_ROM_PTR(&math_arc_cosine_obj) },
    { MP_ROM_QSTR(MP_QSTR_asin), MP_ROM_PTR(&math_arc_sine_obj) },
    { MP_ROM_QSTR(MP_QSTR_atan), MP_ROM_PTR(&math_arc_tangent_obj) },
    { MP_ROM_QSTR(MP_QSTR_atan2), MP_ROM_PTR(&math_arc_tangent_of_ratio_obj) },
    { MP_ROM_QSTR(MP_QSTR_hypot), MP_ROM_PTR(&math_hypotenuse_obj) },
    { MP_ROM_QSTR(MP_QSTR_ceil), MP_ROM_PTR(&math_ceil_obj) },
    { MP_ROM_QSTR(MP_QSTR_floor), MP_ROM_PTR(&math_floor_obj) },
    { MP_ROM_QSTR(MP_QSTR_trunc), MP_ROM_PTR(&math_truncate_obj) },
    { MP_ROM_QSTR(MP_QSTR_fabs), MP_ROM_PTR(&math_absolute_obj) },
    { MP_ROM_QSTR(MP_QSTR_fmod), MP_ROM_PTR(&math_remainder_obj) },
    { MP_ROM_QSTR(MP_QSTR_modf), MP_ROM_PTR(&math_split_obj) },
    { MP_ROM_QSTR(MP_QSTR_copysign), MP_ROM_PTR(&math_copysign_obj) },
    { MP_ROM_QSTR(MP_QSTR_degrees), MP_ROM_PTR(&math_to_degrees_obj) },
    { MP_ROM_QSTR(MP_QSTR_radians), MP_ROM_PTR(&math_from_degrees_obj) },
    { MP_ROM_QSTR(MP_QSTR_isnan), MP_ROM_PTR(&math_is_not_a_number_obj) },
    { MP_ROM_QSTR(MP_QSTR_isinf), MP_ROM_PTR(&math_is_infinite_obj) },
    { MP_ROM_QSTR(MP_QSTR_isfinite), MP_ROM_PTR(&math_is_finite_obj) },
};
static MP_DEFINE_CONST_DICT(math_globals, math_globals_table);   // namecheck: ok MicroPython's macro

const mp_obj_module_t math_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &math_globals };
MP_REGISTER_MODULE(MP_QSTR_math, math_module);
