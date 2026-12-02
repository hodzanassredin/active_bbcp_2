# Overview by Example: ObxActor16

Five kinds of streams, one after another. Elements and letters are pointer-free records, there
are no allocations on the hot path, and there are no generics or closures: conditions and mappers
are records with methods. The example belongs to the guide `Actor/Docu/ru/Actors.md` (section 19,
Russian only for now). The interfaces of `ActorSeq`, `ActorRx`, `ActorFlow`, `ActorVStream` and
`ActorVWindow` are not agreed and may change.

1. `ActorSeq` - pull: a lazy chain `From -> Filter -> Map -> Take`, elements are read by `Next`.
2. `ActorRx` - push inside an actor: even numbers, square, a batch of three or after 50 ms (the
   `Buffer` stage sets an `ActorV.After` timer, the actor hands the `Tick` letter to `OnTick`).
3. `ActorFlow` - stages with demand: the source sends no more than the receiver's credit; stages
   exchange letters, inside a stage there is an `ActorRx` chain.
4. `ActorVStream` - a stream with subscribers (virtual actors by `Id`); `Accept` drops a repeat by
   position, `Unsubscribe` removes a subscriber.
5. `ActorVWindow` - a window by key: count and sum of a shop's sales per 100 ms; the end of a window
   arrives as an `ActorVRemind` reminder. The clock is our own (`Clock`), so the output does not
   depend on time.

