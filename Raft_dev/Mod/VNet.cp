MODULE Raft_devVNet;
(** Процесс сетевого сценария Raft на ядре ActorV (tools/test-raftv-net.sh, ADR 0096): узел службы, участник состава
	или клиент журнала — по --ROLE. Параметры — внешние переменные (--DIR каталог прогона, --ROLE, --IDX, --BASE порт
	службы состава, --LBASE порт службы журнала, --N узлов службы, --BATCHES). Обмен со сценарием — файлами каталога:
	процесс пишет ROLE.ready, ROLE.st и ROLE.* итогов; команды — файлы, которые создаёт сценарий.

	Роли:
	- M<i> — узел службы состава (RaftVMembers.Machine), L<i> — узел службы журнала (RaftVLog.Machine): пишут ROLE.st
		(1 — лидер, 0 — нет) при смене роли.
	- P<i> — участник состава "n<i>": пишет ROLE.list (число записей и живых) при каждом новом списке, ROLE.purges.
	- J<i> — клиент журнала: J0 по файлу phase1 и phase2 дописывает по BATCHES пачек (ROLE.done1, ROLE.done2 — номер
		последней); любой J по файлу read читает журнал и пишет ROLE.read: число пачек и сверку содержимого (1 — всё сошлось).
	Время участников — общие часы ОС (NowMs / 128).

	--TLS=1 --CERTDIR=<каталог> [--CNSA=1] [--VTLSMUT=<число>]: провод по TLS 1.3 (ActorVTls, ADR 0100); корень
	CERTDIR/ca.pem, сертификат и ключ процесса — CERTDIR/ROLE.pem и .key; узлы службы ждут от соседей сертификатов
	M<i> и L<i>. Список отозванных номеров — CERTDIR/revoked.txt, CRL (PEM, RFC 5280; один или несколько списков
	подряд) — CERTDIR/crl.pem; файл DIR/signal (сменилось содержимое) заставляет перечитать сертификат и ключ процесса,
	список отозванных и CRL (ActorVTls.Signal, ADR 0103, 0111). Файл сертификата процесса может нести цепочку (лист и
	промежуточный центр): центр узнаётся из неё и его CRL принимается. При выходе процесс
	пишет ROLE.tls: проверенных и отвергнутых каналов, и ROLE.tls2: отвергнутых отзывом и смен сертификата;
	по файлу DIR/dump счётчики пишутся, пока он есть. *)

	IMPORT SYSTEM, Dialog, Strings, Services, Os, ActorV, VG := ActorVGrain, Core := RaftCore, RaftSm, RaftStorage,
		VN := RaftVNode, T := RaftVNodeTcp, VM := RaftVMembers, RL := RaftVLog, ActorVTls;

	TYPE
		Check = POINTER TO RECORD (VG.LogReader) n, bad: INTEGER END;

	VAR
		dir, role: ARRAY 256 OF CHAR; a1, a2: ARRAY 32 OF CHAR; dumpAt: LONGINT;
		idx, n, base, lbase, batches: INTEGER;
		w: T.Wire;
		sec: ActorVTls.Config;

	PROCEDURE GetPar (IN key: ARRAY OF CHAR; OUT val: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, val, res); IF res # 0 THEN val := "" END
	END GetPar;

	PROCEDURE GetInt (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
		VAR s: ARRAY 32 OF CHAR; x, res: INTEGER;
	BEGIN
		GetPar(key, s); IF s = "" THEN RETURN def END;
		Strings.StringToInt(s, x, res); IF res # 0 THEN RETURN def END;
		RETURN x
	END GetInt;

	PROCEDURE Exists (IN name: ARRAY OF CHAR): BOOLEAN;
		VAR fd: INTEGER;
	BEGIN
		fd := Os.hook.FOpenRead(dir + "/" + name);
		IF fd < 0 THEN RETURN FALSE END;
		Os.hook.FClose(fd); RETURN TRUE
	END Exists;

	PROCEDURE Put (IN name, text: ARRAY OF CHAR);
	(* целиком: во временный файл и переименование *)
		VAR fd: INTEGER; s: ARRAY 256 OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		fd := Os.hook.FOpen(dir + "/" + name + ".tmp", TRUE);
		IF fd < 0 THEN RETURN END;
		s := SHORT(text$); ok := Os.hook.FWriteAt(fd, 0, SYSTEM.ADR(s[0]), LEN(s$));
		Os.hook.FClose(fd); ok := Os.hook.FRename(dir + "/" + name + ".tmp", dir + "/" + name)
	END Put;

	PROCEDURE PutInts (IN name: ARRAY OF CHAR; a, b: LONGINT);
		VAR s, t: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(a, s); Strings.IntToString(b, t); Put(name, s + " " + t)
	END PutInts;

	PROCEDURE Dump;
	(* по файлу DIR/dump (не чаще 100 мс) — текущие счётчики канала в ROLE.tls и ROLE.tls2 *)
		VAR now: LONGINT;
	BEGIN
		now := Os.hook.NowMs();
		IF (now - dumpAt < 100) OR ~Exists("dump") THEN RETURN END;
		dumpAt := now;
		Strings.IntToString(sec.revoked, a1); Strings.IntToString(sec.rotations, a2);
		PutInts(role + ".tls", sec.ready, sec.failed); Put(role + ".tls2", a1 + " " + a2)
	END Dump;

	PROCEDURE Signal;
	(* файл DIR/signal переменился — Rotate и Rescan (не чаще 100 мс) *)
		VAR acted: BOOLEAN;
	BEGIN
		IF sec # NIL THEN ActorVTls.Signal(sec, dir + "/signal", acted); Dump END
	END Signal;

	PROCEDURE Adr (port: INTEGER; OUT s: ARRAY OF CHAR);
		VAR d: ARRAY 16 OF CHAR;
	BEGIN
		Strings.IntToString(port, d); s := "127.0.0.1:" + d
	END Adr;

	PROCEDURE Now (): LONGINT;
	BEGIN
		RETURN ASH(Os.hook.NowMs(), -7)	(* сдвиг: деление LONGINT не на степень двойки на i386 — трап 143 *)
	END Now;

	PROCEDURE Peers (pbase: INTEGER);
	(* соседи службы: порты pbase + i, имена в сертификатах M<i> (служба состава) или L<i> (журнал) *)
		VAR i: INTEGER; a: ARRAY 32 OF CHAR; nm: ARRAY 8 OF CHAR;
	BEGIN
		IF GetInt("TLS", 0) # 0 THEN
			GetPar("CERTDIR", a);
			ActorVTls.mutations := BITS(GetInt("VTLSMUT", 0));
			ActorVTls.Load(a + "/ca.pem", a + "/" + role + ".pem", a + "/" + role + ".key", GetInt("CNSA", 0) # 0, sec, i);
			ASSERT(i = ActorVTls.ok, 102);
			ActorVTls.RevokeFile(sec, a + "/revoked.txt", i);	(* файла нет — список пуст; перечитывает Signal *)
			ActorVTls.RevokeCrlFile(sec, a + "/crl.pem", i);	(* файла нет — CRL нет (badCrl); перечитывает Signal *)
			T.Secure(w, sec)
		END;
		FOR i := 0 TO n - 1 DO
			Adr(pbase + i, a); Strings.IntToString(i, nm);
			IF pbase = base THEN nm := "M" + nm ELSE nm := "L" + nm END;
			T.PeerAs(w, i, a, nm)
		END
	END Peers;

	(* --- узел службы ---------------------------------------------------------------- *)

	PROCEDURE Serve (pbase: INTEGER; sm: PROCEDURE (): RaftSm.StateMachine);
		VAR c: VN.Config; a: ARRAY 32 OF CHAR; res, role0, r, term, leader, commit, applied, k: INTEGER; none: ActorV.Ref;
			ok: BOOLEAN;
	BEGIN
		Adr(pbase + idx, a); T.New(a, w, res); ASSERT(res = 0, 100);
		Peers(pbase);
		c := VN.NewConfig(idx, n, w, RaftStorage.NewMem(), sm);
		c.tickMs := 20; c.seed := 101 + idx; T.AddNode(w, c);
		ActorV.Clear(none); ok := VN.Start(c, none); ASSERT(ok, 101);
		Put(role + ".ready", "1"); role0 := -1;
		WHILE ~Exists("stop") DO
			Signal;
			k := ActorV.Run(-1); k := T.Poll(w, 2); k := ActorV.Run(-1);
			VN.Status(c, r, term, leader, commit, applied);
			IF (r = Core.leader) # (role0 = Core.leader) THEN
				IF r = Core.leader THEN Put(role + ".st", "1") ELSE Put(role + ".st", "0") END
			END;
			role0 := r
		END
	END Serve;

	(* --- участник ------------------------------------------------------------------- *)

	PROCEDURE Member;
		VAR p: VM.Participant; i, k, alive, lists: INTEGER; r, none: ActorV.Ref; ok: BOOLEAN; t0: LONGINT; nm: ARRAY 8 OF CHAR;
	BEGIN
		T.New("", w, k); ASSERT(k = 0, 100); Peers(base);
		Strings.IntToString(idx, nm); nm := "n" + nm;
		p := VM.NewParticipant(nm, 1000 + idx * 17 + SHORT(Os.hook.NowMs() MOD 1000));
		p.lease := 20; p.renewEvery := 4; p.purgeAfter := 10;
		FOR i := 0 TO n - 1 DO T.StubRef(w, i, r); VM.SetService(p, i, r) END;
		ActorV.Clear(none); ok := VM.Start(p, none); ASSERT(ok, 101);
		Put(role + ".ready", "1"); lists := 0; t0 := Os.hook.NowMs();
		WHILE ~Exists("stop") DO
			Signal;
			IF Os.hook.NowMs() - t0 >= 64 THEN VM.Tick(p, Now()); t0 := Os.hook.NowMs() END;
			k := ActorV.Run(-1); k := T.Poll(w, 5); k := ActorV.Run(-1);
			IF p.lists # lists THEN
				lists := p.lists; alive := 0;
				FOR i := 0 TO p.list.n - 1 DO IF p.list.m[i].alive THEN INC(alive) END END;
				PutInts(role + ".list", p.list.n, alive);
				PutInts(role + ".purges", p.purges, 0)
			END
		END
	END Member;

	(* --- клиент журнала --------------------------------------------------------------- *)

	PROCEDURE Fill (VAR b: ARRAY OF BYTE; seq, len: INTEGER);
		VAR k: INTEGER;
	BEGIN
		FOR k := 0 TO len - 1 DO b[k] := SHORT(SHORT((seq * 31 + k) MOD 128)) END
	END Fill;

	PROCEDURE (c: Check) Batch (seq: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR k, s: INTEGER;
	BEGIN
		INC(c.n); s := SHORT(seq);
		IF len # 3000 + s * 100 THEN INC(c.bad)
		ELSE FOR k := 0 TO len - 1 DO IF b[k] # (s * 31 + k) MOD 128 THEN INC(c.bad) END END
		END;
		RETURN TRUE
	END Batch;

	PROCEDURE Phase (l: RL.Log; IN name: ARRAY OF CHAR);
		VAR b: POINTER TO ARRAY OF BYTE; i, len: INTEGER; seq: LONGINT;
	BEGIN
		NEW(b, 3000 + 100 * 4 * batches + 100);
		FOR i := 1 TO batches DO
			len := 3000 + SHORT(l.appended + 1) * 100;	(* номер записи = число записей клиента: журнал пишет только он *)
			Fill(b, SHORT(l.appended + 1), len);
			IF ~l.Append(b, len, seq) THEN PutInts(role + "." + name, -1, l.appended); RETURN END
		END;
		PutInts(role + "." + name, seq, l.appended)
	END Phase;

	PROCEDURE Journal;
		VAR l: RL.Log; k: INTEGER; c: Check; done1, done2, done3: BOOLEAN;
	BEGIN
		T.New("", w, k); ASSERT(k = 0, 100); Peers(lbase);
		w.giveUpMs := 20000;
		l := RL.New(w, 5000 + idx * 13 + SHORT(Os.hook.NowMs() MOD 1000));
		Put(role + ".ready", "1"); done1 := FALSE; done2 := FALSE; done3 := FALSE;
		WHILE ~Exists("stop") DO
			Signal;
			k := T.Poll(w, 5);
			IF idx > 0 THEN done1 := TRUE; done2 := TRUE END;	(* J1 и дальше только читают *)
			IF ~done1 & Exists("phase1") THEN done1 := TRUE; Phase(l, "done1") END;
			IF ~done2 & Exists("phase2") THEN done2 := TRUE; Phase(l, "done2") END;
			IF ~done3 & Exists("read") THEN
				done3 := TRUE; NEW(c);
				IF l.Read(c) THEN PutInts(role + ".read", c.n, c.bad) ELSE PutInts(role + ".read", -1, 0) END
			END
		END
	END Journal;

	PROCEDURE Run*;
	BEGIN
		GetPar("DIR", dir); GetPar("ROLE", role);
		idx := GetInt("IDX", 0); n := GetInt("N", 3); base := GetInt("BASE", 7400); lbase := GetInt("LBASE", 7410);
		batches := GetInt("BATCHES", 10);
		IF role[0] = "M" THEN Serve(base, VM.NewMachine)
		ELSIF role[0] = "L" THEN Serve(lbase, RL.NewMachine)
		ELSIF role[0] = "P" THEN Member
		ELSIF role[0] = "J" THEN Journal
		END;
		IF sec # NIL THEN
			Strings.IntToString(sec.revoked, a1); Strings.IntToString(sec.rotations, a2);
			PutInts(role + ".tls", sec.ready, sec.failed);
			Put(role + ".tls2", a1 + " " + a2)
		END;
		Put(role + ".done", "1");
		IF w # NIL THEN T.Shutdown(w) END
	END Run;

END Raft_devVNet.
