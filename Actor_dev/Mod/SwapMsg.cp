MODULE Actor_devSwapMsg;
(** Модуль договора для горячей замены (ADR 0110): письма и выход отчёта. Поведение (Actor_devSwapV1, V2) его
	импортирует; модуль поведения не импортирует никто, поэтому Swap может его выгрузить. *)

	IMPORT S := SYSTEM, Services, ActorV;

	TYPE
		Inc* = RECORD (ActorV.Msg) by*: INTEGER END;	(** прибавить by к счёту *)
		Get* = RECORD (ActorV.Msg) END;	(** записать состояние в переменные ниже *)
		Hang* = RECORD (ActorV.Msg) END;	(** висеть, пока hold # 0 *)
		Expose* = RECORD (ActorV.Msg) END;	(** вид B (SwapK1/K2): записать в addr адрес своего поля x (ADR 0142) *)
		Link* = RECORD (ActorV.Msg) END;	(** вид A: запомнить addr в состоянии *)
		Peek* = RECORD (ActorV.Msg) END;	(** вид A: записать в addr запомненный адрес, в version — версию *)
		HangFor* = RECORD (ActorV.Msg) ms*: INTEGER END;	(** висеть ms мс; вид A ставит count := 1, B — gone := 1 *)
		Op* = PROCEDURE (x: INTEGER): INTEGER;	(** процедура договора в массиве процедур состояния (ADR 0117) *)

	VAR
		version*, count*, gone*, added*: INTEGER;	(** отчёт последнего Get *)
		width*, nx*, ny*: LONGINT;	(** nx, ny — вложенная запись nest (ADR 0113) *)
		hold*, inHang*: INTEGER;
		addr*: S.ADDRESS;	(** адрес в состоянии вида B (Expose, Link, Peek) *)

	PROCEDURE Twice* (x: INTEGER): INTEGER;
	BEGIN
		RETURN 2 * x
	END Twice;

	PROCEDURE Plus1* (x: INTEGER): INTEGER;
	BEGIN
		RETURN x + 1
	END Plus1;

	PROCEDURE Spin* (ms: INTEGER);
	(** Занять нить ms мс (обработчик HangFor). *)
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks() + ms; WHILE Services.Ticks() < t DO END
	END Spin;

	PROCEDURE Held* (): BOOLEAN;
	BEGIN
		RETURN hold # 0
	END Held;

END Actor_devSwapMsg.
