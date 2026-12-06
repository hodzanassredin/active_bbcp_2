MODULE Actor_devSwapV1;
(** Модуль поведения, версия 1 (ADR 0110): State = count, gone, width (INTEGER), вложенная nest = x, y (ADR 0113). Его никто не импортирует. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Nest = RECORD x, y: INTEGER END;
		State* = RECORD (ActorV.State) count, gone, width: INTEGER; nest: Nest END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Inc DO INC(s.count, m.by); INC(s.gone); INC(s.width); s.nest.x := 7; INC(s.nest.y, m.by)
		| m: M.Get DO M.version := 1; M.count := s.count; M.gone := s.gone; M.width := s.width; M.added := -1;
			M.nx := s.nest.x; M.ny := s.nest.y
		| m: M.Hang DO M.inHang := 1; WHILE M.Held() DO END; M.inHang := 0
		ELSE
		END
	END Receive;

END Actor_devSwapV1.
