MODULE Gl3d_devTraffic;
(** Тесты шага мира 3D-вида на рабочих нитях ActorV (Gl3dTraffic.StartThreads, ADR 0138). Окно не открывается: шаги
	заказывает Gl3dTraffic.Sim так же, как кадр, — неблокирующе (T.Launch), а затихание и вторая половина шага идут в T.Idle.

	Инварианты: хеш мира после K шагов одинаков при 1, 2 и 8 нитях и равен хешу блокирующего шага на нитях (T.StepPar) с тем
	же фокусом камеры; Sim не ждёт шага — пока нити считают, следующий вызов возвращает FALSE сразу; нитей ровно столько,
	сколько заказано. *)

	IMPORT ActorV, UnitAssert, T := ObxTraffic, View := Gl3dTraffic;

	CONST cars = 600; steps = 120;

	PROCEDURE Teardown*;
	BEGIN
		IF ActorV.Workers() > 0 THEN UnitAssert.True(View.StartThreads(0), "нити остановлены") END
	END Teardown;

	PROCEDURE Make;
		VAR res: INTEGER;
	BEGIN
		T.SetBuses(TRUE); T.Init(cars, 5, res); UnitAssert.EqualInt(0, res, "мир создан")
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

END Gl3d_devTraffic.
