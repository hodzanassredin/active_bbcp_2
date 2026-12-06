MODULE Actor_devSwapMsg;
(** Модуль договора для горячей замены (ADR 0110): письма и выход отчёта. Поведение (Actor_devSwapV1, V2) его
	импортирует; модуль поведения не импортирует никто, поэтому Swap может его выгрузить. *)

	IMPORT ActorV;

	TYPE
		Inc* = RECORD (ActorV.Msg) by*: INTEGER END;	(** прибавить by к счёту *)
		Get* = RECORD (ActorV.Msg) END;	(** записать состояние в переменные ниже *)
		Hang* = RECORD (ActorV.Msg) END;	(** висеть, пока hold # 0 *)
		Op* = PROCEDURE (x: INTEGER): INTEGER;	(** процедура договора в массиве процедур состояния (ADR 0117) *)

	VAR
		version*, count*, gone*, added*: INTEGER;	(** отчёт последнего Get *)
		width*, nx*, ny*: LONGINT;	(** nx, ny — вложенная запись nest (ADR 0113) *)
		hold*, inHang*: INTEGER;

	PROCEDURE Twice* (x: INTEGER): INTEGER;
	BEGIN
		RETURN 2 * x
	END Twice;

	PROCEDURE Plus1* (x: INTEGER): INTEGER;
	BEGIN
		RETURN x + 1
	END Plus1;

	PROCEDURE Held* (): BOOLEAN;
	BEGIN
		RETURN hold # 0
	END Held;

END Actor_devSwapMsg.