```
MODULE ObxActor16;
	IMPORT Console, Strings, ActorV, ActorVGrain, ActorVRemind, ActorSeq, ActorRx, ActorFlow, ActorVStream, ActorVWindow;

	CONST
		sinkBatch = 4;

	TYPE
		(* 1. ActorSeq: элементы — записи без указателей *)
		Pair = RECORD (ActorSeq.Item) a, b: INTEGER END;
		Even = RECORD (ActorSeq.Pred) END;
		Square = RECORD (ActorSeq.Mapper) END;

		(* 2. ActorRx *)
		Num = RECORD (ActorV.Msg) x: INTEGER END;
		Big = RECORD (ActorV.Msg) v: INTEGER END;
		RxEven = RECORD (ActorRx.Pred) END;
		RxSquare = RECORD (ActorRx.Mapper) END;
		Printer = RECORD (ActorRx.Observer) END;
		Host = RECORD (ActorV.State)
			c: ActorRx.Chain; even: RxEven; sq: RxSquare; p: Printer;
			num: Num; big: Big; b: ActorRx.Batch
		END;

		(* 3. ActorFlow *)
		Limit = RECORD (ActorV.Msg) limit, pad: INTEGER END;
		Up = RECORD (ActorV.Msg) up: ActorV.Ref; batch, pad: INTEGER END;
		Source = RECORD (ActorV.State) out: ActorFlow.Out; next, limit: INTEGER END;
		Fwd = RECORD (ActorRx.Observer) out: ActorFlow.Out END;
		Stage = RECORD (ActorV.State)
			in: ActorFlow.In; fwd: Fwd;
			c: ActorRx.Chain; even: RxEven; num: Num
		END;
		Sink = RECORD (ActorV.State) in: ActorFlow.In; n, sum, ahead: INTEGER END;

		(* 4. ActorVStream *)
		Temp = RECORD (ActorVStream.Event) celsius, pad: INTEGER END;
		Watcher = RECORD (ActorVGrain.State) cur: ActorVStream.Cursor END;

		(* 5. ActorVWindow *)
		Sale = RECORD (ActorV.Msg) t, sum: LONGINT END;
		Shop = RECORD (ActorVGrain.State) w: ActorVWindow.Windows END;
		Report = RECORD (ActorVGrain.State) END;
		Clock = POINTER TO RECORD (ActorVRemind.Clock) t: LONGINT END;

	VAR
		watchers, shops, reports: ActorVGrain.Kind;
		clock: Clock; reportId: ActorVGrain.Id;

	PROCEDURE Say (IN s: ARRAY OF CHAR; n: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Console.WriteStr(s); Strings.IntToString(n, d); Console.WriteStr(d)
	END Say;

	PROCEDURE Settle;
	(* Разбирать письма, пока есть готовые акторы и таймеры. *)
		VAR n: INTEGER;
	BEGIN
		REPEAT n := ActorV.Run(-1) UNTIL (ActorV.Ready() = 0) & (ActorV.Timers() = 0)
	END Settle;

	(* ---- 1. Последовательность: тянем элементы по одному ---- *)

	PROCEDURE (VAR p: Even) Test (IN x: ActorSeq.Item): BOOLEAN;
	BEGIN RETURN ~ODD(x(ActorSeq.Int).v) END Test;

	PROCEDURE (VAR f: Square) Map (IN x: ActorSeq.Item; VAR y: ActorSeq.Item);
	BEGIN y(Pair).a := SHORT(x(ActorSeq.Int).v); y(Pair).b := y(Pair).a * y(Pair).a END Map;

	PROCEDURE Pull;
		VAR r: ActorSeq.Range; s: ActorSeq.Seq; e: Even; f: Square; i: ActorSeq.Int; p, out: Pair;
	BEGIN
		ActorSeq.SetRange(r, 1, MAX(LONGINT), 1);
		ActorSeq.From(s, r, i); ActorSeq.Filter(s, e); ActorSeq.Map(s, f, i, p); ActorSeq.Take(s, 4);
		WHILE s.Next(out) DO Say("seq: ", out.a); Say(" -> ", out.b); Console.WriteLn END
	END Pull;

	(* ---- 2. Rx внутри актора: чётные, квадрат, пачка по 3 или через 50 мс ---- *)

	PROCEDURE (VAR p: RxEven) Test (IN x: ActorV.Msg): BOOLEAN;
	BEGIN RETURN ~ODD(x(Num).x) END Test;

	PROCEDURE (VAR f: RxSquare) Map (IN x: ActorV.Msg; VAR y: ActorV.Msg);
	BEGIN y(Big).v := x(Num).x * x(Num).x END Map;

	PROCEDURE (VAR o: Printer) OnNext (IN x: ActorV.Msg);
		VAR b: Big; i: INTEGER;
	BEGIN
		WITH x: ActorRx.Batch DO
			Console.WriteStr("rx: batch");
			FOR i := 0 TO x.n - 1 DO
				IF ActorRx.Get(x, i, b) THEN Say(" ", b.v) END
			END;
			Console.WriteLn
		ELSE
		END
	END OnNext;

	PROCEDURE (VAR s: Host) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; no: INTEGER;
	BEGIN
		WITH m: ActorV.Started DO
			ActorRx.Init(s.c, self, 1, s.num);
			ActorRx.Filter(s.c, s.even); ActorRx.Map(s.c, s.sq, s.num, s.big);
			ActorRx.Buffer(s.c, 50, 3, s.b);
			no := ActorRx.Subscribe(s.c, s.p)
		| m: Num DO ok := ActorRx.Push(s.c, m)
		| m: ActorRx.Tick DO ok := ActorRx.OnTick(s.c, m)	(* таймер звена *)
		ELSE
		END
	END Receive;

	PROCEDURE Rx;
		VAR kind: ActorV.Kind; h: Host; r, none: ActorV.Ref; res, i: INTEGER; m: Num;
	BEGIN
		ActorV.RegisterKind(h, kind, res); ActorV.Clear(none);
		ASSERT(ActorV.Spawn(kind, none, r), 100);
		FOR i := 1 TO 10 DO m.x := i; ASSERT(ActorV.Tell(r, m), 101) END;
		Settle	(* пачка 4 16 36 — по числу; 64 100 — по таймеру *)
	END Rx;

	(* ---- 3. Стадии со спросом: источник, фильтр, приёмник ---- *)

	PROCEDURE (VAR o: Fwd) OnNext (IN x: ActorV.Msg);
	BEGIN
		ASSERT(ActorFlow.Emit(o.out, x), 60)	(* просит не больше кредита выхода: место есть *)
	END OnNext;

	PROCEDURE (VAR s: Source) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; item: Num;
	BEGIN
		WITH m: Limit DO s.limit := m.limit; s.next := 1
		| m: ActorFlow.Demand DO
			ok := ActorFlow.OnDemand(s.out, m);
			item.x := s.next;
			WHILE (s.next <= s.limit) & ActorFlow.Emit(s.out, item) DO INC(s.next); item.x := s.next END;	(* FALSE — кредит кончился *)
			IF (s.next > s.limit) & ~s.out.finished THEN ActorFlow.Finish(s.out, self) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Stage) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; no: INTEGER;
	BEGIN
		WITH m: Up DO
			ActorRx.Init(s.c, self, 1, s.num); ActorRx.Filter(s.c, s.even);
			no := ActorRx.Subscribe(s.c, s.fwd);
			ok := ActorFlow.Connect(s.in, self, m.up, m.batch)
		| m: ActorFlow.Demand DO
			ok := ActorFlow.OnDemand(s.fwd.out, m); ActorFlow.Refill(s.in, self, ActorFlow.Credit(s.fwd.out))
		| m: Num DO
			IF ActorFlow.Got(s.in, m) THEN ok := ActorRx.Push(s.c, m) END;
			ActorFlow.Refill(s.in, self, ActorFlow.Credit(s.fwd.out))
		| m: ActorFlow.Complete DO
			IF ActorFlow.OnComplete(s.in, m) THEN ActorRx.Complete(s.c); ActorFlow.Finish(s.fwd.out, self) END
		ELSE
		END
	END Receive;

	PROCEDURE (VAR s: Sink) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR ok: BOOLEAN;
	BEGIN
		WITH m: Up DO ok := ActorFlow.Connect(s.in, self, m.up, m.batch)
		| m: Num DO
			s.ahead := MAX(s.ahead, ActorFlow.Pending(s.in));
			IF ActorFlow.Got(s.in, m) THEN INC(s.n); INC(s.sum, m.x) END;
			ActorFlow.Refill(s.in, self, sinkBatch)
		| m: ActorFlow.Complete DO
			IF ActorFlow.OnComplete(s.in, m) THEN
				Say("flow: ", s.n); Say(" items, sum ", s.sum);
				IF s.ahead <= sinkBatch THEN Console.WriteStr(", never asked for more than the batch") END;
				Console.WriteLn
			END
		ELSE
		END
	END Receive;

	PROCEDURE Flow;
		VAR ks: ActorV.Kind; kt: ActorV.Kind; kk: ActorV.Kind; src: Source; st: Stage; sk: Sink;
			a, b, c, none: ActorV.Ref; res: INTEGER; lim: Limit; up: Up;
	BEGIN
		ActorV.RegisterKind(src, ks, res); ActorV.RegisterKind(st, kt, res); ActorV.RegisterKind(sk, kk, res);
		ActorV.Clear(none); lim.limit := 20;
		ASSERT(ActorV.SpawnWith(ks, none, lim, NIL, a), 100);
		up.up := a; up.batch := 8;
		ASSERT(ActorV.SpawnWith(kt, none, up, NIL, b), 101);
		up.up := b; up.batch := sinkBatch;
		ASSERT(ActorV.SpawnWith(kk, none, up, NIL, c), 102);
		Settle
	END Flow;

	(* ---- 4. Поток с подписчиками: виртуальные акторы ---- *)

	PROCEDURE (VAR w: Watcher) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Temp DO
			IF ActorVStream.Accept(w.cur, m) THEN	(* FALSE — повтор *)
				Say("stream: watcher ", self.key); Say(" got ", m.celsius); Say(" at pos ", m.pos); Console.WriteLn
			END
		ELSE
		END
	END Handle;

	PROCEDURE Stream;
		VAR k: ActorVGrain.Kind; w: Watcher; none: ActorVGrain.NoTemp; s, a, b: ActorVGrain.Id;
			res: INTEGER; e: Temp;
	BEGIN
		ActorVGrain.RegisterKind("watcher", w, none, NIL, watchers, res);
		ActorVStream.NewKind("sensors", NIL, k, res);	(* без хранилища — лёгкий поток *)
		ActorVStream.StreamId(k, "sensors", "room-1", s);
		ActorVGrain.IdOf(watchers, 1, a); ActorVGrain.IdOf(watchers, 2, b);
		ASSERT(ActorVStream.Subscribe(s, a, 0), 100); ASSERT(ActorVStream.Subscribe(s, b, 0), 101);
		e.celsius := 21; ASSERT(ActorVStream.Publish(s, e), 102); Settle;
		ASSERT(ActorVStream.Unsubscribe(s, b), 103); Settle;
		e.celsius := 23; ASSERT(ActorVStream.Publish(s, e), 104); Settle
	END Stream;

	(* ---- 5. Окно по ключу: продажи магазина за 100 мс ---- *)

	PROCEDURE (c: Clock) Now (): LONGINT;
	BEGIN RETURN c.t END Now;

	PROCEDURE (VAR s: Shop) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
		VAR ok: BOOLEAN; n: INTEGER;
	BEGIN
		WITH m: Sale DO
			IF s.w.size = 0 THEN ActorVWindow.Init(s.w, 100, 100) END;
			ok := ActorVWindow.Add(s.w, m.t, m.sum); ok := ActorVWindow.Arm(s.w, self, 1)	(* напоминание на конец окна *)
		| m: ActorVRemind.Reminder DO n := ActorVWindow.Due(s.w, self, reportId, 1)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR r: Report) Handle (IN self: ActorVGrain.Id; VAR t: ActorVGrain.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: ActorVWindow.Result DO
			Say("window: shop ", m.key); Say(" until ", m.end); Say(": ", m.count); Say(" sales, ", m.sum); Console.WriteLn
		ELSE
		END
	END Handle;

	PROCEDURE Tick (now: LONGINT);
		VAR n: INTEGER;
	BEGIN
		clock.t := now; n := ActorVRemind.Fire(-1); Settle
	END Tick;

	PROCEDURE Sell (shop: LONGINT; t, sum: LONGINT);
		VAR id: ActorVGrain.Id; e: Sale;
	BEGIN
		ActorVGrain.IdOf(shops, shop, id); e.t := t; e.sum := sum;
		ASSERT(ActorVGrain.Tell(id, e), 100); Settle
	END Sell;

	PROCEDURE Window;
		VAR s: Shop; r: Report; none: ActorVGrain.NoTemp; res: INTEGER;
	BEGIN
		ActorVGrain.RegisterKind("shop", s, none, NIL, shops, res);
		ActorVGrain.RegisterKind("report", r, none, NIL, reports, res);
		ActorVGrain.IdOf(reports, 1, reportId);
		NEW(clock); clock.t := 1000; ActorVRemind.Open(ActorVGrain.NewMemStore(), clock);	(* свои часы: вывод не зависит от времени *)
		Sell(1, 1000, 10); Sell(1, 1010, 20); Sell(1, 1050, 30);
		Sell(2, 1120, 5); Sell(2, 1170, 7);
		Tick(1100);	(* окно магазина 1 закрылось *)
		Tick(1200)	(* окно магазина 2 *)
	END Window;

	PROCEDURE Do*;
	BEGIN
		Pull; Rx; Flow; Stream; Window
	END Do;

END ObxActor16.
```

