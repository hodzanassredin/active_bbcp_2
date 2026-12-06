MODULE Actor_devSwapSeq2;
(** Модуль поведения с цепочкой ActorSeq, версия 2 (ADR 0117): поле pad первым, items перед s и длиннее (10) —
	смещения цепочки и записей, на которые она указывает, другие, а items переносится по элементам; Map умножает на
	100. *)

	IMPORT ActorV, Seq := ActorSeq, M := Actor_devSwapMsg;

	TYPE
		Elem* = RECORD (Seq.Item) v: INTEGER END;
		Scale* = RECORD (Seq.Mapper) END;
		Odd* = RECORD (Seq.Pred) END;
		State* = RECORD (ActorV.State)
			pad, count: INTEGER; items: ARRAY 10 OF Elem; p: Odd; last: LONGINT;
			out: Seq.Int; f: Scale; buf: Elem; arr: Seq.Array; s: Seq.Seq
		END;

	PROCEDURE (VAR f: Scale) Map* (IN x: Seq.Item; VAR y: Seq.Item);
	BEGIN y(Seq.Int).v := x(Elem).v * 100 END Map;

	PROCEDURE (VAR p: Odd) Test* (IN x: Seq.Item): BOOLEAN;
	BEGIN RETURN ODD(x(Elem).v) END Test;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: ActorV.Started DO
			FOR i := 0 TO 7 DO s.items[i].v := i + 1 END;
			Seq.Over(s.arr, s.items[0], 8); Seq.From(s.s, s.arr, s.buf); Seq.Filter(s.s, s.p); Seq.Map(s.s, s.f, s.buf, s.out)
		| m: M.Inc DO INC(s.count); IF s.s.Next(s.out) THEN s.last := s.out.v END
		| m: M.Get DO M.version := 22; M.count := s.count; M.nx := s.last; M.gone := s.s.res; M.added := SHORT(s.s.passed)
		ELSE
		END
	END Receive;

END Actor_devSwapSeq2.
