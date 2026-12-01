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

	PROCEDURE (VAR o: Order) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; VAR m: ActorV.Msg);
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

	PROCEDURE (VAR b: Bank) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; VAR m: ActorV.Msg);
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
