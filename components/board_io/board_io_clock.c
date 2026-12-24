/* @req DEV-43. PCF8563 datasheet Rev.11 section 8.4, PCF85063A datasheet Rev.7 section 8.3: seconds, minutes, hours, days,
 * weekdays, months, years in BCD from the seconds register; bit 7 of seconds is VL or OS, set while the time is lost. */
#include "board_io_clock.h"

#define CONTROL_STOP 0x20         /* Control_1 bit 5 on both chips */
#define CONTROL_12_HOUR 0x02      /* PCF85063A Control_1 bit 1 */
#define SECONDS_TIME_LOST 0x80
#define MONTHS_CENTURY 0x80       /* PCF8563 only: set in the 2100s */
#define SECONDS_PER_DAY 86400

typedef struct {
    uint8_t seconds_register;
    bool century;
} layout_t;

static const layout_t LAYOUTS[] = {
    [BOARD_IO_CLOCK_PCF8563] = {0x02, true},
    [BOARD_IO_CLOCK_PCF85063] = {0x04, false},
};

int board_io_clock_read_size(board_io_clock_chip_t chip)
{
    return LAYOUTS[chip].seconds_register + 7;
}

/* A BCD byte under `mask` as a number no larger than `max`, or -1. */
static int decimal_of(uint8_t value, uint8_t mask, int max)
{
    value &= mask;
    int tens = value >> 4, ones = value & 0x0F;
    return ones > 9 || tens * 10 + ones > max ? -1 : tens * 10 + ones;
}

static uint8_t binary_coded(int value)
{
    return (uint8_t) ((value / 10) << 4 | value % 10);
}

static bool leap(int year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static int month_days(int year, int month)
{
    static const uint8_t DAYS[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return DAYS[month - 1] + (month == 2 && leap(year));
}

/* Days since 1970-01-01 of a date from 1970 on (H. Hinnant's days_from_civil, non-negative years only). */
static int64_t days_of(int year, int month, int day)
{
    year -= month <= 2;
    int era = year / 400, year_of_era = year - era * 400;
    int day_of_year = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5 + day - 1;
    int day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    return (int64_t) era * 146097 + day_of_era - 719468;
}

bool board_io_clock_decode(board_io_clock_chip_t chip, const uint8_t *registers, int64_t *seconds)
{
    const layout_t *layout = &LAYOUTS[chip];
    const uint8_t *time = registers + layout->seconds_register;
    if ((registers[0] & CONTROL_STOP) || (chip == BOARD_IO_CLOCK_PCF85063 && (registers[0] & CONTROL_12_HOUR))
        || (time[0] & SECONDS_TIME_LOST)) {
        return false;
    }
    int second = decimal_of(time[0], 0x7F, 59), minute = decimal_of(time[1], 0x7F, 59), hour = decimal_of(time[2], 0x3F, 23);
    int day = decimal_of(time[3], 0x3F, 31), month = decimal_of(time[5], 0x1F, 12), year = decimal_of(time[6], 0xFF, 99);
    if (second < 0 || minute < 0 || hour < 0 || day < 1 || month < 1 || year < 0) {
        return false;
    }
    year += layout->century && (time[5] & MONTHS_CENTURY) ? 2100 : 2000;
    if (day > month_days(year, month)) {
        return false;
    }
    *seconds = days_of(year, month, day) * SECONDS_PER_DAY + hour * 3600 + minute * 60 + second;
    return true;
}

bool board_io_clock_encode(board_io_clock_chip_t chip, int64_t seconds, uint8_t out[BOARD_IO_CLOCK_WRITE_SIZE])
{
    const layout_t *layout = &LAYOUTS[chip];
    int64_t first = days_of(2000, 1, 1) * SECONDS_PER_DAY, end = days_of(layout->century ? 2200 : 2100, 1, 1) * SECONDS_PER_DAY;
    if (seconds < first || seconds >= end) {
        return false;
    }
    int64_t days = seconds / SECONDS_PER_DAY;
    int within = (int) (seconds % SECONDS_PER_DAY);
    /* H. Hinnant's civil_from_days, from 1970 on. */
    int64_t shifted = days + 719468;
    int era = (int) (shifted / 146097), day_of_era = (int) (shifted - (int64_t) era * 146097);
    int year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
    int day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    int month_index = (5 * day_of_year + 2) / 153;
    int day = day_of_year - (153 * month_index + 2) / 5 + 1, month = month_index < 10 ? month_index + 3 : month_index - 9;
    int year = year_of_era + era * 400 + (month <= 2);
    out[0] = layout->seconds_register;
    out[1] = binary_coded(within % 60);
    out[2] = binary_coded(within / 60 % 60);
    out[3] = binary_coded(within / 3600);
    out[4] = binary_coded(day);
    out[5] = (uint8_t) ((days + 4) % 7);   /* 1970-01-01 was a Thursday; Sunday is 0 */
    out[6] = (uint8_t) (binary_coded(month) | (year >= 2100 ? MONTHS_CENTURY : 0));
    out[7] = binary_coded(year % 100);
    return true;
}

bool board_io_clock_should_write(bool chip_valid, int64_t chip_seconds, int64_t system_seconds, int64_t since_write_seconds)
{
    int64_t apart = chip_seconds - system_seconds;
    bool differs = !chip_valid || apart > 2 || apart < -2;
    return differs && (since_write_seconds < 0 || since_write_seconds >= 3600);
}
