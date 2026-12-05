MODULE ObxAntsNode;
(** Узел кластера муравьёв ObxAnts — отдельный процесс blackbox-console (ADR 0095).

	Процесс с номером IDX — узел ActorVNet "N<IDX>" по TCP (ActorVNetTcp,
	порт PORT + IDX); номера 0 .. remoteFrom-1 живут на машине HOST, остальные —
	на машине REMOTE. С --TLS=1 провод идёт по TLS 1.3 со взаимной проверкой
	(ActorVTls, ADR 0100): корень CERTDIR/ca.pem, сертификат и ключ узла
	CERTDIR/N<IDX>.pem и .key (tools/vtls-certs.sh); --CNSA=1 — режим CNSA. Стада и гнездо — виды ObxAnts; их
	снимки — в файле DIR/N<IDX>.snap (ActorVJournal.FileStore), снимок
	после каждого письма (SetSnapEvery 1), до отправки писем на провод.

	Состав — по файлам каталога, без Raft: узел раз в 100 мс пишет в
	DIR/N<IDX>.beat настенное время, мс. Член жив, пока его время свежее
	DETECT мс; -1 — узел вышел. Смена состава — ActorVNet.SetAlive и
	Rebalance: снимки ушедших ключей уходят новым владельцам.

	Погибший или вышедший узел усыновляет младший живой (по своему
	взгляду): открывает его файл снимков вторым слоем хранилища (Layered),
	Rebalance отдаёт чужие ключи слоя владельцам, свои он переписывает в
	свой слой; файл adopted-N<номер> — усыновление сделано. Часы узлов
	должны идти вместе (одна машина или NTP).

	Пастух — обход стад раз в STEP мс: стаду, ключом которого узел владеет
	не меньше PATIENCE мс, — Go с последним увиденным счётчиком (снимок
	от прежнего владельца успевает прийти раньше первого письма); стада,
	которых ещё нет в памяти, поднимает Look. Пауза (файл pause) — вместо
	Go раз в секунду Look: гнездо догоняет счёт.

	Параметры командной строки:
		--DIR=<каталог>	файлы узлов (обязателен);
		--IDX=<номер>	номер узла, 0 .. slots-1;
		--ANTS, --HERDS	муравьёв и стад, одни на кластер (60, как ANTS, но не больше 100);
		--STEP=<мс>	период шага стад (300); --TICK=<мс> — ожидание сети за проход (20);
		--HOST, --REMOTE, --PORT	адреса (127.0.0.1, как HOST, 21000); каталог DIR и часы
			у машин общие (сетевой каталог, NTP);
		--TLS=1 --CERTDIR=<каталог> [--CNSA=1]	канал TLS 1.3, сертификаты из каталога; список отозванных
			номеров — CERTDIR/revoked.txt, CRL — CERTDIR/crl.pem (один или несколько списков подряд; центр из цепочки в файле
			сертификата узла); файл DIR/signal (сменилось содержимое) — перечитать сертификат и ключ
			узла, список отозванных и CRL (ActorVTls.Signal, ADR 0103, 0111); --TLSMUT=<число> — порчи ActorVTls (биты 2 .. 4);
		--DETECT=<мс>	сколько молчит живой узел (1500); --PATIENCE=<мс> (1000);
		--VIEW=0	не писать клетки для окна; --WATCH=1 — выйти, если файл gui не меняется 10 с;
		--LIFE=<с>	выйти через столько секунд (0 — не выходить);
		--MUT=<число>	порчи для тестов: биты 0 .. 7 — ObxAnts.mutations, 8 — mutNoAdopt, 9 — mutNoPatience.

	Файлы каталога: N<IDX>.status — "idx= alive= joined= migrations= total= regress= ignored=
	drives= tls= tlsfail= forged= rotations= rotatefail= revoked= listed=" (tls — проверенных каналов TLS, tlsfail —
	отвергнутых, forged — узлов, назвавшихся не своим именем, rotations и rotatefail — смен сертификата удачных и
	неудачных, revoked — каналов, отвергнутых отзывом, listed — номеров в списке отозванных); N<IDX>.ants — строки "стадо шаги муравьёв принесено" по стадам, которые водит
	узел; N<IDX>.dots — клетки муравьёв для окна; stop — всем узлам выйти; leave-N<IDX> —
	узлу сохранить стада и выйти; pause — стадам стоять. *)

	IMPORT S := SYSTEM, Os, Dialog, Strings, ActorV, VG := ActorVGrain, VN := ActorVNet, VT := ActorVNetTcp,
		ActorVTls, VJ := ActorVJournal, ObxAnts;

	CONST
		slots* = 8;	(** номеров узлов *)
		remoteFrom* = 6;	(** с этого номера узлы живут на машине REMOTE *)
		mutNoAdopt* = 8;	(** порча: снимки погибшего узла не поднимаются *)
		mutNoPatience* = 9;	(** порча: пастух шлёт Go стаду сразу, как узел стал его владельцем *)
		beatMs = 100; writeMs = 200; checkpointMs = 10000; lookMs = 1000; rebalanceMs = 1000; watchMs = 10000;
		maxText* = 400000;
		extBase = 40000000H;

	TYPE
		(** Хранилище из двух слоёв: свой файл снимков и (на время усыновления) файл погибшего.
			Запись — в свой слой; чтение — сначала свой, потом чужой. *)
		Layered = POINTER TO RECORD (VG.Store) own, ext: VG.Store END;

		Text* = POINTER TO ARRAY OF CHAR;

	VAR
		dir: ARRAY 512 OF CHAR;
		host, remote: ARRAY 64 OF CHAR;
		port, idx, stepMs, tickMs, detectMs, patienceMs, life: INTEGER;
		view, watch: BOOLEAN;
		mut: SET;
		w: VT.Wire; sec: ActorVTls.Config; st: VJ.FileStore; log: VJ.FileLog; lay: Layered;
		member, gone: ARRAY slots OF BOOLEAN;	(* член состава по взгляду узла; выход или гибель замечены *)
		owned, known: ARRAY ObxAnts.maxHerds OF BOOLEAN;
		ownSince: ARRAY ObxAnts.maxHerds OF LONGINT;
		lastSteps, curSteps, curN, curBrought: ARRAY ObxAnts.maxHerds OF INTEGER;
		regress, drives, ignored: INTEGER;
		paused: BOOLEAN;
		startMs: LONGINT;
		text: Text; sbuf: POINTER TO ARRAY OF SHORTCHAR;
		snap: POINTER TO ARRAY OF BYTE;

	(* --- хранилище из двух слоёв ------------------------------------------------------ *)

	PROCEDURE (s: Layered) TypeNo* (IN name: ARRAY OF CHAR): INTEGER;
	BEGIN
		RETURN s.own.TypeNo(name)
	END TypeNo;

	PROCEDURE (s: Layered) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	BEGIN
		RETURN s.own.Put(kind, key, b, len)
	END Put;

	PROCEDURE (s: Layered) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
	BEGIN
		IF s.own.Get(kind, key, b, len) THEN RETURN TRUE END;
		RETURN (s.ext # NIL) & s.ext.Get(kind, key, b, len)
	END Get;

	PROCEDURE (s: Layered) Delete* (kind: INTEGER; key: LONGINT);
	BEGIN
		s.own.Delete(kind, key);
		IF s.ext # NIL THEN s.ext.Delete(kind, key) END
	END Delete;

	PROCEDURE (s: Layered) Next* (kind: INTEGER; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
		VAR p: INTEGER; r: BOOLEAN;
	BEGIN
		key := 0;
		IF pos < extBase THEN
			IF s.own.Next(kind, pos, key) THEN RETURN TRUE END;
			pos := extBase
		END;
		IF s.ext = NIL THEN RETURN FALSE END;
		p := pos - extBase; r := s.ext.Next(kind, p, key); pos := extBase + p;
		RETURN r
	END Next;

	PROCEDURE (s: Layered) Sync* (): BOOLEAN;
	BEGIN
		RETURN s.own.Sync()
	END Sync;

	PROCEDURE (s: Layered) Compact* (): BOOLEAN;
	BEGIN
		RETURN s.own.Compact()
	END Compact;

	(* --- имена, файлы, процессы (их же зовут окно и тест) ------------------------------- *)

	PROCEDURE NodeName* (i: INTEGER; OUT name: ARRAY OF CHAR);
	(** Пост: имя узла номер i — "N<i>". *)
		VAR d: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(i, d); name := "N" + d
	END NodeName;

	PROCEDURE Path (IN d, name: ARRAY OF CHAR; OUT p: ARRAY OF CHAR);
	BEGIN
		p := d + "/" + name
	END Path;

	PROCEDURE Exists* (IN d, name: ARRAY OF CHAR): BOOLEAN;
	(** Пост: файл d/name есть. *)
		VAR p: ARRAY 1024 OF CHAR; fd: INTEGER;
	BEGIN
		Path(d, name, p); fd := Os.hook.FOpenRead(p);
		IF fd < 0 THEN RETURN FALSE END;
		Os.hook.FClose(fd); RETURN TRUE
	END Exists;

	PROCEDURE Remove* (IN d, name: ARRAY OF CHAR);
		VAR p: ARRAY 1024 OF CHAR;
	BEGIN
		Path(d, name, p); Os.hook.FRemove(p)
	END Remove;

	PROCEDURE PutText* (IN d, name, t: ARRAY OF CHAR);
	(** Файл d/name с текстом t (знаки до 7FX), целиком: запись во временный файл и переименование. *)
		VAR p, q: ARRAY 1024 OF CHAR; fd, n: INTEGER; b: POINTER TO ARRAY OF SHORTCHAR; ok: BOOLEAN;
	BEGIN
		n := LEN(t$); NEW(b, n + 1);
		FOR fd := 0 TO n - 1 DO b[fd] := SHORT(t[fd]) END;
		Path(d, name, p); q := p + ".tmp";
		fd := Os.hook.FOpen(q, TRUE);
		IF fd >= 0 THEN
			ok := (n = 0) OR Os.hook.FWriteAt(fd, 0, S.ADR(b[0]), n);
			Os.hook.FClose(fd);
			IF ok THEN ok := Os.hook.FRename(q, p) END
		END
	END PutText;

	PROCEDURE GetText* (IN d, name: ARRAY OF CHAR; VAR t: ARRAY OF CHAR): BOOLEAN;
	(** Пост: TRUE — t — текст файла d/name (обрезан по LEN(t) - 1); FALSE — файла нет, t = "". *)
		VAR p: ARRAY 1024 OF CHAR; fd, n, i: INTEGER; len: LONGINT; b: POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		t[0] := 0X;
		Path(d, name, p); fd := Os.hook.FOpenRead(p);
		IF fd < 0 THEN RETURN FALSE END;
		len := Os.hook.FLength(fd); IF len > LEN(t) - 1 THEN len := LEN(t) - 1 END;
		n := SHORT(len);
		IF (sbuf = NIL) OR (LEN(sbuf^) < n + 1) THEN NEW(b, n + 1) ELSE b := sbuf END;
		IF n > 0 THEN n := Os.hook.FReadAt(fd, 0, S.ADR(b[0]), n) END;
		Os.hook.FClose(fd);
		IF n < 0 THEN n := 0 END;
		FOR i := 0 TO n - 1 DO t[i] := b[i] END;
		t[n] := 0X;
		RETURN TRUE
	END GetText;

	PROCEDURE GetLong (IN d, name: ARRAY OF CHAR; OUT x: LONGINT): BOOLEAN;
		VAR p: ARRAY 1024 OF CHAR; fd, n: INTEGER;
	BEGIN
		x := 0; Path(d, name, p); fd := Os.hook.FOpenRead(p);
		IF fd < 0 THEN RETURN FALSE END;
		n := Os.hook.FReadAt(fd, 0, S.ADR(x), 8); Os.hook.FClose(fd);
		RETURN n = 8
	END GetLong;

	PROCEDURE Field* (IN t, key: ARRAY OF CHAR): INTEGER;
	(** Пост: число после "key=" в тексте t; -1 — нет такого. *)
		VAR i, j, v: INTEGER; neg: BOOLEAN;
	BEGIN
		i := 0;
		WHILE t[i] # 0X DO
			IF (i = 0) OR (t[i - 1] = " ") OR (t[i - 1] = 0AX) THEN
				j := 0; WHILE (key[j] # 0X) & (t[i + j] = key[j]) DO INC(j) END;
				IF (key[j] = 0X) & (t[i + j] = "=") THEN
					i := i + j + 1; neg := t[i] = "-"; IF neg THEN INC(i) END;
					v := 0; WHILE (t[i] >= "0") & (t[i] <= "9") DO v := v * 10 + ORD(t[i]) - ORD("0"); INC(i) END;
					IF neg THEN v := -v END;
					RETURN v
				END
			END;
			INC(i)
		END;
		RETURN -1
	END Field;

	PROCEDURE ConsoleExe* (OUT exe: ARRAY OF CHAR);
	(** Пост: blackbox-console (на Windows — blackbox-console.exe) рядом с исполняемым файлом процесса. *)
		VAR self: ARRAY 1024 OF CHAR; i, n: INTEGER; win: BOOLEAN;
	BEGIN
		Os.hook.SelfExe(self);
		n := LEN(self$); i := n;
		WHILE (i > 0) & (self[i - 1] # "/") & (self[i - 1] # "\") DO DEC(i) END;
		win := (n > 4) & (self[n - 4] = ".") & (CAP(self[n - 3]) = "E") & (CAP(self[n - 2]) = "X") & (CAP(self[n - 1]) = "E");
		self[i] := 0X; exe := self + "blackbox-console";
		IF win THEN exe := exe + ".exe" END
	END ConsoleExe;

	PROCEDURE LaunchWith* (IN exe, d: ARRAY OF CHAR; i: INTEGER; IN args: ARRAY OF CHAR; OUT pid: INTEGER);
	(** Узел номер i отдельным процессом программы exe ("" — blackbox-console рядом с этим процессом; иначе,
		например, обёртка, которая запускает blackbox-console на второй машине с теми же аргументами) с --DIR=d
		--IDX=i и аргументами args (по одному в строке), команда ObxAntsNode.Run, вывод — в d/log-N<i>.txt.
		Пост: pid > 0 — номер процесса (гасит его Os.hook.ProcKill); иначе не запущен. *)
		VAR x, log: ARRAY 1024 OF CHAR; a: ARRAY 4096 OF CHAR; name: ARRAY 12 OF CHAR; s: ARRAY 12 OF CHAR;
			lf: ARRAY 2 OF CHAR;
	BEGIN
		lf[0] := 0AX; lf[1] := 0X;
		NodeName(i, name); Remove(d, "leave-" + name);
		IF exe = "" THEN ConsoleExe(x) ELSE x := exe$ END;
		Path(d, "log-" + name + ".txt", log);
		Strings.IntToString(i, s);
		a := "--DIR=" + d + lf + "--IDX=" + s;
		IF args # "" THEN a := a + lf + args END;
		Os.hook.ProcLaunch(x, a, "ObxAntsNode.Run" + lf, log, pid)
	END LaunchWith;

	PROCEDURE Launch* (IN d: ARRAY OF CHAR; i: INTEGER; IN args: ARRAY OF CHAR; OUT pid: INTEGER);
	(** LaunchWith(blackbox-console рядом с этим процессом, ...). *)
	BEGIN
		LaunchWith("", d, i, args, pid)
	END Launch;

	(* --- параметры ---------------------------------------------------------------------- *)

	PROCEDURE GetPar (IN key: ARRAY OF CHAR; OUT val: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		Dialog.GetPar(key, val, res); IF res # 0 THEN val := "" END
	END GetPar;

	PROCEDURE ParInt* (IN key: ARRAY OF CHAR; def: INTEGER): INTEGER;
	(** Пост: параметр командной строки --key=<число>; def — нет или не число. *)
		VAR s: ARRAY 32 OF CHAR; v, res: INTEGER;
	BEGIN
		GetPar(key, s); IF s = "" THEN RETURN def END;
		Strings.StringToInt(s, v, res); IF res # 0 THEN RETURN def END;
		RETURN v
	END ParInt;

	PROCEDURE Addr (i: INTEGER; OUT a: ARRAY OF CHAR);
		VAR d: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(port + i, d);
		IF i >= remoteFrom THEN a := remote + ":" + d ELSE a := host + ":" + d END
	END Addr;

	PROCEDURE Secure (IN name: ARRAY OF CHAR);
	(* --TLS=1: канал TLS с сертификатами CERTDIR *)
		VAR cd, root, cert, key: ARRAY 1024 OF CHAR; res: INTEGER;
	BEGIN
		IF ParInt("TLS", 0) = 0 THEN RETURN END;
		GetPar("CERTDIR", cd); ASSERT(cd # "", 106);
		Path(cd, "ca.pem", root); Path(cd, name + ".pem", cert); Path(cd, name + ".key", key);
		ActorVTls.mutations := BITS(ParInt("TLSMUT", 0));
		ActorVTls.Load(root, cert, key, ParInt("CNSA", 0) # 0, sec, res); ASSERT(res = ActorVTls.ok, 107);
		ActorVTls.RevokeFile(sec, cd + "/revoked.txt", res);	(* файла нет — список пуст; перечитывает Signal *)
		ActorVTls.RevokeCrlFile(sec, cd + "/crl.pem", res);	(* файла нет — CRL нет (badCrl); перечитывает Signal *)
		VT.Secure(w, sec)
	END Secure;

	(* --- состав ------------------------------------------------------------------------- *)

	PROCEDURE Beat (v: LONGINT);
		VAR p: ARRAY 1024 OF CHAR; name: ARRAY 12 OF CHAR; fd: INTEGER; ok: BOOLEAN;
	BEGIN
		NodeName(idx, name); Path(dir, name + ".beat", p);
		fd := Os.hook.FOpen(p, FALSE);
		IF fd >= 0 THEN ok := Os.hook.FWriteAt(fd, 0, S.ADR(v), 8); Os.hook.FClose(fd) END
	END Beat;

	PROCEDURE Members (): INTEGER;
		VAR j, n: INTEGER;
	BEGIN
		n := 1; FOR j := 0 TO slots - 1 DO IF (j # idx) & member[j] THEN INC(n) END END;
		RETURN n
	END Members;

	PROCEDURE Adopter (): INTEGER;
	(* младший живой номер по взгляду этого узла *)
		VAR j: INTEGER;
	BEGIN
		j := 0; WHILE (j < idx) & ~member[j] DO INC(j) END;
		RETURN j
	END Adopter;

	PROCEDURE Rehome (k: VG.Kind; ext: VJ.FileStore; kno: INTEGER): INTEGER;
	(* ключи слоя погибшего, которыми владеет этот узел, — в свой слой *)
		VAR pos, len, ver, c, i: INTEGER; key: LONGINT; keys: POINTER TO ARRAY OF LONGINT;
	BEGIN
		NEW(keys, 2 * ObxAnts.maxHerds); c := 0; pos := 0;
		WHILE ext.Next(kno, pos, key) & (c < LEN(keys)) DO keys[c] := key; INC(c) END;
		FOR i := 0 TO c - 1 DO
			IF VN.Here(keys[i]) & VG.TakeOut(k, keys[i], snap^, len, ver) & VG.PutIn(k, keys[i], snap^, len, ver) THEN END
		END;
		RETURN c
	END Rehome;

	PROCEDURE Adopt (j: INTEGER);
	(* снимки погибшего j — слоем хранилища; Rebalance отдаёт чужие ключи, свои — себе *)
		VAR name: ARRAY 12 OF CHAR; p: ARRAY 1024 OF CHAR; ext: VJ.FileStore; res, moved, c: INTEGER;
	BEGIN
		NodeName(j, name);
		IF Exists(dir, "adopted-" + name) THEN RETURN END;
		Path(dir, name + ".snap", p);
		IF (mutNoAdopt IN mut) OR ~Exists(dir, name + ".snap") THEN PutText(dir, "adopted-" + name, "0"); RETURN END;
		ext := VJ.OpenStore(p, res);
		IF res # VJ.ok THEN PutText(dir, "adopted-" + name, "-1"); RETURN END;
		ASSERT((ext.TypeNo("herd") = st.TypeNo("herd")) & (ext.TypeNo("nest") = st.TypeNo("nest")), 120);
		lay.ext := ext;
		moved := VN.Rebalance();
		c := Rehome(ObxAnts.herdKind, ext, st.TypeNo("herd")) + Rehome(ObxAnts.nestKind, ext, st.TypeNo("nest"));
		lay.ext := NIL; ext.Close;
		Strings.IntToString(moved + c, p); PutText(dir, "adopted-" + name, p)
	END Adopt;

	PROCEDURE Survey (now: LONGINT): BOOLEAN;
	(* состав по файлам сердцебиения; TRUE — изменился *)
		VAR j: INTEGER; v: LONGINT; name: ARRAY 12 OF CHAR; live, ch, c: BOOLEAN;
	BEGIN
		ch := FALSE;
		FOR j := 0 TO slots - 1 DO
			IF j # idx THEN
				NodeName(j, name);
				live := GetLong(dir, name + ".beat", v) & (v > 0) & (now - v < detectMs);
				IF live & ~member[j] THEN
					member[j] := TRUE; gone[j] := FALSE; c := VN.SetAlive(name, TRUE); ch := TRUE
				ELSIF ~live & member[j] THEN
					member[j] := FALSE; gone[j] := TRUE; c := VN.SetAlive(name, FALSE); ch := TRUE
				END
			END
		END;
		IF ch THEN
			FOR j := 0 TO slots - 1 DO
				IF gone[j] & (Adopter() = idx) THEN Adopt(j); gone[j] := FALSE END
			END
		END;
		RETURN ch
	END Survey;

	(* --- пастух -------------------------------------------------------------------------- *)

	PROCEDURE Drive (now: LONGINT; look: BOOLEAN);
		VAR h: INTEGER; id: VG.Id; v: ObxAnts.HerdView; g: ObxAnts.Go; l: ObxAnts.Look; here: BOOLEAN;
	BEGIN
		INC(drives); ignored := 0;
		FOR h := 0 TO ObxAnts.herds - 1 DO
			ObxAnts.HerdId(h, id); here := VN.Here(id.key);
			IF ~here THEN owned[h] := FALSE; known[h] := FALSE
			ELSE
				IF ~owned[h] THEN owned[h] := TRUE; known[h] := FALSE; ownSince[h] := now END;
				IF (now - ownSince[h] >= patienceMs) OR (mutNoPatience IN mut) THEN
					IF VG.Active(id) & VG.With(id, v) THEN
						IF known[h] & (v.h.steps < lastSteps[h]) THEN INC(regress) END;
						known[h] := TRUE; lastSteps[h] := v.h.steps;
						curSteps[h] := v.h.steps; curN[h] := v.h.n; curBrought[h] := v.h.brought; INC(ignored, v.h.ignored);
						IF look THEN IF VG.Tell(id, l) THEN END
						ELSIF ~paused THEN g.round := v.h.steps; IF VG.Tell(id, g) THEN END
						END
					ELSIF VG.Tell(id, l) THEN	(* поднять: из снимка или новое стадо *)
					END
				END
			END
		END
	END Drive;

	(* --- файлы состояния ----------------------------------------------------------------- *)

	PROCEDURE Cat (VAR t: ARRAY OF CHAR; VAR n: INTEGER; IN s: ARRAY OF CHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (s[i] # 0X) & (n < LEN(t) - 1) DO t[n] := s[i]; INC(n); INC(i) END;
		t[n] := 0X
	END Cat;

	PROCEDURE CatInt (VAR t: ARRAY OF CHAR; VAR n: INTEGER; x: LONGINT; sep: CHAR);
		VAR d: ARRAY 24 OF CHAR; s: ARRAY 2 OF CHAR;
	BEGIN
		Strings.IntToString(x, d); Cat(t, n, d); s[0] := sep; s[1] := 0X; Cat(t, n, s)
	END CatInt;

	PROCEDURE WriteFiles (now: LONGINT);
		VAR name: ARRAY 12 OF CHAR; n, h, i, k, x, y, total: INTEGER; id: VG.Id; v: ObxAnts.HerdView; c: BOOLEAN;
			lf: ARRAY 2 OF CHAR;
	BEGIN
		NodeName(idx, name);
		n := 0;
		FOR h := 0 TO ObxAnts.herds - 1 DO
			IF owned[h] & known[h] THEN
				CatInt(text, n, h, " "); CatInt(text, n, curSteps[h], " "); CatInt(text, n, curN[h], " ");
				CatInt(text, n, curBrought[h], 0AX)
			END
		END;
		PutText(dir, name + ".ants", text^);
		IF view THEN
			n := 0;
			FOR h := 0 TO ObxAnts.herds - 1 DO
				ObxAnts.HerdId(h, id);
				IF owned[h] & known[h] & VG.Active(id) & VG.With(id, v) THEN
					k := MIN(v.h.n, ObxAnts.PerHerd());
					CatInt(text, n, h, " "); CatInt(text, n, v.h.steps, " "); CatInt(text, n, k, " ");
					FOR i := 0 TO k - 1 DO
						v.h.Ant(i, x, y, c); CatInt(text, n, x, " "); CatInt(text, n, y, " ");
						IF c THEN Cat(text, n, "1 ") ELSE Cat(text, n, "0 ") END
					END;
					Cat(text, n, 0AX)
				END
			END;
			PutText(dir, name + ".dots", text^)
		END;
		total := ObxAnts.Total(); IF total < 0 THEN total := 0 END;
		n := 0;
		Cat(text, n, "idx="); CatInt(text, n, idx, " ");
		Cat(text, n, "alive="); CatInt(text, n, Members(), " ");
		Cat(text, n, "joined=");
		IF now - startMs >= patienceMs THEN Cat(text, n, "1 ") ELSE Cat(text, n, "0 ") END;
		Cat(text, n, "migrations="); CatInt(text, n, VN.movedOut, " ");
		Cat(text, n, "total="); CatInt(text, n, total, " ");
		Cat(text, n, "regress="); CatInt(text, n, regress, " ");
		Cat(text, n, "ignored="); CatInt(text, n, ignored, " ");
		Cat(text, n, "drives="); CatInt(text, n, drives, " ");
		IF sec # NIL THEN
			Cat(text, n, "tls="); CatInt(text, n, sec.ready, " "); Cat(text, n, "tlsfail="); CatInt(text, n, sec.failed, " ")
		ELSE Cat(text, n, "tls=0 tlsfail=0 ")
		END;
		Cat(text, n, "forged="); CatInt(text, n, w.forged, " ");
		IF sec # NIL THEN
			Cat(text, n, "rotations="); CatInt(text, n, sec.rotations, " "); Cat(text, n, "rotatefail="); CatInt(text, n, sec.rotateFailed, " ");
			Cat(text, n, "revoked="); CatInt(text, n, sec.revoked, " "); Cat(text, n, "listed="); CatInt(text, n, sec.listed, 0AX)
		ELSE lf[0] := 0AX; lf[1] := 0X; Cat(text, n, "rotations=0 rotatefail=0 revoked=0 listed=0" + lf)
		END;
		PutText(dir, name + ".status", text^)
	END WriteFiles;

	(* --- главный цикл -------------------------------------------------------------------- *)

	PROCEDURE Pass;
		VAR k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := VT.Poll(w, tickMs);
		k := ActorV.Run(-1);
		ok := VG.Flush();	(* снимки — до писем на провод *)
		k := VN.Flush()
	END Pass;

	PROCEDURE Leave;
	(* сохранить стада и гнездо, объявить выход *)
		VAR i, k: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 1 TO 5 DO Pass END;
		k := VG.SaveAll(ObxAnts.herdKind); k := VG.SaveAll(ObxAnts.nestKind);
		ok := VG.Flush(); ok := lay.Sync();
		Beat(-1)
	END Leave;

	PROCEDURE Run*;
	(** Узел кластера; параметры — в описании модуля. Возвращает управление по файлам stop и
		leave-N<IDX>, по LIFE и WATCH. *)
		VAR name, peer: ARRAY 12 OF CHAR; adr: ARRAY 64 OF CHAR; p: ARRAY 1024 OF CHAR; gui, guiWas: ARRAY 32 OF CHAR;
			res, j, ants, herds: INTEGER; now, lastBeat, lastWrite, lastDrive, lastLook, lastReb, lastCp, guiAt: LONGINT;
			ch, ok: BOOLEAN; go: ObxAnts.Go; look: ObxAnts.Look; food: ObxAnts.Food;
	BEGIN
		GetPar("DIR", dir); ASSERT(dir # "", 20);
		idx := ParInt("IDX", 0); ASSERT((idx >= 0) & (idx < slots), 21);
		ants := ParInt("ANTS", 60); herds := ParInt("HERDS", MIN(ants, 100));
		stepMs := ParInt("STEP", 300); tickMs := ParInt("TICK", 20);
		GetPar("HOST", host); IF host = "" THEN host := "127.0.0.1" END;
		GetPar("REMOTE", remote); IF remote = "" THEN remote := host$ END;
		port := ParInt("PORT", 21000);
		detectMs := ParInt("DETECT", 1500); patienceMs := ParInt("PATIENCE", 1000);
		view := ParInt("VIEW", 1) # 0; watch := ParInt("WATCH", 0) # 0; life := ParInt("LIFE", 0);
		mut := BITS(ParInt("MUT", 0));
		ObxAnts.mutations := mut * {0 .. 7};
		ObxAnts.Configure(ants, herds);
		NEW(text, maxText); NEW(sbuf, maxText); NEW(snap, 65536);
		Os.hook.MakeDir(dir);
		NodeName(idx, name);
		Path(dir, name + ".snap", p); Os.hook.FRemove(p);	(* номер узла начинает с пустого хранилища *)
		Remove(dir, "adopted-" + name);
		st := VJ.OpenStore(p, res); ASSERT(res = VJ.ok, 100);
		Path(dir, name + ".log", p); Os.hook.FRemove(p);
		log := VJ.OpenLog(p, res); ASSERT(res = VJ.ok, 105); VG.SetLog(log);	(* снимок на каждое письмо — только у журнального вида *)
		NEW(lay); lay.own := st;
		ObxAnts.Register(lay, lay);
		VG.SetSnapEvery(ObxAnts.herdKind, 1); VG.SetSnapEvery(ObxAnts.nestKind, 1);
		VN.Declare(go, res); ASSERT(res = ActorV.ok, 101);
		VN.Declare(look, res); ASSERT(res = ActorV.ok, 102);
		VN.Declare(food, res); ASSERT(res = ActorV.ok, 103);
		Addr(idx, adr); VT.New(adr, w, res); ASSERT(res = 0, 104);
		Secure(name);
		FOR j := 0 TO slots - 1 DO
			member[j] := FALSE; gone[j] := FALSE;
			IF j # idx THEN NodeName(j, peer); Addr(j, adr); VT.Peer(w, peer, adr) END
		END;
		VN.Join(name, w);
		FOR j := 0 TO ObxAnts.maxHerds - 1 DO owned[j] := FALSE; known[j] := FALSE; lastSteps[j] := 0 END;
		regress := 0; drives := 0; ignored := 0; paused := FALSE;
		startMs := Os.hook.NowMs(); now := startMs;
		Beat(now); lastBeat := now; lastWrite := 0; lastDrive := 0; lastLook := now; lastReb := now; lastCp := now;
		ok := GetText(dir, "gui", guiWas); guiAt := now;
		LOOP
			Pass;
			now := Os.hook.NowMs();
			IF now - lastBeat >= beatMs THEN
				Beat(now); lastBeat := now;
				IF sec # NIL THEN ActorVTls.Signal(sec, dir + "/signal", ok) END;	(* сменился сигнал — Rotate и Rescan *)
				ch := Survey(now);
				IF ch OR (now - lastReb >= rebalanceMs) THEN j := VN.Rebalance(); lastReb := now END;
				IF Exists(dir, "stop") THEN EXIT END;
				IF Exists(dir, "leave-" + name) THEN Leave; EXIT END;
				paused := Exists(dir, "pause");
				IF (life > 0) & (now - startMs > LONG(life) * 1000) THEN EXIT END;
				IF watch THEN
					ok := GetText(dir, "gui", gui);
					IF gui # guiWas THEN guiWas := gui; guiAt := now ELSIF now - guiAt > watchMs THEN EXIT END
				END
			END;
			IF now - lastDrive >= stepMs THEN
				lastDrive := now;
				Drive(now, paused & (now - lastLook >= lookMs));
				IF paused & (now - lastLook >= lookMs) THEN lastLook := now END
			END;
			IF now - lastWrite >= writeMs THEN lastWrite := now; WriteFiles(now) END;
			IF now - lastCp >= checkpointMs THEN lastCp := now; ok := VG.Checkpoint() END	(* журнал узла короткий *)
		END;
		VT.Shutdown(w); VN.Leave;
		log.Close; st.Close
	END Run;

END ObxAntsNode.
