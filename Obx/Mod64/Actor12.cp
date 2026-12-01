MODULE ObxActor12;
	IMPORT Console, Strings, ActorDense;

	CONST
		ants = 1000;
		step = 1;	(* шаг на a клеток вправо; на третьей клетке муравей находит крошку *)
		crumb = 2;	(* крошка для матки *)

	TYPE
		Ant = RECORD (ActorDense.State) x, food: INTEGER END;
		Census = RECORD (ActorDense.Visitor) count, food: INTEGER END;

	VAR
		herd: ActorDense.Kind;

	PROCEDURE (VAR a: Ant) Receive (IN self: ActorDense.Ref; IN m: ActorDense.Msg);
		VAR c: ActorDense.Msg;
	BEGIN
		IF m.what = step THEN
			INC(a.x, m.a);
			IF a.x = 3 THEN
				c.what := crumb; c.a := 1; c.b := 0; c.c := 0; c.from := self;
				IF ActorDense.Post(m.from, c) THEN END
			END
		ELSIF m.what = crumb THEN INC(a.food, m.a)
		END
	END Receive;

	PROCEDURE (VAR v: Census) Do (IN self: ActorDense.Ref; VAR s: ActorDense.State);
	BEGIN
		INC(v.count);
		WITH s: Ant DO INC(v.food, s.food) ELSE END
	END Do;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE Do*;
		VAR sample: Ant; r: ARRAY ants OF ActorDense.Ref; m: ActorDense.Msg; v: Census;
			i, round, res, letters: INTEGER;
	BEGIN
		ActorDense.Register(sample, herd, res);
		ASSERT(res = ActorDense.ok, 100);
		FOR i := 0 TO ants - 1 DO ASSERT(ActorDense.Spawn(herd, r[i]), 101) END;
		m.what := step; m.a := 1; m.b := 0; m.c := 0; m.from := r[0];	(* матка — муравей 0 *)
		letters := 0;
		FOR round := 1 TO 3 DO
			FOR i := 1 TO ants - 1 DO
				IF ActorDense.Post(r[i], m) THEN END
			END;
			INC(letters, ActorDense.Run(herd, -1))
		END;
		v.count := 0; v.food := 0; ActorDense.ForEach(herd, v);
		Say("ants: ", v.count);
		Say("letters handled: ", letters);
		Say("crumbs at the queen: ", v.food);
		IF ActorDense.Stop(r[7]) & ActorDense.Post(r[7], m) THEN END;
		letters := ActorDense.Run(herd, -1);
		Say("ants after Stop: ", herd.live);
		Say("letters to the stopped ant: ", herd.dead);
		ActorDense.Close(herd)
	END Do;

END ObxActor12.
