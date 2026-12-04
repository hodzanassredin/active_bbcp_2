# Overview by Example: ObxActor15

An order is a virtual actor with a Samek–Shalyto state machine in a record (`ActorVGrain`,
experimental). States `new → awaitPay → paid → shipped` and `cancelled`; events are the letters
`Place`, `PayOk`, `PayFail`, `Ship`, `Cancel` and `ActorV.Timeout`. Payment is a request to another
virtual actor (a payment service) with a timeout and up to three tries.

The example belongs to the guide `Actor/Docu/Actors.md` (section 2). The interface of
`ActorVGrain` was approved by the owner on 03.12.2026.

```
MODULE ObxActor15;
	IMPORT Console, Strings, ActorV, ActorVGrain;

	CONST
		(* состояния заказа *)
		new = 0; awaitPay = 1; paid = 2; shipped = 3; cancelled = 4;
		maxTries = 3; payMs = 20;

	TYPE
		Place = RECORD (ActorV.Msg) bank: LONGINT; sum, pad: INTEGER END;	(* pad: длина кратна 8 *)
		PayOk = RECORD (ActorV.Msg) END;
		PayFail = RECORD (ActorV.Msg) END;
		Ship = RECORD (ActorV.Msg) END;
		Cancel = RECORD (ActorV.Msg) END;
		Charge = RECORD (ActorV.Msg) sum: INTEGER END;

		Order = RECORD (ActorVGrain.State)
			state, tries, sum, rid: INTEGER;
			bank: LONGINT
		END;
		Bank = RECORD (ActorVGrain.State) calls: INTEGER END;

	VAR
		orders, banks: ActorVGrain.Kind;

	PROCEDURE Name (s: INTEGER; OUT n: ARRAY OF CHAR);
	BEGIN
		CASE s OF
		| new: n := "new" | awaitPay: n := "awaitPay" | paid: n := "paid"
		| shipped: n := "shipped" | cancelled: n := "cancelled"
		END
	END Name;

	PROCEDURE Go (IN self: ActorVGrain.Id; VAR o: Order; to: INTEGER; IN why: ARRAY OF CHAR);
		VAR d, a, b: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(self.key, d); Name(o.state, a); Name(to, b);
		Console.WriteStr("order "); Console.WriteStr(d); Console.WriteStr(": ");
		Console.WriteStr(a); Console.WriteStr(" -> "); Console.WriteStr(b);
		Console.WriteStr(" ("); Console.WriteStr(why); Console.WriteStr(")"); Console.WriteLn;
		o.state := to
	END Go;

	PROCEDURE Note (IN self: ActorVGrain.Id; VAR o: Order; IN what: ARRAY OF CHAR);
		VAR d, a: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(self.key, d); Name(o.state, a);
		Console.WriteStr("order "); Console.WriteStr(d); Console.WriteStr(": ");
		Console.WriteStr(what); Console.WriteStr(" in "); Console.WriteStr(a); Console.WriteLn
	END Note;

	PROCEDURE Skip (IN self: ActorVGrain.Id; VAR o: Order; IN what: ARRAY OF CHAR);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		s := what + " ignored"; Note(self, o, s)	(* недопустимое событие *)
	END Skip;

	PROCEDURE Pay (VAR o: Order);
	(* Запрос платёжке с тайм-аутом; ответ или Timeout придёт письмом. *)
		VAR c: Charge; bank: ActorVGrain.Id;
	BEGIN
		INC(o.tries); c.sum := o.sum;
		ActorVGrain.IdOf(banks, o.bank, bank);
		IF ~ActorVGrain.Request(bank, c, payMs, o.rid) THEN o.rid := 0 END
	END Pay;

	PROCEDURE (VAR o: Order) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
	(* Центральный диспетчер автомата: событие (WITH), затем состояние (CASE). *)
	BEGIN
		WITH m: Place DO
			CASE o.state OF
			| new: o.sum := m.sum; o.bank := m.bank; Go(self, o, awaitPay, "Place"); Pay(o)
			ELSE Skip(self, o, "Place")
			END
		| m: ActorV.Timeout DO
			IF (o.state = awaitPay) & (m.id = o.rid) THEN
				IF o.tries < maxTries THEN Note(self, o, "Timeout, retry"); Pay(o)
				ELSE Go(self, o, cancelled, "Timeout x3")
				END
			END
		| m: PayOk DO
			CASE o.state OF
			| awaitPay: IF ActorV.RequestId(m) = o.rid THEN Go(self, o, paid, "PayOk") END
			ELSE Skip(self, o, "PayOk")
			END
		| m: PayFail DO
			CASE o.state OF
			| awaitPay: Go(self, o, cancelled, "PayFail")
			ELSE Skip(self, o, "PayFail")
			END
		| m: Ship DO
			CASE o.state OF
			| paid: Go(self, o, shipped, "Ship")
			ELSE Skip(self, o, "Ship")
			END
		| m: Cancel DO
			CASE o.state OF
			| new, awaitPay, paid: Go(self, o, cancelled, "Cancel")
			ELSE Skip(self, o, "Cancel")
			END
		| m: ActorV.Started DO Note(self, o, "up")
		| m: ActorV.Stopping DO Note(self, o, "down")
		ELSE
		END
	END Handle;

	PROCEDURE (VAR b: Bank) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
	(* Платёжка 1 молчит на первые два запроса, платёжка 2 молчит всегда;
		больше 100 — отказ. *)
		VAR ok: PayOk; fail: PayFail;
	BEGIN
		WITH m: Charge DO
			INC(b.calls);
			IF (self.key = 1) & (b.calls > 2) THEN
				IF m.sum <= 100 THEN IF ActorV.Reply(ok) THEN END
				ELSIF ActorV.Reply(fail) THEN
				END
			END
		ELSE
		END
	END Handle;

	PROCEDURE Settle;
	(* Разбирать письма, пока есть готовые акторы и таймеры. *)
		VAR n: INTEGER;
	BEGIN
		REPEAT n := ActorV.Run(-1) UNTIL (ActorV.Ready() = 0) & (ActorV.Timers() = 0)
	END Settle;

	PROCEDURE Send (key: LONGINT; IN m: ActorV.Msg);
		VAR id: ActorVGrain.Id;
	BEGIN
		ActorVGrain.IdOf(orders, key, id); ASSERT(ActorVGrain.Tell(id, m), 100); Settle
	END Send;

	PROCEDURE Do*;
		VAR o: Order; b: Bank; none: ActorVGrain.NoTemp; one: ActorVGrain.Id; res, k: INTEGER;
			place: Place; ship: Ship; cancel: Cancel;
	BEGIN
		ActorVGrain.RegisterKind("order", o, none, ActorVGrain.NewMemStore(), orders, res);
		ActorVGrain.RegisterKind("bank", b, none, ActorVGrain.NewMemStore(), banks, res);
		ActorVGrain.SetIdle(orders, 1);
		place.sum := 50; place.bank := 1; Send(1, place);
		ActorVGrain.IdOf(orders, 1, one);
		REPEAT	(* выгрузка: снимок байтов записи; запрос в пути держит до срока *)
			k := ActorVGrain.Tick(orders, -1); Settle
		UNTIL ~ActorVGrain.Active(one);
		Send(1, ship);	(* поднимается из снимка: состояние paid *)
		Send(1, cancel);
		place.sum := 50; place.bank := 2; Send(2, place);
		place.sum := 500; place.bank := 1; Send(3, place);
		Send(4, cancel); Send(4, place)
	END Do;

END ObxActor15.
```

