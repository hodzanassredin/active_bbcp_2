# Overview by Example: ObxActor12

Dense actors: a thousand ants in one pool outside the heap, record letters, and an address that
goes stale.

An ant is a record of two numbers without pointers. All ants lie in memory taken from the system,
and the garbage collector does not see them; the example module does not import `SYSTEM`. The
example belongs to the guide `Actor/Docu/Actors.md` (section 16). Module `ActorDense` is
experimental.

```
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
```

Run it in a component:

```
   ObxActor12.Do
```

or in the console:

```
echo 'ObxActor12.Do' | tools/run64.sh
```

The log shows:

```
ants: 1000
letters handled: 3996
crumbs at the queen: 999
ants after Stop: 999
letters to the stopped ant: 1
```

## What happened

`Register` receives a variable of type `Ant` and creates a kind from its type descriptor: it checks
that the record has no pointers and takes a region of memory from the system for the cells. `Spawn`
occupies a cell and returns the address `Ref` — the cell number, its generation and the kind number;
the state of a new ant is filled with zeros.

A letter `Msg` is a record of numbers. `Post` copies it into the queue of the kind, `Run` takes the
letters in order and calls `Receive` of the ant the letter is addressed to. `Receive` gets the
state as a VAR parameter: it lies in the cell and is not copied. Three rounds of 999 `step` letters
move the ants three squares. On the third square an ant sends the queen a `crumb` letter; these 999
letters go into the same queue, and the third `Run` handles them together with its own — hence
3996 handled letters.

`ForEach` walks the live ants with a visitor: it counts them and adds up the crumbs. Only the queen
has crumbs, 999 of them.

`Stop` frees the cell of the seventh ant and changes its generation. A letter to the old address
enters the queue, but `Run` compares the generation, does not deliver the letter and counts it in
`herd.dead`. `Close` returns the memory of the kind to the system.

## In this example we saw

Thousands of actors of one type fit into one heap object: the state and the letters are records
without pointers, the address is three numbers, and the library gives access to the state through
`Receive` and a visitor.
