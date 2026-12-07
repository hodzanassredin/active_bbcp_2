MODULE Obx_devCityMap;
(** Тесты режима «карта» ObxCity и модуля ObxCityMap: настоящая карта OpenStreetMap
	(Obx/Rsrc/City/kaluga.cmap, © OpenStreetMap contributors, ODbL), вырезанный из центра
	кусок. SYSTEM — только чтобы прочитать переменные среды CITY_MUT (номер порчи
	ObxCity.mutations на весь прогон), VGRAIN_MUT и CITY_MAP (путь к файлу карты вместо
	Obx/Rsrc/City/kaluga.cmap).

	Инвариант: жителей столько же каждый час; S + E + I + R равно числу жителей (по счётчикам
	районов и по самим жителям); присутствующих по местам столько же, сколько жителей; за единицей
	закреплено не больше 24 жителей. Эталон: простой последовательный счёт той же модели
	(Obx_devCity.RefInit, RefHour) — те же состояния жителей и те же ряды S, E, I, R по часам,
	число в число. R0 модели: расчётный по распорядку (ObxCity.r0Model) и измеренный — одни
	начальные больные по всему городу, заражённые ими не заразны (порча mutNoOnward):
	заражений на одного больного. *)

	IMPORT SYSTEM, Kernel, Services, Dialog, Strings, Console, Os, VG := ActorVGrain, UnitAssert, City := ObxCity, Map := ObxCityMap, Obx_devCity;

	CONST
		half = 1100;	(* половина стороны куска карты, метров *)
		goldHash = -113859408580;	(* ObxCity: кусок карты, зерно 7, 40 суток (Golden); меняется вместе с файлом карты *)

	TYPE
		Ints = POINTER TO ARRAY OF INTEGER;

	VAR
		mapPath: ARRAY 512 OF CHAR;

	PROCEDURE EnvStr (IN name: ARRAY OF SHORTCHAR; OUT val: ARRAY OF CHAR);
	BEGIN
		Os.hook.EnvStr(name, val)
	END EnvStr;

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR s: ARRAY 16 OF CHAR; n, i: INTEGER; nm: ARRAY 16 OF SHORTCHAR;
	BEGIN
		nm := name$; EnvStr(nm, s);
		n := 0; i := 0;
		WHILE (s[i] >= "0") & (s[i] <= "9") DO n := n * 10 + ORD(s[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Setup*;
	BEGIN
		City.mutations := EnvMut("CITY_MUT"); VG.mutations := EnvMut("VGRAIN_MUT");
		EnvStr("CITY_MAP", mapPath);
		IF mapPath = "" THEN mapPath := Map.defPath END
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		City.mutations := {}; VG.mutations := {}; City.Close({})
	END Teardown;

	PROCEDURE Window;
	(* Кусок карты: квадрат 2 * half метров вокруг центра тяжести жилых зданий. *)
		VAR i, cx, cy, x0, y0: INTEGER; sx, sy, sw: LONGINT;
	BEGIN
		sx := 0; sy := 0; sw := 0;
		FOR i := 0 TO Map.nb - 1 DO
			IF Map.bkind[i] = Map.kRes THEN
				sx := sx + LONG(Map.bx[i]) * Map.bcap[i]; sy := sy + LONG(Map.by[i]) * Map.bcap[i]; sw := sw + Map.bcap[i]
			END
		END;
		cx := SHORT(sx DIV sw); cy := SHORT(sy DIV sw);
		x0 := MAX(0, cx - half); y0 := MAX(0, cy - half);
		Map.Crop(x0, y0, x0 + 2 * half, y0 + 2 * half)
	END Window;

	PROCEDURE Prepare (sd, gravA, cases, seedAt: INTEGER);
	(* Загрузить карту, вырезать кусок и построить город (без мира акторов). *)
		VAR res: INTEGER;
	BEGIN
		Map.Load(mapPath, res); UnitAssert.EqualInt(Map.ok, res, "карта загружена: " + mapPath);
		Window;
		Map.Build(sd, Map.defGrid, Map.defCell, Map.defWorkShare, Map.defSchoolShare, gravA, cases, seedAt, res);
		UnitAssert.EqualInt(Map.ok, res, "в куске карты есть жилые здания, работы, школы и магазины")
	END Prepare;

	PROCEDURE Make (sd, cases, seedAt, idle, days: INTEGER);
		VAR res: INTEGER;
	BEGIN
		Prepare(sd, Map.defGravA, cases, seedAt);
		City.InitMap(sd, idle, days, City.defR0, City.defHome, City.defWork, City.defSchool, res);
		UnitAssert.EqualInt(0, res, "мир создан")
	END Make;

	PROCEDURE Hash (): LONGINT;
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		City.Audit(total, by, h, atPl, badPl);
		RETURN h
	END Hash;

	(* --- устройство ---------------------------------------------------------------- *)

	PROCEDURE TestMapStructure*;
	(* каждому — свой дом; работающему — работа, школьнику — школа, всем — магазин; за единицей не больше
	   24 закреплённых (дом — не больше 5); районы сходятся *)
		VAR who, u, bad, k, sum, maxFill, nwork, npupil: INTEGER; fill: Ints;
	BEGIN
		Prepare(7, Map.defGravA, 20, -2);
		UnitAssert.True(Map.pop > 3000, "в куске карты тысячи жителей");
		NEW(fill, Map.nu); bad := 0; nwork := 0; npupil := 0;
		FOR who := 0 TO Map.pop - 1 DO
			IF (Map.homeU[who] < 0) OR (Map.ukind[Map.homeU[who]] # Map.kRes) THEN INC(bad) END;
			IF Map.shopU[who] < 0 THEN INC(bad) ELSIF Map.ukind[Map.shopU[who]] # Map.kShop THEN INC(bad) END;
			IF Map.pcls[who] = 0 THEN
				INC(nwork);
				IF (Map.workU[who] < 0) OR (Map.ukind[Map.workU[who]] # Map.kWork) THEN INC(bad) END;
				IF Map.schoolU[who] >= 0 THEN INC(bad) END
			ELSIF Map.pcls[who] = 1 THEN
				INC(npupil);
				IF (Map.schoolU[who] < 0) OR (Map.ukind[Map.schoolU[who]] # Map.kSchool) THEN INC(bad) END;
				IF Map.workU[who] >= 0 THEN INC(bad) END
			ELSIF (Map.workU[who] >= 0) OR (Map.schoolU[who] >= 0) THEN INC(bad)
			END;
			INC(fill[Map.homeU[who]]);
			IF Map.workU[who] >= 0 THEN INC(fill[Map.workU[who]]) END;
			IF Map.schoolU[who] >= 0 THEN INC(fill[Map.schoolU[who]]) END;
			INC(fill[Map.shopU[who]])
		END;
		UnitAssert.EqualInt(0, bad, "у каждого жителя места нужных видов");
		maxFill := 0; sum := 0;
		FOR u := 0 TO Map.nu - 1 DO
			IF Map.ukind[u] = Map.kRes THEN
				IF fill[u] > 5 THEN INC(bad) END
			ELSIF fill[u] > Map.unitCap THEN INC(bad)
			END;
			IF fill[u] > maxFill THEN maxFill := fill[u] END;
			INC(sum, fill[u])
		END;
		UnitAssert.EqualInt(0, bad, "в доме не больше 5, в остальных единицах не больше 24 закреплённых");
		UnitAssert.EqualInt(Map.pop * 2 + nwork + npupil, sum, "закреплений: дом и магазин у всех, работа и школа у своих");
		sum := 0;
		FOR k := 0 TO Map.nd - 1 DO INC(sum, Map.distPop[k]) END;
		UnitAssert.EqualInt(Map.pop, sum, "жители по районам сходятся");
		UnitAssert.True((nwork * 100 DIV Map.pop >= 38) & (nwork * 100 DIV Map.pop <= 48), "работающих около 43 %");
		UnitAssert.True((npupil * 100 DIV Map.pop >= 14) & (npupil * 100 DIV Map.pop <= 22), "учащихся около 18 %")
	END TestMapStructure;

	PROCEDURE TestMapGravity*;
	(* чем больше показатель a, тем ближе работа и магазин; среднее расстояние до работы — километры *)
		VAR w2, w4, s2, s4, h2: INTEGER;
	BEGIN
		Prepare(7, 2, 20, -2); w2 := Map.meanDist[Map.kWork]; s2 := Map.meanDist[Map.kShop]; h2 := Map.meanDist[Map.kSchool];
		Prepare(7, 4, 20, -2); w4 := Map.meanDist[Map.kWork]; s4 := Map.meanDist[Map.kShop];
		UnitAssert.True(w4 < w2, "a = 2 даёт работу ближе, чем a = 1");
		UnitAssert.True(s4 < s2, "и магазин ближе");
		UnitAssert.True((w2 > 200) & (w2 < 3000), "работа в пределах куска карты");
		UnitAssert.True(h2 > 100, "школа не в том же доме")
	END TestMapGravity;

	PROCEDURE TestMapCalibration*;
	(* бета подобраны: расчётный R0 в тысячных — заданный (1500) в пределах 2 %, в диапазоне гриппа 1,2–1,8;
	   доли вида места в R0 — заданные *)
		VAR k: INTEGER;
	BEGIN
		Make(7, 20, -1, 0, 10);
		UnitAssert.True((City.r0Model >= 1470) & (City.r0Model <= 1530), "расчётный R0 около 1,5");
		FOR k := 0 TO 3 DO UnitAssert.True(City.beta[k] > 0, "бета положительна") END;
		UnitAssert.True(ABS(City.contactShare[0] - City.defHome) < 20, "доля дома");
		UnitAssert.True(ABS(City.contactShare[1] - City.defWork) < 20, "доля работы");
		UnitAssert.True(ABS(City.contactShare[2] - City.defSchool) < 20, "доля школы");
		UnitAssert.True(ABS(City.contactShare[3] - (1000 - City.defHome - City.defWork - City.defSchool)) < 20, "доля магазина")
	END TestMapCalibration;

	(* --- инварианты и эталон ----------------------------------------------------------- *)

	PROCEDURE TestMapPopulationConstant*;
		VAR t, n, total, atPl, badPl, s, e, i, r, bad: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		Make(7, 30, -2, 0, 10); bad := 0;
		FOR t := 0 TO 72 DO
			n := City.Run(t);
			City.Counts(s, e, i, r);
			IF s + e + i + r # City.pop THEN INC(bad) END;
			City.Audit(total, by, h, atPl, badPl);
			IF (total # City.pop) OR (by[0] + by[1] + by[2] + by[3] # City.pop) OR (atPl # City.pop) OR (badPl # 0) THEN INC(bad) END;
			IF (by[0] # s) OR (by[1] # e) OR (by[2] # i) OR (by[3] # r) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "каждый час жителей столько же, состояния и места сходятся");
		UnitAssert.EqualInt(0, SHORT(City.stray), "письма Leave и Change всегда находят жителя в месте");
		UnitAssert.EqualInt(0, SHORT(City.refused), "отказов Tell нет")
	END TestMapPopulationConstant;

	PROCEDURE ResCap (): INTEGER;
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO Map.nb - 1 DO IF Map.bkind[i] = Map.kRes THEN INC(n, Map.bcap[i]) END END;
		RETURN n
	END ResCap;

	PROCEDURE TestMapScaleMultipliesPopulation*;
	(* ScaleCap (ADR 0138): вместимость каждого здания в pct процентов — жителей в городе втрое больше (с точностью до округления
		по зданию), весь город Калуги вдвое — больше 325 тыс. жителей. *)
		VAR res, p1, p3, full: INTEGER;
	BEGIN
		Prepare(7, Map.defGravA, 30, -2); p1 := Map.pop;
		Map.Load(mapPath, res); UnitAssert.EqualInt(Map.ok, res, "карта загружена");
		Window; Map.ScaleCap(300);
		Map.Build(7, Map.defGrid, Map.defCell, Map.defWorkShare, Map.defSchoolShare, Map.defGravA, 30, -2, res);
		UnitAssert.EqualInt(Map.ok, res, "город построен"); p3 := Map.pop;
		UnitAssert.True((p3 <= 3 * p1) & (p3 > 3 * p1 - Map.nb), "жителей втрое больше");
		Map.Load(mapPath, res); full := ResCap(); Map.ScaleCap(200);
		UnitAssert.True(full > 300000, "в карте Калуги больше 300 тыс. мест жилья");
		UnitAssert.True(ResCap() > 2 * full - Map.nb, "весь город вдвое");
		UnitAssert.True(ResCap() > 325000, "жителей больше 325 тыс.")
	END TestMapScaleMultipliesPopulation;

	PROCEDURE TestMapSameSeedSameHash*;
		VAR h1, a: LONGINT; k: INTEGER;
	BEGIN
		Make(7, 30, -2, 0, 20); k := City.Run(24 * 6); h1 := Hash();
		Make(7, 30, -2, 0, 20); k := City.Run(24 * 6); a := Hash();
		UnitAssert.True(a = h1, "два прогона с одним зерном — один хеш");
		Make(8, 30, -2, 0, 20); k := City.Run(24 * 6); a := Hash();
		UnitAssert.True(a # h1, "другое зерно — другой хеш");
		Make(7, 30, -2, 0, 20); k := City.Run(37); k := City.Run(24 * 6); a := Hash();
		UnitAssert.True(a = h1, "часы, разбитые на два Run, дают тот же итог")
	END TestMapSameSeedSameHash;

	PROCEDURE SameAsReference (hours: INTEGER);
		VAR i, t, n, bad, badSer, st, since, loc, day, leg: INTEGER;
	BEGIN
		n := City.Run(hours);
		Obx_devCity.RefInit;
		FOR t := 0 TO hours DO Obx_devCity.RefHour(t) END;
		badSer := 0;
		FOR t := 0 TO hours DO
			IF (City.serS[t] # Obx_devCity.rS[t]) OR (City.serE[t] # Obx_devCity.rE[t])
					OR (City.serI[t] # Obx_devCity.rI[t]) OR (City.serR[t] # Obx_devCity.rR[t]) THEN INC(badSer) END
		END;
		UnitAssert.EqualInt(0, badSer, "ряды S, E, I, R по часам — как в последовательном счёте");
		bad := 0;
		FOR i := 0 TO City.pop - 1 DO
			IF City.Peek(i, st, since, loc, day, leg) THEN
				IF (st # Obx_devCity.rst[i]) OR (since # Obx_devCity.rsince[i]) OR (loc # Obx_devCity.rloc[i])
						OR (day # Obx_devCity.rday[i]) OR (leg # Obx_devCity.rleg[i]) THEN INC(bad) END
			ELSE INC(bad)
			END
		END;
		UnitAssert.EqualInt(0, bad, "каждый житель — в том же состоянии, на том же месте и ноге, что в последовательном счёте")
	END SameAsReference;

	PROCEDURE TestMapMatchesSequential*;
	(* места, письма, напоминания и гравитационные привязки не меняют итог против простого последовательного счёта *)
	BEGIN
		Make(7, 60, -2, 0, 20);
		SameAsReference(24 * 14);
		UnitAssert.True(City.infections > 100, "за две недели эпидемия идёт")
	END TestMapMatchesSequential;

	PROCEDURE TestMapPassivationKeepsResult*;
		VAR h0, h1: LONGINT; k: INTEGER;
	BEGIN
		Make(7, 40, -2, 0, 20); k := City.Run(24 * 8); h0 := Hash();
		Make(7, 40, -2, 1, 20); k := City.Run(24 * 8);
		UnitAssert.True(City.persons.passivations > 100, "жителей выгружали");
		h1 := Hash();
		UnitAssert.True(h1 = h0, "хеш жителей тот же: выгрузка на каждом часу итог не меняет")
	END TestMapPassivationKeepsResult;

	(* --- грипп ------------------------------------------------------------------------ *)

	PROCEDURE TestMapR0Measured*;
	(* измеренный R0: начальные больные — каждый двадцать пятый по всему городу, заражённые ими не заразны
	   (mutNoOnward); заражений на одного больного — около 1,5 (диапазон сезонного гриппа 1,2–1,8) *)
		VAR k, seeds, i, r0: INTEGER;
	BEGIN
		Make(7, 1, -1, 0, 20);
		Map.Build(7, Map.defGrid, Map.defCell, Map.defWorkShare, Map.defSchoolShare, Map.defGravA, Map.pop DIV 25, -1, k);
		City.InitMap(7, 0, 20, City.defR0, City.defHome, City.defWork, City.defSchool, k);
		City.mutations := {City.mutNoOnward};
		seeds := 0; FOR i := 0 TO City.pop - 1 DO IF City.IsCase(i) THEN INC(seeds) END END;
		k := City.Run(24 * 9);
		r0 := SHORT(City.infections * 1000 DIV seeds);
		UnitAssert.True((r0 >= 1300) & (r0 <= 1700), "заражений на одного больного 1,3–1,7")
	END TestMapR0Measured;

	PROCEDURE TestMapEpidemicWave*;
	(* кривая SEIR: заразных сначала мало, потом пик, потом спад; большая доля переболела; переболевших
	   становится только больше *)
		VAR n, t, peak, peakAt, s, e, i, r, downs: INTEGER;
	BEGIN
		Make(7, 60, -2, 2, 160); n := City.Run(24 * 160 - 1);
		peak := 0; peakAt := 0;
		FOR t := 0 TO 24 * 160 - 1 DO IF City.serI[t] > peak THEN peak := City.serI[t]; peakAt := t END END;
		City.Counts(s, e, i, r);
		UnitAssert.EqualInt(City.pop, s + e + i + r, "жителей столько же");
		UnitAssert.True(peak * 100 DIV City.pop >= 3, "пик заразных не меньше 3 % жителей");
		UnitAssert.True(City.serI[24] * 3 < peak, "в начале заразных заметно меньше пика");
		UnitAssert.True(peakAt DIV 24 > 15, "пик не в первые две недели");
		UnitAssert.True(i * 50 < City.pop, "к концу заразных почти нет");
		UnitAssert.True(r * 100 DIV City.pop >= 40, "заметная доля переболела");
		downs := 0;
		FOR t := 0 TO 24 * 160 - 2 DO IF City.serR[t + 1] < City.serR[t] THEN INC(downs) END END;
		UnitAssert.EqualInt(0, downs, "переболевших становится только больше")
	END TestMapEpidemicWave;

	PROCEDURE TestMapScheduleFollowed*;
	(* к 9 часам первого дня (понедельник) каждый, кому в 8 часов идти на работу или в школу, там, остальные дома *)
		VAR i, n, bad, st, since, loc, day, leg, h, k, want, moved: INTEGER;
	BEGIN
		Make(7, 20, -2, 0, 5); n := City.Run(9);
		bad := 0; moved := 0;
		FOR i := 0 TO City.pop - 1 DO
			IF City.Leg(City.Class(i), i, 0, 0, h, k) & (h = 8) THEN want := City.PlaceCode(i, k); INC(moved)
			ELSE want := City.PlaceCode(i, City.kHome) END;
			IF ~City.Peek(i, st, since, loc, day, leg) OR (loc # want) THEN INC(bad) END
		END;
		UnitAssert.True(moved > 1000, "в понедельник многие идут на работу и в школу");
		UnitAssert.EqualInt(0, bad, "после восьми часов утра жители — на работе и в школе, остальные дома")
	END TestMapScheduleFollowed;

	PROCEDURE TestMapClosingChangesSchedule*;
		VAR n: INTEGER; open: LONGINT;
	BEGIN
		Make(7, 20, -2, 0, 10); n := City.Run(24 * 7);
		open := City.arrivals[City.kSchool];
		UnitAssert.True(open > 100, "в открытом городе в школы приходят");
		Make(7, 20, -2, 0, 10); City.Close({City.kSchool}); n := City.Run(24 * 7);
		UnitAssert.EqualInt(0, SHORT(City.arrivals[City.kSchool]), "школы закрыты: в школы не приходит никто");
		UnitAssert.True(City.arrivals[City.kWork] > 100, "работы открыты")
	END TestMapClosingChangesSchedule;

	PROCEDURE TestMapGoldenHash*;
	(* хеш жителей через 40 суток куска карты одинаков на i386 и amd64 (целая арифметика) *)
		VAR n: INTEGER; h: LONGINT;
	BEGIN
		Make(7, 40, -2, 0, 60); n := City.Run(24 * 40); h := Hash();
		UnitAssert.True(h = goldHash, "хеш после 40 суток")
	END TestMapGoldenHash;

	PROCEDURE Golden*;
	(** Печатает хеш для TestMapGoldenHash. *)
		VAR n: INTEGER; h: LONGINT; d: ARRAY 32 OF CHAR;
	BEGIN
		Setup;
		Make(7, 40, -2, 0, 60); n := City.Run(24 * 40); h := Hash();
		Strings.IntToString(h, d); Console.WriteStr("golden "); Console.WriteStr(d);
		Strings.IntToString(City.pop, d); Console.WriteStr(" pop "); Console.WriteStr(d); Console.WriteLn
	END Golden;

	(* --- замер и отчёт ------------------------------------------------------------------ *)

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res); IF res # 0 THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Put (IN name: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Console.WriteStr(" "); Console.WriteStr(name); Console.WriteStr("="); Console.WriteStr(d)
	END Put;

	PROCEDURE MapArg (OUT path: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar("MAP", path, res);
		IF (res # 0) OR (path = "") THEN path := Map.defPath END
	END MapArg;

	PROCEDURE Bench*;
	(** Замер на одной нити, весь город по файлу карты: --MAP файл (по умолчанию Калуга), --SEED зерно,
		--CASES заразных в начале (по умолчанию 1/400 жителей), --AT район вспышки (-2 самый населённый,
		-1 по всему городу), --IDLE часов покоя до выгрузки (0 — не выгружать), --WARM суток разгона,
		--DAYS замеряемых суток. Одна строка CITYMAP ... *)
		VAR path: ARRAY 512 OF CHAR; sd, cases, at, idle, warm, days, res, n, s, e, i, r: INTEGER; t0, ms, a0, a1, d0, s0, ph, ts: LONGINT;
	BEGIN
		MapArg(path);
		sd := GetInt("SEED", 2); at := GetInt("AT", -2); idle := GetInt("IDLE", 0); warm := GetInt("WARM", 5); days := GetInt("DAYS", 5);
		ts := Services.Ticks();
		Map.Load(path, res); ASSERT(res = Map.ok, 100);
		cases := GetInt("CASES", -25);	(* меньше 0 — на 10 000 жителей: -25 — 1/400 *)
		Map.Build(sd, Map.defGrid, Map.defCell, Map.defWorkShare, Map.defSchoolShare, Map.defGravA, cases, at, res); ASSERT(res = Map.ok, 101);
		City.InitMap(sd, idle, warm + days + 1, City.defR0, City.defHome, City.defWork, City.defSchool, res); ASSERT(res = 0, 102);
		ts := Services.Ticks() - ts;
		n := City.Run(warm * 24 - 1);
		d0 := City.delivered; s0 := City.sent;
		a0 := Kernel.AllocCount(); t0 := Services.Ticks();
		n := City.Run((warm + days) * 24 - 1);
		ms := Services.Ticks() - t0; a1 := Kernel.AllocCount() - a0;
		IF ms < 1 THEN ms := 1 END;
		City.Counts(s, e, i, r);
		ph := LONG(City.pop) * days * 24;
		Console.WriteStr("CITYMAP");
		Put("residents", City.pop); Put("buildings", Map.nb); Put("places", City.nplaces); Put("districts", City.nd);
		Put("build_ms", ts); Put("days", days); Put("ms", ms);
		Put("resident_hours_per_s", ph * 1000 DIV ms);
		Put("letters_per_s", (City.sent - s0) * 1000 DIV ms);
		Put("delivered_per_s", (City.delivered - d0) * 1000 DIV ms);
		Put("allocs", a1); Put("infected_now", e + i); Put("recovered", r);
		Put("active", City.persons.active); Put("passivated", City.persons.passivations); Put("loaded", City.persons.loads);
		Put("refused", City.refused); Put("compactions", City.compactions);
		Console.WriteLn
	END Bench;

	PROCEDURE Report*;
	(** Устройство города по файлу карты, калибровка бета и измеренный R0 (одни начальные больные по всему городу,
		заражённые не заразны, порча mutNoOnward): --MAP файл, --SEED зерно, --SEEDS начальных больных (по умолчанию
		1/50 жителей), --HOURS часов счёта (по умолчанию 216). Печатает строки CITYMAP-INFO. *)
		VAR path: ARRAY 512 OF CHAR; sd, seeds, hours, res, n, i: INTEGER;
	BEGIN
		MapArg(path); sd := GetInt("SEED", 2); hours := GetInt("HOURS", 216);
		Map.Load(path, res); ASSERT(res = Map.ok, 100);
		seeds := GetInt("SEEDS", -200);	(* меньше 0 — на 10 000 жителей: -200 — 1/50 *)
		Map.Build(sd, Map.defGrid, Map.defCell, Map.defWorkShare, Map.defSchoolShare, Map.defGravA, seeds, -1, res); ASSERT(res = Map.ok, 101);
		Console.WriteStr("CITYMAP-INFO");
		Put("buildings", Map.nb); Put("residents", Map.pop); Put("districts", Map.nd); Put("places", Map.nu);
		Put("households", Map.kindUnits[Map.kRes]); Put("work_units", Map.kindUnits[Map.kWork]);
		Put("school_units", Map.kindUnits[Map.kSchool]); Put("shop_units", Map.kindUnits[Map.kShop]);
		Put("mean_m_work", Map.meanDist[Map.kWork]); Put("mean_m_school", Map.meanDist[Map.kSchool]); Put("mean_m_shop", Map.meanDist[Map.kShop]);
		Console.WriteLn;
		City.InitMap(sd, 0, 20, City.defR0, City.defHome, City.defWork, City.defSchool, res); ASSERT(res = 0, 102);
		Console.WriteStr("CITYMAP-INFO");
		Put("r0_target_milli", City.defR0); Put("r0_model_milli", City.r0Model);
		Console.WriteLn;
		Console.WriteStr("CITYMAP-INFO");
		Put("beta_home", City.beta[0]); Put("beta_work", City.beta[1]); Put("beta_school", City.beta[2]); Put("beta_shop", City.beta[3]);
		Put("share_home", City.contactShare[0]); Put("share_work", City.contactShare[1]);
		Put("share_school", City.contactShare[2]); Put("share_shop", City.contactShare[3]);
		Console.WriteLn;
		City.mutations := {City.mutNoOnward};
		seeds := 0; FOR i := 0 TO City.pop - 1 DO IF City.IsCase(i) THEN INC(seeds) END END;
		n := City.Run(hours);
		Console.WriteStr("CITYMAP-INFO");
		Put("seeds", seeds); Put("infections", City.infections); Put("hours", hours);
		Put("r0_measured_milli", City.infections * 1000 DIV seeds);
		Console.WriteLn;
		City.mutations := {}
	END Report;

END Obx_devCityMap.
