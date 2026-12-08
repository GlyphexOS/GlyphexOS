/*
 * GlyphexOS - time zones (see include/glyphex/timezone.h).
 *
 * The city table follows the IANA tz database (tzdata 2026f rules; checked
 * against the host database by tools/tests/tz_test.sh). Several cities
 * may share one rule; the id of an extra city is "<IANA zone>:<City>".
 * Rules are POSIX TZ strings:  std offset [dst [offset] [,start[/time],end[/time]]]
 * with names like "EST" or "<+0530>", offsets positive WEST of Greenwich
 * (so "EST5" is UTC-5), and transition dates "Mm.w.d" (month m, week w of
 * 5 where 5 = last, weekday d with 0 = Sunday). Times may be negative or
 * above 24 h (e.g. Israel's "M3.4.4/26").
 */
#define LOG_TAG "tz"
#include <glyphex/timezone.h>
#include <glyphex/config.h>
#include <glyphex/kprintf.h>

#include <stdlib.h>
#include <string.h>

#define US_E  "EST5EDT,M3.2.0,M11.1.0"
#define US_C  "CST6CDT,M3.2.0,M11.1.0"
#define US_M  "MST7MDT,M3.2.0,M11.1.0"
#define US_P  "PST8PDT,M3.2.0,M11.1.0"
#define EU_W  "WET0WEST,M3.5.0/1,M10.5.0"
#define EU_C  "CET-1CEST,M3.5.0,M10.5.0/3"
#define EU_E  "EET-2EEST,M3.5.0/3,M10.5.0/4"
#define AU_E  "AEST-10AEDT,M10.1.0,M4.1.0/3"

#define NA  "North America"
#define SA  "Central & South America"
#define EU  "Europe"
#define AF  "Africa"
#define AS  "Asia"
#define ME  "Middle East"
#define OC  "Australia & Pacific"
#define AT  "Atlantic & Indian Ocean"
#define MAN "Other: fixed UTC offset"

