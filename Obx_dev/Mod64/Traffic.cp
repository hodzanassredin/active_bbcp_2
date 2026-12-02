MODULE Obx_devTraffic;
(** Тесты ObxTraffic (машины-акторы на графе дорог Калуги, ADR 0071). SYSTEM — только чтобы прочитать переменную среды
	TRAFFIC_MUT (номер порчи ObxTraffic.mutations на весь прогон): проверка, что тесты порчу ловят.

	Инварианты: хеш детерминирован по зерну и не зависит от разбивки на Run; машины не наезжают друг на друга (порча 0:
	машина не тормозит — наездов больше нуля); светофоры держат: красный проезжают единицы (порча 2); вход на участок
	без места не допускается (порча 1); число машин на дорогах и в гаражах постоянно; участки копят время проезда, и
	маршрут обходит перегруженный участок (A* по текущим стоимостям); поездка Trip извне принимается. *)

	IMPORT SYSTEM, Services, Console, Strings, Libc := LinLibc, ActorV, UnitAssert, Map := ObxTrafficMap, T := ObxTraffic;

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
