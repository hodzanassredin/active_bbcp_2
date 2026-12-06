MODULE Actor_devSwapSame;
(** Модуль поведения для замены тем же именем (ADR 0115), версия 1. Версия 2 — исходник SwapSameB.cp с тем же
	именем модуля; сборка тестов кладёт её код в Actor_dev/Code/SwapSameB (tools/env.sh, compile_alt). *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		State* = RECORD (ActorV.State) count: INTEGER END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Inc DO INC(s.count, m.by)
		| m: M.Get DO M.version := 1; M.count := s.count; M.added := -1
		ELSE
		END
	END Receive;

	PROCEDURE Version* (): INTEGER;
	BEGIN
		RETURN 1
	END Version;

END Actor_devSwapSame.
