MODULE ObxAntsNode;
(** Узел кластера муравьёв ObxAnts — отдельный процесс blackbox-console.

	Процесс с номером IDX держит узел виртуальных акторов N<IDX> с
	пастухом ObxAnts и узел K<IDX> для клиентов общего журнала и службы
	состава. Первые voters процессов (номера 0 .. 2) держат ещё узлы
	Raft: J<IDX> — журнал RaftJournal, M<IDX> — служба состава
	RaftMembership. Узел вступает в состав (RaftGrainMembership) и водит
	стада, ключами которых владеет; вступление и выход других узлов
	меняют владельцев, и стада переезжают.

	Адреса не раздаются файлами: порт узла — PORT + 10 * номер + вид
	(N — 0, J — 1, M — 2, K — 3), наблюдатель V — PORT + 90; номера
	0 .. 5 живут на машине HOST, номера 6 и 7 — на машине REMOTE. Секрет
	узла ActorNet выводится из его имени, поэтому пропуск любого узла
	кластера считается по имени (Cap) и второй машине нужны только
	параметры запуска.

	Параметры командной строки:
		--DIR=<каталог>	хранилища Raft, счётчики запусков, файлы состояния;
		--IDX=<номер>	номер узла, 0 .. 7;
		--ANTS=<число>	муравьёв, одно на весь кластер (60);
		--HERDS=<число>	стад, одно на весь кластер (как ANTS, но не больше 100);
		--STEP=<мс>	период шага стад (300);
		--HOST, --REMOTE, --PORT	адреса (127.0.0.1, как HOST, 21000);
		--TLS=1 --CERTDIR=<каталог>	канал TLS, сертификаты tools/cluster-certs.sh;
		--VIEW=0	не слать сводки наблюдателю;
		--WATCH=1	выйти, если файл gui каталога не меняется 10 с (узел запущен окном).

	Файлы каталога: N<IDX>.status и N<IDX>.ants — состояние узла и его
	стада; stop — всем узлам выйти; leave-N<IDX> — узлу выйти из состава
	и завершиться; pause — стадам стоять. *)

	IMPORT S := SYSTEM, Utf, Libc := LinLibc, Services, Files, Dialog, Strings, CommStreams,
		AsyncIO, ActorCore, ActorRun, ActorNet, ActorNetTcp, ActorNetTls, ActorGrain,
		KvLin, KvStore, KvDb, RaftSm, RaftStorage, RaftKvStorage, RaftNode, RaftJournal,
		RaftMembership, RaftGrainMembership, ObxAnts;

	CONST
		slots* = 8;	(** номеров узлов *)
		voters* = 3;	(** узлов с журналом и службой состава: номера 0 .. voters-1 *)
		remoteFrom* = 6;	(** с этого номера узлы живут на машине REMOTE *)
		maxText = 65536;
		maxRoster = 64;

	TYPE
		Name = ActorCore.Name;

		(** Канал узла: TCP или TLS с сертификатами из каталога. *)
		Net* = POINTER TO RECORD
			tcp: ActorNetTcp.Net;
			tls: ActorNetTls.Net;
			secure: BOOLEAN
		END;

		FakeRef = POINTER TO RECORD (ActorCore.Ref) END;	(* имя актора для расчёта пропуска *)

	VAR
		dir: ARRAY 1024 OF CHAR;
		host, remote: ARRAY 64 OF CHAR;
		port: INTEGER;
		secure: BOOLEAN; certDir: ARRAY 1024 OF CHAR;

	(* --- время и параметры ---------------------------------------------------- *)

	PROCEDURE Now* (): LONGINT;
	(** Пост: время машины в миллисекундах (CLOCK_REALTIME): общее время
		аренды для узлов на разных машинах. *)
		VAR ts: Libc.timespec_t;
	BEGIN
		IF Libc.clock_gettime(Libc.CLOCK_REALTIME, ts) # 0 THEN RETURN Services.Ticks() END;
		RETURN ts.tv_sec * 1000 + ts.tv_nsec DIV 1000000
	END Now;

	PROCEDURE GetPar (IN key: ARRAY OF CHAR; OUT val: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, val, res);
		IF res # 0 THEN val := "" END
	END GetPar;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		GetPar(key, s);
		IF s = "" THEN RETURN def END;
		Strings.StringToInt(s, x, res);
		IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Setup* (IN runDir, mainHost, remoteHost, certs: ARRAY OF CHAR; basePort: INTEGER);
	(** Устройство кластера для этого процесса. Пред: runDir # "" — 20;
		basePort > 0 — 21. Пост: каталог прогона runDir; узлы 0 .. remoteFrom-1
		и наблюдатель — на mainHost ("" — 127.0.0.1), остальные — на
		remoteHost ("" — там же); certs # "" — канал TLS с сертификатами
		из этого каталога. *)
	BEGIN
		ASSERT(runDir # "", 20); ASSERT(basePort > 0, 21);
		dir := runDir$;
		IF mainHost = "" THEN host := "127.0.0.1" ELSE host := mainHost$ END;
		IF remoteHost = "" THEN remote := host$ ELSE remote := remoteHost$ END;
		port := basePort;
		certDir := certs$; secure := certs # ""
	END Setup;

	PROCEDURE SetupFromPars*;
	(** Setup по параметрам командной строки DIR, HOST, REMOTE, PORT, TLS и
		CERTDIR. Пред: DIR задан — 20; при TLS=1 задан CERTDIR — 21. *)
		VAR d, h, r, c: ARRAY 1024 OF CHAR;
	BEGIN
		GetPar("DIR", d); GetPar("HOST", h); GetPar("REMOTE", r); GetPar("CERTDIR", c);
		ASSERT(d # "", 20);
		IF GetInt("TLS", 0) = 0 THEN c := "" ELSE ASSERT(c # "", 21) END;
		Setup(d, h, r, c, GetInt("PORT", 21000))
	END SetupFromPars;

	(* --- имена, адреса, пропуски ---------------------------------------------- *)

	PROCEDURE NodeName* (kind: CHAR; slot: INTEGER; OUT name: ARRAY OF CHAR);
	(** Пост: имя узла вида kind ("N", "J", "M", "K") с номером slot. *)
		VAR d: ARRAY 8 OF CHAR;
	BEGIN
		Strings.IntToString(slot, d); name := " " + d; name[0] := kind
	END NodeName;

	PROCEDURE Addr* (IN name: ARRAY OF CHAR; OUT adr: ARRAY OF CHAR);
	(** Пост: адрес "машина:порт" узла name; "" — имя не из кластера. *)
		VAR slot, k, res: INTEGER; d, p: ARRAY 16 OF CHAR;
	BEGIN
		adr := "";
		IF name = "V" THEN
			Strings.IntToString(port + 90, p); adr := host + ":" + p
		ELSE
			CASE name[0] OF
			| "N": k := 0
			| "J": k := 1
			| "M": k := 2
			| "K": k := 3
			ELSE RETURN
			END;
			Strings.Extract(name, 1, 8, d); Strings.StringToInt(d, slot, res);
			IF (res # 0) OR (slot < 0) OR (slot >= slots) THEN RETURN END;
			Strings.IntToString(port + 10 * slot + k, p);
			IF slot >= remoteFrom THEN adr := remote + ":" + p ELSE adr := host + ":" + p END
		END
	END Addr;

	PROCEDURE SecretOf (IN node: ARRAY OF CHAR): LONGINT;
	(* Секрет узла — функция имени: пропуск узла считается на любой машине
		и переживает перезапуск процесса. *)
		VAR i: INTEGER; h: LONGINT;
	BEGIN
		h := 17; i := 0;
		WHILE node[i] # 0X DO h := (h * 131 + ORD(node[i])) MOD 1000000007; INC(i) END;
		RETURN h + 1
	END SecretOf;

	PROCEDURE (r: FakeRef) Post (m: ActorCore.Msg; sender: ActorCore.Ref);
	END Post;

	PROCEDURE (r: FakeRef) AddWatcher (w: ActorCore.Ref);
	END AddWatcher;

	PROCEDURE (r: FakeRef) RemoveWatcher (w: ActorCore.Ref);
	END RemoveWatcher;

	PROCEDURE (r: FakeRef) Stop;
	END Stop;

	PROCEDURE Cap* (t: Net; IN node: ARRAY OF CHAR; OUT cap: ARRAY OF CHAR);
	(** Пропуск корневого актора узла node (его имя — имя узла): хозяина
		N<i>, узла Raft J<i> и M<i>, наблюдателя V. Пред: t — открытый канал
		этого процесса — 20. Пост: тот же текст, что дал бы ActorNet.Export
		на самом узле: метка зависит только от секрета и имени. *)
		VAR n: ActorNet.Node; r: FakeRef;
	BEGIN
		ASSERT(t # NIL, 20);
		IF t.secure THEN n := ActorNet.New(node, t.tls, SecretOf(node))
		ELSE n := ActorNet.New(node, t.tcp, SecretOf(node))
		END;
		NEW(r); ActorCore.InitRef(r, "", node);
		ActorNet.Export(n, r, cap)
	END Cap;

	(* --- файлы каталога прогона ------------------------------------------------ *)

	PROCEDURE CopyName (IN s, suf: ARRAY OF CHAR; OUT nm: Files.Name);
		VAR i, k: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < LEN(nm) - 1) & (i < LEN(s)) & (s[i] # 0X) DO nm[i] := s[i]; INC(i) END;
		k := 0;
		WHILE (i < LEN(nm) - 1) & (k < LEN(suf)) & (suf[k] # 0X) DO nm[i] := suf[k]; INC(i); INC(k) END;
		nm[i] := 0X
	END CopyName;

	PROCEDURE PutText* (IN name, text: ARRAY OF CHAR);
	(** Пост: файл name каталога прогона содержит text. Файл появляется
		целиком: текст пишется в <имя>.tmp и переименовывается. *)
		VAR loc: Files.Locator; f: Files.File; w: Files.Writer; i, len, res: INTEGER; nm, tmp: Files.Name;
	BEGIN
		loc := Files.dir.This(dir);
		IF loc = NIL THEN RETURN END;
		CopyName(name, "", nm); CopyName(name, ".tmp", tmp);
		Files.dir.Delete(loc, tmp);
		f := Files.dir.New(loc, Files.dontAsk);
		IF f = NIL THEN RETURN END;
		w := f.NewWriter(NIL);
		len := LEN(text$);
		FOR i := 0 TO len - 1 DO w.WriteByte(SHORT(SHORT(ORD(text[i]) MOD 256))) END;
		f.Register(tmp, "", Files.dontAsk, res);
		Files.dir.Delete(loc, nm);
		Files.dir.Rename(loc, tmp, nm, Files.dontAsk)
	END PutText;

	PROCEDURE Delete* (IN name: ARRAY OF CHAR);
	(** Пост: файла name в каталоге прогона нет. *)
		VAR loc: Files.Locator; nm: Files.Name;
	BEGIN
		loc := Files.dir.This(dir);
		IF loc # NIL THEN CopyName(name, "", nm); Files.dir.Delete(loc, nm) END
	END Delete;

	PROCEDURE ReadPath (IN path: ARRAY OF CHAR; OUT text: ARRAY OF CHAR): BOOLEAN;
	(* Чтение через libc: сосед подменяет файл переименованием. *)
		VAR nm: ARRAY 1100 OF SHORTCHAR; buf: ARRAY maxText OF BYTE; fd, n, r, i: INTEGER;
	BEGIN
		text := "";
		Utf.StringToUtf8(path, nm, r);
		IF r # 0 THEN RETURN FALSE END;
		fd := Libc.open(nm, Libc.O_RDONLY + Libc.O_CLOEXEC, {});
		IF fd < 0 THEN RETURN FALSE END;
		n := S.VAL(INTEGER, Libc.read(fd, S.ADR(buf), LEN(buf) - 1));
		IF n > LEN(text) - 1 THEN n := LEN(text) - 1 END;
		IF n > 0 THEN
			FOR i := 0 TO n - 1 DO text[i] := CHR(buf[i] MOD 256) END;
			text[n] := 0X
		END;
		IF Libc.close(fd) # 0 THEN END;
		RETURN TRUE
	END ReadPath;

	PROCEDURE GetText* (IN name: ARRAY OF CHAR; OUT text: ARRAY OF CHAR);
	(** Пост: text — содержимое файла name каталога прогона; "" — файла нет. *)
	BEGIN
		IF ReadPath(dir + "/" + name, text) THEN END
	END GetText;

	PROCEDURE Exists* (IN name: ARRAY OF CHAR): BOOLEAN;
	(** Пост: в каталоге прогона есть файл name. *)
		VAR nm: ARRAY 1100 OF SHORTCHAR; r, fd: INTEGER; path: ARRAY 1100 OF CHAR;
	BEGIN
		path := dir + "/" + name;
		Utf.StringToUtf8(path, nm, r);
		IF r # 0 THEN RETURN FALSE END;
		fd := Libc.open(nm, Libc.O_RDONLY + Libc.O_CLOEXEC, {});
		IF fd < 0 THEN RETURN FALSE END;
		IF Libc.close(fd) # 0 THEN END;
		RETURN TRUE
	END Exists;

	PROCEDURE NextInc (IN node: ARRAY OF CHAR): INTEGER;
	(* Счётчик запусков процесса узла node: окно повторов соседей помнит
		номера кадров прежнего процесса (ActorNet.SetIncarnation). *)
		VAR s: ARRAY 64 OF CHAR; inc, res: INTEGER;
	BEGIN
		GetText(node + ".inc", s);
		Strings.StringToInt(s, inc, res);
		IF (s = "") OR (res # 0) THEN inc := 0 END;
		INC(inc);
		Strings.IntToString(inc, s); PutText(node + ".inc", s);
		RETURN inc
	END NextInc;

	(* --- канал ----------------------------------------------------------------- *)

	PROCEDURE HexNibble (c: CHAR): INTEGER;
	BEGIN
		IF (c >= "0") & (c <= "9") THEN RETURN ORD(c) - ORD("0")
		ELSIF (c >= "a") & (c <= "f") THEN RETURN ORD(c) - ORD("a") + 10
		ELSIF (c >= "A") & (c <= "F") THEN RETURN ORD(c) - ORD("A") + 10
		ELSE RETURN -1
		END
	END HexNibble;

	PROCEDURE LoadRoster (t: ActorNetTls.Net);
	(* Допущенные узлы — строки "<узел> <hex SHA-256>" файла roster каталога
		сертификатов: его пишет tools/cluster-certs.sh. *)
		VAR text: ARRAY maxText OF CHAR; m: ARRAY maxRoster OF ActorNetTls.Member;
			n, i, j, k, hi, lo: INTEGER; ok: BOOLEAN; name: Name;
	BEGIN
		ok := ReadPath(certDir + "/roster", text); ASSERT(ok, 100);
		n := 0; i := 0;
		WHILE (text[i] # 0X) & (n < maxRoster) DO
			j := 0;
			WHILE (text[i] # 0X) & (text[i] > " ") DO
				IF j < LEN(name) - 1 THEN name[j] := text[i]; INC(j) END;
				INC(i)
			END;
			name[j] := 0X;
			WHILE text[i] = " " DO INC(i) END;
			ok := j > 0; k := 0;
			WHILE ok & (k < LEN(m[n].fp)) DO
				hi := HexNibble(text[i]);
				IF hi >= 0 THEN lo := HexNibble(text[i + 1]) ELSE lo := -1 END;
				IF lo < 0 THEN ok := FALSE
				ELSE m[n].fp[k] := SHORT(SHORT(16 * hi + lo)); INC(i, 2); INC(k)
				END
			END;
			IF ok THEN m[n].name := name$; INC(n) END;
			WHILE (text[i] # 0X) & (text[i] # 0AX) DO INC(i) END;
			WHILE (text[i] = 0AX) OR (text[i] = 0DX) DO INC(i) END
		END;
		t.SetMembers(m, n)
	END LoadRoster;

	PROCEDURE OpenNode* (IN name: ARRAY OF CHAR; OUT t: Net; OUT nd: ActorNet.Node);
	(** Узел name на своём адресе (Addr). Пред: Setup; адрес свободен — 101;
		при TLS сертификат <name>.pem и ключ <name>.key читаются — 102.
		Пост: узел слушает адрес; номер воплощения взят из счётчика запусков
		в каталоге прогона; t = NIL и nd = NIL — адрес занят или имя не из
		кластера. *)
		VAR adr: ARRAY 80 OF CHAR; res, inc: INTEGER;
	BEGIN
		t := NIL; nd := NIL;
		Addr(name, adr);
		IF adr = "" THEN RETURN END;
		NEW(t); t.secure := secure;
		IF secure THEN
			ActorNetTls.New(adr, t.tls, res);
			IF res # CommStreams.done THEN t := NIL; RETURN END;
			t.tls.Configure(certDir + "/ca.pem", certDir + "/" + name + ".pem", certDir + "/" + name + ".key", res);
			ASSERT(res = 0, 102);
			nd := ActorNet.New(name, t.tls, SecretOf(name));
			ActorNetTls.Attach(t.tls, nd);
			LoadRoster(t.tls)
		ELSE
			ActorNetTcp.New(adr, t.tcp, res);
			IF res # CommStreams.done THEN t := NIL; RETURN END;
			nd := ActorNet.New(name, t.tcp, SecretOf(name));
			ActorNetTcp.Attach(t.tcp, nd)
		END;
		inc := NextInc(name);
		IF inc > 1 THEN ActorNet.SetIncarnation(nd, inc) END
	END OpenNode;

	PROCEDURE Peer (t: Net; IN name: ARRAY OF CHAR);
		VAR adr: ARRAY 80 OF CHAR;
	BEGIN
		Addr(name, adr);
		IF t.secure THEN ActorNetTls.Peer(t.tls, name, adr) ELSE ActorNetTcp.Peer(t.tcp, name, adr) END
	END Peer;

	PROCEDURE PeerAll* (t: Net; IN self: ARRAY OF CHAR);
	(** Пост: каналу t известны адреса всех узлов кластера, кроме self. *)
		VAR i: INTEGER; name: Name;
	BEGIN
		FOR i := 0 TO slots - 1 DO
			NodeName("N", i, name); IF name # self THEN Peer(t, name) END;
			NodeName("K", i, name); IF name # self THEN Peer(t, name) END
		END;
		FOR i := 0 TO voters - 1 DO
			NodeName("J", i, name); IF name # self THEN Peer(t, name) END;
			NodeName("M", i, name); IF name # self THEN Peer(t, name) END
		END;
		IF self # "V" THEN Peer(t, "V") END
	END PeerAll;

	PROCEDURE Close* (t: Net);
	(** Пост: канал закрыт; соседи увидят обрыв. *)
	BEGIN
		IF t = NIL THEN RETURN END;
		IF t.secure THEN ActorNetTls.Close(t.tls) ELSE ActorNetTcp.Close(t.tcp) END
	END Close;

	(* --- узел ------------------------------------------------------------------ *)

	PROCEDURE OpenStorage (IN node: ARRAY OF CHAR; OUT store: RaftStorage.Storage);
		VAR st: KvStore.Store; db: KvDb.Db; res: INTEGER;
	BEGIN
		KvLin.Open(dir + "/" + node + ".kv", st, res); ASSERT((res = KvStore.ok) & (st # NIL), 111);
		KvDb.Open(st, db, res); ASSERT(res = KvDb.ok, 112);
		store := RaftKvStorage.New(db)
	END OpenStorage;

	PROCEDURE StartRaft (kind: CHAR; idx, tickMs, seed: INTEGER;
		newSm: PROCEDURE (): RaftSm.StateMachine; OUT t: Net; OUT cfg: RaftNode.Config);
	(* Узел Raft вида kind с номером idx: хранилище в каталоге прогона,
		соседи — по пропускам, посчитанным из имён. *)
		VAR name, peer: Name; nd: ActorNet.Node; store: RaftStorage.Storage; i: INTEGER;
			cap: ARRAY RaftNode.capLen OF CHAR;
	BEGIN
		NodeName(kind, idx, name);
		OpenNode(name, t, nd); ASSERT(t # NIL, 101); PeerAll(t, name);
		OpenStorage(name, store);
		cfg := RaftNode.NewConfig(idx, voters, nd, store, newSm);
		cfg.electionTicks := 10; cfg.seed := seed + idx * 37; cfg.tickMs := tickMs;
		ASSERT(RaftNode.Start(cfg) # NIL, 120);
		FOR i := 0 TO voters - 1 DO
			IF i # idx THEN NodeName(kind, i, peer); Cap(t, peer, cap); RaftNode.SetPeer(cfg, i, cap) END
		END
	END StartRaft;

	PROCEDURE Add (VAR s: ARRAY OF CHAR; VAR n: INTEGER; IN x: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (x[i] # 0X) & (n < LEN(s) - 1) DO s[n] := x[i]; INC(n); INC(i) END;
		s[n] := 0X
	END Add;

	PROCEDURE AddInt (VAR s: ARRAY OF CHAR; VAR n: INTEGER; IN key: ARRAY OF CHAR; x: LONGINT);
		VAR d: ARRAY 24 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Add(s, n, key); Add(s, n, d)
	END AddInt;

	PROCEDURE WriteStatus (IN name: ARRAY OF CHAR; cl: ActorGrain.Cluster; cfg: RaftGrainMembership.Config;
		herd: ObxAnts.Shepherd);
	(* N<i>.ants — стада, которые водит узел: "номер шаги муравьёв принесено
		пропуски"; N<i>.status — счётчики узла. Сначала стада: читатель
		берёт счётчики, когда список уже записан. *)
		VAR s: POINTER TO ARRAY OF CHAR; n, i, owned, ants, steps, gaps, now, members, lists: INTEGER;
			joined: BOOLEAN;
	BEGIN
		NEW(s, maxText);
		n := 0; owned := 0; ants := 0; steps := 0; gaps := 0;
		FOR i := 0 TO herd.n - 1 DO
			IF herd.Owns(i) & herd.known[i] THEN
				INC(owned); INC(ants, herd.size[i]); INC(steps, herd.steps[i]); INC(gaps, herd.gaps[i]);
				AddInt(s, n, "", i); AddInt(s, n, " ", herd.steps[i]);
				AddInt(s, n, " ", herd.size[i]);
				AddInt(s, n, " ", herd.brought[i]); AddInt(s, n, " ", herd.gaps[i]);
				Add(s, n, 0AX)
			END
		END;
		PutText(name + ".ants", s);
		RaftGrainMembership.Status(cfg, joined, now, members, lists);
		n := 0; s[0] := 0X;
		AddInt(s, n, "alive=", ActorGrain.AliveCount(cl));
		AddInt(s, n, " members=", members);
		AddInt(s, n, " lists=", lists);
		IF joined THEN Add(s, n, " joined=1") ELSE Add(s, n, " joined=0") END;
		AddInt(s, n, " owned=", owned);
		AddInt(s, n, " ants=", ants);
		AddInt(s, n, " steps=", steps);
		AddInt(s, n, " gaps=", gaps);
		AddInt(s, n, " regress=", herd.regress);
		AddInt(s, n, " total=", herd.total);
		AddInt(s, n, " drives=", herd.drives);
		AddInt(s, n, " active=", cl.active);
		AddInt(s, n, " activations=", cl.activations);
		AddInt(s, n, " migrations=", cl.migrations);
		PutText(name + ".status", s)
	END WriteStatus;

	PROCEDURE Run*;
	(** Процесс-узел: параметры — в описании модуля. Работает, пока в
		каталоге прогона нет файла stop или своего leave-N<IDX> и не дольше
		LIFE секунд (3600). *)
		VAR nT, kT, jT, mT: Net; nNd, kNd: ActorNet.Node; jCfg, mCfg: RaftNode.Config;
			jcaps, mcaps: RaftNode.Caps; journal: RaftJournal.Client; mem: RaftMembership.Client;
			cl: ActorGrain.Cluster; cfg: RaftGrainMembership.Config;
			herd: ObxAnts.Shepherd; herdRef: ActorCore.Ref;
			nName, kName, name: Name; cap, own: ARRAY ActorGrain.capLen OF CHAR;
			key: ARRAY 2 OF BYTE; s, gui: ARRAY 64 OF CHAR; watch: BOOLEAN; guiAt: LONGINT;
			idx, ants, herds, stepMs, tickMs, raftTick, lease, every, inc, res, i, ticks: INTEGER;
			now, members, lists: INTEGER; joined, stop, leaving, paused: BOOLEAN;
			t0, lifeMs, lastTick, lastStep, leaveAt: LONGINT;
	BEGIN
		SetupFromPars;
		idx := GetInt("IDX", 0); ASSERT((idx >= 0) & (idx < slots), 22);
		ants := GetInt("ANTS", 60); ASSERT(ants > 0, 23);
		herds := GetInt("HERDS", MIN(ants, 100));
		ASSERT((herds > 0) & (herds <= ObxAnts.maxHerds) & (herds <= ants), 24);
		ObxAnts.Configure(ants, herds);
		stepMs := GetInt("STEP", 300); tickMs := GetInt("TICK", 20);
		lifeMs := LONG(GetInt("LIFE", 3600)) * 1000;
		t0 := Services.Ticks();
		ActorRun.Start(4);
		NodeName("N", idx, nName); NodeName("K", idx, kName);
		OpenNode(nName, nT, nNd); ASSERT(nT # NIL, 101); PeerAll(nT, nName);
		(* Клиенты журнала и службы — на своём узле вне обоих кластеров Raft:
		   запрос лидеру, оказавшемуся своим же узлом, иначе не ушёл бы. *)
		OpenNode(kName, kT, kNd); ASSERT(kT # NIL, 101); PeerAll(kT, kName);
		IF idx < voters THEN
			raftTick := tickMs; IF secure THEN raftTick := 2 * tickMs END;	(* TLS: сердцебиения реже *)
			StartRaft("J", idx, raftTick, 9000, RaftJournal.NewMachine, jT, jCfg);
			StartRaft("M", idx, raftTick, 11000, RaftMembership.NewMachine, mT, mCfg)
		END;
		FOR i := 0 TO voters - 1 DO
			NodeName("J", i, name); Cap(kT, name, jcaps[i]);
			NodeName("M", i, name); Cap(kT, name, mcaps[i])
		END;
		GetText(nName + ".inc", s); Strings.StringToInt(s, inc, res);
		IF (res # 0) OR (inc < 1) THEN inc := 1 END;
		journal := RaftJournal.New(kNd, jcaps, voters, (idx + 1) * 100000 + inc);
		mem := RaftMembership.New(kNd, mcaps, voters, (idx + 10) * 100000 + inc);
		cl := ActorGrain.New(nNd, journal); ObxAnts.Register(cl);
		ActorGrain.HostCap(cl, own); Cap(nT, nName, cap);
		ASSERT(own = cap, 121);	(* пропуск по имени — тот же, что выдаёт сам узел *)
		key[0] := SHORT(SHORT(idx + 1)); key[1] := 3;
		IF secure THEN lease := 10000; every := 25 ELSE lease := 3000; every := 10 END;
		lease := GetInt("LEASE", lease);
		cfg := RaftGrainMembership.NewConfig(idx, cl, mem, key, 2, lease, every, every, 0);
		RaftGrainMembership.time := Now();
		ASSERT(RaftGrainMembership.Start(cfg) # NIL, 123);
		herdRef := ObxAnts.SpawnShepherd(cl, idx, herd);
		(* Новый владелец ждёт два периода чтения состава: за это время прежний
		   узнаёт о вступлении и отдаёт воплощение, и две копии стада не
		   спорят за запись шага. *)
		herd.patience := 2 * every * tickMs DIV stepMs + 1;
		IF GetInt("VIEW", 1) # 0 THEN
			Cap(nT, "V", cap); ObxAnts.SetSink(ActorNet.Import(nNd, cap))
		END;
		PutText(nName + ".ready", "1");
		watch := GetInt("WATCH", 0) # 0; gui := ""; guiAt := Services.Ticks();
		stop := FALSE; leaving := FALSE; paused := FALSE; ticks := 0;
		lastTick := 0; lastStep := 0; leaveAt := 0;
		WHILE ~stop & (Services.Ticks() - t0 < lifeMs) DO
			Services.actionHook.Step; AsyncIO.Poll(2);
			IF Services.Ticks() - lastTick >= tickMs THEN
				lastTick := Services.Ticks(); INC(ticks);
				RaftGrainMembership.time := Now();	(* время аренды: одно на все машины *)
				RaftGrainMembership.Tick(cfg);
				ActorGrain.Tick(cl);	(* воплощения, поднятые не у владельца, уходят *)
				IF ticks MOD 10 = 0 THEN
					stop := Exists("stop");
					paused := Exists("pause");
					IF watch THEN	(* окно пишет в файл gui раз в секунду; замолчало — узлу незачем жить *)
						GetText("gui", s);
						IF s # gui THEN gui := s$; guiAt := Services.Ticks()
						ELSIF Services.Ticks() - guiAt > 10000 THEN stop := TRUE
						END
					END;
					IF ~leaving & Exists("leave-" + nName) THEN
						leaving := TRUE; leaveAt := Services.Ticks(); RaftGrainMembership.Leave(cfg)
					END;
					WriteStatus(nName, cl, cfg, herd)
				END
			END;
			IF leaving THEN
				(* вышедший узел стад не водит: соседи забирают их по списку состава *)
				IF Services.Ticks() - leaveAt >= 1500 THEN stop := TRUE END
			ELSIF Services.Ticks() - lastStep >= stepMs THEN
				lastStep := Services.Ticks();
				RaftGrainMembership.Status(cfg, joined, now, members, lists);
				(* До второго списка состава узел видит только себя и повёл бы все стада. *)
				IF joined & (lists >= 2) THEN ObxAnts.Walk(herdRef, ~paused) END
			END
		END;
		journal.Close; RaftMembership.Close(mem);
		ActorRun.Shutdown;
		Close(nT); Close(kT); Close(jT); Close(mT)
	END Run;

END ObxAntsNode.
