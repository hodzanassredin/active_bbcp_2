MODULE Web_devTlsTickets;
(** Настройка тикетов TLS 1.3 без хранения через WebServer (ADR 0140, 0165; пункт 23 очереди): Server.SetTicketKeys и
	RotateTicketKey доходят до контекста TLS обёртки WebTls, WebTls.Wrapper.SetTicketStore ставит своё хранилище.
	Рукопожатия — CryptoTLSPush в памяти на контексте обёртки (тот же, что у принятых соединений). *)

	IMPORT CryptoTLS, CryptoTLSPush, WebServer, WebTls, UnitAssert;

	TYPE
		Shelf = POINTER TO RECORD (CryptoTLS.TicketStore)	(* один ключ, реестр всегда «впервые»; считает вызовы *)
			key: CryptoTLS.TicketKey;
			seals, opens: INTEGER
		END;

	VAR cert, key: ARRAY 2048 OF SHORTCHAR;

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
	BEGIN
		RETURN TRUE
	END Fresh;

	PROCEDURE Contexts (OUT sctx, cctx: CryptoTLS.Context);
		(* сервер без настройки тикетов: тикетов не выдаёт, пока их не включит WebServer *)
		VAR ok: BOOLEAN;
	BEGIN
		Pems;
		CryptoTLS.mutations := {}; CryptoTLS.clockSkew := 0;
		sctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(cert), "сертификат сервера");
		IF ~sctx.LoadPrivateKeyPem(key) THEN ok := sctx.LoadEcPrivateKeyPem(key) END;
		sctx.SetTicketLifetime(7 * 24 * 3600);
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(cert), "корень клиента")
	END Contexts;

	PROCEDURE Full (sctx, cctx: CryptoTLS.Context; OUT resumed: BOOLEAN);
		VAR s, c: CryptoTLSPush.Session;
	BEGIN
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		UnitAssert.True(s.Established() & c.Established(), "рукопожатие завершено");
		resumed := s.Resumed() & c.Resumed()
	END Full;

	PROCEDURE Server (before: BOOLEAN; rot: LONGINT; OUT srv: WebServer.Server; OUT w: WebTls.Wrapper;
			OUT sctx, cctx: CryptoTLS.Context);
		(* before — SetTicketKeys до SetWrap, иначе после *)
	BEGIN
		Contexts(sctx, cctx);
		srv := WebServer.NewServer(); w := WebTls.NewWrapper(sctx);
		IF before THEN srv.SetTicketKeys(TRUE, rot); srv.SetWrap(w)
		ELSE srv.SetWrap(w); srv.SetTicketKeys(TRUE, rot)
		END
	END Server;

	PROCEDURE Resumes (before: BOOLEAN): BOOLEAN;
		VAR srv: WebServer.Server; w: WebTls.Wrapper; sctx, cctx: CryptoTLS.Context; r: BOOLEAN;
	BEGIN
		Server(before, 0, srv, w, sctx, cctx);
		Full(sctx, cctx, r);
		UnitAssert.True(sctx.TicketsIssued() > 0, "тикет выдан");
		sctx.ForgetTickets;	(* кольцо пусто: возобновить может только тикет без хранения *)
		Full(sctx, cctx, r);
		RETURN r
	END Resumes;

	PROCEDURE TestSettingReachesContext*;
		(* SetTicketKeys до и после SetWrap: выдача и тикеты без хранения включены в контексте обёртки *)
	BEGIN
		UnitAssert.True(Resumes(TRUE), "настройка до SetWrap: возобновлено без хранения");
		UnitAssert.True(Resumes(FALSE), "настройка после SetWrap: возобновлено без хранения")
	END TestSettingReachesContext;

	PROCEDURE AutoRotated (periods: INTEGER): BOOLEAN;
		(* ротация раз в 60 с из настройки сервера; тикет предъявлен через periods * 60 с + 30 с *)
		VAR srv: WebServer.Server; w: WebTls.Wrapper; sctx, cctx: CryptoTLS.Context; r: BOOLEAN;
	BEGIN
		Server(TRUE, 60, srv, w, sctx, cctx);
		Full(sctx, cctx, r);
		CryptoTLS.clockSkew := periods * 60000 + 30000;
		Full(sctx, cctx, r);
		CryptoTLS.clockSkew := 0;
		RETURN r
	END AutoRotated;

	PROCEDURE TestRotationSetting*;
		(* период из настройки: через полтора периода тикет ещё годен (прежний ключ), через два с половиной — нет *)
	BEGIN
		UnitAssert.True(AutoRotated(1), "в окне прежнего ключа — возобновлено");
		UnitAssert.True(~AutoRotated(2), "после окна — полное рукопожатие")
	END TestRotationSetting;

	PROCEDURE Rotated (n: INTEGER): BOOLEAN;
		VAR srv: WebServer.Server; w: WebTls.Wrapper; sctx, cctx: CryptoTLS.Context; r: BOOLEAN; i: INTEGER;
	BEGIN
		Server(FALSE, 0, srv, w, sctx, cctx);
		Full(sctx, cctx, r);
		FOR i := 1 TO n DO srv.RotateTicketKey END;
		Full(sctx, cctx, r);
		RETURN r
	END Rotated;

	PROCEDURE TestManualRotation*;
		(* Server.RotateTicketKey: после одной ротации тикет годен, после двух — ключ забыт *)
	BEGIN
		UnitAssert.True(Rotated(1), "одна ротация: прежний ключ принимается");
		UnitAssert.True(~Rotated(2), "две ротации: полное рукопожатие")
	END TestManualRotation;

	PROCEDURE TestOwnStore*;
		(* своё хранилище через обёртку: ключи берутся из него, тикет годен, выдача включена без SetTicketKeys *)
		VAR srv: WebServer.Server; w: WebTls.Wrapper; sctx, cctx: CryptoTLS.Context; r: BOOLEAN; shelf: Shelf;
			k: ARRAY 32 OF SHORTCHAR; i: INTEGER;
	BEGIN
		Contexts(sctx, cctx);
		srv := WebServer.NewServer(); w := WebTls.NewWrapper(sctx); srv.SetWrap(w);
		NEW(shelf); FOR i := 0 TO 31 DO k[i] := SHORT(CHR(i * 7 + 1)) END;
		CryptoTLS.DeriveTicketKey(k, shelf.key);
		w.SetTicketStore(shelf);
		Full(sctx, cctx, r);
		sctx.ForgetTickets;
		Full(sctx, cctx, r);
		UnitAssert.True(r, "возобновлено по ключу своего хранилища");
		UnitAssert.True((shelf.seals > 0) & (shelf.opens > 0), "ключи взяты из хранилища")
	END TestOwnStore;

	PROCEDURE TestMutNoTicketSettings*;
		VAR st: UnitAssert.State; red: BOOLEAN;
	BEGIN
		UnitAssert.Save(st); UnitAssert.Reset;
		WebServer.mutations := {WebServer.mutNoTicketSettings};
		UnitAssert.True(Resumes(TRUE), "настройка до SetWrap");
		UnitAssert.True(AutoRotated(1), "ротация в окне");
		WebServer.mutations := {};
		red := UnitAssert.Failures() > 0;
		UnitAssert.Restore(st);
		UnitAssert.True(red, "порча «настройка тикетов не доходит» ловится")
	END TestMutNoTicketSettings;

END Web_devTlsTickets.