static const struct tz_city cities[] = {
    { "Etc/UTC", MAN, "UTC (Coordinated Universal Time)", "UTC0" },
    /* North America */
    { "America/New_York", NA, "New York", US_E },
    { "America/New_York:Boston", NA, "Boston", US_E },
    { "America/New_York:Washington", NA, "Washington, D.C.", US_E },
    { "America/New_York:Atlanta", NA, "Atlanta", US_E },
    { "America/New_York:Miami", NA, "Miami", US_E },
    { "America/New_York:Philadelphia", NA, "Philadelphia", US_E },
    { "America/Detroit", NA, "Detroit", US_E },
    { "America/Toronto", NA, "Toronto", US_E },
    { "America/Toronto:Montreal", NA, "Montreal", US_E },
    { "America/Toronto:Ottawa", NA, "Ottawa", US_E },
    { "America/Chicago", NA, "Chicago", US_C },
    { "America/Chicago:Dallas", NA, "Dallas", US_C },
    { "America/Chicago:Houston", NA, "Houston", US_C },
    { "America/Chicago:Minneapolis", NA, "Minneapolis", US_C },
    { "America/Chicago:New_Orleans", NA, "New Orleans", US_C },
    { "America/Winnipeg", NA, "Winnipeg", "EST5" },  /* Manitoba: permanent daylight time since Nov 2026 */
    { "America/Regina", NA, "Regina (Saskatchewan)", "CST6" },
    { "America/Denver", NA, "Denver", US_M },
    { "America/Denver:Salt_Lake_City", NA, "Salt Lake City", US_M },
    { "America/Edmonton", NA, "Edmonton", "CST6" },  /* Alberta: permanent daylight time since Nov 2026 */
    { "America/Edmonton:Calgary", NA, "Calgary", "CST6" },
    { "America/Phoenix", NA, "Phoenix (Arizona)", "MST7" },
    { "America/Los_Angeles", NA, "Los Angeles", US_P },
    { "America/Los_Angeles:San_Francisco", NA, "San Francisco", US_P },
    { "America/Los_Angeles:Seattle", NA, "Seattle", US_P },
    { "America/Los_Angeles:Las_Vegas", NA, "Las Vegas", US_P },
    { "America/Vancouver", NA, "Vancouver", "MST7" },  /* B.C.: permanent daylight time since Nov 2026 */
    { "America/Tijuana", NA, "Tijuana", US_P },
    { "America/Anchorage", NA, "Anchorage (Alaska)", "AKST9AKDT,M3.2.0,M11.1.0" },
    { "Pacific/Honolulu", NA, "Honolulu (Hawaii)", "HST10" },
    { "America/Halifax", NA, "Halifax", "AST4ADT,M3.2.0,M11.1.0" },
    { "America/St_Johns", NA, "St. John's (Newfoundland)", "NST3:30NDT,M3.2.0,M11.1.0" },
    { "America/Mexico_City", NA, "Mexico City", "CST6" },
    { "America/Monterrey", NA, "Monterrey", "CST6" },
    { "America/Cancun", NA, "Cancún", "EST5" },
    { "America/Nuuk", NA, "Nuuk (Greenland)", "<-02>2<-01>,M3.5.0/-1,M10.5.0/0" },
    /* Central & South America, Caribbean */
    { "America/Guatemala", SA, "Guatemala City", "CST6" },
    { "America/Costa_Rica", SA, "San José (Costa Rica)", "CST6" },
    { "America/El_Salvador", SA, "San Salvador", "CST6" },
    { "America/Panama", SA, "Panama City", "EST5" },
    { "America/Havana", SA, "Havana", "CST5CDT,M3.2.0/0,M11.1.0/1" },
    { "America/Jamaica", SA, "Kingston (Jamaica)", "EST5" },
    { "America/Puerto_Rico", SA, "San Juan (Puerto Rico)", "AST4" },
    { "America/Santo_Domingo", SA, "Santo Domingo", "AST4" },
    { "America/Bogota", SA, "Bogotá", "<-05>5" },
    { "America/Lima", SA, "Lima", "<-05>5" },
    { "America/Guayaquil", SA, "Quito / Guayaquil", "<-05>5" },
    { "America/Caracas", SA, "Caracas", "<-04>4" },
    { "America/La_Paz", SA, "La Paz", "<-04>4" },
    { "America/Manaus", SA, "Manaus", "<-04>4" },
    { "America/Santiago", SA, "Santiago", "<-04>4<-03>,M9.1.6/24,M4.1.6/24" },
    { "America/Asuncion", SA, "Asunción", "<-03>3" },
    { "America/Argentina/Buenos_Aires", SA, "Buenos Aires", "<-03>3" },
    { "America/Montevideo", SA, "Montevideo", "<-03>3" },
    { "America/Sao_Paulo", SA, "São Paulo", "<-03>3" },
    { "America/Sao_Paulo:Rio", SA, "Rio de Janeiro", "<-03>3" },
    { "America/Sao_Paulo:Brasilia", SA, "Brasília", "<-03>3" },
    { "America/Noronha", SA, "Fernando de Noronha", "<-02>2" },
    /* Europe */
    { "Europe/London", EU, "London", "GMT0BST,M3.5.0/1,M10.5.0" },
    { "Europe/London:Edinburgh", EU, "Edinburgh", "GMT0BST,M3.5.0/1,M10.5.0" },
    { "Europe/Dublin", EU, "Dublin", "GMT0IST,M3.5.0/1,M10.5.0" },
    { "Europe/Lisbon", EU, "Lisbon", EU_W },
    { "Atlantic/Reykjavik", EU, "Reykjavík", "GMT0" },
    { "Europe/Paris", EU, "Paris", EU_C },
    { "Europe/Berlin", EU, "Berlin", EU_C },
    { "Europe/Berlin:Munich", EU, "Munich", EU_C },
    { "Europe/Madrid", EU, "Madrid", EU_C },
    { "Europe/Madrid:Barcelona", EU, "Barcelona", EU_C },
    { "Europe/Rome", EU, "Rome", EU_C },
    { "Europe/Rome:Milan", EU, "Milan", EU_C },
    { "Europe/Amsterdam", EU, "Amsterdam", EU_C },
    { "Europe/Brussels", EU, "Brussels", EU_C },
    { "Europe/Luxembourg", EU, "Luxembourg", EU_C },
    { "Europe/Zurich", EU, "Zurich", EU_C },
    { "Europe/Vienna", EU, "Vienna", EU_C },
    { "Europe/Prague", EU, "Prague", EU_C },
    { "Europe/Warsaw", EU, "Warsaw", EU_C },
    { "Europe/Budapest", EU, "Budapest", EU_C },
    { "Europe/Bratislava", EU, "Bratislava", EU_C },
    { "Europe/Ljubljana", EU, "Ljubljana", EU_C },
    { "Europe/Zagreb", EU, "Zagreb", EU_C },
    { "Europe/Belgrade", EU, "Belgrade", EU_C },
    { "Europe/Copenhagen", EU, "Copenhagen", EU_C },
    { "Europe/Oslo", EU, "Oslo", EU_C },
    { "Europe/Stockholm", EU, "Stockholm", EU_C },
    { "Europe/Malta", EU, "Valletta (Malta)", EU_C },
    { "Europe/Helsinki", EU, "Helsinki", EU_E },
    { "Europe/Tallinn", EU, "Tallinn", EU_E },
    { "Europe/Riga", EU, "Riga", EU_E },
    { "Europe/Vilnius", EU, "Vilnius", EU_E },
    { "Europe/Kyiv", EU, "Kyiv", EU_E },
    { "Europe/Bucharest", EU, "Bucharest", EU_E },
    { "Europe/Sofia", EU, "Sofia", EU_E },
    { "Europe/Athens", EU, "Athens", EU_E },
    { "Asia/Nicosia", EU, "Nicosia (Cyprus)", "EET-2EEST,M3.5.0/3,M10.5.0/4" },
    { "Europe/Chisinau", EU, "Chișinău", "EET-2EEST,M3.5.0/3,M10.5.0/4" },
    { "Europe/Istanbul", EU, "Istanbul", "<+03>-3" },
    { "Europe/Kaliningrad", EU, "Kaliningrad", "EET-2" },
    { "Europe/Minsk", EU, "Minsk", "<+03>-3" },
    { "Europe/Moscow", EU, "Moscow", "MSK-3" },
    { "Europe/Moscow:Saint_Petersburg", EU, "Saint Petersburg", "MSK-3" },
    { "Europe/Samara", EU, "Samara", "<+04>-4" },
    /* Africa */
    { "Africa/Abidjan", AF, "Abidjan", "GMT0" },
    { "Africa/Accra", AF, "Accra", "GMT0" },
    { "Africa/Dakar", AF, "Dakar", "GMT0" },
    { "Africa/Casablanca", AF, "Casablanca", "<+01>-1" },
    { "Africa/Algiers", AF, "Algiers", "CET-1" },
    { "Africa/Tunis", AF, "Tunis", "CET-1" },
    { "Africa/Lagos", AF, "Lagos", "WAT-1" },
    { "Africa/Kinshasa", AF, "Kinshasa", "WAT-1" },
    { "Africa/Luanda", AF, "Luanda", "WAT-1" },
    { "Africa/Cairo", AF, "Cairo", "EET-2EEST,M4.5.5/0,M10.5.4/24" },
    { "Africa/Khartoum", AF, "Khartoum", "CAT-2" },
    { "Africa/Johannesburg", AF, "Johannesburg", "SAST-2" },
    { "Africa/Johannesburg:Cape_Town", AF, "Cape Town", "SAST-2" },
    { "Africa/Harare", AF, "Harare", "CAT-2" },
    { "Africa/Maputo", AF, "Maputo", "CAT-2" },
    { "Africa/Lusaka", AF, "Lusaka", "CAT-2" },
    { "Africa/Windhoek", AF, "Windhoek", "CAT-2" },
    { "Africa/Nairobi", AF, "Nairobi", "EAT-3" },
    { "Africa/Addis_Ababa", AF, "Addis Ababa", "EAT-3" },
    { "Africa/Dar_es_Salaam", AF, "Dar es Salaam", "EAT-3" },
    { "Africa/Kampala", AF, "Kampala", "EAT-3" },
    /* Middle East */
    { "Asia/Jerusalem", ME, "Jerusalem / Tel Aviv", "IST-2IDT,M3.4.4/26,M10.5.0" },
    { "Asia/Beirut", ME, "Beirut", "EET-2EEST,M3.5.0/0,M10.5.0/0" },
    { "Asia/Amman", ME, "Amman", "<+03>-3" },
    { "Asia/Damascus", ME, "Damascus", "<+03>-3" },
    { "Asia/Baghdad", ME, "Baghdad", "<+03>-3" },
    { "Asia/Riyadh", ME, "Riyadh", "<+03>-3" },
    { "Asia/Kuwait", ME, "Kuwait City", "<+03>-3" },
    { "Asia/Qatar", ME, "Doha", "<+03>-3" },
    { "Asia/Tehran", ME, "Tehran", "<+0330>-3:30" },
    { "Asia/Dubai", ME, "Dubai", "<+04>-4" },
    { "Asia/Dubai:Abu_Dhabi", ME, "Abu Dhabi", "<+04>-4" },
    { "Asia/Muscat", ME, "Muscat", "<+04>-4" },
    /* Asia */
    { "Asia/Baku", AS, "Baku", "<+04>-4" },
    { "Asia/Tbilisi", AS, "Tbilisi", "<+04>-4" },
    { "Asia/Yerevan", AS, "Yerevan", "<+04>-4" },
    { "Asia/Kabul", AS, "Kabul", "<+0430>-4:30" },
    { "Asia/Karachi", AS, "Karachi", "PKT-5" },
    { "Asia/Karachi:Lahore", AS, "Lahore / Islamabad", "PKT-5" },
    { "Asia/Tashkent", AS, "Tashkent", "<+05>-5" },
    { "Asia/Yekaterinburg", AS, "Yekaterinburg", "<+05>-5" },
    { "Asia/Almaty", AS, "Almaty / Astana", "<+05>-5" },
    { "Asia/Kolkata", AS, "New Delhi", "IST-5:30" },
    { "Asia/Kolkata:Mumbai", AS, "Mumbai", "IST-5:30" },
    { "Asia/Kolkata:Kolkata", AS, "Kolkata", "IST-5:30" },
    { "Asia/Kolkata:Bengaluru", AS, "Bengaluru", "IST-5:30" },
    { "Asia/Kolkata:Chennai", AS, "Chennai", "IST-5:30" },
    { "Asia/Colombo", AS, "Colombo", "<+0530>-5:30" },
    { "Asia/Kathmandu", AS, "Kathmandu", "<+0545>-5:45" },
    { "Asia/Dhaka", AS, "Dhaka", "<+06>-6" },
    { "Asia/Thimphu", AS, "Thimphu", "<+06>-6" },
    { "Asia/Yangon", AS, "Yangon", "<+0630>-6:30" },
    { "Asia/Bangkok", AS, "Bangkok", "<+07>-7" },
    { "Asia/Ho_Chi_Minh", AS, "Ho Chi Minh City", "<+07>-7" },
    { "Asia/Ho_Chi_Minh:Hanoi", AS, "Hanoi", "<+07>-7" },
    { "Asia/Phnom_Penh", AS, "Phnom Penh", "<+07>-7" },
    { "Asia/Jakarta", AS, "Jakarta", "WIB-7" },
    { "Asia/Novosibirsk", AS, "Novosibirsk", "<+07>-7" },
    { "Asia/Shanghai", AS, "Beijing", "CST-8" },
    { "Asia/Shanghai:Shanghai", AS, "Shanghai", "CST-8" },
    { "Asia/Shanghai:Shenzhen", AS, "Shenzhen / Guangzhou", "CST-8" },
    { "Asia/Hong_Kong", AS, "Hong Kong", "HKT-8" },
    { "Asia/Macau", AS, "Macau", "CST-8" },
    { "Asia/Taipei", AS, "Taipei", "CST-8" },
    { "Asia/Singapore", AS, "Singapore", "<+08>-8" },
    { "Asia/Kuala_Lumpur", AS, "Kuala Lumpur", "<+08>-8" },
    { "Asia/Manila", AS, "Manila", "PST-8" },
    { "Asia/Makassar", AS, "Bali / Makassar", "WITA-8" },
    { "Asia/Irkutsk", AS, "Irkutsk", "<+08>-8" },
    { "Asia/Ulaanbaatar", AS, "Ulaanbaatar", "<+08>-8" },
    { "Asia/Seoul", AS, "Seoul", "KST-9" },
    { "Asia/Pyongyang", AS, "Pyongyang", "KST-9" },
    { "Asia/Tokyo", AS, "Tokyo", "JST-9" },
    { "Asia/Tokyo:Osaka", AS, "Osaka", "JST-9" },
    { "Asia/Jayapura", AS, "Jayapura", "WIT-9" },
    { "Asia/Vladivostok", AS, "Vladivostok", "<+10>-10" },
    { "Asia/Magadan", AS, "Magadan", "<+11>-11" },
    { "Asia/Kamchatka", AS, "Petropavlovsk-Kamchatsky", "<+12>-12" },
    /* Australia & Pacific */
    { "Australia/Sydney", OC, "Sydney", AU_E },
    { "Australia/Melbourne", OC, "Melbourne", AU_E },
    { "Australia/Sydney:Canberra", OC, "Canberra", AU_E },
    { "Australia/Hobart", OC, "Hobart", AU_E },
    { "Australia/Brisbane", OC, "Brisbane", "AEST-10" },
    { "Australia/Adelaide", OC, "Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3" },
    { "Australia/Darwin", OC, "Darwin", "ACST-9:30" },
    { "Australia/Perth", OC, "Perth", "AWST-8" },
    { "Pacific/Auckland", OC, "Auckland", "NZST-12NZDT,M9.5.0,M4.1.0/3" },
    { "Pacific/Auckland:Wellington", OC, "Wellington", "NZST-12NZDT,M9.5.0,M4.1.0/3" },
    { "Pacific/Chatham", OC, "Chatham Islands", "<+1245>-12:45<+1345>,M9.5.0/2:45,M4.1.0/3:45" },
    { "Pacific/Fiji", OC, "Suva (Fiji)", "<+12>-12" },
    { "Pacific/Guam", OC, "Guam", "ChST-10" },
    { "Pacific/Port_Moresby", OC, "Port Moresby", "<+10>-10" },
    { "Pacific/Noumea", OC, "Nouméa", "<+11>-11" },
    { "Pacific/Guadalcanal", OC, "Honiara", "<+11>-11" },
    { "Pacific/Apia", OC, "Apia (Samoa)", "<+13>-13" },
    { "Pacific/Tongatapu", OC, "Nukuʻalofa (Tonga)", "<+13>-13" },
    { "Pacific/Kiritimati", OC, "Kiritimati", "<+14>-14" },
    { "Pacific/Tahiti", OC, "Papeete (Tahiti)", "<-10>10" },
    { "Pacific/Pago_Pago", OC, "Pago Pago", "SST11" },
    /* Atlantic & Indian Ocean */
    { "Atlantic/Azores", AT, "Azores", "<-01>1<+00>,M3.5.0/0,M10.5.0/1" },
    { "Atlantic/Cape_Verde", AT, "Praia (Cape Verde)", "<-01>1" },
    { "Atlantic/Canary", AT, "Canary Islands", EU_W },
    { "Atlantic/Madeira", AT, "Madeira", EU_W },
    { "Atlantic/Bermuda", AT, "Bermuda", "AST4ADT,M3.2.0,M11.1.0" },
    { "Atlantic/South_Georgia", AT, "South Georgia", "<-02>2" },
    { "Indian/Maldives", AT, "Malé (Maldives)", "<+05>-5" },
    { "Indian/Mauritius", AT, "Port Louis (Mauritius)", "<+04>-4" },
    { "Indian/Reunion", AT, "Réunion", "<+04>-4" },
    { "Indian/Mahe", AT, "Victoria (Seychelles)", "<+04>-4" },
    /* Fixed offsets, for anyone whose city is not listed */
    { "Etc/GMT+12", MAN, "UTC−12:00", "<-12>12" }, { "Etc/GMT+11", MAN, "UTC−11:00", "<-11>11" },
    { "Etc/GMT+10", MAN, "UTC−10:00", "<-10>10" }, { "Etc/GMT+9", MAN, "UTC−09:00", "<-09>9" },
    { "Etc/GMT+8", MAN, "UTC−08:00", "<-08>8" },   { "Etc/GMT+7", MAN, "UTC−07:00", "<-07>7" },
    { "Etc/GMT+6", MAN, "UTC−06:00", "<-06>6" },   { "Etc/GMT+5", MAN, "UTC−05:00", "<-05>5" },
    { "Etc/GMT+4", MAN, "UTC−04:00", "<-04>4" },   { "Etc/GMT+3", MAN, "UTC−03:00", "<-03>3" },
    { "Etc/GMT+2", MAN, "UTC−02:00", "<-02>2" },   { "Etc/GMT+1", MAN, "UTC−01:00", "<-01>1" },
    { "Etc/GMT-1", MAN, "UTC+01:00", "<+01>-1" },  { "Etc/GMT-2", MAN, "UTC+02:00", "<+02>-2" },
    { "Etc/GMT-3", MAN, "UTC+03:00", "<+03>-3" },  { "Etc/GMT-4", MAN, "UTC+04:00", "<+04>-4" },
    { "Etc/GMT-5", MAN, "UTC+05:00", "<+05>-5" },  { "Etc/GMT-6", MAN, "UTC+06:00", "<+06>-6" },
    { "Etc/GMT-7", MAN, "UTC+07:00", "<+07>-7" },  { "Etc/GMT-8", MAN, "UTC+08:00", "<+08>-8" },
    { "Etc/GMT-9", MAN, "UTC+09:00", "<+09>-9" },  { "Etc/GMT-10", MAN, "UTC+10:00", "<+10>-10" },
    { "Etc/GMT-11", MAN, "UTC+11:00", "<+11>-11" }, { "Etc/GMT-12", MAN, "UTC+12:00", "<+12>-12" },
    { "Etc/GMT-13", MAN, "UTC+13:00", "<+13>-13" }, { "Etc/GMT-14", MAN, "UTC+14:00", "<+14>-14" },
};

