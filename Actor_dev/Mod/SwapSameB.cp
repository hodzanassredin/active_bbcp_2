MODULE Actor_devSwapSame;
(** Модуль поведения для замены тем же именем (ADR 0115), версия 2: имя модуля то же, что у SwapSame.cp; новое поле
	added — первым (смещение count сдвинуто). Код — в Actor_dev/Code/SwapSameB (tools/env.sh, compile_alt). *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		State* = RECORD (ActorV.State) added, count: INTEGER END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Inc DO INC(s.count, m.by); INC(s.added)
		| m: M.Get DO M.version := 2; M.count := s.count; M.added := s.added
		ELSE
		END
	END Receive;

	PROCEDURE Version* (): INTEGER;
	BEGIN
		RETURN 2
	END Version;

END Actor_devSwapSame.
