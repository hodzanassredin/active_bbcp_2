#!/usr/bin/env python3
"""Эталон для Obx_devSun: формулы таблицы NOAA_Solar_Calculations_day.xls (юлианский век, уравнение
центра, истинная долгота, видимая долгота, поправка наклона, y = tan^2(eps/2)) — другой путь, чем у
ObxSun (дробный год, ряды Фурье). Источник: NOAA GML, https://gml.noaa.gov/grad/solcalc/calcdetails.html .
    python3 tools/sun_ref.py          # таблица эталонов (минуты местного времени от полуночи)
    python3 tools/sun_ref.py --abs    # вывод для Obx_devSun (минуты)
"""
import math, sys, datetime

R = math.radians
D = math.degrees

def jd_of(y, m, d, minutes_utc):
    return datetime.date(y, m, d).toordinal() + 1721424.5 + minutes_utc / 1440.0

def params(jd):
    jc = (jd - 2451545.0) / 36525.0
    l0 = (280.46646 + jc * (36000.76983 + jc * 0.0003032)) % 360
    m = 357.52911 + jc * (35999.05029 - 0.0001537 * jc)
    e = 0.016708634 - jc * (0.000042037 + 0.0000001267 * jc)
    c = (math.sin(R(m)) * (1.914602 - jc * (0.004817 + 0.000014 * jc))
         + math.sin(R(2 * m)) * (0.019993 - 0.000101 * jc) + math.sin(R(3 * m)) * 0.000289)
    tl = l0 + c
    al = tl - 0.00569 - 0.00478 * math.sin(R(125.04 - 1934.136 * jc))
    mo = 23 + (26 + (21.448 - jc * (46.815 + jc * (0.00059 - jc * 0.001813))) / 60) / 60
    oc = mo + 0.00256 * math.cos(R(125.04 - 1934.136 * jc))
    decl = D(math.asin(math.sin(R(oc)) * math.sin(R(al))))
    y = math.tan(R(oc / 2)) ** 2
    eq = 4 * D(y * math.sin(2 * R(l0)) - 2 * e * math.sin(R(m))
               + 4 * e * y * math.sin(R(m)) * math.cos(2 * R(l0))
               - 0.5 * y * y * math.sin(4 * R(l0)) - 1.25 * e * e * math.sin(2 * R(m)))
    return decl, eq

def position(lat, lon, jd):
    decl, eq = params(jd)
    minutes = (jd - 0.5 - math.floor(jd - 0.5)) * 1440.0       # UTC минуты суток
    tst = (minutes + eq + 4 * lon) % 1440
    ha = tst / 4 - 180
    zen = D(math.acos(math.sin(R(lat)) * math.sin(R(decl)) + math.cos(R(lat)) * math.cos(R(decl)) * math.cos(R(ha))))
    a = D(math.acos(((math.sin(R(lat)) * math.cos(R(zen))) - math.sin(R(decl)))
                    / (math.cos(R(lat)) * math.sin(R(zen)))))
    az = (a + 180) % 360 if ha > 0 else (540 - a) % 360
    return az, 90 - zen

def times(lat, lon, y, m, d, tz):
    """восход, полдень, закат — местные минуты от полуночи (xls: эфемерида на местный полдень)."""
    jd = jd_of(y, m, d, 720 - tz * 60)
    decl, eq = params(jd)
    c = math.cos(R(90.833)) / (math.cos(R(lat)) * math.cos(R(decl))) - math.tan(R(lat)) * math.tan(R(decl))
    ha = D(math.acos(c))
    noon = 720 - 4 * lon - eq + tz * 60
    return noon - ha * 4, noon, noon + ha * 4

def hm(x):
    x = round(x * 60) / 60
    return "%02d:%02d:%02d" % (x // 60, x % 60, round((x * 60) % 60))

if __name__ == "__main__":
    lat, lon = 54.51, 36.26
    for (y, m, d) in [(2026, 6, 21), (2026, 12, 21), (2026, 3, 20), (2026, 12, 2)]:
        r, n, s = times(lat, lon, y, m, d, 3)
        jd = jd_of(y, m, d, n - 180)
        az, el = position(lat, lon, jd)
        if "--abs" in sys.argv:
            print(y, m, d, "%.3f %.3f %.3f" % (r, n, s), "noon az %.3f el %.3f" % (az, el))
        else:
            print("%d-%02d-%02d rise %s noon %s set %s  noon az %.2f el %.2f" % (y, m, d, hm(r), hm(n), hm(s), az, el))