int tz_count(void) { return (int)(sizeof(cities) / sizeof(cities[0])); }
const struct tz_city *tz_at(int i) { return i >= 0 && i < tz_count() ? &cities[i] : NULL; }

const struct tz_city *tz_find(const char *id)
{
    if (!id) return NULL;
    for (int i = 0; i < tz_count(); i++)
        if (!strcmp(cities[i].id, id)) return &cities[i];
    return NULL;
}

/* Legacy setting (0.2.0): a fixed UTC offset in minutes. */
static const struct tz_city *legacy_zone(void)
{
    static char id[16];
    int off = config_get_int("time.utc_offset", 0);
    if (off % 60) return &cities[0];
    ksnprintf(id, sizeof(id), off > 0 ? "Etc/GMT-%d" : "Etc/GMT+%d", abs(off / 60));
    const struct tz_city *c = off ? tz_find(id) : NULL;
    return c ? c : &cities[0];
}

const struct tz_city *tz_current(void)
{
    const char *id = config_get("time.zone", NULL);
    const struct tz_city *c = id && *id ? tz_find(id) : NULL;
    return c ? c : legacy_zone();
}

/* ------------------------------------------------------------ POSIX TZ rules */

struct rule_time { int month, week, wday, secs; bool ok; };

static const char *skip_name(const char *p)
{
    if (*p == '<') {
        while (*p && *p != '>') p++;
        return *p ? p + 1 : p;
    }
    while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) p++;
    return p;
}

