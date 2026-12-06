MODULE Actor_devSwapRx2;
(** Модуль поведения с цепочкой ActorRx, версия 2 (ADR 0113): поле pad первым и obs перед dbl — смещения цепочки и
	записей, на которые она указывает, другие; Double утраивает. *)

	IMPORT ActorV, Rx := ActorRx, M := Actor_devSwapMsg;

	TYPE
		Double* = RECORD (Rx.Mapper) END;
		Sum* = RECORD (Rx.Observer) sum: INTEGER END;
		State* = RECORD (ActorV.State) pad, count: INTEGER; c: Rx.Chain; obs: Sum; dbl: Double; out: M.Inc END;

	PROCEDURE (VAR f: Double) Map* (IN x: ActorV.Msg; VAR y: ActorV.Msg);
	BEGIN y(M.Inc).by := x(M.Inc).by * 3 END Map;

	PROCEDURE (VAR o: Sum) OnNext* (IN x: ActorV.Msg);
	BEGIN INC(o.sum, x(M.Inc).by) END OnNext;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR no: INTEGER; ok: BOOLEAN;
	BEGIN
		WITH m: ActorV.Started DO Rx.Init(s.c, self, 1, s.out); Rx.Map(s.c, s.dbl, s.out, s.out); no := Rx.Subscribe(s.c, s.obs)
		| m: M.Inc DO INC(s.count); ok := Rx.Push(s.c, m)
		| m: M.Get DO M.version := 2; M.count := s.obs.sum; M.added := s.count; M.gone := s.c.res
		ELSE
		END
	END Receive;

END Actor_devSwapRx2.
