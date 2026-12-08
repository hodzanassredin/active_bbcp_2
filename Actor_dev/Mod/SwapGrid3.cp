MODULE Actor_devSwapGrid3;
(** Модуль поведения, версия 3 (ADR 0166): g из Grid1 (2 × 3) стал одномерным (6) — число измерений другое, индекс
	элемента в новой форме не определён: Swap Grid1 -> Grid3 отказывает swapShape, а не переносит по линейному номеру. *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Pt = RECORD z: LONGINT; y: INTEGER END;
		State* = RECORD (ActorV.State) g: ARRAY 6 OF Pt END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Get DO
			M.version := 23; M.ny := s.g[5].y; M.nx := s.g[2].y
		ELSE
		END
	END Receive;

END Actor_devSwapGrid3.