/* [+-]hh[:mm[:ss]] -> seconds */
static const char *parse_hms(const char *p, int *secs)
{
    int sign = 1;
    if (*p == '+') p++;
    else if (*p == '-') { sign = -1; p++; }
    int h = 0, m = 0, s = 0;
    while (*p >= '0' && *p <= '9') h = h * 10 + (*p++ - '0');
    if (*p == ':') { p++; while (*p >= '0' && *p <= '9') m = m * 10 + (*p++ - '0'); }
    if (*p == ':') { p++; while (*p >= '0' && *p <= '9') s = s * 10 + (*p++ - '0'); }
    *secs = sign * (h * 3600 + m * 60 + s);
    return p;
}

static const char *parse_date(const char *p, struct rule_time *r)
{
    r->ok = false;
    if (*p != 'M') return p;
    p++;
    r->month = (int)strtol(p, (char **)&p, 10);
    if (*p++ != '.') return p;
    r->week = (int)strtol(p, (char **)&p, 10);
    if (*p++ != '.') return p;
    r->wday = (int)strtol(p, (char **)&p, 10);
    r->secs = 2 * 3600;
    if (*p == '/') p = parse_hms(p + 1, &r->secs);
    r->ok = r->month >= 1 && r->month <= 12 && r->week >= 1 && r->week <= 5 && r->wday >= 0 && r->wday <= 6;
    return p;
}

