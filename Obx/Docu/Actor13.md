# Overview by Example: ObxActor13

The kernel of local actors without allocations (`ActorV`, experimental): a letter is a record,
copied into a block outside the heap, delivered as a VAR parameter and recognised by `WITH`.

The example belongs to the guide `Actor/Docu/Actors.md` (section 1). The interface of `ActorV` was
approved by the owner on 03.12.2026.

```
MODULE ObxActor13;
	IMPORT Console, Strings, ActorV;

	TYPE
		Count = RECORD (ActorV.Msg) n: INTEGER END;
		Total = RECORD (ActorV.Msg) n: INTEGER END;
		Hello = RECORD (ActorV.Msg) from: ActorV.Ref; text: ARRAY 32 OF CHAR END;

		Counter = RECORD (ActorV.State) sum: INTEGER END;

	VAR
		counters: ActorV.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR c: Counter) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR t: Total;
	BEGIN
		WITH m: ActorV.Started DO Console.WriteStr("started"); Console.WriteLn
		| m: Count DO
			INC(c.sum, m.n);
			IF ActorV.RequestId(m) # 0 THEN t.n := c.sum; IF ActorV.Reply(t) THEN END END
		| m: Hello DO Console.WriteStr("hello: "); Console.WriteStr(m.text); Console.WriteLn
		| m: ActorV.Stopping DO Say("stopping, sum = ", c.sum)
		ELSE
		END
	END Receive;

	PROCEDURE Do*;
		VAR sample: Counter; r, none: ActorV.Ref; m: Count; h: Hello; i, res, n: INTEGER;
	BEGIN
		ActorV.RegisterKind(sample, counters, res);
		ActorV.Clear(none);
		ASSERT(ActorV.Spawn(counters, none, r), 100);
		FOR i := 1 TO 10 DO m.n := i; ASSERT(ActorV.Tell(r, m), 101) END;
		h.from := none; h.text := "only the used part is copied";
		ASSERT(ActorV.Tell(r, h), 102);
		n := ActorV.Run(-1);
		Say("letters delivered: ", n);
		ASSERT(ActorV.Stop(r), 103);
		n := ActorV.Run(-1);
		IF ~ActorV.Tell(r, m) THEN Console.WriteStr("a stopped actor takes no letters"); Console.WriteLn END
	END Do;

END ObxActor13.
```

Run it in a component:

```
   ObxActor13.Do
```

or in the console:

```
echo 'ObxActor13.Do' | tools/run64.sh
```

The log shows:

```
started
hello: only the used part is copied
letters delivered: 12
stopping, sum = 55
a stopped actor takes no letters
```

## What happened

`RegisterKind` creates a kind from the type of `Counter`; the record has no pointers, so the states
lie outside the heap. `Spawn` occupies a cell and puts the service letter `Started` into the
actor's service queue. `Tell` copies each `Count` and the `Hello` into blocks; for `Hello` only the
string up to `0X` is copied (the "used length"), the rest of the block is zero. `Run` delivers
`Started`, ten `Count` letters and `Hello` — twelve letters. `Stop` sends `Stopping`, after it the
cell is freed and a letter to the old address is refused.
