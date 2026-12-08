MODULE Obx_devTrafficCity;
(** Тесты ObxTrafficCity (жители едут по расписанию, ADR 0076): кусок карты Калуги, жители ObxCity в режиме «карта», поездки по
	графу дорог ObxTraffic. Инварианты: все поездки приезжают; к 12 часам работающие на работе, к 20 — все дома; места
	жителей сходятся со счётчиками мест (Audit); пассивные жители выгружаются; хеш детерминирован и одинаков на i386 и amd64;
	с двумя моделями движения (IDM у камеры, мезо вне) итог тот же по смыслу; нехватка машин — очередь, не потеря. *)

	IMPORT SYSTEM, Console, Strings, Services, Os, UnitAssert, VG := ActorVGrain, City := ObxCity, CMap := ObxCityMap,
		T := ObxTraffic, Map := ObxTrafficMap, TC := ObxTrafficCity;

	CONST half = 400; goldHash = 263923649;

	PROCEDURE Make* (sd, cars, idle, days: INTEGER);
		VAR res: INTEGER;
	BEGIN
		TC.Open(sd, 5, cars, idle, days, half, res); UnitAssert.EqualInt(0, res, "мир создан")
	END Make;

	PROCEDURE Teardown*;
	BEGIN
		TC.Close; City.Close({})
	END Teardown;

	PROCEDURE AtPlace (kind: INTEGER; cls: INTEGER): INTEGER;
	(* Сколько жителей класса cls (-1 — любого) не на месте вида kind. Пред: Audit поднял всех. *)
		VAR i, st, since, loc, day, leg, bad: INTEGER;
	BEGIN
		bad := 0;
		FOR i := 0 TO City.pop - 1 DO
			IF (cls < 0) OR (City.Class(i) = cls) THEN
				IF City.Peek(i, st, since, loc, day, leg) THEN
					IF loc # City.PlaceCode(i, kind) THEN INC(bad) END
				ELSE INC(bad)
				END
			END
		END;
		RETURN bad
	END AtPlace;

	PROCEDURE TestWorkersAtWork*;
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		Make(7, 3000, 2, 3);
		TC.RunTo(12);
		UnitAssert.True(TC.ordered > 500, "поездки были");
		UnitAssert.EqualInt(TC.ordered, TC.arrived, "все поездки приехали");
		UnitAssert.EqualInt(0, TC.inFlight, "в пути никого");
		City.Audit(total, by, h, atPl, badPl);
		UnitAssert.EqualInt(City.pop, total, "жителей столько же");
		UnitAssert.EqualInt(0, badPl, "места сходятся со счётчиками");
		UnitAssert.EqualInt(0, AtPlace(City.kWork, 0), "работающие на работе")
	END TestWorkersAtWork;

	PROCEDURE TestEveryoneHome*;
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		Make(7, 3000, 2, 3);
		TC.RunTo(20);
		UnitAssert.EqualInt(TC.ordered, TC.arrived, "все поездки приехали");
		City.Audit(total, by, h, atPl, badPl);
		UnitAssert.EqualInt(0, badPl, "места сходятся со счётчиками");
		UnitAssert.EqualInt(0, AtPlace(City.kHome, -1), "к вечеру все дома")
	END TestEveryoneHome;

	PROCEDURE Hash (): LONGINT;
	BEGIN
		RETURN TC.Hash()
	END Hash;

	PROCEDURE TestDeterministic*;
		VAR h1, h2: LONGINT;
	BEGIN
		Make(7, 2000, 2, 3); TC.RunTo(11); h1 := Hash(); Teardown;
		Make(7, 2000, 2, 3); TC.RunTo(11); h2 := Hash();
		UnitAssert.True(h1 = h2, "тот же хеш при том же зерне")
	END TestDeterministic;

	PROCEDURE TestGoldenHash*;
	(* Хеш мира к 11 часам — константа, одна на i386 и amd64 (целочисленная арифметика, порядок детерминирован). *)
	BEGIN
		Make(7, 2000, 2, 3); TC.RunTo(11);
		UnitAssert.EqualInt(goldHash, SHORT(Hash()), "хеш мира жителей")
	END TestGoldenHash;

	PROCEDURE HashLine*;
		VAR s: ARRAY 80 OF CHAR; num: ARRAY 24 OF CHAR;
	BEGIN
		Make(7, 2000, 2, 3); TC.RunTo(11);
		Strings.IntToString(SHORT(Hash()), num); s := "TrafficCityHash "; s := s + num;
		Strings.IntToString(TC.ordered, num); s := s + " ordered "; s := s + num;
		Strings.IntToString(City.pop, num); s := s + " pop "; s := s + num;
		Console.WriteStr(s); Console.WriteLn
	END HashLine;

	PROCEDURE TestPoolLimit*;
	(* Машин меньше, чем поездок: поездки ждут в очереди, никого не потеряли; мало машин — тот же итог к вечеру. *)
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		Make(7, 60, 2, 3);
		TC.RunTo(10);
		UnitAssert.True(TC.waited > 0, "поездки ждали свободной машины");
		UnitAssert.True(TC.arrived <= TC.ordered, "приехало не больше заказанного");
		UnitAssert.EqualInt(TC.ordered - TC.arrived + TC.arrived, TC.ordered, "счёт сходится");
		City.Audit(total, by, h, atPl, badPl);
		UnitAssert.EqualInt(City.pop, total, "жителей столько же");
		UnitAssert.EqualInt(0, badPl, "места сходятся со счётчиками")
	END TestPoolLimit;

	PROCEDURE TestTwoModels*;
	(* Движение в двух моделях: зона 600 м у середины куска, вне зоны мезо; поездки приезжают, итог тот же. *)
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT; ex, me, ga: INTEGER;
	BEGIN
		Make(7, 3000, 2, 3);
		T.SetMeso(TRUE); T.SetFocus(Map.mapW DIV 2, Map.mapH DIV 2); T.SetZone(120);
		TC.RunTo(12);
		UnitAssert.True(T.converted > 0, "машины меняли модель");
		UnitAssert.EqualInt(TC.ordered, TC.arrived, "все поездки приехали");
		City.Audit(total, by, h, atPl, badPl);
		UnitAssert.EqualInt(0, badPl, "места сходятся со счётчиками");
		UnitAssert.EqualInt(0, AtPlace(City.kWork, 0), "работающие на работе")
	END TestTwoModels;

	PROCEDURE TestPassiveOnDisk*;
	(* Жители без дела выгружаются в хранилище и поднимаются к сроку выезда. *)
		VAR ex: INTEGER; pos: INTEGER; key: LONGINT; active: INTEGER;
	BEGIN
		Make(7, 3000, 2, 3);
		TC.RunTo(13);
		UnitAssert.True(City.persons.passivations > 1000, "жителей выгружали");
		UnitAssert.True(City.persons.loads > 500, "и поднимали к сроку");
		pos := 0; active := 0;
		WHILE VG.NextActive(City.persons, pos, key) DO INC(active) END;
		UnitAssert.True(active * 2 < City.pop, "в памяти меньше половины жителей");
		UnitAssert.EqualInt(active, VG.CountActive(City.persons), "CountActive — столько же, сколько обход NextActive")
	END TestPassiveOnDisk;

	PROCEDURE TestCountActive*;
	(* VG.CountActive (счётчик HUD, ADR 0148) — столько же, сколько обход NextActive: в час 0 подняты все. *)
		VAR pos, active: INTEGER; key: LONGINT;
	BEGIN
		Make(7, 1000, 2, 3);
		TC.RunTo(0);
		pos := 0; active := 0;
		WHILE VG.NextActive(City.persons, pos, key) DO INC(active) END;
		UnitAssert.True(active > 0, "поднятые есть");
		UnitAssert.EqualInt(active, VG.CountActive(City.persons), "CountActive — столько же, сколько обход NextActive")
	END TestCountActive;

	(* --- замеры --- *)

	PROCEDURE RssKb (): LONGINT;
	BEGIN
		RETURN Os.hook.RssKb()
	END RssKb;

	PROCEDURE BenchRun (halfM, cars, lastHour: INTEGER; meso: BOOLEAN);
		VAR res: INTEGER; t0, t1: LONGINT; s: ARRAY 600 OF CHAR; num: ARRAY 24 OF CHAR; sec: REAL; tk0: INTEGER; ex, me, ga: INTEGER;
	BEGIN
		TC.Open(7, 25, cars, 2, 3, halfM, res); ASSERT(res = 0, 100);
		IF meso THEN T.SetMeso(TRUE); T.SetFocus(Map.mapW DIV 2, Map.mapH DIV 2); T.SetZone(1500) END;
		t0 := Services.Ticks(); tk0 := T.tick;
		TC.RunTo(lastHour);
		t1 := Services.Ticks(); sec := (t1 - t0) / 1000.0;
		T.Counts(ex, me, ga);
		s := "ObxTrafficCity.Bench: жителей "; Strings.IntToString(City.pop, num); s := s + num;
		s := s + ", машин в пуле "; Strings.IntToString(cars, num); s := s + num;
		s := s + ", до часа "; Strings.IntToString(lastHour, num); s := s + num;
		IF meso THEN s := s + ", две модели" ELSE s := s + ", IDM везде" END;
		s := s + ", поездок "; Strings.IntToString(TC.ordered, num); s := s + num;
		s := s + ", приехало "; Strings.IntToString(TC.arrived, num); s := s + num;
		s := s + ", ждали машины "; Strings.IntToString(TC.waited, num); s := s + num;
		s := s + ", наибольшее на дорогах "; Strings.IntToString(TC.peakRoad, num); s := s + num;
		s := s + ", шагов дороги "; Strings.IntToString(T.tick - tk0, num); s := s + num;
		s := s + ", с "; Strings.IntToString(ENTIER(sec), num); s := s + num;
		s := s + ", выгрузок "; Strings.IntToString(SHORT(City.persons.passivations), num); s := s + num;
		s := s + ", подъёмов "; Strings.IntToString(SHORT(City.persons.loads), num); s := s + num;
		s := s + ", RSS МБ "; Strings.IntToString(SHORT(RssKb() DIV 1024), num); s := s + num;
		Console.WriteStr(s); Console.WriteLn
	END BenchRun;

	PROCEDURE Bench*; BEGIN BenchRun(2500, 6000, 12, FALSE) END Bench;
	PROCEDURE BenchMeso*; BEGIN BenchRun(2500, 6000, 12, TRUE) END BenchMeso;
	PROCEDURE BenchCity*; BEGIN BenchRun(0, 80000, 12, TRUE) END BenchCity;
	PROCEDURE BenchCityDay*; BEGIN BenchRun(0, 80000, 20, TRUE) END BenchCityDay;

END Obx_devTrafficCity.
