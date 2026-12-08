MODULE Actor_devSwapGrid4;
(** Модуль поведения, версия 1 (ADR 0166): пятимерный массив записей g (2 × 1 × 1 × 1 × 3) — глубже прежнего предела
	схемы (4 измерения, ADR 0154). Его никто не импортирует. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD x, y: INTEGER END;
		State* = RECORD (ActorV.State) g: ARRAY 2, 1, 1, 1, 3 OF Pt END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i, j: INTEGER;
	BEGIN
		WITH m: M.Inc DO
			FOR i := 0 TO 1 DO FOR j := 0 TO 2 DO s.g[i, 0, 0, 0, j].x := m.by; s.g[i, 0, 0, 0, j].y := 10 * i + j + 1 END END
		| m: M.Get DO
			M.version := 24; M.ny := s.g[1, 0, 0, 0, 2].y; M.nx := s.g[0, 0, 0, 0, 2].y
		ELSE
		END
	END Receive;

END Actor_devSwapGrid4.
