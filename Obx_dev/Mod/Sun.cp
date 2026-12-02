MODULE Obx_devSun;
(** Тесты ObxSun. Эталоны независимы от модуля: (1) tools/sun_ref.py — формулы таблицы NOAA_Solar_Calculations_day.xls
	(юлианский век, уравнение центра); (2) api.sunrise-sunset.org для Калуги 54,513 N 36,261 E (сообщил координатор;
	2 декабря, 21 июня, 20 марта 2026) — местное время UTC+3. Допуск по времени — 2 минуты, по углам — 0,3 градуса.
	Числа xls получены командой `python3 tools/sun_ref.py --abs`. Модуль общий для ядер std и active. *)

	IMPORT Sun := ObxSun, UnitAssert;

	CONST
		lat = 54.51; lon = 36.26; tz = 180;
		tol = 2.0;	(* минут *)

	PROCEDURE Hm (h, m, s: INTEGER): REAL;
	BEGIN
		RETURN h * 60 + m + s / 60
	END Hm;

	PROCEDURE Check (y, m, d: INTEGER; rise, noon, set: REAL; IN tag: ARRAY OF CHAR);
		VAR r, n, s: REAL; k: INTEGER;
	BEGIN
		Sun.Times(lat, lon, Sun.DaysFromCivil(y, m, d), tz, r, n, s, k);
		UnitAssert.EqualInt(Sun.normal, k, tag);
		UnitAssert.EqualReal(rise, r, tol, tag + ": восход");
		UnitAssert.EqualReal(noon, n, tol, tag + ": полдень");
		UnitAssert.EqualReal(set, s, tol, tag + ": закат")
	END Check;

	PROCEDURE TestCalendar*;
	BEGIN
		UnitAssert.EqualInt(0, Sun.DaysFromCivil(1970, 1, 1), "эпоха");
		UnitAssert.EqualInt(20789, Sun.DaysFromCivil(2026, 12, 2), "2026-12-02");
		UnitAssert.EqualInt(11016, Sun.DaysFromCivil(2000, 2, 29), "високосный день")
	END TestCalendar;

	PROCEDURE TestKalugaSummerSolstice*;
	BEGIN	(* xls 238.987 756.757 1274.527; API 03:58:52 21:14:39 *)
		Check(2026, 6, 21, 238.987, 756.757, 1274.527, "xls 21.06");
		Check(2026, 6, 21, Hm(3, 58, 52), 756.757, Hm(21, 14, 39), "API 21.06")
	END TestKalugaSummerSolstice;

	PROCEDURE TestKalugaWinterSolstice*;
	BEGIN	(* xls 534.969 752.975 970.981 *)
		Check(2026, 12, 21, 534.969, 752.975, 970.981, "xls 21.12")
	END TestKalugaWinterSolstice;

	PROCEDURE TestKalugaEquinox*;
	BEGIN	(* xls 397.211 762.430 1127.649; API 06:37:02 18:47:50 *)
		Check(2026, 3, 20, 397.211, 762.430, 1127.649, "xls 20.03");
		Check(2026, 3, 20, Hm(6, 37, 2), 762.430, Hm(18, 47, 50), "API 20.03")
	END TestKalugaEquinox;

	PROCEDURE TestKaluga2Dec2026*;
	BEGIN	(* xls 514.765 744.320 973.876; API 08:34:36 16:14:01 *)
		Check(2026, 12, 2, 514.765, 744.320, 973.876, "xls 02.12");
		Check(2026, 12, 2, Hm(8, 34, 36), 744.320, Hm(16, 14, 1), "API 02.12")
	END TestKaluga2Dec2026;

	PROCEDURE Pos (lt, ln, t, az, el: REAL; IN tag: ARRAY OF CHAR);
		VAR a, e: REAL;
	BEGIN
		Sun.Position(lt, ln, t, a, e);
		UnitAssert.EqualReal(az, a, 0.3, tag + ": азимут");
		UnitAssert.EqualReal(el, e, 0.3, tag + ": высота")
	END Pos;

	PROCEDURE TestNoonPosition*;
		VAR n, r, s: REAL; k, day: INTEGER;
	BEGIN	(* в полдень азимут 180, высота = 90 - широта + склонение: 2 декабря 13,51, 21 июня 58,93 *)
		day := Sun.DaysFromCivil(2026, 12, 2);
		Sun.Times(lat, lon, day, tz, r, n, s, k);
		Pos(lat, lon, day + (n - tz) / 1440, 180, 13.512, "02.12 полдень");
		day := Sun.DaysFromCivil(2026, 6, 21);
		Sun.Times(lat, lon, day, tz, r, n, s, k);
		Pos(lat, lon, day + (n - tz) / 1440, 180, 58.928, "21.06 полдень")
	END TestNoonPosition;

	PROCEDURE TestPosition*;
	BEGIN	(* sun_ref.py: Калуга 06:00 UTC и 17:00 UTC; Сидней; Северная Америка *)
		Pos(54.51, 36.26, 20789.25, 133.790, 1.943, "Калуга утро");
		Pos(54.51, 36.26, 20625 + 17 / 24, 300.045, 7.745, "Калуга вечер");
		Pos(-33.87, 151.21, 20789 + 1 / 24, 42.149, 74.568, "Сидней");
		Pos(40.0, -100.0, 20532 + 20 / 24, 207.089, 46.790, "США")
	END TestPosition;

	PROCEDURE TestPolar*;
		VAR r, n, s: REAL; k: INTEGER;
	BEGIN
		Sun.Times(78.0, 15.0, Sun.DaysFromCivil(2026, 6, 21), 120, r, n, s, k);
		UnitAssert.EqualInt(Sun.polarDay, k, "Шпицберген, июнь");
		Sun.Times(78.0, 15.0, Sun.DaysFromCivil(2026, 12, 21), 60, r, n, s, k);
		UnitAssert.EqualInt(Sun.polarNight, k, "Шпицберген, декабрь");
		Sun.Times(-80.0, 0.0, Sun.DaysFromCivil(2026, 12, 21), 0, r, n, s, k);
		UnitAssert.EqualInt(Sun.polarDay, k, "юг, декабрь");
		Sun.Times(54.51, 36.26, Sun.DaysFromCivil(2026, 6, 21), 180, r, n, s, k);
		UnitAssert.EqualInt(Sun.normal, k, "Калуга")
	END TestPolar;

	PROCEDURE TestRefraction*;
	BEGIN
		UnitAssert.EqualReal(0.0, Sun.Refraction(90), 0.0001, "зенит");
		UnitAssert.EqualReal(0.4819, Sun.Refraction(0), 0.001, "горизонт: 1735 угловых секунд");
		UnitAssert.EqualReal(0.0161, Sun.Refraction(45), 0.001, "45 градусов: около 1 угловой минуты")
	END TestRefraction;

	PROCEDURE TestZones*;
		VAR off: INTEGER; approx: BOOLEAN; name: ARRAY 32 OF CHAR;
	BEGIN
		Sun.DefaultZones;
		Sun.Zone(54.51, 36.26, 20789, off, approx, name);
		UnitAssert.EqualInt(180, off, "Калуга зимой"); UnitAssert.True(~approx, "Калуга: точно");
		UnitAssert.EqualStr("Europe/Moscow", name, "имя пояса");
		Sun.Zone(54.51, 36.26, 20625, off, approx, name);
		UnitAssert.EqualInt(180, off, "Калуга летом: без летнего времени");
		Sun.Zone(54.51, 36.26, Sun.DaysFromCivil(2014, 6, 1), off, approx, name);
		UnitAssert.True(approx, "до 26.10.2014 запись не действует");
		Sun.Zone(52.52, 13.40, 20625, off, approx, name);	(* Берлин вне таблицы: round(13,4 / 15) = 1 *)
		UnitAssert.EqualInt(60, off, "Берлин: оценка"); UnitAssert.True(approx, "Берлин: приблизительно");
		UnitAssert.EqualStr("", name, "вне таблицы имени нет");
		Sun.Zone(-33.87, 151.21, 20625, off, approx, name);
		UnitAssert.EqualInt(600, off, "Сидней: оценка"); UnitAssert.True(approx, "Сидней: приблизительно");
		Sun.Zone(40.0, -100.0, 20625, off, approx, name);
		UnitAssert.EqualInt(-420, off, "США: оценка")
	END TestZones;

	PROCEDURE TestZoneRules*;
		VAR off: INTEGER; approx, ok: BOOLEAN; name: ARRAY 32 OF CHAR;
	BEGIN	(* расширение таблицы записью с правилом EU: Берлин CET/CEST *)
		Sun.DefaultZones;
		Sun.AddZone(47.0, 55.0, 6.0, 15.0, 60, Sun.euDst, Sun.always, "Europe/Berlin", ok);
		UnitAssert.True(ok, "запись добавлена");
		Sun.Zone(52.52, 13.40, Sun.DaysFromCivil(2026, 1, 15), off, approx, name);
		UnitAssert.EqualInt(60, off, "Берлин, январь");
		Sun.Zone(52.52, 13.40, Sun.DaysFromCivil(2026, 7, 15), off, approx, name);
		UnitAssert.EqualInt(120, off, "Берлин, июль"); UnitAssert.True(~approx, "Берлин: по таблице");
		(* 2026: последнее воскресенье марта — 29-е, октября — 25-е; переход в 01:00 UTC *)
		Sun.Zone(52.52, 13.40, Sun.DaysFromCivil(2026, 3, 29) + 0.5 / 24, off, approx, name);
		UnitAssert.EqualInt(60, off, "29.03 00:30 UTC");
		Sun.Zone(52.52, 13.40, Sun.DaysFromCivil(2026, 3, 29) + 1.5 / 24, off, approx, name);
		UnitAssert.EqualInt(120, off, "29.03 01:30 UTC");
		Sun.Zone(52.52, 13.40, Sun.DaysFromCivil(2026, 10, 25) + 1.5 / 24, off, approx, name);
		UnitAssert.EqualInt(60, off, "25.10 01:30 UTC");
		Sun.DefaultZones
	END TestZoneRules;

END Obx_devSun.
