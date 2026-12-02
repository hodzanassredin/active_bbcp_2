MODULE Actor_devVNode;
(** Узел кластера виртуальных акторов ActorVNet по TCP для
	tools/test-vcluster.sh. Параметры — внешние переменные (--DIR, --ROLE,
	--IDX, --N, --BASE, --LETTERS, --KEYS, --JOIN). Узел Ni слушает
	127.0.0.1:BASE+i (или --HOST); члены N0 .. N(N-1); узел с --JOIN=1
	вступает позже (до файла «join» его считают мёртвым).

	Каталог прогона: узел пишет ROLE.ready, ROLE.recv (писем принято),
	ROLE.audit (ключей и сумма у узла), ROLE.moved (снимков принято),
	ROLE.width (ширина адреса узлов, принятых в рукопожатии), ROLE.rreg
	(напоминаний зарегистрировано), ROLE.rfired (писем Reminder пришло),
	ROLE.rin (записей напоминаний принято переездом). Команды —
	файлы: «send» — N0 шлёт LETTERS писем случайным ключам кластера (KEYS
	ключей), в конце — Fin каждому узлу; «join» — все считают последний
	узел живым и делают Rebalance; «audit» — узел пишет сумму своих ключей;
	«remind» — узел ставит разовое напоминание (через RDELAY мс) каждому
	своему ключу из 1..RKEYS (ActorVRemind, корзина 100 мс);
	«stop» — выход. *)

	IMPORT SYSTEM, Dialog, Strings, Services, Libc := LinLibc, ActorV, VG := ActorVGrain, VN := ActorVNet, VT := ActorVNetTcp, VR := ActorVRemind;

	TYPE
		Acc = RECORD (VG.State) n, sum: INTEGER END;
		Add = RECORD (ActorV.Msg) x: INTEGER END;
		Fin = RECORD (ActorV.Msg) count: INTEGER END;
		Get = RECORD (ActorV.Visitor) a: Acc END;

	VAR
		dir, role: ARRAY 256 OF CHAR;
		idx, n, base, letters, keys: INTEGER;
		accs: VG.Kind; sample: Acc; none: VG.NoTemp;
		w: VT.Wire;
		got, fins, rfired, rkeys, rdelay: INTEGER;
		finKey: LONGINT;

	PROCEDURE (VAR s: Acc) Handle (IN self: VG.Id; VAR t: VG.Temp; IN m: ActorV.Msg);
	BEGIN
		WITH m: Add DO INC(s.n); INC(s.sum, m.x); INC(got)
		| m: Fin DO INC(fins)
		| m: VR.Reminder DO INC(rfired)
		ELSE
		END
	END Handle;

	PROCEDURE (VAR v: Get) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		v.a := s(Acc)
	END Do;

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

	PROCEDURE Path (IN name: ARRAY OF CHAR; OUT p: ARRAY OF SHORTCHAR);
		VAR s: ARRAY 512 OF CHAR;
	BEGIN
		s := dir + "/" + name; p := SHORT(s$)
	END Path;

	PROCEDURE Exists (IN name: ARRAY OF CHAR): BOOLEAN;
		VAR p: ARRAY 512 OF SHORTCHAR; fd, r: INTEGER;
	BEGIN
		Path(name, p); fd := Libc.open(p, Libc.O_RDONLY, {});
		IF fd < 0 THEN RETURN FALSE END;
		r := Libc.close(fd); RETURN TRUE
	END Exists;

	PROCEDURE Put (IN name, text: ARRAY OF CHAR);
	(* целиком: во временный файл и переименование *)
		VAR p, q: ARRAY 512 OF SHORTCHAR; t: ARRAY 512 OF CHAR; fd, r: INTEGER; s: ARRAY 256 OF SHORTCHAR; k: SYSTEM.ADDRESS;
	BEGIN
		t := name + ".tmp"; Path(t, q); Path(name, p);
		fd := Libc.open(q, Libc.O_WRONLY + Libc.O_CREAT + Libc.O_TRUNC, {7, 8});
		IF fd < 0 THEN RETURN END;
		s := SHORT(text$); k := Libc.write(fd, SYSTEM.ADR(s[0]), LEN(s$));
		r := Libc.close(fd); r := Libc.rename(q, p)
	END Put;

	PROCEDURE PutInt (IN name: ARRAY OF CHAR; x: LONGINT);
		VAR s: ARRAY 32 OF CHAR;
	BEGIN
		Strings.IntToString(x, s); Put(name, s)
	END PutInt;

	PROCEDURE NodeName (i: INTEGER; OUT s: ARRAY OF CHAR);
		VAR d: ARRAY 12 OF CHAR;
	BEGIN
		Strings.IntToString(i, d); s := "N" + d
	END NodeName;

	PROCEDURE Pass (ms: INTEGER);
		VAR k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := VT.Poll(w, ms);
		REPEAT k := ActorV.Run(-1) UNTIL ActorV.Ready() = 0;
		ok := VG.Flush(); k := VN.Flush(); k := VR.Fire(-1)
	END Pass;

	PROCEDURE Remind;
		VAR key: LONGINT; id: VG.Id; c: INTEGER;
	BEGIN
		c := 0;
		FOR key := 1 TO rkeys DO
			IF VN.Here(key) THEN VG.IdOf(accs, key, id); IF VR.Register(id, 1, rdelay, 0) THEN INC(c) END END
		END;
		PutInt(role + ".rreg", c)
	END Remind;

	PROCEDURE Send;
	(* LETTERS писем ключам 1..KEYS пачками по 10 000; затем Fin каждому узлу *)
		VAR i, j: INTEGER; id: VG.Id; m: Add; f: Fin; nm, o: VN.Name; key, seed: LONGINT; ok: BOOLEAN;
	BEGIN
		seed := 12345; m.x := 1;
		i := 0;
		WHILE i < letters DO
			j := 0;
			WHILE (j < 10000) & (i < letters) DO
				seed := (seed * 1103515245 + 12345) MOD 2147483648;
				key := 1 + seed MOD keys;
				VG.IdOf(accs, key, id); ok := VG.Tell(id, m);
				INC(i); INC(j)
			END;
			Pass(0)
		END;
		FOR j := 0 TO n - 1 DO	(* Fin — ключу у каждого узла *)
			NodeName(j, nm); key := 1000000000;
			IF VN.Alive(nm) THEN LOOP VN.OwnerOf(key, o); IF o = nm THEN EXIT END; INC(key) END;
			f.count := letters; VG.IdOf(accs, key, id); ok := VG.Tell(id, f) END
		END;
		Pass(0)
	END Send;

	PROCEDURE Audit;
	(* ключи узла: подъём каждого (локальное письмо Add(0)) и сумма *)
		VAR pos, cnt: INTEGER; key: LONGINT; sum: LONGINT; id: VG.Id; g: Get; m: Add; ok: BOOLEAN; s, d: ARRAY 64 OF CHAR;
	BEGIN
		ok := VG.SaveAll(accs) >= 0;	(* у каждого поднятого — снимок: обход хранилища видит всех *)
		cnt := 0; sum := 0; pos := 0; m.x := 0;
		WHILE VG.NextStored(accs, pos, key) DO
			IF (key < 1000000000) & VN.Here(key) THEN
				VG.IdOf(accs, key, id); ok := VG.Tell(id, m);
				REPEAT ok := ActorV.Run(-1) > 0 UNTIL ActorV.Ready() = 0;
				IF VG.With(id, g) THEN INC(cnt); INC(sum, g.a.sum) END
			END
		END;
		Strings.IntToString(cnt, s); Strings.IntToString(sum, d);
		s := s + " " + d; Put(role + ".audit", s)
	END Audit;

	PROCEDURE Run*;
		VAR res, i, last, joined, lastR: INTEGER; rem: BOOLEAN; lastIn: LONGINT; adr, host: ARRAY 64 OF CHAR; nm: VN.Name; d: ARRAY 12 OF CHAR; ch, sent, aud: BOOLEAN; t0, t1, lastMoved: LONGINT; lastWidth: INTEGER;
	BEGIN
		GetPar("DIR", dir); GetPar("ROLE", role); GetPar("HOST", host); IF host = "" THEN host := "127.0.0.1" END;
		idx := GetInt("IDX", 0); n := GetInt("N", 2); base := GetInt("BASE", 7100);
		letters := GetInt("LETTERS", 100000); keys := GetInt("KEYS", 10000); joined := GetInt("JOIN", 0);
		rkeys := GetInt("RKEYS", 10000); rdelay := GetInt("RDELAY", 5000);
		VR.SetWheel(100, 2); VR.Open(VG.NewMemStore(), NIL);
		VG.RegisterKind("vnode-acc", sample, none, VG.NewMemStore(), accs, res); ASSERT(res = VG.ok, 100);
		Strings.IntToString(base + idx, d); adr := host + ":" + d;
		VT.New(adr, w, res); ASSERT(res = 0, 101);
		NodeName(idx, nm); VN.Join(nm, w);
		FOR i := 0 TO n - 1 DO
			IF i # idx THEN
				NodeName(i, nm); Strings.IntToString(base + i, d); adr := host + ":" + d;
				VT.Peer(w, nm, adr);
				ch := VN.SetAlive(nm, (i < n - 1) OR (joined = 0))
			END
		END;
		res := VN.Rebalance();
		Put(role + ".ready", "1");
		rem := FALSE; lastR := -1; lastIn := 0;
		sent := FALSE; aud := FALSE; last := -1; lastMoved := 0; lastWidth := 0; t0 := Services.Ticks();
		WHILE ~Exists("stop") & (Services.Ticks() - t0 < 600000) DO
			Pass(1);
			IF (idx = 0) & ~sent & Exists("send") THEN sent := TRUE; Send END;
			IF Exists("join") THEN
				NodeName(n - 1, nm);
				IF VN.SetAlive(nm, TRUE) THEN
					t1 := Services.Ticks(); res := VN.Rebalance(); t1 := Services.Ticks() - t1;
					PutInt(role + ".gave", res); PutInt(role + ".gavems", t1)
				END
			END;
			IF got # last THEN last := got; PutInt(role + ".recv", got) END;
			IF fins > 0 THEN PutInt(role + ".fin", got); fins := 0 END;
			IF VN.movedIn # lastMoved THEN lastMoved := VN.movedIn; PutInt(role + ".moved", lastMoved) END;
			IF ORD(w.widths) # lastWidth THEN lastWidth := ORD(w.widths); PutInt(role + ".width", lastWidth) END;
			IF ~rem & Exists("remind") THEN rem := TRUE; Remind END;
			IF rfired # lastR THEN lastR := rfired; PutInt(role + ".rfired", rfired) END;
			IF VN.remindIn # lastIn THEN lastIn := VN.remindIn; PutInt(role + ".rin", lastIn) END;
			IF ~aud & Exists("audit") THEN aud := TRUE; Audit END;
			IF aud & ~Exists("audit") THEN aud := FALSE END
		END;
		VT.Shutdown(w);
		Put(role + ".done", "1")
	END Run;

END Actor_devVNode.
