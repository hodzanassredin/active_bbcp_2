MODULE Gl3d_devTraffic;
(** Тесты шага мира 3D-вида на рабочих нитях ActorV (Gl3dTraffic.StartThreads, ADR 0138). Окно не открывается: шаги
	заказывает Gl3dTraffic.Sim так же, как кадр, — неблокирующе (T.Launch), а затихание и вторая половина шага идут в T.Idle.

	Инварианты: хеш мира после K шагов одинаков при 1, 2 и 8 нитях и равен хешу блокирующего шага на нитях (T.StepPar) с тем
	же фокусом камеры; Sim не ждёт шага — пока нити считают, следующий вызов возвращает FALSE сразу; нитей ровно столько,
	сколько заказано. *)

	IMPORT Kernel, Services, ActorV, UnitAssert, T := ObxTraffic, View := Gl3dTraffic, City := ObxCity, TC := ObxTrafficCity;

	CONST cars = 600; steps = 120; rsteps = 1440; wsteps = 14400 + 1440; pauseMs = 50;	(* окно: от 7:00 через границу 8:00 и утренние поездки *)

	PROCEDURE Teardown*;
	BEGIN
		T.mutations := {}; TC.mutations := {};
		IF ActorV.Workers() > 0 THEN UnitAssert.True(View.StartThreads(0), "нити остановлены") END;
		IF T.driver # NIL THEN TC.Close; City.Close({}) END
	END Teardown;

	PROCEDURE MakeN (n: INTEGER; buses: BOOLEAN);
		VAR res: INTEGER;
	BEGIN
		T.SetBuses(buses); T.Init(n, 5, res); UnitAssert.EqualInt(0, res, "мир создан")
	END MakeN;

	PROCEDURE Make;
	BEGIN
		MakeN(cars, TRUE)
	END Make;

	PROCEDURE BySim (n: INTEGER; OUT busy: INTEGER): LONGINT;
	(* K шагов, заказанных Sim (как из кадра), на n нитях; busy — вызовов Sim, вернувших FALSE, пока шаг считался. *)
		VAR k: INTEGER; h: LONGINT;
	BEGIN
		Make; busy := 0;
		UnitAssert.True(View.StartThreads(n), "нити запущены");
		UnitAssert.EqualInt(n, ActorV.Workers(), "нитей столько, сколько заказано");
		UnitAssert.EqualInt(n, View.threads, "вид знает число нитей");
		View.SetSpeed(3); k := 0;
		WHILE k < steps DO
			IF View.Sim(0.25, TRUE) THEN INC(k) ELSE INC(busy) END
		END;
		WHILE ~T.Idle() DO END;
		h := T.Hash();
		UnitAssert.True(View.StartThreads(0), "нити остановлены");
		UnitAssert.EqualInt(0, View.threads, "вид без нитей");
		RETURN h
	END BySim;

	PROCEDURE TestSimSameHashAnyThreads*;
		VAR h1, h2, h8, hp: LONGINT; i, busy: INTEGER;
	BEGIN
		h1 := BySim(1, busy); h2 := BySim(2, busy); h8 := BySim(8, busy);
		UnitAssert.EqualInt(SHORT(h1), SHORT(h2), "хеш при 2 нитях тот же, что при одной");
		UnitAssert.EqualInt(SHORT(h1), SHORT(h8), "хеш при 8 нитях тот же, что при одной");
		Make; UnitAssert.True(T.StartThreads(2), "нити запущены"); T.SetFocus(0, 0);
		FOR i := 1 TO steps DO T.StepPar END;
		hp := T.Hash(); UnitAssert.True(T.StartThreads(0), "нити остановлены");
		UnitAssert.EqualInt(SHORT(hp), SHORT(h1), "Sim на нитях даёт тот же мир, что блокирующий шаг на нитях");
		UnitAssert.True(T.tick > 0, "мир шёл")
	END TestSimSameHashAnyThreads;

	PROCEDURE TestSimDoesNotWait*;
	(* Пока шаг на нитях не закончен, Sim возвращается без шага: за K шагов хотя бы раз застали мир в работе. *)
		VAR h: LONGINT; busy: INTEGER;
	BEGIN
		h := BySim(2, busy);
		UnitAssert.True(busy > 0, "Sim не ждал шага")
	END TestSimDoesNotWait;

	PROCEDURE StepsBySim (k: INTEGER);
	(* k шагов, заказанных Sim; затем тишина и вторая половина шага. *)
	BEGIN
		WHILE k > 0 DO IF View.Sim(0.25, TRUE) THEN DEC(k) END END;
		WHILE ~T.Idle() DO END
	END StepsBySim;

	PROCEDURE AllocsOnThreads (n, k: INTEGER; buses: BOOLEAN): LONGINT;
	(* Выделений из кучи (Kernel.AllocCount: главная и рабочие нити) за k шагов, заказанных Sim, на n нитях; 20 000 машин. *)
		VAR a: LONGINT;
	BEGIN
		MakeN(20000, buses);
		UnitAssert.True(View.StartThreads(n), "нити запущены");
		UnitAssert.EqualInt(n, ActorV.Workers(), "рабочих нитей столько, сколько заказано");
		View.SetSpeed(3);
		a := Kernel.AllocCount(); StepsBySim(k); a := Kernel.AllocCount() - a;
		UnitAssert.True(View.StartThreads(0), "нити остановлены");
		RETURN a
	END AllocsOnThreads;

	PROCEDURE TestNoAllocsPerStepOnThreads*;
	(* Шаг мира на нитях без выделений из кучи (ADR 0148, пункт 52 очереди): 20 000 машин, 300 шагов, заказанных Sim (заказ,
		тишина, вторая половина, маршруты на нитях), на 2 и на 8 нитях, без автобусов и с автобусами, — ни одного NEW. *)
	BEGIN
		UnitAssert.EqualInt(0, SHORT(AllocsOnThreads(2, 300, FALSE)), "выделений за 300 шагов на 2 нитях");
		UnitAssert.EqualInt(0, SHORT(AllocsOnThreads(8, 300, FALSE)), "выделений за 300 шагов на 8 нитях");
		UnitAssert.EqualInt(0, SHORT(AllocsOnThreads(8, 300, TRUE)), "выделений за 300 шагов на 8 нитях с автобусами")
	END TestNoAllocsPerStepOnThreads;

	PROCEDURE TestAllocOnThreadsIsCounted*;
	(* Счётчик видит выделение на рабочей нити: порча T.mutAllocStep (NEW в шаге машины на нити) — выделений не меньше числа
		шагов. Без этого «0 выделений» выше мог бы значить «счётчик не видит нитей». *)
		VAR a: LONGINT;
	BEGIN
		T.mutations := {T.mutAllocStep}; a := AllocsOnThreads(8, 20, FALSE); T.mutations := {};
		UnitAssert.True(a >= 20, "выделения шага на нитях посчитаны")
	END TestAllocOnThreadsIsCounted;

	PROCEDURE TestOrderForOnThreadsAtOnce*;
	(* Заказ поездки на нитях (ADR 0148): машина принимает поездку до возврата OrderFor, а не письмом рабочей нити — иначе часы
		следующего шага могли бы прочесть её срок раньше. *)
		VAR res, i: INTEGER; ok: BOOLEAN;
	BEGIN
		T.SetBuses(FALSE); T.InitExternal(cars, 5, res); UnitAssert.EqualInt(0, res, "мир создан");
		UnitAssert.True(View.StartThreads(2), "нити запущены");
		FOR i := 0 TO 49 DO
			ok := T.OrderFor(i, i, 0, 1, T.tick + 1 + i);
			UnitAssert.EqualInt(T.tick + 1 + i, T.cWake[i], "срок принят сразу")
		END;
		UnitAssert.True(View.StartThreads(0), "нити остановлены")
	END TestOrderForOnThreadsAtOnce;

	PROCEDURE ByResidents (n: INTEGER; OUT hours, ordered, arrived: INTEGER): LONGINT;
	(* Жители (кусок карты, 1500 машин): 07:59, затем rsteps шагов, заказанных Sim (как из кадра), на n нитях — через границу
		часа 8:00 и минут с прибытиями. *)
		VAR res: INTEGER; h: LONGINT;
	BEGIN
		TC.Open(7, 5, 1500, 2, 3, 400, res); UnitAssert.EqualInt(0, res, "мир жителей создан");
		TC.Prepare(8, 240);
		IF ~View.StartThreads(n) THEN UnitAssert.True(FALSE, "нити с жителями запущены"); TC.Close; City.Close({}); RETURN -1 END;
		UnitAssert.EqualInt(n, ActorV.Workers(), "нитей столько, сколько заказано");
		View.SetSpeed(3); StepsBySim(rsteps);
		UnitAssert.EqualInt(n, ActorV.Workers(), "нити снова работают после границы");
		UnitAssert.True(View.StartThreads(0), "нити остановлены");	(* сверка жителей (Audit) — письмами, последовательно *)
		h := TC.Hash(); hours := TC.hours; ordered := TC.ordered; arrived := TC.arrived;
		TC.Close; City.Close({});
		RETURN h
	END ByResidents;

	PROCEDURE TestResidentsSameHashAnyThreads*;
	(* Нити вместе с жителями (ADR 0148): граница часа и минуты — на тишине, работа города последовательно; хеш мира жителей при
		1, 2 и 8 нитях одинаков. *)
		VAR h1, h2, h8: LONGINT; hr, or, ar, hr2, or2, ar2: INTEGER;
	BEGIN
		h1 := ByResidents(1, hr, or, ar);
		IF h1 < 0 THEN RETURN END;
		UnitAssert.EqualInt(8, hr, "граница часа 8:00 пройдена");
		UnitAssert.True(or > 0, "поездки заказаны");
		UnitAssert.True(ar > 0, "поездки приехали");
		h2 := ByResidents(2, hr2, or2, ar2);
		UnitAssert.EqualInt(SHORT(h1), SHORT(h2), "хеш жителей при 2 нитях тот же, что при одной");
		UnitAssert.EqualInt(or, or2, "заказов столько же");
		h8 := ByResidents(8, hr2, or2, ar2);
		UnitAssert.EqualInt(SHORT(h1), SHORT(h8), "хеш жителей при 8 нитях тот же, что при одной");
		UnitAssert.EqualInt(ar, ar2, "приездов столько же")
	END TestResidentsSameHashAnyThreads;

	PROCEDURE StepsExec (k: INTEGER);
	(* Как StepsBySim, но без нитей письма разбирает исполнитель (в окне — Attach): ActorV.Run после каждого вызова Sim. Вызовов
		Sim не больше k * 100: мир встал — выход, а не зависание теста (проверку делает вызывающий по T.tick). *)
		VAR r, calls: INTEGER;
	BEGIN
		calls := k * 100;
		WHILE (k > 0) & (calls > 0) DO
			IF View.Sim(0.25, TRUE) THEN DEC(k) END;
			DEC(calls);
			IF ActorV.Workers() = 0 THEN r := ActorV.Run(-1) END
		END;
		calls := 1000000;
		WHILE ~T.Idle() & (calls > 0) DO DEC(calls); IF ActorV.Workers() = 0 THEN r := ActorV.Run(-1) END END
	END StepsExec;

	PROCEDURE ByWindow (n: INTEGER; OUT ordered: INTEGER): LONGINT;
	(* Путь окна Gl3dTrafficGui.Residents (ADR 0160): автобусы и пешеходы включены, Prepare(START = 7, 0) — мир ровно на границе
		часа 7:00, затем нити и шаги, заказанные Sim (как из кадра), через границу часа 8:00 и минуты с прибытиями. *)
		VAR res: INTEGER; h: LONGINT;
	BEGIN
		TC.SetPopScale(100); TC.Transit(TRUE); TC.SetShares(600, 300, 500, 1200);
		TC.Open(7, 5, 1500, 2, 3, 400, res); UnitAssert.EqualInt(0, res, "мир жителей создан");
		TC.Prepare(7, 0);
		UnitAssert.EqualInt(0, ActorV.InFlight(), "после Prepare писем в пути нет (Пред StartThreads)");
		IF ~View.StartThreads(n) THEN UnitAssert.True(FALSE, "нити в пути окна запущены"); TC.Close; City.Close({}); RETURN -1 END;
		UnitAssert.EqualInt(n, ActorV.Workers(), "нитей в пути окна столько, сколько заказано");
		View.SetSpeed(3); StepsBySim(wsteps);
		UnitAssert.EqualInt(n, ActorV.Workers(), "нити окна работают после границы часа и минут");
		UnitAssert.EqualInt(n, View.threads, "вид окна знает число нитей");
		UnitAssert.True(View.StartThreads(0), "нити остановлены");
		h := TC.Hash(); ordered := TC.ordered;
		TC.Close; City.Close({}); TC.Transit(FALSE);
		RETURN h
	END ByWindow;

	PROCEDURE TestWindowResidentsThreads*;
	(* Нити в пути окна с жителями: при 1 и 8 нитях рабочих нитей столько, сколько заказано, и хеш мира один. *)
		VAR h1, h8: LONGINT; o1, o8: INTEGER;
	BEGIN
		h1 := ByWindow(1, o1); IF h1 < 0 THEN RETURN END;
		UnitAssert.True(o1 > 0, "поездки заказаны");
		h8 := ByWindow(8, o8);
		UnitAssert.EqualInt(SHORT(h1), SHORT(h8), "хеш окна при 8 нитях тот же, что при одной");
		UnitAssert.EqualInt(o1, o8, "заказов столько же")
	END TestWindowResidentsThreads;

	PROCEDURE TestWindowResumeRefused*;
	(* Нити не запустились снова после паузы границы часа (порча T.mutNoResume — как отказ ActorV.StartWorkers): вид знает, что
		нитей нет (threads = 0, отказ в Log), и мир идёт дальше последовательно: границы минут с прибытиями (ADR 0160). *)
		VAR res, t0: INTEGER;
	BEGIN
		TC.SetPopScale(100); TC.Transit(TRUE); TC.SetShares(600, 300, 500, 1200);
		TC.Open(7, 5, 1500, 2, 3, 400, res); UnitAssert.EqualInt(0, res, "мир жителей создан");
		TC.Prepare(7, 0);
		UnitAssert.True(View.StartThreads(8), "нити запущены");
		T.mutations := {T.mutNoResume}; t0 := T.tick;
		View.SetSpeed(3); StepsExec(rsteps);
		T.mutations := {};
		UnitAssert.EqualInt(0, ActorV.Workers(), "нитей нет после отказа");
		UnitAssert.EqualInt(0, View.threads, "вид знает, что нитей нет");
		UnitAssert.True(T.tick >= t0 + rsteps, "мир идёт дальше последовательно");
		TC.Close; City.Close({}); TC.Transit(FALSE)
	END TestWindowResumeRefused;

	PROCEDURE ByHour (n, half: INTEGER; whole: BOOLEAN; OUT ordered, worst: INTEGER): LONGINT;
	(* Граница часа на нитях (ADR 0178): кусок карты 2 * half м, 07:59, шаги из Sim (как из кадра) на n нитях через 8:00; whole —
		порча TC.mutWholeBoundary (граница целиком, как до 0178). worst — наибольший вызов Sim, мс. *)
		VAR res, k: INTEGER; h, t0, d: LONGINT;
	BEGIN
		TC.mutations := {}; IF whole THEN TC.mutations := {TC.mutWholeBoundary} END;
		TC.Open(7, 5, 3000, 2, 3, half, res); UnitAssert.EqualInt(0, res, "мир жителей создан");
		TC.Prepare(8, 240);
		IF ~View.StartThreads(n) THEN UnitAssert.True(FALSE, "нити с жителями запущены"); TC.Close; City.Close({}); RETURN -1 END;
		View.SetSpeed(3); k := rsteps; worst := 0;
		WHILE k > 0 DO
			t0 := Services.Ticks();
			IF View.Sim(0.25, TRUE) THEN DEC(k) END;
			d := Services.Ticks() - t0; IF d > worst THEN worst := SHORT(d) END
		END;
		WHILE ~T.Idle() DO END;
		UnitAssert.EqualInt(n, ActorV.Workers(), "нити снова работают после границы");
		UnitAssert.EqualInt(8, TC.hours, "граница часа 8:00 пройдена");
		UnitAssert.True(View.StartThreads(0), "нити остановлены");
		h := TC.Hash(); ordered := TC.ordered;
		TC.Close; City.Close({}); TC.mutations := {};
		RETURN h
	END ByHour;

	PROCEDURE TestHourPiecesSameHash*;
	(* Граница часа кусками даёт тот же мир, что граница целиком (прежнее поведение, порча mutWholeBoundary), при 1 и 8 нитях. *)
		VAR hw, h1, h8: LONGINT; ow, o1, o8, w: INTEGER;
	BEGIN
		hw := ByHour(8, 1500, TRUE, ow, w); IF hw < 0 THEN RETURN END;
		UnitAssert.True(ow > 0, "поездки заказаны");
		h1 := ByHour(1, 1500, FALSE, o1, w);
		UnitAssert.EqualInt(SHORT(hw), SHORT(h1), "хеш кусками при 1 нити тот же, что у границы целиком");
		UnitAssert.EqualInt(ow, o1, "заказов столько же (1 нить)");
		h8 := ByHour(8, 1500, FALSE, o8, w);
		UnitAssert.EqualInt(SHORT(hw), SHORT(h8), "хеш кусками при 8 нитях тот же, что у границы целиком");
		UnitAssert.EqualInt(ow, o8, "заказов столько же (8 нитей)")
	END TestHourPiecesSameHash;

	PROCEDURE TestHourPauseShort*;
	(* Граница часа на нитях не держит кадр (ADR 0178): кусок карты 6 км, наибольший вызов Sim через 8:00
		короче pauseMs (кусками — 7–15 мс под нагрузкой; целиком — 350 мс). Порча mutWholeBoundary — красный. *)
		VAR h: LONGINT; o, w: INTEGER;
	BEGIN
		h := ByHour(8, 3000, FALSE, o, w); IF h < 0 THEN RETURN END;
		UnitAssert.True(w < pauseMs, "граница часа кусками: наибольший вызов Sim короче порога")
	END TestHourPauseShort;

	PROCEDURE TestWholeHourPauseLong*;
	(* Проверка замера TestHourPauseShort: та же граница целиком (порча mutWholeBoundary, поведение до ADR 0178) длиннее порога. *)
		VAR h: LONGINT; o, w: INTEGER;
	BEGIN
		h := ByHour(8, 3000, TRUE, o, w); IF h < 0 THEN RETURN END;
		UnitAssert.True(w >= pauseMs, "граница целиком держит вызов Sim дольше порога")
	END TestWholeHourPauseLong;

END Gl3d_devTraffic.
