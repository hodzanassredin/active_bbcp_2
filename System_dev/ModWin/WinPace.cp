MODULE System_devWinPace;
(** Тесты WinPace (ADR 0127) — ожидание главного цикла Windows с точностью до срока Services под wine: правило Plan (чистая
	таблица), возврат в срок вместо сердцебиения 50 мс, сообщение раньше срока, WM_QUIT, порча «ожидание на срок не ставится»
	обязана замедлить пробуждение до сердцебиения. Экран не нужен: используется очередь сообщений потока. *)

	IMPORT SYSTEM, WinApi, WinPace, Services, Loop, Dialog, UnitAssert;

	PROCEDURE TestPlan*;
	BEGIN
		UnitAssert.EqualInt(WinPace.block, SHORT(WinPace.Plan(50, 50, 100, 0)), "quantum = idle: блокирующе");
		UnitAssert.EqualInt(WinPace.block, SHORT(WinPace.Plan(10, 50, -1, 0)), "срока нет: блокирующе");
		UnitAssert.EqualInt(0, SHORT(WinPace.Plan(1, 50, 100, 100)), "срок наступил: без ожидания");
		UnitAssert.EqualInt(0, SHORT(WinPace.Plan(1, 50, 90, 100)), "срок прошёл: без ожидания");
		UnitAssert.EqualInt(16, SHORT(WinPace.Plan(1, 50, 116, 100)), "срок через 16 мс: ждать 16");
		UnitAssert.EqualInt(49, SHORT(WinPace.Plan(1, 50, 149, 100)), "срок через 49 мс: ждать 49");
		UnitAssert.EqualInt(WinPace.block, SHORT(WinPace.Plan(1, 50, 150, 100)), "срок через idlePeriod: блокирующе")
	END TestPlan;

	PROCEDURE Setup*;
	BEGIN
		WinPace.Mutate(FALSE)
	END Setup;

	PROCEDURE Teardown*;
	BEGIN
		WinPace.Mutate(FALSE); Loop.quantum := Dialog.idlePeriod
	END Teardown;

	PROCEDURE Drain;
		VAR m: WinApi.MSG;
	BEGIN
		WHILE WinApi.PeekMessageW(m, 0, 0, 0, WinApi.PM_REMOVE) # 0 DO END
	END Drain;

	PROCEDURE Wait (deadlineMs: INTEGER; OUT res: INTEGER; OUT elapsed: INTEGER);
		VAR m: WinApi.MSG; t0: LONGINT;
	BEGIN
		Drain;
		t0 := Services.Ticks();
		res := WinPace.Await(t0 + deadlineMs, m);
		elapsed := SHORT(Services.Ticks() - t0)
	END Wait;

	PROCEDURE TestProcWakesAtDeadline*;
		VAR res, el: INTEGER;
	BEGIN
		Loop.quantum := 1;
		(* таймера сердцебиения (WinInit: SetTimer на idlePeriod) нет: вернуться раньше 50 мс может только ожидание на срок *)
		Wait(16, res, el);
		UnitAssert.EqualInt(WinPace.nothing, res, "в срок: сообщений нет");
		UnitAssert.True((el >= 12) & (el <= 40), "пробуждение в срок 16 мс, а не на сердцебиении 50 мс")
	END TestProcWakesAtDeadline;

	PROCEDURE TestProcMutationWaitsForHeartbeat*;
		VAR res, el: INTEGER; id: SYSTEM.ADDRESS;
	BEGIN
		Loop.quantum := 1; WinPace.Mutate(TRUE);
		id := WinApi.SetTimer(0, 1, Dialog.idlePeriod, NIL);
		Wait(16, res, el);
		UnitAssert.True(id # 0, "таймер сердцебиения поставлен");
		UnitAssert.True(WinApi.KillTimer(0, id) # 0, "таймер снят");
		UnitAssert.EqualInt(WinPace.message, res, "порча: Next ждал сообщение сердцебиения");
		UnitAssert.True(el >= 40, "порча: пробуждение только на сердцебиении")
	END TestProcMutationWaitsForHeartbeat;

	PROCEDURE TestProcMessageBeforeDeadline*;
		VAR m: WinApi.MSG; res: INTEGER; t0: LONGINT;
	BEGIN
		Loop.quantum := 1; Drain;
		UnitAssert.True(WinApi.PostThreadMessageW(WinApi.GetCurrentThreadId(), WinApi.WM_USER, 0, 0) # 0, "сообщение отправлено");
		t0 := Services.Ticks(); res := WinPace.Await(t0 + 40, m);
		UnitAssert.EqualInt(WinPace.message, res, "сообщение, а не срок");
		UnitAssert.EqualInt(WinApi.WM_USER, m.message, "то самое сообщение");
		UnitAssert.True(Services.Ticks() - t0 < 25, "сообщение раньше срока 40 мс")
	END TestProcMessageBeforeDeadline;

	PROCEDURE TestProcQuitMessage*;
		VAR m: WinApi.MSG; res: INTEGER;
	BEGIN
		Loop.quantum := 1; Drain;
		WinApi.PostQuitMessage(3);
		res := WinPace.Await(Services.Ticks() - 1, m);	(* срок прошёл: путь без ожидания, WM_QUIT берётся PeekMessageW *)
		UnitAssert.EqualInt(WinPace.quit, res, "WM_QUIT — quit");
		UnitAssert.EqualInt(3, SHORT(m.wParam), "код выхода")
	END TestProcQuitMessage;

	PROCEDURE TestProcBlockingModeUnchanged*;
		VAR m: WinApi.MSG; res: INTEGER;
	BEGIN
		Loop.quantum := Dialog.idlePeriod; Drain;
		UnitAssert.True(WinApi.PostThreadMessageW(WinApi.GetCurrentThreadId(), WinApi.WM_USER, 0, 0) # 0, "сообщение отправлено");
		res := WinPace.Await(Services.Ticks() + 10, m);
		UnitAssert.EqualInt(WinPace.message, res, "обычный режим: сообщение через GetMessageW")
	END TestProcBlockingModeUnchanged;

END System_devWinPace.
