/* `time`, `calendar` and `datetime` for an app: the panel's clock and zone, in whole Unix seconds, and days. Imported in a session
 * only (python_dev_async.c). @req PLG-192 @req PLG-208 */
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

/* The days from 0000-03-01 to a date; years from March, so a leap day is a year's last: the days before the month are (153 m + 2) / 5. */
static mp_int_t days_of(mp_int_t year, mp_int_t month, mp_int_t day)
{
    mp_int_t early = month < 3;
    year -= early;
    return 365 * year + year / 4 - year / 100 + year / 400 + (153 * (month + 12 * early - 3) + 2) / 5 + day - 1;
}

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
    long long days = days_of(field[0], field[1], 0) - 719468LL + field[2];
    return seconds_object((days * 24 + field[3]) * 3600 + field[4] * 60LL + field[5]);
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

/* ------------------------------------------------------------------------------ datetime -- @req PLG-208 */

/* `date` and `timedelta` in whole days, one number each. What is not here of Python's module, datetime.datetime too, is an error by name. */
typedef struct { mp_obj_base_t base; mp_int_t days; } day_t;   /* a date's as days_of(), or a distance */
static const mp_obj_type_t date_type, delta_type;
enum { FIRST_DAY = 306, LAST_DAY = 3652364, MOST_DAYS = 999999999 };   /* 0001-01-01, 9999-12-31, Python's longest timedelta */

static mp_obj_t day_new(const mp_obj_type_t *type, long long days)
{
    bool date = type == &date_type;
    if (date ? days < FIRST_DAY || days > LAST_DAY : days < -MOST_DAYS || days > MOST_DAYS) mp_raise_msg(&mp_type_OverflowError, MP_ERROR_TEXT("date value out of range"));
    day_t *day = mp_obj_malloc(day_t, type);
    day->days = (mp_int_t) days;
    return MP_OBJ_FROM_PTR(day);
}

static void date_fields(mp_int_t days, int field[3])
{
    mp_int_t era = days / 146097, rest = days % 146097, year = (rest - rest / 1460 + rest / 36524 - rest / 146096) / 365;
    rest -= 365 * year + year / 4 - year / 100;
    mp_int_t month = (5 * rest + 2) / 153;
    field[2] = (int) (rest - (153 * month + 2) / 5 + 1);
    field[1] = (int) (month < 10 ? month + 3 : month - 9);
    field[0] = (int) (year + 400 * era + (month > 9));
}

static mp_obj_t date_of(mp_int_t year, mp_int_t month, mp_int_t day)
{
    bool sane = year >= 1 && year <= 9999 && month >= 1 && month <= 12 && day >= 1 && day <= 31;
    mp_int_t days = sane ? days_of(year, month, day) : 0;
    int back[3];
    date_fields(days, back);
    if (!sane || back[1] != month) mp_raise_ValueError(MP_ERROR_TEXT("date: no such day"));
    return day_new(&date_type, days);
}

static mp_obj_t date_make(const mp_obj_type_t *type, size_t count, size_t named, const mp_obj_t *given)
{
    (void) type;
    static const mp_arg_t ALLOWED[] = { { MP_QSTR_year, MP_ARG_REQUIRED | MP_ARG_INT, {.u_int = 0} }, { MP_QSTR_month, MP_ARG_REQUIRED | MP_ARG_INT, {.u_int = 0} },
                                        { MP_QSTR_day, MP_ARG_REQUIRED | MP_ARG_INT, {.u_int = 0} } };
    mp_arg_val_t field[3];
    mp_arg_parse_all_kw_array(count, named, given, 3, ALLOWED, field);
    return date_of(field[0].u_int, field[1].u_int, field[2].u_int);
}

