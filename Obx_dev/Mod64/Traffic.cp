MODULE Obx_devTraffic;
(** Тесты ObxTraffic (машины-акторы на графе дорог Калуги, ADR 0071). SYSTEM — только чтобы прочитать переменную среды
	TRAFFIC_MUT (номер порчи ObxTraffic.mutations на весь прогон): проверка, что тесты порчу ловят.

	Инварианты: хеш детерминирован по зерну и не зависит от разбивки на Run; машины не наезжают друг на друга (порча 0:
	машина не тормозит — наездов больше нуля); светофоры держат: красный проезжают единицы (порча 2); вход на участок
	без места не допускается (порча 1); число машин на дорогах и в гаражах постоянно; участки копят время проезда, и
	маршрут обходит перегруженный участок (A* по текущим стоимостям); поездка Trip извне принимается. *)

	IMPORT SYSTEM, Math, Services, Console, Strings, Os, ActorV, UnitAssert, Map := ObxTrafficMap, Dem := ObxTrafficDem, Bld := ObxTrafficBld, Lc := ObxTrafficLc, T := ObxTraffic;

	CONST cars = 600; steps = 480;	(* 480 шагов = 2 минуты модельного времени *)

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR n: LONGINT;
	BEGIN
		n := Os.hook.EnvInt(name);
		IF n < 0 THEN RETURN {} END;
		RETURN {SHORT(n)}
	END EnvMut;

	PROCEDURE Setup*;
	BEGIN
		T.mutations := EnvMut("TRAFFIC_MUT")
	END Setup;

	PROCEDURE Teardown*;
		VAR ok: BOOLEAN;
	BEGIN
		IF ActorV.Workers() > 0 THEN ok := T.StartThreads(0) END;
		T.SetParPlans(TRUE);
		T.mutations := {}
	END Teardown;

	PROCEDURE Make (n, seed: INTEGER);
		VAR res: INTEGER;
	BEGIN
		T.Init(n, seed, res); UnitAssert.EqualInt(0, res, "мир создан")
	END Make;

	PROCEDURE Run (k: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO k DO T.Step END
	END Run;

	PROCEDURE TestMapLoaded*;
	BEGIN
		Make(1, 1);
		UnitAssert.True(Map.nn > 100, "перекрёстков больше ста");
		UnitAssert.True(Map.ne >= Map.nn, "рёбер не меньше перекрёстков");
		UnitAssert.EqualInt(Map.nn + 1, LEN(Map.first^), "таблица исходящих рёбер")
	END TestMapLoaded;

	PROCEDURE TestBldLoaded*;
	(* Здания Калуги читаются: десятки тысяч, виды 0..3, высота и контуры в границах карты, контур не меньше трёх вершин. *)
		VAR res, i, k, f, bad, kinds: INTEGER;
	BEGIN
		Bld.Load(Bld.defPath, res);
		UnitAssert.EqualInt(Bld.ok, res, "файл зданий прочитан");
		UnitAssert.True((Bld.nb > 20000) & (Bld.nb < 60000), "зданий от 20 до 60 тысяч");
		bad := 0; kinds := 0;
		FOR i := 0 TO Bld.nb - 1 DO
			IF (Bld.bkind[i] < 0) OR (Bld.bkind[i] > 3) OR (Bld.bh[i] < 1) OR (Bld.bn[i] < 3) THEN INC(bad) END;
			IF Bld.bkind[i] = 0 THEN INC(kinds) END;
			IF (Bld.bx[i] >= Bld.mapW) OR (Bld.by[i] >= Bld.mapH) THEN INC(bad) END;	(* центр внутри карты: по нему считаются ячейки *)
			f := Bld.bv[i];
			FOR k := 0 TO Bld.bn[i] - 1 DO
				IF (Bld.vx[f + k] > Bld.mapW + 200) OR (Bld.vy[f + k] > Bld.mapH + 200) THEN INC(bad) END	(* контур может выходить за рамку на ширину дома *)
			END
		END;
		UnitAssert.EqualInt(0, bad, "вид, высота, центры и контуры в границах");
		UnitAssert.True(kinds > Bld.nb DIV 2, "большинство зданий жилые")
	END TestBldLoaded;

	PROCEDURE TestLcLoaded*;
	(* Покров земли читается: растр по рамке с шагом 12 м, все классы в 0..7, есть вода, лес и жилая застройка, воды меньше четверти. *)
		VAR res, i, n: INTEGER; cnt: ARRAY 8 OF INTEGER; c: INTEGER; bad: INTEGER;
	BEGIN
		Lc.Load(Lc.defPath, res);
		UnitAssert.EqualInt(Lc.ok, res, "файл покрова прочитан");
		UnitAssert.EqualInt(12, Lc.texel, "шаг 12 м");
		UnitAssert.True((Lc.cols > 1500) & (Lc.rows > 1200), "растр покрывает рамку Калуги");
		FOR i := 0 TO 7 DO cnt[i] := 0 END;
		bad := 0; n := Lc.cols * Lc.rows;
		FOR i := 0 TO n - 1 DO
			c := Lc.Class(i MOD Lc.cols, i DIV Lc.cols);
			IF (c < 0) OR (c > 7) THEN INC(bad) ELSE INC(cnt[c]) END
		END;
		UnitAssert.EqualInt(0, bad, "классы 0..7");
		UnitAssert.True((cnt[1] > n DIV 100) & (cnt[1] < n DIV 4), "вода: от 1 до 25 процентов");
		UnitAssert.True((cnt[2] > n DIV 20) & (cnt[4] > n DIV 20), "лес и жилая застройка есть")
	END TestLcLoaded;

	PROCEDURE TestDemLoaded*;
	(* Рельеф Калуги читается; шаг 40 м, перепад больше ста метров (долина Оки и овраги), высоты считаются от минимума. *)
		VAR res, i, lo, hi: INTEGER;
	BEGIN
		Dem.Load(Dem.defPath, res);
		UnitAssert.EqualInt(Dem.ok, res, "файл рельефа прочитан");
		UnitAssert.EqualInt(40, Dem.step, "шаг сетки 40 м");
		UnitAssert.True((Dem.cols > 500) & (Dem.rows > 400), "сетка покрывает рамку Калуги");
		lo := MAX(INTEGER); hi := MIN(INTEGER);
		FOR i := 0 TO Dem.cols * Dem.rows - 1 DO
			IF Dem.hdm[i] < lo THEN lo := Dem.hdm[i] END;
			IF Dem.hdm[i] > hi THEN hi := Dem.hdm[i] END
		END;
		UnitAssert.EqualInt(0, lo, "минимум карты — ноль");
		UnitAssert.True((hi > 1000) & (hi < 3000), "перепад от 100 до 300 м")
	END TestDemLoaded;

	PROCEDURE TestDemSeating*;
	(* GroundAt в узлах равна высоте узла, внутри клетки не выходит за её углы, за краем прижимается к краю. *)
		VAR res, i, j, k: INTEGER; x, y, h, lo, hi, st: REAL; bad: INTEGER;
	BEGIN
		Dem.Load(Dem.defPath, res); UnitAssert.EqualInt(Dem.ok, res, "файл рельефа прочитан");
		st := Dem.step; bad := 0;
		FOR k := 0 TO 999 DO
			i := (k * 37) MOD (Dem.cols - 1); j := (k * 91) MOD (Dem.rows - 1);
			h := Dem.GroundAt(i * st, j * st);
			IF ABS(h - Dem.Node(i, j)) > 0.01 THEN INC(bad) END;
			x := (i + 0.3) * st; y := (j + 0.6) * st; h := Dem.GroundAt(x, y);
			lo := Dem.Node(i, j); hi := lo;
			IF Dem.Node(i + 1, j) < lo THEN lo := Dem.Node(i + 1, j) END; IF Dem.Node(i + 1, j) > hi THEN hi := Dem.Node(i + 1, j) END;
			IF Dem.Node(i, j + 1) < lo THEN lo := Dem.Node(i, j + 1) END; IF Dem.Node(i, j + 1) > hi THEN hi := Dem.Node(i, j + 1) END;
			IF Dem.Node(i + 1, j + 1) < lo THEN lo := Dem.Node(i + 1, j + 1) END; IF Dem.Node(i + 1, j + 1) > hi THEN hi := Dem.Node(i + 1, j + 1) END;
			IF (h < lo - 0.01) OR (h > hi + 0.01) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "в узлах и внутри клеток высота согласована");
		UnitAssert.True(ABS(Dem.GroundAt(-500, -500) - Dem.Node(0, 0)) < 0.01, "за юго-западным краем — угловая высота");
		UnitAssert.True(ABS(Dem.GroundAt(1.0E6, 1.0E6) - Dem.Node(Dem.cols - 1, Dem.rows - 1)) < 0.5, "за северо-восточным краем — угловая высота")
	END TestDemSeating;

	PROCEDURE TestProfileCollected*;
	(* Таблица загрузки копится при выездах с рёбер: ячейки есть, каждая не меньше времени по пределу скорости, номер окна — по времени суток. *)
		VAR i, e, bad, cells: INTEGER;
	BEGIN
		Make(cars, 5); Run(steps);
		UnitAssert.True(Map.profCells > 100, "ячеек с данными больше ста");
		bad := 0; cells := 0;
		FOR i := 0 TO LEN(Map.prof^) - 1 DO
			IF Map.prof[i] > 0 THEN
				INC(cells); e := i MOD Map.ne;
				IF Map.prof[i] < Map.elen[e] * 36 DIV Map.espeed[e] + 1 THEN INC(bad) END;
				IF i DIV Map.ne # Map.WindowOf(T.startTod) THEN INC(bad) END	(* за 2 мин модельного времени окно одно: 07:30 *)
			END
		END;
		UnitAssert.EqualInt(Map.profCells, cells, "счётчик ячеек верен");
		UnitAssert.EqualInt(0, bad, "время не меньше свободного, окно по часам");
		UnitAssert.EqualInt(30, Map.WindowOf(T.startTod), "07:30 — тридцатое окно");
		UnitAssert.EqualInt(0, Map.WindowOf(86400), "сутки замыкаются");
		UnitAssert.EqualInt(95, Map.WindowOf(86399), "последнее окно суток")
	END TestProfileCollected;

	PROCEDURE TestForecastByWindow*;
	(* Прогноз по окну: ребро, «забитое» только в окне 40, A* обходит при отправлении в нём и идёт напрямую в другом окне и без прогноза. *)
		VAR path, path2: ARRAY 160 OF INTEGER; n, n2, a, b, i, k, mid, still, avoided, kept, other: INTEGER;
	BEGIN
		Make(1, 1);
		a := 3; b := Map.nn - 5; avoided := 0; kept := 0; other := 0;
		FOR k := 1 TO 60 DO
			a := (a * 7 + 11) MOD Map.nn; b := (b * 13 + 5) MOD Map.nn;
			Map.useProfile := FALSE;
			n := Map.Route(a, b, path, 160);
			IF n >= 6 THEN
				mid := path[n DIV 2];
				Map.Observe(mid, 40, 1000000);
				Map.useProfile := TRUE;
				Map.SetTime(40 * Map.windowSec + 10);
				n2 := Map.Route(a, b, path2, 160);
				still := 0; FOR i := 0 TO n2 - 1 DO IF path2[i] = mid THEN INC(still) END END;
				IF (n2 > 0) & (still = 0) THEN INC(avoided) END;
				Map.SetTime(41 * Map.windowSec + 10);
				n2 := Map.Route(a, b, path2, 160);
				still := 0; FOR i := 0 TO n2 - 1 DO IF path2[i] = mid THEN INC(still) END END;
				IF still = 1 THEN INC(other) END;
				Map.useProfile := FALSE;
				n2 := Map.Route(a, b, path2, 160);
				still := 0; FOR i := 0 TO n2 - 1 DO IF path2[i] = mid THEN INC(still) END END;
				IF still = 1 THEN INC(kept) END;
				Map.ResetProfile
			END
		END;
		Map.useProfile := FALSE;
		UnitAssert.True(avoided >= 3, "в окне с затором маршрут обходит ребро");
		UnitAssert.True(other >= avoided, "в другом окне ребро снова в маршруте");
		UnitAssert.True(kept >= avoided, "без прогноза затор окна не виден")
	END TestForecastByWindow;

	PROCEDURE TestForecastDeterministic*;
	(* Режим прогноза: тот же хеш при том же зерне; таблица сохраняется и поднимается без потерь. *)
		VAR h1, h2: LONGINT; res, i, before, cells: INTEGER; saved: POINTER TO ARRAY OF INTEGER; tmpName: ARRAY 40 OF CHAR;
	BEGIN
		Make(cars, 5); Run(steps); cells := Map.profCells;
		NEW(saved, LEN(Map.prof^)); FOR i := 0 TO LEN(Map.prof^) - 1 DO saved[i] := (Map.prof[i] + 5) DIV 10 * 10 END;
		Map.SaveProfile("obx-traffic-profile.test", res); UnitAssert.EqualInt(Map.ok, res, "таблица записана");
		Map.ResetProfile; UnitAssert.EqualInt(0, Map.profCells, "таблица очищена");
		Map.LoadProfile("obx-traffic-profile.test", res); UnitAssert.EqualInt(Map.ok, res, "таблица прочитана");
		UnitAssert.EqualInt(cells, Map.profCells, "ячеек столько же");
		before := 0; FOR i := 0 TO LEN(Map.prof^) - 1 DO IF Map.prof[i] # saved[i] THEN INC(before) END END;
		UnitAssert.EqualInt(0, before, "значения до десятых секунд сохранены");
		Make(cars, 5); Map.LoadProfile("obx-traffic-profile.test", res); Map.useProfile := TRUE; Run(steps); h1 := T.Hash();
		Make(cars, 5); Map.LoadProfile("obx-traffic-profile.test", res); Map.useProfile := TRUE; Run(steps); h2 := T.Hash();
		Map.useProfile := FALSE;
		tmpName := "obx-traffic-profile.test"; Os.hook.FRemove(tmpName);
		UnitAssert.True(h1 = h2, "в режиме прогноза хеш воспроизводится")
	END TestForecastDeterministic;

	PROCEDURE TestRouteConnected*;
		VAR path: ARRAY 160 OF INTEGER; n, i, a, b, ok, tries: INTEGER; cur: INTEGER;
	BEGIN
		Make(1, 1);
		ok := 0;
		FOR tries := 0 TO 19 DO
			a := (tries * 37) MOD Map.nn; b := (tries * 101 + 7) MOD Map.nn;
			n := Map.Route(a, b, path, 160);
			IF n > 0 THEN
				cur := a;
				FOR i := 0 TO n - 1 DO
					UnitAssert.EqualInt(cur, Map.efrom[path[i]], "ребро выходит из текущего перекрёстка"); cur := Map.eto[path[i]]
				END;
				INC(ok)
			END
		END;
		UnitAssert.True(ok >= 10, "маршрут есть почти у всех пар")
	END TestRouteConnected;

	PROCEDURE TestRouteAvoidsJam*;
	(* Затор на середине маршрута: A* по текущим стоимостям идёт в обход, если обход есть (у части пар его нет — мост). *)
		VAR path, path2: ARRAY 160 OF INTEGER; n, n2, a, b, i, k, mid, c0, avoided, still: INTEGER;
	BEGIN
		Make(1, 1);
		a := 3; b := Map.nn - 5; avoided := 0; still := 0;
		FOR k := 1 TO 60 DO
			a := (a * 7 + 11) MOD Map.nn; b := (b * 13 + 5) MOD Map.nn;
			n := Map.Route(a, b, path, 160);
			IF n >= 6 THEN
				mid := path[n DIV 2]; c0 := Map.cost[mid];
				Map.SetCost(mid, c0 + 1000000);
				n2 := Map.Route(a, b, path2, 160);
				still := 0;
				FOR i := 0 TO n2 - 1 DO IF path2[i] = mid THEN INC(still) END END;
				IF (n2 > 0) & (still = 0) THEN INC(avoided) END;
				Map.SetCost(mid, c0)
			END
		END;
		UnitAssert.True(avoided >= 3, "маршрут обходит участок с огромным временем проезда")
	END TestRouteAvoidsJam;

	PROCEDURE TestSameSeedSameHash*;
		VAR h1, h2, h3: LONGINT;
	BEGIN
		Make(cars, 5); Run(steps); h1 := T.Hash();
		Make(cars, 5); Run(steps DIV 2); Run(steps - steps DIV 2); h2 := T.Hash();
		Make(cars, 6); Run(steps); h3 := T.Hash();
		UnitAssert.True(h1 = h2, "тот же хеш при том же зерне");
		UnitAssert.True(h1 # h3, "другое зерно — другой хеш")
	END TestSameSeedSameHash;

	PROCEDURE TestGoldenHash*;
	(* Золотой хеш (600 машин, зерно 5, 480 шагов, граф Калуги из Obx/Rsrc/Traffic/kaluga.tmap): один на i386 и amd64.
		Файл графа выгрузили заново — хеш меняется, число обновляют сознательно. *)
	BEGIN
		Make(cars, 5); Run(steps);
		UnitAssert.EqualInt(305117747, SHORT(T.Hash()), "золотой хеш")
	END TestGoldenHash;

	PROCEDURE TestParHashAnyThreads*;
	(* Шаги на нитях (ADR 0079): параллельное движение, переходы по номерам — хеш тот же золотой при 1, 2, 4 и 8 нитях. *)
		VAR n, i: INTEGER; ok: BOOLEAN;
	BEGIN
		T.SetParPlans(FALSE);	(* точный режим: планы в последовательной половине *)
		n := 1;
		WHILE n <= 8 DO
			Make(cars, 5);
			UnitAssert.True(T.StartThreads(n), "нити запущены");
			FOR i := 1 TO steps DO T.StepPar END;
			UnitAssert.EqualInt(305117747, SHORT(T.Hash()), "хеш при n нитях совпадает с последовательным");
			ok := T.StartThreads(0);
			n := n * 2
		END;
		T.SetParPlans(TRUE)
	END TestParHashAnyThreads;

	PROCEDURE Say (IN what: ARRAY OF CHAR; a, b: INTEGER; rate: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Console.WriteStr("BENCH "); Console.WriteStr(what); Console.WriteStr(" машин=");
		Strings.IntToString(a, s); Console.WriteStr(s); Console.WriteStr(" N=");
		Strings.IntToString(b, s); Console.WriteStr(s); Console.WriteStr(" шагов_в_10с=");
		Strings.IntToString(SHORT(rate), s); Console.WriteStr(s); Console.WriteLn
	END Say;

	PROCEDURE NowNs (): LONGINT;
	BEGIN
		RETURN Os.hook.NowNs()
	END NowNs;

	PROCEDURE BenchPar (nCars, n, warm, k: INTEGER; pp: BOOLEAN);
		VAR i: INTEGER; t0, t1, u0, u1, u2, tpar, tset: LONGINT; ok: BOOLEAN; str: ARRAY 32 OF CHAR;
	BEGIN
		Make(nCars, 5); T.SetParPlans(pp);
		IF n > 0 THEN UnitAssert.True(T.StartThreads(n), "нити запущены") END;
		FOR i := 1 TO warm DO IF n > 0 THEN T.StepPar ELSE T.Step END END;
		t0 := Services.Ticks(); tpar := 0; tset := 0;
		FOR i := 1 TO k DO
			IF n > 0 THEN
				u0 := NowNs(); T.LaunchPar; ok := ActorV.Quiesce(600000); u1 := NowNs(); T.SettleStep; u2 := NowNs();
				INC(tpar, u1 - u0); INC(tset, u2 - u1)
			ELSE T.Step END
		END;
		t1 := Services.Ticks();
		IF n > 0 THEN
			Console.WriteStr("PHASE N="); Strings.IntToString(n, str); Console.WriteStr(str);
			Strings.IntToString(SHORT(tpar DIV k DIV 1000), str); Console.WriteStr(" нити_мкс="); Console.WriteStr(str);
			Strings.IntToString(SHORT(tset DIV k DIV 1000), str); Console.WriteStr(" settle_мкс="); Console.WriteStr(str); Console.WriteLn
		END;
		IF t1 <= t0 THEN t1 := t0 + 1 END;
		IF pp THEN Say("трафик-планы-на-нитях", nCars, n, LONG(k) * 10000 DIV (t1 - t0)) ELSE Say("трафик", nCars, n, LONG(k) * 10000 DIV (t1 - t0)) END;
		IF n > 0 THEN ok := T.StartThreads(0) END; T.SetParPlans(TRUE)
	END BenchPar;

	PROCEDURE TestBenchPar*;
	(* Замер: шагов мира за 10 с при 0 (последовательно), 1, 2, 4, 8 нитях, без и с планом на нитях. Печатает BENCH. *)
		VAR n: INTEGER;
	BEGIN
		BenchPar(20000, 0, 60, 40, FALSE);
		n := 1; WHILE n <= 8 DO BenchPar(20000, n, 60, 40, FALSE); BenchPar(20000, n, 60, 40, TRUE); n := n * 2 END;
		BenchPar(100000, 0, 40, 15, FALSE);
		n := 1; WHILE n <= 8 DO BenchPar(100000, n, 40, 15, FALSE); BenchPar(100000, n, 40, 15, TRUE); n := n * 2 END
	END TestBenchPar;

	PROCEDURE TestParPlansSameForAnyThreads*;
	(* Маршруты в параллельной половине шага (SetParPlans, по умолчанию): хеш не зависит от числа нитей; на этом мире он и золотой (в общем случае может отличаться). *)
		VAR n, i: INTEGER; h1, h: LONGINT; ok: BOOLEAN;
	BEGIN
		T.SetParPlans(TRUE);	(* по умолчанию *)
		n := 1; h1 := 0;
		WHILE n <= 8 DO
			Make(cars, 5);
			UnitAssert.True(T.StartThreads(n), "нити запущены");
			FOR i := 1 TO steps DO T.StepPar END;
			h := T.Hash();
			IF n = 1 THEN h1 := h; UnitAssert.EqualInt(305117747, SHORT(h), "на этом мире планы на нитях дают золотой хеш (стоимости участков в шаге не расходятся)") ELSE UnitAssert.EqualInt(SHORT(h1), SHORT(h), "хеш при n нитях тот же, что при одной") END;
			ok := T.StartThreads(0);
			n := n * 2
		END;
		T.SetParPlans(TRUE)
	END TestParPlansSameForAnyThreads;

	PROCEDURE TestCarsConserved*;
		VAR i, parked: INTEGER;
	BEGIN
		Make(cars, 3); Run(steps);
		parked := 0;
		FOR i := 0 TO T.nc - 1 DO IF T.cEdge[i] < 0 THEN INC(parked) END END;
		UnitAssert.EqualInt(T.nc, T.onRoad + parked, "машины на дорогах и в гаражах: сумма постоянна");
		UnitAssert.True(T.onRoad > cars DIV 4, "на дорогах есть движение")
	END TestCarsConserved;

	PROCEDURE TestNoCollisions*;
	BEGIN
		Make(cars, 5); Run(steps);
		UnitAssert.EqualInt(0, T.collisions, "наездов нет")
	END TestNoCollisions;

	PROCEDURE TestLightsHold*;
	BEGIN
		Make(cars * 4, 5); Run(steps);
		UnitAssert.True(T.crossings > 20, "через светофоры проехали");
		UnitAssert.True(T.redRuns * 20 <= T.crossings, "красный (позже 3 с после красного) проезжают реже каждого двадцатого")
	END TestLightsHold;

	PROCEDURE TestAdmission*;
			BEGIN
		Make(cars * 6, 7); Run(steps);
		UnitAssert.True(T.minGap >= 0, "зазор между машинами не уходит в минус");
		UnitAssert.EqualInt(0, T.collisions, "наездов нет и при плотном потоке")
	END TestAdmission;

	PROCEDURE TestTravelTimeStats*;
		VAR e, slow: INTEGER;
	BEGIN
		Make(cars * 4, 9); Run(steps * 2);
		slow := 0;
		FOR e := 0 TO Map.ne - 1 DO IF Map.cost[e] > Map.elen[e] * 36 DIV Map.espeed[e] + 40 THEN INC(slow) END END;
		UnitAssert.True(T.trips > 0, "поездки заканчиваются");
		UnitAssert.True(slow > 0, "у загруженных участков время проезда выросло против времени по пределу скорости")
	END TestTravelTimeStats;

	PROCEDURE TestTripFromOutside*;
		VAR trip: T.Trip; ok: BOOLEAN;
	BEGIN
		Make(10, 1);
		trip.from := 5; trip.to := Map.nn - 3; trip.depart := 2;
		ok := T.Order(0, trip);
		UnitAssert.True(ok, "письмо Trip принято");
		Run(8);
		UnitAssert.True(T.cEdge[0] >= 0, "машина выехала по присланной поездке");
		UnitAssert.EqualInt(5, Map.efrom[T.cEdge[0]], "выехала с перекрёстка отправления")
	END TestTripFromOutside;

	(* --- взаимная блокировка в точной модели (ADR 0215) --- *)

	PROCEDURE Grp (e: INTEGER): INTEGER;
	(* Группа подходов участка, как ObxTraffic.egrp: по последнему отрезку. *)
		VAR px, py, dx, dy: INTEGER;
	BEGIN
		IF Map.ebn[e] > 0 THEN px := Map.bx[Map.ebf[e] + Map.ebn[e] - 1]; py := Map.by[Map.ebf[e] + Map.ebn[e] - 1]
		ELSE px := Map.nx[Map.efrom[e]]; py := Map.ny[Map.efrom[e]]
		END;
		dx := ABS(Map.nx[Map.eto[e]] - px); dy := ABS(Map.ny[Map.eto[e]] - py);
		IF dx >= dy THEN RETURN 0 ELSE RETURN 1 END
	END Grp;

	PROCEDURE Deadlocked (): INTEGER;
	(* Машин в полосах, которые не сдвинутся никогда: голова полосы стоит не на красный и ждёт места на следующем участке, все полосы
		которого тоже такие (наибольшая неподвижная точка: цикл ожидания и всё, что в него упирается). Только по таблицам мира. *)
		VAR base, head, tl, tlen, cnt: POINTER TO ARRAY OF INTEGER; dead: POINTER TO ARRAY OF BOOLEAN;
			nL, e, l, i, k, ne, bt, bl, node, sum: INTEGER; ch: BOOLEAN;
	BEGIN
		NEW(base, Map.ne); nL := 0;
		FOR e := 0 TO Map.ne - 1 DO base[e] := nL; INC(nL, Map.elanes[e]) END;
		NEW(head, nL); NEW(tl, nL); NEW(tlen, nL); NEW(cnt, nL); NEW(dead, nL);
		FOR l := 0 TO nL - 1 DO head[l] := -1; tl[l] := MAX(INTEGER); tlen[l] := 4500; cnt[l] := 0; dead[l] := FALSE END;
		FOR i := 0 TO T.nc - 1 DO
			IF (T.cEdge[i] >= 0) & (T.cMode[i] = 0) THEN
				l := T.cLane[i]; INC(cnt[l]);
				IF (head[l] < 0) OR (T.cPos[i] > T.cPos[head[l]]) THEN head[l] := i END;
				IF T.cPos[i] < tl[l] THEN tl[l] := T.cPos[i]; IF i >= T.nPriv THEN tlen[l] := 12000 ELSE tlen[l] := 4500 END END
			END
		END;
		FOR l := 0 TO nL - 1 DO
			i := head[l];
			IF (i >= 0) & (T.cSpd[i] = 0) & (T.cNext[i] >= 0) THEN
				e := T.cEdge[i]; node := Map.eto[e]; ne := T.cNext[i];
				IF ~((Map.sig[node] = 1) & (T.lightG[node] # Grp(e))) THEN
					bt := -1; bl := base[ne];
					FOR k := base[ne] TO base[ne] + Map.elanes[ne] - 1 DO IF tl[k] > bt THEN bt := tl[k]; bl := k END END;
					dead[l] := bt < tlen[bl] + 2000
				END
			END
		END;
		REPEAT
			ch := FALSE;
			FOR l := 0 TO nL - 1 DO
				IF dead[l] THEN
					ne := T.cNext[head[l]];
					FOR k := base[ne] TO base[ne] + Map.elanes[ne] - 1 DO
						IF dead[l] & ~dead[k] THEN dead[l] := FALSE; ch := TRUE END
					END
				END
			END
		UNTIL ~ch;
		sum := 0; FOR l := 0 TO nL - 1 DO IF dead[l] THEN INC(sum, cnt[l]) END END;
		RETURN sum
	END Deadlocked;

	PROCEDURE Frozen (cars, warm, win, threads: INTEGER; OUT dead, frozen, trips: INTEGER);
	(* Плотный мир генератора (зерно 5) на threads нитях: warm шагов разгона, затем win шагов. dead — машин в цикле ожидания в конце
		(Deadlocked); frozen — машин, которые все win шагов простояли на одном месте (тот же участок и место, скорость 0 в начале и в конце). *)
		VAR i, res: INTEGER; pe, pp: POINTER TO ARRAY OF INTEGER; ok: BOOLEAN;
	BEGIN
		T.Init(cars, 5, res); UnitAssert.EqualInt(0, res, "мир создан");
		IF threads > 0 THEN ok := T.StartThreads(threads) END;
		Run(warm);
		NEW(pe, T.nc); NEW(pp, T.nc);
		FOR i := 0 TO T.nc - 1 DO IF T.cSpd[i] = 0 THEN pe[i] := T.cEdge[i] ELSE pe[i] := -1 END; pp[i] := T.cPos[i] END;
		trips := T.trips; Run(win); trips := T.trips - trips;
		frozen := 0;
		FOR i := 0 TO T.nc - 1 DO IF (pe[i] >= 0) & (T.cEdge[i] = pe[i]) & (T.cPos[i] = pp[i]) & (T.cSpd[i] = 0) THEN INC(frozen) END END;
		dead := Deadlocked();
		IF threads > 0 THEN ok := T.StartThreads(0) END
	END Frozen;

	PROCEDURE TestNoGridlock*;
	(* Плотный мир (30 000 машин генератора, 8 нитей): цикл ожидания на перекрёстках (каждая голова полосы ждёт места на участке, все
		полосы которого тоже ждут) не стоит вечно — застрявшая дольше 2 минут проезжает (ForcePass, ADR 0215). До правки за 10 минут
		после 6 минут разгона на месте стояли 587 машин, 332 — в цикле ожидания; порча mutNoForce возвращает это. *)
		VAR dead, frozen, trips: INTEGER;
	BEGIN
		Frozen(30000, 1440, 2400, 8, dead, frozen, trips);
		UnitAssert.EqualInt(0, frozen, "ни одна машина не простояла на месте 10 минут");
		UnitAssert.True(trips > 1000, "поездки заканчиваются")
	END TestNoGridlock;

	PROCEDURE FrozenProbe*;
	(* Подбор теста TestNoGridlock: машин, разгон и окно — строка на размер. *)
		VAR n, dead, frozen, trips: INTEGER; t0: LONGINT; s: ARRAY 200 OF CHAR; num: ARRAY 24 OF CHAR;
	BEGIN
		n := 20000;
		WHILE n <= 50000 DO
			t0 := Services.Ticks();
			Frozen(n, 1440, 2400, 8, dead, frozen, trips);
			s := "FROZEN cars "; Strings.IntToString(n, num); s := s + num; s := s + " dead "; Strings.IntToString(dead, num); s := s + num;
			s := s + " frozen10 "; Strings.IntToString(frozen, num); s := s + num; s := s + " trips "; Strings.IntToString(trips, num); s := s + num;
			s := s + " ms "; Strings.IntToString(SHORT(Services.Ticks() - t0), num); s := s + num;
			Console.WriteStr(s); Console.WriteLn;
			n := n + 10000
		END
	END FrozenProbe;

	PROCEDURE PrintHash*;
		VAR num: ARRAY 24 OF CHAR;
	BEGIN
		Make(cars, 5); Run(steps); Strings.IntToString(T.Hash(), num); Console.WriteStr("hash " + num); Console.WriteLn
	END PrintHash;

	(* --- две модели движения: IDM в зоне, очередь на участках вне её (ADR 0075) --- *)

	PROCEDURE Focus (node, r: INTEGER);
	BEGIN
		T.SetMeso(TRUE); T.SetFocus(Map.nx[node], Map.ny[node]); T.SetZone(r)
	END Focus;

	PROCEDURE TestMesoGoldenHash*;
	(* Золотой хеш двух моделей (800 машин, зерно 3, зона 1000 м вокруг середины списка перекрёстков, 480 шагов): один на i386 и amd64. *)
	BEGIN
		Make(800, 3); Focus(Map.nn DIV 2, 1000); Run(480);
		UnitAssert.EqualInt(2016206839, SHORT(T.Hash()), "золотой хеш двух моделей")
	END TestMesoGoldenHash;

	PROCEDURE TestMesoDeterministic*;
		VAR h1, h2: LONGINT; ex, me, ga: INTEGER;
	BEGIN
		Make(800, 3); Focus(Map.nn DIV 2, 1000); Run(480); h1 := T.Hash();
		T.Counts(ex, me, ga);
		UnitAssert.True(me > 0, "есть машины в мезо");
		UnitAssert.True(T.converted > 0, "машины меняли модель");
		Make(800, 3); Focus(Map.nn DIV 2, 1000); Run(480); h2 := T.Hash();
		UnitAssert.True(h1 = h2, "тот же хеш при том же зерне и зоне")
	END TestMesoDeterministic;

	PROCEDURE MesoHash*;
		VAR s: ARRAY 60 OF CHAR; num: ARRAY 24 OF CHAR;
	BEGIN
		Make(800, 3); Focus(Map.nn DIV 2, 1000); Run(480);
		Strings.IntToString(SHORT(T.Hash()), num); s := "MesoHash "; s := s + num; Console.WriteStr(s); Console.WriteLn
	END MesoHash;

	PROCEDURE TestMesoConserved*;
		VAR ex, me, ga, e, sum: INTEGER;
	BEGIN
		Make(800, 4); Focus(Map.nn DIV 2, 800); Run(600);
		T.Counts(ex, me, ga);
		UnitAssert.EqualInt(800, ex + me + ga, "машин по моделям и гаражам столько же");
		sum := 0; FOR e := 0 TO Map.ne - 1 DO sum := sum + T.mesoN[e] END;
		UnitAssert.EqualInt(me, sum, "очереди участков сходятся с машинами мезо");
		UnitAssert.True(T.trips > 0, "поездки заканчиваются")
	END TestMesoConserved;

	PROCEDURE Sweep (OUT worst: REAL; OUT jumps: INTEGER);
	(* Зона ползёт по карте на 20 м за такт: участки и машины меняют модель в обе стороны. Наибольший сдвиг машины за такт, м. *)
		VAR i, k, n0: INTEGER; x, y, dx, dy, d: REAL; px, py: POINTER TO ARRAY OF REAL; was: POINTER TO ARRAY OF BOOLEAN;
	BEGIN
		Make(1500, 5); n0 := Map.nn DIV 3; Focus(n0, 700);
		NEW(px, 1500); NEW(py, 1500); NEW(was, 1500);
		Run(40);
		FOR i := 0 TO 1499 DO was[i] := FALSE END;
		worst := 0; jumps := 0;
		FOR k := 1 TO 480 DO
			T.SetFocus(Map.nx[n0] + 20 * k, Map.ny[n0] + 10 * k);
			T.Step;
			FOR i := 0 TO 1499 DO
				IF T.cEdge[i] >= 0 THEN
					T.CarPos(i, x, y, dx, dy);
					IF was[i] THEN
						d := Math.Sqrt((x - px[i]) * (x - px[i]) + (y - py[i]) * (y - py[i]));
						IF d > worst THEN worst := d END;
						IF d > 60 THEN INC(jumps) END
					END;
					px[i] := x; py[i] := y; was[i] := TRUE
				ELSE was[i] := FALSE
				END
			END
		END
	END Sweep;

	PROCEDURE TestMesoNoTeleport*;
		VAR worst: REAL; jumps: INTEGER;
	BEGIN
		Sweep(worst, jumps);
		UnitAssert.True(T.converted > 100, "модель менялась на ходу");
		UnitAssert.True(worst < 120, "машина не прыгает больше чем на 120 м за такт (250 мс)")
	END TestMesoNoTeleport;

	PROCEDURE SweepReport*;
		VAR worst: REAL; jumps: INTEGER; s: ARRAY 160 OF CHAR; num: ARRAY 24 OF CHAR;
	BEGIN
		Sweep(worst, jumps);
		s := "ObxTraffic.Sweep: наибольший сдвиг за такт м "; Strings.IntToString(ENTIER(worst), num); s := s + num;
		s := s + ", сдвигов больше 60 м "; Strings.IntToString(jumps, num); s := s + num;
		s := s + ", смен модели машин "; Strings.IntToString(T.converted, num); s := s + num;
		s := s + ", смен участков "; Strings.IntToString(T.flips, num); s := s + num;
		Console.WriteStr(s); Console.WriteLn
	END SweepReport;

	PROCEDURE TestMesoJournal*;
		VAR k, car, e, a, b, bad: INTEGER;
	BEGIN
		Make(800, 6); Focus(Map.nn DIV 2, 600); Run(600);
		UnitAssert.True(T.jN > 500, "журнал пополняется");
		bad := 0;
		FOR k := MAX(0, T.jN - 500) TO T.jN - 1 DO
			T.JournalAt(k, car, e, a, b);
			IF (car < 0) OR (car >= 800) OR (e < 0) OR (e >= Map.ne) OR (b < a) THEN INC(bad) END
		END;
		UnitAssert.EqualInt(0, bad, "интервалы «машина, участок, вошла, вышла» верны")
	END TestMesoJournal;

	PROCEDURE TestMesoThroughput*;
	(* Все участки мезо (зона у края карты): поток того же порядка, что в точной модели. *)
		VAR t0, t1: INTEGER;
	BEGIN
		Make(800, 7); Run(1200); t0 := T.trips;
		Make(800, 7); T.SetMeso(TRUE); T.SetFocus(-100000, -100000); T.SetZone(100); Run(1200); t1 := T.trips;
		UnitAssert.True(t0 > 20, "точная модель закончила поездки");
		UnitAssert.True((t1 * 2 > t0) & (t1 < t0 * 2), "мезо: поездок того же порядка")
	END TestMesoThroughput;

	PROCEDURE BenchM (nCars, nSteps, zone, warm: INTEGER);
	(* zone = 0 — точная модель везде; иначе зона радиуса zone м вокруг середины карты, дальше мезо (ADR 0075). *)
		VAR t0, t1: LONGINT; res, ex, me, ga, w0, p0: INTEGER; s: ARRAY 400 OF CHAR; num: ARRAY 24 OF CHAR; sec: REAL;
	BEGIN
		T.Init(nCars, 1, res);
		IF zone > 0 THEN Focus(Map.nn DIV 2, zone) END;
		Run(warm); w0 := T.woken; p0 := T.plans;
		t0 := Services.Ticks(); Run(nSteps); t1 := Services.Ticks();
		sec := (t1 - t0) / 1000.0;
		s := "ObxTraffic.Bench: зона м "; Strings.IntToString(zone, num); s := s + num; s := s + ", мезо машин "; T.Counts(ex, me, ga); Strings.IntToString(me, num); s := s + num; s := s + ", машин "; Strings.IntToString(nCars, num); s := s + num;
		s := s + ", на дорогах "; Strings.IntToString(T.onRoad, num); s := s + num;
		s := s + ", шагов "; Strings.IntToString(nSteps, num); s := s + num;
		s := s + ", писем Move на шаг "; Strings.IntToString((T.woken - w0) DIV nSteps, num); s := s + num; s := s + ", маршрутов на шаг "; Strings.IntToString((T.plans - p0) * 10 DIV nSteps, num); s := s + num; s := s + " (x0,1)"; s := s + ", шагов/с "; Strings.IntToString(ENTIER(nSteps / sec), num); s := s + num;
		s := s + ", наездов "; Strings.IntToString(T.collisions, num); s := s + num;
		s := s + ", поездок "; Strings.IntToString(T.trips, num); s := s + num;
		s := s + ", перекрёстков со светофором проехано "; Strings.IntToString(T.crossings, num); s := s + num;
		s := s + ", на красный "; Strings.IntToString(T.redRuns, num); s := s + num;
		s := s + ", средняя скорость км/ч "; Strings.IntToString(T.MeanSpeed() * 36 DIV 10000, num); s := s + num;
		s := s + ", наименьший зазор мм "; Strings.IntToString(T.minGap, num); s := s + num;
		Console.WriteStr(s); Console.WriteLn
	END BenchM;

	PROCEDURE BenchN (nCars, nSteps: INTEGER);
	BEGIN
		BenchM(nCars, nSteps, 0, 40)
	END BenchN;


	PROCEDURE Bench*; BEGIN BenchN(5000, 1200) END Bench;
	PROCEDURE Bench1k*; BEGIN BenchN(1000, 1200) END Bench1k;
	PROCEDURE Bench20k*; BEGIN BenchN(20000, 600) END Bench20k;
	PROCEDURE Bench50k*; BEGIN BenchN(50000, 400) END Bench50k;
	PROCEDURE BenchW20k*; BEGIN BenchM(20000, 600, 0, 400) END BenchW20k;
	PROCEDURE BenchWMeso20k*; BEGIN BenchM(20000, 600, 1500, 400) END BenchWMeso20k;
	PROCEDURE BenchW50k*; BEGIN BenchM(50000, 400, 0, 400) END BenchW50k;
	PROCEDURE BenchWMeso50k*; BEGIN BenchM(50000, 400, 1500, 400) END BenchWMeso50k;
	PROCEDURE BenchW100k*; BEGIN BenchM(100000, 300, 0, 400) END BenchW100k;
	PROCEDURE BenchWMeso100k*; BEGIN BenchM(100000, 300, 1500, 400) END BenchWMeso100k;
	PROCEDURE Bench100*; BEGIN BenchN(100, 1200) END Bench100;
	PROCEDURE Bench100k*; BEGIN BenchN(100000, 300) END Bench100k;
	PROCEDURE BenchMeso5k*; BEGIN BenchM(5000, 1200, 1500, 40) END BenchMeso5k;
	PROCEDURE BenchMeso20k*; BEGIN BenchM(20000, 600, 1500, 40) END BenchMeso20k;
	PROCEDURE BenchMeso50k*; BEGIN BenchM(50000, 400, 1500, 40) END BenchMeso50k;
	PROCEDURE BenchMeso100k*; BEGIN BenchM(100000, 300, 1500, 40) END BenchMeso100k;

END Obx_devTraffic.
