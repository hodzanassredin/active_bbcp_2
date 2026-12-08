MODULE System_devLater;
(** Очереди Services при выгрузке модуля (очередь «Не сделано» п. 14, ADR 0119): действие DoLater и работа Post
	выгруженного модуля снимаются из очередей хуком выгрузки ядра (Kernel.AddUnloadHook), а не ждут своего срока. *)

	IMPORT Kernel, Services, H := System_devLaterHold, UnitAssert;

	CONST code = "System_devLaterCode";

	PROCEDURE Tombs (): INTEGER;
	(* записей мишени в modList с refcnt < 0 *)
		VAR m: Kernel.Module; n: INTEGER; s: Kernel.Name;
	BEGIN
		n := 0; m := Kernel.modList;
		WHILE m # NIL DO
			IF m.refcnt < 0 THEN Kernel.GetModName(m, s); IF s = code THEN INC(n) END END;
			m := m.next
		END;
		RETURN n
	END Tombs;

	PROCEDURE Cycle (later, post: BOOLEAN);
		VAR m: Kernel.Module;
	BEGIN
		H.later := later; H.post := post; H.ran := FALSE;
		m := Kernel.ThisMod(code);
		UnitAssert.True((m # NIL) & (m.refcnt = 0), "мишень загружена");
		Kernel.UnloadMod(m);
		UnitAssert.True(Kernel.ThisLoadedMod(code) = NIL, "мишень выгружена");
		H.later := FALSE; H.post := FALSE
	END Cycle;

	PROCEDURE ActionScenario;
	(* действие выгруженного модуля не держит его надгробие: оно снято из очереди *)
		VAR n0: INTEGER;
	BEGIN
		Kernel.Collect; n0 := Tombs();
		Cycle(TRUE, FALSE);
		Kernel.Collect;
		UnitAssert.True(Tombs() = n0, "действие выгруженного модуля снято из очереди (надгробие свободно)")
	END ActionScenario;

	PROCEDURE TestProcActionDropped*;
	BEGIN ActionScenario
	END TestProcActionDropped;

	PROCEDURE TestProcWorkDropped*;
	(** Работа Post выгруженного модуля снята: шаг главного цикла её не исполняет. *)
	BEGIN
		Cycle(FALSE, TRUE);
		Services.actionHook.Step;
		UnitAssert.True(~H.ran, "работа выгруженного модуля не исполнена")
	END TestProcWorkDropped;

	PROCEDURE Mark;
	BEGIN
		H.ran := TRUE
	END Mark;

	PROCEDURE TestProcLiveStays*;
	(** Положительный контроль: работа загруженного модуля исполняется, действие другого модуля в очереди остаётся. *)
	BEGIN
		H.ran := FALSE; H.post := FALSE; H.later := FALSE;
		Services.Post(Mark);
		Services.actionHook.Step;
		UnitAssert.True(H.ran, "работа живого модуля исполнена")
	END TestProcLiveStays;

	PROCEDURE TestProcMutKeepActions*;
	(** Порча Services.mutKeepActions (хук выгрузки не трогает действия) краснит ActionScenario. *)
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Services.mutations := {Services.mutKeepActions};
		ActionScenario;
		Services.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "действие, оставленное в очереди, ловится")
	END TestProcMutKeepActions;

END System_devLater.
