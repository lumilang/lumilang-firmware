/* `time` and `calendar` for an app: the panel's clock and zone, in whole Unix seconds. Imported in a session only
 * (python_dev_async.c). @req PLG-192 */
#include <time.h>

#include "py/obj.h"
#include "py/runtime.h"
#include "py/smallint.h"

#include "cap_time.h"
#include "python_dev.h"
#include "python_dev_async.h"

#if MICROPY_LONGINT_IMPL == MICROPY_LONGINT_IMPL_NONE   /* a 64-bit host */
#define mp_obj_get_ll mp_obj_get_int
#endif

/* Before the clock is known the seconds count from 1970 at boot, whatever the chip's own clock holds. */
static time_t seconds_now(void)
{
    time_t now;
    return cap_time_now(&now) ? now : (time_t) (python_dev_now_ms() / 1000u);
}

static mp_obj_t seconds_object(long long seconds)
{
    return MP_SMALL_INT_FITS(seconds) ? MP_OBJ_NEW_SMALL_INT((mp_int_t) seconds) : mp_obj_new_int_from_ll(seconds);
}

static mp_obj_t time_time(void) { return seconds_object(seconds_now()); }
static MP_DEFINE_CONST_FUN_OBJ_0(time_time_obj, time_time);   // namecheck: ok MicroPython's macro

/* (year, month, day, hour, minute, second, weekday from Monday 0, day of the year) of the given or this second. */
static mp_obj_t fields_of(size_t count, const mp_obj_t *arguments, struct tm *(*convert)(const time_t *, struct tm *))
{
    time_t second = count && arguments[0] != mp_const_none ? (time_t) mp_obj_get_ll(arguments[0]) : seconds_now();
    struct tm at;
    if (second < -62135596800 || second > 253402300799 || !convert(&second, &at)) mp_raise_ValueError(MP_ERROR_TEXT("time: no such second"));
    const int fields[] = { at.tm_year + 1900, at.tm_mon + 1, at.tm_mday, at.tm_hour, at.tm_min, at.tm_sec, (at.tm_wday + 6) % 7, at.tm_yday + 1 };
    mp_obj_t values[MP_ARRAY_SIZE(fields)];
    for (size_t field = 0; field < MP_ARRAY_SIZE(fields); field++) values[field] = mp_obj_new_int(fields[field]);
    return mp_obj_new_tuple(MP_ARRAY_SIZE(fields), values);
}

static mp_obj_t time_gmtime(size_t count, const mp_obj_t *arguments) { return fields_of(count, arguments, gmtime_r); }
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(time_gmtime_obj, 0, 1, time_gmtime);   // namecheck: ok MicroPython's macro
static mp_obj_t time_localtime(size_t count, const mp_obj_t *arguments) { return fields_of(count, arguments, localtime_r); }
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(time_localtime_obj, 0, 1, time_localtime);   // namecheck: ok MicroPython's macro

/* calendar.timegm((year, month, day, hour, minute, second, ...)): the Unix second of a UTC date, as in Python. */
static mp_obj_t calendar_timegm(mp_obj_t date)
{
    size_t count;
    mp_obj_t *items;
    mp_obj_get_array(date, &count, &items);
    if (count < 6) mp_raise_ValueError(MP_ERROR_TEXT("timegm: (year, month, day, hour, minute, second)"));
    mp_int_t field[6];
    for (size_t index = 0; index < 6; index++) field[index] = mp_obj_get_int(items[index]);
    if (field[0] < 1 || field[0] > 9999 || field[1] < 1 || field[1] > 12) mp_raise_ValueError(MP_ERROR_TEXT("timegm: year 1 to 9999, month 1 to 12"));
    /* Years from March, so a leap day is a year's last: the days before the month are (153 m + 2) / 5. */
    int early = field[1] < 3, year = (int) field[0] - early, month = (int) field[1] + 12 * early - 3;
    int days = 365 * year + year / 4 - year / 100 + year / 400 + (153 * month + 2) / 5 - 1 - 719468;
    return seconds_object(((days + (long long) field[2]) * 24 + field[3]) * 3600 + field[4] * 60LL + field[5]);
}
static MP_DEFINE_CONST_FUN_OBJ_1(calendar_timegm_obj, calendar_timegm);   // namecheck: ok MicroPython's macro

static const mp_rom_map_elem_t time_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_time) },
    { MP_ROM_QSTR(MP_QSTR_time), MP_ROM_PTR(&time_time_obj) },
    { MP_ROM_QSTR(MP_QSTR_gmtime), MP_ROM_PTR(&time_gmtime_obj) },
    { MP_ROM_QSTR(MP_QSTR_localtime), MP_ROM_PTR(&time_localtime_obj) },
    { MP_ROM_QSTR(MP_QSTR_ticks_ms), MP_ROM_PTR(&python_ticks_obj) },
    { MP_ROM_QSTR(MP_QSTR_ticks_diff), MP_ROM_PTR(&python_ticks_diff_obj) },
    { MP_ROM_QSTR(MP_QSTR_ticks_add), MP_ROM_PTR(&python_ticks_add_obj) },
};
static MP_DEFINE_CONST_DICT(time_globals, time_globals_table);   // namecheck: ok MicroPython's macro
const mp_obj_module_t python_time_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &time_globals };

static const mp_rom_map_elem_t calendar_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_calendar) },
    { MP_ROM_QSTR(MP_QSTR_timegm), MP_ROM_PTR(&calendar_timegm_obj) },
};
static MP_DEFINE_CONST_DICT(calendar_globals, calendar_globals_table);   // namecheck: ok MicroPython's macro
const mp_obj_module_t python_calendar_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &calendar_globals };