Run it in a component:

```
   ObxActor15.Do
```

or in the console:

```
echo 'ObxActor15.Do' | tools/run64.sh
```

The log shows:

```
order 1: up in new
order 1: new -> awaitPay (Place)
order 1: Timeout, retry in awaitPay
order 1: Timeout, retry in awaitPay
order 1: awaitPay -> paid (PayOk)
order 1: down in paid
order 1: up in paid
order 1: paid -> shipped (Ship)
order 1: Cancel ignored in shipped
order 2: up in new
order 2: new -> awaitPay (Place)
order 2: Timeout, retry in awaitPay
order 2: Timeout, retry in awaitPay
order 2: awaitPay -> cancelled (Timeout x3)
order 3: up in new
order 3: new -> awaitPay (Place)
order 3: awaitPay -> cancelled (PayFail)
order 4: up in new
order 4: new -> cancelled (Cancel)
order 4: Place ignored in cancelled
```

## A state machine in a record instead of a thread and a mutex

The usual way to drive an order is a thread (or task) that waits for payment, plus a mutex around
its fields so that a "cancel" from another thread does not catch the order in the middle of a
transition. Here there is no thread: the order's state is the number `state` and the data (`tries`,
`sum`, `rid`, `bank`) in the pointer-free record `Order`. Letters to one actor are handled strictly
one at a time, so a transition is a plain assignment and there is nothing to lock.

`Handle` is a central dispatcher in the style of Samek (QP) and Shalyto (automata-based
programming): `WITH` over the event outside, `CASE` over the state inside; anything not listed goes
to `Skip`, so an invalid event is ignored and logged. All transitions are in one place, like a state
table.

Waiting for payment is a state too, not a blocked thread: `Pay` sends `Charge` as a request
(`ActorVGrain.Request`, 20 ms) and returns. The answer `PayOk`/`PayFail` or a `Timeout` letter
arrives as an ordinary letter; the request number `rid` is kept in the record, so a late answer to an
old request does not change the state. After the third timeout the order is cancelled.

Since the whole state is the bytes of a record, the order can be passivated between any two letters:
the `Tick` loop passivates order 1 into a snapshot (`down in paid`; while a request to the payment
service is in flight, the actor is kept until its deadline), and the `Ship` letter activates it
from the snapshot (`up in paid`) and the machine continues where it stopped. The same snapshot serves
the journal (`SetLog`, section 18.1) and moving to another node.

Payment service 1 is silent on the first two requests, service 2 always; a sum above 100 is
refused: order 1 is paid on the third try, order 2 is cancelled by timeouts, order 3 by a refusal,
order 4 is cancelled before payment, and `Place` after cancellation is ignored.
