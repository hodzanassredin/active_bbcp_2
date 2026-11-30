# Overview by Example: ObxCluster

Accounts in a cluster: eight accounts are virtual actors on a shared journal, a transfer is a saga,
and a node is lost in the middle of the run. The example belongs to the guide
[Actor/Docu/Cluster.md](../../Actor/Docu/Cluster.md).

The short run in `Do` keeps both nodes in one process, with a network and a journal in memory. Nodes
A and B hold the accounts, the client addresses them by number, and node A is lost while the fourth
transfer is between the debit and the credit. The same actors run in five processes as the scenario
`obxcluster` of `tools/test-cluster.sh`: there the journal is a Raft cluster and the members come
from the membership service.

```
MODULE ObxCluster;
(** Счета в кластере: виртуальные акторы на журнале Raft, переводы сагой.

	Счёт — виртуальный актор вида "acct" (ActorGrain): адрес — номер
	счёта, состояние — поток "acct.<номер>" общего журнала. Перевод —
	сага из трёх шагов: списать у источника, зачислить получателю, при
	отказе зачисления вернуть списание. Каждый шаг — команда счёту с
	номером операции id*3 + шаг; счёт помнит номера и на повтор отвечает
	прежним итогом, поэтому перевод не применяется дважды.

	Память счёта о номерах ограничена и не растёт с потоком: это окно из
	maxOps номеров подряд, начиная с нижней границы low. Границу ведёт
	клиент: она равна 3 * (первый незаконченный перевод), и каждая команда
	Move несёт её с собой. Перевод закончен, когда его итог записан в
	журнал координатора, поэтому команда с номером ниже границы — всегда
	повтор уже решённого шага; счёт её не исполняет. Пока место номера
	не занял новый, счёт отвечает прежним итогом, после — отказом stale.
	Номер в окне либо записан (ответ — прежний итог), либо новый
	(исполняется и записывается). Граница входит в событие Moved и в
	снимок, поэтому после падения и пассивации счёт помнит её. Клиент не
	начинает перевод, чьи номера выходят за окно, значит, в работе
	одновременно не больше maxOps DIV 3 переводов, а длина потока не
	ограничена.

	Координатор перевода — тоже виртуальный актор ("xfer", ключ — номер
	перевода). Он не держит адресов счетов: шаг саги он отдаёт клиенту
	письмом Cmd, клиент исполняет команду и отвечает Done. Журнал
	координатора хранит только состояние шага, поэтому падение узла не
	теряет перевод: воплощение поднимется на другом узле и продолжит с
	записанного шага.

	Клиент — актор узла: он рассылает Begin и Tick координаторам,
	исполняет их команды и собирает итог. Tick — часы тайм-аута: если
	ответа на шаг нет retryMs, координатор повторяет шаг, а поднятое
	заново воплощение снова присылает текущий шаг. Сценарий может терять
	первый ответ шага (SetDropStep): тогда шаг исполняется повторно, и
	счёт обязан ответить прежним итогом из списка номеров.

	Когда все переводы закончены, клиент выжидает тишину, чтобы счета
	пассивировались, и повторяет первые шаги: ответ после восстановления
	из снимка должен совпасть с записанным, а для перевода, чей номер
	счёт уже забыл, — быть отказом stale. Затем он собирает остатки и
	сверяет их с итогами переводов (conserved), поэтому потеря остатка
	или номеров при Restore видна.

	Короткий прогон Do — два узла в памяти: счета и переводы идут через
	ActorGrain на общем журнале, один узел теряется посреди работы. Run —
	тот же прогон с заданным числом переводов и пассивацией: им тест
	гонит поток, много длиннее окна.
	Кластер в процессах — Actor_devCluster, сценарий obxcluster. *)

	IMPORT Tasks, Services, Console, Strings, Stores,
		ActorCore, ActorJournal, ActorPersist, ActorNet, ActorNetMem, ActorSim, ActorGrain;

	CONST
		accounts* = 8;	(** счетов в примере *)
		initial* = 1000;	(** начальный остаток каждого счёта *)
		limit* = 1300;	(** предел остатка: обычное зачисление сверх него отклоняется *)
		maxTransfers* = 4096;	(** предел числа переводов клиента *)
		maxOps* = 128;	(** окно счёта: столько номеров операций подряд он помнит *)
		(* состояния координатора *)
		begun* = 0; withdrawn* = 1; done* = 2; refunding* = 3; refunded* = 4; failed* = 5;
		notStarted = -1;
		steps = 3;	(** шагов перевода: списание, зачисление, возврат *)
		window* = maxOps DIV steps;	(** переводов в работе одновременно: их номера помещаются в окно счёта *)
		verifyBatch = 16;	(* проверочных повторов в пути одновременно *)
		verifyPatience = 20;	(* проходов клиента без ответа до нового прохода проверки *)
		verifyGiveUp = 30;	(* проходов проверки подряд без единого ответа до отказа от неё *)
		(** место номера операции относительно окна счёта (Account.Place) *)
		fresh* = 0;	(** в окне, ещё не исполнялась *)
		seen* = 1;	(** итог записан *)
		stale* = 2;	(** ниже границы и уже не записан: перевод давно закончен *)
		early* = 3;	(** выше окна: клиент обогнал границу *)
		(** переключатели мутаций — только для тестов *)
		mutNoWindow* = 0;	(** счёт не смотрит на нижнюю границу окна *)
		quietDrives = 3;	(** проходов клиента без работы до проверки повтором *)

	TYPE
		Name = ActorCore.Name;
		Msg = ActorCore.Msg;

		(* --- письма между узлами --------------------------------------------- *)
		Move* = POINTER TO RECORD (ActorNet.Msg)
			op*: LONGINT; sum*: INTEGER;
			low*: LONGINT	(** все номера ниже low решены: их переводы закончены *)
		END;
		Reply* = POINTER TO RECORD (ActorNet.Msg)
			op*: LONGINT; ok*: BOOLEAN;
			stale*: BOOLEAN	(** номер ниже границы окна и забыт: команда не исполнялась, ok не значим *)
		END;
		Begin* = POINTER TO RECORD (ActorNet.Msg) id*: LONGINT; from*, to*, sum*: INTEGER END;
		Tick* = POINTER TO RECORD (ActorNet.Msg) END;
		Done* = POINTER TO RECORD (ActorNet.Msg) id*: LONGINT; op*: LONGINT; ok*: BOOLEAN END;
		Cmd* = POINTER TO RECORD (ActorNet.Msg) id*: LONGINT; state*: INTEGER; op*: LONGINT; acc*, sum*: INTEGER; retry*: BOOLEAN END;
		Finished* = POINTER TO RECORD (ActorNet.Msg) id*: LONGINT; state*: INTEGER END;
		Stats* = POINTER TO RECORD (ActorNet.Msg) acc*: INTEGER END;
		StatsReply* = POINTER TO RECORD (ActorNet.Msg) acc*, balance*, n*, dups*: INTEGER END;

		(* --- местные письма клиенту ------------------------------------------ *)
		Drive* = POINTER TO RECORD (Msg) END;
		Report* = POINTER TO RECORD (Msg)
			done*, failed*, refunded*, total*, sum*, expect*, applied*, dups*: INTEGER;
			retries*, rejectedRetries*, coordRetries*: INTEGER;
			verified*, verifyBad*: INTEGER;
			stale*: INTEGER;	(** проверочных повторов ниже границы окна, чей итог счёт уже забыл: не исполнены *)
			losses*: INTEGER;	(** сколько первых ответов шага потеряно *)
			bal*: ARRAY accounts OF INTEGER;
			conserved*, good*: BOOLEAN
		END;

		(* --- события --------------------------------------------------------- *)
		Moved* = POINTER TO RECORD (ActorPersist.Event)
			op*: LONGINT; sum*: INTEGER; ok*: BOOLEAN;
			low*: LONGINT	(** граница окна на момент операции *)
		END;
		Step* = POINTER TO RECORD (ActorPersist.Event)
			id*: LONGINT; from*, to*, sum*, state*: INTEGER
		END;

		(** Счёт: остаток и окно номеров применённых операций. Номер op из
			[low, low + maxOps) лежит в месте op MOD maxOps; место занято им,
			если ops[место] = op. *)
		Account* = POINTER TO RECORD (ActorGrain.Actor)
			balance*: INTEGER;
			low*: LONGINT;	(** нижняя граница окна; не убывает *)
			ops*: ARRAY maxOps OF LONGINT;
			oks*: ARRAY maxOps OF BOOLEAN;
			n*: INTEGER;	(** применено операций за всю жизнь счёта *)
			dups*: INTEGER	(** сколько раз событие с прежним номером или вне окна всё же пришло *)
		END;

		(** Координатор перевода: шаг саги и его состояние. *)
		Coord* = POINTER TO RECORD (ActorGrain.Actor)
			started*: BOOLEAN; id*: LONGINT; from*, to*, sum*, state*: INTEGER;
			lastMs: LONGINT	(* время последней отдачи шага; тайм-аут повтора *)
		END;

		(** Клиент узла: рассылка Begin и Tick, исполнение команд, итог. *)
		Client* = POINTER TO RECORD (ActorCore.Actor)
			n*, head*: LONGINT; finished*: INTEGER;
			lowId*: INTEGER;	(** первый незаконченный перевод: 3 * lowId — граница окна в Move *)
			sequential*, verbose*: BOOLEAN; pace*: INTEGER;
			sink*: ActorCore.Ref;
			state*: ARRAY maxTransfers OF INTEGER;
			begun*: ARRAY maxTransfers OF BOOLEAN;
			statsGot*: ARRAY accounts OF BOOLEAN;
			statBal*, statN*, statDups*: ARRAY accounts OF INTEGER;
			drives*: INTEGER;
			reporting*, reported*: BOOLEAN;
			(* повтор шага: первый ответ шага dropStep теряется, ответ на
			   повтор считается; тишина перед проверкой и её итог *)
			dropStep, quiet*: INTEGER;
			verifying*: BOOLEAN;
			dropped, repeating: ARRAY maxTransfers OF SET;
			verifyPending, verifyExpected: ARRAY maxTransfers OF BOOLEAN;
			verifyCursor, verifyOut, verifyIdle, verifyStalls: INTEGER;	(* следующий к проверке, в пути, проходов без ответа, пустых проходов проверки *)
			retries*, rejectedRetries*, coordRetries*: INTEGER;
			verified*, verifyBad*, losses*: INTEGER;
			stale*: INTEGER;
			acct*: ARRAY accounts OF ActorCore.Ref;
			coord*: ARRAY maxTransfers OF ActorCore.Ref
		END;

		Printer = POINTER TO RECORD (ActorCore.Actor) END;
		Driver = POINTER TO RECORD (Tasks.Job)
			client: ActorCore.Ref; n: INTEGER; drive: Drive;
			crashAt: INTEGER;	(* узел теряется, когда закончено столько переводов *)
			start, budget: LONGINT;	(* начало прогона и его предел, мс *)
			other: ActorGrain.Cluster	(* второй узел: ему тоже идут тики простоя *)
		END;

	VAR
		mutations*: SET;	(** порчи для тестов; в работе пусто *)
		lastReport-: Report;	(** итог последнего прогона Do или Run *)
		lastActivations-: INTEGER;	(** сколько раз в нём узел клиента поднимал счета и координаторы *)
		cl: ActorGrain.Cluster;
		lastClient: Client;
		pendingN: LONGINT; pendingPace: INTEGER;
		pendingSeq, pendingVerbose: BOOLEAN; pendingSink: ActorCore.Ref;
		demoDone, crashed, verboseRun: BOOLEAN;
		runs: INTEGER;	(* прогонов Run в этом процессе *)
		net: ActorNetMem.Net;
		retryMs: LONGINT;	(* тишина без ответа до повтора шага; 0 — повтор на каждый Tick *)
		dropStep: INTEGER;	(* шаг, чей первый ответ теряется; -1 — не терять *)

	(* --- номера --------------------------------------------------------------- *)

	PROCEDURE Key (i: INTEGER; OUT s: ARRAY OF CHAR);
	BEGIN
		Strings.IntToString(i, s)
	END Key;

	PROCEDURE WInt (x: LONGINT);
		VAR s: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Console.WriteStr(s)
	END WInt;

	PROCEDURE Plan* (id: LONGINT; OUT from, to, sum: INTEGER);
	(** Пост: счёт-источник, счёт-получатель и сумма перевода id. *)
	BEGIN
		from := SHORT(id MOD accounts);
		to := SHORT((id * 3 + 1) MOD accounts);
		IF to = from THEN to := SHORT((to + 1) MOD accounts) END;
		sum := 100 + SHORT((id * 137) MOD 1400)
	END Plan;

	PROCEDURE SetCluster* (c: ActorGrain.Cluster);
	(** Пред: c # NIL — 20. Пост: кластер, в котором клиент адресует счета. *)
	BEGIN
		ASSERT(c # NIL, 20);
		cl := c
	END SetCluster;

	PROCEDURE SetRetry* (ms: LONGINT);
	(** Пост: координатор повторяет шаг, если ответа нет ms мс; 0 — повтор
		на каждый Tick. *)
	BEGIN
		retryMs := ms
	END SetRetry;

	PROCEDURE SetDropStep* (step: INTEGER);
	(** Пост: первый ответ шага step каждого перевода теряется, чтобы шаг
		исполнился повторно; -1 — не терять. *)
	BEGIN
		ASSERT((step >= -1) & (step < steps), 20);
		dropStep := step
	END SetDropStep;

	PROCEDURE Progress* (): INTEGER;
	(** Пост: сколько переводов клиента узла уже закончено. *)
	BEGIN
		IF lastClient = NIL THEN RETURN 0 ELSE RETURN lastClient.finished END
	END Progress;

	PROCEDURE Active* (): LONGINT;
	(** Пост: перевод, который последовательный клиент ведёт сейчас; -1 — нет. *)
	BEGIN
		IF (lastClient = NIL) OR ~lastClient.sequential THEN RETURN -1 END;
		RETURN lastClient.head
	END Active;

	PROCEDURE Status* (OUT drives, n, finished: INTEGER; OUT reporting, reported: BOOLEAN);
	(** Пост: счётчики клиента узла: тиков, переводов, законченных, фазы итога. *)
	BEGIN
		drives := 0; n := 0; finished := 0; reporting := FALSE; reported := FALSE;
		IF lastClient # NIL THEN
			drives := lastClient.drives; n := SHORT(lastClient.n); finished := lastClient.finished;
			reporting := lastClient.reporting; reported := lastClient.reported
		END
	END Status;

	PROCEDURE ActiveState* (): INTEGER;
	(** Пост: состояние текущего перевода последовательного клиента; notStarted — нет. *)
	BEGIN
		IF (lastClient = NIL) OR ~lastClient.sequential OR (lastClient.head >= lastClient.n) THEN RETURN notStarted END;
		RETURN lastClient.state[lastClient.head]
	END ActiveState;

	PROCEDURE Final* (state: INTEGER): BOOLEAN;
	BEGIN
		RETURN (state = done) OR (state = refunded) OR (state = failed)
	END Final;

	(* --- письма --------------------------------------------------------------- *)

	PROCEDURE (m: Move) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.op); wr.WriteInt(m.sum); wr.WriteLong(m.low)
	END Write;

	PROCEDURE (m: Move) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.op); rd.ReadInt(m.sum); rd.ReadLong(m.low)
	END Read;

	PROCEDURE (m: Reply) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.op); wr.WriteBool(m.ok); wr.WriteBool(m.stale)
	END Write;

	PROCEDURE (m: Reply) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.op); rd.ReadBool(m.ok); rd.ReadBool(m.stale)
	END Read;

	PROCEDURE (m: Begin) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.id); wr.WriteInt(m.from); wr.WriteInt(m.to); wr.WriteInt(m.sum)
	END Write;

	PROCEDURE (m: Begin) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.id); rd.ReadInt(m.from); rd.ReadInt(m.to); rd.ReadInt(m.sum)
	END Read;

	PROCEDURE (m: Tick) Write- (VAR wr: Stores.Writer);
	END Write;

	PROCEDURE (m: Tick) Read- (VAR rd: Stores.Reader);
	END Read;

	PROCEDURE (m: Done) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.id); wr.WriteLong(m.op); wr.WriteBool(m.ok)
	END Write;

	PROCEDURE (m: Done) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.id); rd.ReadLong(m.op); rd.ReadBool(m.ok)
	END Read;

	PROCEDURE (m: Cmd) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.id); wr.WriteInt(m.state); wr.WriteLong(m.op);
		wr.WriteInt(m.acc); wr.WriteInt(m.sum); wr.WriteBool(m.retry)
	END Write;

	PROCEDURE (m: Cmd) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.id); rd.ReadInt(m.state); rd.ReadLong(m.op);
		rd.ReadInt(m.acc); rd.ReadInt(m.sum); rd.ReadBool(m.retry)
	END Read;

	PROCEDURE (m: Finished) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.id); wr.WriteInt(m.state)
	END Write;

	PROCEDURE (m: Finished) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.id); rd.ReadInt(m.state)
	END Read;

	PROCEDURE (m: Stats) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteInt(m.acc)
	END Write;

	PROCEDURE (m: Stats) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadInt(m.acc)
	END Read;

	PROCEDURE (m: StatsReply) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteInt(m.acc); wr.WriteInt(m.balance); wr.WriteInt(m.n); wr.WriteInt(m.dups)
	END Write;

	PROCEDURE (m: StatsReply) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadInt(m.acc); rd.ReadInt(m.balance); rd.ReadInt(m.n); rd.ReadInt(m.dups)
	END Read;

	(* --- события -------------------------------------------------------------- *)

	PROCEDURE (e: Moved) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		e.Externalize^(wr); wr.WriteVersion(1);
		wr.WriteLong(e.op); wr.WriteInt(e.sum); wr.WriteBool(e.ok); wr.WriteLong(e.low)
	END Externalize;

	PROCEDURE (e: Moved) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		e.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(1, 1, v); IF rd.cancelled THEN RETURN END;
		rd.ReadLong(e.op); rd.ReadInt(e.sum); rd.ReadBool(e.ok); rd.ReadLong(e.low)
	END Internalize;

	PROCEDURE (e: Step) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		e.Externalize^(wr); wr.WriteVersion(0); wr.WriteLong(e.id);
		wr.WriteInt(e.from); wr.WriteInt(e.to); wr.WriteInt(e.sum); wr.WriteInt(e.state)
	END Externalize;

	PROCEDURE (e: Step) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		e.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadLong(e.id); rd.ReadInt(e.from); rd.ReadInt(e.to); rd.ReadInt(e.sum); rd.ReadInt(e.state)
	END Internalize;

	(* --- счёт ---------------------------------------------------------------- *)

	PROCEDURE (a: Account) Place* (op, low: LONGINT): INTEGER, NEW;
	(** Пред: op >= 0 — 20. Пост: место номера op при границе
		MAX(a.low, low): seen — итог ещё записан в месте op MOD maxOps
		(хотя бы и ниже границы), stale — ниже границы и уже не записан,
		early — выше окна, fresh — в окне и не исполнялся. Состояние счёта
		не меняется. *)
	BEGIN
		ASSERT(op >= 0, 20);
		IF a.low > low THEN low := a.low END;
		IF a.ops[SHORT(op MOD maxOps)] = op THEN RETURN seen
		ELSIF (op < low) & ~(mutNoWindow IN mutations) THEN RETURN stale
		ELSIF op >= low + maxOps THEN RETURN early
		ELSE RETURN fresh
		END
	END Place;

	PROCEDURE Fits* (balance: INTEGER; op: LONGINT; sum: INTEGER): BOOLEAN;
	(** Пост: проходит ли операция шага op MOD 3 по остатку balance:
		списание — не ниже нуля, зачисление — не выше предела, возврат —
		всегда. Границы входят в допуск: 0 после списания и ровно предел
		после зачисления проходят. *)
		VAR step: INTEGER;
	BEGIN
		step := SHORT(op MOD steps);
		IF step = 0 THEN RETURN balance + sum >= 0
		ELSIF step = 1 THEN RETURN balance + sum <= limit
		ELSE RETURN TRUE
		END
	END Fits;

	PROCEDURE (a: Account) Apply* (e: ActorPersist.Event);
	(* Граница поднимается событием, поэтому повтор журнала приводит счёт к
		той же границе и тому же окну. Событие вне окна или с уже записанным
		номером — порча: оно считается в dups, а деньги двигает, чтобы порчу
		показала и сверка остатков. *)
		VAR i: INTEGER;
	BEGIN
		WITH e: Moved DO
			IF e.low > a.low THEN a.low := e.low END;
			i := SHORT(e.op MOD maxOps);
			IF (e.op < a.low) OR (e.op >= a.low + maxOps) OR (a.ops[i] = e.op) THEN
				INC(a.dups)
			ELSE
				a.ops[i] := e.op; a.oks[i] := e.ok	(* прежний номер места ниже границы и больше не нужен *)
			END;
			INC(a.n);
			IF e.ok THEN INC(a.balance, e.sum) END
		ELSE
		END
	END Apply;

	PROCEDURE (a: Account) Handle* (c: ActorCore.Context; m: Msg);
		VAR e: Moved; r: Reply; s: StatsReply;
	BEGIN
		WITH m: Move DO
			IF m.op < 0 THEN RETURN END;
			CASE a.Place(m.op, m.low) OF
			| fresh:
				NEW(e); e.op := m.op; e.sum := m.sum; e.ok := Fits(a.balance, m.op, m.sum);
				e.low := MAX(a.low, m.low);
				a.Persist(c, e, m.op)
			| seen:	(* повтор: прежний итог, деньги не двигаются *)
				NEW(r); r.op := m.op; r.ok := a.oks[SHORT(m.op MOD maxOps)]; r.stale := FALSE; c.Respond(r)
			| stale:	(* перевод давно закончен, итог забыт: команда не исполняется *)
				NEW(r); r.op := m.op; r.ok := FALSE; r.stale := TRUE; c.Respond(r)
			| early:	(* клиент обогнал окно: молчим, он повторит с новой границей *)
			END
		| m: Stats DO
			NEW(s); s.acc := m.acc; s.balance := a.balance; s.n := a.n; s.dups := a.dups; c.Respond(s)
		ELSE
		END
	END Handle;

	PROCEDURE (a: Account) Persisted* (c: ActorCore.Context; e: ActorPersist.Event);
		VAR r: Reply;
	BEGIN
		WITH e: Moved DO NEW(r); r.op := e.op; r.ok := e.ok; r.stale := FALSE; c.Respond(r) ELSE END
	END Persisted;

	PROCEDURE (a: Account) Externalize- (VAR wr: Stores.Writer);
		VAR i: INTEGER;
	BEGIN
		wr.WriteVersion(1); wr.WriteInt(a.balance); wr.WriteLong(a.low); wr.WriteInt(a.n); wr.WriteInt(a.dups);
		FOR i := 0 TO maxOps - 1 DO wr.WriteLong(a.ops[i]); wr.WriteBool(a.oks[i]) END
	END Externalize;

	PROCEDURE (a: Account) Internalize- (VAR rd: Stores.Reader);
		VAR v, i: INTEGER;
	BEGIN
		rd.ReadVersion(1, 1, v); IF rd.cancelled THEN RETURN END;
		rd.ReadInt(a.balance); rd.ReadLong(a.low); rd.ReadInt(a.n); rd.ReadInt(a.dups);
		FOR i := 0 TO maxOps - 1 DO rd.ReadLong(a.ops[i]); rd.ReadBool(a.oks[i]) END
	END Internalize;

	PROCEDURE (a: Account) Restore* (s: Stores.Store);
		VAR i: INTEGER;
	BEGIN
		WITH s: Account DO
			a.balance := s.balance; a.low := s.low; a.n := s.n; a.dups := s.dups;
			FOR i := 0 TO maxOps - 1 DO a.ops[i] := s.ops[i]; a.oks[i] := s.oks[i] END
		ELSE
		END
	END Restore;

	PROCEDURE NewAccount* (): ActorCore.Actor;
		VAR a: Account; i: INTEGER;
	BEGIN
		NEW(a); a.balance := initial; a.low := 0; a.n := 0; a.dups := 0;
		FOR i := 0 TO maxOps - 1 DO a.ops[i] := -1 END;	(* место свободно: номера неотрицательны *)
		RETURN a
	END NewAccount;

	(* --- координатор ---------------------------------------------------------- *)

	PROCEDURE (k: Coord) Apply* (e: ActorPersist.Event);
	BEGIN
		WITH e: Step DO
			k.started := TRUE; k.id := e.id; k.from := e.from; k.to := e.to;
			k.sum := e.sum; k.state := e.state
		ELSE
		END
	END Apply;

	PROCEDURE (k: Coord) Save (c: ActorCore.Context; s: INTEGER), NEW;
		VAR e: Step;
	BEGIN
		NEW(e); e.id := k.id; e.from := k.from; e.to := k.to; e.sum := k.sum; e.state := s;
		k.Persist(c, e, k.id * 3 + s)
	END Save;

	PROCEDURE (k: Coord) Push (c: ActorCore.Context; retry: BOOLEAN), NEW;
	(* Отдать отправителю текущий шаг или итог; retry — шаг повторяется. *)
		VAR s: ActorCore.Ref; cmd: Cmd; f: Finished;
	BEGIN
		s := c.Sender();
		IF (s = NIL) OR ~k.started THEN RETURN END;
		k.lastMs := Services.Ticks();
		IF Final(k.state) THEN
			NEW(f); f.id := k.id; f.state := k.state; c.Tell(s, f)
		ELSE
			NEW(cmd); cmd.id := k.id; cmd.state := k.state; cmd.retry := retry;
			CASE k.state OF
			| begun: cmd.op := k.id * 3; cmd.acc := k.from; cmd.sum := -k.sum
			| withdrawn: cmd.op := k.id * 3 + 1; cmd.acc := k.to; cmd.sum := k.sum
			| refunding: cmd.op := k.id * 3 + 2; cmd.acc := k.from; cmd.sum := k.sum
			END;
			c.Tell(s, cmd)
		END
	END Push;

	PROCEDURE (k: Coord) Handle* (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: Begin DO
			IF ~k.started THEN
				k.started := TRUE; k.id := m.id; k.from := m.from; k.to := m.to; k.sum := m.sum;
				k.Save(c, begun)
			ELSE k.Push(c, TRUE)
			END
		| m: Tick DO
			(* тайм-аут ответа: молчим, пока шаг молод, и повторяем позже *)
			IF (retryMs <= 0) OR (Services.Ticks() - k.lastMs >= retryMs) THEN k.Push(c, TRUE) END
		| m: Done DO
			IF (k.state = begun) & (m.id = k.id) & (m.op = k.id * 3) THEN
				IF m.ok THEN k.Save(c, withdrawn) ELSE k.Save(c, failed) END
			ELSIF (k.state = withdrawn) & (m.id = k.id) & (m.op = k.id * 3 + 1) THEN
				IF m.ok THEN k.Save(c, done) ELSE k.Save(c, refunding) END
			ELSIF (k.state = refunding) & (m.id = k.id) & (m.op = k.id * 3 + 2) & m.ok THEN
				k.Save(c, refunded)
			END
		ELSE
		END
	END Handle;

	PROCEDURE (k: Coord) Persisted* (c: ActorCore.Context; e: ActorPersist.Event);
	BEGIN
		IF e IS Step THEN k.Push(c, FALSE) END
	END Persisted;

	PROCEDURE (k: Coord) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteVersion(0); wr.WriteBool(k.started); wr.WriteLong(k.id);
		wr.WriteInt(k.from); wr.WriteInt(k.to); wr.WriteInt(k.sum); wr.WriteInt(k.state)
	END Externalize;

	PROCEDURE (k: Coord) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadBool(k.started); rd.ReadLong(k.id);
		rd.ReadInt(k.from); rd.ReadInt(k.to); rd.ReadInt(k.sum); rd.ReadInt(k.state)
	END Internalize;

	PROCEDURE (k: Coord) Restore* (s: Stores.Store);
	BEGIN
		WITH s: Coord DO
			k.started := s.started; k.id := s.id; k.from := s.from; k.to := s.to;
			k.sum := s.sum; k.state := s.state
		ELSE
		END
	END Restore;

	PROCEDURE NewCoord* (): ActorCore.Actor;
		VAR k: Coord;
	BEGIN
		NEW(k); k.started := FALSE; k.state := begun; RETURN k
	END NewCoord;

	(* --- клиент --------------------------------------------------------------- *)

	PROCEDURE (c: Client) Ensure, NEW;
		VAR i: INTEGER; s: ARRAY 16 OF CHAR;
	BEGIN
		IF c.acct[0] = NIL THEN
			FOR i := 0 TO accounts - 1 DO Key(i, s); c.acct[i] := ActorGrain.Ref(cl, "acct", s) END
		END;
	END Ensure;

	PROCEDURE (c: Client) CoordOf (id: INTEGER): ActorCore.Ref, NEW;
	(* Адрес координатора перевода id; строится при первом обращении. *)
		VAR s: ARRAY 16 OF CHAR;
	BEGIN
		IF c.coord[id] = NIL THEN Key(id, s); c.coord[id] := ActorGrain.Ref(cl, "xfer", s) END;
		RETURN c.coord[id]
	END CoordOf;

	PROCEDURE (c: Client) Note (id: INTEGER; st: INTEGER), NEW;
	(* Конечное состояние не меняется: запоздавшее письмо прежнего шага
		не возвращает перевод в работу. *)
	BEGIN
		IF Final(c.state[id]) THEN RETURN END;
		IF c.state[id] # st THEN
			IF Final(st) THEN
				INC(c.finished);
				IF c.verbose THEN
					Console.WriteStr("transfer "); WInt(id);
					Console.WriteStr(": ");
					CASE st OF
					| done: Console.WriteStr("done")
					| failed: Console.WriteStr("failed")
					| refunded: Console.WriteStr("refunded")
					END;
					Console.WriteLn
				END
			END;
			c.state[id] := st;
			(* граница окна: все переводы до lowId закончены *)
			WHILE (c.lowId < c.n) & Final(c.state[c.lowId]) DO INC(c.lowId) END
		END
	END Note;

	PROCEDURE (c: Client) AllFinal (): BOOLEAN, NEW;
	BEGIN
		RETURN c.finished >= c.n
	END AllFinal;

	PROCEDURE (c: Client) SendStats (ctx: ActorCore.Context; i: INTEGER), NEW;
		VAR s: Stats;
	BEGIN
		NEW(s); s.acc := i; ctx.Tell(c.acct[i], s)
	END SendStats;

	PROCEDURE (c: Client) StartStats (ctx: ActorCore.Context), NEW;
		VAR i: INTEGER;
	BEGIN
		c.reporting := TRUE;
		FOR i := 0 TO accounts - 1 DO c.statsGot[i] := FALSE; c.SendStats(ctx, i) END
	END StartStats;

	PROCEDURE (c: Client) SendReport (ctx: ActorCore.Context), NEW;
		VAR i, from, to, sum: INTEGER; r: Report; expected: ARRAY accounts OF INTEGER;
	BEGIN
		NEW(r);
		r.total := SHORT(c.n);
		FOR i := 0 TO SHORT(c.n) - 1 DO
			IF c.state[i] = done THEN INC(r.done)
			ELSIF c.state[i] = failed THEN INC(r.failed)
			ELSIF c.state[i] = refunded THEN INC(r.refunded)
			END
		END;
		r.expect := 2 * r.done + r.failed + 3 * r.refunded;
		(* Ожидаемый остаток: начальный плюс итог законченных переводов.
			Отклонённый и возвращённый переводы денег не двигают. *)
		FOR i := 0 TO accounts - 1 DO expected[i] := initial END;
		FOR i := 0 TO SHORT(c.n) - 1 DO
			IF c.state[i] = done THEN
				Plan(i, from, to, sum);
				DEC(expected[from], sum); INC(expected[to], sum)
			END
		END;
		r.retries := c.retries; r.rejectedRetries := c.rejectedRetries;
		r.coordRetries := c.coordRetries;
		r.verified := c.verified; r.verifyBad := c.verifyBad; r.stale := c.stale; r.losses := c.losses;
		r.conserved := TRUE;
		FOR i := 0 TO accounts - 1 DO
			r.bal[i] := c.statBal[i];
			IF c.statBal[i] # expected[i] THEN r.conserved := FALSE END;
			INC(r.sum, c.statBal[i]); INC(r.applied, c.statN[i]); INC(r.dups, c.statDups[i])
		END;
		r.good := (r.done + r.failed + r.refunded = r.total)
			& (r.sum = accounts * initial) & (r.dups = 0) & (r.applied = r.expect)
			& r.conserved & (r.verified + r.stale = r.total) & (r.verifyBad = 0);
		ctx.Tell(c.sink, r); c.reported := TRUE
	END SendReport;

	PROCEDURE (c: Client) SendVerify (ctx: ActorCore.Context; id: INTEGER), NEW;
	(* Повторить первый шаг перевода: счёт после пассивации должен ответить
		прежним итогом из снимка или отказом stale и не двинуть деньги.
		Граница в письме — ноль: решает граница, которую счёт помнит сам. *)
		VAR from, to, sum: INTEGER; mv: Move;
	BEGIN
		Plan(id, from, to, sum);
		NEW(mv); mv.op := id * 3; mv.sum := -sum; mv.low := 0;
		c.verifyExpected[id] := (c.state[id] = done) OR (c.state[id] = refunded);
		c.verifyPending[id] := TRUE;
		ctx.Tell(c.acct[from], mv)
	END SendVerify;

	PROCEDURE (c: Client) StartVerify (ctx: ActorCore.Context), NEW;
		VAR i: INTEGER;
	BEGIN
		c.verifying := TRUE; c.verifyCursor := 0; c.verifyOut := 0; c.verifyIdle := 0; c.verifyStalls := 0;
		FOR i := 0 TO SHORT(c.n) - 1 DO c.verifyPending[i] := TRUE END
	END StartVerify;

	PROCEDURE (c: Client) Collect (ctx: ActorCore.Context), NEW;
		VAR i: INTEGER; all: BOOLEAN;
	BEGIN
		all := TRUE;
		FOR i := 0 TO accounts - 1 DO
			IF ~c.statsGot[i] THEN c.SendStats(ctx, i); all := FALSE END
		END;
		IF all THEN c.SendReport(ctx) END
	END Collect;

	PROCEDURE (c: Client) Launch (ctx: ActorCore.Context; id: INTEGER), NEW;
		VAR b: Begin; from, to, sum: INTEGER;
	BEGIN
		Plan(id, from, to, sum);
		NEW(b); b.id := id; b.from := from; b.to := to; b.sum := sum;
		c.begun[id] := TRUE; ctx.Tell(c.CoordOf(id), b)
	END Launch;

	PROCEDURE (c: Client) DriveOne (ctx: ActorCore.Context; id: INTEGER), NEW;
		VAR t: Tick;
	BEGIN
		IF ~c.begun[id] THEN c.Launch(ctx, id)
		ELSIF c.state[id] = notStarted THEN	(* Begin пропал *)
			IF c.drives MOD 5 = 0 THEN c.Launch(ctx, id) END
		ELSIF c.drives MOD 5 = 0 THEN	(* Tick — часы тайм-аута координатора *)
			NEW(t); ctx.Tell(c.CoordOf(id), t)
		END
	END DriveOne;

	PROCEDURE (c: Client) Drive (ctx: ActorCore.Context), NEW;
		VAR i, k, top: INTEGER;
	BEGIN
		c.Ensure; INC(c.drives);
		IF c.reporting THEN
			IF ~c.reported THEN c.Collect(ctx) END
		ELSIF c.verifying THEN
			(* проверка после пассивации: в пути не больше verifyBatch
			   повторов, иначе длинный поток завалит счета письмами. Ответов
			   нет verifyPatience проходов — письма потеряны, проход сначала. *)
			INC(c.verifyIdle);
			IF c.verifyIdle > verifyPatience THEN
				c.verifyCursor := 0; c.verifyOut := 0; c.verifyIdle := 0; INC(c.verifyStalls);
				IF c.verifyStalls >= verifyGiveUp THEN	(* счета молчат: неотвеченное — провал проверки *)
					FOR i := 0 TO SHORT(c.n) - 1 DO
						IF c.verifyPending[i] THEN c.verifyPending[i] := FALSE; INC(c.verifyBad) END
					END
				END
			END;
			WHILE (c.verifyCursor < c.n) & (c.verifyOut < verifyBatch) DO
				IF c.verifyPending[c.verifyCursor] THEN
					c.SendVerify(ctx, c.verifyCursor); INC(c.verifyOut)
				END;
				INC(c.verifyCursor)
			END;
			IF c.verified + c.verifyBad + c.stale >= c.n THEN c.StartStats(ctx) END
		ELSE
			IF c.sequential THEN
				WHILE (c.head < c.n) & Final(c.state[c.head]) DO INC(c.head) END;
				IF c.head < c.n THEN c.DriveOne(ctx, SHORT(c.head)) END
			ELSE
				(* в работе только переводы, чьи номера помещаются в окно счёта *)
				k := c.pace; top := SHORT(MIN(c.n, c.lowId + window));
				FOR i := c.lowId TO top - 1 DO
					IF ~Final(c.state[i]) THEN
						IF ~c.begun[i] & (c.pace > 0) THEN
							IF k > 0 THEN DEC(k); c.DriveOne(ctx, i) END
						ELSE c.DriveOne(ctx, i)
						END
					END
				END
			END;
			IF c.AllFinal() THEN	(* дать счетам заснуть, затем проверить повтор *)
				INC(c.quiet);
				IF c.quiet >= quietDrives THEN c.StartVerify(ctx) END
			END
		END
	END Drive;

	PROCEDURE (c: Client) Receive* (ctx: ActorCore.Context; m: Msg);
		VAR id, step: INTEGER; d: Done; mv: Move;
	BEGIN
		c.Ensure;
		WITH m: Drive DO c.Drive(ctx)
		| m: Cmd DO
			id := SHORT(m.id);
			IF (id >= 0) & (id < c.n) THEN
				c.Note(id, m.state);
				IF ~Final(m.state) & (m.acc >= 0) & (m.acc < accounts) THEN
					IF m.retry THEN
						INC(c.coordRetries);
						INCL(c.repeating[id], SHORT(m.op MOD steps))
					END;
					NEW(mv); mv.op := m.op; mv.sum := m.sum; mv.low := LONG(c.lowId) * steps;
					ctx.Tell(c.acct[m.acc], mv)
				END
			END
		| m: Finished DO
			id := SHORT(m.id);
			IF (id >= 0) & (id < c.n) THEN c.Note(id, m.state) END
		| m: Reply DO
			id := SHORT(m.op DIV steps); step := SHORT(m.op MOD steps);
			IF (id >= 0) & (id < c.n) THEN
				IF c.verifying & c.verifyPending[id] & (step = 0) THEN
					(* ответ на проверочный повтор: сверяем с итогом перевода *)
					c.verifyPending[id] := FALSE;
					INC(c.retries);	(* повтор шага после пассивации *)
					c.verifyIdle := 0; c.verifyStalls := 0; IF c.verifyOut > 0 THEN DEC(c.verifyOut) END;
					IF m.stale THEN INC(c.stale)	(* ниже окна: счёт не исполнял и не должен был *)
					ELSE
						IF ~m.ok THEN INC(c.rejectedRetries) END;
						IF m.ok = c.verifyExpected[id] THEN INC(c.verified) ELSE INC(c.verifyBad) END
					END
				ELSIF m.stale THEN
					(* перевод уже закончен другим ответом: отказ не итог шага *)
				ELSIF ~c.verifying & (c.dropStep >= 0) & (step = c.dropStep)
						& ~(step IN c.dropped[id]) THEN
					INCL(c.dropped[id], step);	(* первый ответ потерян: ждём повтора *)
					INC(c.losses)
				ELSE
					IF step IN c.repeating[id] THEN
						EXCL(c.repeating[id], step);
						INC(c.retries);
						IF ~m.ok THEN INC(c.rejectedRetries) END
					END;
					NEW(d); d.id := id; d.op := m.op; d.ok := m.ok;
					ctx.Tell(c.CoordOf(id), d)
				END
			END
		| m: StatsReply DO
			IF (m.acc >= 0) & (m.acc < accounts) THEN
				c.statsGot[m.acc] := TRUE;
				c.statBal[m.acc] := m.balance; c.statN[m.acc] := m.n; c.statDups[m.acc] := m.dups
			END
		ELSE
		END
	END Receive;

	PROCEDURE NewClient* (): ActorCore.Actor;
		VAR c: Client; i: INTEGER;
	BEGIN
		NEW(c); c.n := pendingN; c.pace := pendingPace;
		c.sequential := pendingSeq; c.verbose := pendingVerbose; c.sink := pendingSink;
		c.head := 0; c.lowId := 0; c.finished := 0; c.drives := 0; c.reporting := FALSE; c.reported := FALSE;
		c.verifying := FALSE; c.quiet := 0; c.dropStep := dropStep;
		c.verifyCursor := 0; c.verifyOut := 0; c.verifyIdle := 0; c.verifyStalls := 0;
		c.retries := 0; c.rejectedRetries := 0; c.coordRetries := 0;
		c.verified := 0; c.verifyBad := 0; c.stale := 0; c.losses := 0;
		FOR i := 0 TO maxTransfers - 1 DO
			c.state[i] := notStarted; c.begun[i] := FALSE;
			c.dropped[i] := {}; c.repeating[i] := {};
			c.verifyPending[i] := FALSE; c.verifyExpected[i] := FALSE
		END;
		FOR i := 0 TO accounts - 1 DO c.statsGot[i] := FALSE END;
		lastClient := c;
		RETURN c
	END NewClient;

	PROCEDURE SpawnClient* (parent: ActorCore.Context; IN name: ARRAY OF CHAR; n: LONGINT;
		pace: INTEGER; sequential, verbose: BOOLEAN; sink: ActorCore.Ref): ActorCore.Ref;
	(** Пост: клиент с n переводами; pace > 0 — не больше pace новых Begin за
		Drive, sequential — вести переводы по одному, verbose — печатать итог
		каждого в журнал, sink — адрес получателя отчёта. *)
	BEGIN
		ASSERT((n >= 0) & (n <= maxTransfers), 20); ASSERT(sink # NIL, 21);
		pendingN := n; pendingPace := pace; pendingSeq := sequential;
		pendingVerbose := verbose; pendingSink := sink;
		RETURN ActorCore.Spawn(parent, ActorCore.NewProps(NewClient), name)
	END SpawnClient;

	(* --- короткий прогон ------------------------------------------------------ *)

	PROCEDURE (p: Printer) Receive (c: ActorCore.Context; m: Msg);
		VAR i: INTEGER;
	BEGIN
		WITH m: Report DO
			lastReport := m;
			IF verboseRun THEN
				Console.WriteStr("transfers: done="); WInt(m.done);
				Console.WriteStr(" failed="); WInt(m.failed);
				Console.WriteStr(" refunded="); WInt(m.refunded);
				Console.WriteLn;
				Console.WriteStr("accounts:");
				FOR i := 0 TO accounts - 1 DO
					Console.WriteStr(" "); WInt(m.bal[i])
				END;
				Console.WriteStr(" sum="); WInt(m.sum); Console.WriteLn;
				Console.WriteStr("events="); WInt(m.applied);
				Console.WriteStr(" dup="); WInt(m.dups);
				IF m.good THEN Console.WriteStr(" ok") ELSE Console.WriteStr(" bad") END;
				Console.WriteLn
			END;
			demoDone := TRUE
		ELSE
		END
	END Receive;

	PROCEDURE NewPrinter* (): ActorCore.Actor;
		VAR p: Printer;
	BEGIN
		NEW(p); RETURN p
	END NewPrinter;

	PROCEDURE Settle;
	BEGIN
		REPEAT IF ActorSim.Drain(100000) THEN END UNTIL ~ActorNetMem.Pump(net) & ActorSim.Idle()
	END Settle;

	PROCEDURE (t: Driver) Body- (VAR ctx: Tasks.Ctx);
		VAR from, to, sum: INTEGER; owner: ActorCore.Name; s: ARRAY 32 OF CHAR;
	BEGIN
		WHILE ~demoDone DO
			IF ActorSim.Step() THEN END;
			IF ActorNetMem.Pump(net) THEN END;
			IF ~crashed & (Progress() >= t.crashAt) & (ActiveState() = withdrawn) THEN
				Plan(Active(), from, to, sum);
				Key(to, s);
				ActorGrain.Owner(cl, "acct", s, owner);
				IF owner = t.other.node.name THEN	(* теряется узел без клиента, когда получатель живёт на нём *)
					IF verboseRun THEN
						Console.WriteStr("node "); Console.WriteStr(owner); Console.WriteStr(" crashes");
						Console.WriteLn
					END;
					ActorNetMem.Crash(net, owner); crashed := TRUE; Settle
				END
			END;
			IF t.n MOD 4 = 0 THEN
				NEW(t.drive); ActorCore.Tell(t.client, t.drive)
			END;
			IF (cl.idle > 0) & (t.n MOD 16 = 0) THEN	(* тик простоя: счета и координаторы засыпают *)
				ActorGrain.Tick(cl);
				IF ~crashed THEN ActorGrain.Tick(t.other) END
			END;
			INC(t.n);
			IF Services.Ticks() - t.start > t.budget THEN demoDone := TRUE END;	(* прогон застрял: итога нет *)
			IF ActorSim.Idle() & (ActorNetMem.Pending(net) = 0) THEN Tasks.Sleep(1) END
		END
	END Body;

	PROCEDURE Run* (n, idle: INTEGER; verbose: BOOLEAN);
	(** Прогон в памяти: два узла, n переводов по одному, узел без клиента
		теряется после четверти переводов. idle > 0 — счета и координаторы
		пассивируются после idle тиков простоя и поднимаются из снимка.
		Пред: 0 < n <= maxTransfers — 20; idle >= 0 — 21. Пост: lastReport —
		итог прогона (NIL — прогон не уложился в 10 с + 5 мс на перевод и
		брошен), lastActivations — число подъёмов на узле клиента;
		verbose — ход и итог напечатаны в журнал. *)
		VAR a, b: ActorNet.Node; ca, cb: ActorGrain.Cluster; j: ActorJournal.Journal;
			cap: ARRAY 256 OF CHAR; d: Driver; printer, client: ActorCore.Ref; x: ARRAY 16 OF CHAR;
	BEGIN
		ASSERT((n > 0) & (n <= maxTransfers), 20); ASSERT(idle >= 0, 21);
		(* имена узлов и акторов прогона не повторяются: первый прогон — A и B *)
		INC(runs); IF runs = 1 THEN x := "" ELSE Strings.IntToString(runs, x) END;
		ActorSim.Install; net := ActorNetMem.New(1);
		j := ActorJournal.NewMem();
		a := ActorNet.New("A" + x, net, 11); ActorNetMem.Add(net, a);
		b := ActorNet.New("B" + x, net, 22); ActorNetMem.Add(net, b);
		ca := ActorGrain.New(a, j); ActorGrain.Register(ca, "acct", NewAccount);
		ActorGrain.Register(ca, "xfer", NewCoord);
		cb := ActorGrain.New(b, j); ActorGrain.Register(cb, "acct", NewAccount);
		ActorGrain.Register(cb, "xfer", NewCoord);
		ActorGrain.HostCap(ca, cap); ActorGrain.Member(cb, cap);
		ActorGrain.HostCap(cb, cap); ActorGrain.Member(ca, cap);
		ca.idle := idle; cb.idle := idle;
		cl := cb; crashed := FALSE; demoDone := FALSE; verboseRun := verbose; lastReport := NIL;
		printer := ActorCore.Spawn(NIL, ActorCore.NewProps(NewPrinter), "printer" + x);
		client := SpawnClient(NIL, "client" + x, n, 0, TRUE, verbose, printer);
		IF verbose THEN
			Console.WriteStr("ObxCluster: "); WInt(accounts);
			Console.WriteStr(" accounts, "); WInt(n); Console.WriteStr(" transfers"); Console.WriteLn
		END;
		NEW(d); d.client := client; d.n := 0; d.crashAt := n DIV 4; d.other := ca;
		d.start := Services.Ticks(); d.budget := 10000 + 5 * LONG(n); Tasks.Start(d);
		WHILE ~demoDone DO Services.actionHook.Step END;
		lastActivations := SHORT(cb.activations);
		ActorCore.StopActor(client); ActorCore.StopActor(printer)
	END Run;

	PROCEDURE Do*;
	(** Короткий прогон: два узла, 16 переводов, падение узла посреди работы. *)
	BEGIN
		Run(16, 0, TRUE)
	END Do;

BEGIN
	dropStep := -1	(* терять ответы умеет только сценарий *)
END ObxCluster.
```

