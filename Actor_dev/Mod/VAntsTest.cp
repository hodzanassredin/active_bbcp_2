MODULE Actor_devVAntsTest;
(** Тесты муравьёв на виртуальных акторах (Actor_devVAnts). SYSTEM — только
	чтобы прочитать переменные среды VANTS_MUT (номер порчи
	Actor_devVAnts.mutations) и VGRAIN_MUT (порча ActorVGrain.mutations) на
	весь прогон: проверка, что тесты порчу ловят. *)

	IMPORT SYSTEM, Kernel, Strings, Services, Libc := LinLibc, ActorV, VG := ActorVGrain, VJ := ActorVJournal,
		A := Actor_devVAnts, UnitAssert;

	CONST side = 64;

	VAR
		store: VJ.FileStore;
		storePath: ARRAY 64 OF CHAR;
		base: INTEGER;	(* у каждого теста свои номера муравьёв *)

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

	PROCEDURE Drain;
		VAR n: INTEGER;
	BEGIN
		n := ActorV.Run(-1)
	END Drain;

	PROCEDURE Setup*;
		VAR res: INTEGER;
	BEGIN
		Drain;
		A.mutations := EnvMut("VANTS_MUT"); VG.mutations := EnvMut("VGRAIN_MUT");
		IF A.kind = NIL THEN
			Strings.IntToString(Services.Ticks() MOD 1000000000, storePath);
			storePath := "vants-test-" + storePath + ".dat";
			VJ.Remove(storePath);
			store := VJ.OpenStore(storePath, res); ASSERT(res = VJ.ok, 100);
			A.Init(side, store, res); ASSERT(res = VG.ok, 101);
			base := 0
		END;
		A.Reset;
		INC(base, 100000)
	END Setup;

	PROCEDURE Teardown*;
		VAR n: INTEGER;
	BEGIN
		Drain;
		n := VG.Tick(A.kind, -1); Drain;	(* все выгружены: следующий тест — со своими *)
		A.mutations := {}; VG.mutations := {}
	END Teardown;

	PROCEDURE Go (ant: INTEGER);
		VAR m: A.Go; id: VG.Id;
	BEGIN
		A.Id(ant, id); UnitAssert.True(VG.Tell(id, m), "Go принят")
	END Go;

	PROCEDURE PutAnt (ant, x, y, carry: INTEGER);
		VAR m: A.Put; id: VG.Id;
	BEGIN
		m.x := x; m.y := y; m.carry := carry;
		A.Id(ant, id); UnitAssert.True(VG.Tell(id, m), "Put принят"); Drain
	END PutAnt;

	PROCEDURE Carrying (IN a: A.Ant): BOOLEAN;
	BEGIN
		RETURN 0 IN BITS(a.flags MOD 256)
	END Carrying;

	(* --- тесты ---------------------------------------------------------------------- *)

	PROCEDURE TestStateIsSmallAndPortable*;
		VAR a: A.Ant;
	BEGIN
		UnitAssert.True(A.kind # NIL, "вид зарегистрирован: в состоянии нет указателей, раскладка одна");
		UnitAssert.EqualInt(20, SIZE(A.Ant), "состояние муравья — 20 байт")
	END TestStateIsSmallAndPortable;

	PROCEDURE TestAntsWalkFetchAndCount*;
	(* 1000 муравьёв, 300 обходов на поле 64 x 64: все на поле, ходы и
	   принесённое сходятся с суммой по состояниям, еду носят. *)
		CONST n = 1000; rounds = 300;
		VAR r, k, up, outside: INTEGER; steps, got: LONGINT;
	BEGIN
		FOR r := 1 TO rounds DO k := A.Wake(base, base + n, r); A.Evaporate END;
		A.Sums(base, base + n, up, steps, got, outside);
		UnitAssert.EqualInt(n, up, "все подняты");
		UnitAssert.EqualInt(0, outside, "все на поле");
		UnitAssert.True(steps = LONG(n) * rounds, "ходов у муравьёв — по обходу на каждого");
		UnitAssert.True(A.moves = steps, "счётчик ходов модуля сходится с муравьями");
		UnitAssert.True(A.picked > n DIV 2, "еду берут");
		UnitAssert.True(A.brought > n DIV 4, "еду приносят");
		UnitAssert.True(got = A.brought, "принесённое сходится с муравьями");
		UnitAssert.EqualInt(0, SHORT(A.refused), "отказов нет")
	END TestAntsWalkFetchAndCount;

	PROCEDURE TestNestTakesFood*;
	(* муравей с ношей рядом с гнездом: доносит, ноша снимается, идёт за новой *)
		VAR i: INTEGER; a: A.Ant;
	BEGIN
		PutAnt(base, A.nest + 1, A.nest + 1, 1);
		i := 0;
		REPEAT Go(base); Drain; INC(i); UnitAssert.True(A.Look(base, a), "поднят") UNTIL (a.brought > 0) OR (i = 200);
		UnitAssert.EqualInt(1, a.brought, "донёс");
		UnitAssert.True(~Carrying(a), "в гнезде ноша снята")
	END TestNestTakesFood;

	PROCEDURE TestFoodPlaceGivesFood*;
		VAR i, x, y: INTEGER; a: A.Ant;
	BEGIN
		Go(base); Drain; UnitAssert.True(A.Look(base, a), "поднят");
		A.Place(a.place MOD 256, x, y);
		PutAnt(base, x + 2, y, 0);
		i := 0;
		REPEAT Go(base); Drain; INC(i); UnitAssert.True(A.Look(base, a), "поднят") UNTIL Carrying(a) OR (i = 200);
		UnitAssert.True(Carrying(a), "у места с едой взял ношу");
		UnitAssert.True(A.picked = 1, "взятие посчитано")
	END TestFoodPlaceGivesFood;

	PROCEDURE TestCarrierLeavesScent*;
		VAR a: A.Ant;
	BEGIN
		PutAnt(base, 5, 5, 1);
		UnitAssert.True(A.ScentTotal() = 0, "поле чистое");
		Go(base); Drain; UnitAssert.True(A.Look(base, a), "поднят");
		UnitAssert.EqualInt(A.deposit, A.Scent(a.x, a.y), "феромон в клетке хода");
		A.Evaporate;
		UnitAssert.EqualInt(A.deposit - 1, A.Scent(a.x, a.y), "испарение — на единицу")
	END TestCarrierLeavesScent;

	PROCEDURE TestScoutFollowsScent*;
		VAR d: INTEGER;
	BEGIN
		A.SetScent(11, 10, 50); A.SetScent(9, 9, 200);
		A.Sniff(10, 10, 2, d);
		UnitAssert.EqualInt(5, d, "к самому сильному соседу (-1, -1)");
		A.SetScent(11, 10, 0); A.SetScent(9, 9, 0);
		A.Sniff(10, 10, 11, d);
		UnitAssert.EqualInt(3, d, "без феромона — наугад")
	END TestScoutFollowsScent;

	PROCEDURE TestEdgeHoldsAnts*;
		VAR i, up, outside, bad: INTEGER; steps, got: LONGINT;
	BEGIN
		FOR i := 0 TO 3 DO PutAnt(base + i, (i MOD 2) * (side - 1), (i DIV 2) * (side - 1), i MOD 2) END;
		bad := 0;
		FOR i := 1 TO 300 DO
			up := A.Wake(base, base + 4, i);
			A.Sums(base, base + 4, up, steps, got, outside); INC(bad, outside)
		END;
		UnitAssert.EqualInt(0, bad, "углы не выпускают ни на ход")
	END TestEdgeHoldsAnts;

	PROCEDURE TestPassivatedAntsKeepStateOnDisk*;
	(* 500 муравьёв по 10 ходов, все выгружены в FileStore, следующий ход
	   поднимает их со счётчиками *)
		CONST n = 500;
		VAR r, k, up, outside: INTEGER; steps, got, l0: LONGINT;
	BEGIN
		FOR r := 1 TO 10 DO k := A.Wake(base, base + n, r) END;
		k := VG.Tick(A.kind, -1); Drain;
		UnitAssert.EqualInt(0, A.kind.active, "все выгружены");
		UnitAssert.True(store.count >= n, "снимки в файле");
		l0 := A.kind.loads;
		k := A.Wake(base, base + n, 11);
		UnitAssert.EqualInt(n, SHORT(A.kind.loads - l0), "подняты из снимков");
		A.Sums(base, base + n, up, steps, got, outside);
		UnitAssert.True(steps = 11 * n, "ходы до выгрузки сохранились")
	END TestPassivatedAntsKeepStateOnDisk;

	PROCEDURE TestNoAllocationsOnHotPath*;
		CONST n = 20000;
		VAR r, k: INTEGER; a0: LONGINT;
	BEGIN
		k := A.Wake(base, base + n, 0);
		a0 := Kernel.AllocCount();
		FOR r := 1 TO 10 DO k := A.Wake(base, base + n, r); A.Evaporate END;
		UnitAssert.EqualInt(0, SHORT(Kernel.AllocCount() - a0), "ход без выделений");
		UnitAssert.True(A.moves = LONG(n) * 11, "все ходы сделаны")
	END TestNoAllocationsOnHotPath;

	PROCEDURE TestZZRemoveStore*;
	BEGIN
		UnitAssert.EqualInt(0, A.kind.active, "все выгружены — файл можно убрать");
		store.Close; VJ.Remove(storePath)
	END TestZZRemoveStore;

END Actor_devVAntsTest.