static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int year_of(int64_t t)
{
    int64_t days = t >= 0 ? t / 86400 : (t - 86399) / 86400;
    int y = 1970 + (int)(days / 366);
    while (days_from_civil(y + 1, 1, 1) <= days) y++;
    while (days_from_civil(y, 1, 1) > days) y--;
    return y;
}

/* Local wall-clock seconds (since 1970) of a transition in year y. */
static int64_t transition_local(const struct rule_time *r, int y)
{
    static const int mdays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int len = mdays[r->month - 1] + (r->month == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0));
    int64_t first = days_from_civil(y, r->month, 1);
    int wd1 = (int)(((first % 7) + 7 + 4) % 7);           /* 1970-01-01 was a Thursday */
    int day = 1 + (r->wday - wd1 + 7) % 7 + (r->week - 1) * 7;
    while (day > len) day -= 7;
    return (first + day - 1) * 86400 + r->secs;
}

/* One-off deviations from a rule (a country skipping a change for a year).
 * Keyed by rule string so every city with that rule gets it. */
static const struct { const char *rule; int64_t from, to; int offset_min; } exceptions[] = {
    /* Cuba stayed on daylight time through the 2026/27 winter. */
    { "CST5CDT,M3.2.0/0,M11.1.0/1", 1793509200LL /* 2026-11-01 05:00Z */,
      1825563600LL /* 2027-11-07 05:00Z */, -240 },
};