Build and run:

   ObxCluster.Do

```
echo 'ObxCluster.Do' | tools/run64.sh
```

The log shows:

```
ObxCluster: 8 accounts, 16 transfers
transfer 0: done
transfer 1: done
transfer 2: refunded
transfer 3: refunded
node A crashes
transfer 4: refunded
transfer 5: refunded
transfer 6: refunded
transfer 7: failed
transfer 8: failed
transfer 9: failed
transfer 10: failed
transfer 11: done
transfer 12: refunded
transfer 13: refunded
transfer 14: refunded
transfer 15: refunded
transfers: done=3 failed=4 refunded=9
accounts: 900 863 1207 793 1237 1000 1000 1000 sum=8000
events=37 dup=0 ok
```

What happened:

1. Each account is an `ActorGrain` actor of the kind `"acct"`; its key is the account number. The
   journal stream is `acct.<number>`, so the state comes up on either node.
2. A transfer is a saga: the coordinator of the kind `"xfer"` writes a step to its journal, hands the
   step to the client as a `Cmd`, and the client sends the `Move` to the account and answers `Done`.
3. The operation number is `transfer * 3 + step`. The account remembers the numbers, so a repeated
   operation returns the recorded result and does not move money twice. It remembers a window of
   `maxOps` (128) consecutive numbers from the lower bound `low`, which the client sends:
   `3 * (the first unfinished transfer)`. A number below the bound is a repeat of a decided step: the
   account answers with the previous result while it remembers it and with the refusal `stale`
   afterwards, and executes nothing in either case. So the stream may be of any length.