Run it in a component:

```
   ObxActor16.Do
```

or in the console:

```
echo 'ObxActor16.Do' | tools/run64.sh
```

The log shows:

```
seq: 2 -> 4
seq: 4 -> 16
seq: 6 -> 36
seq: 8 -> 64
rx: batch 4 16 36
rx: batch 64 100
flow: 10 items, sum 110, never asked for more than the batch
stream: watcher 1 got 21 at pos 1
stream: watcher 2 got 21 at pos 1
stream: watcher 1 got 23 at pos 2
window: shop 1 until 1100: 3 sales, 60
window: shop 2 until 1200: 2 sales, 12
```

## What the log shows

- `seq`: `Take(4)` stopped the chain - the `Range` source is endless, extra numbers were not read.
- `rx`: the batch `4 16 36` left by count, the batch `64 100` by the timer 50 ms after its first element.
- `flow`: the receiver asks for four elements at a time (`sinkBatch`) and never held more than it
  asked for; twenty numbers of the source arrived as ten even ones, the sum is 110.
- `stream`: a light stream (no store): the position is a counter; watcher 2 did not get the second
  event after `Unsubscribe`. A reliable stream (with a journal) catches up on what was missed.
- `window`: shop 1 closed the window `[1000, 1100)` (three sales, 60), shop 2 the window
  `[1100, 1200)` (two sales, 12); each key counts its own windows in its own state.