int tz_rule_offset_min(const char *rule, int64_t utc, bool *is_dst)
{
    if (is_dst) *is_dst = false;
    for (unsigned i = 0; rule && i < sizeof(exceptions) / sizeof(exceptions[0]); i++)
        if (!strcmp(rule, exceptions[i].rule) && utc >= exceptions[i].from && utc < exceptions[i].to) {
            if (is_dst) *is_dst = true;
            return exceptions[i].offset_min;
        }
    if (!rule || !*rule) return 0;
    const char *p = skip_name(rule);
    int std_off = 0;
    p = parse_hms(p, &std_off);                            /* positive = west of UTC */
    int std_min = -std_off / 60;
    if (!*p) return std_min;
    const char *dst_start = p;
    p = skip_name(p);
    if (p == dst_start) return std_min;
    int dst_off = std_off - 3600;
    if (*p && *p != ',') p = parse_hms(p, &dst_off);
    struct rule_time s = { 0 }, e = { 0 };
    if (*p == ',') p = parse_date(p + 1, &s);
    if (*p == ',') p = parse_date(p + 1, &e);
    if (!s.ok || !e.ok) return std_min;                    /* no usable rule: standard time */

    int y = year_of(utc - std_off);
    int64_t start = transition_local(&s, y) + std_off;     /* given in standard time */
    int64_t end = transition_local(&e, y) + dst_off;       /* given in daylight time */
    bool dst = start < end ? (utc >= start && utc < end) : !(utc >= end && utc < start);
    if (is_dst) *is_dst = dst;
    return dst ? -dst_off / 60 : std_min;
}

int tz_offset_min(int64_t utc)
{
    return tz_rule_offset_min(tz_current()->rule, utc, NULL);
}

int64_t tz_local(int64_t utc)
{
    return utc + (int64_t)tz_offset_min(utc) * 60;
}

void tz_format_offset(int m, char *buf, int n)
{
    if (!m) { ksnprintf(buf, (size_t)n, "UTC"); return; }
    int a = abs(m);
    ksnprintf(buf, (size_t)n, "UTC%s%02d:%02d", m < 0 ? "\xe2\x88\x92" : "+", a / 60, a % 60);
}
