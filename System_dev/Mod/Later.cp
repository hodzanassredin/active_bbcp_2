MODULE System_devLater;
(** Правило очередей Services при выгрузке (ADR 0167, по Вирту: кто поставил, тот и снимает): модуль, поставивший
	действие DoLater или работу Post, снимает их в CLOSE. Ядро о очередях не знает; проверку держит тест —
	после выгрузки Services.Actions(mod) и Services.Posted(код mod) — 0. *)

	IMPORT SYSTEM, Kernel, Services, H := System_devLaterHold, UnitAssert;

	CONST good = "System_devLaterCode"; bad = "System_devLaterBad";

	PROCEDURE Tombs (IN name: ARRAY OF CHAR): INTEGER;
	(* записей мишени в modList с refcnt < 0 *)
		VAR m: Kernel.Module; n: INTEGER; s: Kernel.Name;
	BEGIN
		n := 0; m := Kernel.modList;
		WHILE m # NIL DO
			IF m.refcnt < 0 THEN Kernel.GetModName(m, s); IF s = name THEN INC(n) END END;
			m := m.next
		END;
		RETURN n
	END Tombs;

	PROCEDURE Cycle (IN name: ARRAY OF CHAR; later, post: BOOLEAN): INTEGER;
	(* загрузить мишень, выгрузить, вернуть число её записей в очередях после выгрузки *)
		VAR m: Kernel.Module; n: INTEGER; code: SYSTEM.ADDRESS; size: INTEGER;
	BEGIN
		H.later := later; H.post := post; H.ran := FALSE;
		m := Kernel.ThisMod(name);
		UnitAssert.True((m # NIL) & (m.refcnt = 0), "мишень загружена");
		code := m.code; size := m.csize;
		n := 0; IF later THEN INC(n) END; IF post THEN INC(n) END;
		UnitAssert.True(Services.Actions(m) + Services.Posted(code, size) = n, "мишень поставила свои записи");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(name) = NIL, "мишень выгружена");
		H.later := FALSE; H.post := FALSE;
		n := Services.Actions(m) + Services.Posted(code, size);
		RETURN n
	END Cycle;

	PROCEDURE TestProcCleanUnload*;
	(** Мишень по правилу: после выгрузки в очередях нет её записей, надгробие свободно, шаг цикла её код не зовёт. *)
		VAR n0: INTEGER;
	BEGIN
		Kernel.Collect; n0 := Tombs(good);
		UnitAssert.True(Cycle(good, TRUE, TRUE) = 0, "после выгрузки в очередях нет записей модуля");
		Services.actionHook.Step;
		UnitAssert.True(~H.ran, "код выгруженного модуля не исполнен");
		Kernel.Collect;
		UnitAssert.True(Tombs(good) = n0, "надгробие свободно")
	END TestProcCleanUnload;

	PROCEDURE TestProcViolationCaught*;
	(** Нарушитель (без CLOSE): проверка теста видит его действие и работу в очередях после выгрузки. Тест снимает их
		сам, иначе шаг цикла позвал бы освобождённый код работы. *)
		VAR n: INTEGER;
	BEGIN
		H.act := NIL; H.work := NIL;
		n := Cycle(bad, TRUE, TRUE);
		UnitAssert.True(n = 2, "нарушение правила ловится: записи выгруженного модуля в очередях");
		Services.RemoveAction(H.act); Services.RemovePosted(H.work); H.act := NIL; H.work := NIL;
		Services.actionHook.Step;
		UnitAssert.True(~H.ran, "снятая работа не исполнена")
	END TestProcViolationCaught;

	PROCEDURE Mark;
	BEGIN
		H.ran := TRUE
	END Mark;

	PROCEDURE TestProcLiveStays*;
	(** Положительный контроль: работа загруженного модуля исполняется; RemovePosted снимает только свою работу. *)
	BEGIN
		H.ran := FALSE; H.post := FALSE; H.later := FALSE;
		Services.Post(Mark);
		Services.actionHook.Step;
		UnitAssert.True(H.ran, "работа живого модуля исполнена");
		H.ran := FALSE;
		Services.Post(Mark); Services.RemovePosted(Mark);
		Services.actionHook.Step;
		UnitAssert.True(~H.ran, "снятая работа не исполнена")
	END TestProcLiveStays;

END System_devLater.
