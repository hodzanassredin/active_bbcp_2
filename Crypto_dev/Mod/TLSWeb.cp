MODULE Crypto_devTLSWeb;
(** Проверка ALPN, SNI (виртуальные хосты) и срока рукопожатия нашего TLS против openssl и curl.

	Serve: HTTPS-сервер. Внешние переменные: CRYPTO_TLS_ADDR, CRYPTO_TLS_CERT, CRYPTO_TLS_KEY (хост по
	умолчанию), CRYPTO_TLS_CERT2, CRYPTO_TLS_KEY2, CRYPTO_TLS_NAME2 (второй виртуальный хост),
	CRYPTO_TLS_ALPN ("h2,http/1.1"), CRYPTO_TLS_HS_MS (срок рукопожатия), CRYPTO_TLS_N (сколько
	соединений обслужить, включая сорвавшиеся), CRYPTO_TLS_SECS (общий срок работы). На каждый успешный
	запрос отвечает HTTP/1.1 200 с телом "alpn=<протокол> sni=<имя из SNI>"; по завершении печатает
	"served ok=<n> failed=<m>".
	Client: наш клиент, CRYPTO_TLS_ADDR (host:port), CRYPTO_TLS_CA, CRYPTO_TLS_NAME, CRYPTO_TLS_ALPN;
	печатает "client alpn=<протокол>". Запуск: tools/test-crypto-tls-web.sh.

	OCSP-степлинг (tools/test-tls-ocsp.sh, ADR 0131): Serve с CRYPTO_TLS_OCSP=<файл DER> вкладывает ответ клиенту, просившему
	status_request; Client с CRYPTO_TLS_OCSP=0|1|2 — режим SetOcsp. Serve с CRYPTO_TLS_OCSP_AIA=1 (2 — nonce строго) сам берёт
	ответ у ответчика из AIA своего сертификата (CryptoOcspFetch.Refresh, ADR 0146); с CRYPTO_TLS_OCSP_AUTO=<промилле> —
	автообновление (CryptoOcspFetch.Start, доля share, ADR 0174): цикл приёма шагает Services, в конце Stop, в журнал —
	«ocsp auto refreshes=». Serve (ADR 0192): CRYPTO_TLS_OCSP_CA=<файл DER> — ответ о первом центре цепочки (уходит в TLS 1.3),
	CRYPTO_TLS_OCSP_GET=1 — запрос к ответчику GET, CRYPTO_TLS_OCSP_TLSCA=<PEM> — корни https-ответчика. Client с CRYPTO_TLS_OCSP_AIA=<мс> сам
	спрашивает ответчика из AIA листа сервера (Context.SetOcspAia, ADR 0169) и печатает итог «aia=» (-2 — запроса не было).

	Возобновление и ранние данные TLS 1.3 (tools/test-crypto-tls-resume.sh): Serve с CRYPTO_TLS_TICKETS=1 выдаёт тикеты,
	CRYPTO_TLS_EARLY=<байт> принимает ранние данные; в ответе добавляются "resumed=" и "early=". Client с CRYPTO_TLS_REPEAT=<n>
	делает n соединений на одном контексте (тикеты клиента копятся в нём), CRYPTO_TLS_REQ — запрос, который клиент отдаёт как
	ранние данные; на каждое соединение печатает "client n=<i> resumed=yes|no early=yes|no resp=<первая строка ответа>".
	Тикеты без хранения (ADR 0140): CRYPTO_TLS_STATELESS=1 — случайный ключ процесса, CRYPTO_TLS_TICKETKEY=<64 шестнадцатеричные
	цифры> — общий ключ (тикет одного процесса годен другому). *)

	IMPORT Dialog, CryptoTLS, TCP := CryptoAosTCP, Services, StdLog, Fetch := CryptoOcspFetch, Dates := CryptoAosDates;

	PROCEDURE GetPar (IN name: ARRAY OF CHAR; VAR value: ARRAY OF CHAR);
		VAR res: INTEGER;
	BEGIN
		value[0] := 0X;
		Dialog.GetPar(name, value, res);
		IF res # 0 THEN value[0] := 0X END
	END GetPar;

	PROCEDURE Num (IN s: ARRAY OF CHAR; def: LONGINT): LONGINT;
		VAR i: INTEGER; v: LONGINT;
	BEGIN
		IF s[0] = 0X THEN RETURN def END;
		v := 0; i := 0;
		WHILE (i < LEN(s)) & (s[i] >= "0") & (s[i] <= "9") DO v := v * 10 + (ORD(s[i]) - 48); INC(i) END;
		RETURN v
	END Num;

	PROCEDURE HexKey (IN s: ARRAY OF CHAR; OUT k: ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, v, d: INTEGER; ch: CHAR;
	BEGIN
		FOR i := 0 TO 63 DO
			ch := s[i];
			IF (ch >= "0") & (ch <= "9") THEN d := ORD(ch) - 48
			ELSIF (ch >= "a") & (ch <= "f") THEN d := ORD(ch) - 87
			ELSIF (ch >= "A") & (ch <= "F") THEN d := ORD(ch) - 55
			ELSE RETURN FALSE
			END;
			IF ODD(i) THEN k[i DIV 2] := SHORT(CHR(v * 16 + d)) ELSE v := d END
		END;
		RETURN TRUE
	END HexKey;

	PROCEDURE ToS (IN s: ARRAY OF CHAR; OUT d: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < LEN(s)) & (i < LEN(d) - 1) & (s[i] # 0X) DO d[i] := SHORT(s[i]); INC(i) END;
		d[i] := 0X
	END ToS;

	PROCEDURE Put (VAR b: ARRAY OF SHORTCHAR; VAR n: INTEGER; IN s: ARRAY OF SHORTCHAR);
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < LEN(s)) & (s[i] # 0X) DO b[n] := s[i]; INC(n); INC(i) END
	END Put;

	PROCEDURE PutExp (tls: CryptoTLS.Connection; VAR b: ARRAY OF SHORTCHAR; VAR n: INTEGER);
		(* " exp=" и 32 байта экспортёра (TLS 1.3 или 1.2) по метке EXPORTER-bb без контекста (как openssl -keymatexport),
		   шестнадцатерично *)
		VAR k: ARRAY 32 OF SHORTCHAR; hex: ARRAY 17 OF SHORTCHAR; i: INTEGER;
	BEGIN
		hex := "0123456789ABCDEF"; Put(b, n, " exp=");
		IF tls.ExportKeyingMaterial("EXPORTER-bb", 11, "", -1, k, 32) THEN
			FOR i := 0 TO 31 DO b[n] := hex[ORD(k[i]) DIV 16]; b[n + 1] := hex[ORD(k[i]) MOD 16]; INC(n, 2) END
		ELSE Put(b, n, "none")
		END
	END PutExp;

	PROCEDURE LoadHost (ctx: CryptoTLS.Context; IN cert, key: ARRAY OF CHAR; alpn: ARRAY OF SHORTCHAR);
		VAR ok: BOOLEAN;
	BEGIN
		ok := ctx.LoadCertificateFile(cert);
		IF ~ctx.LoadPrivateKeyFile(key) THEN
			IF ~ctx.LoadEcPrivateKeyFile(key) THEN ok := ctx.LoadMlDsaPrivateKeyFile(key) END
		END;
		IF alpn[0] # 0X THEN ctx.SetAlpn(alpn) END
	END LoadHost;

	PROCEDURE Wait (ms: LONGINT);
		VAR t: LONGINT;
	BEGIN
		t := Services.Ticks();
		WHILE Services.Ticks() - t < ms DO END
	END Wait;

	PROCEDURE Serve*;
		VAR addr, cert, key, cert2, key2, name2, alpnW, hs, nW, secsW, cnsaW, tkW, earlyW, ocspW, slW, tkeyW, aiaW, autoW, ocaW, getW, tlscaW: ARRAY 256 OF CHAR;
			tkey: ARRAY 32 OF SHORTCHAR; r: INTEGER; next: Dates.DateTime; hasNext: BOOLEAN;
			alpn, nm2, a, sni, body, resp: ARRAY 512 OF SHORTCHAR;
			ctx, ctx2: CryptoTLS.Context;
			srv, tls: CryptoTLS.Connection;
			cl: TCP.Connection;
			buf: ARRAY 2048 OF SHORTCHAR;
			res, got, read, written, ok, failed, n, i, bl: INTEGER;
			deadline: LONGINT; done: BOOLEAN; st: Fetch.Stapler;
	BEGIN
		GetPar("CRYPTO_TLS_ADDR", addr); GetPar("CRYPTO_TLS_CERT", cert); GetPar("CRYPTO_TLS_KEY", key);
		GetPar("CRYPTO_TLS_CERT2", cert2); GetPar("CRYPTO_TLS_KEY2", key2); GetPar("CRYPTO_TLS_NAME2", name2);
		GetPar("CRYPTO_TLS_ALPN", alpnW); GetPar("CRYPTO_TLS_HS_MS", hs); GetPar("CRYPTO_TLS_N", nW);
		GetPar("CRYPTO_TLS_SECS", secsW);
		ToS(alpnW, alpn); ToS(name2, nm2);
		ctx := CryptoTLS.NewContext();
		GetPar("CRYPTO_TLS_CNSA", cnsaW);
		IF cnsaW[0] # 0X THEN ctx.SetCnsa(TRUE) END;
		GetPar("CRYPTO_TLS_TICKETS", tkW); ctx.SetTickets(tkW[0] # 0X);
		GetPar("CRYPTO_TLS_EARLY", earlyW); ctx.SetEarlyData(Num(earlyW, 0));
		GetPar("CRYPTO_TLS_STATELESS", slW); IF slW[0] # 0X THEN ctx.SetStatelessTickets(TRUE) END;
		GetPar("CRYPTO_TLS_TICKETKEY", tkeyW);
		IF tkeyW[0] # 0X THEN
			IF HexKey(tkeyW, tkey) & ctx.SetTicketKey(tkey, 32) THEN StdLog.String("ticket key set") ELSE StdLog.String("ticket key REJECTED") END;
			StdLog.Ln
		END;
		LoadHost(ctx, cert, key, alpn);
		GetPar("CRYPTO_TLS_OCSP", ocspW);
		IF ocspW[0] # 0X THEN
			IF ctx.LoadOcspFile(ocspW) THEN StdLog.String("ocsp loaded") ELSE StdLog.String("ocsp REJECTED") END;
			StdLog.Ln
		END;
		GetPar("CRYPTO_TLS_OCSP_CA", ocaW);
		IF ocaW[0] # 0X THEN
			IF ctx.LoadOcspFileAt(1, ocaW) THEN StdLog.String("ocsp ca loaded") ELSE StdLog.String("ocsp ca REJECTED") END;
			StdLog.Ln
		END;
		GetPar("CRYPTO_TLS_OCSP_GET", getW); IF getW[0] # 0X THEN Fetch.method := Fetch.methodGet END;
		GetPar("CRYPTO_TLS_OCSP_TLSCA", tlscaW);
		IF tlscaW[0] # 0X THEN
			Fetch.tlsCtx := CryptoTLS.NewContext();
			IF ~Fetch.tlsCtx.AddTrustedFile(tlscaW) THEN StdLog.String("ocsp tlsca REJECTED"); StdLog.Ln END
		END;
		GetPar("CRYPTO_TLS_OCSP_AIA", aiaW);
		GetPar("CRYPTO_TLS_OCSP_AUTO", autoW); st := NIL;
		IF autoW[0] # 0X THEN
			st := Fetch.New(ctx, NIL, aiaW[0] = "2", 5000);
			st.share := SHORT(Num(autoW, 500)); st.retryMin := 1; st.retryMax := 4;
			st.Start;
			IF st.lastRes = Fetch.ok THEN StdLog.String("ocsp auto ok") ELSE StdLog.String("ocsp auto FAILED res="); StdLog.Int(st.lastRes) END;
			StdLog.Ln
		ELSIF aiaW[0] # 0X THEN
			r := Fetch.Refresh(ctx, NIL, aiaW[0] = "2", 5000, next, hasNext);
			IF r = Fetch.ok THEN StdLog.String("ocsp aia ok") ELSE StdLog.String("ocsp aia FAILED res="); StdLog.Int(r) END;
			StdLog.Ln
		END;
		IF hs[0] # 0X THEN ctx.SetHandshakeTimeout(Num(hs, 10000)) END;
		IF cert2[0] # 0X THEN
			ctx2 := CryptoTLS.NewContext();
			LoadHost(ctx2, cert2, key2, alpn);
			IF ~ctx.AddServerName(nm2, ctx2) THEN StdLog.String("AddServerName failed"); StdLog.Ln END
		END;
		srv := CryptoTLS.GetConnection();
		srv.SetContext(ctx);
		srv.Open(addr, "", res);
		IF res # TCP.Ok THEN StdLog.String("listen failed"); StdLog.Ln; RETURN END;
		StdLog.String("ready"); StdLog.Ln;
		n := SHORT(Num(nW, 1)); ok := 0; failed := 0;
		deadline := Services.Ticks() + Num(secsW, 30) * 1000;
		WHILE (ok + failed < n) & (Services.Ticks() < deadline) DO
			cl := NIL; res := -1;
			srv.Accept(cl, res);
			IF res = TCP.Ok THEN
				WITH cl: CryptoTLS.Connection DO tls := cl END;
				tls.NegotiatedAlpn(a); tls.ClientServerName(sni);
				got := 0; done := FALSE;
				WHILE ~done & (got < LEN(buf) - 1) DO
					read := 0;
					tls.Receive(buf, got, LEN(buf) - 1 - got, 1, read, res);
					IF read = 0 THEN done := TRUE ELSE
						INC(got, read);
						IF got >= 4 THEN
							FOR i := 3 TO got - 1 DO
								IF (buf[i] = 0AX) & (buf[i - 1] = 0DX) & (buf[i - 2] = 0AX) & (buf[i - 3] = 0DX) THEN done := TRUE END
							END
						END
					END
				END;
				bl := 0; Put(body, bl, "alpn="); Put(body, bl, a); Put(body, bl, " sni="); Put(body, bl, sni);
				IF tls.Resumed() THEN Put(body, bl, " resumed=yes") ELSE Put(body, bl, " resumed=no") END;
				IF tls.EarlyDataAccepted() THEN Put(body, bl, " early=yes") ELSE Put(body, bl, " early=no") END;
				PutExp(tls, body, bl);
				body[bl] := 0X;
				i := 0; Put(resp, i, "HTTP/1.1 200 OK"); resp[i] := 0DX; resp[i + 1] := 0AX; INC(i, 2);
				Put(resp, i, "Content-Type: text/plain"); resp[i] := 0DX; resp[i + 1] := 0AX; INC(i, 2);
				Put(resp, i, "Connection: close"); resp[i] := 0DX; resp[i + 1] := 0AX; INC(i, 2);
				Put(resp, i, "Content-Length: "); resp[i] := SHORT(CHR(48 + bl DIV 100)); resp[i + 1] := SHORT(CHR(48 + (bl DIV 10) MOD 10)); resp[i + 2] := SHORT(CHR(48 + bl MOD 10)); INC(i, 3);
				resp[i] := 0DX; resp[i + 1] := 0AX; resp[i + 2] := 0DX; resp[i + 3] := 0AX; INC(i, 4);
				Put(resp, i, body);
				tls.Send(resp, 0, i, TRUE, written);
				tls.Close;
				INC(ok)
			ELSIF res = -2 THEN INC(failed)
			ELSE
				IF st # NIL THEN Services.actionHook.Step END;
				Wait(10)
			END
		END;
		IF st # NIL THEN
			st.Stop;
			StdLog.String("ocsp auto refreshes="); StdLog.Int(st.refreshes); StdLog.String(" fails="); StdLog.Int(st.fails); StdLog.Ln
		END;
		srv.Close;
		StdLog.String("served ok="); StdLog.Int(ok); StdLog.String(" failed="); StdLog.Int(failed); StdLog.Ln
	END Serve;

	PROCEDURE Repeat;
		(* n соединений на одном контексте: второе и далее возобновляются по тикету первого *)
		VAR addr, ca, name, nW, reqW: ARRAY 256 OF CHAR; nm, req, plain: ARRAY 512 OF SHORTCHAR; buf: ARRAY 1024 OF SHORTCHAR;
			ctx: CryptoTLS.Context; con: CryptoTLS.Connection; res, i, n, got, k, rl: INTEGER; ok: BOOLEAN;
	BEGIN
		GetPar("CRYPTO_TLS_ADDR", addr); GetPar("CRYPTO_TLS_CA", ca); GetPar("CRYPTO_TLS_NAME", name);
		GetPar("CRYPTO_TLS_REPEAT", nW); GetPar("CRYPTO_TLS_REQ", reqW);
		ToS(name, nm); ToS(reqW, req);
		rl := 0; WHILE req[rl] # 0X DO INC(rl) END;
		FOR k := 0 TO rl - 2 DO	(* «||» в параметре — CRLF запроса *)
			IF (req[k] = "|") & (req[k + 1] = "|") THEN req[k] := 0DX; req[k + 1] := 0AX END
		END;
		plain := "GET / HTTP/1.0"; plain[14] := 0DX; plain[15] := 0AX; plain[16] := 0DX; plain[17] := 0AX; plain[18] := 0X;
		n := SHORT(Num(nW, 1));
		ctx := CryptoTLS.NewContext();
		ok := ctx.AddTrustedFile(ca);
		FOR i := 1 TO n DO
			con := CryptoTLS.GetConnection();
			con.SetContext(ctx);
			IF nm[0] # 0X THEN con.SetServerName(nm) END;
			IF rl > 0 THEN con.SetEarlyData(req, rl) END;
			con.Open("0.0.0.0:0", addr, res);
			IF (res = TCP.Ok) & (con.State() = TCP.Established) THEN
				StdLog.String("client n="); StdLog.Int(i);
				IF con.Resumed() THEN StdLog.String(" resumed=yes") ELSE StdLog.String(" resumed=no") END;
				IF con.EarlyDataAccepted() THEN StdLog.String(" early=yes") ELSE StdLog.String(" early=no") END;
				IF rl = 0 THEN con.Send(plain, 0, 18, TRUE, res) END;	(* без ранних данных: запрос обычным путём *)
				got := 0;	(* ответ читается — вместе с ним до клиента доходят тикеты сервера *)
				con.Receive(buf, 0, LEN(buf) - 1, 1, got, res);
				k := 0; WHILE (k < got) & (buf[k] # 0DX) DO INC(k) END;
				buf[k] := 0X;
				StdLog.String(" resp="); StdLog.String(LONG(buf));
				StdLog.Ln
			ELSE
				StdLog.String("client FAILED n="); StdLog.Int(i); StdLog.String(" res="); StdLog.Int(res); StdLog.Ln
			END;
			con.Close
		END
	END Repeat;

	PROCEDURE Client*;
		VAR addr, ca, name, alpnW, cnsaW, ccert, ckey, repW, ocspW, aiaW: ARRAY 256 OF CHAR; alpn, nm, a, ex: ARRAY 256 OF SHORTCHAR;
			ctx: CryptoTLS.Context; con: CryptoTLS.Connection; res, bl: INTEGER; ok: BOOLEAN;
	BEGIN
		GetPar("CRYPTO_TLS_REPEAT", repW);
		IF repW[0] # 0X THEN Repeat; RETURN END;
		GetPar("CRYPTO_TLS_ADDR", addr); GetPar("CRYPTO_TLS_CA", ca); GetPar("CRYPTO_TLS_NAME", name);
		GetPar("CRYPTO_TLS_ALPN", alpnW);
		ToS(alpnW, alpn); ToS(name, nm);
		ctx := CryptoTLS.NewContext();
		GetPar("CRYPTO_TLS_CNSA", cnsaW);
		IF cnsaW[0] # 0X THEN ctx.SetCnsa(TRUE) END;
		GetPar("CRYPTO_TLS_CCERT", ccert); GetPar("CRYPTO_TLS_CKEY", ckey);
		IF ccert[0] # 0X THEN
			ok := ctx.LoadClientCertificateFile(ccert);
			ok := ctx.LoadClientMlDsaPrivateKeyFile(ckey)
		END;
		ok := ctx.AddTrustedFile(ca);
		GetPar("CRYPTO_TLS_OCSP", ocspW);
		IF ocspW[0] # 0X THEN ctx.SetOcsp(SHORT(Num(ocspW, 0))) END;
		GetPar("CRYPTO_TLS_OCSP_AIA", aiaW);
		CryptoTLS.LastOcspAia := -2;
		IF (aiaW[0] # 0X) & ~ctx.SetOcspAia(SHORT(Num(aiaW, 0))) THEN StdLog.String("client aia NOT SET"); StdLog.Ln END;
		IF alpn[0] # 0X THEN ctx.SetAlpn(alpn) END;
		con := CryptoTLS.GetConnection();
		con.SetContext(ctx);
		IF nm[0] # 0X THEN con.SetServerName(nm) END;
		con.Open("0.0.0.0:0", addr, res);
		IF (res = TCP.Ok) & (con.State() = TCP.Established) THEN
			con.NegotiatedAlpn(a);
			StdLog.String("client alpn="); StdLog.String(LONG(a));
			StdLog.String(" group="); StdLog.Int(con.NegotiatedGroup());
			StdLog.String(" suite="); StdLog.Int(con.NegotiatedSuite());
			StdLog.String(" scheme="); StdLog.Int(con.NegotiatedScheme());
			IF con.NegotiatedCnsa() THEN StdLog.String(" cnsa=yes") ELSE StdLog.String(" cnsa=no") END;
			StdLog.String(" aia="); StdLog.Int(CryptoTLS.LastOcspAia);
			bl := 0; PutExp(con, ex, bl); ex[bl] := 0X; StdLog.String(LONG(ex));
			StdLog.Ln
		ELSE
			StdLog.String("client FAILED res="); StdLog.Int(res); StdLog.String(" cert="); StdLog.Int(CryptoTLS.LastCertError);
			StdLog.String(" aia="); StdLog.Int(CryptoTLS.LastOcspAia); StdLog.Ln
		END;
		con.Close
	END Client;

END Crypto_devTLSWeb.
