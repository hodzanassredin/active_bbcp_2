MODULE Actor_devSwapSeq1;
(** Модуль поведения с цепочкой ActorSeq в состоянии, версия 1 (ADR 0117): источник Array над массивом items
	(8 элементов), Filter (нечётные), Map (умножить на 10). Цепочка хранит адреса записей состояния (items, buf, out,
	f, p) и их описатели — типы этого модуля. Inc читает один элемент. Его никто не импортирует. *)

	IMPORT ActorV, Seq := ActorSeq, M := Actor_devSwapMsg;

	TYPE
		Elem* = RECORD (Seq.Item) v: INTEGER END;
		Scale* = RECORD (Seq.Mapper) END;
		Odd* = RECORD (Seq.Pred) END;
		State* = RECORD (ActorV.State)
			count: INTEGER; last: LONGINT;
			s: Seq.Seq; arr: Seq.Array; items: ARRAY 8 OF Elem; buf: Elem; out: Seq.Int; f: Scale; p: Odd
		END;

	PROCEDURE (VAR f: Scale) Map* (IN x: Seq.Item; VAR y: Seq.Item);
	BEGIN y(Seq.Int).v := x(Elem).v * 10 END Map;

	PROCEDURE (VAR p: Odd) Test* (IN x: Seq.Item): BOOLEAN;
	BEGIN RETURN ODD(x(Elem).v) END Test;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: ActorV.Started DO
			FOR i := 0 TO 7 DO s.items[i].v := i + 1 END;
			Seq.Over(s.arr, s.items[0], 8); Seq.From(s.s, s.arr, s.buf); Seq.Filter(s.s, s.p); Seq.Map(s.s, s.f, s.buf, s.out)
		| m: M.Inc DO INC(s.count); IF s.s.Next(s.out) THEN s.last := s.out.v END
		| m: M.Get DO M.version := 21; M.count := s.count; M.nx := s.last; M.gone := s.s.res; M.added := SHORT(s.s.passed)
		ELSE
		END
	END Receive;

END Actor_devSwapSeq1.
