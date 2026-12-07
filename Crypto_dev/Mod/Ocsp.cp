MODULE Crypto_devOcsp;
(** OCSP (RFC 6960): разбор и проверка ответа в CryptoX509 и степлинг status_request в TLS 1.3 (RFC 8446, 4.4.2.1; ADR 0131).
	Фикстуры — Crypto_devOcspData (openssl 3.5 и cryptography). Клиент и сервер TLS — CryptoTLSPush на общей памяти. *)

	IMPORT CryptoTLS, CryptoTLSPush, CryptoX509, CryptoBase64, UnitAssert, D := Crypto_devOcspData;

	VAR der: ARRAY 4096 OF SHORTCHAR;

	PROCEDURE Cert (IN pem: ARRAY OF SHORTCHAR): CryptoX509.Certificate;
		VAR res: INTEGER;
	BEGIN
		RETURN CryptoX509.ReadPemCert(pem, res)
	END Cert;

	PROCEDURE Check (IN b64, signer: ARRAY OF SHORTCHAR; flags: SET; leafPem: ARRAY OF SHORTCHAR): INTEGER;
		VAR n, res: INTEGER; o: CryptoX509.Ocsp;
	BEGIN
		n := CryptoBase64.Decode(b64, der);
		o := CryptoX509.ReadOcsp(der, 0, n, res);
		UnitAssert.True(o # NIL, "ответ разобран");
		IF o = NIL THEN RETURN -1 END;
		RETURN CryptoX509.CheckOcsp(o, Cert(leafPem), Cert(signer), flags)
	END Check;

	PROCEDURE TestGood*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.Ok, Check(D.Good, D.CaPem, {}, D.LeafPem), "good от корня")
	END TestGood;

	PROCEDURE TestVariants*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.Ok, Check(D.KeyId, D.CaPem, {}, D.LeafPem), "ответчик назван хешем ключа");
		UnitAssert.EqualInt(CryptoX509.Ok, Check(D.Sha256, D.CaPem, {}, D.LeafPem), "CertID с SHA-256")
	END TestVariants;

	PROCEDURE TestDelegated*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.Ok, Check(D.Deleg, D.CaPem, {}, D.LeafPem), "назначенный ответчик")
	END TestDelegated;

	PROCEDURE TestDelegatedNeedsEku*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.ErrBadSignature, Check(D.NoEku, D.CaPem, {}, D.LeafPem), "ответчик без OCSPSigning отвергнут")
	END TestDelegatedNeedsEku;

	PROCEDURE TestDelegatedExpired*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.ErrBadSignature, Check(D.ExpResp, D.CaPem, {}, D.LeafPem), "сертификат ответчика просрочен");
		UnitAssert.EqualInt(CryptoX509.Ok, Check(D.ExpResp, D.CaPem, {CryptoX509.AllowOutdated}, D.LeafPem), "AllowOutdated")
	END TestDelegatedExpired;

	PROCEDURE TestRogueResponder*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.ErrBadSignature, Check(D.RogueResp, D.CaPem, {}, D.LeafPem), "чужой ответчик не от издателя")
	END TestRogueResponder;

	PROCEDURE TestRevokedUnknown*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.ErrRevoked, Check(D.Revoked, D.CaPem, {}, D.LeafPem), "отозван");
		UnitAssert.EqualInt(CryptoX509.ErrStatusUnknown, Check(D.Unknown, D.CaPem, {}, D.LeafPem), "статус неизвестен")
	END TestRevokedUnknown;

	PROCEDURE TestOtherCertificate*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.ErrNoMatch, Check(D.Other, D.CaPem, {}, D.LeafPem), "ответ о другом сертификате");
		UnitAssert.EqualInt(CryptoX509.Ok, Check(D.Other, D.CaPem, {}, D.OtherPem), "он же о своём сертификате");
		UnitAssert.EqualInt(CryptoX509.ErrNoMatch, Check(D.Good, D.RespPem, {}, D.LeafPem), "не тот издатель")
	END TestOtherCertificate;

	PROCEDURE TestBadSignature*;
		VAR n, res: INTEGER; o: CryptoX509.Ocsp;
	BEGIN
		n := CryptoBase64.Decode(D.Good, der);
		der[n - 1] := SHORT(CHR(ORD(der[n - 1]) MOD 255 + 1));	(* последний байт подписи *)
		o := CryptoX509.ReadOcsp(der, 0, n, res);
		UnitAssert.True(o # NIL, "разобран");
		UnitAssert.EqualInt(CryptoX509.ErrBadSignature, CryptoX509.CheckOcsp(o, Cert(D.LeafPem), Cert(D.CaPem), {}), "подпись испорчена")
	END TestBadSignature;

	PROCEDURE TestDates*;
	BEGIN
		UnitAssert.EqualInt(CryptoX509.ErrExpired, Check(D.Stale, D.CaPem, {}, D.LeafPem), "срок прошёл");
		UnitAssert.EqualInt(CryptoX509.Ok, Check(D.Stale, D.CaPem, {CryptoX509.AllowOutdated}, D.LeafPem), "AllowOutdated");
		UnitAssert.EqualInt(CryptoX509.ErrNotYetValid, Check(D.Future, D.CaPem, {}, D.LeafPem), "срок не начался")
	END TestDates;

	PROCEDURE TestMalformed*;
		VAR n, res, i: INTEGER; o: CryptoX509.Ocsp;
	BEGIN
		n := CryptoBase64.Decode(D.Good, der);
		FOR i := 0 TO n - 1 DO
			o := CryptoX509.ReadOcsp(der, 0, i, res);
			UnitAssert.True(o = NIL, "обрезанный ответ отвергнут")
		END;
		der[0] := 30X; der[1] := 3X; der[2] := 0AX; der[3] := 1X; der[4] := 6X;	(* responseStatus: tryLater *)
		o := CryptoX509.ReadOcsp(der, 0, 5, res);
		UnitAssert.True(o = NIL, "отказ сервера не ответ");
		UnitAssert.EqualInt(CryptoX509.ErrOcspStatus, res, "код отказа");
		der[0] := 0X;
		o := CryptoX509.ReadOcsp(der, 0, 5, res);
		UnitAssert.True(o = NIL, "не DER")
	END TestMalformed;

	(* ---------------- TLS ---------------- *)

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

	PROCEDURE Settle (s, c: CryptoTLSPush.Session);
		VAR k: INTEGER; ok: BOOLEAN;
	BEGIN
		k := 0;
		WHILE (k < 20) & ~(s.Established() & c.Established() & (s.Pending() = 0) & (c.Pending() = 0)) DO
			ok := Pump(c, s); ok := Pump(s, c); INC(k)
		END
	END Settle;

	PROCEDURE Handshake (staple: ARRAY OF SHORTCHAR; mode: INTEGER; trustPem: ARRAY OF SHORTCHAR): BOOLEAN;
		(* TRUE, если оба конца дошли до Established; staple = "" — сервер без OCSP-ответа *)
		VAR sctx, cctx: CryptoTLS.Context; s, c: CryptoTLSPush.Session; n: INTEGER; ok: BOOLEAN;
	BEGIN
		CryptoTLS.mutations := {};
		sctx := CryptoTLS.NewContext();
		UnitAssert.True(sctx.LoadCertificatePem(D.LeafPem), "сертификат сервера");
		IF ~sctx.LoadPrivateKeyPem(D.LeafKeyPem) THEN ok := sctx.LoadEcPrivateKeyPem(D.LeafKeyPem) END;
		IF staple # "" THEN
			n := CryptoBase64.Decode(staple, der);
			UnitAssert.True(sctx.SetOcspResponse(der, n), "ответ принят сервером")
		END;
		cctx := CryptoTLS.NewContext();
		UnitAssert.True(cctx.AddTrustedPem(trustPem), "корень клиента");
		cctx.SetOcsp(mode);
		s := CryptoTLSPush.NewServer(sctx); c := CryptoTLSPush.NewClient(cctx, "localhost");
		Settle(s, c);
		RETURN s.Established() & c.Established()
	END Handshake;

	PROCEDURE TestStapleRequired*;
		(* клиент требует ответ: сервер со степлингом — рукопожатие есть; без него и при выключенном — по режиму *)
	BEGIN
		UnitAssert.True(Handshake(D.Good, 2, D.CaPem), "режим 2, good от корня");
		UnitAssert.True(Handshake(D.Deleg, 2, D.CaPem), "режим 2, назначенный ответчик");
		UnitAssert.True(Handshake(D.Good, 1, D.CaPem), "режим 1 с ответом");
		UnitAssert.True(~Handshake("", 2, D.CaPem), "режим 2, ответа нет — отказ");
		UnitAssert.True(Handshake("", 1, D.CaPem), "режим 1, ответа нет — можно");
		UnitAssert.True(Handshake("", 0, D.CaPem), "режим 0 без ответа")
	END TestStapleRequired;

	PROCEDURE TestStapleIgnoredWhenNotAsked*;
		(* клиент не просил (режим 0): сервер ответ не шлёт, клиент его не проверяет; даже испорченный ответ не мешает *)
	BEGIN
		UnitAssert.True(Handshake(D.Good, 0, D.CaPem), "режим 0, у сервера ответ есть");
		UnitAssert.True(Handshake(D.Revoked, 0, D.CaPem), "режим 0, отозванный ответ не отправляется")
	END TestStapleIgnoredWhenNotAsked;

	PROCEDURE TestStapleRejected*;
		(* ответ, который нельзя принять: отозван, неизвестен, чужой, чужой ответчик, просрочен, ещё не действует *)
	BEGIN
		UnitAssert.True(~Handshake(D.Revoked, 1, D.CaPem), "отозван");
		UnitAssert.True(~Handshake(D.Unknown, 1, D.CaPem), "статус неизвестен");
		UnitAssert.True(~Handshake(D.Other, 1, D.CaPem), "ответ о другом сертификате");
		UnitAssert.True(~Handshake(D.RogueResp, 1, D.CaPem), "чужой ответчик");
		UnitAssert.True(~Handshake(D.NoEku, 1, D.CaPem), "ответчик без OCSPSigning");
		UnitAssert.True(~Handshake(D.Stale, 1, D.CaPem), "просрочен");
		UnitAssert.True(~Handshake(D.Future, 1, D.CaPem), "ещё не действует")
	END TestStapleRejected;

	PROCEDURE TestSetOcspResponse*;
		VAR ctx: CryptoTLS.Context; n: INTEGER; junk: ARRAY 8 OF SHORTCHAR;
	BEGIN
		ctx := CryptoTLS.NewContext();
		junk := "abcdefg";
		UnitAssert.True(~ctx.SetOcspResponse(junk, 7), "мусор не принят");
		n := CryptoBase64.Decode(D.Good, der);
		UnitAssert.True(ctx.SetOcspResponse(der, n), "ответ принят");
		UnitAssert.True(ctx.SetOcspResponse(der, 0), "снятие ответа");
		n := CryptoBase64.Decode(D.Revoked, der);
		UnitAssert.True(ctx.SetOcspResponse(der, n), "ответ об отзыве сервер хранит: решает клиент")
	END TestSetOcspResponse;

END Crypto_devOcsp.
