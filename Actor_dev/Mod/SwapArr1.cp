MODULE Actor_devSwapArr1;
(** Модуль поведения, версия 1 (ADR 0117): массив записей pts (Pt = x, y) и массив процедур ops (процедуры модуля
	договора). Его никто не импортирует. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD x, y: INTEGER END;
		State* = RECORD (ActorV.State) count: INTEGER; pts: ARRAY 3 OF Pt; ops: ARRAY 2 OF M.Op END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: M.Inc DO
			INC(s.count, m.by);
			FOR i := 0 TO 2 DO s.pts[i].x := i + 1; INC(s.pts[i].y, m.by * (i + 1)) END;
			s.ops[0] := M.Twice; s.ops[1] := M.Plus1
		| m: M.Get DO
			M.version := 11; M.count := s.count; M.nx := 0; M.ny := 0;
			FOR i := 0 TO 2 DO INC(M.nx, s.pts[i].x); INC(M.ny, s.pts[i].y) END;
			IF (s.ops[0] # NIL) & (s.ops[1] # NIL) THEN M.width := s.ops[0](s.count) + s.ops[1](s.count) ELSE M.width := -1 END
		ELSE
		END
	END Receive;

END Actor_devSwapArr1.
