MODULE Crypto_devSlhCerts;
(** Сборка сертификатов X.509 с подписью и ключом SLH-DSA для проверок (ADR 0109): DER собирается здесь, подпись —
	CryptoSLHDSA.SignRandom по TBSCertificate (чистый SLH-DSA, пустой контекст, RFC 9909). Ключи берутся у вызывающего;
	свой ключ тут не создаётся — создание ключа 128s стоит заметного времени. *)

	IMPORT CryptoSLHDSA, CryptoUtils;

	TYPE Bytes* = POINTER TO ARRAY OF SHORTCHAR;

	PROCEDURE Len (IN s: ARRAY OF SHORTCHAR): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE s[i] # 0X DO INC(i) END; RETURN i
	END Len;

	PROCEDURE Hex* (IN s: ARRAY OF SHORTCHAR): Bytes;
		VAR b: Bytes; n: INTEGER;
	BEGIN
		n := Len(s) DIV 2; NEW(b, n); IF n > 0 THEN CryptoUtils.Hex2Bin(s, 0, b^, 0, n) END; RETURN b
	END Hex;

	PROCEDURE Cat* (a, b: Bytes): Bytes;
		VAR r: Bytes; i: INTEGER;
	BEGIN
		NEW(r, LEN(a^) + LEN(b^));
		FOR i := 0 TO LEN(a^) - 1 DO r[i] := a[i] END;
		FOR i := 0 TO LEN(b^) - 1 DO r[LEN(a^) + i] := b[i] END;
		RETURN r
	END Cat;

	PROCEDURE T* (tag: INTEGER; body: Bytes): Bytes;
		VAR h, r: Bytes; n: INTEGER;
	BEGIN
		n := LEN(body^);
		IF n < 128 THEN NEW(h, 2); h[1] := SHORT(CHR(n))
		ELSIF n < 256 THEN NEW(h, 3); h[1] := 81X; h[2] := SHORT(CHR(n))
		ELSE NEW(h, 4); h[1] := 82X; h[2] := SHORT(CHR(n DIV 256)); h[3] := SHORT(CHR(n MOD 256))
		END;
		h[0] := SHORT(CHR(tag));
		r := Cat(h, body);
		RETURN r
	END T;

	PROCEDURE Str* (IN s: ARRAY OF SHORTCHAR): Bytes;
		VAR b: Bytes; i, n: INTEGER;
	BEGIN
		n := Len(s); NEW(b, n); FOR i := 0 TO n - 1 DO b[i] := s[i] END; RETURN b
	END Str;

	PROCEDURE OidByte (set: INTEGER): INTEGER;
	BEGIN
		IF ODD(set) THEN RETURN 26 + set DIV 2 ELSE RETURN 20 + set DIV 2 END
	END OidByte;

	PROCEDURE AlgSlh* (set: INTEGER): Bytes;
		VAR o: Bytes;
	BEGIN
		o := Hex("608648016503040300"); o[8] := SHORT(CHR(OidByte(set)));
		RETURN T(30H, T(6, o))
	END AlgSlh;

	PROCEDURE SpkiSlh* (set: INTEGER; pk: Bytes): Bytes;
		VAR bits, z: Bytes;
	BEGIN
		z := Hex("00"); bits := Cat(z, pk);
		RETURN T(30H, Cat(AlgSlh(set), T(3, bits)))
	END SpkiSlh;

	PROCEDURE Name* (IN cn: ARRAY OF SHORTCHAR): Bytes;
	BEGIN
		RETURN T(30H, T(31H, T(30H, Cat(Hex("0603550403"), T(0CH, Str(cn))))))
	END Name;

	(* Сертификат: subject и issuer — CN; ca — basicConstraints CA:TRUE и keyCertSign, иначе лист с digitalSignature и
	   SAN DNS:san; spki — готовый SubjectPublicKeyInfo; подписывает ключ signSk набора signSet. *)
	PROCEDURE Cert* (IN subject, issuer, san: ARRAY OF SHORTCHAR; serial: INTEGER; ca: BOOLEAN; spki: Bytes;
			signSet: INTEGER; signSk: Bytes): Bytes;
		VAR tbs, exts, sig, bits, tbsAll: Bytes; sg: Bytes; ctx: ARRAY 1 OF SHORTCHAR;
	BEGIN
		IF ca THEN
			exts := Cat(T(30H, Hex("0603551D130101FF040530030101FF")), T(30H, Hex("0603551D0F0101FF040403020106")))
		ELSE
			exts := Cat(T(30H, Hex("0603551D130101FF04023000")), T(30H, Hex("0603551D0F0101FF040403020780")));
			exts := Cat(exts, T(30H, Cat(Hex("0603551D11"), T(4, T(30H, T(82H, Str(san)))))))
		END;
		tbs := Hex("A003020102");
		tbs := Cat(tbs, T(2, Hex("00")));
		tbs[LEN(tbs^) - 1] := SHORT(CHR(serial));
		tbs := Cat(tbs, AlgSlh(signSet));
		tbs := Cat(tbs, Name(issuer));
		tbs := Cat(tbs, T(30H, Cat(T(17H, Str("250101000000Z")), T(17H, Str("450101000000Z")))));
		tbs := Cat(tbs, Name(subject));
		tbs := Cat(tbs, spki);
		tbs := Cat(tbs, T(0A3H, T(30H, exts)));
		tbsAll := T(30H, tbs);
		NEW(sig, CryptoSLHDSA.SigSize(signSet));
		IF ~CryptoSLHDSA.SignRandom(signSet, signSk^, ctx, 0, tbsAll^, LEN(tbsAll^), sig^) THEN HALT(100) END;
		bits := Cat(Hex("00"), sig);
		RETURN T(30H, Cat(Cat(tbsAll, AlgSlh(signSet)), T(3, bits)))
	END Cert;

END Crypto_devSlhCerts.
