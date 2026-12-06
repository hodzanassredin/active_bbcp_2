MODULE Actor_devSwapArr2;
(** Модуль поведения, версия 2 (ADR 0117): элемент pts сменил раскладку (z новое первым, x стало LONGINT —
	Migrate("pts[i].x") +100), pts переставлен после ops — массив записей переносится по элементам и полям, массив
	процедур — по словам. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD z, y: INTEGER; x: LONGINT END;
		State* = RECORD (ActorV.State) added, count: INTEGER; ops: ARRAY 2 OF M.Op; pts: ARRAY 3 OF Pt END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: M.Inc DO
			INC(s.count, m.by); INC(s.added);
			FOR i := 0 TO 2 DO INC(s.pts[i].y, m.by * (i + 1)) END
		| m: M.Get DO
			M.version := 12; M.count := s.count; M.added := s.added; M.nx := 0; M.ny := 0;
			FOR i := 0 TO 2 DO INC(M.nx, s.pts[i].x); INC(M.ny, s.pts[i].y) END;
			IF (s.ops[0] # NIL) & (s.ops[1] # NIL) THEN M.width := s.ops[0](s.count) + s.ops[1](s.count) ELSE M.width := -1 END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: State) Migrate* (IN field: ARRAY OF CHAR; IN old: ActorV.Old);
		VAR i: INTEGER;
	BEGIN
		IF (field[0] = "p") & (field[1] = "t") & (field[2] = "s") & (field[3] = "[") & (field[5] = "]") & (field[6] = ".")
				& (field[7] = "x") & (field[8] = 0X) & (old.form = 6) THEN
			i := ORD(field[4]) - ORD("0");
			IF (i >= 0) & (i < 3) THEN s.pts[i].x := old.int + 100 END
		END
	END Migrate;

END Actor_devSwapArr2.
