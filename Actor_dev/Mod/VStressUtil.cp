MODULE Actor_devVStressUtil;
(** Помощники нагрузочных тестов нового ядра (ADR 0091, этап развязки): часы,
	резидентная память, ряд случайных чисел с зерном. Без старого ядра
	(ActorCore, ActorRun): только ActorVOs. Тесты модуля — Test*. *)

	IMPORT Kernel, Dialog, Os := ActorVOs, UnitAssert;

	CONST
		seed0* = 20261130;	(** зерно ряда Rand после загрузки модуля *)

	VAR seed: LONGINT;

	PROCEDURE Now* (): LONGINT;
	(** Пост: монотонные часы машины в наносекундах; одни для всех процессов. *)
		VAR t: LONGINT;
	BEGIN
		t := Os.hook.NowNs();
		IF t = 0 THEN RETURN Kernel.Time() * 1000000 END;
		RETURN t
	END Now;

	PROCEDURE RssKb* (): LONGINT;
	(** Пост: резидентная память процесса в КБ; 0 — платформа не отвечает. *)
	BEGIN
		RETURN Os.hook.RssKb()
	END RssKb;

	PROCEDURE SetSeed* (x: LONGINT);
	(** Пред: 0 < x < 2147483647 — 20. Пост: ряд Rand начат с x. *)
	BEGIN
		ASSERT((x > 0) & (x < 2147483647), 20);
		seed := x
	END SetSeed;

	PROCEDURE Rand* (k: INTEGER): INTEGER;
	(** Пред: k > 0. Пост: число из 0 .. k-1; ряд задан зерном (Лемер, множитель 48271). *)
	BEGIN
		seed := seed * 48271 MOD 2147483647;
		RETURN SHORT(seed MOD k)
	END Rand;

	(* --- тесты ------------------------------------------------------------------ *)

	PROCEDURE TestRandSeries*;
	(* ряд Лемера: тот же, что у прежних стрессов, — замеры сравнимы *)
		VAR a, b: INTEGER;
	BEGIN
		SetSeed(1);
		UnitAssert.EqualInt(48271, Rand(MAX(INTEGER)), "первое число от зерна 1");
		UnitAssert.EqualInt(182605794, Rand(MAX(INTEGER)), "второе число от зерна 1");
		SetSeed(seed0); a := Rand(1000); SetSeed(seed0); b := Rand(1000);
		UnitAssert.EqualInt(a, b, "одно зерно — один ряд");
		UnitAssert.True((a >= 0) & (a < 1000), "в пределах k")
	END TestRandSeries;

	PROCEDURE ZeroSeed;
	BEGIN
		SetSeed(0)
	END ZeroSeed;

	PROCEDURE TestSeedPrecondition*;
	BEGIN
		UnitAssert.Traps(ZeroSeed, "зерно 0 отвергается")
	END TestSeedPrecondition;

	PROCEDURE TestNowMonotonicRss*;
		VAR t0, t1: LONGINT; i, x: INTEGER;
	BEGIN
		t0 := Now(); x := 0; FOR i := 1 TO 1000000 DO x := (x + i) MOD 7 END; t1 := Now();
		UnitAssert.True((t0 > 0) & (t1 > t0), "часы идут вперёд");
		UnitAssert.True(RssKb() >= 0, "резидентная память не отрицательна");
		IF Dialog.platform = Dialog.linux THEN UnitAssert.True(RssKb() > 0, "резидентная память на Linux известна") END
	END TestNowMonotonicRss;

BEGIN
	seed := seed0
END Actor_devVStressUtil.