4. The debit passes when the balance stays at or above zero; the credit passes when the balance stays
   at or below `limit`; a refund always passes. A rejected credit returns the debited sum.
5. Node A is lost after the first four transfers. Its activations stop, the surviving host marks it
   dead, and the next letter brings the same state up on B from the journal.
6. The final sum equals the initial one, the accounts hold no repeated event (`dup=0`), and every
   transfer has one of the three outcomes.

The short run never loses an answer and never passivates an account. The cluster scenario does both.
The coordinator repeats a step when no `Done` arrives within `retryMs`; the client loses the first
answer of step 0 (`SetDropStep`), so the account answers that step from its list of operation numbers.
When every transfer is final, the client waits `quietDrives` client drives until the accounts
passivate, then sends step 0 of each transfer again; the answer must equal the recorded result or
be the refusal `stale` when the account has forgotten the number (`verified` and `stale` in the
report). Only
after that does it read the balances and compare each with the outcomes: a `done` transfer moves `sum`
from the source to the destination, `failed` and `refunded` move nothing. The report carries `retries`,
`rejectedRetries`, `coordRetries`, `verified`, `verifyBad`, `losses` and `conserved`; the scenario
requires a positive `retries` on every node, a positive `losses` somewhere, zero `verifyBad`, and
`conserved=1`.

`Run(n, idle, verbose)` is the same in-memory run with `n` transfers and passivation of the
accounts; the test `Obx_devCluster.TestLongStream` uses it to run 2000 transfers — 6000 operation
numbers against a window of 128 — and checks that every step is executed once.

The example shows the state machine of a transfer and the client-driven saga; the cluster run adds
the Raft journal, the membership service and the restarts, described in
[Actor/Docu/Cluster.md](../../Actor/Docu/Cluster.md).
