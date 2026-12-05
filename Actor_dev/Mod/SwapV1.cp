MODULE Actor_devSwapV1;
(** Модуль поведения, версия 1 (ADR 0110): State = count, gone, width (INTEGER). Его никто не импортирует. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		State* = RECORD (ActorV.State) count, gone, width: INTEGER END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Inc DO INC(s.count, m.by); INC(s.gone); INC(s.width)
		| m: M.Get DO M.version := 1; M.count := s.count; M.gone := s.gone; M.width := s.width; M.added := -1
		| m: M.Hang DO M.inHang := 1; WHILE M.Held() DO END; M.inHang := 0
		ELSE
		END
	END Receive;

END Actor_devSwapV1.
