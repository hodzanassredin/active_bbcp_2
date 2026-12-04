# Overview by Example: ObxActor14

Virtual actors without allocations (`ActorVGrain`, experimental): an account named by a string is
activated by the first letter, passivated into a snapshot and activated again; the transient part
of the state is zero after activation.

The example belongs to the guide `Actor/Docu/Actors.md` (section 2). The interface of
`ActorVGrain` was approved by the owner on 03.12.2026.

```
MODULE ObxActor14;
	IMPORT Console, Strings, ActorV, ActorVGrain;

	TYPE
		Deposit = RECORD (ActorV.Msg) sum: INTEGER END;
		Balance = RECORD (ActorV.Msg) END;
		Answer = RECORD (ActorV.Msg) sum, seen: INTEGER END;

		Account = RECORD (ActorVGrain.State) sum, deposits: INTEGER END;
		Cache = RECORD (ActorVGrain.Temp) seen: INTEGER END;

	VAR
		accounts: ActorVGrain.Kind;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d); Console.WriteLn
	END Say;

	PROCEDURE (VAR a: Account) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
		VAR ans: Answer;
	BEGIN
		WITH m: ActorV.Started DO Say("up, sum = ", a.sum)
		| m: Deposit DO INC(a.sum, m.sum); INC(a.deposits); INC(t(Cache).seen)
		| m: Balance DO ans.sum := a.sum; ans.seen := t(Cache).seen; IF ActorV.Reply(ans) THEN END
		| m: ActorV.Stopping DO Say("down, sum = ", a.sum)
		ELSE
		END
	END Handle;

	PROCEDURE Show (IN who: ActorVGrain.Id);
		VAR q: Balance; ans: Answer;
	BEGIN
		ASSERT(ActorVGrain.Ask(who, q, 1000, ans), 100);
		Say("balance = ", ans.sum); Say("deposits since up = ", ans.seen)
	END Show;

	PROCEDURE Do*;
		VAR sample: Account; cache: Cache; alice: ActorVGrain.Id; d: Deposit; res, n, k: INTEGER;
	BEGIN
		ActorVGrain.RegisterKind("account", sample, cache, ActorVGrain.NewMemStore(), accounts, res);
		ActorVGrain.SetIdle(accounts, 1);
		ActorVGrain.IdOf(accounts, ActorVGrain.KeyOf("alice"), alice);
		d.sum := 10; ASSERT(ActorVGrain.Tell(alice, d), 101);
		d.sum := 5; ASSERT(ActorVGrain.Tell(alice, d), 102);
		n := ActorV.Run(-1);
		Show(alice);
		k := ActorVGrain.Tick(accounts, -1);
		n := ActorV.Run(-1);
		Say("passivated: ", k);
		Show(alice)
	END Do;

END ObxActor14.
```

Run it in a component:

```
   ObxActor14.Do
```

or in the console:

```
echo 'ObxActor14.Do' | tools/run64.sh
```

The log shows:

```
up, sum = 0
balance = 15
deposits since up = 2
down, sum = 15
passivated: 1
up, sum = 15
balance = 15
deposits since up = 0
```

## What happened

`RegisterKind` creates the kind "account" with the kept part `Account`, the transient part `Cache`
and a snapshot store in memory. `KeyOf("alice")` gives the key; the first letter `Deposit`
activates the actor (`Started`, the sum is 0). `Ask` outside `Run` asks for the balance: 15, and the
transient part counted two deposits. `Tick` with `idle = 1` passivates the actor: the snapshot,
then `Stopping`. The next `Ask` activates it from the snapshot — the sum is 15, the transient part
is zero again.
