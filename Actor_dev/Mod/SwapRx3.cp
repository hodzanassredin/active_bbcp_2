MODULE Actor_devSwapRx3;
(** Как Actor_devSwapRx1 (версия 3), но преобразователь — тип Twice, которого в Actor_devSwapRx2 нет: описатель в
	цепочке не пересвязать по имени — Swap в Rx2 отказывает swapDesc (сторож ссылок, ADR 0113). *)

	IMPORT ActorV, Rx := ActorRx, M := Actor_devSwapMsg;

	TYPE
		Twice* = RECORD (Rx.Mapper) END;
		Sum* = RECORD (Rx.Observer) sum: INTEGER END;
		State* = RECORD (ActorV.State) count: INTEGER; c: Rx.Chain; dbl: Twice; out: M.Inc; obs: Sum END;

	PROCEDURE (VAR f: Twice) Map* (IN x: ActorV.Msg; VAR y: ActorV.Msg);
	BEGIN y(M.Inc).by := x(M.Inc).by * 2 END Map;

	PROCEDURE (VAR o: Sum) OnNext* (IN x: ActorV.Msg);
	BEGIN INC(o.sum, x(M.Inc).by) END OnNext;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR no: INTEGER; ok: BOOLEAN;
	BEGIN
		WITH m: ActorV.Started DO Rx.Init(s.c, self, 1, s.out); Rx.Map(s.c, s.dbl, s.out, s.out); no := Rx.Subscribe(s.c, s.obs)
		| m: M.Inc DO INC(s.count); ok := Rx.Push(s.c, m)
		| m: M.Get DO M.version := 3; M.count := s.obs.sum; M.added := s.count; M.gone := s.c.res
		ELSE
		END
	END Receive;

END Actor_devSwapRx3.
