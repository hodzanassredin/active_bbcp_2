MODULE Actor_devSwapGrid5;
(** Модуль поведения, версия 2 (ADR 0166): g из Grid4 вырос до 3 × 1 × 1 × 1 × 4, элемент сменил раскладку (z новое
	первым, x удалено). Элемент g[i, 0, 0, 0, j] переносится в g[i, 0, 0, 0, j] по индексам всех пяти измерений. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD z: LONGINT; y: INTEGER END;
		State* = RECORD (ActorV.State) g: ARRAY 3, 1, 1, 1, 4 OF Pt END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i, j: INTEGER;
	BEGIN
		WITH m: M.Get DO
			M.version := 25; M.ny := s.g[1, 0, 0, 0, 2].y; M.nx := s.g[0, 0, 0, 0, 2].y; M.count := 0;
			FOR i := 0 TO 2 DO FOR j := 0 TO 3 DO INC(M.count, s.g[i, 0, 0, 0, j].y) END END
		ELSE
		END
	END Receive;

END Actor_devSwapGrid5.