static mp_obj_t delta_make(const mp_obj_type_t *type, size_t count, size_t named, const mp_obj_t *given)
{
    static const mp_arg_t ALLOWED[] = { { MP_QSTR_days, MP_ARG_INT, {.u_int = 0} }, { MP_QSTR_weeks, MP_ARG_KW_ONLY | MP_ARG_INT, {.u_int = 0} } };
    mp_arg_val_t part[2];
    mp_arg_parse_all_kw_array(count, named, given, 2, ALLOWED, part);
    return day_new(type, part[0].u_int + 7LL * part[1].u_int);
}

static mp_int_t days_in(mp_obj_t self) { return ((day_t *) MP_OBJ_TO_PTR(self))->days; }

static void day_print(const mp_print_t *print, mp_obj_t self, mp_print_kind_t kind)
{
    int field[3], days = (int) days_in(self);
    bool date = mp_obj_is_type(self, &date_type);
    if (date) date_fields(days, field);
    if (kind != PRINT_REPR && date) mp_printf(print, "%04d-%02d-%02d", field[0], field[1], field[2]);
    else if (date) mp_printf(print, "datetime.date(%d, %d, %d)", field[0], field[1], field[2]);
    else if (kind == PRINT_REPR) mp_printf(print, days ? "datetime.timedelta(days=%d)" : "datetime.timedelta(0)", days);
    else {
        if (days) mp_printf(print, "%d day%s, ", days, days == 1 || days == -1 ? "" : "s");
        mp_print_str(print, "0:00:00");
    }
}

static mp_obj_t day_unary(mp_unary_op_t op, mp_obj_t self)
{
    if (op == MP_UNARY_OP_HASH) return MP_OBJ_NEW_SMALL_INT(days_in(self));
    return op == MP_UNARY_OP_BOOL ? mp_obj_new_bool(mp_obj_is_type(self, &date_type) || days_in(self)) : MP_OBJ_NULL;
}

/* `left` and `right`, or `back` from it; `from` and `to`: whether each is a date. */
static mp_obj_t day_sum(mp_obj_t left, mp_obj_t right, bool from, bool to, bool back)
{
    if (to && from != back) return MP_OBJ_NULL;   /* date + date, timedelta - date */
    long long days = days_in(right);
    return day_new(from != to ? &date_type : &delta_type, days_in(left) + (back ? -days : days));
}

static mp_obj_t day_binary(mp_binary_op_t op, mp_obj_t left, mp_obj_t right)
{
    bool from = mp_obj_is_type(left, &date_type), to = mp_obj_is_type(right, &date_type);
    if (!to && !mp_obj_is_type(right, &delta_type)) return MP_OBJ_NULL;
    if (from == to && op <= MP_BINARY_OP_MORE_EQUAL) return mp_binary_op(op, MP_OBJ_NEW_SMALL_INT(days_in(left)), MP_OBJ_NEW_SMALL_INT(days_in(right)));
    if (op == MP_BINARY_OP_ADD || op == MP_BINARY_OP_INPLACE_ADD) return day_sum(left, right, from, to, false);
    return op == MP_BINARY_OP_SUBTRACT || op == MP_BINARY_OP_INPLACE_SUBTRACT ? day_sum(left, right, from, to, true) : MP_OBJ_NULL;
}

static mp_obj_t date_today(void)
{
    time_t now = seconds_now();
    struct tm at;
    localtime_r(&now, &at);
    return date_of(at.tm_year + 1900, at.tm_mon + 1, at.tm_mday);
}
static MP_DEFINE_CONST_FUN_OBJ_0(date_today_fun, date_today);   // namecheck: ok MicroPython's macro
static MP_DEFINE_CONST_STATICMETHOD_OBJ(date_today_obj, MP_ROM_PTR(&date_today_fun));

