MODULE Crypto_devOcspAia;
(** OCSP по AIA, nonce и must-staple (ADR 0146): разбор AIA и tls_feature в CryptoX509, запрос OCSPRequest (сверка с openssl),
	проверка nonce ответа, отказ клиента TLS без ответа у сертификата must-staple, разбор URL и ответа HTTP в CryptoOcspFetch.
	Клиент TLS сам спрашивает ответчика из AIA листа сервера (CryptoTLS.Context.SetOcspAia, ADR 0169): отозванный — отказ,
	ответчик недоступен — соединение идёт, выключено — запроса нет; транспорт подменён (CryptoOcspFetch.post).
	Автообновление степлинга (CryptoOcspFetch.Stapler, ADR 0174): модельные часы (F.clock), шаг Step зовётся прямо.
	Живой запрос к ответчику openssl — tools/test-tls-ocsp.sh. Фикстуры — Crypto_devOcspAiaData, Crypto_devOcspCliData. *)

	IMPORT Kernel, Services, CryptoTLS, CryptoTLSPush, CryptoX509, CryptoBase64, F := CryptoOcspFetch, Dates := CryptoAosDates, UnitAssert, D := Crypto_devOcspAiaData,
		C := Crypto_devOcspCliData;

	VAR der, out: ARRAY 4096 OF SHORTCHAR;
		fake: ARRAY 4096 OF SHORTCHAR; fakeLen, fakeRes, posts: INTEGER;	(* подменный ответчик *)
		modelNow: LONGINT;	(* модельные часы автообновления *)

	PROCEDURE Cert (IN pem: ARRAY OF SHORTCHAR): CryptoX509.Certificate;
		VAR res: INTEGER;
	BEGIN
		RETURN CryptoX509.ReadPemCert(pem, res)
	END Cert;

	PROCEDURE Nonce (OUT n: ARRAY OF SHORTCHAR; first: INTEGER);
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 15 DO n[i] := SHORT(CHR(first + i)) END
	END Nonce;

	PROCEDURE TestAiaAndMustStaple*;
		VAR c: CryptoX509.Certificate;
	BEGIN
		c := Cert(D.StaplePem);
		UnitAssert.True(c # NIL, "лист разобран");
		UnitAssert.True(~c.critUnsupported, "расширения известны");
		UnitAssert.True((c.ocspUrl # NIL) & (c.ocspUrl^ = "http://127.0.0.1:8888/ocsp"), "URL ответчика из AIA");
		UnitAssert.True(c.mustStaple, "must-staple");
		c := Cert(D.PlainPem);
		UnitAssert.True(c.ocspUrl = NIL, "AIA без id-ad-ocsp: URL нет");
		UnitAssert.True(~c.mustStaple, "без tls_feature");
		UnitAssert.True(Cert(D.CaPem).ocspUrl = NIL, "корень без AIA")
	END TestAiaAndMustStaple;

	PROCEDURE TestRequestLikeOpenssl*;
	(* без nonce — байт в байт как openssl ocsp -no_nonce -reqout *)
		VAR n, len, i: INTEGER; same: BOOLEAN; e: ARRAY 1 OF SHORTCHAR;
	BEGIN
		n := CryptoBase64.Decode(D.Req, der);
		UnitAssert.True(CryptoX509.MakeOcspRequest(Cert(D.StaplePem), Cert(D.CaPem), e, 0, out, len), "запрос собран");
		UnitAssert.EqualInt(n, len, "длина как у openssl");
		same := TRUE; FOR i := 0 TO n - 1 DO same := same & (der[i] = out[i]) END;
		UnitAssert.True(same, "байты как у openssl")
	END TestRequestLikeOpenssl;

	PROCEDURE TestRequestNonce*;
	(* с nonce: requestExtensions [2] с id-pkix-ocsp-nonce, значение — OCTET STRING с nonce; длины внешних заголовков растут *)
		VAR len, i: INTEGER; nc: ARRAY 16 OF SHORTCHAR; tail: ARRAY 40 OF SHORTCHAR; same: BOOLEAN; n: INTEGER;
	BEGIN
		n := CryptoBase64.Decode(D.Req, der);
		Nonce(nc, 1);
		UnitAssert.True(CryptoX509.MakeOcspRequest(Cert(D.StaplePem), Cert(D.CaPem), nc, 16, out, len), "запрос собран");
		UnitAssert.EqualInt(n + 37, len, "+ 37 байтов расширения");
		(* A2 23 30 21 30 1F 06 09 <oid 9> 04 12 04 10 <nonce 16> *)
		tail[0] := 0A2X; tail[1] := 23X; tail[2] := 30X; tail[3] := 21X; tail[4] := 30X; tail[5] := 1FX; tail[6] := 06X; tail[7] := 09X;
		tail[8] := 2BX; tail[9] := 06X; tail[10] := 01X; tail[11] := 05X; tail[12] := 05X; tail[13] := 07X; tail[14] := 30X;
		tail[15] := 01X; tail[16] := 02X; tail[17] := 04X; tail[18] := 12X; tail[19] := 04X; tail[20] := 10X;
		FOR i := 0 TO 15 DO tail[21 + i] := nc[i] END;
		same := TRUE; FOR i := 0 TO 36 DO same := same & (out[len - 37 + i] = tail[i]) END;
		UnitAssert.True(same, "хвост — расширение nonce");
		UnitAssert.True(~CryptoX509.MakeOcspRequest(Cert(D.StaplePem), Cert(D.CaPem), nc, 33, out, len), "nonce длиннее 32 — нет")
	END TestRequestNonce;

	PROCEDURE Ocsp (IN b64: ARRAY OF SHORTCHAR): CryptoX509.Ocsp;
		VAR n, res: INTEGER;
	BEGIN
		n := CryptoBase64.Decode(b64, der);
		RETURN CryptoX509.ReadOcsp(der, 0, n, res)
	END Ocsp;

	PROCEDURE TestNonceCheck*;
		VAR o: CryptoX509.Ocsp; nc: ARRAY 16 OF SHORTCHAR;
	BEGIN
		o := Ocsp(D.Nonce);
		UnitAssert.True((o # NIL) & (o.nonce # NIL), "nonce ответа разобран");
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.CheckOcsp(o, Cert(D.StaplePem), Cert(D.CaPem), {}), "ответ good");
		Nonce(nc, 1);
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.CheckOcspNonce(o, nc, 16, TRUE), "свой nonce");
		Nonce(nc, 2);
		UnitAssert.EqualInt(CryptoX509.ErrNonce, CryptoX509.CheckOcspNonce(o, nc, 16, FALSE), "чужой nonce");
		UnitAssert.EqualInt(CryptoX509.ErrNonce, CryptoX509.CheckOcspNonce(o, nc, 15, FALSE), "другая длина");
		o := Ocsp(D.NoNonce);
		UnitAssert.True((o # NIL) & (o.nonce = NIL), "ответ без nonce");
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoX509.CheckOcspNonce(o, nc, 16, FALSE), "без nonce — можно, если не строго");
		UnitAssert.EqualInt(CryptoX509.ErrNonce, CryptoX509.CheckOcspNonce(o, nc, 16, TRUE), "строго — нельзя")
	END TestNonceCheck;

	(* ---------------- TLS: must-staple ---------------- *)

	PROCEDURE Pump (a, b: CryptoTLSPush.Session): BOOLEAN;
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

	PROCEDURE Handshake (IN certPem, keyPem, staple: ARRAY OF SHORTCHAR; mode: INTEGER): BOOLEAN;
		(* TRUE, если оба конца дошли до Established; staple = "" — сервер без OCSP-ответа *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; n, k: INTEGER; ok: BOOLEAN;
	BEGIN
		sctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(certPem), "сертификат сервера");
		IF ~sctx.LoadPrivateKeyPem(keyPem) THEN ok := sctx.LoadEcPrivateKeyPem(keyPem) END;
		IF staple # "" THEN
			n := CryptoBase64.Decode(staple, der);
			UnitAssert.True(sctx.SetOcspResponse(der, n), "ответ принят сервером")
		END;
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(D.CaPem), "корень клиента");
		cctx.SetOcsp(mode);
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		k := 0;
		WHILE (k < 20) & ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END;
		RETURN s.Established() & c.Established()
	END Handshake;

	PROCEDURE TestMustStaple*;
	(* сертификат с tls_feature status_request: клиент, просящий OCSP (режим 1), без ответа отказывает; с ответом — нет *)
	BEGIN
		CryptoTLS.mutations := {};
		UnitAssert.True(~Handshake(D.StaplePem, D.StapleKeyPem, "", 1), "must-staple без ответа — отказ");
		UnitAssert.True(Handshake(D.StaplePem, D.StapleKeyPem, D.NoNonce, 1), "must-staple с ответом");
		UnitAssert.True(Handshake(D.StaplePem, D.StapleKeyPem, "", 0), "режим 0 не просит и не требует");
		UnitAssert.True(~Handshake(D.StaplePem, D.StapleKeyPem, "", 2), "режим 2 — как раньше");
		UnitAssert.True(Handshake(D.PlainPem, D.PlainKeyPem, "", 1), "без must-staple ответ не нужен")
	END TestMustStaple;

	PROCEDURE TestMutNoMustStaple*;
	(* порча mutNoMustStaple: отказа нет — тест TestMustStaple её ловит *)
	BEGIN
		CryptoTLS.mutations := {CryptoTLS.mutNoMustStaple};
		UnitAssert.True(Handshake(D.StaplePem, D.StapleKeyPem, "", 1), "порча: must-staple не требуется");
		CryptoTLS.mutations := {}
	END TestMutNoMustStaple;

	(* ---------------- CryptoOcspFetch: URL и HTTP ---------------- *)

	PROCEDURE TestParseUrl*;
		VAR adr, host, path: ARRAY 256 OF CHAR;
	BEGIN
		UnitAssert.True(F.ParseUrl("http://127.0.0.1:8888/ocsp", adr, host, path), "с портом");
		UnitAssert.True((adr = "127.0.0.1:8888") & (host = "127.0.0.1:8888") & (path = "/ocsp"), "части с портом");
		UnitAssert.True(F.ParseUrl("HTTP://ocsp.example", adr, host, path), "без порта и пути");
		UnitAssert.True((adr = "ocsp.example:80") & (host = "ocsp.example") & (path = "/"), "порт 80, путь /");
		UnitAssert.True(~F.ParseUrl("https://ocsp.example/", adr, host, path), "https нет");
		UnitAssert.True(~F.ParseUrl("http://", adr, host, path), "пусто");
		UnitAssert.True(~F.ParseUrl("http://a b/", adr, host, path), "пробел");
		UnitAssert.True(~F.ParseUrl("http://u@h/", adr, host, path), "userinfo");
		UnitAssert.True(~F.ParseUrl("http://h:/", adr, host, path), "пустой порт")
	END TestParseUrl;

	PROCEDURE Http (IN s: ARRAY OF SHORTCHAR; VAR b: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO IF s[i] = "|" THEN b[i] := 0DX ELSIF s[i] = "~" THEN b[i] := 0AX ELSE b[i] := s[i] END; INC(i) END;
		RETURN i
	END Http;

	PROCEDURE TestHttpBody*;
		VAR b: ARRAY 256 OF SHORTCHAR; n, ofs, len: INTEGER; complete: BOOLEAN;
	BEGIN
		n := Http("HTTP/1.0 200 OK|~Content-Type: application/ocsp-response|~content-length: 5|~|~abcdefg", b);
		UnitAssert.EqualInt(F.ok, F.HttpBody(b, n, ofs, len, complete), "200 с длиной");
		UnitAssert.True(complete & (len = 5) & (b[ofs] = "a"), "тело по Content-Length");
		n := Http("HTTP/1.0 200 OK|~Content-Length: 9|~|~abc", b);
		UnitAssert.EqualInt(F.ok, F.HttpBody(b, n, ofs, len, complete), "тело не дочитано");
		UnitAssert.True(~complete, "не целиком");
		n := Http("HTTP/1.1 200 OK|~|~xyz", b);
		UnitAssert.EqualInt(F.ok, F.HttpBody(b, n, ofs, len, complete), "без длины");
		UnitAssert.True(complete & (len = 3), "до конца");
		n := Http("HTTP/1.0 404 Not Found|~|~", b);
		UnitAssert.EqualInt(F.badHttp, F.HttpBody(b, n, ofs, len, complete), "404");
		n := Http("HTTP/1.0 200 OK|~Content-Le", b);
		UnitAssert.EqualInt(F.timeout, F.HttpBody(b, n, ofs, len, complete), "заголовки не дочитаны");
		n := Http("HTTP/1.0 200 OK|~Content-Length: x|~|~", b);
		UnitAssert.EqualInt(F.badHttp, F.HttpBody(b, n, ofs, len, complete), "длина не число")
	END TestHttpBody;

	PROCEDURE Refresh (ctx: CryptoTLS.Context; issuer: CryptoX509.Certificate): INTEGER;
		VAR next: Dates.DateTime; has: BOOLEAN;
	BEGIN
		RETURN F.Refresh(ctx, issuer, FALSE, 1000, next, has)
	END Refresh;

	PROCEDURE TestFetchNoUrl*;
	(* сервер с листом без URL ответчика: Refresh отвечает noUrl; без издателя — noIssuer *)
		VAR ctx: CryptoTLS.Context;
	BEGIN
		ctx := CryptoTLS.NewContext();
		UnitAssert.True(ctx.LoadCertificatePem(D.PlainPem), "сертификат");
		UnitAssert.True(ctx.OwnChain() # NIL, "свой сертификат виден");
		UnitAssert.EqualInt(F.noUrl, Refresh(ctx, Cert(D.CaPem)), "нет URL");
		UnitAssert.EqualInt(F.noIssuer, Refresh(ctx, NIL), "издателя в цепочке нет")
	END TestFetchNoUrl;

	(* ---------------- клиент TLS: запрос OCSP по AIA (ADR 0169) ---------------- *)

	PROCEDURE FakePost (IN url: ARRAY OF SHORTCHAR; IN req: ARRAY OF SHORTCHAR; rlen: INTEGER; VAR resp: ARRAY OF SHORTCHAR;
			OUT ofs, len: INTEGER; ms: INTEGER): INTEGER;
		VAR i: INTEGER;
	BEGIN
		INC(posts); ofs := 0; len := 0;
		IF fakeRes # F.ok THEN RETURN fakeRes END;
		FOR i := 0 TO fakeLen - 1 DO resp[i] := fake[i] END;
		len := fakeLen;
		RETURN F.ok
	END FakePost;

	PROCEDURE Responder (IN b64: ARRAY OF SHORTCHAR; res: INTEGER);
	(* ответчик отдаёт b64 (res = ok) или отвечает отказом сети res *)
	BEGIN
		posts := 0; fakeRes := res; fakeLen := 0;
		IF b64 # "" THEN fakeLen := CryptoBase64.Decode(b64, fake) END;
		F.post := FakePost;
		CryptoTLS.LastOcspAia := -2
	END Responder;

	PROCEDURE HandshakeAia (ms: INTEGER): BOOLEAN;
	(* лист с AIA без степлинга; клиент: ms > 0 — спрашивать ответчика, 0 — нет (по умолчанию) *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; k: INTEGER; ok: BOOLEAN;
	BEGIN
		sctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(C.LeafPem), "сертификат сервера");
		IF ~sctx.LoadPrivateKeyPem(C.LeafKeyPem) THEN ok := sctx.LoadEcPrivateKeyPem(C.LeafKeyPem) END;
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(C.CaPem), "корень клиента");
		IF ms > 0 THEN UnitAssert.True(cctx.SetOcspAia(ms), "запрос по AIA включён") END;
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		k := 0;
		WHILE (k < 20) & ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END;
		F.post := F.Post;
		RETURN s.Established() & c.Established()
	END HandshakeAia;

	PROCEDURE TestClientAiaRevoked*;
	(* ответчик говорит revoked — отказ (certificate_revoked); подпись или nonce неверны — тоже отказ *)
	BEGIN
		CryptoTLS.mutations := {};
		Responder(C.Revoked, F.ok);
		UnitAssert.True(~HandshakeAia(1000), "revoked — отказ");
		UnitAssert.EqualInt(1, posts, "один запрос");
		UnitAssert.EqualInt(CryptoX509.ErrRevoked, CryptoTLS.LastOcspAia, "итог запроса — отозван");
		UnitAssert.EqualInt(380 + CryptoX509.ErrRevoked, CryptoTLS.LastCertError, "код отказа");
		Responder(C.BadSig, F.ok);
		UnitAssert.True(~HandshakeAia(1000), "подпись неверна — отказ");
		UnitAssert.EqualInt(CryptoX509.ErrBadSignature, CryptoTLS.LastOcspAia, "итог — подпись");
		Responder(C.WrongNonce, F.ok);
		UnitAssert.True(~HandshakeAia(1000), "чужой nonce — отказ");
		UnitAssert.EqualInt(CryptoX509.ErrNonce, CryptoTLS.LastOcspAia, "итог — nonce");
		Responder(C.Good, F.ok);
		UnitAssert.True(HandshakeAia(1000), "good — соединение");
		UnitAssert.EqualInt(CryptoX509.Ok, CryptoTLS.LastOcspAia, "итог — good")
	END TestClientAiaRevoked;

	PROCEDURE TestClientAiaSoft*;
	(* ответчик недоступен, молчит или ответ не разобран — мягкий отказ: соединение идёт *)
	BEGIN
		CryptoTLS.mutations := {};
		Responder("", F.noConnect);
		UnitAssert.True(HandshakeAia(1000), "ответчик недоступен — соединение");
		UnitAssert.EqualInt(1, posts, "запрос был");
		UnitAssert.EqualInt(-1, CryptoTLS.LastOcspAia, "итог — ответа нет");
		Responder("", F.timeout);
		UnitAssert.True(HandshakeAia(1000), "срок вышел — соединение");
		Responder("", F.badHttp);
		UnitAssert.True(HandshakeAia(1000), "HTTP не 200 — соединение");
		Responder("MAA=", F.ok);
		UnitAssert.True(HandshakeAia(1000), "ответ не разобран — соединение")
	END TestClientAiaSoft;

	PROCEDURE TestClientAiaOff*;
	(* по умолчанию выключено: запроса нет, отозванный у ответчика не мешает *)
	BEGIN
		CryptoTLS.mutations := {};
		Responder(C.Revoked, F.ok);
		UnitAssert.True(HandshakeAia(0), "выключено — соединение");
		UnitAssert.EqualInt(0, posts, "запроса нет");
		UnitAssert.EqualInt(-2, CryptoTLS.LastOcspAia, "итог не тронут")
	END TestClientAiaOff;

	PROCEDURE TestMutClientAia*;
	(* порчи: каждую ловит один из тестов выше *)
	BEGIN
		CryptoTLS.mutations := {CryptoTLS.mutAiaIgnore};
		Responder(C.Revoked, F.ok);
		UnitAssert.True(HandshakeAia(1000), "порча mutAiaIgnore: revoked пропущен (ловит TestClientAiaRevoked)");
		CryptoTLS.mutations := {CryptoTLS.mutAiaHard};
		Responder("", F.noConnect);
		UnitAssert.True(~HandshakeAia(1000), "порча mutAiaHard: недоступен — отказ (ловит TestClientAiaSoft)");
		CryptoTLS.mutations := {CryptoTLS.mutAiaAlways};
		Responder(C.Revoked, F.ok);
		UnitAssert.True(~HandshakeAia(0) & (posts = 1), "порча mutAiaAlways: запрос без настройки (ловит TestClientAiaOff)");
		CryptoTLS.mutations := {}
	END TestMutClientAia;

	(* ---------------- сервер: автообновление степлинга (ADR 0174) ---------------- *)

	PROCEDURE ModelClock (): LONGINT;
	BEGIN
		RETURN modelNow
	END ModelClock;

	PROCEDURE Expiry (): LONGINT;
	(* nextUpdate фикстур Crypto_devOcspCliData: 2126-01-01 00:00:00 *)
		VAR dt: Dates.DateTime;
	BEGIN
		dt.year := 2126; dt.month := 1; dt.day := 1; dt.hour := 0; dt.minute := 0; dt.second := 0;
		RETURN F.Secs(dt)
	END Expiry;

	PROCEDURE ServerCtx (): CryptoTLS.Context;
		VAR sctx: CryptoTLS.Context; ok: BOOLEAN;
	BEGIN
		sctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(C.LeafPem), "сертификат сервера");
		IF ~sctx.LoadPrivateKeyPem(C.LeafKeyPem) THEN ok := sctx.LoadEcPrivateKeyPem(C.LeafKeyPem) END;
		RETURN sctx
	END ServerCtx;

	PROCEDURE Stapled (sctx: CryptoTLS.Context): BOOLEAN;
	(* клиент требует степлинг (режим 2): TRUE — сервер отдал годный ответ *)
		VAR cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; k: INTEGER; ok: BOOLEAN; save: F.PostProc;
	BEGIN
		save := F.post; F.post := FakePost;
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(C.CaPem), "корень клиента");
		cctx.SetOcsp(2);
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		k := 0;
		WHILE (k < 20) & ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END;
		F.post := save;
		RETURN s.Established() & c.Established()
	END Stapled;

	PROCEDURE NewStapler (VAR sctx: CryptoTLS.Context): F.Stapler;
	(* модельные часы за 1000 с до nextUpdate; первый шаг (без очереди Services) берёт good *)
		VAR s: F.Stapler;
	BEGIN
		CryptoTLS.mutations := {};
		modelNow := Expiry() - 1000; F.clock := ModelClock;
		sctx := ServerCtx();
		Responder(C.Good, F.ok); F.post := FakePost;
		s := F.New(sctx, Cert(C.CaPem), FALSE, 1000);
		s.Step;
		UnitAssert.EqualInt(F.ok, s.lastRes, "первый запрос — good");
		UnitAssert.EqualInt(1, posts, "один запрос");
		UnitAssert.True(s.expires = Expiry(), "срок — nextUpdate ответа");
		RETURN s
	END NewStapler;

	PROCEDURE Done;
	BEGIN
		F.post := F.Post; F.clock := NIL; F.mutations := {}
	END Done;

	PROCEDURE TestAutoEarly*;
	(* обновление заранее: через долю share оставшегося срока (500 промилле — на середине), не в nextUpdate *)
		VAR s: F.Stapler; sctx: CryptoTLS.Context; save: PROCEDURE (): LONGINT;
	BEGIN
		save := F.clock;
		s := NewStapler(sctx);
		UnitAssert.True(Stapled(sctx), "ответ отдан");
		UnitAssert.True(s.due = modelNow + 500, "следующий шаг — на середине срока");
		INC(modelNow, 499); s.Step;
		UnitAssert.EqualInt(1, posts, "рано — запроса нет");
		INC(modelNow); s.Step;
		UnitAssert.EqualInt(2, posts, "в срок доли — запрос");
		UnitAssert.EqualInt(2, s.refreshes, "обновлено");
		s.share := 900; posts := 0;
		modelNow := s.due; s.Step;
		UnitAssert.EqualInt(1, posts, "настройка доли");
		UnitAssert.True(s.due = modelNow + (Expiry() - modelNow) * 900 DIV 1000, "доля 900");
		Done; F.clock := save
	END TestAutoEarly;

	PROCEDURE TestAutoRetry*;
	(* неудача — повтор с отступом (удвоение до retryMax), прежний годный ответ остаётся *)
		VAR s: F.Stapler; sctx: CryptoTLS.Context; save: PROCEDURE (): LONGINT; t: LONGINT;
	BEGIN
		save := F.clock;
		s := NewStapler(sctx);
		s.retryMin := 60; s.retryMax := 200;
		INC(modelNow, 500); Responder("", F.noConnect); F.post := FakePost;
		s.Step;
		UnitAssert.EqualInt(F.noConnect, s.lastRes, "ответчик недоступен");
		UnitAssert.EqualInt(1, s.fails, "неудача");
		UnitAssert.True(Stapled(sctx), "прежний ответ остаётся");
		t := modelNow;
		UnitAssert.True(s.due = t + 60, "повтор через retryMin");
		modelNow := s.due; s.Step;
		UnitAssert.True(s.due = modelNow + 120, "отступ удвоен");
		modelNow := s.due; s.Step;
		UnitAssert.True(s.due = modelNow + 200, "предел retryMax");
		UnitAssert.EqualInt(3, posts, "три попытки");
		Responder(C.Good, F.ok); F.post := FakePost;
		modelNow := s.due; s.Step;
		UnitAssert.EqualInt(F.ok, s.lastRes, "ответчик снова отвечает");
		UnitAssert.EqualInt(0, s.fails, "неудачи сброшены");
		Done; F.clock := save
	END TestAutoRetry;

	PROCEDURE TestAutoExpired*;
	(* nextUpdate наступил, нового ответа нет — степлинг снят: просроченный не отдаётся *)
		VAR s: F.Stapler; sctx: CryptoTLS.Context; save: PROCEDURE (): LONGINT;
	BEGIN
		save := F.clock;
		s := NewStapler(sctx);
		s.retryMin := 3000; s.retryMax := 3000;
		INC(modelNow, 500); Responder("", F.noConnect); F.post := FakePost;
		s.Step;
		UnitAssert.True(s.due = Expiry(), "следующий шаг — в nextUpdate, раньше повтора");
		UnitAssert.True(Stapled(sctx), "до срока ответ отдаётся");
		modelNow := s.due; s.Step;
		UnitAssert.True(~Stapled(sctx), "срок вышел — степлинга нет");
		UnitAssert.True(s.expires = 0, "срока нет");
		Responder(C.Good, F.ok); F.post := FakePost;
		modelNow := s.due; s.Step;
		UnitAssert.True(Stapled(sctx), "новый ответ — степлинг снова");
		Done; F.clock := save
	END TestAutoExpired;

	PROCEDURE TestAutoStop*;
	(* Start ставит действие в Services, Stop его снимает (ADR 0167); ответ остаётся *)
		VAR s: F.Stapler; sctx: CryptoTLS.Context; save: PROCEDURE (): LONGINT; m: Kernel.Module; n0: INTEGER;
	BEGIN
		save := F.clock;
		m := Kernel.ThisMod("CryptoOcspFetch");
		n0 := Services.Actions(m);
		CryptoTLS.mutations := {};
		modelNow := Expiry() - 1000; F.clock := ModelClock;
		sctx := ServerCtx();
		Responder(C.Good, F.ok); F.post := FakePost;
		s := F.Start(sctx, Cert(C.CaPem), FALSE, 1000);
		UnitAssert.True(s.running, "запущен");
		UnitAssert.EqualInt(n0 + 1, Services.Actions(m), "действие в очереди");
		s.Stop;
		UnitAssert.EqualInt(n0, Services.Actions(m), "Stop снял действие");
		UnitAssert.True(~s.running, "остановлен");
		UnitAssert.True(Stapled(sctx), "ответ остаётся");
		Services.RemoveAction(s);
		Done; F.clock := save
	END TestAutoStop;

	PROCEDURE TestMutAuto*;
	(* порчи: каждую ловит один из тестов автообновления *)
		VAR s: F.Stapler; sctx: CryptoTLS.Context; save: PROCEDURE (): LONGINT; m: Kernel.Module; n0: INTEGER;
	BEGIN
		save := F.clock;
		F.mutations := {F.mutNoEarly};
		s := NewStapler(sctx);
		UnitAssert.True(s.due = Expiry(), "порча mutNoEarly: обновление в nextUpdate (ловит TestAutoEarly)");
		F.mutations := {F.mutDropOnFail};
		s := NewStapler(sctx);
		INC(modelNow, 500); Responder("", F.noConnect); F.post := FakePost; s.Step;
		UnitAssert.True(~Stapled(sctx), "порча mutDropOnFail: ответ снят (ловит TestAutoRetry)");
		F.mutations := {F.mutNoDrop};
		s := NewStapler(sctx);
		Responder("", F.noConnect); F.post := FakePost;
		modelNow := Expiry(); s.Step;
		UnitAssert.True(Stapled(sctx), "порча mutNoDrop: просроченный отдаётся (ловит TestAutoExpired)");
		F.mutations := {F.mutNoRemove};
		m := Kernel.ThisMod("CryptoOcspFetch"); n0 := Services.Actions(m);
		Responder(C.Good, F.ok); F.post := FakePost;
		s := F.Start(ServerCtx(), Cert(C.CaPem), FALSE, 1000); s.Stop;
		UnitAssert.EqualInt(n0 + 1, Services.Actions(m), "порча mutNoRemove: действие осталось (ловит TestAutoStop)");
		Services.RemoveAction(s);
		Done; F.clock := save
	END TestMutAuto;

END Crypto_devOcspAia.
