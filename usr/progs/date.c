#include "syscall.h"
#include "string.h"
#include "shell.h"
#include <stdint.h>

// Constants for time conversion
#define NANOS_PER_SEC 1000000000ULL
#define SECS_PER_MIN 60
#define MINS_PER_HOUR 60
#define HOURS_PER_DAY 24
#define SECS_PER_HOUR (SECS_PER_MIN * MINS_PER_HOUR)
#define SECS_PER_DAY (SECS_PER_HOUR * HOURS_PER_DAY)

// Days in each month (non-leap year)
static const int days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

// Month names
static const char* month_names[] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun",
    "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
};

// Check if a year is a leap year
static int is_leap_year(int year) {
    if (year % 4 != 0) return 0;
    if (year % 100 != 0) return 1;
    if (year % 400 != 0) return 0;
    return 1;
}

// Get days in a month for a given year
static int get_days_in_month(int month, int year) {
    if (month == 1 && is_leap_year(year)) {
        return 29;
    }
    return days_in_month[month];
}

int main(int argc, char **argv)
{
    int fd = _open(-1, "dev/rtc0");
    if (fd < 0) {
        printf("date: cannot open rtc device\n");
        return 1;
    }
    
    uint64_t time_ns;
    long n = _read(fd, &time_ns, sizeof(uint64_t));
    _close(fd);
    
    if (n != sizeof(uint64_t)) {
        printf("date: cannot read time from rtc\n");
        return 1;
    }
    
    // Convert nanoseconds to seconds (Unix epoch: Jan 1, 1970 00:00:00 GMT)
    uint64_t time_sec = time_ns / NANOS_PER_SEC;
    
    // Calculate seconds, minutes, hours
    uint64_t sec = time_sec % SECS_PER_MIN;
    uint64_t total_mins = time_sec / SECS_PER_MIN;
    uint64_t min = total_mins % MINS_PER_HOUR;
    uint64_t total_hours = total_mins / MINS_PER_HOUR;
    uint64_t hour = total_hours % HOURS_PER_DAY;
    uint64_t total_days = total_hours / HOURS_PER_DAY;
    
    // Calculate year, month, day
    // Start from 1970
    int year = 1970;
    uint64_t days = total_days;
    
    // Find the year
    while (1) {
        int days_in_year = is_leap_year(year) ? 366 : 365;
        if (days < days_in_year) {
            break;
        }
        days -= days_in_year;
        year++;
    }
    
    // Find the month and day
    int month = 0;
    int day = 1;
    while (month < 12) {
        int days_in_this_month = get_days_in_month(month, year);
        if (days < days_in_this_month) {
            day = (int)days + 1;
            break;
        }
        days -= days_in_this_month;
        month++;
    }
    
    // Print in format: DD MMM YYYY HH:MM:SS
    printf("%02d %s %d %02llu:%02llu:%02llu\n", 
           day, month_names[month], year, (unsigned long long)hour, (unsigned long long)min, (unsigned long long)sec);
    
    return 0;
}
