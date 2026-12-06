MODULE Actor_devSwapArr3;
(** Модуль поведения (ADR 0117): как Actor_devSwapArr1, но ops[1] — процедура этого модуля. Замена на
	Actor_devSwapArr2 отказывает (swapDesc, refOldCode): слово массива процедур указывает в код прежнего модуля. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD x, y: INTEGER END;
		State* = RECORD (ActorV.State) count: INTEGER; pts: ARRAY 3 OF Pt; ops: ARRAY 2 OF M.Op END;

	PROCEDURE Neg (x: INTEGER): INTEGER;
	BEGIN
		RETURN -x
	END Neg;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Inc DO INC(s.count, m.by); s.ops[0] := M.Twice; s.ops[1] := Neg
		| m: M.Get DO
			M.version := 13; M.count := s.count;
			IF (s.ops[0] # NIL) & (s.ops[1] # NIL) THEN M.width := s.ops[0](s.count) + s.ops[1](s.count) ELSE M.width := -1 END
		ELSE
		END
	END Receive;

END Actor_devSwapArr3.
