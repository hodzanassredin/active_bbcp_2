MODULE Actor_devSwapGrid2;
(** Модуль поведения, версия 2 (ADR 0154): g вырос до 3 × 4, элемент сменил раскладку (z новое первым, x удалено),
	g переставлен после p. Элемент g[i, j] переносится в g[i, j] (по индексам измерений, а не по линейному номеру),
	адрес p — в новый адрес g[1, 2].y. *)

	IMPORT S := SYSTEM, ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD z: LONGINT; y: INTEGER END;
		State* = RECORD (ActorV.State) p: S.ADDRESS; g: ARRAY 3, 4 OF Pt END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i, j: INTEGER;
	BEGIN
		WITH m: M.Get DO
			M.version := 22; M.ny := s.g[1, 2].y; M.nx := s.g[0, 2].y; M.count := 0;
			FOR i := 0 TO 2 DO FOR j := 0 TO 3 DO INC(M.count, s.g[i, j].y) END END;
			M.addr := s.p; M.width := S.ADR(s.g[1, 2].y)
		ELSE
		END
	END Receive;

END Actor_devSwapGrid2.
