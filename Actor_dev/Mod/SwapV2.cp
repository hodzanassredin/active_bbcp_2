MODULE Actor_devSwapV2;
(** Модуль поведения, версия 2 (ADR 0110): поле added — новое и первым (смещения прочих сдвинуты), gone удалено,
	width стало LONGINT — переносит Migrate (+1000, чтобы видеть вызов). *)

	IMPORT ActorV, M := Actor_devSwapMsg;

	TYPE
		Nest = RECORD z, y: INTEGER; x: LONGINT END;	(* ADR 0113: z новое и первым, x сменило тип — Migrate("nest.x") *)
		State* = RECORD (ActorV.State) added, count: INTEGER; width: LONGINT; nest: Nest END;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	BEGIN
		WITH m: M.Inc DO INC(s.count, m.by); INC(s.added); INC(s.nest.y, m.by)
		| m: M.Get DO M.version := 2; M.count := s.count; M.added := s.added; M.width := s.width; M.gone := -1;
			M.nx := s.nest.x; M.ny := s.nest.y
		| m: M.Hang DO M.inHang := 1; WHILE M.Held() DO END; M.inHang := 0
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: State) Migrate* (IN field: ARRAY OF CHAR; IN old: ActorV.Old);
	BEGIN
		IF (field = "width") & (old.form = 6) THEN s.width := old.int + 1000
		ELSIF (field = "nest.x") & (old.form = 6) THEN s.nest.x := old.int + 100
		END
	END Migrate;

END Actor_devSwapV2.
