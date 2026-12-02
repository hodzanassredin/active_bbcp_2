MODULE ObxSun;
(**
	Положение Солнца, восход, закат, полдень и часовой пояс по координатам. Модуль переносимый
	(Obx/Mod, оба ядра, std и active): только Math, целые и REAL, без ActorV и задач.

	Алгоритм — NOAA Solar Position (NOAA Global Monitoring Laboratory, https://gml.noaa.gov/grad/solcalc/calcdetails.html,
	таблица NOAA_Solar_Calculations_day.xls): юлианский век, уравнение центра, видимая долгота, наклон эклиптики,
	склонение и уравнение времени, часовой угол, зенит и азимут (General Solar Position Calculations,
	https://gml.noaa.gov/grad/solcalc/solareqns.PDF); восход и закат — при зените 90,833 градуса (радиус диска и средняя
	рефракция), расчёт повторяется на найденный момент события. Ряды Фурье по «дробному году» из того же документа не
	взяты: склонение у них около равноденствия врёт на 0,4 градуса (20.03.2026: -0,33 против +0,09), восход уходит
	на 4 минуты — замер в ADR 0074.
	Сверка — tools/sun_ref.py (те же формулы таблицы, переписанные на Python отдельно) и api.sunrise-sunset.org;
	расхождение на датах Калуги — не более 25 секунд, допуск теста — 2 минуты.

	Время — utcDays: число суток от 1970-01-01 00:00 UTC (дробная часть — время суток), как Unix-время / 86400.
	Углы — градусы; азимут — от севера по часовой стрелке; широта к северу и долгота к востоку положительны. **)

	IMPORT Math;

	CONST
		(** результат Times: kind **)
		normal* = 0; polarDay* = 1; polarNight* = 2;
		(** правило летнего времени записи пояса **)
		noDst* = 0;
		euDst* = 1;	(* последнее воскресенье марта 01:00 UTC — последнее воскресенье октября 01:00 UTC *)
		always* = -1000000;	(* since: запись действует с начала времён *)

		rad = 0.017453292519943295;
		deg = 57.29577951308232;
		zenithRise = 90.833;
		maxZones = 32;

	TYPE
		ZoneRec = RECORD
			latS, latN, lonW, lonE: REAL;	(* рамка *)
			std, rule, since: INTEGER;	(* смещение зимой, минут; правило; с какого utcDays (целое) *)
			name: ARRAY 32 OF CHAR
		END;

	VAR
		zones: ARRAY maxZones OF ZoneRec;
		nZones: INTEGER;

	(* --- календарь --- *)

	PROCEDURE DaysFromCivil* (y, m, d: INTEGER): INTEGER;
	(** число суток от 1970-01-01 до даты (григорианский календарь) **)
		VAR era, yoe, doy, doe: INTEGER;
	BEGIN
		IF m <= 2 THEN DEC(y) END;
		era := y DIV 400; yoe := y - era * 400;
		IF m > 2 THEN doy := (153 * (m - 3) + 2) DIV 5 + d - 1 ELSE doy := (153 * (m + 9) + 2) DIV 5 + d - 1 END;
		doe := yoe * 365 + yoe DIV 4 - yoe DIV 100 + doy;
		RETURN era * 146097 + doe - 719468
	END DaysFromCivil;

	PROCEDURE YearOf (days: INTEGER): INTEGER;
		VAR z, era, doe, yoe, doy, mp, y: INTEGER;
	BEGIN
		z := days + 719468; era := z DIV 146097; doe := z - era * 146097;
		yoe := (doe - doe DIV 1460 + doe DIV 36524 - doe DIV 146096) DIV 365;
		y := yoe + era * 400;
		doy := doe - (365 * yoe + yoe DIV 4 - yoe DIV 100);
		mp := (5 * doy + 2) DIV 153;
		IF mp >= 10 THEN INC(y) END;	(* январь и февраль — следующий календарный год *)
		RETURN y
	END YearOf;

	PROCEDURE LastSunday (y, m: INTEGER): INTEGER;
	(* число суток последнего воскресенья месяца m (1970-01-01 — четверг) *)
		VAR last: INTEGER;
	BEGIN
		IF m = 12 THEN last := DaysFromCivil(y + 1, 1, 1) - 1 ELSE last := DaysFromCivil(y, m + 1, 1) - 1 END;
		RETURN last - (last + 4) MOD 7
	END LastSunday;

	(* --- Солнце --- *)

	PROCEDURE Params (t: REAL; OUT decl, eqtime: REAL);
	(* склонение (градусы) и уравнение времени (минуты) на момент t — формулы NOAA (юлианский век): средняя долгота и
		аномалия Солнца, эксцентриситет орбиты, уравнение центра, видимая долгота, наклон эклиптики с поправкой *)
		VAR jc, l0, m, e, c, al, ob, y, sm, s2m, sl0, cl0, s2l0: REAL;
	BEGIN
		jc := (t + 2440587.5 - 2451545.0) / 36525;
		l0 := 280.46646 + jc * (36000.76983 + jc * 0.0003032);
		l0 := l0 - 360 * Math.Floor(l0 / 360);
		m := 357.52911 + jc * (35999.05029 - 0.0001537 * jc);
		e := 0.016708634 - jc * (0.000042037 + 0.0000001267 * jc);
		c := Math.Sin(m * rad) * (1.914602 - jc * (0.004817 + 0.000014 * jc))
			+ Math.Sin(2 * m * rad) * (0.019993 - 0.000101 * jc) + Math.Sin(3 * m * rad) * 0.000289;
		al := l0 + c - 0.00569 - 0.00478 * Math.Sin((125.04 - 1934.136 * jc) * rad);
		ob := 23 + (26 + (21.448 - jc * (46.815 + jc * (0.00059 - jc * 0.001813))) / 60) / 60
			+ 0.00256 * Math.Cos((125.04 - 1934.136 * jc) * rad);
		decl := Math.ArcSin(Math.Sin(ob * rad) * Math.Sin(al * rad)) * deg;
		y := Math.Tan(ob * rad / 2); y := y * y;
		sm := Math.Sin(m * rad); s2m := Math.Sin(2 * m * rad);
		sl0 := Math.Sin(l0 * rad); cl0 := Math.Cos(l0 * rad); s2l0 := Math.Sin(2 * l0 * rad);
		eqtime := 4 * deg * (y * s2l0 - 2 * e * sm + 4 * e * y * sm * Math.Cos(2 * l0 * rad)
			- 0.5 * y * y * Math.Sin(4 * l0 * rad) - 1.25 * e * e * s2m)
	END Params;

	PROCEDURE Clamp (x: REAL): REAL;
	BEGIN
		IF x > 1 THEN RETURN 1 ELSIF x < -1 THEN RETURN -1 ELSE RETURN x END
	END Clamp;

	PROCEDURE Position* (lat, lon, utcDays: REAL; OUT azimuth, elevation: REAL);
	(** азимут и геометрическая высота центра Солнца над горизонтом, градусы (без рефракции — см. Refraction) **)
		VAR decl, eq, minutes, ha, sl, cl, sd, cd, cz, zen, sz, a: REAL;
	BEGIN
		Params(utcDays, decl, eq);
		minutes := (utcDays - Math.Floor(utcDays)) * 1440;
		ha := (minutes + eq + 4 * lon) / 4 - 180;
		ha := ha - 360 * Math.Floor((ha + 180) / 360);	(* [-180, 180) *)
		sl := Math.Sin(lat * rad); cl := Math.Cos(lat * rad);
		sd := Math.Sin(decl * rad); cd := Math.Cos(decl * rad);
		cz := Clamp(sl * sd + cl * cd * Math.Cos(ha * rad));
		zen := Math.ArcCos(cz); sz := Math.Sin(zen);
		elevation := 90 - zen * deg;
		IF (sz < 1.0E-9) OR (cl < 1.0E-9) THEN
			azimuth := 180
		ELSE
			a := Math.ArcCos(Clamp((sl * cz - sd) / (cl * sz))) * deg;
			IF ha > 0 THEN azimuth := a + 180 ELSE azimuth := 180 - a END;
			IF azimuth >= 360 THEN azimuth := azimuth - 360 ELSIF azimuth < 0 THEN azimuth := azimuth + 360 END
		END
	END Position;

	PROCEDURE Refraction* (elevation: REAL): REAL;
	(** поправка на атмосферную рефракцию, градусы, к геометрической высоте (формулы NOAA; необязательна) **)
		VAR te, r: REAL;
	BEGIN
		IF elevation > 85 THEN RETURN 0 END;
		te := Math.Tan(elevation * rad);
		IF elevation > 5 THEN r := 58.1 / te - 0.07 / (te * te * te) + 0.000086 / (te * te * te * te * te)
		ELSIF elevation > -0.575 THEN
			r := 1735 + elevation * (-518.2 + elevation * (103.4 + elevation * (-12.79 + elevation * 0.711)))
		ELSE r := -20.772 / te
		END;
		RETURN r / 3600
	END Refraction;

	PROCEDURE HourAngle (lat, decl: REAL; OUT ha: REAL; OUT kind: INTEGER);
	(* часовой угол восхода, градусы; за полярным кругом — kind *)
		VAR c: REAL;
	BEGIN
		c := Math.Cos(zenithRise * rad) / (Math.Cos(lat * rad) * Math.Cos(decl * rad))
			- Math.Tan(lat * rad) * Math.Tan(decl * rad);
		kind := normal; ha := 0;
		IF c > 1 THEN kind := polarNight
		ELSIF c < -1 THEN kind := polarDay
		ELSE ha := Math.ArcCos(c) * deg
		END
	END HourAngle;

	PROCEDURE Times* (lat, lon: REAL; localDay, tzMin: INTEGER; OUT sunrise, noon, sunset: REAL; OUT kind: INTEGER);
	(** восход, солнечный полдень и закат местной даты localDay (DaysFromCivil) в поясе tzMin (минут от UTC);
		результат — минуты от местной полуночи. kind = normal; polarDay — Солнце не заходит, polarNight — не восходит
		(sunrise, sunset тогда = 0, полдень остаётся). **)
		VAR t, decl, eq, ha: REAL; k: INTEGER;
	BEGIN
		t := localDay + (720 - tzMin) / 1440;	(* местный полдень *)
		Params(t, decl, eq);
		noon := 720 - 4 * lon - eq + tzMin;
		Params(localDay + (noon - tzMin) / 1440, decl, eq);
		noon := 720 - 4 * lon - eq + tzMin;
		HourAngle(lat, decl, ha, kind);
		sunrise := 0; sunset := 0;
		IF kind # normal THEN RETURN END;
		sunrise := noon - 4 * ha; sunset := noon + 4 * ha;
		(* уточнение на момент события *)
		Params(localDay + (sunrise - tzMin) / 1440, decl, eq);
		HourAngle(lat, decl, ha, k);
		IF k = normal THEN sunrise := 720 - 4 * lon - eq + tzMin - 4 * ha END;
		Params(localDay + (sunset - tzMin) / 1440, decl, eq);
		HourAngle(lat, decl, ha, k);
		IF k = normal THEN sunset := 720 - 4 * lon - eq + tzMin + 4 * ha END
	END Times;

	(* --- часовой пояс --- *)

	PROCEDURE AddZone* (latS, latN, lonW, lonE: REAL; stdMin, rule, since: INTEGER; IN name: ARRAY OF CHAR; OUT ok: BOOLEAN);
	(** запись «рамка -> смещение, правило». Рамка: latS..latN, lonW..lonE (градусы), stdMin — смещение без летнего
		времени (минут), rule — noDst | euDst, since — с какого дня (utcDays, целое; always — без предела).
		Позже добавленная запись перекрывает раньше добавленные. ok = FALSE — таблица полна. **)
	BEGIN
		ok := nZones < maxZones;
		IF ok THEN
			zones[nZones].latS := latS; zones[nZones].latN := latN;
			zones[nZones].lonW := lonW; zones[nZones].lonE := lonE;
			zones[nZones].std := stdMin; zones[nZones].rule := rule; zones[nZones].since := since;
			zones[nZones].name := name$;
			INC(nZones)
		END
	END AddZone;

	PROCEDURE InDst (rule: INTEGER; t: REAL): BOOLEAN;
		VAR y: INTEGER; a, b: REAL;
	BEGIN
		IF rule = euDst THEN
			y := YearOf(SHORT(ENTIER(t)));
			a := LastSunday(y, 3) + 1 / 24; b := LastSunday(y, 10) + 1 / 24;
			RETURN (t >= a) & (t < b)
		END;
		RETURN FALSE
	END InDst;

	PROCEDURE Zone* (lat, lon, utcDays: REAL; OUT offsetMin: INTEGER; OUT approx: BOOLEAN; OUT name: ARRAY OF CHAR);
	(** смещение местного времени от UTC на момент utcDays, минут. Точка вне таблицы (или раньше since записи) —
		оценка по долготе, round(lon / 15) часов, approx = TRUE, name = "". **)
		VAR i: INTEGER;
	BEGIN
		i := nZones - 1;
		WHILE i >= 0 DO
			IF (lat >= zones[i].latS) & (lat <= zones[i].latN) & (lon >= zones[i].lonW) & (lon <= zones[i].lonE)
					& (utcDays >= zones[i].since) THEN
				offsetMin := zones[i].std;
				IF InDst(zones[i].rule, utcDays) THEN INC(offsetMin, 60) END;
				approx := FALSE; name := zones[i].name$;
				RETURN
			END;
			DEC(i)
		END;
		offsetMin := 60 * SHORT(ENTIER(lon / 15 + 0.5)); approx := TRUE; name := ""
	END Zone;

	PROCEDURE ClearZones*;
	(** опустошить таблицу (для проб и своих таблиц) **)
	BEGIN
		nZones := 0
	END ClearZones;

	PROCEDURE DefaultZones*;
	(** таблица по умолчанию: Центральный федеральный округ — Europe/Moscow, UTC+3 без летнего времени с 2014-10-26
		(tzdata 2026f, файл europe: «Zone Europe/Moscow ... 4:00 - MSK 2014 Oct 26 2:00s / 3:00 - MSK»;
		до этого — +4 с 2011-03-27 и летнее время, запись не действует и даёт оценку по долготе) **)
		VAR ok: BOOLEAN;
	BEGIN
		ClearZones;
		AddZone(49.5, 58.5, 30.5, 43.5, 180, noDst, DaysFromCivil(2014, 10, 26), "Europe/Moscow", ok)
	END DefaultZones;

BEGIN
	DefaultZones
END ObxSun.
