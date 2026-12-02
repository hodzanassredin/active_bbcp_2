MODULE Obx_devTraffic;
(** Тесты ObxTraffic (машины-акторы на графе дорог Калуги, ADR 0071). SYSTEM — только чтобы прочитать переменную среды
	TRAFFIC_MUT (номер порчи ObxTraffic.mutations на весь прогон): проверка, что тесты порчу ловят.

	Инварианты: хеш детерминирован по зерну и не зависит от разбивки на Run; машины не наезжают друг на друга (порча 0:
	машина не тормозит — наездов больше нуля); светофоры держат: красный проезжают единицы (порча 2); вход на участок
	без места не допускается (порча 1); число машин на дорогах и в гаражах постоянно; участки копят время проезда, и
	маршрут обходит перегруженный участок (A* по текущим стоимостям); поездка Trip извне принимается. *)

	IMPORT SYSTEM, Services, Console, Strings, Libc := LinLibc, ActorV, UnitAssert, Map := ObxTrafficMap, Dem := ObxTrafficDem, Bld := ObxTrafficBld, Lc := ObxTrafficLc, T := ObxTraffic;

	CONST cars = 600; steps = 480;	(* 480 шагов = 2 минуты модельного времени *)

	PROCEDURE EnvMut (IN name: ARRAY OF SHORTCHAR): SET;
		VAR p: Libc.PtrSTR; s: ARRAY 16 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		s := name$;
		p := Libc.getenv(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(s)));
		IF p = NIL THEN RETURN {} END;
		n := 0; i := 0;
		WHILE (p[i] >= "0") & (p[i] <= "9") DO n := n * 10 + ORD(p[i]) - ORD("0"); INC(i) END;
		IF i = 0 THEN RETURN {} END;
		RETURN {n}
	END EnvMut;

	PROCEDURE Setup*;
	BEGIN
		T.mutations := EnvMut("TRAFFIC_MUT")
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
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
		VAR h1, h2: LONGINT; res, i, before, cells: INTEGER; saved: POINTER TO ARRAY OF INTEGER; tmpName: ARRAY 40 OF SHORTCHAR;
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
		tmpName := "obx-traffic-profile.test"; res := Libc.remove(SYSTEM.VAL(Libc.PtrSTR, SYSTEM.ADR(tmpName)));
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

	PROCEDURE PrintHash*;
		VAR num: ARRAY 24 OF CHAR;
	BEGIN
		Make(cars, 5); Run(steps); Strings.IntToString(T.Hash(), num); Console.WriteStr("hash " + num); Console.WriteLn
	END PrintHash;

	PROCEDURE BenchN (nCars, nSteps: INTEGER);
		VAR t0, t1: LONGINT; res: INTEGER; s: ARRAY 400 OF CHAR; num: ARRAY 24 OF CHAR; sec: REAL;
	BEGIN
		T.Init(nCars, 1, res);
		Run(40);
		t0 := Services.Ticks(); Run(nSteps); t1 := Services.Ticks();
		sec := (t1 - t0) / 1000.0;
		s := "ObxTraffic.Bench: машин "; Strings.IntToString(nCars, num); s := s + num;
		s := s + ", на дорогах "; Strings.IntToString(T.onRoad, num); s := s + num;
		s := s + ", шагов "; Strings.IntToString(nSteps, num); s := s + num;
		s := s + ", шагов/с "; Strings.IntToString(ENTIER(nSteps / sec), num); s := s + num;
		s := s + ", наездов "; Strings.IntToString(T.collisions, num); s := s + num;
		s := s + ", поездок "; Strings.IntToString(T.trips, num); s := s + num;
		s := s + ", перекрёстков со светофором проехано "; Strings.IntToString(T.crossings, num); s := s + num;
		s := s + ", на красный "; Strings.IntToString(T.redRuns, num); s := s + num;
		s := s + ", средняя скорость км/ч "; Strings.IntToString(T.MeanSpeed() * 36 DIV 10000, num); s := s + num;
		s := s + ", наименьший зазор мм "; Strings.IntToString(T.minGap, num); s := s + num;
		Console.WriteStr(s); Console.WriteLn
	END BenchN;

	PROCEDURE Bench*; BEGIN BenchN(5000, 1200) END Bench;
	PROCEDURE Bench1k*; BEGIN BenchN(1000, 1200) END Bench1k;
	PROCEDURE Bench20k*; BEGIN BenchN(20000, 600) END Bench20k;

END Obx_devTraffic.
