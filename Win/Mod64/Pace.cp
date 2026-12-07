MODULE WinPace;
(**
	Ожидание главного цикла Windows с точностью до срока (ADR 0127; то же, что LinPace для GTK, ADR 0069).

	Цикл WinInit ждал сообщение блокирующе (GetMessageW), а будил его только таймер потока на Dialog.idlePeriod (50 мс):
	действие Services с notBefore ближе чем через 50 мс выполнялось на следующем «ударе» — исполнитель ActorV, акторы и
	демо в окне упирались в 20 порций в секунду. Next заменяет GetMessageW в WinInit.WinStep. Правило (Plan):
	  - Loop.quantum не ниже Dialog.idlePeriod (обычный режим): ждём сообщение блокирующе, как раньше;
	  - Loop.quantum ниже idlePeriod (его держит исполнитель ActorV, пока у него работа или срок ближе 100 мс): срок
	    ближайшего действия Services.NextDeadline. Срок наступил — сообщения берутся без ожидания (PeekMessageW), цикл тут
	    же выполняет действие, не чаще quantum; срок впереди, но ближе idlePeriod — MsgWaitForMultipleObjects ждёт
	    сообщение не дольше остатка и возвращается точно в срок; срока нет или он дальше idlePeriod — как в обычном режиме.
	Таймера не нужно: ожидание само ограничено остатком, поэтому ни g_timeout_add-подобных источников, ни снятия не бывает.
	Письмо актору из чужой нити (Services.Wake) здесь не рассматривается: ActorV однонитевой в окне.

	Порча (только для tools/test-win64.sh): параметр командной строки --PACE_MUT=1 или Mutate(TRUE) —
	«ожидание на срок не ставится», цикл просыпается только на сердцебиение idlePeriod.
**)

	IMPORT SYSTEM, WinApi, Services, Loop, Dialog;

	CONST
		(** Результат Next: как у GetMessageW (> 0 — сообщение, 0 — WM_QUIT, < 0 — отказ) плюс «сообщений нет». *)
		message* = 1; quit* = 0; failed* = -1; nothing* = 2;
		block* = -1;	(* результат Plan: ждать сообщение блокирующе *)
		allInput = 4FFH;	(* QS_ALLINPUT *)

	VAR
		mut: INTEGER;	(* 0 — параметр не читали, 1 — порчи нет, 2 — порча *)

	PROCEDURE Mutate* (on: BOOLEAN);
	(** Порча для проверки (см. описание модуля); тест снимает её Mutate(FALSE). *)
	BEGIN
		IF on THEN mut := 2 ELSE mut := 1 END
	END Mutate;

	PROCEDURE Mutated (): BOOLEAN;
		VAR s: ARRAY 8 OF CHAR; res: INTEGER;
	BEGIN
		IF mut = 0 THEN
			Dialog.GetPar("PACE_MUT", s, res);
			IF (res = 0) & (s = "1") THEN mut := 2 ELSE mut := 1 END
		END;
		RETURN mut = 2
	END Mutated;

	PROCEDURE Plan* (quantum, idlePeriod, deadline, now: LONGINT): LONGINT;
	(** Сколько ждать сообщение: block — блокирующе; 0 — не ждать; n > 0 — не дольше n мс. deadline < 0 — срока нет. *)
	BEGIN
		IF (quantum >= idlePeriod) OR (deadline < 0) THEN RETURN block END;
		IF deadline <= now THEN RETURN 0 END;
		IF deadline - now < idlePeriod THEN RETURN deadline - now END;
		RETURN block
	END Plan;

	PROCEDURE Await* (deadline: LONGINT; VAR msg: WinApi.MSG): INTEGER;
	(** Следующее сообщение потока или «ждать больше нечего» (nothing: срок наступил, сообщений нет). deadline — ближайший срок
		действий, в тиках Services.Ticks (< 0 — срока нет); Next передаёт Services.NextDeadline. *)
		VAR w: LONGINT; r: INTEGER; h: WinApi.HANDLE;
	BEGIN
		w := block;
		IF Loop.quantum < Dialog.idlePeriod THEN
			w := Plan(Loop.quantum, Dialog.idlePeriod, deadline, Services.Ticks());
			IF (w # block) & Mutated() THEN w := block END
		END;
		IF w = block THEN
			r := WinApi.GetMessageW(msg, 0, 0, 0);
			IF r > 0 THEN RETURN message ELSIF r = 0 THEN RETURN quit ELSE RETURN failed END
		END;
		IF w > 0 THEN
			h := 0;
			r := WinApi.MsgWaitForMultipleObjects(0, h, 0, SHORT(w), allInput)
		END;
		IF WinApi.PeekMessageW(msg, 0, 0, 0, WinApi.PM_REMOVE) # 0 THEN
			IF msg.message = WinApi.WM_QUIT THEN RETURN quit ELSE RETURN message END
		END;
		RETURN nothing
	END Await;

	PROCEDURE Next* (VAR msg: WinApi.MSG): INTEGER;
	(** Замена GetMessageW в WinInit.WinStep: ожидание не дольше срока действия Services (см. описание модуля). *)
	BEGIN
		RETURN Await(Services.NextDeadline(), msg)
	END Next;

END WinPace.