/* 2027-02-28 and nothing else of ISO 8601. */
static mp_obj_t date_from(mp_obj_t text_in)
{
    size_t length;
    const char *text = mp_obj_str_get_data(text_in, &length);
    mp_int_t field[3] = {0};
    bool good = length == 10;
    for (size_t at = 0, part = 0; good && at < 10; at++) {
        if (at == 4 || at == 7) good = text[at] == '-' && ++part;
        else good = unichar_isdigit((byte) text[at]), field[part] = field[part] * 10 + text[at] - '0';
    }
    if (!good) mp_raise_ValueError(MP_ERROR_TEXT("date: not as 2027-02-28"));
    return date_of(field[0], field[1], field[2]);
}
static MP_DEFINE_CONST_FUN_OBJ_1(date_from_fun, date_from);   // namecheck: ok MicroPython's macro
static MP_DEFINE_CONST_STATICMETHOD_OBJ(date_from_obj, MP_ROM_PTR(&date_from_fun));

static mp_obj_t date_weekday(mp_obj_t self) { return MP_OBJ_NEW_SMALL_INT((days_in(self) + 2) % 7); }
static MP_DEFINE_CONST_FUN_OBJ_1(date_weekday_obj, date_weekday);   // namecheck: ok MicroPython's macro
static mp_obj_t date_iso(mp_obj_t self)
{
    vstr_t text;
    mp_print_t print;
    vstr_init_print(&text, 11, &print);
    day_print(&print, self, PRINT_STR);
    return mp_obj_new_str_from_vstr(&text);
}
static MP_DEFINE_CONST_FUN_OBJ_1(date_iso_obj, date_iso);   // namecheck: ok MicroPython's macro

static void date_attr(mp_obj_t self, qstr name, mp_obj_t *out)
{
    static const uint16_t NAMES[] = { MP_QSTR_year, MP_QSTR_month, MP_QSTR_day };
    if (out[0] != MP_OBJ_NULL) return;
    int field[3];
    date_fields(days_in(self), field);
    out[1] = MP_OBJ_SENTINEL;   /* the methods */
    for (size_t at = 0; at < 3; at++)
        if (name == NAMES[at]) out[0] = MP_OBJ_NEW_SMALL_INT(field[at]), out[1] = MP_OBJ_NULL;
}

static void delta_attr(mp_obj_t self, qstr name, mp_obj_t *out)
{
    if (out[0] == MP_OBJ_NULL && name == MP_QSTR_days) out[0] = MP_OBJ_NEW_SMALL_INT(days_in(self));
}

static const mp_rom_map_elem_t date_methods_table[] = {
    { MP_ROM_QSTR(MP_QSTR_today), MP_ROM_PTR(&date_today_obj) },
    { MP_ROM_QSTR(MP_QSTR_fromisoformat), MP_ROM_PTR(&date_from_obj) },
    { MP_ROM_QSTR(MP_QSTR_isoformat), MP_ROM_PTR(&date_iso_obj) },
    { MP_ROM_QSTR(MP_QSTR_weekday), MP_ROM_PTR(&date_weekday_obj) },
};
static MP_DEFINE_CONST_DICT(date_methods, date_methods_table);   // namecheck: ok MicroPython's macro
static MP_DEFINE_CONST_OBJ_TYPE(date_type, MP_QSTR_date, MP_TYPE_FLAG_NONE, make_new, date_make, print, day_print, unary_op, day_unary,
                                binary_op, day_binary, attr, date_attr, locals_dict, &date_methods);
static MP_DEFINE_CONST_OBJ_TYPE(delta_type, MP_QSTR_timedelta, MP_TYPE_FLAG_NONE, make_new, delta_make, print, day_print, unary_op, day_unary,
                                binary_op, day_binary, attr, delta_attr);

static const mp_rom_map_elem_t datetime_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_datetime) },
    { MP_ROM_QSTR(MP_QSTR_date), MP_ROM_PTR(&date_type) },
    { MP_ROM_QSTR(MP_QSTR_timedelta), MP_ROM_PTR(&delta_type) },
};
static MP_DEFINE_CONST_DICT(datetime_globals, datetime_globals_table);   // namecheck: ok MicroPython's macro
const mp_obj_module_t python_datetime_module = { .base = { &mp_type_module }, .globals = (mp_obj_dict_t *) &datetime_globals };
