MODULE Actor_devStressNet;
(** Адреса, пропуски, каналы и узлы Raft нагрузочного кластера старого поколения акторов
	(Actor_devStressNode, tools/stress-actors.sh). Перенесено из прежнего ObxAntsNode, когда муравьи
	перешли на ActorVGrain/ActorVNet (ADR 0095); удаляется вместе со старым поколением (ADR 0091).

	Порт узла — PORT + 10 * номер + вид (N — 0, J — 1, M — 2, K — 3), наблюдатель V — PORT + 90;
	номера 0 .. 5 живут на машине HOST, 6 и 7 — на REMOTE. Секрет узла ActorNet выводится из его
	имени (Cap). Параметры: --DIR, --HOST, --REMOTE, --PORT, --TLS=1 --CERTDIR. *)

	IMPORT S := SYSTEM, Utf, Os, F := ObxFile, Services, Files, Dialog, Strings, CommStreams,
		AsyncIO, ActorCore, ActorRun, ActorNet, ActorNetTcp, ActorNetTls, ActorGrain,
		KvLin, KvStore, KvDb, RaftSm, RaftStorage, RaftKvStorage, RaftNode, RaftJournal,
		RaftMembership;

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
	BEGIN
		RETURN Os.hook.NowMs()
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
	(* Чтение прямо через ОС (ObxFile): сосед подменяет файл переименованием. *)
		VAR buf: ARRAY maxText OF BYTE; fd: F.File; n, i: INTEGER;
	BEGIN
		text := "";
		fd := F.OpenRead(path);
		IF fd = NIL THEN RETURN FALSE END;
		n := F.Read(fd, buf, LEN(buf) - 1);
		IF n > LEN(text) - 1 THEN n := LEN(text) - 1 END;
		IF n > 0 THEN
			FOR i := 0 TO n - 1 DO text[i] := CHR(buf[i] MOD 256) END;
			text[n] := 0X
		END;
		F.Close(fd);
		RETURN TRUE
	END ReadPath;

	PROCEDURE GetText* (IN name: ARRAY OF CHAR; OUT text: ARRAY OF CHAR);
	(** Пост: text — содержимое файла name каталога прогона; "" — файла нет. *)
	BEGIN
		IF ReadPath(dir + "/" + name, text) THEN END
	END GetText;

	PROCEDURE Exists* (IN name: ARRAY OF CHAR): BOOLEAN;
	(** Пост: в каталоге прогона есть файл name. *)
		VAR fd: F.File; path: ARRAY 1100 OF CHAR;
	BEGIN
		path := dir + "/" + name;
		fd := F.OpenRead(path);
		IF fd = NIL THEN RETURN FALSE END;
		F.Close(fd);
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

END Actor_devStressNet.
