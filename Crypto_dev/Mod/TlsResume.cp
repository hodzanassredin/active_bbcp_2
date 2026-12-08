MODULE Crypto_devTlsResume;
(** TLS 1.3: возобновление по PSK (NewSessionTicket, psk_dhe_ke) и ранние данные (0-RTT) в памяти, ADR 0128.
	Клиент и сервер — CryptoTLSPush на общей памяти. Порча каждой защиты (binder, срок тикета, одноразовость ранних данных,
	окно возраста, выключенные по умолчанию ранние данные) выключается через CryptoTLS.mutations и должна быть поймана. *)

	IMPORT Kernel, CryptoTLS, CryptoTLSPush, UnitAssert;

	CONST big = 3000;

	TYPE
		Shelf = POINTER TO RECORD (CryptoTLS.TicketStore)	(* один ключ и список отпечатков — как общее хранилище процессов *)
			key: CryptoTLS.TicketKey;
			fps: ARRAY 64 OF ARRAY 16 OF SHORTCHAR;
			n, seals, opens: INTEGER
		END;

	VAR cert, key: ARRAY 2048 OF SHORTCHAR;
		stateless: BOOLEAN;	(* Fresh: сервер выдаёт тикеты без хранения (ADR 0140) *)

	PROCEDURE Add (VAR d: ARRAY OF SHORTCHAR; IN line: ARRAY OF SHORTCHAR);
		VAR n, i: INTEGER;
	BEGIN
		n := 0; WHILE d[n] # 0X DO INC(n) END;
		i := 0; WHILE line[i] # 0X DO d[n + i] := line[i]; INC(i) END;
		d[n + i] := 0AX; d[n + i + 1] := 0X
	END Add;

	PROCEDURE Pems;
	BEGIN
		cert[0] := 0X; key[0] := 0X;
		Add(cert, "-----BEGIN CERTIFICATE-----");
		Add(cert, "MIIBlDCCATugAwIBAgIUT6WGCV1t/NfvmcnMP+mnIe8bNBwwCgYIKoZIzj0EAwIw");
		Add(cert, "FDESMBAGA1UEAwwJbG9jYWxob3N0MCAXDTI2MTIwMzAwMjU0N1oYDzIxMjYxMTA5");
		Add(cert, "MDAyNTQ3WjAUMRIwEAYDVQQDDAlsb2NhbGhvc3QwWTATBgcqhkjOPQIBBggqhkjO");
		Add(cert, "PQMBBwNCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+9zjK+Ox5X0Xp1cPQ9UVexyT0");
		Add(cert, "2YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78Xo2kwZzAdBgNVHQ4EFgQUMApNgJdfhhER");
		Add(cert, "H7Hgb0arGhqaJuQwHwYDVR0jBBgwFoAUMApNgJdfhhERH7Hgb0arGhqaJuQwDwYD");
		Add(cert, "VR0TAQH/BAUwAwEB/zAUBgNVHREEDTALgglsb2NhbGhvc3QwCgYIKoZIzj0EAwID");
		Add(cert, "RwAwRAIgKqwVG2XW7l7xU8mK1m7HkrrfmUcpxysmUysfqOO/pW0CIAPa+MwGYm4f");
		Add(cert, "K/tai9+UIqSJ4Ejx/g3adRTUNqwnK45N");
		Add(cert, "-----END CERTIFICATE-----");
		Add(key, "-----BEGIN PRIVATE KEY-----");
		Add(key, "MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg+Lntls2sQ973CvS1");
		Add(key, "i0lkX8btLG8KTA6HpK5wS/X7GoqhRANCAATFUGflYSUek2R3aKM7lmkqQqsJhXh+");
		Add(key, "9zjK+Ox5X0Xp1cPQ9UVexyT02YNNtuJK0MSzqTJFKkgB1iHN0Q0mC78X");
		Add(key, "-----END PRIVATE KEY-----");
	END Pems;

	PROCEDURE Pump (a, b: CryptoTLSPush.Session): BOOLEAN;
		(* вывод a — ввод b; TRUE, если что-то перетекло *)
		VAR buf: ARRAY 4096 OF BYTE; n: INTEGER; moved: BOOLEAN;
	BEGIN
		moved := FALSE;
		LOOP
			a.Output(buf, 0, LEN(buf), n);
			IF n <= 0 THEN EXIT END;
			a.Consumed(n); b.Feed(buf, 0, n); b.Step; moved := TRUE
		END;
		RETURN moved
	END Pump;

	PROCEDURE Settle (s, c: CryptoTLSPush.Session);
		VAR k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := 0;
		WHILE (k < 60) & ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END;
		k := 0;
		WHILE (k < 5) & (Pump(c, s) OR Pump(s, c)) DO INC(k) END
	END Settle;

	PROCEDURE Fresh (tickets: BOOLEAN; early: INTEGER; OUT sctx, cctx: CryptoTLS.Context);
		VAR ok: BOOLEAN;
	BEGIN
		Pems;
		CryptoTLS.mutations := {}; CryptoTLS.clockSkew := 0;
		sctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(cert), "сертификат сервера");
		IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
		sctx.SetTickets(tickets); sctx.SetEarlyData(early); sctx.SetStatelessTickets(stateless);
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента")
	END Fresh;

	PROCEDURE Full (sctx, cctx: CryptoTLS.Context; OUT s, c: CryptoTLSPush.Session);
		(* рукопожатие без тикета или с ним: на тех же контекстах *)
	BEGIN
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c)
	END Full;

	PROCEDURE Msg (VAR b: ARRAY OF BYTE; n, seed: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO b[i] := SHORT(SHORT((i * 7 + seed) MOD 100)) END
	END Msg;

	PROCEDURE Same (VAR a, b: ARRAY OF BYTE; n: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < n) & (a[i] = b[i]) DO INC(i) END;
		RETURN i = n
	END Same;

	PROCEDURE Talk (from, to: CryptoTLSPush.Session; seed: INTEGER): BOOLEAN;
		(* big байт от from к to; TRUE, если дошли без искажений *)
		VAR src, dst: ARRAY big OF BYTE; n, got, k: INTEGER; ok: BOOLEAN;
	BEGIN
		Msg(src, big, seed);
		IF ~from.Write(src, 0, big) THEN RETURN FALSE END;
		got := 0; k := 0;
		WHILE (got < big) & (k < 100) DO
			ok := Pump(from, to); ok := Pump(to, from); to.Step;
			to.ReadPlain(dst, got, big - got, n); INC(got, n); INC(k)
		END;
		RETURN (got = big) & Same(src, dst, big)
	END Talk;

	PROCEDURE TestNoTicketsByDefault*;
		(* сервер по умолчанию тикетов не выдаёт: у клиента нечего предъявить, следующее соединение — полное *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		Fresh(FALSE, 0, sctx, cctx);
		Full(sctx, cctx, s, c);
		UnitAssert.True(s.Established() & c.Established(), "первое рукопожатие");
		UnitAssert.EqualInt(0, sctx.TicketsIssued(), "тикетов не выдано");
		UnitAssert.True(~cctx.HasClientTicket("localhost"), "у клиента тикета нет");
		Full(sctx, cctx, s, c);
		UnitAssert.True(s.Established() & c.Established() & ~s.Resumed() & ~c.Resumed(), "второе — полное")
	END TestNoTicketsByDefault;

	PROCEDURE TestResumption*;
		(* тикет после рукопожатия; три соединения подряд, каждое после первого возобновлено без сертификатов *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; i, ss, sg, cs, cg, s0, g0: INTEGER;
	BEGIN
		Fresh(TRUE, 0, sctx, cctx);
		Full(sctx, cctx, s, c);
		UnitAssert.True(s.Established() & c.Established(), "полное рукопожатие");
		UnitAssert.True(~s.Resumed() & ~c.Resumed(), "первое не возобновлено");
		UnitAssert.EqualInt(1, sctx.TicketsIssued(), "сервер выдал тикет");
		UnitAssert.True(cctx.HasClientTicket("localhost"), "клиент сохранил тикет");
		c.Negotiated(s0, g0);
		FOR i := 1 TO 3 DO
			Full(sctx, cctx, s, c);
			UnitAssert.True(s.Established() & c.Established(), "возобновлённое рукопожатие");
			UnitAssert.True(s.Resumed() & c.Resumed(), "возобновлено по тикету");
			UnitAssert.True(c.PeerCertificate() = NIL, "сертификат не передавался");
			s.Negotiated(ss, sg); c.Negotiated(cs, cg);
			UnitAssert.True((ss = cs) & (ss = s0), "набор шифров тот же");
			UnitAssert.True((sg = cg) & (sg # 0), "обмен ключами psk_dhe_ke: группа согласована");
			UnitAssert.True(Talk(c, s, i), "клиент -> сервер после возобновления");
			UnitAssert.True(Talk(s, c, i + 5), "сервер -> клиент после возобновления");
			UnitAssert.True(cctx.HasClientTicket("localhost"), "новый тикет получен")
		END;
		UnitAssert.EqualInt(4, sctx.TicketsIssued(), "по тикету на соединение")
	END TestResumption;

	PROCEDURE TestOtherServerFallsBack*;
		(* тикет чужого сервера не опознан: полное рукопожатие, без отказа *)
		VAR sctx, cctx, s2, c2: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		Fresh(TRUE, 0, sctx, cctx);
		Full(sctx, cctx, s, c);
		Fresh(TRUE, 0, s2, c2);
		s := CryptoTLSPush.NewServer(s2); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено");
		UnitAssert.True(~s.Resumed() & ~c.Resumed(), "полное рукопожатие");
		UnitAssert.True(c.PeerCertificate() # NIL, "сертификат передан")
	END TestOtherServerFallsBack;

	PROCEDURE BadBinder (mut: SET; VAR resumed, up: BOOLEAN);
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		Fresh(TRUE, 0, sctx, cctx);
		Full(sctx, cctx, s, c);
		CryptoTLS.mutations := mut;
		Full(sctx, cctx, s, c);
		CryptoTLS.mutations := {};
		up := s.Established() & c.Established(); resumed := s.Resumed()
	END BadBinder;

	PROCEDURE TestBadBinderRejected*;
		(* клиент шлёт неверный binder: сервер обрывает рукопожатие (RFC 8446, 4.2.11.2), а не принимает тикет *)
		VAR resumed, up: BOOLEAN;
	BEGIN
		BadBinder({CryptoTLS.mutClientBadBinder}, resumed, up);
		UnitAssert.True(~up & ~resumed, "неверный binder отвергнут")
	END TestBadBinderRejected;

	PROCEDURE TestMutNoBinder*;
		VAR resumed, up: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		BadBinder({CryptoTLS.mutClientBadBinder, CryptoTLS.mutNoBinder}, resumed, up);
		UnitAssert.True(~up & ~resumed, "неверный binder отвергнут");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «binder не проверяется» ловится")
	END TestMutNoBinder;

	PROCEDURE Expired (mut: SET; VAR resumed, up: BOOLEAN);
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		Fresh(TRUE, 0, sctx, cctx);
		Full(sctx, cctx, s, c);
		CryptoTLS.clockSkew := 3 * 7200 * 1000;	(* срок тикета (два часа) прошёл *)
		CryptoTLS.mutations := mut;
		Full(sctx, cctx, s, c);
		CryptoTLS.mutations := {}; CryptoTLS.clockSkew := 0;
		up := s.Established() & c.Established(); resumed := s.Resumed() OR c.Resumed()
	END Expired;

	PROCEDURE TestExpiredTicket*;
		(* просроченный тикет: клиент его не предъявляет; предъявленный сервер отвергает — полное рукопожатие *)
		VAR resumed, up: BOOLEAN;
	BEGIN
		Expired({}, resumed, up);
		UnitAssert.True(up & ~resumed, "клиент не предъявляет просроченный тикет");
		Expired({CryptoTLS.mutClientNoExpiry}, resumed, up);
		UnitAssert.True(up & ~resumed, "сервер отвергает просроченный тикет")
	END TestExpiredTicket;

	PROCEDURE TestMutNoExpiry*;
		VAR resumed, up: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Expired({CryptoTLS.mutClientNoExpiry, CryptoTLS.mutNoExpiry}, resumed, up);
		UnitAssert.True(up & ~resumed, "сервер отвергает просроченный тикет");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «срок тикета не проверяется» ловится")
	END TestMutNoExpiry;

	(* --- ранние данные -------------------------------------------------------------------------------- *)

	PROCEDURE Early (mut: SET; max: INTEGER; n: INTEGER; OUT s, c: CryptoTLSPush.Session; OUT got, dups: INTEGER;
			OUT inEarly, flight: BOOLEAN);
		(* ранние данные n байт: сервер с пределом max; got — сколько байт сервер вынул, inEarly — в ранней фазе ли они пришли *)
		VAR sctx, cctx: CryptoTLS.Context; s1, c1: CryptoTLSPush.Session; msg, dst: ARRAY big OF BYTE; k, m: INTEGER; ok: BOOLEAN;
	BEGIN
		Fresh(TRUE, max, sctx, cctx);
		Full(sctx, cctx, s1, c1);
		CryptoTLS.mutations := mut;
		Msg(msg, n, 11);
		c := CryptoTLSPush.NewClientEarly(cctx, "localhost", msg, 0, n);
		s := CryptoTLSPush.NewServer(sctx);
		ok := Pump(c, s);
		inEarly := s.InEarly();
		s.ReadPlain(dst, 0, big, got);
		flight := Same(msg, dst, got);
		Settle(s, c);
		CryptoTLS.mutations := {};
		s.ReadPlain(dst, 0, big, m); dups := m	(* после рукопожатия: сколько байт пришло сверх ранних *)
	END Early;

	PROCEDURE TestEarlyData*;
		(* сервер разрешил ранние данные: они приходят в первом полёте и помечены ранними; повторно после рукопожатия не приходят *)
		VAR s, c: CryptoTLSPush.Session; got, dups: INTEGER; inEarly, same: BOOLEAN;
	BEGIN
		Early({}, 16384, 100, s, c, got, dups, inEarly, same);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено");
		UnitAssert.True(s.Resumed() & c.Resumed(), "возобновлено");
		UnitAssert.True(s.EarlyAccepted() & c.EarlyAccepted(), "ранние данные приняты обеими сторонами");
		UnitAssert.EqualInt(100, got, "сервер получил ранние данные в первом полёте");
		UnitAssert.True(inEarly & same, "они помечены ранними и целы");
		UnitAssert.EqualInt(0, dups, "повторно не пришли");
		UnitAssert.True(~s.InEarly(), "после EndOfEarlyData чтение обычное");
		UnitAssert.True(Talk(c, s, 3) & Talk(s, c, 4), "обмен после ранних данных")
	END TestEarlyData;

	PROCEDURE TestEarlyOffByDefault*;
		(* по умолчанию ранние данные выключены: клиент, предложивший их (порча), получает отказ; данные доходят один раз
		   обычным путём после рукопожатия *)
		VAR s, c: CryptoTLSPush.Session; got, dups: INTEGER; inEarly, same: BOOLEAN;
	BEGIN
		Early({CryptoTLS.mutClientEarlyForce}, 0, 100, s, c, got, dups, inEarly, same);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено");
		UnitAssert.True(~s.EarlyAccepted() & ~c.EarlyAccepted(), "ранние данные не приняты");
		UnitAssert.EqualInt(0, got, "в первом полёте ничего не доставлено");
		UnitAssert.EqualInt(100, dups, "данные дошли после рукопожатия, один раз")
	END TestEarlyOffByDefault;

	PROCEDURE TestMutEarlyOff*;
		VAR s, c: CryptoTLSPush.Session; got, dups: INTEGER; inEarly, same: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Early({CryptoTLS.mutClientEarlyForce, CryptoTLS.mutEarlyOff}, 0, 100, s, c, got, dups, inEarly, same);
		UnitAssert.EqualInt(0, got, "в первом полёте ничего не доставлено");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «ранние данные принимаются, когда выключены» ловится")
	END TestMutEarlyOff;

	PROCEDURE TestEarlyTooLarge*;
		(* ранних данных больше, чем разрешил сервер в тикете: клиент их не предлагает, доставка — после рукопожатия *)
		VAR s, c: CryptoTLSPush.Session; got, dups: INTEGER; inEarly, same: BOOLEAN;
	BEGIN
		Early({}, 10, 100, s, c, got, dups, inEarly, same);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено");
		UnitAssert.True(~s.EarlyAccepted(), "ранние данные не предлагались");
		UnitAssert.EqualInt(100, dups, "данные дошли обычным путём")
	END TestEarlyTooLarge;

	PROCEDURE TestEarlyOverLimit*;
		(* клиент шлёт больше предела сервера в ранней фазе: сервер обрывает рукопожатие *)
		VAR s, c: CryptoTLSPush.Session; got, dups: INTEGER; inEarly, same: BOOLEAN;
	BEGIN
		Early({CryptoTLS.mutClientEarlyForce}, 10, 100, s, c, got, dups, inEarly, same);
		UnitAssert.True(~(s.Established() & c.Established()), "превышение предела ранних данных — разрыв")
	END TestEarlyOverLimit;

	PROCEDURE Replay (mut: SET; VAR second, deliver: BOOLEAN);
		(* первый полёт клиента с ранними данными дважды, на двух серверных сессиях одного контекста *)
		VAR sctx, cctx: CryptoTLS.Context; s1, c1, s2, c2, s3: CryptoTLSPush.Session; msg, fl, dst: ARRAY big OF BYTE;
			n, got: INTEGER; ok: BOOLEAN;
	BEGIN
		Fresh(TRUE, 16384, sctx, cctx);
		Full(sctx, cctx, s1, c1);
		CryptoTLS.mutations := mut;
		Msg(msg, 80, 5);
		c2 := CryptoTLSPush.NewClientEarly(cctx, "localhost", msg, 0, 80);
		c2.Output(fl, 0, big, n);	(* копия первого полёта, провод его не видел *)
		s2 := CryptoTLSPush.NewServer(sctx);
		ok := Pump(c2, s2);
		Settle(s2, c2);
		UnitAssert.True(s2.EarlyAccepted(), "первый раз ранние данные приняты");
		s3 := CryptoTLSPush.NewServer(sctx);
		s3.Feed(fl, 0, n); s3.Step;
		second := s3.EarlyAccepted();
		s3.ReadPlain(dst, 0, big, got); deliver := got > 0;
		CryptoTLS.mutations := {}
	END Replay;

	PROCEDURE TestReplayRejected*;
		(* переигранный первый полёт: тикет уже использован для ранних данных — данные не доставляются (RFC 8446, 8.1) *)
		VAR second, deliver: BOOLEAN;
	BEGIN
		Replay({}, second, deliver);
		UnitAssert.True(~second & ~deliver, "повтор не принят и не доставлен")
	END TestReplayRejected;

	PROCEDURE TestMutReplay*;
		VAR second, deliver: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Replay({CryptoTLS.mutReplay}, second, deliver);
		UnitAssert.True(~second & ~deliver, "повтор не принят и не доставлен");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «тикет не гасится» ловится")
	END TestMutReplay;

	PROCEDURE Aged (mut: SET; VAR early: BOOLEAN; VAR late: INTEGER);
		(* первый полёт перехвачен и доставлен серверу через минуту: возраст тикета не сходится *)
		VAR sctx, cctx: CryptoTLS.Context; s1, c1, s2, c2: CryptoTLSPush.Session; msg, dst: ARRAY big OF BYTE; ok: BOOLEAN; got: INTEGER;
	BEGIN
		Fresh(TRUE, 16384, sctx, cctx);
		Full(sctx, cctx, s1, c1);
		CryptoTLS.mutations := mut;
		Msg(msg, 80, 9);
		c2 := CryptoTLSPush.NewClientEarly(cctx, "localhost", msg, 0, 80);
		CryptoTLS.clockSkew := 60000;
		s2 := CryptoTLSPush.NewServer(sctx);
		ok := Pump(c2, s2);
		early := s2.EarlyAccepted();
		s2.ReadPlain(dst, 0, big, got); late := got;
		CryptoTLS.mutations := {}; CryptoTLS.clockSkew := 0
	END Aged;

	PROCEDURE TestStaleAgeRejected*;
		VAR early: BOOLEAN; got: INTEGER;
	BEGIN
		Aged({}, early, got);
		UnitAssert.True(~early & (got = 0), "устаревший первый полёт: ранние данные отвергнуты")
	END TestStaleAgeRejected;

	PROCEDURE TestMutNoAge*;
		VAR early: BOOLEAN; got: INTEGER; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Aged({CryptoTLS.mutNoAge}, early, got);
		UnitAssert.True(~early & (got = 0), "устаревший первый полёт: ранние данные отвергнуты");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «возраст не сверяется» ловится")
	END TestMutNoAge;

	(* --- тикеты без хранения (ADR 0140) ---------------------------------------------------------------- *)

	PROCEDURE Key (OUT k: ARRAY OF SHORTCHAR; seed: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 31 DO k[i] := SHORT(CHR((i * 13 + seed) MOD 256)) END
	END Key;

	PROCEDURE TestStatelessResumption*;
		(* сервер забыл всё, что хранил: возобновление по тикету без хранения идёт, тикет длиннее идентификатора кольца *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; i: INTEGER;
	BEGIN
		stateless := TRUE; Fresh(TRUE, 0, sctx, cctx); stateless := FALSE;
		Full(sctx, cctx, s, c);
		UnitAssert.True(s.Established() & c.Established() & ~s.Resumed(), "полное рукопожатие");
		FOR i := 1 TO 3 DO
			sctx.ForgetTickets;
			Full(sctx, cctx, s, c);
			UnitAssert.True(s.Established() & c.Established() & s.Resumed() & c.Resumed(), "возобновлено без состояния на сервере");
			UnitAssert.True(Talk(c, s, i) & Talk(s, c, i + 1), "обмен после возобновления")
		END;
		UnitAssert.EqualInt(4, sctx.TicketsIssued(), "по тикету на соединение")
	END TestStatelessResumption;

	PROCEDURE TestStatelessHighIssued*;
		(* младшее слово времени выдачи >= 2^31: разбор тикета не должен давать отрицательное число (r4 в INTEGER) *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; skew: LONGINT;
	BEGIN
		stateless := TRUE; Fresh(TRUE, 0, sctx, cctx); stateless := FALSE;
		skew := 3 * 1073741824 - Kernel.Time() MOD 4294967296;
		CryptoTLS.clockSkew := skew;
		Full(sctx, cctx, s, c);
		UnitAssert.True(s.Established() & c.Established() & ~s.Resumed(), "полное рукопожатие");
		sctx.ForgetTickets;
		Full(sctx, cctx, s, c);
		CryptoTLS.clockSkew := 0;
		UnitAssert.True(s.Established() & c.Established() & s.Resumed() & c.Resumed(), "возобновлено при старшем бите времени")
	END TestStatelessHighIssued;

	PROCEDURE Shared (same: BOOLEAN): BOOLEAN;
		(* тикет сервера A предъявлен серверу B; same — общий ключ; итог — возобновлено *)
		VAR a, b, cctx, x: CryptoTLS.Context; s, c: CryptoTLSPush.Session; k: ARRAY 32 OF SHORTCHAR;
	BEGIN
		Fresh(TRUE, 0, a, cctx); Fresh(TRUE, 0, b, x);
		Key(k, 1); UnitAssert.True(a.SetTicketKey(k, 32), "ключ A");
		IF ~same THEN Key(k, 2) END;
		UnitAssert.True(b.SetTicketKey(k, 32), "ключ B");
		UnitAssert.True(~a.SetTicketKey(k, 16), "ключ не той длины отвергнут");
		Full(a, cctx, s, c);
		s := CryptoTLSPush.NewServer(b); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие с B");
		RETURN s.Resumed() & c.Resumed()
	END Shared;

	PROCEDURE TestStatelessSharedKey*;
		(* два сервера (процесса) с общим ключом понимают тикеты друг друга; с разными ключами — полное рукопожатие *)
	BEGIN
		UnitAssert.True(Shared(TRUE), "общий ключ: возобновлено на другом сервере");
		UnitAssert.True(~Shared(FALSE), "чужой ключ: полное рукопожатие")
	END TestStatelessSharedKey;

	PROCEDURE Rotated (mut: SET; n: INTEGER; VAR resumed, up: BOOLEAN);
		(* тикет выдан, затем n ротаций ключа, затем предъявлен *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; i: INTEGER;
	BEGIN
		stateless := TRUE; Fresh(TRUE, 0, sctx, cctx); stateless := FALSE;
		Full(sctx, cctx, s, c);
		FOR i := 1 TO n DO sctx.RotateTicketKey END;
		CryptoTLS.mutations := mut;
		Full(sctx, cctx, s, c);
		CryptoTLS.mutations := {};
		up := s.Established() & c.Established(); resumed := s.Resumed() & c.Resumed()
	END Rotated;

	PROCEDURE TestTicketKeyRotation*;
		(* после одной ротации тикет под прежним ключом годен; после двух — ключ забыт, полное рукопожатие *)
		VAR resumed, up: BOOLEAN;
	BEGIN
		Rotated({}, 1, resumed, up);
		UnitAssert.True(up & resumed, "прежний ключ принимается");
		Rotated({}, 2, resumed, up);
		UnitAssert.True(up & ~resumed, "позапрошлый ключ забыт")
	END TestTicketKeyRotation;

	PROCEDURE TestMutNoPrevKey*;
		VAR resumed, up: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Rotated({CryptoTLS.mutNoPrevKey}, 1, resumed, up);
		UnitAssert.True(up & resumed, "прежний ключ принимается");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «прежний ключ не принимается» ловится")
	END TestMutNoPrevKey;

	PROCEDURE AutoRotated (periods: INTEGER; VAR resumed: BOOLEAN);
		(* ротация раз в 60 с; тикет предъявлен через periods * 60 с + 30 с *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session;
	BEGIN
		stateless := TRUE; Fresh(TRUE, 0, sctx, cctx); stateless := FALSE;
		sctx.SetTicketKeyRotation(60); sctx.SetTicketLifetime(7 * 24 * 3600);
		Full(sctx, cctx, s, c);
		CryptoTLS.clockSkew := periods * 60000 + 30000;
		Full(sctx, cctx, s, c);
		CryptoTLS.clockSkew := 0;
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено");
		resumed := s.Resumed()
	END AutoRotated;

	PROCEDURE TestTicketKeyAutoRotation*;
		(* сам по сроку: через полтора периода тикет ещё годен (прежний ключ), через два с половиной — нет *)
		VAR resumed: BOOLEAN;
	BEGIN
		AutoRotated(1, resumed); UnitAssert.True(resumed, "через полтора периода — прежний ключ");
		AutoRotated(2, resumed); UnitAssert.True(~resumed, "через два с половиной — оба ключа сменились")
	END TestTicketKeyAutoRotation;

	PROCEDURE TestStatelessTampered*;
		(* клиент испортил байт состояния в тикете: тег AEAD не сходится, сервер тикет не узнаёт — полное рукопожатие *)
		VAR resumed, up: BOOLEAN;
	BEGIN
		Rotated({CryptoTLS.mutClientBadTicket}, 0, resumed, up);
		UnitAssert.True(up & ~resumed, "подделанный тикет — полное рукопожатие")
	END TestStatelessTampered;

	PROCEDURE TestMutTicketNoAuth*;
		VAR resumed, up: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Rotated({CryptoTLS.mutClientBadTicket, CryptoTLS.mutTicketNoAuth}, 0, resumed, up);
		UnitAssert.True(up & ~resumed, "подделанный тикет — полное рукопожатие");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «тег тикета не проверяется» ловится")
	END TestMutTicketNoAuth;

	PROCEDURE TestStatelessExpired*;
		(* срок записан в тикете: просроченный отвергает сервер без хранения *)
		VAR resumed, up: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		stateless := TRUE;
		Expired({CryptoTLS.mutClientNoExpiry}, resumed, up);
		UnitAssert.True(up & ~resumed, "просроченный тикет без хранения отвергнут");
		UnitAssert.Save(st); UnitAssert.Reset;
		Expired({CryptoTLS.mutClientNoExpiry, CryptoTLS.mutNoExpiry}, resumed, up);
		UnitAssert.True(up & ~resumed, "просроченный тикет без хранения отвергнут");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		stateless := FALSE;
		UnitAssert.True(red, "порча «срок не проверяется» ловится и без хранения")
	END TestStatelessExpired;

	PROCEDURE TestStatelessEarly*;
		(* ранние данные по тикету без хранения *)
		VAR s, c: CryptoTLSPush.Session; got, dups: INTEGER; inEarly, same: BOOLEAN;
	BEGIN
		stateless := TRUE;
		Early({}, 16384, 100, s, c, got, dups, inEarly, same);
		stateless := FALSE;
		UnitAssert.True(s.Resumed() & s.EarlyAccepted() & c.EarlyAccepted(), "ранние данные приняты");
		UnitAssert.True((got = 100) & inEarly & same & (dups = 0), "доставлены один раз")
	END TestStatelessEarly;

	PROCEDURE TestStatelessReplayRejected*;
		(* переигранный первый полёт: отпечаток ClientHello уже в реестре — ранние данные не доставляются *)
		VAR second, deliver: BOOLEAN;
	BEGIN
		stateless := TRUE; Replay({}, second, deliver); stateless := FALSE;
		UnitAssert.True(~second & ~deliver, "повтор не принят и не доставлен")
	END TestStatelessReplayRejected;

	PROCEDURE TestMutNoStrike*;
		VAR second, deliver: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		stateless := TRUE; Replay({CryptoTLS.mutNoStrike}, second, deliver); stateless := FALSE;
		UnitAssert.True(~second & ~deliver, "повтор не принят и не доставлен");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «реестр повторов выключен» ловится")
	END TestMutNoStrike;

	PROCEDURE TestStatelessStaleAge*;
		(* окно возраста работает и без хранения: время выдачи — из тикета *)
		VAR early: BOOLEAN; got: INTEGER;
	BEGIN
		stateless := TRUE; Aged({}, early, got); stateless := FALSE;
		UnitAssert.True(~early & (got = 0), "устаревший первый полёт отвергнут")
	END TestStatelessStaleAge;


	(* --- своё хранилище тикетов (ADR 0165): подставная реализация, общая для двух серверов ------------------------ *)

	PROCEDURE (s: Shelf) SealKey (OUT k: CryptoTLS.TicketKey): BOOLEAN;
	BEGIN
		INC(s.seals); k := s.key; RETURN TRUE
	END SealKey;

	PROCEDURE (s: Shelf) OpenKey (IN name: ARRAY OF SHORTCHAR; OUT k: CryptoTLS.TicketKey): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		INC(s.opens);
		i := 0; WHILE (i < CryptoTLS.TkNameLen) & (name[i] = s.key.name[i]) DO INC(i) END;
		k := s.key;
		RETURN i = CryptoTLS.TkNameLen
	END OpenKey;

	PROCEDURE (s: Shelf) Fresh (IN fp: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, j: INTEGER;
	BEGIN
		FOR j := 0 TO s.n - 1 DO
			i := 0; WHILE (i < 16) & (s.fps[j, i] = fp[i]) DO INC(i) END;
			IF i = 16 THEN RETURN FALSE END
		END;
		IF s.n = LEN(s.fps) THEN RETURN FALSE END;
		FOR i := 0 TO 15 DO s.fps[s.n, i] := fp[i] END;
		INC(s.n);
		RETURN TRUE
	END Fresh;

	PROCEDURE NewShelf (seed: INTEGER): Shelf;
		VAR s: Shelf; k: ARRAY 32 OF SHORTCHAR;
	BEGIN
		NEW(s); Key(k, seed); CryptoTLS.DeriveTicketKey(k, s.key); s.n := 0; s.seals := 0; s.opens := 0;
		RETURN s
	END NewShelf;

	PROCEDURE Shelved (mut: SET; shared: BOOLEAN; OUT shelf: Shelf; OUT resumed, first, second, deliver: BOOLEAN);
		(* серверы A и B со своим хранилищем (shared — одним на двоих): тикет A предъявлен B; первый полёт с ранними данными
		   принят A и переигран на B *)
		VAR a, b, cctx, x: CryptoTLS.Context; s, c, s2, c2, s3: CryptoTLSPush.Session; msg, fl, dst: ARRAY big OF BYTE;
			n, got: INTEGER; ok: BOOLEAN;
	BEGIN
		Fresh(TRUE, 16384, a, cctx); Fresh(TRUE, 16384, b, x);
		shelf := NewShelf(3); a.SetTicketStore(shelf);
		IF shared THEN b.SetTicketStore(shelf) ELSE b.SetTicketStore(NewShelf(3)) END;
		Full(a, cctx, s, c);
		s := CryptoTLSPush.NewServer(b); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		resumed := s.Established() & c.Established() & s.Resumed() & c.Resumed();
		CryptoTLS.mutations := mut;
		Msg(msg, 80, 7);
		c2 := CryptoTLSPush.NewClientEarly(cctx, "localhost", msg, 0, 80);
		c2.Output(fl, 0, big, n);	(* копия первого полёта *)
		s2 := CryptoTLSPush.NewServer(a);
		ok := Pump(c2, s2);
		Settle(s2, c2);
		first := s2.EarlyAccepted();
		s3 := CryptoTLSPush.NewServer(b);
		s3.Feed(fl, 0, n); s3.Step;
		second := s3.EarlyAccepted();
		s3.ReadPlain(dst, 0, big, got); deliver := got > 0;
		CryptoTLS.mutations := {}
	END Shelved;

	PROCEDURE TestTicketStoreShared*;
		(* общее хранилище: тикет A годен B, переигранный на B полёт отвергнут; хранилище вызывалось *)
		VAR shelf: Shelf; resumed, first, second, deliver: BOOLEAN;
	BEGIN
		Shelved({}, TRUE, shelf, resumed, first, second, deliver);
		UnitAssert.True(resumed, "тикет сервера A возобновил сеанс на B");
		UnitAssert.True(first, "ранние данные на A приняты");
		UnitAssert.True(~second & ~deliver, "повтор на B не принят и не доставлен");
		UnitAssert.True((shelf.seals > 0) & (shelf.opens > 0) & (shelf.n = 1), "ключи и реестр — из хранилища")
	END TestTicketStoreShared;

	PROCEDURE TestTicketStoreSeparate*;
		(* у B своё хранилище с тем же ключом: тикет годен, но повтор B не видит — реестр живёт в хранилище *)
		VAR shelf: Shelf; resumed, first, second, deliver: BOOLEAN;
	BEGIN
		Shelved({}, FALSE, shelf, resumed, first, second, deliver);
		UnitAssert.True(resumed & first, "тикет годен, ранние данные на A приняты");
		UnitAssert.True(second, "без общего реестра повтор на B принят")
	END TestTicketStoreSeparate;

	PROCEDURE TestMutNoStrikeStore*;
		VAR shelf: Shelf; resumed, first, second, deliver: BOOLEAN; st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		Shelved({CryptoTLS.mutNoStrike}, TRUE, shelf, resumed, first, second, deliver);
		UnitAssert.True(~second & ~deliver, "повтор на B не принят и не доставлен");
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «реестр повторов выключен» ловится и для своего хранилища")
	END TestMutNoStrikeStore;

BEGIN
	cert[0] := 0X; key[0] := 0X; stateless := FALSE
END Crypto_devTlsResume.
