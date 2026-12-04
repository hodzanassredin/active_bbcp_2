MODULE ActorVSim;
(** Шаговый исполнитель для детерминированной проверки акторов ActorV (ADR 0105; продолжает ActorSim,
	удалённый ADR 0091).

	Последовательный исполнитель ActorV (Run) без нитей и вытеснения уже даёт порядок, зависящий только от порядка
	писем; Step доводит его до шага: ровно одно письмо одного актора за вызов, и между шагами тест вмешивается
	(рвёт связь, роняет узел, шлёт письмо). Реальное время — таймеры After, Request и перезапуск после задержки —
	в шаге не участвует: Run срабатывает только готовые письма, а срок таймера наступает по часам; в
	детерминированном прогоне ими не пользуются (повторы идут по шагам водителя, как у прежнего ActorSim).

	След прогона — Trace: хеш пар (адресат, тип письма) по порядку разбора, снятый крючком ActorV.SetDebugHook.
	Два прогона с одним зерном дают один след: «шаг в шаг» проверяется сравнением двух чисел. Зерно для сбоев
	(Seed, Rand) — линейный конгруэнтный генератор на 31 бит, одинаковый на i386 и amd64.

	Крючок отладки у ActorV один: пока Install не снят Uninstall, ActorVDebug рядом ставить нельзя. *)

	IMPORT ActorV;

	CONST
		mod = 2147483648;	(* 2^31 *)
		hmod = 1099511627776;	(* 2^40: след — по модулю степени двойки (деление не на степень двойки на i386 — трап 143) *)

	VAR
		on: BOOLEAN;
		steps-: LONGINT;	(** разобранных писем с Install (служебные тоже) *)
		trace-: LONGINT;	(** след: хеш (адресат, тип) разобранных писем *)
		seed: LONGINT;

	PROCEDURE Hook (ev: INTEGER; IN to, from: ActorV.Ref; mtype, x: INTEGER);
	BEGIN
		IF ev = ActorV.evRecv THEN
			INC(steps);
			trace := (trace * 31 + (to.kind * 65599 + to.i) * 8191 + mtype + 1) MOD hmod
		END
	END Hook;

	PROCEDURE Install*;
	(** Пред: Run не идёт, рабочих нитей нет — 20. Пост: счёт шагов и след обнулены, крючок наблюдения ActorV занят. *)
	BEGIN
		ASSERT(~ActorV.Running() & (ActorV.Workers() = 0), 20);
		steps := 0; trace := 0; on := TRUE;
		ActorV.SetDebugHook(Hook)
	END Install;

	PROCEDURE Uninstall*;
	(** Пост: крючок снят; steps и trace остаются для чтения. *)
	BEGIN
		IF on THEN ActorV.SetDebugHook(NIL); on := FALSE END
	END Uninstall;

	PROCEDURE Installed* (): BOOLEAN;
	BEGIN
		RETURN on
	END Installed;

	PROCEDURE Idle* (): BOOLEAN;
	(** Пост: готовых к разбору акторов нет (таймеры, ещё не созревшие, не считаются). *)
	BEGIN
		RETURN ActorV.Ready() = 0
	END Idle;

	PROCEDURE Step* (): BOOLEAN;
	(** Пред: Install — 20; вызов не из обработчика (Run не идёт) — 22.
		Пост: FALSE — готовых писем не было; TRUE — разобрано одно письмо первого готового актора. *)
	BEGIN
		ASSERT(on, 20);
		RETURN ActorV.Run(1) > 0
	END Step;

	PROCEDURE Drain* (max: INTEGER): BOOLEAN;
	(** Step, пока работа есть, но не больше max раз. Пост: TRUE — готовых писем нет. *)
	BEGIN
		WHILE (max > 0) & Step() DO DEC(max) END;
		RETURN Idle()
	END Drain;

	PROCEDURE Seed* (s: LONGINT);
	(** Пост: генератор Rand начинается с зерна s. *)
	BEGIN
		seed := ABS(s) MOD mod
	END Seed;

	PROCEDURE Rand* (n: INTEGER): INTEGER;
	(** Пред: n > 0 — 20. Пост: 0 <= результат < n; последовательность определяется зерном. *)
	BEGIN
		ASSERT(n > 0, 20);
		seed := (seed * 1103515245 + 12345) MOD mod;
		RETURN SHORT(seed DIV 65536) MOD n
	END Rand;

	PROCEDURE Chance* (percent: INTEGER): BOOLEAN;
	(** Пост: TRUE с вероятностью percent из ста (по Rand). *)
	BEGIN
		RETURN Rand(100) < percent
	END Chance;

END ActorVSim.
