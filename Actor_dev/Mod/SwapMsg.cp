MODULE Actor_devSwapMsg;
(** Модуль договора для горячей замены (ADR 0110): письма и выход отчёта. Поведение (Actor_devSwapV1, V2) его
	импортирует; модуль поведения не импортирует никто, поэтому Swap может его выгрузить. *)

	IMPORT ActorV;

	TYPE
		Inc* = RECORD (ActorV.Msg) by*: INTEGER END;	(** прибавить by к счёту *)
		Get* = RECORD (ActorV.Msg) END;	(** записать состояние в переменные ниже *)
		Hang* = RECORD (ActorV.Msg) END;	(** висеть, пока hold # 0 *)

	VAR
		version*, count*, gone*, added*: INTEGER;	(** отчёт последнего Get *)
		width*, nx*, ny*: LONGINT;	(** nx, ny — вложенная запись nest (ADR 0113) *)
		hold*, inHang*: INTEGER;

	PROCEDURE Held* (): BOOLEAN;
	BEGIN
		RETURN hold # 0
	END Held;

END Actor_devSwapMsg.
