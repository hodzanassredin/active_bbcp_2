MODULE Actor_devSwapGrid1;
(** Модуль поведения, версия 1 (ADR 0154): двумерный массив записей g (2 × 3) и адрес p его элемента g[1, 2].y.
	Его никто не импортирует. *)

	IMPORT S := SYSTEM, ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD x, y: INTEGER END;
		State* = RECORD (ActorV.State) g: ARRAY 2, 3 OF Pt; p: S.ADDRESS END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i, j: INTEGER;
	BEGIN
		WITH m: M.Inc DO
			FOR i := 0 TO 1 DO FOR j := 0 TO 2 DO s.g[i, j].x := m.by; s.g[i, j].y := 10 * i + j + 1 END END;
			s.p := S.ADR(s.g[1, 2].y)
		| m: M.Get DO
			M.version := 21; M.ny := s.g[1, 2].y; M.nx := s.g[0, 2].y
		ELSE
		END
	END Receive;

END Actor_devSwapGrid1.
