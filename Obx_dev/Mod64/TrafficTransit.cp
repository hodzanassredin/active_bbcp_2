MODULE Obx_devTrafficTransit;
(** Тесты автобусов и пешеходов (ADR 0078): ObxTrafficBus (маршруты и остановки OpenStreetMap), автобусы-акторы в ObxTraffic (интервал, остановки,
	посадка и высадка, вместимость, две модели движения), ObxTrafficPed (пешеходный граф, ходьба, светофоры), выбор вида поездки жителем в
	ObxTrafficCity. Инварианты: интервал между выездами не меньше заданного; автобусы вне 06:00..23:00 не выезжают; не больше busCap на борту;
	все севшие выходят, все поездки приезжают; хеш детерминирован и одинаков на i386 и amd64; при выключенных автобусах и пешеходах мир прежний
	(золотые хеши Obx_devTraffic и Obx_devTrafficCity). *)

	IMPORT Math, Services, Console, Strings, UnitAssert, VG := ActorVGrain, City := ObxCity, CMap := ObxCityMap, T := ObxTraffic, Map := ObxTrafficMap,
		Bus := ObxTrafficBus, Ped := ObxTrafficPed, TC := ObxTrafficCity;

	CONST
		half = 400;
		goldBus = 1923306110; goldBusMeso = 372728655; goldCity = 2074494640; goldPed = 723617621;	(* хеши 31 бит: хеш mod 2^31, чтобы SHORT не ловил на i386 *)

	VAR cityOpen: BOOLEAN;

	PROCEDURE Teardown*;
	BEGIN
		TC.mutations := {}; T.SetBuses(FALSE); T.pulse := NIL; TC.Transit(FALSE); TC.SetShares(600, 300, 500, 1200); TC.SetCarFixed(420); TC.SetBusSlack(200);
		IF cityOpen THEN TC.Close; City.Close({}); cityOpen := FALSE END
	END Teardown;

	PROCEDURE Run (k: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO k DO T.Step END
	END Run;

	PROCEDURE MakeBuses (cars, seed: INTEGER);
		VAR res: INTEGER;
	BEGIN
		T.SetBuses(TRUE); T.Init(cars, seed, res); UnitAssert.EqualInt(0, res, "мир создан");
		UnitAssert.True(T.busesOn, "автобусы включены")
	END MakeBuses;

	(* --- маршруты ---------------------------------------------------------------------------- *)

	PROCEDURE TestBusFile*;
		VAR res, l, k, bad, f: INTEGER;
	BEGIN
		T.Init(1, 1, res); UnitAssert.EqualInt(0, res, "граф загружен");
		Bus.Load(Bus.defPath, res);
		UnitAssert.EqualInt(Bus.ok, res, "файл маршрутов прочитан");
		UnitAssert.True((Bus.nl > 50) & (Bus.nl < 150), "маршрутов от 50 до 150");
		UnitAssert.True(Bus.ns > 800, "мест остановок больше 800");
		UnitAssert.True(Bus.nu > 150, "различных остановок больше 150");
		bad := 0;
		FOR l := 0 TO Bus.nl - 1 DO
			f := Bus.lFirst[l];
			IF (Bus.lCount[l] < 2) OR (Bus.lFleet[l] < 1) OR (Bus.lFleet[l] > 16) THEN INC(bad) END;
			IF (Bus.lInterval[l] # 10) & (Bus.lInterval[l] # 15) & (Bus.lInterval[l] # 20) THEN INC(bad) END;
			IF Bus.sCum[f] # 0 THEN INC(bad) END;
			FOR k := 0 TO Bus.lCount[l] - 1 DO
				IF (Bus.sNode[f + k] < 0) OR (Bus.sNode[f + k] >= Map.nn) THEN INC(bad) END;
				IF (k > 0) & ((Bus.sCum[f + k] < Bus.sCum[f + k - 1]) OR (Bus.sNode[f + k] = Bus.sNode[f + k - 1])) THEN INC(bad) END
			END
		END;
		UnitAssert.EqualInt(0, bad, "маршруты связны: интервалы, парки, длины растут, остановки на перекрёстках")
	END TestBusFile;

	PROCEDURE TestBusesOffByDefault*;
		VAR res: INTEGER;
	BEGIN
		T.Init(20, 1, res);
		UnitAssert.EqualInt(0, T.nb, "автобусов нет");
		UnitAssert.EqualInt(T.nc, T.nPriv, "все машины личные");
		UnitAssert.True(~T.busesOn, "автобусы выключены")
	END TestBusesOffByDefault;

	(* --- автобусы ---------------------------------------------------------------------------- *)

	PROCEDURE TestBusesRun*;
		VAR ex, me, st: INTEGER;
	BEGIN
		MakeBuses(50, 3);
		UnitAssert.True(T.nb > 100, "парк больше ста автобусов");
		UnitAssert.EqualInt(T.nPriv + T.nb, T.nc, "номера: личные, затем автобусы");
		Run(2400);
		T.BusCounts(ex, me, st);
		UnitAssert.True(ex + me > 20, "автобусы на дорогах");
		UnitAssert.True(T.busStops > 100, "автобусы останавливаются на остановках");
		UnitAssert.EqualInt(0, T.collisions, "наездов нет")
	END TestBusesRun;

	PROCEDURE TestHeadway*;
	(* За первый час дня (07:30) с первой остановки уходит не больше 60 / интервал + 1 автобусов маршрута и столько, сколько позволяет парк. *)
		VAR l, iv, maxDep, bad, low: INTEGER;
	BEGIN
		MakeBuses(5, 4);
		Run(14400);
		bad := 0; low := 0;
		FOR l := 0 TO Bus.nl - 1 DO
			iv := Bus.lInterval[l]; maxDep := 60 DIV iv + 1;
			IF T.lDep[l] > maxDep THEN INC(bad) END;
			IF (Bus.lFleet[l] * iv >= 60) & (T.lDep[l] < 60 DIV iv - 1) THEN INC(low) END
		END;
		UnitAssert.EqualInt(0, bad, "интервал не короче заданного");
		UnitAssert.EqualInt(0, low, "парк выдерживает интервал")
	END TestHeadway;

	PROCEDURE SumDep (): INTEGER;
		VAR l, s: INTEGER;
	BEGIN
		s := 0;
		FOR l := 0 TO Bus.nl - 1 DO INC(s, T.lDep[l]) END;
		RETURN s
	END SumDep;

	PROCEDURE TestOperatingHours*;
	(* С 05:50 до 06:00 никто не выезжает; после шести — выезжают. *)
		VAR res: INTEGER;
	BEGIN
		T.SetBuses(TRUE); T.Init(5, 4, res); UnitAssert.EqualInt(0, res, "мир создан");
		T.SetStart(5 * 3600 + 50 * 60);
		Run(2300);	(* 9 мин 35 с *)
		UnitAssert.EqualInt(0, SumDep(), "до шести утра никто не выезжал");
		Run(2000);
		UnitAssert.True(SumDep() > 20, "после шести автобусы выехали")
	END TestOperatingHours;

	PROCEDURE ShortLine (): INTEGER;
	(* Маршрут с парком не меньше двух, от четырёх остановок и наименьшим временем обхода. *)
		VAR l, best: INTEGER;
	BEGIN
		best := -1;
		FOR l := 0 TO Bus.nl - 1 DO
			IF (Bus.lFleet[l] >= 2) & (Bus.lCount[l] >= 4) & ((best < 0) OR (Bus.lRun[l] < Bus.lRun[best])) THEN best := l END
		END;
		RETURN best
	END ShortLine;

	PROCEDURE TestPassengers*;
	(* 100 человек ждут на первой остановке, едут до последней: в автобус влезает 80, остальные ждут второго; высаживаются все. *)
		VAR ln, last, i, who, tag, node, got, maxLoad, steps, b: INTEGER; seen: ARRAY 100 OF BOOLEAN; dup: INTEGER;
	BEGIN
		MakeBuses(5, 5);
		ln := ShortLine(); UnitAssert.True(ln >= 0, "есть короткий маршрут");
		last := Bus.lCount[ln] - 1;
		FOR i := 0 TO 99 DO seen[i] := FALSE; T.WaitAt(i, i, ln, 0, last) END;
		UnitAssert.EqualInt(100, T.waiting, "сто ждут");
		got := 0; dup := 0; maxLoad := 0; steps := 0;
		WHILE (got < 100) & (steps < 36000) DO
			Run(20); INC(steps, 20);
			FOR b := T.nPriv TO T.nc - 1 DO IF T.bLoad[b] > maxLoad THEN maxLoad := T.bLoad[b] END END;
			WHILE T.NextRider(who, tag, node) DO
				INC(got);
				IF seen[tag] THEN INC(dup) END;
				seen[tag] := TRUE;
				UnitAssert.EqualInt(Bus.sNode[Bus.lFirst[ln] + last], node, "вышли на последней остановке")
			END
		END;
		UnitAssert.EqualInt(100, got, "все севшие вышли");
		UnitAssert.EqualInt(0, dup, "никто не вышел дважды");
		UnitAssert.EqualInt(0, T.waiting, "очередь пуста");
		UnitAssert.EqualInt(0, T.onboard, "в автобусах никого");
		UnitAssert.EqualInt(100, T.boardings, "посадок сто");
		UnitAssert.EqualInt(100, T.alightings, "высадок сто");
		UnitAssert.True(maxLoad <= T.busCap, "больше вместимости не садится");
		UnitAssert.EqualInt(T.busCap, maxLoad, "первый автобус полный");
		UnitAssert.True(T.leftBehind > 0, "часть осталась ждать следующего")
	END TestPassengers;

	PROCEDURE TestBusDeterministic*;
		VAR h1, h2: LONGINT;
	BEGIN
		MakeBuses(100, 5); Run(1500); h1 := T.Hash();
		MakeBuses(100, 5); Run(1500); h2 := T.Hash();
		UnitAssert.True(h1 = h2, "тот же хеш при том же зерне")
	END TestBusDeterministic;

	PROCEDURE TestBusGoldenHash*;
	(* Хеш мира с автобусами — константа, одна на i386 и amd64. *)
	BEGIN
		MakeBuses(100, 5); Run(2400);
		UnitAssert.EqualInt(goldBus, SHORT(T.Hash() MOD 2147483648), "хеш мира с автобусами")
	END TestBusGoldenHash;

	PROCEDURE TwoModels (r: INTEGER);
	BEGIN
		MakeBuses(300, 6);
		T.SetMeso(TRUE); T.SetFocus(Map.mapW DIV 2, Map.mapH DIV 2); T.SetZone(r);
		Run(2400)
	END TwoModels;

	PROCEDURE TestBusTwoModels*;
		VAR ex, me, st: INTEGER;
	BEGIN
		TwoModels(300);
		T.BusCounts(ex, me, st);
		UnitAssert.True(me > 0, "есть автобусы в мезо-модели");
		UnitAssert.True(T.converted > 0, "машины и автобусы меняли модель");
		UnitAssert.True(T.busStops > 100, "остановки в обеих моделях");
		UnitAssert.EqualInt(0, T.collisions, "наездов нет")
	END TestBusTwoModels;

	PROCEDURE TestBusMesoGoldenHash*;
	BEGIN
		TwoModels(300);
		UnitAssert.EqualInt(goldBusMeso, SHORT(T.Hash() MOD 2147483648), "хеш двух моделей с автобусами")
	END TestBusMesoGoldenHash;

	(* --- пешеходы ---------------------------------------------------------------------------- *)

	PROCEDURE OpenPed;
		VAR res: INTEGER;
	BEGIN
		T.Init(1, 1, res); UnitAssert.EqualInt(0, res, "граф загружен");
		Ped.Open(Ped.defPath, res); UnitAssert.EqualInt(Ped.ok, res, "пешеходный граф построен")
	END OpenPed;

	PROCEDURE NodeAt (from, minD, maxD: INTEGER): INTEGER;
	(* Первый (по номеру, после from) перекрёсток на расстоянии minD..maxD м по прямой от from. *)
		VAR k, n, dx, dy: INTEGER; d: LONGINT;
	BEGIN
		FOR k := 1 TO Map.nn - 1 DO
			n := (from + k * 37) MOD Map.nn; dx := Map.nx[n] - Map.nx[from]; dy := Map.ny[n] - Map.ny[from]; d := LONG(dx) * dx + LONG(dy) * dy;
			IF (d >= LONG(minD) * minD) & (d <= LONG(maxD) * maxD) THEN RETURN n END
		END;
		RETURN -1
	END NodeAt;

	PROCEDURE TestPedGraph*;
	BEGIN
		OpenPed;
		UnitAssert.EqualInt(Map.nn, Ped.nRoad, "узлы улиц — перекрёстки дорог");
		UnitAssert.True(Ped.trails, "тропы загружены");
		UnitAssert.True(Ped.nFoot > 100, "узлов троп больше ста")
	END TestPedGraph;

	PROCEDURE TestPedWalks*;
		VAR a, b, n, who, tag, dx, dy, d: INTEGER; good, done: BOOLEAN;
	BEGIN
		OpenPed;
		a := 100; b := NodeAt(a, 600, 900); UnitAssert.True(b >= 0, "цель найдена");
		dx := Map.nx[b] - Map.nx[a]; dy := Map.ny[b] - Map.ny[a]; d := SHORT(ENTIER(Math.Sqrt(dx * 1.0 * dx + dy * 1.0 * dy)));
		good := Ped.Start(7, 77, a, b, 0); UnitAssert.True(good, "путь есть");
		UnitAssert.EqualInt(1, Ped.active, "один идёт");
		n := 0; done := FALSE;
		WHILE ~done & (n < 20000) DO
			INC(n); Ped.Step(n);
			IF Ped.NextArrived(who, tag) THEN done := TRUE; UnitAssert.EqualInt(7, who, "дошёл тот же"); UnitAssert.EqualInt(77, tag, "с той же меткой") END
		END;
		UnitAssert.True(done, "дошёл");
		UnitAssert.EqualInt(0, Ped.active, "никто не идёт");
		UnitAssert.True(n > 2 * d, "не быстрее 1,55 м/с по прямой");
		UnitAssert.True(n < 12 * d, "не медленнее 0,3 м/с с ожиданием светофоров")
	END TestPedWalks;

	PROCEDURE Walkers (k: INTEGER): INTEGER;
	(* k пешеходов между детерминированными парами перекрёстков в 300..1000 м; число начатых. *)
		VAR i, a, b, ok: INTEGER;
	BEGIN
		ok := 0;
		FOR i := 0 TO k - 1 DO
			a := (i * 2749 + 11) MOD Map.nn; b := NodeAt(a, 300, 1000);
			IF (b >= 0) & Ped.Start(i, i, a, b, 0) THEN INC(ok) END
		END;
		RETURN ok
	END Walkers;

	PROCEDURE TestPedLights*;
		VAR started, n, who, tag, got: INTEGER;
	BEGIN
		OpenPed;
		started := Walkers(80);
		UnitAssert.True(started >= 60, "почти все нашли путь");
		n := 0; got := 0;
		WHILE (Ped.active > 0) & (n < 30000) DO
			INC(n); Ped.Step(n);
			WHILE Ped.NextArrived(who, tag) DO INC(got) END
		END;
		UnitAssert.EqualInt(started, got, "все дошли");
		UnitAssert.True(Ped.lightWaits > 0, "на светофорах ждали")
	END TestPedLights;

	PROCEDURE PedHash (): LONGINT;
		VAR started, n: INTEGER;
	BEGIN
		OpenPed;
		started := Walkers(60);
		FOR n := 1 TO 600 DO Ped.Step(n) END;
		RETURN Ped.Hash()
	END PedHash;

	PROCEDURE TestPedDeterministic*;
		VAR h1, h2: LONGINT;
	BEGIN
		h1 := PedHash(); h2 := PedHash();
		UnitAssert.True(h1 = h2, "тот же хеш")
	END TestPedDeterministic;

	PROCEDURE TestPedGoldenHash*;
	BEGIN
		UnitAssert.EqualInt(goldPed, SHORT(PedHash() MOD 2147483648), "хеш пешеходов")
	END TestPedGoldenHash;

	(* --- город: вид поездки ------------------------------------------------------------------ *)

	PROCEDURE MakeCity (sd, cars, idle, days: INTEGER; transit: BOOLEAN);
		VAR res: INTEGER;
	BEGIN
		TC.Transit(transit);
		TC.Open(sd, 5, cars, idle, days, half, res); UnitAssert.EqualInt(0, res, "мир создан");
		cityOpen := TRUE
	END MakeCity;

	PROCEDURE AllHome (): INTEGER;
		VAR i, st, since, loc, day, leg, bad: INTEGER;
	BEGIN
		bad := 0;
		FOR i := 0 TO City.pop - 1 DO
			IF City.Peek(i, st, since, loc, day, leg) THEN
				IF loc # City.PlaceCode(i, City.kHome) THEN INC(bad) END
			ELSE INC(bad)
			END
		END;
		RETURN bad
	END AllHome;

	PROCEDURE TestOffIsCarsOnly*;
	BEGIN
		MakeCity(7, 3000, 2, 3, FALSE);
		TC.RunTo(11);
		UnitAssert.EqualInt(0, T.nb, "автобусов нет");
		UnitAssert.EqualInt(0, TC.byWalk, "пешком никто");
		UnitAssert.EqualInt(0, TC.byBus, "автобусом никто");
		UnitAssert.EqualInt(TC.ordered, TC.byCar, "все поездки машиной")
	END TestOffIsCarsOnly;

	PROCEDURE CheckDay;
		VAR total, atPl, badPl: INTEGER; by: ARRAY 4 OF INTEGER; h: LONGINT;
	BEGIN
		TC.RunTo(20);
		UnitAssert.EqualInt(TC.ordered, TC.arrived, "все поездки приехали");
		UnitAssert.EqualInt(0, TC.inFlight, "в пути никого");
		City.Audit(total, by, h, atPl, badPl);
		UnitAssert.EqualInt(0, badPl, "места сходятся со счётчиками");
		UnitAssert.EqualInt(0, AllHome(), "к вечеру все дома")
	END CheckDay;

	PROCEDURE TestCityWalk*;
	(* Пешком — предпочтительно: пешие поездки приезжают, на светофорах ждут. *)
	BEGIN
		MakeCity(7, 3000, 2, 3, TRUE);
		TC.SetShares(1000, 0, 1, 1200);
		CheckDay;
		UnitAssert.True(TC.byWalk > 500, "пешие поездки были");
		UnitAssert.True(TC.byWalk > 5 * TC.byCar, "машин меньше пятой части");
		UnitAssert.EqualInt(0, TC.byBus, "автобусом никто");
		UnitAssert.EqualInt(TC.ordered, TC.byWalk + TC.byCar, "виды сходятся с числом поездок")
	END TestCityWalk;

	PROCEDURE TestCityBus*;
	(* Автобус — предпочтительно: жители идут к остановке, ждут, едут, выходят, идут к цели; посадок столько же, сколько автобусных поездок. *)
	BEGIN
		MakeCity(7, 3000, 2, 3, TRUE);
		TC.SetShares(0, 1000, 1, 1200); TC.SetCarFixed(3600);
		CheckDay;
		UnitAssert.True(TC.byBus > 100, "автобусные поездки были");
		UnitAssert.EqualInt(TC.byBus, T.boardings, "посадок столько же, сколько автобусных поездок");
		UnitAssert.EqualInt(T.boardings, T.alightings, "севшие вышли");
		UnitAssert.EqualInt(0, T.onboard, "в автобусах никого");
		UnitAssert.EqualInt(0, T.waiting, "на остановках никого");
		UnitAssert.EqualInt(TC.ordered, TC.byBus + TC.byCar + TC.byWalk, "виды сходятся с числом поездок")
	END TestCityBus;

	PROCEDURE TestCityMixed*;
	(* Доли по умолчанию: все три вида есть, день сходится. *)
	BEGIN
		MakeCity(7, 3000, 2, 3, TRUE);
		CheckDay;
		UnitAssert.True(TC.byWalk > 0, "пешком были");
		UnitAssert.True(TC.byCar > 0, "на машине были");
		UnitAssert.EqualInt(TC.ordered, TC.byBus + TC.byCar + TC.byWalk, "виды сходятся с числом поездок")
	END TestCityMixed;

	PROCEDURE StepsTo (tick: INTEGER);
	(* Шаги мира с границами минут и часов жителей (как окно без нитей: TC.Boundary перед шагом) до шага tick. *)
	BEGIN
		WHILE T.tick < tick DO TC.Boundary; T.Step END
	END StepsTo;

	PROCEDURE InTripBound (): BOOLEAN;
	(* 30 с после 08:00: в пути не больше начатых и не законченных поездок и ждущих машину. *)
		VAR c: T.Census;
	BEGIN
		MakeCity(7, 3000, 2, 3, TRUE);
		TC.Prepare(8, 0); StepsTo(8 * 14400 + 120);
		T.residents(c);
		UnitAssert.True(TC.ordered > 0, "поездки начались");
		RETURN c.walk + c.waitBus + c.onBus + c.waitCar + c.inCar <= TC.ordered - TC.arrived + c.waitCar
	END InTripBound;

	PROCEDURE TestInTripIsOnTheWay*;
	(* «В пути» на табло — только вышедшие из места (идут, ждут автобус или машину, едут), а не все поездки часа, заказанные в
		его начале со случайным выездом внутри часа (ADR 0214): через 30 с после 08:00 вышли поездки первой минуты. Порча
		mutPlannedInTrip (в пути — с заказа) тест ловит. *)
	BEGIN
		UnitAssert.True(InTripBound(), "в пути не больше начатых и не законченных поездок");
		Teardown;
		TC.mutations := {TC.mutPlannedInTrip};
		UnitAssert.True(~InTripBound(), "порча «в пути с заказа» поймана");
		TC.mutations := {}
	END TestInTripIsOnTheWay;

	PROCEDURE CensusOk (IN c: T.Census): BOOLEAN;
	(* Части табло жителей неотрицательны и складываются в total; в машине — машины с жителем (едут или выезжают); фоновых машин с
		жителями нет; пешком — не меньше идущих, дошедших и приехавших на машине, ещё не разобранных (граница минуты). *)
		VAR drv, st, bg, pk: INTEGER;
	BEGIN
		T.Fleet(drv, st, bg, pk);
		RETURN (c.asleep >= 0) & (c.home >= 0) & (c.work >= 0) & (c.school >= 0) & (c.shop >= 0) & (c.walk >= 0) & (c.waitBus >= 0) & (c.onBus >= 0)
			& (c.waitCar >= 0) & (c.inCar >= 0)
			& (c.total = City.pop) & (c.asleep + c.home + c.work + c.school + c.shop + c.walk + c.waitBus + c.onBus + c.waitCar + c.inCar = c.total)
			& (c.inCar = drv + st) & (bg = 0) & (drv + st + bg + pk = T.nPriv)
			& (c.walk >= Ped.active + TC.fnCount + T.Arrivals())
	END CensusOk;

	PROCEDURE TestCensusSums*;
	(* Табло жителей (ADR 0214): с 07:50 до 09:30 каждые 5 минут части сходятся; в 07:55 все дома и не спят; к 09:30 есть на работе,
		в школе, в пути пешком и в машине; в 03:00 все спят дома. *)
		VAR c: T.Census; t, bad, work, walk, car: INTEGER;
	BEGIN
		MakeCity(7, 3000, 2, 3, TRUE);
		TC.Prepare(8, 2400); bad := 0; work := 0; walk := 0; car := 0;
		t := T.tick;
		WHILE t <= 9 * 14400 + 7200 DO
			StepsTo(t); T.residents(c);
			IF ~CensusOk(c) THEN INC(bad) END;
			IF t = 8 * 14400 - 1200 THEN
				UnitAssert.EqualInt(c.total, c.home, "07:55 — все дома");
				UnitAssert.EqualInt(0, c.asleep, "07:55 — никто не спит")
			END;
			IF c.work > work THEN work := c.work END; IF c.walk > walk THEN walk := c.walk END; IF c.inCar > car THEN car := c.inCar END;
			INC(t, 1200)
		END;
		UnitAssert.EqualInt(0, bad, "части табло сходятся в каждом замере");
		UnitAssert.True((work > 0) & (c.school > 0), "на работе и в школе были");
		UnitAssert.True((walk > 0) & (car > 0), "пешком и в машине были");
		Teardown;
		MakeCity(7, 3000, 2, 3, TRUE); TC.Prepare(3, 0); T.residents(c);
		UnitAssert.True(CensusOk(c), "ночью части сходятся");
		UnitAssert.EqualInt(c.total, c.asleep, "03:00 — все спят дома")
	END TestCensusSums;

	PROCEDURE BusShare (): BOOLEAN;
		VAR c: T.Census;
	BEGIN
		MakeCity(7, 3000, 2, 3, TRUE);
		CheckDay; T.residents(c);
		UnitAssert.True(CensusOk(c), "к вечеру части табло сходятся");
		UnitAssert.True(T.boardings >= TC.byBus, "севших не меньше автобусных поездок");
		RETURN TC.byBus * 50 >= TC.ordered
	END BusShare;

	PROCEDURE TestBusIsChosen*;
	(* Доли по умолчанию (600, 300, 500): автобус выбирают не реже 2 % поездок — маршрут рядом и время не больше двойного
		времени машины (ADR 0214); прежнее «только если быстрее машины» (порча mutBusFaster) давало автобус единицам из тысяч поездок. *)
	BEGIN
		UnitAssert.True(BusShare(), "автобусом не меньше 2 % поездок");
		Teardown;
		TC.mutations := {TC.mutBusFaster};
		UnitAssert.True(~BusShare(), "порча «автобус только быстрее машины» поймана");
		TC.mutations := {}
	END TestBusIsChosen;

	PROCEDURE TestCityDeterministic*;
		VAR h1, h2: LONGINT;
	BEGIN
		MakeCity(7, 2000, 2, 3, TRUE); TC.RunTo(11); h1 := TC.Hash(); Teardown;
		MakeCity(7, 2000, 2, 3, TRUE); TC.RunTo(11); h2 := TC.Hash();
		UnitAssert.True(h1 = h2, "тот же хеш при том же зерне")
	END TestCityDeterministic;

	PROCEDURE TestCityGoldenHash*;
	BEGIN
		MakeCity(7, 2000, 2, 3, TRUE); TC.RunTo(11);
		UnitAssert.EqualInt(goldCity, SHORT(TC.Hash()), "хеш мира жителей с автобусами и пешеходами")
	END TestCityGoldenHash;

	PROCEDURE HashLines*;
		VAR s: ARRAY 200 OF CHAR; num: ARRAY 24 OF CHAR;
	BEGIN
		MakeBuses(100, 5); Run(2400);
		Strings.IntToString(Bus.nl, num); s := "lines "; s := s + num; Strings.IntToString(Bus.ns, num); s := s + " slots "; s := s + num;
		Strings.IntToString(Bus.nu, num); s := s + " stops "; s := s + num; Strings.IntToString(T.nb, num); s := s + " buses "; s := s + num; Console.WriteStr(s); Console.WriteLn;
		Strings.IntToString(SHORT(T.Hash() MOD 2147483648), num); s := "goldBus "; s := s + num; Console.WriteStr(s); Console.WriteLn;
		Teardown; TwoModels(300);
		Strings.IntToString(SHORT(T.Hash() MOD 2147483648), num); s := "goldBusMeso "; s := s + num; Console.WriteStr(s); Console.WriteLn;
		Teardown; Strings.IntToString(SHORT(PedHash() MOD 2147483648), num); s := "goldPed "; s := s + num; Console.WriteStr(s); Console.WriteLn;
		Teardown; MakeCity(7, 2000, 2, 3, TRUE); TC.RunTo(11);
		Strings.IntToString(SHORT(TC.Hash()), num); s := "goldCity "; s := s + num; s := s + " walk "; Console.WriteStr(s);
		Strings.IntToString(TC.byWalk, num); Console.WriteStr(num); Console.WriteStr(" bus "); Strings.IntToString(TC.byBus, num); Console.WriteStr(num);
		Console.WriteStr(" car "); Strings.IntToString(TC.byCar, num); Console.WriteStr(num); Console.WriteLn;
		Teardown
	END HashLines;

	(* --- замеры --- *)

	PROCEDURE BenchDay (transit: BOOLEAN; cars, halfM: INTEGER);
		VAR res: INTEGER; t0, t1: LONGINT; s: ARRAY 400 OF CHAR; num: ARRAY 24 OF CHAR; tk0: INTEGER;
	BEGIN
		TC.Transit(transit);
		TC.Open(7, 5, cars, 2, 3, halfM, res); ASSERT(res = 0, 100); cityOpen := TRUE;
		t0 := Services.Ticks(); tk0 := T.tick;
		TC.RunTo(20);
		t1 := Services.Ticks();
		IF transit THEN s := "ObxTrafficTransit.Bench: с автобусами и пешеходами" ELSE s := "ObxTrafficTransit.Bench: только машины" END;
		s := s + ", жителей "; Strings.IntToString(City.pop, num); s := s + num;
		s := s + ", поездок "; Strings.IntToString(TC.ordered, num); s := s + num;
		s := s + " (машиной "; Strings.IntToString(TC.byCar, num); s := s + num;
		s := s + ", пешком "; Strings.IntToString(TC.byWalk, num); s := s + num;
		s := s + ", автобусом "; Strings.IntToString(TC.byBus, num); s := s + num;
		s := s + "), автобусов "; Strings.IntToString(T.nb, num); s := s + num;
		s := s + ", пропущено часов "; Strings.IntToString(TC.skipped, num); s := s + num;
		s := s + ", шагов дороги "; Strings.IntToString(T.tick - tk0, num); s := s + num;
		s := s + ", с "; Strings.IntToString(SHORT(ENTIER((t1 - t0) / 1000.0)), num); s := s + num;
		Console.WriteStr(s); Console.WriteLn;
		Teardown
	END BenchDay;

	PROCEDURE BenchOff*; BEGIN BenchDay(FALSE, 3000, half) END BenchOff;
	PROCEDURE BenchOn*; BEGIN BenchDay(TRUE, 3000, half) END BenchOn;

END Obx_devTrafficTransit.
