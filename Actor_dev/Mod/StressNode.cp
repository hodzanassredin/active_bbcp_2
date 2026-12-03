MODULE Actor_devStressNode;
(** Стресс-тест акторов в нескольких процессах: узел — процесс blackbox-console.

	Устройство узлов, адреса и пропуски — как у Actor_devStressNet (прежний ObxAntsNode): порт
	узла считается из номера, пропуск — из имени, поэтому процессам нужны
	только параметры запуска. Каталог прогона (--DIR) держит файлы, которыми
	сценарий tools/stress-actors.sh управляет узлами и читает их состояние.

	Nodes — простые акторы и письма между узлами по ActorNetTcp:
		--IDX=<номер>	номер узла, 0 .. 7; --PROCS=<число> узлов всего;
		--N=<число>	акторов на узле; --BALLS=<число> обменов узла (200);
		--VIA=actor	запрос несёт адрес актора-отправителя, ответ идёт ему;
		--VIA=hub	запрос и ответ идут от имени корневого актора узла;
		--RALLYMS=<мс>	длительность обмена (3000).
	Узел создаёт акторов, пишет файл N<IDX>.ready, ждёт файла go, ведёт
	обмены, печатает строку STRESS mode=nodes, пишет N<IDX>.done и отвечает
	соседям до файла stop. Обмен: актор шлёт запрос корневому актору
	случайного другого узла, тот отдаёт его случайному своему актору, актор
	отвечает; получивший ответ будит случайного актора своего узла, и тот
	начинает следующий обмен.

	Cluster — виртуальные акторы ActorGrain на журнале RaftJournal:
		--IDX=<номер>; --PROCS=<число> узлов в начале прогона;
		--KEYS=<число>	ключей вида "st" на весь кластер;
		--WINDOW=<число>	писем узла без ответа одновременно (32);
		--TICK=<мс>	тик узла (20); --LIFE=<с> предел жизни процесса (1800).
	Узлы 0 .. 2 держат журнал и службу состава. Файл phase каталога задаёт
	работу узла: sweep… — один раз послать письмо без записи каждому ключу
	своей доли (ключ i ведёт узел i MOD PROCS), quiet… — письма без записи
	случайным ключам, write… — письма с записью события, прочее — тишина.
	Смена текста файла начинает счёт заново. Узел пишет N<IDX>.status:
	счётчики фазы, задержки ответа, воплощения узла, память. *)

	IMPORT Kernel, Services, Tasks, Console, Strings, Dialog, Stores, CommStreams, AsyncIO,
		ActorCore, ActorRun, ActorNet, ActorPersist, ActorGrain,
		KvLin, KvStore, KvDb, RaftSm, RaftStorage, RaftKvStorage, RaftNode, RaftJournal,
		RaftMembership, RaftGrainMembership, Node := Actor_devStressNet, Stress := Actor_devStress;

	CONST
		idle = 0; sweep = 1; quiet = 2; write = 3;
		stallMs = 3000;	(* столько без ответов — письма в пути считаются потерянными *)

	TYPE
		Name = ActorCore.Name;
		Msg = ActorCore.Msg;

		(* --- Nodes --- *)
		Ping = POINTER TO RECORD (ActorNet.Msg) t0: LONGINT; who: INTEGER END;
		Pong = POINTER TO RECORD (ActorNet.Msg) t0: LONGINT; who: INTEGER END;
		Kick = POINTER TO RECORD (Msg) END;
		Cell = POINTER TO RECORD (ActorCore.Actor) id: INTEGER END;
		Hub = POINTER TO RECORD (ActorCore.Actor) END;

		(* --- Cluster --- *)
		Touch = POINTER TO RECORD (ActorNet.Msg) t0: LONGINT; key, gen: INTEGER; write: BOOLEAN END;
		Ack = POINTER TO RECORD (ActorNet.Msg) t0: LONGINT; key, gen, count: INTEGER END;
		Bumped = POINTER TO RECORD (ActorPersist.Event) END;
		Unit = POINTER TO RECORD (ActorGrain.Actor)
			count: INTEGER;
			t0: LONGINT; slot, gen: INTEGER	(* письмо, чья запись ждёт ответа журнала *)
		END;
		Go = POINTER TO RECORD (Msg) END;
		Pilot = POINTER TO RECORD (ActorCore.Actor) END;

		Driver = POINTER TO RECORD (Tasks.Task) END;

	VAR
		(* Nodes *)
		idx, procs, n, balls: INTEGER;
		viaHub: BOOLEAN;
		cells: POINTER TO ARRAY OF ActorCore.Ref;
		hubs: ARRAY Node.slots OF ActorCore.Ref;	(* корневые акторы других узлов *)
		selfHub: ActorCore.Ref;
		kick: Kick;
		starts, ids, trips, parked, created: INTEGER;
		rallying, built: BOOLEAN;

		(* Cluster *)
		cl: ActorGrain.Cluster;
		keys, window, kind: INTEGER;
		keyRefs: POINTER TO ARRAY OF ActorCore.Ref;
		seen: POINTER TO ARRAY OF BOOLEAN;
		inflight, acks, lost, left, pos: INTEGER;
		gen: INTEGER;	(* номер фазы: ответ на письмо прежней фазы в счёт не идёт *)
		lastAck: LONGINT;
		go: Go;

	(* --- общее --------------------------------------------------------------------- *)

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		Dialog.GetPar(key, s, res);
		IF (res # 0) OR (s = "") THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Add (VAR s: ARRAY OF CHAR; IN key: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); s := s + " " + key + "=" + d
	END Add;

	PROCEDURE Lat (VAR s: ARRAY OF CHAR);
	BEGIN
		Add(s, "samples", Stress.Samples()); Add(s, "p50ns", Stress.Pct(500));
		Add(s, "p99ns", Stress.Pct(990)); Add(s, "maxns", Stress.Max())
	END Lat;

	(* --- Nodes: простые акторы и письма между узлами --------------------------------- *)

	PROCEDURE (m: Ping) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.t0); wr.WriteInt(m.who)
	END Write;

	PROCEDURE (m: Ping) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.t0); rd.ReadInt(m.who)
	END Read;

	PROCEDURE (m: Pong) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.t0); wr.WriteInt(m.who)
	END Write;

	PROCEDURE (m: Pong) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.t0); rd.ReadInt(m.who)
	END Read;

	PROCEDURE OtherNode (): INTEGER;
	(* Пред: procs > 1. Пост: номер случайного узла, не своего. *)
		VAR j: INTEGER;
	BEGIN
		j := Stress.Rand(procs - 1);
		IF j >= idx THEN INC(j) END;
		RETURN j
	END OtherNode;

	PROCEDURE (a: Cell) Receive (c: ActorCore.Context; m: Msg);
		VAR p: Ping; q: Pong;
	BEGIN
		WITH m: ActorCore.Started DO INC(starts)
		| m: Kick DO
			NEW(p); p.t0 := Stress.Now(); p.who := a.id;
			IF viaHub THEN hubs[OtherNode()].Post(p, selfHub) ELSE c.Tell(hubs[OtherNode()], p) END
		| m: Ping DO
			NEW(q); q.t0 := m.t0; q.who := m.who; c.Respond(q)
		| m: Pong DO
			Stress.Rec(Stress.Now() - m.t0); INC(trips);
			IF rallying THEN c.Tell(cells[Stress.Rand(created)], kick) ELSE INC(parked) END
		ELSE
		END
	END Receive;

	PROCEDURE NewCell (): ActorCore.Actor;
		VAR a: Cell;
	BEGIN
		NEW(a); a.id := ids; INC(ids); RETURN a
	END NewCell;

	PROCEDURE (h: Hub) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: Ping DO
			IF built THEN cells[Stress.Rand(created)].Post(m, c.Sender()) END
		| m: Pong DO
			IF (m.who >= 0) & (m.who < created) THEN cells[m.who].Post(m, NIL) END
		ELSE
		END
	END Receive;

	PROCEDURE NewHub (): ActorCore.Actor;
		VAR h: Hub;
	BEGIN
		NEW(h); RETURN h
	END NewHub;

	PROCEDURE (d: Driver) Run;
	(* Создание акторов узла в задаче: исполнители успевают обработать Started. *)
		VAR p: ActorCore.Props; i: INTEGER;
	BEGIN
		p := ActorCore.NewProps(NewCell);
		NEW(cells, n);
		FOR i := 0 TO n - 1 DO
			cells[i] := ActorCore.Spawn(NIL, p, ""); created := i + 1;
			IF i MOD 256 = 255 THEN Tasks.Yield END
		END;
		WHILE starts < n DO Tasks.Yield END;
		built := TRUE
	END Run;

	PROCEDURE Pump (ms: LONGINT);
	(* Главный цикл узла на ms мс: задачи, акторы и сокеты. *)
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks();
		REPEAT Services.actionHook.Step; AsyncIO.Poll(0) UNTIL Services.Ticks() - t >= ms
	END Pump;

	PROCEDURE Nodes*;
	(** Узел простых акторов; параметры и ход — в описании модуля. *)
		VAR t: Node.Net; nd: ActorNet.Node; name, peer: Name; cap: ARRAY ActorGrain.capLen OF CHAR;
			s: ARRAY 16 OF CHAR; line: ARRAY 512 OF CHAR; d: Driver; i, res, rallyMs, wait: INTEGER;
			t0, ns, sent0, recv0: LONGINT;
	BEGIN
		Node.SetupFromPars;
		idx := GetInt("IDX", 0); procs := GetInt("PROCS", 2);
		ASSERT((procs >= 2) & (procs <= Node.slots) & (idx >= 0) & (idx < procs), 20);
		n := GetInt("N", 10000); ASSERT(n > 0, 21);
		balls := GetInt("BALLS", 200); rallyMs := GetInt("RALLYMS", 3000);
		Dialog.GetPar("VIA", s, res); viaHub := (res = 0) & (s = "hub");
		Stress.SetSeed(1000 + 37 * idx);
		NEW(kick); built := FALSE; rallying := FALSE;
		ActorRun.Start(4);
		Node.NodeName("N", idx, name);
		Node.OpenNode(name, t, nd); ASSERT(t # NIL, 101); Node.PeerAll(t, name);
		selfHub := ActorCore.Spawn(NIL, ActorCore.NewProps(NewHub), name);
		FOR i := 0 TO procs - 1 DO
			IF i # idx THEN Node.NodeName("N", i, peer); Node.Cap(t, peer, cap); hubs[i] := ActorNet.Import(nd, cap) END
		END;
		t0 := Stress.Now();
		NEW(d); Tasks.Start(d);
		WHILE ~built & ~(Tasks.State(d) IN {Tasks.Finished, Tasks.Cancelled}) DO Services.actionHook.Step; AsyncIO.Poll(0) END;
		IF ~built THEN
			Console.WriteStr("STRESS mode=nodes phase=fail"); Console.WriteLn; Kernel.Quit(3)
		END;
		ns := Stress.Now() - t0;
		Node.PutText(name + ".ready", "1");
		WHILE ~Node.Exists("go") & ~Node.Exists("stop") DO Pump(20) END;
		Stress.Reset; trips := 0; parked := 0; rallying := TRUE;
		sent0 := nd.sent; recv0 := nd.received; t0 := Stress.Now();
		FOR i := 1 TO MIN(balls, n) DO ActorCore.Tell(cells[Stress.Rand(n)], kick) END;
		Pump(rallyMs);
		rallying := FALSE; t0 := Stress.Now() - t0;
		wait := 0;
		WHILE (parked < MIN(balls, n)) & (wait < 150) DO Pump(20); INC(wait) END;
		line := "STRESS mode=nodes";
		Add(line, "n", n); Add(line, "procs", procs); line := line + " phase=rally";
		IF viaHub THEN line := line + " via=hub" ELSE line := line + " via=actor" END;
		Add(line, "idx", idx); Add(line, "createMs", ns DIV 1000000); Add(line, "rssMb", Stress.RssKb() DIV 1024);
		Add(line, "balls", MIN(balls, n)); Add(line, "parked", parked); Add(line, "trips", trips);
		Add(line, "tripsPerSec", LONG(trips) * 1000000000 DIV t0);
		Add(line, "framesPerSec", (nd.sent - sent0 + nd.received - recv0) * 1000000000 DIV t0);
		Add(line, "refused", nd.refused); Add(line, "deadLetters", ActorCore.deadLetters);
		Lat(line);
		Console.WriteStr(line); Console.WriteLn;
		Node.PutText(name + ".done", line);
		wait := 0;
		WHILE ~Node.Exists("stop") & (wait < 3000) DO Pump(20); INC(wait) END;
		Kernel.Quit(0)
	END Nodes;

	(* --- Cluster: виртуальные акторы на журнале Raft ---------------------------------- *)

	PROCEDURE (m: Touch) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.t0); wr.WriteInt(m.key); wr.WriteInt(m.gen); wr.WriteBool(m.write)
	END Write;

	PROCEDURE (m: Touch) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.t0); rd.ReadInt(m.key); rd.ReadInt(m.gen); rd.ReadBool(m.write)
	END Read;

	PROCEDURE (m: Ack) Write- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteLong(m.t0); wr.WriteInt(m.key); wr.WriteInt(m.gen); wr.WriteInt(m.count)
	END Write;

	PROCEDURE (m: Ack) Read- (VAR rd: Stores.Reader);
	BEGIN
		rd.ReadLong(m.t0); rd.ReadInt(m.key); rd.ReadInt(m.gen); rd.ReadInt(m.count)
	END Read;

	PROCEDURE (e: Bumped) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		e.Externalize^(wr); wr.WriteVersion(0)
	END Externalize;

	PROCEDURE (e: Bumped) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		e.Internalize^(rd); IF rd.cancelled THEN RETURN END;
		rd.ReadVersion(0, 0, v)
	END Internalize;

	PROCEDURE (a: Unit) Apply (e: ActorPersist.Event);
	BEGIN
		INC(a.count)
	END Apply;

	PROCEDURE Reply (c: ActorCore.Context; t0: LONGINT; key, g, count: INTEGER);
		VAR r: Ack;
	BEGIN
		NEW(r); r.t0 := t0; r.key := key; r.gen := g; r.count := count; c.Respond(r)
	END Reply;

	PROCEDURE (a: Unit) Handle (c: ActorCore.Context; m: Msg);
		VAR e: Bumped;
	BEGIN
		WITH m: Touch DO
			IF m.write THEN
				a.t0 := m.t0; a.slot := m.key; a.gen := m.gen; NEW(e); a.Persist(c, e, a.count + 1)
			ELSE Reply(c, m.t0, m.key, m.gen, a.count)
			END
		ELSE
		END
	END Handle;

	PROCEDURE (a: Unit) Persisted (c: ActorCore.Context; e: ActorPersist.Event);
	BEGIN
		Reply(c, a.t0, a.slot, a.gen, a.count)
	END Persisted;

	PROCEDURE (a: Unit) Externalize- (VAR wr: Stores.Writer);
	BEGIN
		wr.WriteVersion(0); wr.WriteInt(a.count)
	END Externalize;

	PROCEDURE (a: Unit) Internalize- (VAR rd: Stores.Reader);
		VAR v: INTEGER;
	BEGIN
		rd.ReadVersion(0, 0, v); IF rd.cancelled THEN RETURN END;
		rd.ReadInt(a.count)
	END Internalize;

	PROCEDURE (a: Unit) Restore (s: Stores.Store);
	BEGIN
		WITH s: Unit DO a.count := s.count ELSE END
	END Restore;

	PROCEDURE NewUnit (): ActorCore.Actor;
		VAR a: Unit;
	BEGIN
		NEW(a); RETURN a
	END NewUnit;

	PROCEDURE KeyRef (i: INTEGER): ActorCore.Ref;
	(* Пост: адрес ключа i; адрес создаётся один раз. *)
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		IF keyRefs[i] = NIL THEN
			Strings.IntToString(i, d); keyRefs[i] := ActorGrain.Ref(cl, "st", "k" + d)
		END;
		RETURN keyRefs[i]
	END KeyRef;

	PROCEDURE SendOne (c: ActorCore.Context): BOOLEAN;
	(* Пост: TRUE — ушло одно письмо фазы; FALSE — слать нечего. *)
		VAR i: INTEGER; t: Touch;
	BEGIN
		IF kind = sweep THEN
			WHILE (pos < keys) & ((pos MOD procs # idx) OR seen[pos]) DO INC(pos) END;
			IF pos >= keys THEN RETURN FALSE END;
			i := pos; INC(pos)
		ELSIF (kind = quiet) OR (kind = write) THEN i := Stress.Rand(keys)
		ELSE RETURN FALSE
		END;
		NEW(t); t.t0 := Stress.Now(); t.key := i; t.gen := gen; t.write := kind = write;
		c.Tell(KeyRef(i), t); INC(inflight);
		RETURN TRUE
	END SendOne;

	PROCEDURE (a: Pilot) Receive (c: ActorCore.Context; m: Msg);
	BEGIN
		WITH m: Ack DO
			IF m.gen # gen THEN RETURN END;
			Stress.Rec(Stress.Now() - m.t0); INC(acks); lastAck := Services.Ticks();
			IF inflight > 0 THEN DEC(inflight) END;
			IF (kind = sweep) & (m.key >= 0) & (m.key < keys) & ~seen[m.key] THEN seen[m.key] := TRUE; DEC(left) END
		| m: Go DO
		ELSE RETURN
		END;
		WHILE (inflight < window) & SendOne(c) DO END
	END Receive;

	PROCEDURE NewPilot (): ActorCore.Actor;
		VAR a: Pilot;
	BEGIN
		NEW(a); RETURN a
	END NewPilot;

	PROCEDURE SetPhase (IN text: ARRAY OF CHAR);
	(* Пост: счёт фазы начат заново; вид работы — по началу текста. *)
		VAR i: INTEGER;
	BEGIN
		IF (text[0] = "s") & (text[1] = "w") THEN kind := sweep
		ELSIF text[0] = "q" THEN kind := quiet
		ELSIF text[0] = "w" THEN kind := write
		ELSE kind := idle
		END;
		INC(gen); Stress.Reset; acks := 0; lost := 0; inflight := 0; pos := 0; left := 0;
		lastAck := Services.Ticks();
		IF kind = sweep THEN
			FOR i := 0 TO keys - 1 DO
				seen[i] := FALSE;
				IF i MOD procs = idx THEN INC(left) END
			END
		END
	END SetPhase;

	PROCEDURE OpenStorage (IN dir, node: ARRAY OF CHAR; OUT store: RaftStorage.Storage);
		VAR st: KvStore.Store; db: KvDb.Db; res: INTEGER;
	BEGIN
		KvLin.Open(dir + "/" + node + ".kv", st, res); ASSERT((res = KvStore.ok) & (st # NIL), 111);
		KvDb.Open(st, db, res); ASSERT(res = KvDb.ok, 112);
		store := RaftKvStorage.New(db)
	END OpenStorage;

	PROCEDURE StartRaft (IN dir: ARRAY OF CHAR; k: CHAR; i, tickMs, seed: INTEGER;
		newSm: PROCEDURE (): RaftSm.StateMachine; OUT t: Node.Net);
	(* Узел Raft вида k с номером i, как в ObxAntsNode: хранилище в каталоге
	   прогона, соседи — по пропускам, посчитанным из имён. *)
		VAR name, peer: Name; nd: ActorNet.Node; store: RaftStorage.Storage; j: INTEGER;
			cfg: RaftNode.Config; cap: ARRAY RaftNode.capLen OF CHAR;
	BEGIN
		Node.NodeName(k, i, name);
		Node.OpenNode(name, t, nd); ASSERT(t # NIL, 101); Node.PeerAll(t, name);
		OpenStorage(dir, name, store);
		cfg := RaftNode.NewConfig(i, Node.voters, nd, store, newSm);
		cfg.electionTicks := 10; cfg.seed := seed + i * 37; cfg.tickMs := tickMs;
		ASSERT(RaftNode.Start(cfg) # NIL, 120);
		FOR j := 0 TO Node.voters - 1 DO
			IF j # i THEN Node.NodeName(k, j, peer); Node.Cap(t, peer, cap); RaftNode.SetPeer(cfg, j, cap) END
		END
	END StartRaft;

	PROCEDURE Cluster*;
	(** Узел виртуальных акторов; параметры и ход — в описании модуля. *)
		VAR nT, kT, jT, mT: Node.Net; nNd, kNd: ActorNet.Node;
			jcaps, mcaps: RaftNode.Caps; journal: RaftJournal.Client; mem: RaftMembership.Client;
			cfg: RaftGrainMembership.Config; pilot: ActorCore.Ref;
			nName, kName, name: Name; dir: ARRAY 1024 OF CHAR;
			phase, text: ARRAY 64 OF CHAR; line: ARRAY 1024 OF CHAR;
			key: ARRAY 2 OF BYTE; i, res, tickMs, ticks, now, members, lists: INTEGER;
			joined, stop: BOOLEAN; t0, lifeMs, lastTick, phaseAt: LONGINT;
	BEGIN
		Node.SetupFromPars;
		Dialog.GetPar("DIR", dir, res);
		idx := GetInt("IDX", 0); procs := GetInt("PROCS", 3);
		ASSERT((idx >= 0) & (idx < Node.slots) & (procs >= Node.voters) & (procs <= Node.slots), 20);
		keys := GetInt("KEYS", 1000); ASSERT(keys > 0, 21);
		window := GetInt("WINDOW", 32); tickMs := GetInt("TICK", 20);
		lifeMs := LONG(GetInt("LIFE", 1800)) * 1000;
		Stress.SetSeed(5000 + 53 * idx);
		NEW(keyRefs, keys); NEW(seen, keys); NEW(go);
		t0 := Services.Ticks();
		ActorRun.Start(4);
		Node.NodeName("N", idx, nName); Node.NodeName("K", idx, kName);
		Node.OpenNode(nName, nT, nNd); ASSERT(nT # NIL, 101); Node.PeerAll(nT, nName);
		Node.OpenNode(kName, kT, kNd); ASSERT(kT # NIL, 101); Node.PeerAll(kT, kName);
		IF idx < Node.voters THEN
			StartRaft(dir, "J", idx, tickMs, 9000, RaftJournal.NewMachine, jT);
			StartRaft(dir, "M", idx, tickMs, 11000, RaftMembership.NewMachine, mT)
		END;
		FOR i := 0 TO Node.voters - 1 DO
			Node.NodeName("J", i, name); Node.Cap(kT, name, jcaps[i]);
			Node.NodeName("M", i, name); Node.Cap(kT, name, mcaps[i])
		END;
		journal := RaftJournal.New(kNd, jcaps, Node.voters, (idx + 1) * 100000 + 1);
		mem := RaftMembership.New(kNd, mcaps, Node.voters, (idx + 10) * 100000 + 1);
		cl := ActorGrain.New(nNd, journal); ActorGrain.Register(cl, "st", NewUnit);
		key[0] := SHORT(SHORT(idx + 1)); key[1] := 3;
		cfg := RaftGrainMembership.NewConfig(idx, cl, mem, key, 2, 3000, 10, 10, 0);
		RaftGrainMembership.time := Node.Now();
		ASSERT(RaftGrainMembership.Start(cfg) # NIL, 123);
		pilot := ActorCore.Spawn(NIL, ActorCore.NewProps(NewPilot), "");
		phase := ""; SetPhase(""); phaseAt := Services.Ticks();
		stop := FALSE; ticks := 0; lastTick := 0;
		WHILE ~stop & (Services.Ticks() - t0 < lifeMs) DO
			Services.actionHook.Step; AsyncIO.Poll(1);
			IF Services.Ticks() - lastTick >= tickMs THEN
				lastTick := Services.Ticks(); INC(ticks);
				RaftGrainMembership.time := Node.Now();
				RaftGrainMembership.Tick(cfg);
				ActorGrain.Tick(cl);
				IF ticks MOD 10 = 0 THEN
					stop := Node.Exists("stop");
					RaftGrainMembership.Status(cfg, joined, now, members, lists);
					Node.GetText("phase", text);
					IF joined & (lists >= 2) THEN
						IF text # phase THEN
							phase := text$; SetPhase(phase); phaseAt := Services.Ticks(); ActorCore.Tell(pilot, go)
						ELSIF (kind # idle) & (Services.Ticks() - lastAck > stallMs) THEN
							(* ответы не идут: письма в пути потеряны (переезд, отказ записи) — заход заново *)
							INC(lost, inflight); inflight := 0; pos := 0; lastAck := Services.Ticks();
							ActorCore.Tell(pilot, go)
						END
					END;
					line := "phase=" + phase;
					Add(line, "acks", acks); Add(line, "lost", lost); Add(line, "left", left);
					Add(line, "ms", Services.Ticks() - phaseAt);
					Add(line, "active", cl.active); Add(line, "activations", cl.activations);
					Add(line, "passivations", cl.passivations); Add(line, "migrations", cl.migrations);
					Add(line, "alive", ActorGrain.AliveCount(cl));
					IF joined THEN Add(line, "joined", 1) ELSE Add(line, "joined", 0) END;
					Add(line, "lists", lists);
					Add(line, "rssMb", Stress.RssKb() DIV 1024); Add(line, "heapMb", Kernel.Allocated() DIV 1048576);
					Lat(line);
					Node.PutText(nName + ".status", line)
				END
			END
		END;
		journal.Close; RaftMembership.Close(mem);
		Kernel.Quit(0)
	END Cluster;

END Actor_devStressNode.
