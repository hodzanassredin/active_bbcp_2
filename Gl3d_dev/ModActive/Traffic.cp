MODULE Gl3d_devTraffic;
(** Тесты шага мира 3D-вида на рабочих нитях ActorV (Gl3dTraffic.StartThreads, ADR 0138). Окно не открывается: шаги
	заказывает Gl3dTraffic.Sim так же, как кадр, — неблокирующе (T.Launch), а затихание и вторая половина шага идут в T.Idle.

	Инварианты: хеш мира после K шагов одинаков при 1, 2 и 8 нитях и равен хешу блокирующего шага на нитях (T.StepPar) с тем
	же фокусом камеры; Sim не ждёт шага — пока нити считают, следующий вызов возвращает FALSE сразу; нитей ровно столько,
	сколько заказано. *)

	IMPORT Kernel, ActorV, UnitAssert, T := ObxTraffic, View := Gl3dTraffic, City := ObxCity, TC := ObxTrafficCity;

	CONST cars = 600; steps = 120; rsteps = 1440;

	PROCEDURE Teardown*;
	BEGIN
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

	PROCEDURE TestNoAllocsPerStepOnThreads*;
	(* Шаг мира на нитях без выделений из кучи (ADR 0148): 20 000 машин, первые 100 шагов, заказанных Sim (заказ, тишина,
		вторая половина, маршруты на нитях), — ни одного NEW. *)
		VAR a: LONGINT;
	BEGIN
		MakeN(20000, FALSE);
		UnitAssert.True(View.StartThreads(2), "нити запущены");
		View.SetSpeed(3);
		a := Kernel.AllocCount(); StepsBySim(100); a := Kernel.AllocCount() - a;
		UnitAssert.True(View.StartThreads(0), "нити остановлены");
		UnitAssert.EqualInt(0, SHORT(a), "выделений за 100 шагов на нитях")
	END TestNoAllocsPerStepOnThreads;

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

END Gl3d_devTraffic.
