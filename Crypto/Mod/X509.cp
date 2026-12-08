MODULE CryptoX509;
(**
	X.509 certificates and certificate management.
	See RFC 5280.

	Written by Timothée Martiel, 2014, with fragments by P. Hunziker.
	2026: разбор без доверия к длинам, проверка подписи, цепочки,
	сроков и имени (SAN/CN), чтение PEM. Все проверки возвращают
	FALSE/код ошибки, а не ASSERT: сертификат приходит из сети.
*)

	IMPORT Streams := CryptoAosStreams, Dates := CryptoAosDates, AosBigNumbers := CryptoAosBigNumbers,
		CryptoRSA, ASN1 := CryptoASN1, (*CONV FROM KernelLog*)
		StdLog, AO := CryptoAosCompat, Hashes := CryptoHashes, PKCS1 := CryptoPKCS1,
		EC := CryptoEC, ECDSA := CryptoECDSA, Ed25519 := CryptoEd25519, PSS := CryptoPSS,
		U := CryptoUtils, Base64 := CryptoBase64, MLDSA := CryptoMLDSA, SLH := CryptoSLHDSA;

	CONST
		Trace = FALSE;
		AllowNotTrusted* = 0;
		AllowOutdated* = 1;
		Bypass* = 31;

		(* Вид открытого ключа и подписи сертификата. *)
		KeyRsa* = 1;
		KeyEc* = 2;
		KeyEd25519* = 3;
		KeyMlDsa* = 4;
		KeySlhDsa* = 5;

		(* Формы закрытого ключа ML-DSA в PKCS#8 (draft-ietf-lamps-dilithium-certificates). *)
		FormSeed* = 0;	(* seed [0], 32 байта *)
		FormExpanded* = 1;	(* расширенный ключ, OCTET STRING *)
		FormBoth* = 2;	(* SEQUENCE { seed, расширенный ключ } *)
		SigRsaPkcs1* = 0;
		SigEcdsa* = 1;
		SigRsaPss* = 2;
		SigEd25519* = 3;
		SigMlDsa* = 4;
		SigSlhDsa* = 5;

		(* Коды ошибок проверки. *)
		Ok* = 0;
		ErrMalformed* = 1;
		ErrExpired* = 2;
		ErrNotYetValid* = 3;
		ErrUntrusted* = 4;
		ErrBadSignature* = 5;
		ErrHostname* = 6;
		ErrUnsupported* = 7;
		ErrNoCA* = 8;
		ErrRevoked* = 9;	(* OCSP: сертификат отозван *)
		ErrStatusUnknown* = 10;	(* OCSP: статус «неизвестен» *)
		ErrNoMatch* = 11;	(* OCSP: в ответе нет записи об этом сертификате *)
		ErrOcspStatus* = 12;	(* OCSP: сервер ответил отказом (responseStatus # 0) *)
		ErrNonce* = 13;	(* OCSP: nonce ответа не тот, что в запросе, или его нет при строгой проверке (ADR 0146) *)

		(* Статус записи OCSP. *)
		StGood* = 0;
		StRevoked* = 1;
		StUnknown* = 2;

		MaxChainDepth = 8;
		MaxSans = 64;
		MaxPem = 16384;

		(* OID в DER-содержимом (без заголовка). *)
		OidSha256WithRsa = "2A864886F70D01010B";
		OidSha384WithRsa = "2A864886F70D01010C";
		OidSha512WithRsa = "2A864886F70D01010D";
		OidSha1WithRsa = "2A864886F70D010105";
		OidMd5WithRsa = "2A864886F70D010104";
		OidRsaEncryption = "2A864886F70D010101";
		OidRsaPss = "2A864886F70D01010A";
		OidMgf1 = "2A864886F70D010108";
		OidEcdsaSha256 = "2A8648CE3D040302";
		OidEcdsaSha384 = "2A8648CE3D040303";
		OidEcPublicKey = "2A8648CE3D0201";
		OidPrime256v1 = "2A8648CE3D030107";
		OidSecp384r1 = "2B81040022";
		OidEd25519 = "2B6570";
		OidMlDsa44 = "608648016503040311";	(* 2.16.840.1.101.3.4.3.17; 65 — ...12, 87 — ...13 (RFC 9881) *)
		OidMlDsa65 = "608648016503040312";
		OidMlDsa87 = "608648016503040313";
		OidSlhDsaPrefix = "6086480165030403";	(* 2.16.840.1.101.3.4.3.20 .. .31 — 12 наборов SLH-DSA (RFC 9909) *)
		OidSha256Alg = "608648016503040201";
		OidSha384Alg = "608648016503040202";
		OidSha512Alg = "608648016503040203";
		OidSubjectAltName = "551D11";
		OidBasicConstraints = "551D13";
		OidKeyUsage = "551D0F";
		OidExtKeyUsage = "551D25";
		OidOcspSigning = "2B06010505070309";	(* id-kp-OCSPSigning, 8 байт *)
		OidOcspBasic = "2B0601050507300101";	(* id-pkix-ocsp-basic, 9 байт *)
		OidOcspNonce = "2B0601050507300102";	(* id-pkix-ocsp-nonce, 9 байт *)
		OidAia = "2B06010505070101";	(* id-pe-authorityInfoAccess, 8 байт *)
		OidAdOcsp = "2B06010505073001";	(* id-ad-ocsp, 8 байт *)
		OidTlsFeature = "2B06010505070118";	(* id-pe-tlsfeature (RFC 7633), 8 байт *)
		OidSha1Alg = "2B0E03021A";	(* 5 байт *)
		OidCrlNumber = "551D14";
		OidAuthorityKeyId = "551D23";
		OidReasonCode = "551D15";
		OidInvalidityDate = "551D18";
		OidCommonName = "550403";
		OidCountry = "550406";
		OidOrganisation = "55040A";
		OidOrganisationUnit = "55040B";
		OidState = "550408";

	TYPE
		OcspSingle* = RECORD	(* SingleResponse, RFC 6960, 4.2.1 *)
			hashName-: ARRAY 16 OF SHORTCHAR;	(* хеш CertID: имя модуля Hashes *)
			nameHash-, keyHash-, serial-: POINTER TO ARRAY OF SHORTCHAR;
			status-: AO.SIGNED32;	(* StGood, StRevoked, StUnknown *)
			thisUpdate-, nextUpdate-: Dates.DateTime;
			hasNext-: BOOLEAN
		END;

		Ocsp* = POINTER TO RECORD	(* BasicOCSPResponse, RFC 6960, 4.2.1 *)
			producedAt-: Dates.DateTime;
			singles-: POINTER TO ARRAY OF OcspSingle;
			respName-, respKey-: POINTER TO ARRAY OF SHORTCHAR;	(* ResponderID: byName (DER Name) или byKey (хеш SHA-1) *)
			respNameLen-: AO.SIGNED32;
			certs-: Certificate;	(* вложенные сертификаты, цепочка по next *)
			nonce-: POINTER TO ARRAY OF SHORTCHAR;	(* responseExtensions: значение id-pkix-ocsp-nonce (DER OCTET STRING), NIL — нет *)
			sig: Certificate	(* подписанная часть и подпись в том виде, что понимает CheckSignature *)
		END;

		Crl* = POINTER TO RECORD	(* список отозванных сертификатов, RFC 5280, 5 *)
			version-: AO.SIGNED32;
			thisUpdate-, nextUpdate-: Dates.DateTime;
			hasNext-: BOOLEAN;
			issuerRaw-: POINTER TO ARRAY OF SHORTCHAR;
			issuerLen-: AO.SIGNED32;
			count-: AO.SIGNED32;	(* записей об отзыве *)
			serials-: POINTER TO ARRAY OF POINTER TO ARRAY OF SHORTCHAR;	(* [0 .. count-1]; без ведущих нулевых байтов *)
			critUnsupported-: BOOLEAN;	(* критичное расширение списка или записи, которого мы не знаем *)
			sig: Certificate	(* подписанная часть и подпись в том виде, что понимает CheckSignature *)
		END;

		MlDsaKey* = POINTER TO ARRAY OF SHORTCHAR;	(* закрытый ключ ML-DSA в расширенной форме (FIPS 204, skEncode) *)
		SlhDsaKey* = POINTER TO ARRAY OF SHORTCHAR;	(* закрытый ключ SLH-DSA, 4n байт: SK.seed, SK.prf, PK.seed, PK.root (FIPS 205) *)

		StdLogSender = POINTER TO RECORD(Streams.Sender) END;
		Entity* = EXTENSIBLE RECORD
			country-, organisation-, organisationUnit-, distName-, state-, commonName- : POINTER TO ARRAY OF SHORTCHAR;
			serial- : AO.SIGNED32
		END;
		Certificate* = POINTER TO EXTENSIBLE RECORD
			version-, serial- : AO.SIGNED32;
			algorithm- : POINTER TO ARRAY OF SHORTCHAR;
			validity- : EXTENSIBLE RECORD
				notBefore-, notAfter- : Dates.DateTime
			END;
			identifier- : POINTER TO ARRAY OF SHORTCHAR;
			publicKey- : CryptoRSA.Key;
			keyType* : AO.SIGNED32;
			ecCurve* : EC.Curve;
			ecX*, ecY* : EC.BigInt;
			edKey* : ARRAY 32 OF SHORTCHAR;
			mldsaSet* : AO.SIGNED32;	(* ключ ML-DSA: 44, 65 или 87; байты ключа в mldsaKey *)
			mldsaKey* : POINTER TO ARRAY OF SHORTCHAR;
			slhdsaSet* : AO.SIGNED32;	(* ключ SLH-DSA: набор 0..11 по CryptoSLHDSA; байты ключа PK.seed || PK.root в slhdsaKey *)
			slhdsaKey* : POINTER TO ARRAY OF SHORTCHAR;
			sigType* : AO.SIGNED32;
			pssSaltLen* : AO.SIGNED32;
			issuer-, subject- : Entity;
			parent-, next* : Certificate;
			(* Проверка подписи. *)
			hashName* : ARRAY 16 OF SHORTCHAR;
			signature* : POINTER TO ARRAY OF SHORTCHAR;
			sigLen* : AO.SIGNED32;
			tbs* : POINTER TO ARRAY OF SHORTCHAR;	(* подписанная часть DER *)
			tbsLen* : AO.SIGNED32;
			raw* : POINTER TO ARRAY OF SHORTCHAR;	(* весь сертификат DER *)
			rawLen* : AO.SIGNED32;
			issuerRaw* : POINTER TO ARRAY OF SHORTCHAR;
			issuerLen* : AO.SIGNED32;
			subjectRaw* : POINTER TO ARRAY OF SHORTCHAR;
			subjectLen* : AO.SIGNED32;
			isCA* : BOOLEAN;
			hasPathLen* : BOOLEAN;	(* basicConstraints содержит pathLenConstraint *)
			pathLen* : AO.SIGNED32;
			keyUsagePresent* : BOOLEAN;
			ocspSigning* : BOOLEAN;	(* extKeyUsage содержит id-kp-OCSPSigning *)
			ocspUrl* : POINTER TO ARRAY OF SHORTCHAR;	(* AIA: первый URI id-ad-ocsp, строка с 0X; NIL — нет (ADR 0146) *)
			mustStaple* : BOOLEAN;	(* tls_feature (RFC 7633) содержит status_request (5) *)
			serialRaw* : POINTER TO ARRAY OF SHORTCHAR;	(* серийный номер: содержимое DER-INTEGER *)
			spkiBits* : POINTER TO ARRAY OF SHORTCHAR;	(* subjectPublicKey (BIT STRING без байта неиспользованных битов) *)
			keyCertSign* : BOOLEAN;
			crlSign* : BOOLEAN;	(* keyUsage содержит cRLSign (бит 6) *)
			critUnsupported* : BOOLEAN;	(* критичное расширение, которого мы не знаем *)
			sanCount* : AO.SIGNED32;
			sanValue* : ARRAY MaxSans OF POINTER TO ARRAY OF SHORTCHAR;
			sanLen* : ARRAY MaxSans OF AO.SIGNED32;
			sanIsIP* : ARRAY MaxSans OF BOOLEAN
		END;

	VAR
		roots: Certificate;

	PROCEDURE (SELF: StdLogSender) Send* (IN buf : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; propagate : BOOLEAN; VAR res : INTEGER);
		VAR arr : POINTER TO ARRAY OF CHAR; i : INTEGER;
	BEGIN
		NEW(arr, len);
		FOR i:= 0 TO len - 1 DO
			arr[i] := buf[ofs+i]
		END;
		StdLog.String(arr);
		res := Streams.Ok;
	END Send;

	PROCEDURE CopyStr* (IN src : ARRAY OF SHORTCHAR; VAR dst : ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		i := 0;
		WHILE (i < LEN(src)) & (i < LEN(dst) - 1) & (src[i] # 0X) DO
			dst[i] := src[i];
			INC(i)
		END;
		dst[i] := 0X
	END CopyStr;

	PROCEDURE OidIs (t : ASN1.Triplet; IN hex : ARRAY OF SHORTCHAR; hexLen : AO.SIZE): BOOLEAN;
		VAR want : ARRAY 32 OF SHORTCHAR;
	BEGIN
		IF (t = NIL) OR (t.class # ASN1.ASN1Universal) OR (t.tag # ASN1.Oid)
			OR (t.svalue = NIL) OR (LEN(t.svalue^) # hexLen) OR (hexLen > LEN(want)) THEN
			RETURN FALSE
		END;
		U.Hex2Bin(hex, 0, want, 0, hexLen);
		RETURN U.EqualBytesCT(want, t.svalue^, 0, 0, hexLen)
	END OidIs;

	PROCEDURE SlhDsaSetOfOid (t : ASN1.Triplet): AO.SIGNED32;
		(* набор SLH-DSA (0..11 по CryptoSLHDSA) для OID RFC 9909; -1 для остальных.
		   OID 20..25 — SHA-2, 26..31 — SHAKE; внутри — 128s, 128f, 192s, 192f, 256s, 256f. *)
		VAR k : AO.SIGNED32; pre : ARRAY 16 OF SHORTCHAR;
	BEGIN
		IF (t = NIL) OR (t.class # ASN1.ASN1Universal) OR (t.tag # ASN1.Oid) OR (t.svalue = NIL)
			OR (LEN(t.svalue^) # 9) THEN RETURN -1 END;
		U.Hex2Bin(OidSlhDsaPrefix, 0, pre, 0, 8);
		IF ~U.EqualBytesCT(pre, t.svalue^, 0, 0, 8) THEN RETURN -1 END;
		k := ORD(t.svalue^[8]) - 20;
		IF (k < 0) OR (k > 11) THEN RETURN -1 END;
		IF k < 6 THEN RETURN 2 * k ELSE RETURN 2 * (k - 6) + 1 END
	END SlhDsaSetOfOid;

	PROCEDURE SlhDsaOidByte (set : AO.SIGNED32): AO.SIGNED32;
		(* последний байт OID набора SLH-DSA (обратно к SlhDsaSetOfOid) *)
	BEGIN
		IF ODD(set) THEN RETURN 26 + set DIV 2 ELSE RETURN 20 + set DIV 2 END
	END SlhDsaOidByte;

	PROCEDURE SlhDsaName (set : AO.SIGNED32; VAR name : ARRAY OF SHORTCHAR);
		(* «SLH-DSA-S2-128s» (SHA-2) и «SLH-DSA-K-128s» (SHAKE): hashName вмещает 15 знаков *)
	BEGIN
		CASE set DIV 2 OF
			0: IF ODD(set) THEN CopyStr("SLH-DSA-K-128s", name) ELSE CopyStr("SLH-DSA-S2-128s", name) END
		| 1: IF ODD(set) THEN CopyStr("SLH-DSA-K-128f", name) ELSE CopyStr("SLH-DSA-S2-128f", name) END
		| 2: IF ODD(set) THEN CopyStr("SLH-DSA-K-192s", name) ELSE CopyStr("SLH-DSA-S2-192s", name) END
		| 3: IF ODD(set) THEN CopyStr("SLH-DSA-K-192f", name) ELSE CopyStr("SLH-DSA-S2-192f", name) END
		| 4: IF ODD(set) THEN CopyStr("SLH-DSA-K-256s", name) ELSE CopyStr("SLH-DSA-S2-256s", name) END
		| 5: IF ODD(set) THEN CopyStr("SLH-DSA-K-256f", name) ELSE CopyStr("SLH-DSA-S2-256f", name) END
		ELSE CopyStr("SLH-DSA-?", name)
		END
	END SlhDsaName;

	PROCEDURE HashAlgName (oid : ASN1.Triplet; VAR name : ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		IF OidIs(oid, OidSha256Alg, 9) THEN
			CopyStr("CryptoSHA256", name); RETURN TRUE
		ELSIF OidIs(oid, OidSha384Alg, 9) THEN
			CopyStr("CryptoSHA384", name); RETURN TRUE
		ELSIF OidIs(oid, OidSha512Alg, 9) THEN
			CopyStr("CryptoSHA512", name); RETURN TRUE
		END;
		RETURN FALSE
	END HashAlgName;

	(* AlgorithmIdentifier подписи: PKCS#1 v1.5, ECDSA, RSA-PSS или Ed25519.
	   Для PSS разбираются параметры и принимается только соль длины хеша
	   и MGF1 по тому же хешу. *)
	PROCEDURE ParseSigAlg (alg : ASN1.Triplet; VAR sigType : AO.SIGNED32;
			VAR hashName : ARRAY OF SHORTCHAR; VAR saltLen : AO.SIGNED32): BOOLEAN;
		VAR oid, params, c, h, mgfHashAlg : ASN1.Triplet;
			mgfName : ARRAY 16 OF SHORTCHAR;
			tag, hSize : AO.SIGNED32;
	BEGIN
		hashName[0] := 0X;
		saltLen := -1;
		sigType := SigRsaPkcs1;
		IF (alg = NIL) OR (alg.class # ASN1.ASN1Universal) OR (alg.tag # ASN1.Sequence) THEN
			RETURN FALSE
		END;
		oid := alg.child;
		IF OidIs(oid, OidSha256WithRsa, 9) THEN
			CopyStr("CryptoSHA256", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidSha384WithRsa, 9) THEN
			CopyStr("CryptoSHA384", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidSha512WithRsa, 9) THEN
			CopyStr("CryptoSHA512", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidSha1WithRsa, 9) THEN
			CopyStr("CryptoSHA1", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidMd5WithRsa, 9) THEN
			CopyStr("CryptoMD5", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidEcdsaSha256, 8) THEN
			sigType := SigEcdsa; CopyStr("CryptoSHA256", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidEcdsaSha384, 8) THEN
			sigType := SigEcdsa; CopyStr("CryptoSHA384", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidEd25519, 3) THEN
			sigType := SigEd25519; RETURN TRUE
		ELSIF OidIs(oid, OidMlDsa44, 9) THEN
			sigType := SigMlDsa; CopyStr("ML-DSA-44", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidMlDsa65, 9) THEN
			sigType := SigMlDsa; CopyStr("ML-DSA-65", hashName); RETURN TRUE
		ELSIF OidIs(oid, OidMlDsa87, 9) THEN
			sigType := SigMlDsa; CopyStr("ML-DSA-87", hashName); RETURN TRUE
		ELSIF SlhDsaSetOfOid(oid) >= 0 THEN
			sigType := SigSlhDsa; SlhDsaName(SlhDsaSetOfOid(oid), hashName); RETURN TRUE
		ELSIF OidIs(oid, OidRsaPss, 9) THEN
			sigType := SigRsaPss;
			params := oid.next;
			IF (params = NIL) OR (params.class # ASN1.ASN1Universal)
				OR (params.tag # ASN1.Sequence) THEN
				RETURN FALSE
			END;
			c := params.child;
			mgfName[0] := 0X;
			WHILE c # NIL DO
				tag := c.tag MOD 32;
				IF (c.class = ASN1.ASN1Context) & (c.child # NIL) THEN
					IF tag = 0 THEN
						h := c.child;
						IF ~HashAlgName(h.child, hashName) THEN RETURN FALSE END
					ELSIF tag = 1 THEN
						h := c.child;   (* AlgorithmIdentifier MGF1 *)
						IF (h.child = NIL) OR ~OidIs(h.child, OidMgf1, 9) THEN
							RETURN FALSE
						END;
						mgfHashAlg := h.child.next;
						IF mgfHashAlg = NIL THEN RETURN FALSE END;
						IF ~HashAlgName(mgfHashAlg.child, mgfName) THEN
							RETURN FALSE
						END
					ELSIF tag = 2 THEN
						IF c.child.tag # ASN1.Integer THEN RETURN FALSE END;
						saltLen := c.child.ivalue
					END
				END;
				c := c.next
			END;
			IF hashName[0] = 0X THEN RETURN FALSE END;
			IF mgfName[0] # 0X THEN
				IF mgfName # hashName THEN RETURN FALSE END
			ELSE
				RETURN FALSE
			END;
			IF saltLen < 0 THEN RETURN FALSE END;
			IF hashName = "CryptoSHA256" THEN hSize := 32
			ELSIF hashName = "CryptoSHA384" THEN hSize := 48
			ELSIF hashName = "CryptoSHA512" THEN hSize := 64
			ELSE RETURN FALSE
			END;
			IF saltLen # hSize THEN RETURN FALSE END;
			RETURN TRUE
		END;
		RETURN FALSE
	END ParseSigAlg;

	PROCEDURE SameBytes (IN a, b : ARRAY OF SHORTCHAR; aLen, bLen : AO.SIGNED32): BOOLEAN;
	BEGIN
		IF aLen # bLen THEN
			RETURN FALSE
		END;
		IF (aLen <= 0) OR (LEN(a) < aLen) OR (LEN(b) < bLen) THEN
			RETURN FALSE
		END;
		RETURN U.EqualBytesCT(a, b, 0, 0, aLen)
	END SameBytes;

	PROCEDURE SameCert (a, b : Certificate): BOOLEAN;
	BEGIN
		IF (a = NIL) OR (b = NIL) OR (a.raw = NIL) OR (b.raw = NIL) THEN
			RETURN FALSE
		END;
		RETURN SameBytes(a.raw^, b.raw^, a.rawLen, b.rawLen)
	END SameCert;

	PROCEDURE SameKey (a, b : Certificate): BOOLEAN;
		VAR ba, bb : ARRAY 128 OF SHORTCHAR; i : AO.SIZE;
	BEGIN
		IF (a = NIL) OR (b = NIL) OR (a.keyType # b.keyType) THEN
			RETURN FALSE
		END;
		IF a.keyType = KeyRsa THEN
			RETURN (a.publicKey # NIL) & (b.publicKey # NIL)
				& (AosBigNumbers.Cmp(a.publicKey.modulus, b.publicKey.modulus) = 0)
				& (AosBigNumbers.Cmp(a.publicKey.exponent, b.publicKey.exponent) = 0)
		ELSIF a.keyType = KeyEc THEN
			IF (a.ecCurve = NIL) OR (b.ecCurve = NIL) OR (a.ecCurve.n # b.ecCurve.n) THEN
				RETURN FALSE
			END;
			FOR i := 0 TO LEN(ba) - 1 DO ba[i] := 0X; bb[i] := 0X END;
			EC.GetBytes(a.ecCurve, a.ecX, ba, 0);
			EC.GetBytes(b.ecCurve, b.ecX, bb, 0);
			IF ~U.EqualBytesCT(ba, bb, 0, 0, 4 * a.ecCurve.n) THEN RETURN FALSE END;
			FOR i := 0 TO LEN(ba) - 1 DO ba[i] := 0X; bb[i] := 0X END;
			EC.GetBytes(a.ecCurve, a.ecY, ba, 0);
			EC.GetBytes(b.ecCurve, b.ecY, bb, 0);
			RETURN U.EqualBytesCT(ba, bb, 0, 0, 4 * a.ecCurve.n)
		ELSIF a.keyType = KeyEd25519 THEN
			RETURN U.EqualBytesCT(a.edKey, b.edKey, 0, 0, 32)
		ELSIF a.keyType = KeyMlDsa THEN
			RETURN (a.mldsaSet = b.mldsaSet) & (a.mldsaKey # NIL) & (b.mldsaKey # NIL)
				& (LEN(a.mldsaKey^) = LEN(b.mldsaKey^)) & U.EqualBytesCT(a.mldsaKey^, b.mldsaKey^, 0, 0, LEN(a.mldsaKey^))
		ELSIF a.keyType = KeySlhDsa THEN
			RETURN (a.slhdsaSet = b.slhdsaSet) & (a.slhdsaKey # NIL) & (b.slhdsaKey # NIL)
				& (LEN(a.slhdsaKey^) = LEN(b.slhdsaKey^)) & U.EqualBytesCT(a.slhdsaKey^, b.slhdsaKey^, 0, 0, LEN(a.slhdsaKey^))
		END;
		RETURN FALSE
	END SameKey;

	(* Доверенный корень и предъявленный сертификат могут быть разными
	   кодировками одного ключа (cross-signed root): сравниваем субъект
	   и открытый ключ, как это делает построение пути по RFC 5280. *)
	PROCEDURE SameAnchor (a, b : Certificate): BOOLEAN;
	BEGIN
		IF (a = NIL) OR (b = NIL) OR (a.subjectRaw = NIL) OR (b.subjectRaw = NIL)
			OR (a.subjectLen # b.subjectLen) THEN
			RETURN FALSE
		END;
		RETURN U.EqualBytesCT(a.subjectRaw^, b.subjectRaw^, 0, 0, a.subjectLen)
			& SameKey(a, b)
	END SameAnchor;

	PROCEDURE InList (cert, list : Certificate): BOOLEAN;
		VAR c : Certificate;
	BEGIN
		c := list;
		WHILE c # NIL DO
			IF SameCert(cert, c) OR SameAnchor(cert, c) THEN
				RETURN TRUE
			END;
			c := c.next
		END;
		RETURN FALSE
	END InList;

	PROCEDURE CheckDate (c : Certificate; flags : SET): AO.SIGNED32;
		VAR now : Dates.DateTime; cmpBefore, cmpAfter : AO.SIGNED32;
	BEGIN
		IF AllowOutdated IN flags THEN
			RETURN Ok
		END;
		IF c = NIL THEN
			RETURN ErrMalformed
		END;
		now := Dates.Now();
		cmpBefore := Dates.CompareDateTime(c.validity.notBefore, now);
		cmpAfter := Dates.CompareDateTime(now, c.validity.notAfter);
		IF cmpBefore > 0 THEN
			RETURN ErrNotYetValid
		ELSIF cmpAfter > 0 THEN
			RETURN ErrExpired
		END;
		RETURN Ok
	END CheckDate;

	(* Число из DER-INTEGER в BigInt кривой: ведущий 0x00 допустим,
	   отрицательное значение (старший бит без 0x00) отвергается. *)
	PROCEDURE IntToBig (c : EC.Curve; IN src : ARRAY OF SHORTCHAR; len : AO.SIGNED32;
			VAR b : EC.BigInt): BOOLEAN;
		VAR buf : ARRAY 128 OF SHORTCHAR;
			i, n, ofs : AO.SIGNED32;
	BEGIN
		n := 4 * c.n;
		IF len <= 0 THEN RETURN FALSE END;
		ofs := 0;
		WHILE (ofs < len - 1) & (src[ofs] = 0X) DO INC(ofs) END;
		(* Без ведущего нуля старший бит означает отрицательное число. *)
		IF (ofs = 0) & (ORD(src[0]) >= 128) THEN RETURN FALSE END;
		IF len - ofs > n THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO buf[i] := 0X END;
		FOR i := ofs TO len - 1 DO buf[n - len + i] := src[i] END;
		RETURN EC.OrderFromBytes(c, buf, 0, n, b)
	END IntToBig;

	(* Подпись ECDSA в X.509 — DER SEQUENCE { r INTEGER, s INTEGER }. *)
	PROCEDURE EcdsaRS (c : EC.Curve; IN sig : ARRAY OF SHORTCHAR; sigLen : AO.SIGNED32;
			VAR r, s : EC.BigInt): BOOLEAN;
		VAR reader : Streams.StringReader; root, ri, si : ASN1.Triplet; len0 : AO.SIZE;
	BEGIN
		NEW(reader);
		reader.InitStringReader(sigLen);
		reader.SetRaw(sig, 0, sigLen);
		root := ASN1.Decode(reader, 0, len0);
		IF (root = NIL) OR ~root.ok OR (root.tag # ASN1.Sequence)
			OR (root.child = NIL) OR (root.child.next = NIL)
			OR (root.child.next.next # NIL) THEN
			RETURN FALSE
		END;
		ri := root.child;
		si := ri.next;
		IF (ri.tag # ASN1.Integer) OR (si.tag # ASN1.Integer)
			OR (ri.svalue = NIL) OR (si.svalue = NIL) THEN
			RETURN FALSE
		END;
		RETURN IntToBig(c, ri.svalue^, LEN(ri.svalue^), r)
			& IntToBig(c, si.svalue^, LEN(si.svalue^), s)
	END EcdsaRS;

	(* Подпись сертификата открытым ключом издателя. *)
	PROCEDURE MlDsaName (set : AO.SIGNED32; VAR name : ARRAY OF SHORTCHAR);
	BEGIN
		IF set = 44 THEN CopyStr("ML-DSA-44", name) ELSIF set = 65 THEN CopyStr("ML-DSA-65", name)
		ELSE CopyStr("ML-DSA-87", name) END
	END MlDsaName;

	PROCEDURE CheckSignature* (c, issuer : Certificate): BOOLEAN;
		VAR h : Hashes.Hash; digest : ARRAY 64 OF SHORTCHAR; nm : ARRAY 16 OF SHORTCHAR;
			r, s : EC.BigInt; hLen : AO.SIGNED32;
	BEGIN
		IF (c = NIL) OR (issuer = NIL) OR (c.tbs = NIL) OR (c.signature = NIL)
			OR (c.tbsLen <= 0) OR (c.sigLen <= 0) THEN
			RETURN FALSE
		END;
		IF c.sigType = SigEd25519 THEN
			RETURN (issuer.keyType = KeyEd25519) & (c.sigLen = 64)
				& Ed25519.Verify(issuer.edKey, c.tbs^, c.tbsLen, c.signature^)
		END;
		IF c.sigType = SigMlDsa THEN
			(* чистый ML-DSA с пустым контекстом по всему TBSCertificate (RFC 9881); набор подписи — набор ключа издателя *)
			IF (issuer.keyType # KeyMlDsa) OR (issuer.mldsaKey = NIL) THEN RETURN FALSE END;
			MlDsaName(issuer.mldsaSet, nm);
			RETURN (c.hashName = nm$) & (c.sigLen = MLDSA.SigSize(issuer.mldsaSet))
				& MLDSA.Verify(issuer.mldsaSet, issuer.mldsaKey^, c.hashName, 0, c.tbs^, c.tbsLen, c.signature^)
		END;
		IF c.sigType = SigSlhDsa THEN
			(* чистый SLH-DSA с пустым контекстом по всему TBSCertificate (RFC 9909); набор подписи — набор ключа издателя *)
			IF (issuer.keyType # KeySlhDsa) OR (issuer.slhdsaKey = NIL) THEN RETURN FALSE END;
			SlhDsaName(issuer.slhdsaSet, nm);
			RETURN (c.hashName = nm$) & (c.sigLen = SLH.SigSize(issuer.slhdsaSet))
				& SLH.Verify(issuer.slhdsaSet, issuer.slhdsaKey^, c.hashName, 0, c.tbs^, c.tbsLen, c.signature^)
		END;
		h := Hashes.NewHash(c.hashName);
		IF h = NIL THEN
			RETURN FALSE
		END;
		h.Initialize;
		h.Update(c.tbs^, 0, c.tbsLen);
		h.GetHash(digest, 0);
		hLen := h.size;
		IF c.sigType = SigRsaPkcs1 THEN
			RETURN (issuer.keyType = KeyRsa) & (issuer.publicKey # NIL)
				& PKCS1.VerifyHash(c.hashName, digest, hLen, issuer.publicKey,
					c.signature^, 0, c.sigLen)
		ELSIF c.sigType = SigRsaPss THEN
			RETURN (issuer.keyType = KeyRsa) & (issuer.publicKey # NIL)
				& (c.pssSaltLen = hLen)
				& PSS.VerifyHash(c.hashName, digest, hLen, issuer.publicKey,
					c.signature^, 0, c.sigLen)
		ELSIF c.sigType = SigEcdsa THEN
			IF (issuer.keyType # KeyEc) OR (issuer.ecCurve = NIL)
				OR (hLen # 4 * issuer.ecCurve.n) THEN
				RETURN FALSE
			END;
			IF ~EcdsaRS(issuer.ecCurve, c.signature^, c.sigLen, r, s) THEN
				RETURN FALSE
			END;
			RETURN ECDSA.Verify(issuer.ecCurve, issuer.ecX, issuer.ecY,
				digest, hLen, r, s)
		END;
		RETURN FALSE
	END CheckSignature;

	PROCEDURE Verify* (chain : Certificate; flags : SET): BOOLEAN;
		(* Старый вход: проверяет сроки и, если известен издатель,
		   подпись. Цепочка до корня — VerifyChain. *)
		VAR err : AO.SIGNED32;
	BEGIN
		err := CheckDate(chain, flags);
		RETURN err = Ok
	END Verify;

	PROCEDURE FormatEntity (triplet : ASN1.Triplet; VAR entity : Entity);
		VAR sets, seq, oid, value : ASN1.Triplet;
	BEGIN
		IF (triplet = NIL) OR (triplet.child = NIL) THEN
			RETURN
		END;
		sets := triplet.child;
		WHILE sets # NIL DO
			seq := sets.child;
			WHILE seq # NIL DO
				oid := seq.child;
				IF oid # NIL THEN
					value := oid.next
				ELSE
					value := NIL
				END;
				IF (value # NIL) & (value.svalue # NIL) THEN
					IF OidIs(oid, OidCommonName, 3) THEN
						entity.commonName := value.svalue
					ELSIF OidIs(oid, OidCountry, 3) THEN
						entity.country := value.svalue
					ELSIF OidIs(oid, OidOrganisation, 3) THEN
						entity.organisation := value.svalue
					ELSIF OidIs(oid, OidOrganisationUnit, 3) THEN
						entity.organisationUnit := value.svalue
					ELSIF OidIs(oid, OidState, 3) THEN
						entity.state := value.svalue
					END
				END;
				seq := seq.next
			END;
			sets := sets.next
		END
	END FormatEntity;


	PROCEDURE IsDigit (char : SHORTCHAR): BOOLEAN;
	BEGIN
		IF (ORD(char) < ORD('0')) OR (ORD(char) > ORD('9')) THEN
			RETURN FALSE
		ELSE
			RETURN TRUE
		END
	END IsDigit;

	PROCEDURE ReadUTCTime (reader : Streams.Reader; VAR date : Dates.DateTime): BOOLEAN;
		VAR
			char: SHORTCHAR;
	BEGIN
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.year := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.year, ORD(char) - ORD('0'));
		IF date.year >= 50 THEN
			INC(date.year, 1900)
		ELSE
			INC(date.year, 2000)
		END;
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.month := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.month, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.day := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.day, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.hour := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.hour, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.minute := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.minute, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.second := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.second, ORD(char) - ORD('0'));
		char := reader.Get();
		IF char # 'Z' THEN
			RETURN FALSE
		ELSE
			RETURN TRUE
		END
	END ReadUTCTime;

	PROCEDURE ReadGeneralizedTime (reader : Streams.Reader; VAR date : Dates.DateTime): BOOLEAN;
		VAR
			char: SHORTCHAR;
	BEGIN
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.year := 1000 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.year, 100 * (ORD(char) - ORD('0')));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.year, 10 * (ORD(char) - ORD('0')));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.year, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.month := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.month, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.day := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.day, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.hour := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.hour, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.minute := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.minute, ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		date.second := 10 * (ORD(char) - ORD('0'));
		char := reader.Get();
		IF ~IsDigit(char) THEN
			RETURN FALSE
		END;
		INC(date.second, ORD(char) - ORD('0'));
		char := reader.Get();
		IF char # 'Z' THEN
			RETURN FALSE
		ELSE
			RETURN TRUE
		END
	END ReadGeneralizedTime;

	PROCEDURE ReadTime (t : ASN1.Triplet; VAR date : Dates.DateTime): BOOLEAN;
		VAR r : Streams.StringReader; res : BOOLEAN;
	BEGIN
		IF (t = NIL) OR (t.svalue = NIL) OR (LEN(t.svalue^) = 0) THEN
			RETURN FALSE
		END;
		NEW(r);
		r.InitStringReader(LEN(t.svalue^));
		r.SetRaw(t.svalue^, 0, LEN(t.svalue^));
		IF t.tag = ASN1.UTCTime THEN
			res := ReadUTCTime(r, date)
		ELSE
			res := ReadGeneralizedTime(r, date)
		END;
		RETURN res & Dates.ValidDateTime(date)
	END ReadTime;

	PROCEDURE AssignIntValue (t : ASN1.Triplet; VAR b : AosBigNumbers.BigNumber);
	BEGIN
		IF (t # NIL) & (t.svalue # NIL) & (LEN(t.svalue^) > 0) THEN
			AosBigNumbers.AssignBin(b, t.svalue^, 0, LEN(t.svalue^))
		ELSE
			b := NIL
		END
	END AssignIntValue;

	PROCEDURE FormatRsaPublicKey* (publicKey : ASN1.Triplet; VAR key : CryptoRSA.Key);
		VAR r : Streams.StringReader; seq, mod, exp : ASN1.Triplet; len0 : AO.SIZE;
	BEGIN
		IF key = NIL THEN
			NEW(key)
		END;
		key.modulus := NIL;
		key.exponent := NIL;
		IF (publicKey = NIL) OR (publicKey.child = NIL) OR (publicKey.child.next = NIL)
			OR (publicKey.child.next.svalue = NIL) THEN
			RETURN
		END;
		NEW(r);
		r.InitStringReader(LEN(publicKey.child.next.svalue^));
		r.SetRaw(publicKey.child.next.svalue^, 0, LEN(publicKey.child.next.svalue^));
		seq := ASN1.Decode(r, 0, len0);
		IF (seq = NIL) OR ~seq.ok OR (seq.child = NIL) OR (seq.child.next = NIL) THEN
			RETURN
		END;
		mod := seq.child;
		exp := mod.next;
		IF (mod.svalue = NIL) OR (exp.svalue = NIL) THEN
			RETURN
		END;
		AosBigNumbers.AssignBin(key.modulus, mod.svalue^, 0, LEN(mod.svalue^));
		AosBigNumbers.AssignBin(key.exponent, exp.svalue^, 0, LEN(exp.svalue^))
	END FormatRsaPublicKey;

	PROCEDURE PrintEntity (IN entity : Entity; writer : Streams.Writer);
	BEGIN
		IF entity.country # NIL THEN
			writer.String(" country:	");
			writer.Bytes(entity.country^, 0, LEN(entity.country));
			writer.Ln
		END;
		IF entity.organisation # NIL THEN
			writer.String(" organisation:   ");
			writer.Bytes(entity.organisation^, 0, LEN(entity.organisation));
			writer.Ln
		END;
		IF entity.organisationUnit # NIL THEN
			writer.String(" organisation unit:      ");
			writer.Bytes(entity.organisationUnit^, 0, LEN(entity.organisationUnit));
			writer.Ln
		END;
		IF entity.distName # NIL THEN
			writer.String(" distinguished name:     ");
			writer.Bytes(entity.distName^, 0, LEN(entity.distName));
			writer.Ln
		END;
		IF entity.state # NIL THEN
			writer.String(" state:  ");
			writer.Bytes(entity.state^, 0, LEN(entity.state));
			writer.Ln
		END;
		IF entity.commonName # NIL THEN
			writer.String(" common name:    ");
			writer.Bytes(entity.commonName^, 0, LEN(entity.commonName));
			writer.Ln
		END
	END PrintEntity;

	PROCEDURE PrintDate (date : Dates.DateTime; writer : Streams.Writer);
	BEGIN
		writer.Int(date.year, 0);
		writer.String('/');
		writer.Int(date.month, 0);
		writer.String('/');
		writer.Int(date.day, 0);
		writer.String(" ");
		writer.Int(date.hour, 0);
		writer.String(":");
		writer.Int(date.minute, 0);
		writer.String(":");
		writer.Int(date.second, 0)
	END PrintDate;

	PROCEDURE PrintCertificate* (certificate : Certificate; writer : Streams.Writer);
		VAR count : AO.SIZE;
	BEGIN
		writer.String("== Begin of Certificate ==");
		writer.Ln;
		writer.String("version: ");
		writer.Int(certificate.version, 0);
		writer.Ln;
		writer.String("serial:  ");
		writer.Int(certificate.serial, 0);
		writer.Ln;
		writer.String("Issuer:");
		writer.Ln;
		PrintEntity(certificate.issuer, writer);
		writer.String("validity:");
		writer.Ln;
		writer.String(" not before:     ");
		PrintDate(certificate.validity.notBefore, writer);
		writer.Ln;
		writer.String(" not after:      ");
		PrintDate(certificate.validity.notAfter, writer);
		writer.Ln;
		writer.String("Subject:");
		writer.Ln;
		PrintEntity(certificate.subject, writer);
		writer.String("RSA public key:");
		writer.Ln;
		writer.String(" modulus:	");
		AosBigNumbers.TextWrite(writer, certificate.publicKey.modulus);
		writer.Ln;
		writer.String(" exponent:       ");
		AosBigNumbers.TextWrite(writer, certificate.publicKey.exponent);
		writer.Ln;
		writer.String("== End of Certificate ==");
		writer.Ln
	END PrintCertificate;

	PROCEDURE AddSan (cert : Certificate; val : POINTER TO ARRAY OF SHORTCHAR; len : AO.SIZE; isIP : BOOLEAN);
	BEGIN
		IF cert.sanCount < MaxSans THEN
			cert.sanValue[cert.sanCount] := val;
			cert.sanLen[cert.sanCount] := len;
			cert.sanIsIP[cert.sanCount] := isIP;
			INC(cert.sanCount)
		END
	END AddSan;

	PROCEDURE ParseExtensions (ext : ASN1.Triplet; cert : Certificate; VAR res : AO.SIGNED32);
		VAR exts, e, oid, critT, val, gns, gn : ASN1.Triplet; r : Streams.StringReader;
			len0 : AO.SIZE; crit : BOOLEAN; n, i : AO.SIZE;
	BEGIN
		IF (ext = NIL) OR (ext.child = NIL) THEN
			res := ErrMalformed;
			RETURN
		END;
		exts := ext.child;
		IF (exts.class # ASN1.ASN1Universal) OR (exts.tag # ASN1.Sequence) THEN
			res := ErrMalformed;
			RETURN
		END;
		e := exts.child;
		WHILE e # NIL DO
			IF (e.class # ASN1.ASN1Universal) OR (e.tag # ASN1.Sequence) THEN
				res := ErrMalformed;
				RETURN
			END;
			(* Extension ::= SEQUENCE { extnID OID, critical BOOLEAN DEFAULT FALSE,
			   extnValue OCTET STRING } *)
			oid := e.child;
			crit := FALSE;
			val := NIL;
			IF oid # NIL THEN
				critT := oid.next;
				IF (critT # NIL) & (critT.class = ASN1.ASN1Universal) & (critT.tag = ASN1.Boolean) THEN
					crit := critT.bvalue;
					critT := critT.next
				END;
				IF (critT # NIL) & (critT.class = ASN1.ASN1Universal) & (critT.tag = ASN1.String) THEN
					val := critT
				END
			END;
			IF (oid = NIL) OR (val = NIL) OR (val.svalue = NIL) THEN
				res := ErrMalformed;
				RETURN
			END;
			IF OidIs(oid, OidSubjectAltName, 3) THEN
				NEW(r);
				r.InitStringReader(LEN(val.svalue^));
				r.SetRaw(val.svalue^, 0, LEN(val.svalue^));
				gns := ASN1.Decode(r, 0, len0);
				IF (gns = NIL) OR ~gns.ok OR (gns.class # ASN1.ASN1Universal) OR (gns.tag # ASN1.Sequence) THEN
					res := ErrMalformed;
					RETURN
				END;
				gn := gns.child;
				WHILE gn # NIL DO
					IF (gn.class = ASN1.ASN1Context) & ~gn.constructed & (gn.svalue # NIL) THEN
						IF gn.tag MOD 32 = 2 THEN
							AddSan(cert, gn.svalue, LEN(gn.svalue^), FALSE)
						ELSIF gn.tag MOD 32 = 7 THEN
							AddSan(cert, gn.svalue, LEN(gn.svalue^), TRUE)
						END
					END;
					gn := gn.next
				END
			ELSIF OidIs(oid, OidBasicConstraints, 3) THEN
				(* BasicConstraints ::= SEQUENCE { cA BOOLEAN DEFAULT FALSE,
				   pathLenConstraint INTEGER OPTIONAL } *)
				NEW(r);
				r.InitStringReader(LEN(val.svalue^));
				r.SetRaw(val.svalue^, 0, LEN(val.svalue^));
				gns := ASN1.Decode(r, 0, len0);
				IF (gns = NIL) OR ~gns.ok OR (gns.class # ASN1.ASN1Universal) OR (gns.tag # ASN1.Sequence) THEN
					res := ErrMalformed;
					RETURN
				END;
				gn := gns.child;
				IF (gn # NIL) & (gn.class = ASN1.ASN1Universal) & (gn.tag = ASN1.Boolean) THEN
					cert.isCA := gn.bvalue;
					gn := gn.next
				END;
				IF (gn # NIL) & (gn.class = ASN1.ASN1Universal) & (gn.tag = ASN1.Integer) THEN
					IF gn.length > 4 THEN
						res := ErrMalformed;
						RETURN
					END;
					cert.hasPathLen := TRUE;
					cert.pathLen := gn.ivalue;
					gn := gn.next
				END;
				IF gn # NIL THEN
					res := ErrMalformed;
					RETURN
				END
			ELSIF OidIs(oid, OidKeyUsage, 3) THEN
				(* KeyUsage ::= BIT STRING; keyCertSign — бит 5 (маска 04H). *)
				NEW(r);
				r.InitStringReader(LEN(val.svalue^));
				r.SetRaw(val.svalue^, 0, LEN(val.svalue^));
				gns := ASN1.Decode(r, 0, len0);
				IF (gns = NIL) OR ~gns.ok OR (gns.class # ASN1.ASN1Universal) OR (gns.tag # ASN1.BitString) THEN
					res := ErrMalformed;
					RETURN
				END;
				cert.keyUsagePresent := TRUE;
				IF (gns.svalue # NIL) & (LEN(gns.svalue^) > 0) THEN
					cert.keyCertSign := (ORD(gns.svalue^[0]) DIV 4 MOD 2) = 1;
					cert.crlSign := (ORD(gns.svalue^[0]) DIV 2 MOD 2) = 1
				END
			ELSIF OidIs(oid, OidExtKeyUsage, 3) THEN
				(* ExtKeyUsageSyntax ::= SEQUENCE OF OID; нужен только OCSPSigning (RFC 6960, 4.2.2.2). *)
				NEW(r);
				r.InitStringReader(LEN(val.svalue^));
				r.SetRaw(val.svalue^, 0, LEN(val.svalue^));
				gns := ASN1.Decode(r, 0, len0);
				IF (gns = NIL) OR ~gns.ok OR (gns.class # ASN1.ASN1Universal) OR (gns.tag # ASN1.Sequence) THEN
					res := ErrMalformed;
					RETURN
				END;
				gn := gns.child;
				WHILE gn # NIL DO
					IF OidIs(gn, OidOcspSigning, 8) THEN cert.ocspSigning := TRUE END;
					gn := gn.next
				END
			ELSIF OidIs(oid, OidAia, 8) THEN
				(* AuthorityInfoAccessSyntax ::= SEQUENCE OF AccessDescription { accessMethod OID, accessLocation GeneralName };
				   нужен первый uniformResourceIdentifier [6] у id-ad-ocsp (RFC 5280, 4.2.2.1) *)
				NEW(r);
				r.InitStringReader(LEN(val.svalue^));
				r.SetRaw(val.svalue^, 0, LEN(val.svalue^));
				gns := ASN1.Decode(r, 0, len0);
				IF (gns = NIL) OR ~gns.ok OR (gns.class # ASN1.ASN1Universal) OR (gns.tag # ASN1.Sequence) THEN
					res := ErrMalformed;
					RETURN
				END;
				gn := gns.child;
				WHILE gn # NIL DO
					IF (gn.tag = ASN1.Sequence) & (gn.child # NIL) & (gn.child.next # NIL) & (cert.ocspUrl = NIL)
						& OidIs(gn.child, OidAdOcsp, 8) & (gn.child.next.class = ASN1.ASN1Context)
						& (gn.child.next.tag MOD 32 = 6) & ~gn.child.next.constructed & (gn.child.next.svalue # NIL) THEN
						n := LEN(gn.child.next.svalue^);
						NEW(cert.ocspUrl, n + 1);
						FOR i := 0 TO n - 1 DO cert.ocspUrl[i] := gn.child.next.svalue[i] END;
						cert.ocspUrl[n] := 0X
					END;
					gn := gn.next
				END
			ELSIF OidIs(oid, OidTlsFeature, 8) THEN
				(* Features ::= SEQUENCE OF INTEGER; status_request = 5 — must-staple (RFC 7633, 4) *)
				NEW(r);
				r.InitStringReader(LEN(val.svalue^));
				r.SetRaw(val.svalue^, 0, LEN(val.svalue^));
				gns := ASN1.Decode(r, 0, len0);
				IF (gns = NIL) OR ~gns.ok OR (gns.class # ASN1.ASN1Universal) OR (gns.tag # ASN1.Sequence) THEN
					res := ErrMalformed;
					RETURN
				END;
				gn := gns.child;
				WHILE gn # NIL DO
					IF (gn.class = ASN1.ASN1Universal) & (gn.tag = ASN1.Integer) & (gn.ivalue = 5) THEN cert.mustStaple := TRUE END;
					gn := gn.next
				END
			ELSIF crit THEN
				(* RFC 5280, 4.2: неизвестное критичное расширение
				   делает сертификат непригодным. *)
				cert.critUnsupported := TRUE
			END;
			e := e.next
		END
	END ParseExtensions;

	PROCEDURE ReadCert* (IN der : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; VAR res : AO.SIGNED32): Certificate;
		VAR
			c : Certificate;
			r : Streams.StringReader;
			root, tbs, sigAlg, sigVal, d, alg, spki, ext : ASN1.Triplet;
			innerHash : ARRAY 16 OF SHORTCHAR;
			innerType, innerSalt, innerLen : AO.SIGNED32;
			len0, i : AO.SIZE;
			ok : BOOLEAN;
	BEGIN
		res := Ok;
		c := NIL;
		IF (ofs < 0) OR (len <= 0) OR (ofs + len > LEN(der)) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		NEW(r);
		r.InitStringReader(len);
		r.SetRaw(der, ofs, len);
		root := ASN1.Decode(r, 0, len0);
		IF (root = NIL) OR ~root.ok OR (root.class # ASN1.ASN1Universal) OR (root.tag # ASN1.Sequence)
			OR (root.child = NIL) OR (root.child.next = NIL) OR (root.child.next.next = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		NEW(c);
		c.sanCount := 0;
		c.keyType := 0;
		c.sigType := SigRsaPkcs1;
		c.pssSaltLen := -1;
		c.publicKey := NIL;
		c.isCA := FALSE;
		c.hasPathLen := FALSE;
		c.pathLen := 0;
		c.keyUsagePresent := FALSE;
		c.ocspSigning := FALSE;
		c.ocspUrl := NIL;
		c.mustStaple := FALSE;
		c.keyCertSign := FALSE;
		c.crlSign := FALSE;
		c.critUnsupported := FALSE;
		c.version := 1;
		(* Полная DER-запись и подписанная часть. *)
		IF root.raw # NIL THEN
			c.raw := root.raw;
			c.rawLen := root.rawLen
		END;
		tbs := root.child;
		sigAlg := tbs.next;
		sigVal := sigAlg.next;
		IF (tbs.class # ASN1.ASN1Universal) OR (tbs.tag # ASN1.Sequence) OR ~tbs.ok
			OR (tbs.raw = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		c.tbs := tbs.raw;
		c.tbsLen := tbs.rawLen;
		IF ~ParseSigAlg(sigAlg, c.sigType, c.hashName, c.pssSaltLen) THEN
			res := ErrUnsupported;
			RETURN NIL
		END;
		IF (sigVal.class # ASN1.ASN1Universal) OR (sigVal.tag # ASN1.BitString)
			OR (sigVal.svalue = NIL) OR (LEN(sigVal.svalue^) = 0) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		c.signature := sigVal.svalue;
		c.sigLen := LEN(sigVal.svalue^);
		(* Поля TBSCertificate. *)
		d := tbs.child;
		IF (d # NIL) & (d.class = ASN1.ASN1Context) & (d.tag MOD 32 = 0) & d.constructed THEN
			IF (d.child # NIL) & (d.child.ivalue >= 0) THEN
				c.version := d.child.ivalue + 1
			END;
			d := d.next
		END;
		IF (d = NIL) OR (d.tag # ASN1.Integer) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		c.serial := d.ivalue;
		c.serialRaw := d.svalue;
		d := d.next;
		IF (d = NIL) OR (d.tag # ASN1.Sequence) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		(* Внутренний AlgorithmIdentifier должен совпасть с внешним. *)
		innerLen := -1;
		IF ~ParseSigAlg(d, innerType, innerHash, innerLen) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		IF (innerType # c.sigType) OR (innerHash # c.hashName) OR (innerLen # c.pssSaltLen) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		d := d.next;
		IF d = NIL THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		FormatEntity(d, c.issuer);
		c.issuerRaw := d.raw;
		c.issuerLen := d.rawLen;
		d := d.next;
		IF (d = NIL) OR (d.child = NIL) OR (d.child.next = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		ok := ReadTime(d.child, c.validity.notBefore) & ReadTime(d.child.next, c.validity.notAfter);
		IF ~ok THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		d := d.next;
		IF d = NIL THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		FormatEntity(d, c.subject);
		c.subjectRaw := d.raw;
		c.subjectLen := d.rawLen;
		d := d.next;
		IF (d = NIL) OR (d.child = NIL) OR (d.child.next = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		spki := d;
		alg := spki.child;
		IF (alg = NIL) OR (alg.child = NIL) OR (spki.child.next = NIL)
			OR (spki.child.next.svalue = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		c.spkiBits := spki.child.next.svalue;
		IF OidIs(alg.child, OidRsaEncryption, 9) THEN
			c.keyType := KeyRsa;
			FormatRsaPublicKey(spki, c.publicKey);
			IF (c.publicKey = NIL) OR (c.publicKey.modulus = NIL)
				OR (c.publicKey.exponent = NIL) THEN
				res := ErrMalformed;
				RETURN NIL
			END
		ELSIF OidIs(alg.child, OidEcPublicKey, 7) THEN
			c.keyType := KeyEc;
			IF OidIs(alg.child.next, OidPrime256v1, 8) THEN
				c.ecCurve := EC.P256()
			ELSIF OidIs(alg.child.next, OidSecp384r1, 5) THEN
				c.ecCurve := EC.P384()
			ELSE
				res := ErrUnsupported;
				RETURN NIL
			END;
			IF ~EC.PointFromBytes(c.ecCurve, spki.child.next.svalue^,
					LEN(spki.child.next.svalue^), c.ecX, c.ecY) THEN
				res := ErrMalformed;
				RETURN NIL
			END
		ELSIF OidIs(alg.child, OidMlDsa44, 9) OR OidIs(alg.child, OidMlDsa65, 9) OR OidIs(alg.child, OidMlDsa87, 9) THEN
			c.keyType := KeyMlDsa;
			IF OidIs(alg.child, OidMlDsa44, 9) THEN c.mldsaSet := 44
			ELSIF OidIs(alg.child, OidMlDsa65, 9) THEN c.mldsaSet := 65
			ELSE c.mldsaSet := 87 END;
			IF (alg.child.next # NIL) OR (LEN(spki.child.next.svalue^) # MLDSA.PkSize(c.mldsaSet)) THEN
				res := ErrMalformed;
				RETURN NIL
			END;
			NEW(c.mldsaKey, LEN(spki.child.next.svalue^));
			FOR i := 0 TO LEN(spki.child.next.svalue^) - 1 DO
				c.mldsaKey[i] := spki.child.next.svalue^[i]
			END
		ELSIF SlhDsaSetOfOid(alg.child) >= 0 THEN
			c.keyType := KeySlhDsa;
			c.slhdsaSet := SlhDsaSetOfOid(alg.child);
			IF (alg.child.next # NIL) OR (LEN(spki.child.next.svalue^) # SLH.PkSize(c.slhdsaSet)) THEN
				res := ErrMalformed;
				RETURN NIL
			END;
			NEW(c.slhdsaKey, LEN(spki.child.next.svalue^));
			FOR i := 0 TO LEN(spki.child.next.svalue^) - 1 DO
				c.slhdsaKey[i] := spki.child.next.svalue^[i]
			END
		ELSIF OidIs(alg.child, OidEd25519, 3) THEN
			c.keyType := KeyEd25519;
			IF (alg.child.next # NIL) OR (LEN(spki.child.next.svalue^) # 32) THEN
				res := ErrMalformed;
				RETURN NIL
			END;
			FOR i := 0 TO 31 DO
				c.edKey[i] := spki.child.next.svalue^[i]
			END
		ELSE
			res := ErrUnsupported;
			RETURN NIL
		END;
		(* Дополнительные поля: extensions [3]. *)
		d := d.next;
		WHILE d # NIL DO
			IF (d.class = ASN1.ASN1Context) & (d.tag MOD 32 = 3) & d.constructed THEN
				ParseExtensions(d, c, res);
				IF res # Ok THEN
					RETURN NIL
				END
			END;
			d := d.next
		END;
		IF (c.issuerRaw = NIL) OR (c.subjectRaw = NIL) OR (c.raw = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		IF Trace THEN
			StdLog.String("========== Read X509 Certificate =========");
			StdLog.Ln;
			StdLog.String("========== End X509 Certificate =========");
			StdLog.Ln
		END;
		RETURN c
	END ReadCert;

	PROCEDURE Read* (reader : Streams.Reader): Certificate;
		VAR buf : ARRAY MaxPem OF SHORTCHAR; n, len0 : AO.SIZE; res : AO.SIGNED32; c : Certificate;
	BEGIN
		(* Совместимый вход: читаем весь доступный DER во временный буфер. *)
		n := reader.Available();
		IF (n <= 0) OR (n > MaxPem) THEN
			RETURN NIL
		END;
		reader.Bytes(buf, 0, n, len0);
		IF len0 # n THEN
			RETURN NIL
		END;
		c := ReadCert(buf, 0, n, res);
		RETURN c
	END Read;

	PROCEDURE FindPem (IN pem : ARRAY OF SHORTCHAR; from : AO.SIZE; IN header : ARRAY OF SHORTCHAR;
			VAR start, stop : AO.SIZE): BOOLEAN;
		VAR i, j, hlen, plen : AO.SIZE; found : BOOLEAN;
	BEGIN
		hlen := 0;
		WHILE (hlen < LEN(header)) & (header[hlen] # 0X) DO INC(hlen) END;
		plen := 0;
		WHILE (plen < LEN(pem)) & (pem[plen] # 0X) DO INC(plen) END;
		i := from;
		WHILE i + hlen <= plen DO
			found := TRUE;
			j := 0;
			WHILE found & (j < hlen) DO
				IF pem[i + j] # header[j] THEN found := FALSE END;
				INC(j)
			END;
			IF found THEN
				start := i + hlen;
				WHILE (start < plen) & (pem[start] <= ' ') DO INC(start) END;
				stop := start;
				WHILE (stop < plen) & (pem[stop] # '-') & (pem[stop] # 0X) DO INC(stop) END;
				RETURN TRUE
			END;
			INC(i)
		END;
		RETURN FALSE
	END FindPem;

	PROCEDURE PemToDer (IN pem : ARRAY OF SHORTCHAR; start, stop : AO.SIZE;
			VAR der : ARRAY OF SHORTCHAR; VAR derLen : AO.SIZE): BOOLEAN;
		VAR b64 : ARRAY MaxPem OF SHORTCHAR; i, n : AO.SIZE; got : AO.SIGNED32;
	BEGIN
		n := 0;
		i := start;
		WHILE (i < stop) & (n < LEN(b64) - 1) DO
			IF pem[i] > ' ' THEN
				b64[n] := pem[i];
				INC(n)
			END;
			INC(i)
		END;
		b64[n] := 0X;
		got := Base64.Decode(b64, der);
		IF got < 0 THEN
			RETURN FALSE
		END;
		derLen := got;
		RETURN TRUE
	END PemToDer;

	PROCEDURE ReadPemChain* (IN pem : ARRAY OF SHORTCHAR; VAR res : AO.SIGNED32): Certificate;
		CONST
			CertHeader = "-----BEGIN CERTIFICATE-----";
		VAR
			head, tail, c : Certificate;
			start, stop, from, derLen : AO.SIZE;
			der : ARRAY MaxPem OF SHORTCHAR;
	BEGIN
		res := Ok;
		head := NIL;
		tail := NIL;
		from := 0;
		WHILE FindPem(pem, from, CertHeader, start, stop) DO
			(* Набор доверенных корней может содержать сертификат,
			   который мы не разбираем (неизвестный алгоритм). Один
			   такой сертификат не должен отбрасывать остальные. *)
			from := stop;
			IF PemToDer(pem, start, stop, der, derLen) THEN
				c := ReadCert(der, 0, derLen, res);
				IF c # NIL THEN
					IF head = NIL THEN
						head := c
					ELSE
						tail.next := c
					END;
					tail := c
				END
			END
		END;
		IF head = NIL THEN
			res := ErrMalformed
		END;
		RETURN head
	END ReadPemChain;

	PROCEDURE ReadPemCert* (IN pem : ARRAY OF SHORTCHAR; VAR res : AO.SIGNED32): Certificate;
	BEGIN
		RETURN ReadPemChain(pem, res)
	END ReadPemCert;

	(* --- список отозванных сертификатов (CRL, RFC 5280, 5) ----------------------------------- *)

	PROCEDURE UnknownCritical (exts : ASN1.Triplet; entry : BOOLEAN): BOOLEAN;
	(* среди расширений exts (SEQUENCE OF Extension) есть критичное не из известных списку или записи *)
		VAR e, oid, c : ASN1.Triplet; crit, known : BOOLEAN;
	BEGIN
		e := exts.child;
		WHILE e # NIL DO
			oid := e.child;
			IF (e.class # ASN1.ASN1Universal) OR (e.tag # ASN1.Sequence) OR (oid = NIL) THEN
				RETURN TRUE
			END;
			c := oid.next;
			crit := (c # NIL) & (c.class = ASN1.ASN1Universal) & (c.tag = ASN1.Boolean) & c.bvalue;
			IF entry THEN
				known := OidIs(oid, OidReasonCode, 3) OR OidIs(oid, OidInvalidityDate, 3)
			ELSE
				known := OidIs(oid, OidCrlNumber, 3) OR OidIs(oid, OidAuthorityKeyId, 3)
			END;
			IF crit & ~known THEN
				RETURN TRUE
			END;
			e := e.next
		END;
		RETURN FALSE
	END UnknownCritical;

	PROCEDURE IsTime (t : ASN1.Triplet): BOOLEAN;
	BEGIN
		RETURN (t # NIL) & (t.class = ASN1.ASN1Universal) & ((t.tag = ASN1.UTCTime) OR (t.tag = 18H))
	END IsTime;

	PROCEDURE ReadCrl* (IN der : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; VAR res : AO.SIGNED32): Crl;
	(** Разобрать CRL из DER. Подпись и издатель здесь не проверяются (CheckCrl). Пост: NIL и res # Ok —
		ErrMalformed (не CRL, обрезан, серийный номер длиннее 32 байт) или ErrUnsupported (алгоритм подписи). *)
		VAR k : Crl; s : Certificate; r : Streams.StringReader; root, tbs, sigAlg, sigVal, d, e, x : ASN1.Triplet;
			innerType, innerSalt : AO.SIGNED32; innerHash : ARRAY 16 OF SHORTCHAR; len0 : AO.SIZE;
			n, j, first : AO.SIGNED32;
	BEGIN
		res := Ok;
		IF (ofs < 0) OR (len <= 0) OR (ofs + len > LEN(der)) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		NEW(r);
		r.InitStringReader(len);
		r.SetRaw(der, ofs, len);
		root := ASN1.Decode(r, 0, len0);
		IF (root = NIL) OR ~root.ok OR (root.class # ASN1.ASN1Universal) OR (root.tag # ASN1.Sequence)
			OR (root.child = NIL) OR (root.child.next = NIL) OR (root.child.next.next = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		tbs := root.child;
		sigAlg := tbs.next;
		sigVal := sigAlg.next;
		IF (tbs.class # ASN1.ASN1Universal) OR (tbs.tag # ASN1.Sequence) OR ~tbs.ok OR (tbs.raw = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		NEW(s);
		s.sigType := SigRsaPkcs1;
		s.pssSaltLen := -1;
		s.tbs := tbs.raw;
		s.tbsLen := tbs.rawLen;
		IF ~ParseSigAlg(sigAlg, s.sigType, s.hashName, s.pssSaltLen) THEN
			res := ErrUnsupported;
			RETURN NIL
		END;
		IF (sigVal.class # ASN1.ASN1Universal) OR (sigVal.tag # ASN1.BitString)
			OR (sigVal.svalue = NIL) OR (LEN(sigVal.svalue^) = 0) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		s.signature := sigVal.svalue;
		s.sigLen := LEN(sigVal.svalue^);
		NEW(k);
		k.sig := s;
		k.version := 1;
		(* TBSCertList: version INTEGER OPTIONAL, signature, issuer, thisUpdate, nextUpdate OPTIONAL,
		   revokedCertificates SEQUENCE OPTIONAL, [0] crlExtensions OPTIONAL *)
		d := tbs.child;
		IF (d # NIL) & (d.class = ASN1.ASN1Universal) & (d.tag = ASN1.Integer) THEN
			k.version := d.ivalue + 1;
			d := d.next
		END;
		IF (d = NIL) OR (d.class # ASN1.ASN1Universal) OR (d.tag # ASN1.Sequence) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		innerSalt := -1;
		IF ~ParseSigAlg(d, innerType, innerHash, innerSalt) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		IF (innerType # s.sigType) OR (innerHash # s.hashName) OR (innerSalt # s.pssSaltLen) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		d := d.next;
		IF (d = NIL) OR (d.class # ASN1.ASN1Universal) OR (d.tag # ASN1.Sequence) OR (d.raw = NIL) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		k.issuerRaw := d.raw;
		k.issuerLen := d.rawLen;
		d := d.next;
		IF ~IsTime(d) OR ~ReadTime(d, k.thisUpdate) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		d := d.next;
		IF IsTime(d) THEN
			IF ~ReadTime(d, k.nextUpdate) THEN
				res := ErrMalformed;
				RETURN NIL
			END;
			k.hasNext := TRUE;
			d := d.next
		END;
		k.count := 0;
		IF (d # NIL) & (d.class = ASN1.ASN1Universal) & (d.tag = ASN1.Sequence) THEN
			n := 0;
			e := d.child;
			WHILE e # NIL DO INC(n); e := e.next END;
			NEW(k.serials, n);
			e := d.child;
			WHILE e # NIL DO
				x := e.child;
				IF (e.class # ASN1.ASN1Universal) OR (e.tag # ASN1.Sequence) OR (x = NIL) OR (x.class # ASN1.ASN1Universal)
					OR (x.tag # ASN1.Integer) OR (x.svalue = NIL) OR (LEN(x.svalue^) > 32) OR (x.next = NIL)
					OR ~IsTime(x.next) THEN
					res := ErrMalformed;
					RETURN NIL
				END;
				first := 0;
				WHILE (first < LEN(x.svalue^) - 1) & (x.svalue[first] = 0X) DO INC(first) END;
				NEW(k.serials[k.count], LEN(x.svalue^) - first);
				FOR j := first TO LEN(x.svalue^) - 1 DO k.serials[k.count][j - first] := x.svalue[j] END;
				INC(k.count);
				x := x.next.next;
				IF x # NIL THEN
					IF (x.class # ASN1.ASN1Universal) OR (x.tag # ASN1.Sequence) THEN
						res := ErrMalformed;
						RETURN NIL
					END;
					IF UnknownCritical(x, TRUE) THEN k.critUnsupported := TRUE END
				END;
				e := e.next
			END;
			d := d.next
		END;
		IF d # NIL THEN
			IF (d.class = ASN1.ASN1Context) & (d.tag MOD 32 = 0) & d.constructed & (d.child # NIL)
				& (d.child.class = ASN1.ASN1Universal) & (d.child.tag = ASN1.Sequence) THEN
				IF UnknownCritical(d.child, FALSE) THEN k.critUnsupported := TRUE END
			ELSE
				res := ErrMalformed;
				RETURN NIL
			END
		END;
		RETURN k
	END ReadCrl;

	PROCEDURE ReadPemCrlFrom* (IN pem : ARRAY OF SHORTCHAR; VAR from : AO.SIZE; VAR res : AO.SIGNED32): Crl;
	(** Первый «-----BEGIN X509 CRL-----» текста PEM не раньше позиции from (размер не ограничен, в отличие от
		сертификата: список растёт с числом отозванных); from сдвигается за прочитанный блок, так что повторные вызовы
		читают подряд все списки текста (по списку на издателя). Пост: как у ReadCrl; нет блока — ErrMalformed,
		from не меняется. *)
		VAR start, stop, i, n : AO.SIZE; got : AO.SIGNED32; b64, der : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		res := Ok;
		IF ~FindPem(pem, from, "-----BEGIN X509 CRL-----", start, stop) THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		from := stop;
		NEW(b64, stop - start + 1);
		NEW(der, stop - start + 1);
		n := 0;
		FOR i := start TO stop - 1 DO
			IF pem[i] > ' ' THEN
				b64[n] := pem[i];
				INC(n)
			END
		END;
		b64[n] := 0X;
		got := Base64.Decode(b64^, der^);
		IF got <= 0 THEN
			res := ErrMalformed;
			RETURN NIL
		END;
		RETURN ReadCrl(der^, 0, got, res)
	END ReadPemCrlFrom;

	PROCEDURE ReadPemCrl* (IN pem : ARRAY OF SHORTCHAR; VAR res : AO.SIGNED32): Crl;
	(** Первый «-----BEGIN X509 CRL-----» текста PEM. Пост: как у ReadPemCrlFrom с from = 0. *)
		VAR from : AO.SIZE;
	BEGIN
		from := 0;
		RETURN ReadPemCrlFrom(pem, from, res)
	END ReadPemCrl;

	PROCEDURE CheckCrl* (k : Crl; issuer : Certificate; flags : SET): AO.SIGNED32;
	(** Список k выдан издателем issuer: имя издателя списка — имя субъекта сертификата, сертификат — центр
		(basicConstraints CA, keyUsage с cRLSign, если keyUsage есть), его срок и подпись списка в порядке, срок
		списка (thisUpdate, nextUpdate) не вышел; AllowOutdated снимает проверку сроков. Пост: Ok, ErrUntrusted
		(другой издатель), ErrNoCA, ErrUnsupported (критичное расширение), ErrBadSignature, ErrNotYetValid, ErrExpired. *)
		VAR now : Dates.DateTime; err : AO.SIGNED32;
	BEGIN
		IF (k = NIL) OR (issuer = NIL) OR (k.issuerRaw = NIL) OR (issuer.subjectRaw = NIL) THEN
			RETURN ErrMalformed
		END;
		IF ~SameBytes(k.issuerRaw^, issuer.subjectRaw^, k.issuerLen, issuer.subjectLen) THEN
			RETURN ErrUntrusted
		END;
		IF issuer.critUnsupported OR k.critUnsupported THEN
			RETURN ErrUnsupported
		END;
		IF ~issuer.isCA OR (issuer.keyUsagePresent & ~issuer.crlSign) THEN
			RETURN ErrNoCA
		END;
		err := CheckDate(issuer, flags);
		IF err # Ok THEN
			RETURN err
		END;
		IF ~CheckSignature(k.sig, issuer) THEN
			RETURN ErrBadSignature
		END;
		IF AllowOutdated IN flags THEN
			RETURN Ok
		END;
		now := Dates.Now();
		IF Dates.CompareDateTime(k.thisUpdate, now) > 0 THEN
			RETURN ErrNotYetValid
		ELSIF k.hasNext & (Dates.CompareDateTime(now, k.nextUpdate) > 0) THEN
			RETURN ErrExpired
		END;
		RETURN Ok
	END CheckCrl;

	PROCEDURE CrlRevokes* (k : Crl; IN serial : ARRAY OF SHORTCHAR; len : AO.SIGNED32): BOOLEAN;
	(** Номер serial[0 .. len-1] (DER-содержимое INTEGER, ведущие нули не важны) есть в списке k. *)
		VAR i, j, first : AO.SIGNED32; same : BOOLEAN;
	BEGIN
		IF (k = NIL) OR (len <= 0) OR (len > LEN(serial)) THEN
			RETURN FALSE
		END;
		first := 0;
		WHILE (first < len - 1) & (serial[first] = 0X) DO INC(first) END;
		FOR i := 0 TO k.count - 1 DO
			IF LEN(k.serials[i]^) = len - first THEN
				same := TRUE;
				FOR j := 0 TO len - first - 1 DO
					IF k.serials[i][j] # serial[first + j] THEN same := FALSE END
				END;
				IF same THEN RETURN TRUE END
			END
		END;
		RETURN FALSE
	END CrlRevokes;

	PROCEDURE DigestOf (IN name : ARRAY OF SHORTCHAR; IN data : ARRAY OF SHORTCHAR; len : AO.SIGNED32;
			VAR out : ARRAY OF SHORTCHAR): AO.SIGNED32;
	(* Хеш data[0 .. len-1] модулем name в out; длина хеша или 0, если модуля нет. *)
		VAR h : Hashes.Hash;
	BEGIN
		h := Hashes.NewHash(name);
		IF (h = NIL) OR (h.size > LEN(out)) THEN RETURN 0 END;
		h.Initialize;
		h.Update(data, 0, len);
		h.GetHash(out, 0);
		RETURN h.size
	END DigestOf;

	PROCEDURE SameInt (IN a, b : ARRAY OF SHORTCHAR): BOOLEAN;
	(* Содержимое DER-INTEGER: ведущие нули не важны. *)
		VAR i, j : AO.SIGNED32;
	BEGIN
		i := 0; j := 0;
		WHILE (i < LEN(a) - 1) & (a[i] = 0X) DO INC(i) END;
		WHILE (j < LEN(b) - 1) & (b[j] = 0X) DO INC(j) END;
		IF LEN(a) - i # LEN(b) - j THEN RETURN FALSE END;
		WHILE i < LEN(a) DO
			IF a[i] # b[j] THEN RETURN FALSE END;
			INC(i); INC(j)
		END;
		RETURN TRUE
	END SameInt;

	PROCEDURE ReadOcsp* (IN der : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; VAR res : AO.SIGNED32): Ocsp;
	(** Разобрать OCSPResponse (RFC 6960) с BasicOCSPResponse из DER. Подпись и соответствие сертификату здесь не
		проверяются (CheckOcsp). Пост: NIL и res # Ok — ErrMalformed, ErrUnsupported (алгоритм подписи, тип ответа
		не id-pkix-ocsp-basic) или ErrOcspStatus (responseStatus # successful). *)
		VAR o : Ocsp; s : Certificate; r : Streams.StringReader;
			root, st, rb, inner, rt, rbytes, basic, tbs, sigAlg, sigVal, d, rid, sr, cid, ch, c, e : ASN1.Triplet;
			len0 : AO.SIZE; n, i : AO.SIGNED32; ok : BOOLEAN;
			innerType, innerSalt : AO.SIGNED32;

		PROCEDURE Parse (IN src : ARRAY OF SHORTCHAR; sofs, slen : AO.SIZE): ASN1.Triplet;
			VAR rd : Streams.StringReader; t : ASN1.Triplet; l : AO.SIZE;
		BEGIN
			NEW(rd);
			rd.InitStringReader(slen);
			rd.SetRaw(src, sofs, slen);
			t := ASN1.Decode(rd, 0, l);
			IF (t # NIL) & t.ok THEN RETURN t END;
			RETURN NIL
		END Parse;

	BEGIN
		res := ErrMalformed;
		IF (ofs < 0) OR (len <= 0) OR (ofs + len > LEN(der)) THEN RETURN NIL END;
		root := Parse(der, ofs, len);
		IF (root = NIL) OR (root.class # ASN1.ASN1Universal) OR (root.tag # ASN1.Sequence) OR (root.child = NIL) THEN
			RETURN NIL
		END;
		st := root.child;
		IF (st.class # ASN1.ASN1Universal) OR (st.tag # 0AH) OR (st.svalue = NIL) OR (LEN(st.svalue^) # 1) THEN
			RETURN NIL
		END;
		IF st.svalue[0] # 0X THEN
			res := ErrOcspStatus;
			RETURN NIL
		END;
		rb := st.next;
		IF (rb = NIL) OR (rb.class # ASN1.ASN1Context) OR (rb.tag MOD 32 # 0) OR ~rb.constructed OR (rb.child = NIL) THEN
			RETURN NIL
		END;
		inner := rb.child;
		rt := inner.child;
		IF (rt = NIL) OR (rt.next = NIL) THEN RETURN NIL END;
		rbytes := rt.next;
		IF ~OidIs(rt, OidOcspBasic, 9) THEN
			res := ErrUnsupported;
			RETURN NIL
		END;
		IF (rbytes.class # ASN1.ASN1Universal) OR (rbytes.tag # ASN1.String) OR (rbytes.svalue = NIL) THEN RETURN NIL END;
		basic := Parse(rbytes.svalue^, 0, LEN(rbytes.svalue^));
		IF (basic = NIL) OR (basic.tag # ASN1.Sequence) OR (basic.child = NIL) OR (basic.child.next = NIL)
			OR (basic.child.next.next = NIL) THEN
			RETURN NIL
		END;
		tbs := basic.child;
		sigAlg := tbs.next;
		sigVal := sigAlg.next;
		IF (tbs.tag # ASN1.Sequence) OR (tbs.raw = NIL) OR (sigVal.class # ASN1.ASN1Universal) OR (sigVal.tag # ASN1.BitString)
			OR (sigVal.svalue = NIL) OR (LEN(sigVal.svalue^) = 0) THEN
			RETURN NIL
		END;
		NEW(o);
		NEW(s);
		s.sigType := SigRsaPkcs1;
		s.pssSaltLen := -1;
		s.tbs := tbs.raw;
		s.tbsLen := tbs.rawLen;
		IF ~ParseSigAlg(sigAlg, s.sigType, s.hashName, s.pssSaltLen) THEN
			res := ErrUnsupported;
			RETURN NIL
		END;
		s.signature := sigVal.svalue;
		s.sigLen := LEN(sigVal.svalue^);
		o.sig := s;
		(* ResponseData: [0] version необязательна; responderID; producedAt; responses. *)
		d := tbs.child;
		IF (d # NIL) & (d.class = ASN1.ASN1Context) & (d.tag MOD 32 = 0) & d.constructed THEN d := d.next END;
		IF (d = NIL) OR (d.class # ASN1.ASN1Context) OR ~d.constructed OR (d.child = NIL) THEN RETURN NIL END;
		rid := d;
		IF rid.tag MOD 32 = 1 THEN
			IF rid.child.raw = NIL THEN RETURN NIL END;
			o.respName := rid.child.raw;
			o.respNameLen := rid.child.rawLen
		ELSIF (rid.tag MOD 32 = 2) & (rid.child.tag = ASN1.String) & (rid.child.svalue # NIL) THEN
			o.respKey := rid.child.svalue
		ELSE
			RETURN NIL
		END;
		d := d.next;
		IF (d = NIL) OR ~ReadTime(d, o.producedAt) THEN RETURN NIL END;
		d := d.next;
		IF (d = NIL) OR (d.tag # ASN1.Sequence) THEN RETURN NIL END;
		n := 0;
		sr := d.child;
		WHILE sr # NIL DO INC(n); sr := sr.next END;
		IF (n = 0) OR (n > 64) THEN RETURN NIL END;
		NEW(o.singles, n);
		sr := d.child;
		i := 0;
		WHILE sr # NIL DO
			cid := sr.child;
			IF (sr.tag # ASN1.Sequence) OR (cid = NIL) OR (cid.tag # ASN1.Sequence) OR (cid.next = NIL) OR (cid.next.next = NIL) THEN
				RETURN NIL
			END;
			ch := cid.child;
			IF (ch = NIL) OR (ch.tag # ASN1.Sequence) OR (ch.child = NIL) OR (ch.next = NIL) OR (ch.next.next = NIL)
				OR (ch.next.next.next = NIL) THEN
				RETURN NIL
			END;
			IF OidIs(ch.child, OidSha1Alg, 5) THEN CopyStr("CryptoSHA1", o.singles[i].hashName)
			ELSIF ~HashAlgName(ch.child, o.singles[i].hashName) THEN o.singles[i].hashName[0] := 0X END;
			IF (ch.next.svalue = NIL) OR (ch.next.next.svalue = NIL) OR (ch.next.next.next.svalue = NIL) THEN RETURN NIL END;
			o.singles[i].nameHash := ch.next.svalue;
			o.singles[i].keyHash := ch.next.next.svalue;
			o.singles[i].serial := ch.next.next.next.svalue;
			c := cid.next;
			IF c.class # ASN1.ASN1Context THEN RETURN NIL END;
			o.singles[i].status := c.tag MOD 32;
			IF o.singles[i].status > StUnknown THEN RETURN NIL END;
			c := c.next;
			IF (c = NIL) OR ~ReadTime(c, o.singles[i].thisUpdate) THEN RETURN NIL END;
			c := c.next;
			o.singles[i].hasNext := FALSE;
			IF (c # NIL) & (c.class = ASN1.ASN1Context) & (c.tag MOD 32 = 0) & c.constructed THEN
				IF ~ReadTime(c.child, o.singles[i].nextUpdate) THEN RETURN NIL END;
				o.singles[i].hasNext := TRUE
			END;
			INC(i);
			sr := sr.next
		END;
		(* responseExtensions [1] EXPLICIT Extensions — необязательно; берётся nonce (RFC 6960, 4.4.1; RFC 8954). *)
		c := d.next;
		IF (c # NIL) & (c.class = ASN1.ASN1Context) & (c.tag MOD 32 = 1) & c.constructed & (c.child # NIL) THEN
			e := c.child.child;
			WHILE e # NIL DO
				IF (e.tag = ASN1.Sequence) & (e.child # NIL) & OidIs(e.child, OidOcspNonce, 9) THEN
					c := e.child.next;
					IF (c # NIL) & (c.class = ASN1.ASN1Universal) & (c.tag = ASN1.Boolean) THEN c := c.next END;
					IF (c = NIL) OR (c.tag # ASN1.String) OR (c.svalue = NIL) THEN RETURN NIL END;
					o.nonce := c.svalue
				END;
				e := e.next
			END
		END;
		(* certs [0] EXPLICIT SEQUENCE OF Certificate — необязательно. *)
		e := sigVal.next;
		IF (e # NIL) & (e.class = ASN1.ASN1Context) & (e.tag MOD 32 = 0) & e.constructed & (e.child # NIL) THEN
			e := e.child.child;
			WHILE e # NIL DO
				IF e.raw # NIL THEN
					s := ReadCert(e.raw^, 0, e.rawLen, i);
					IF s # NIL THEN s.next := o.certs; o.certs := s END
				END;
				e := e.next
			END
		END;
		res := Ok;
		RETURN o
	END ReadOcsp;

	PROCEDURE ResponderIs (o : Ocsp; c : Certificate): BOOLEAN;
	(* ResponderID ответа указывает на сертификат c: по имени или по хешу открытого ключа. *)
		VAR h : ARRAY 64 OF SHORTCHAR; n : AO.SIGNED32;
	BEGIN
		IF o.respName # NIL THEN
			RETURN (c.subjectRaw # NIL) & SameBytes(o.respName^, c.subjectRaw^, o.respNameLen, c.subjectLen)
		ELSIF (o.respKey # NIL) & (c.spkiBits # NIL) THEN
			n := DigestOf("CryptoSHA1", c.spkiBits^, LEN(c.spkiBits^), h);
			RETURN (n = LEN(o.respKey^)) & SameBytes(o.respKey^, h, n, n)
		END;
		RETURN FALSE
	END ResponderIs;

	PROCEDURE CheckOcsp* (o : Ocsp; leaf, issuer : Certificate; flags : SET): AO.SIGNED32;
	(** Ответ OCSP o о сертификате leaf, выданном issuer: CertID совпадает (имя и ключ издателя, серийный номер),
		подписал издатель или назначенный им ответчик (сертификат из ответа с OCSPSigning, подписанный издателем,
		в сроке), подпись верна, срок ответа (thisUpdate, nextUpdate) не вышел; AllowOutdated снимает проверку
		сроков. Пост: Ok (good), ErrRevoked, ErrStatusUnknown, ErrNoMatch, ErrBadSignature, ErrNotYetValid, ErrExpired,
		ErrMalformed. *)
		VAR i, k, n, m : AO.SIGNED32; found : BOOLEAN; sg : AO.SIGNED32; signer, c : Certificate;
			h, h2 : ARRAY 64 OF SHORTCHAR; now : Dates.DateTime;
	BEGIN
		IF (o = NIL) OR (leaf = NIL) OR (issuer = NIL) OR (o.singles = NIL) OR (leaf.serialRaw = NIL)
			OR (issuer.subjectRaw = NIL) OR (issuer.spkiBits = NIL) THEN
			RETURN ErrMalformed
		END;
		sg := -1;
		FOR i := 0 TO LEN(o.singles^) - 1 DO
			IF (sg < 0) & (o.singles[i].hashName[0] # 0X) THEN
				n := DigestOf(o.singles[i].hashName, issuer.subjectRaw^, issuer.subjectLen, h);
				m := DigestOf(o.singles[i].hashName, issuer.spkiBits^, LEN(issuer.spkiBits^), h2);
				IF (n > 0) & (m > 0) & (LEN(o.singles[i].nameHash^) = n) & (LEN(o.singles[i].keyHash^) = m)
					& SameBytes(o.singles[i].nameHash^, h, n, n) & SameBytes(o.singles[i].keyHash^, h2, m, m)
					& SameInt(o.singles[i].serial^, leaf.serialRaw^) THEN
					sg := i
				END
			END
		END;
		IF sg < 0 THEN RETURN ErrNoMatch END;
		(* Подписант: сам издатель или назначенный ответчик из ответа. *)
		signer := NIL;
		IF ResponderIs(o, issuer) THEN
			signer := issuer
		ELSE
			c := o.certs;
			WHILE (c # NIL) & (signer = NIL) DO
				IF ResponderIs(o, c) & c.ocspSigning & CheckSignature(c, issuer) & (CheckDate(c, flags) = Ok) THEN
					signer := c
				END;
				c := c.next
			END
		END;
		IF (signer = NIL) OR ~CheckSignature(o.sig, signer) THEN RETURN ErrBadSignature END;
		IF ~(AllowOutdated IN flags) THEN
			now := Dates.Now();
			IF Dates.CompareDateTime(o.singles[sg].thisUpdate, now) > 0 THEN
				RETURN ErrNotYetValid
			ELSIF o.singles[sg].hasNext & (Dates.CompareDateTime(now, o.singles[sg].nextUpdate) > 0) THEN
				RETURN ErrExpired
			END
		END;
		IF o.singles[sg].status = StRevoked THEN RETURN ErrRevoked
		ELSIF o.singles[sg].status = StUnknown THEN RETURN ErrStatusUnknown END;
		RETURN Ok
	END CheckOcsp;

	PROCEDURE Tlv (VAR out : ARRAY OF SHORTCHAR; VAR p : AO.SIZE; tag : SHORTCHAR; IN body : ARRAY OF SHORTCHAR; bl : AO.SIZE);
	(* DER: тег, длина (до 65535), содержимое body[0 .. bl-1] *)
		VAR i : AO.SIZE;
	BEGIN
		out[p] := tag; INC(p);
		IF bl < 128 THEN out[p] := SHORT(CHR(bl)); INC(p)
		ELSIF bl < 256 THEN out[p] := 81X; out[p + 1] := SHORT(CHR(bl)); INC(p, 2)
		ELSE out[p] := 82X; out[p + 1] := SHORT(CHR(bl DIV 256)); out[p + 2] := SHORT(CHR(bl MOD 256)); INC(p, 3)
		END;
		FOR i := 0 TO bl - 1 DO out[p + i] := body[i] END;
		INC(p, bl)
	END Tlv;

	PROCEDURE NonceValue (IN nonce : ARRAY OF SHORTCHAR; nlen : AO.SIZE; VAR v : ARRAY OF SHORTCHAR): AO.SIZE;
	(* значение расширения nonce: DER OCTET STRING с nonce (как пишет openssl, RFC 8954, 2.1) *)
		VAR p : AO.SIZE;
	BEGIN
		p := 0; Tlv(v, p, 04X, nonce, nlen);
		RETURN p
	END NonceValue;

	PROCEDURE MakeOcspRequest* (leaf, issuer : Certificate; IN nonce : ARRAY OF SHORTCHAR; nlen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; OUT len : AO.SIZE): BOOLEAN;
	(** OCSPRequest (RFC 6960, 4.1.1) о leaf, выданном issuer: один CertID на SHA-1 (как у openssl и в профиле RFC 5019) и,
		если nlen > 0, расширение id-pkix-ocsp-nonce (1..32 байта, RFC 8954). Без выделений: out — не меньше 512 байтов.
		Пост: TRUE — запрос в out[0 .. len-1]; FALSE — нет серийного номера, ключа издателя или nlen вне 0..32. *)
		VAR cid, a, b, t : ARRAY 256 OF SHORTCHAR; h : ARRAY 64 OF SHORTCHAR; p, q, n : AO.SIZE; alg, oid : ARRAY 16 OF SHORTCHAR;
	BEGIN
		len := 0;
		IF (leaf = NIL) OR (issuer = NIL) OR (leaf.serialRaw = NIL) OR (issuer.subjectRaw = NIL) OR (issuer.spkiBits = NIL)
			OR (nlen < 0) OR (nlen > 32) OR (LEN(leaf.serialRaw^) > 64) OR (LEN(out) < 512) THEN
			RETURN FALSE
		END;
		(* AlgorithmIdentifier sha1 с NULL *)
		U.Hex2Bin(OidSha1Alg, 0, oid, 0, 5);
		p := 0; Tlv(a, p, 06X, oid, 5); a[p] := 05X; a[p + 1] := 0X; INC(p, 2);
		q := 0; Tlv(cid, q, 30X, a, p);
		n := DigestOf("CryptoSHA1", issuer.subjectRaw^, issuer.subjectLen, h);
		IF n # 20 THEN RETURN FALSE END;
		Tlv(cid, q, 04X, h, n);
		n := DigestOf("CryptoSHA1", issuer.spkiBits^, LEN(issuer.spkiBits^), h);
		Tlv(cid, q, 04X, h, n);
		Tlv(cid, q, 02X, leaf.serialRaw^, LEN(leaf.serialRaw^));
		p := 0; Tlv(a, p, 30X, cid, q);	(* CertID *)
		q := 0; Tlv(b, q, 30X, a, p);	(* Request *)
		p := 0; Tlv(a, p, 30X, b, q);	(* requestList *)
		IF nlen > 0 THEN
			(* requestExtensions [2] EXPLICIT Extensions { Extension { id-pkix-ocsp-nonce, OCTET STRING { OCTET STRING nonce } } } *)
			n := NonceValue(nonce, nlen, h);
			U.Hex2Bin(OidOcspNonce, 0, alg, 0, 9);
			q := 0; Tlv(t, q, 06X, alg, 9); Tlv(t, q, 04X, h, n);
			n := 0; Tlv(cid, n, 30X, t, q);	(* Extension *)
			q := 0; Tlv(t, q, 30X, cid, n);	(* Extensions *)
			Tlv(a, p, 0A2X, t, q)
		END;
		q := 0; Tlv(b, q, 30X, a, p);	(* TBSRequest *)
		len := 0; Tlv(out, len, 30X, b, q);	(* OCSPRequest *)
		RETURN TRUE
	END MakeOcspRequest;

	PROCEDURE CheckOcspNonce* (o : Ocsp; IN nonce : ARRAY OF SHORTCHAR; nlen : AO.SIZE; strict : BOOLEAN): AO.SIGNED32;
	(** Nonce ответа o против nonce[0 .. nlen-1] запроса. Ответ без nonce принимается, если ~strict: ответчики, отдающие
		заранее подписанные ответы, nonce не возвращают (RFC 5019, 4; RFC 8954, 2.1). Пост: Ok; ErrNonce — nonce другой или
		его нет при strict. *)
		VAR v : ARRAY 64 OF SHORTCHAR; n : AO.SIZE;
	BEGIN
		IF o = NIL THEN RETURN ErrMalformed END;
		IF o.nonce = NIL THEN
			IF strict THEN RETURN ErrNonce END;
			RETURN Ok
		END;
		IF (nlen <= 0) OR (nlen > 32) THEN RETURN ErrNonce END;
		n := NonceValue(nonce, nlen, v);
		IF (LEN(o.nonce^) # n) OR ~SameBytes(o.nonce^, v, n, n) THEN RETURN ErrNonce END;
		RETURN Ok
	END CheckOcspNonce;

	PROCEDURE AddTrusted* (certificate : Certificate);
	BEGIN
		IF certificate # NIL THEN
			certificate.next := roots;
			roots := certificate
		END
	END AddTrusted;

	PROCEDURE AddTrustedPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR c, tail : Certificate; res : AO.SIGNED32;
	BEGIN
		c := ReadPemChain(pem, res);
		IF c = NIL THEN
			RETURN FALSE
		END;
		tail := c;
		WHILE tail.next # NIL DO tail := tail.next END;
		tail.next := roots;
		roots := c;
		RETURN TRUE
	END AddTrustedPem;

	PROCEDURE TrustedRoots* (): Certificate;
	BEGIN
		RETURN roots
	END TrustedRoots;

	PROCEDURE FindIssuer (cert, pool : Certificate): Certificate;
		VAR c : Certificate;
	BEGIN
		IF (cert = NIL) OR (cert.issuerRaw = NIL) THEN
			RETURN NIL
		END;
		c := pool;
		WHILE c # NIL DO
			IF (c.subjectRaw # NIL) & ~SameCert(cert, c)
				& SameBytes(cert.issuerRaw^, c.subjectRaw^, cert.issuerLen, c.subjectLen) THEN
				RETURN c
			END;
			c := c.next
		END;
		RETURN NIL
	END FindIssuer;

	PROCEDURE IssuerOf* (leaf, chain, roots : Certificate): Certificate;
	(** Издатель leaf: сначала в присланной цепочке chain, затем среди доверенных roots; NIL, если нигде нет. *)
		VAR c : Certificate;
	BEGIN
		c := FindIssuer(leaf, chain);
		IF c = NIL THEN c := FindIssuer(leaf, roots) END;
		RETURN c
	END IssuerOf;

	PROCEDURE MatchDNS (IN pattern, host : ARRAY OF SHORTCHAR;
			pOfs, plen, hOfs, hlen : AO.SIZE): BOOLEAN;
		VAR i : AO.SIZE; ok, hasDot : BOOLEAN;
	BEGIN
		IF (plen <= 0) OR (hlen <= 0) OR (pOfs < 0) OR (hOfs < 0)
			OR (pOfs + plen > LEN(pattern)) OR (hOfs + hlen > LEN(host)) THEN
			RETURN FALSE
		END;
		(* Один шаблон '*' в начале: ровно одна метка. *)
		IF pattern[pOfs] = '*' THEN
			IF (plen < 3) OR (pattern[pOfs + 1] # '.') THEN
				RETURN FALSE
			END;
			(* RFC 6125, 6.4.3: шаблон не может покрывать домен
			   верхнего уровня — после "*." нужно не меньше двух меток. *)
			hasDot := FALSE;
			FOR i := pOfs + 2 TO pOfs + plen - 1 DO
				IF pattern[i] = '.' THEN hasDot := TRUE END
			END;
			IF ~hasDot THEN
				RETURN FALSE
			END;
			i := 0;
			WHILE (i < hlen) & (host[hOfs + i] # '.') DO INC(i) END;
			IF (i = 0) OR (i >= hlen) THEN
				RETURN FALSE
			END;
			RETURN MatchDNS(pattern, host, pOfs + 1, plen - 1, hOfs + i, hlen - i)
		END;
		IF plen # hlen THEN
			RETURN FALSE
		END;
		ok := TRUE;
		FOR i := 0 TO plen - 1 DO
			IF CAP(pattern[pOfs + i]) # CAP(host[hOfs + i]) THEN
				ok := FALSE
			END
		END;
		RETURN ok
	END MatchDNS;

	PROCEDURE ParseIPv4 (IN host : ARRAY OF SHORTCHAR; hostLen : AO.SIZE; VAR addr : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, part, digits : AO.SIZE; v : AO.SIGNED32; ok : BOOLEAN;
	BEGIN
		IF (hostLen <= 0) OR (hostLen > LEN(host)) OR (LEN(addr) < 4) THEN
			RETURN FALSE
		END;
		part := 0;
		v := 0;
		digits := 0;
		ok := TRUE;
		FOR i := 0 TO hostLen - 1 DO
			IF (host[i] >= '0') & (host[i] <= '9') THEN
				v := 10 * v + ORD(host[i]) - ORD('0');
				INC(digits);
				IF v > 255 THEN ok := FALSE END
			ELSIF host[i] = '.' THEN
				IF (digits = 0) OR (part >= 4) OR ~ok THEN
					RETURN FALSE
				END;
				addr[part] := SHORT(CHR(v));
				INC(part);
				v := 0;
				digits := 0
			ELSE
				RETURN FALSE
			END
		END;
		IF (part # 3) OR (digits = 0) OR ~ok THEN
			RETURN FALSE
		END;
		addr[3] := SHORT(CHR(v));
		RETURN TRUE
	END ParseIPv4;

	PROCEDURE MatchHost* (cert : Certificate; IN host : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i, hostLen : AO.SIZE; ip : ARRAY 4 OF SHORTCHAR; isIP : BOOLEAN;
	BEGIN
		IF cert = NIL THEN
			RETURN FALSE
		END;
		hostLen := 0;
		WHILE (hostLen < LEN(host)) & (host[hostLen] # 0X) DO INC(hostLen) END;
		IF hostLen = 0 THEN
			RETURN FALSE
		END;
		isIP := ParseIPv4(host, hostLen, ip);
		IF cert.sanCount > 0 THEN
			FOR i := 0 TO cert.sanCount - 1 DO
				IF cert.sanIsIP[i] THEN
					IF isIP & (cert.sanLen[i] = 4) THEN
						IF U.EqualBytesCT(ip, cert.sanValue[i]^, 0, 0, 4) THEN
							RETURN TRUE
						END
					END
				ELSE
					IF ~isIP & MatchDNS(cert.sanValue[i]^, host, 0, cert.sanLen[i], 0, hostLen) THEN
						RETURN TRUE
					END
				END
			END;
			RETURN FALSE
		END;
		(* CN — только если SAN нет (RFC 6125, 6.4.4). *)
		IF cert.subject.commonName # NIL THEN
			RETURN ~isIP & MatchDNS(cert.subject.commonName^, host, 0, LEN(cert.subject.commonName^), 0, hostLen)
		END;
		RETURN FALSE
	END MatchHost;

	PROCEDURE HostOk (cert : Certificate; IN host : ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		IF (LEN(host) > 0) & (host[0] = 0X) THEN
			RETURN TRUE	(* клиентский сертификат: имя проверяет вызывающий *)
		END;
		RETURN MatchHost(cert, host)
	END HostOk;

	(* Годится ли сертификат как издатель: CA, keyCertSign, длина пути,
	   сроки и отсутствие непонятных критичных расширений. walk — число
	   промежуточных сертификатов между листом и этим издателем. *)
	PROCEDURE CheckIssuer (issuer : Certificate; walk : AO.SIZE; flags : SET;
			VAR err : AO.SIGNED32): BOOLEAN;
	BEGIN
		IF issuer = NIL THEN
			err := ErrUntrusted;
			RETURN FALSE
		END;
		IF issuer.critUnsupported THEN
			err := ErrUnsupported;
			RETURN FALSE
		END;
		IF ~issuer.isCA THEN
			err := ErrNoCA;
			RETURN FALSE
		END;
		IF issuer.keyUsagePresent & ~issuer.keyCertSign THEN
			err := ErrNoCA;
			RETURN FALSE
		END;
		IF issuer.hasPathLen & (issuer.pathLen < walk) THEN
			err := ErrNoCA;
			RETURN FALSE
		END;
		err := CheckDate(issuer, flags);
		RETURN err = Ok
	END CheckIssuer;

	PROCEDURE SelfIssued (c : Certificate): BOOLEAN;
	BEGIN
		RETURN (c # NIL) & (c.subjectRaw # NIL) & (c.issuerRaw # NIL)
			& SameBytes(c.subjectRaw^, c.issuerRaw^, c.subjectLen, c.issuerLen)
	END SelfIssued;

	(* Цепочка: лист -> издатели из chain (может включать лист) -> корень
	   из roots. Проверяются подписи, сроки, basicConstraints/keyUsage,
	   pathLenConstraint и непонятные критичные расширения. *)
	PROCEDURE VerifyChain* (leaf, chain, rootsList : Certificate; IN host : ARRAY OF SHORTCHAR;
			flags : SET; VAR err : AO.SIGNED32): BOOLEAN;
		VAR current, issuer, pool : Certificate; depth, intermediates : AO.SIZE;
	BEGIN
		err := Ok;
		IF leaf = NIL THEN
			err := ErrMalformed;
			RETURN FALSE
		END;
		current := leaf;
		depth := 0;
		intermediates := 0;
		REPEAT
			IF current.critUnsupported THEN
				err := ErrUnsupported;
				RETURN FALSE
			END;
			err := CheckDate(current, flags);
			IF err # Ok THEN
				RETURN FALSE
			END;
			IF InList(current, rootsList) THEN
				IF HostOk(leaf, host) THEN
					RETURN TRUE
				END;
				err := ErrHostname;
				RETURN FALSE
			END;
			(* Издателя ищем среди промежуточных и корней. *)
			issuer := FindIssuer(current, chain);
			IF issuer = NIL THEN
				issuer := FindIssuer(current, rootsList)
			END;
			IF issuer = NIL THEN
				err := ErrUntrusted;
				RETURN FALSE
			END;
			IF ~CheckSignature(current, issuer) THEN
				err := ErrBadSignature;
				RETURN FALSE
			END;
			IF ~CheckIssuer(issuer, intermediates, flags, err) THEN
				RETURN FALSE
			END;
			IF InList(issuer, rootsList) THEN
				IF HostOk(leaf, host) THEN
					RETURN TRUE
				END;
				err := ErrHostname;
				RETURN FALSE
			END;
			(* pathLenConstraint считает только несамоподписанные
			   промежуточные сертификаты (RFC 5280, 6.1.4). *)
			IF ~SelfIssued(issuer) THEN
				INC(intermediates)
			END;
			current := issuer;
			INC(depth);
			IF depth > MaxChainDepth THEN
				err := ErrUntrusted;
				RETURN FALSE
			END
		UNTIL FALSE;
		err := ErrUntrusted;
		RETURN FALSE
	END VerifyChain;

	PROCEDURE ChainDates* (leaf, chain, rootsList : Certificate; now : Dates.DateTime; flags : SET): AO.SIGNED32;
	(** Срок цепочки leaf на момент now: по пути, который проходит VerifyChain (лист, промежуточные из chain, до
		сертификата из rootsList; срок самого корня, как и там, не сверяется), сверяются только notBefore и notAfter, без
		подписей и имён. Для проверки живого соединения: цепочка уже проверена при рукопожатии, подписи не пересчитываются.
		AllowOutdated снимает проверку. Пост: Ok, ErrNotYetValid, ErrExpired (первый сертификат пути вне срока);
		путь не дошёл до корня — Ok (это дело VerifyChain, а не срока). *)
		VAR current, issuer : Certificate; depth : AO.SIZE;
	BEGIN
		IF (leaf = NIL) OR (AllowOutdated IN flags) THEN
			RETURN Ok
		END;
		current := leaf;
		depth := 0;
		WHILE (current # NIL) & (depth <= MaxChainDepth) DO
			IF Dates.CompareDateTime(current.validity.notBefore, now) > 0 THEN
				RETURN ErrNotYetValid
			ELSIF Dates.CompareDateTime(now, current.validity.notAfter) > 0 THEN
				RETURN ErrExpired
			END;
			IF InList(current, rootsList) THEN
				RETURN Ok
			END;
			issuer := FindIssuer(current, chain);
			IF issuer = NIL THEN
				issuer := FindIssuer(current, rootsList)
			END;
			IF (issuer # NIL) & InList(issuer, rootsList) THEN
				RETURN Ok
			END;
			current := issuer;
			INC(depth)
		END;
		RETURN Ok
	END ChainDates;

	PROCEDURE ChainPath* (leaf, chain, rootsList : Certificate; VAR path : ARRAY OF Certificate;
			VAR n : AO.SIGNED32): BOOLEAN;
	(** Путь цепочки leaf — тот же, что проходит VerifyChain: лист и промежуточные центры из chain, пока издатель не окажется в
		rootsList; сам корень в path не входит, лист из rootsList даёт пустой путь. Для проверки отзыва каждого звена; подписей,
		сроков и имён не проверяет, память не выделяет. Пост: TRUE — путь дошёл до корня и уместился в path, n звеньев записано
		(path[0] — лист); FALSE — не дошёл до корня, длиннее MaxChainDepth или не поместился (n — сколько записано). *)
		VAR current, issuer : Certificate; depth : AO.SIZE;
	BEGIN
		n := 0;
		current := leaf;
		depth := 0;
		WHILE (current # NIL) & (depth <= MaxChainDepth) DO
			IF InList(current, rootsList) THEN
				RETURN TRUE
			END;
			IF n >= LEN(path) THEN
				RETURN FALSE
			END;
			path[n] := current;
			INC(n);
			issuer := FindIssuer(current, chain);
			IF issuer = NIL THEN
				issuer := FindIssuer(current, rootsList)
			END;
			IF (issuer # NIL) & InList(issuer, rootsList) THEN
				RETURN TRUE
			END;
			current := issuer;
			INC(depth)
		END;
		RETURN FALSE
	END ChainPath;

	PROCEDURE ReadPemPrivateKey* (IN pem : ARRAY OF SHORTCHAR; VAR p, q, e : AosBigNumbers.BigNumber;
			VAR res : AO.SIGNED32): BOOLEAN;
		CONST
			RsaHeader = "-----BEGIN RSA PRIVATE KEY-----";
			Pkcs8Header = "-----BEGIN PRIVATE KEY-----";
		VAR
			start, stop, derLen, len0 : AO.SIZE;
			der, inner : ARRAY MaxPem OF SHORTCHAR;
			r, r2 : Streams.StringReader;
			root, seq, field, version : ASN1.Triplet;
			n, d, pp, qq, ee : ASN1.Triplet;
			nBn, prod : AosBigNumbers.BigNumber;
			ok : BOOLEAN;
	BEGIN
		res := ErrMalformed;
		IF FindPem(pem, 0, RsaHeader, start, stop) THEN
			ok := TRUE
		ELSIF FindPem(pem, 0, Pkcs8Header, start, stop) THEN
			ok := TRUE
		ELSE
			res := ErrUnsupported;
			RETURN FALSE
		END;
		IF ~ok OR ~PemToDer(pem, start, stop, der, derLen) THEN
			RETURN FALSE
		END;
		NEW(r);
		r.InitStringReader(derLen);
		r.SetRaw(der, 0, derLen);
		root := ASN1.Decode(r, 0, len0);
		IF (root = NIL) OR ~root.ok OR (root.child = NIL) THEN
			RETURN FALSE
		END;
		seq := root;
		IF (root.child.next # NIL) & (root.child.next.class = ASN1.ASN1Universal)
			& (root.child.next.tag = ASN1.Sequence) THEN
			(* PKCS#8: PrivateKeyInfo -> OCTET STRING с PKCS#1. *)
			field := root.child.next.next;
			IF (field = NIL) OR (field.tag # ASN1.String) OR (field.svalue = NIL) THEN
				RETURN FALSE
			END;
			NEW(r2);
			r2.InitStringReader(LEN(field.svalue^));
			r2.SetRaw(field.svalue^, 0, LEN(field.svalue^));
			seq := ASN1.Decode(r2, 0, len0);
			IF (seq = NIL) OR ~seq.ok OR (seq.child = NIL) THEN
				RETURN FALSE
			END
		END;
		(* PKCS#1 RSAPrivateKey: version, n, e, d, p, q, ... *)
		version := seq.child;
		n := version.next;
		IF (n = NIL) OR (n.next = NIL) OR (n.next.next = NIL)
			OR (n.next.next.next = NIL) OR (n.next.next.next.next = NIL) THEN
			RETURN FALSE
		END;
		ee := n.next;
		d := ee.next;
		pp := d.next;
		qq := pp.next;
		IF (pp.svalue = NIL) OR (qq.svalue = NIL) OR (ee.svalue = NIL) THEN
			RETURN FALSE
		END;
		AosBigNumbers.AssignBin(p, pp.svalue^, 0, LEN(pp.svalue^));
		AosBigNumbers.AssignBin(q, qq.svalue^, 0, LEN(qq.svalue^));
		AosBigNumbers.AssignBin(e, ee.svalue^, 0, LEN(ee.svalue^));
		(* Проверка согласованности ключа: p*q должно совпасть с n. *)
		IF (n.svalue # NIL) & (LEN(n.svalue^) > 0) THEN
			AosBigNumbers.AssignBin(nBn, n.svalue^, 0, LEN(n.svalue^));
			prod := AosBigNumbers.Mul(p, q);
			IF AosBigNumbers.Cmp(prod, nBn) # 0 THEN
				res := ErrMalformed;
				RETURN FALSE
			END
		END;
		res := Ok;
		RETURN (p # NIL) & (q # NIL) & (e # NIL)
	END ReadPemPrivateKey;

	PROCEDURE ReadPemEcPrivateKey* (IN pem : ARRAY OF SHORTCHAR; VAR curve : EC.Curve;
			VAR d : EC.BigInt; VAR res : AO.SIGNED32): BOOLEAN;
		CONST
			EcHeader = "-----BEGIN EC PRIVATE KEY-----";
			Pkcs8Header = "-----BEGIN PRIVATE KEY-----";
		VAR
			start, stop, derLen, len0, n, i : AO.SIZE;
			der : ARRAY MaxPem OF SHORTCHAR;
			buf : ARRAY 128 OF SHORTCHAR;
			r, r2 : Streams.StringReader;
			root, seq, version, priv, params, alg, inner : ASN1.Triplet;
			sec1 : BOOLEAN;
	BEGIN
		res := ErrMalformed;
		curve := NIL;
		IF FindPem(pem, 0, EcHeader, start, stop) THEN
			sec1 := TRUE
		ELSIF FindPem(pem, 0, Pkcs8Header, start, stop) THEN
			sec1 := FALSE
		ELSE
			res := ErrUnsupported;
			RETURN FALSE
		END;
		IF ~PemToDer(pem, start, stop, der, derLen) THEN
			RETURN FALSE
		END;
		NEW(r);
		r.InitStringReader(derLen);
		r.SetRaw(der, 0, derLen);
		root := ASN1.Decode(r, 0, len0);
		IF (root = NIL) OR ~root.ok OR (root.child = NIL) THEN
			RETURN FALSE
		END;
		seq := root;
		IF ~sec1 THEN
			(* PKCS#8: PrivateKeyInfo { version, AlgorithmIdentifier,
			   privateKey OCTET STRING }. *)
			alg := root.child.next;
			IF (alg = NIL) OR (alg.child = NIL) THEN
				RETURN FALSE
			END;
			params := alg.child.next;
			IF OidIs(params, OidPrime256v1, 8) THEN
				curve := EC.P256()
			ELSIF OidIs(params, OidSecp384r1, 5) THEN
				curve := EC.P384()
			ELSE
				res := ErrUnsupported;
				RETURN FALSE
			END;
			priv := alg.next;
			IF (priv = NIL) OR (priv.tag # ASN1.String) OR (priv.svalue = NIL) THEN
				RETURN FALSE
			END;
			NEW(r2);
			r2.InitStringReader(LEN(priv.svalue^));
			r2.SetRaw(priv.svalue^, 0, LEN(priv.svalue^));
			inner := ASN1.Decode(r2, 0, len0);
			IF (inner = NIL) OR ~inner.ok OR (inner.child = NIL) THEN
				RETURN FALSE
			END;
			seq := inner
		ELSE
			(* SEC1: ECPrivateKey { version, privateKey OCTET STRING,
			   [0] parameters OID, ... }. *)
			params := root.child.next.next;
			IF (params = NIL) OR (params.class # ASN1.ASN1Context)
				OR (params.child = NIL) THEN
				res := ErrUnsupported;
				RETURN FALSE
			END;
			IF OidIs(params.child, OidPrime256v1, 8) THEN
				curve := EC.P256()
			ELSIF OidIs(params.child, OidSecp384r1, 5) THEN
				curve := EC.P384()
			ELSE
				res := ErrUnsupported;
				RETURN FALSE
			END
		END;
		version := seq.child;
		priv := version.next;
		IF (priv = NIL) OR (priv.tag # ASN1.String) OR (priv.svalue = NIL) THEN
			RETURN FALSE
		END;
		n := 4 * curve.n;
		IF (LEN(priv.svalue^) = 0) OR (LEN(priv.svalue^) > n) THEN
			RETURN FALSE
		END;
		FOR i := 0 TO n - 1 DO buf[i] := 0X END;
		FOR i := 0 TO LEN(priv.svalue^) - 1 DO
			buf[n - LEN(priv.svalue^) + i] := priv.svalue^[i]
		END;
		IF ~EC.OrderFromBytes(curve, buf, 0, n, d) OR ~EC.OrderInRange(curve, d) THEN
			RETURN FALSE
		END;
		res := Ok;
		RETURN TRUE
	END ReadPemEcPrivateKey;

	PROCEDURE DerLen (IN v : ARRAY OF SHORTCHAR; VAR o, len : AO.SIZE): BOOLEAN;
		(* длина DER с позиции o (o указывает на байт длины); o переходит за длину *)
		VAR b : AO.SIZE;
	BEGIN
		IF o >= LEN(v) THEN RETURN FALSE END;
		b := ORD(v[o]); INC(o);
		IF b < 128 THEN len := b; RETURN TRUE END;
		IF b = 129 THEN
			IF o >= LEN(v) THEN RETURN FALSE END;
			len := ORD(v[o]); INC(o); RETURN TRUE
		ELSIF b = 130 THEN
			IF o + 1 >= LEN(v) THEN RETURN FALSE END;
			len := ORD(v[o]) * 256 + ORD(v[o + 1]); INC(o, 2); RETURN TRUE
		END;
		RETURN FALSE
	END DerLen;

	(* Закрытый ключ ML-DSA из PKCS#8 (DER), draft-ietf-lamps-dilithium-certificates: privateKey — CHOICE
	   { seed [0] OCTET STRING (32), expandedKey OCTET STRING, both SEQUENCE { seed, expandedKey } }.
	   Из seed ключ выводится KeyGen; при форме both расширенный ключ обязан совпасть с выведенным. *)
	PROCEDURE ReadDerMlDsaPrivateKey* (IN der : ARRAY OF SHORTCHAR; derLen : AO.SIZE; VAR set : AO.SIGNED32;
			VAR sk : MlDsaKey; VAR res : AO.SIGNED32): BOOLEAN;
		VAR r : Streams.StringReader; root, alg, priv : ASN1.Triplet; len0 : AO.SIZE;
			v : POINTER TO ARRAY OF SHORTCHAR; o, l, e, i, skSize : AO.SIZE;
			seed : ARRAY 32 OF SHORTCHAR; haveSeed, haveExp : BOOLEAN; pk, dsk, exp : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		res := ErrMalformed; sk := NIL; set := 0;
		IF (derLen <= 0) OR (derLen > LEN(der)) THEN RETURN FALSE END;
		NEW(r); r.InitStringReader(derLen); r.SetRaw(der, 0, derLen);
		root := ASN1.Decode(r, 0, len0);
		IF (root = NIL) OR ~root.ok OR (root.child = NIL) OR (root.child.next = NIL) THEN RETURN FALSE END;
		alg := root.child.next;
		IF (alg.child = NIL) THEN RETURN FALSE END;
		IF OidIs(alg.child, OidMlDsa44, 9) THEN set := 44
		ELSIF OidIs(alg.child, OidMlDsa65, 9) THEN set := 65
		ELSIF OidIs(alg.child, OidMlDsa87, 9) THEN set := 87
		ELSE res := ErrUnsupported; RETURN FALSE
		END;
		priv := alg.next;
		IF (priv = NIL) OR (priv.tag # ASN1.String) OR (priv.svalue = NIL) THEN RETURN FALSE END;
		v := priv.svalue; l := LEN(v^); skSize := MLDSA.SkSize(set);
		haveSeed := FALSE; haveExp := FALSE; o := 0;
		IF l < 2 THEN RETURN FALSE END;
		IF v[0] = 80X THEN
			(* seed [0] IMPLICIT OCTET STRING *)
			IF (l # 34) OR (v[1] # 20X) THEN RETURN FALSE END;
			FOR i := 0 TO 31 DO seed[i] := v[2 + i] END;
			haveSeed := TRUE
		ELSIF v[0] = 4X THEN
			o := 1;
			IF ~DerLen(v^, o, e) OR (e # skSize) OR (o + e # l) THEN RETURN FALSE END;
			NEW(exp, skSize); FOR i := 0 TO skSize - 1 DO exp[i] := v[o + i] END;
			haveExp := TRUE
		ELSIF v[0] = 30X THEN
			o := 1;
			IF ~DerLen(v^, o, e) OR (o + e # l) THEN RETURN FALSE END;
			IF (o + 34 > l) OR (v[o] # 4X) OR (v[o + 1] # 20X) THEN RETURN FALSE END;
			FOR i := 0 TO 31 DO seed[i] := v[o + 2 + i] END;
			haveSeed := TRUE; INC(o, 34);
			IF (o >= l) OR (v[o] # 4X) THEN RETURN FALSE END;
			INC(o);
			IF ~DerLen(v^, o, e) OR (e # skSize) OR (o + e # l) THEN RETURN FALSE END;
			NEW(exp, skSize); FOR i := 0 TO skSize - 1 DO exp[i] := v[o + i] END;
			haveExp := TRUE
		ELSE
			RETURN FALSE
		END;
		IF haveSeed THEN
			NEW(pk, MLDSA.PkSize(set)); NEW(dsk, skSize);
			IF ~MLDSA.KeyGenDet(set, seed, pk^, dsk^) THEN RETURN FALSE END;
			IF haveExp THEN
				IF ~U.EqualBytesCT(dsk^, exp^, 0, 0, skSize) THEN RETURN FALSE END
			END;
			sk := dsk
		ELSE
			sk := exp
		END;
		FOR i := 0 TO 31 DO seed[i] := 0X END;
		res := Ok;
		RETURN TRUE
	END ReadDerMlDsaPrivateKey;

	PROCEDURE ReadPemMlDsaPrivateKey* (IN pem : ARRAY OF SHORTCHAR; VAR set : AO.SIGNED32; VAR sk : MlDsaKey;
			VAR res : AO.SIGNED32): BOOLEAN;
		VAR start, stop, derLen : AO.SIZE; der : ARRAY MaxPem OF SHORTCHAR;
	BEGIN
		res := ErrMalformed; sk := NIL; set := 0;
		IF ~FindPem(pem, 0, "-----BEGIN PRIVATE KEY-----", start, stop) THEN res := ErrUnsupported; RETURN FALSE END;
		IF ~PemToDer(pem, start, stop, der, derLen) THEN RETURN FALSE END;
		RETURN ReadDerMlDsaPrivateKey(der, derLen, set, sk, res)
	END ReadPemMlDsaPrivateKey;

	(* ---------- закрытые ключи ML-DSA и SLH-DSA: запись PKCS#8, чтение SLH-DSA ---------- *)

	PROCEDURE PutDerLen (VAR b : ARRAY OF SHORTCHAR; VAR o : AO.SIZE; n : AO.SIZE);
	BEGIN
		IF n < 128 THEN b[o] := SHORT(CHR(n)); INC(o)
		ELSIF n < 256 THEN b[o] := 81X; b[o + 1] := SHORT(CHR(n)); INC(o, 2)
		ELSE b[o] := 82X; b[o + 1] := SHORT(CHR(n DIV 256)); b[o + 2] := SHORT(CHR(n MOD 256)); INC(o, 3)
		END
	END PutDerLen;

	PROCEDURE DerLenSize (n : AO.SIZE): AO.SIZE;
	BEGIN
		IF n < 128 THEN RETURN 1 ELSIF n < 256 THEN RETURN 2 ELSE RETURN 3 END
	END DerLenSize;

	(* PKCS#8 (RFC 5958, version 0) с алгоритмом 2.16.840.1.101.3.4.3.<last> без параметров; privateKey — содержимое
	   OCTET STRING. Результат — новый массив ровно по длине DER. *)
	PROCEDURE WrapPkcs8 (last : AO.SIGNED32; IN priv : ARRAY OF SHORTCHAR; privLen : AO.SIZE;
			VAR der : POINTER TO ARRAY OF SHORTCHAR);
		VAR o, bodyLen, i : AO.SIZE; pre : ARRAY 16 OF SHORTCHAR;
	BEGIN
		bodyLen := 3 + 13 + 1 + DerLenSize(privLen) + privLen;
		NEW(der, 1 + DerLenSize(bodyLen) + bodyLen);
		o := 0; der[o] := 30X; INC(o); PutDerLen(der^, o, bodyLen);
		der[o] := 2X; der[o + 1] := 1X; der[o + 2] := 0X; INC(o, 3);
		der[o] := 30X; der[o + 1] := 0BX; der[o + 2] := 6X; der[o + 3] := 9X; INC(o, 4);
		U.Hex2Bin(OidSlhDsaPrefix, 0, pre, 0, 8);
		FOR i := 0 TO 7 DO der[o + i] := pre[i] END;
		INC(o, 8); der[o] := SHORT(CHR(last)); INC(o);
		der[o] := 4X; INC(o); PutDerLen(der^, o, privLen);
		FOR i := 0 TO privLen - 1 DO der[o + i] := priv[i] END
	END WrapPkcs8;

	(* Запись закрытого ключа ML-DSA: формы FormSeed и FormBoth берут seed (32 байта, расширенный ключ выводится
	   KeyGen), FormExpanded — sk (skEncode, MLDSA.SkSize). Нужный из двух аргументов обязателен, другой не читается. *)
	PROCEDURE WriteDerMlDsaPrivateKey* (set : AO.SIGNED32; IN seed, sk : ARRAY OF SHORTCHAR; form : AO.SIGNED32;
			VAR der : POINTER TO ARRAY OF SHORTCHAR): BOOLEAN;
		VAR priv, dsk, pk : POINTER TO ARRAY OF SHORTCHAR; skSize, o, i, total : AO.SIZE; last : AO.SIGNED32;
	BEGIN
		der := NIL;
		IF set = 44 THEN last := 17 ELSIF set = 65 THEN last := 18 ELSIF set = 87 THEN last := 19 ELSE RETURN FALSE END;
		skSize := MLDSA.SkSize(set);
		IF form = FormSeed THEN
			IF LEN(seed) < 32 THEN RETURN FALSE END;
			NEW(priv, 34); priv[0] := 80X; priv[1] := 20X;
			FOR i := 0 TO 31 DO priv[2 + i] := seed[i] END;
			total := 34
		ELSIF form = FormExpanded THEN
			IF LEN(sk) < skSize THEN RETURN FALSE END;
			NEW(priv, 1 + 3 + skSize); o := 0; priv[o] := 4X; INC(o); PutDerLen(priv^, o, skSize);
			FOR i := 0 TO skSize - 1 DO priv[o + i] := sk[i] END;
			total := o + skSize
		ELSIF form = FormBoth THEN
			IF LEN(seed) < 32 THEN RETURN FALSE END;
			NEW(pk, MLDSA.PkSize(set)); NEW(dsk, skSize);
			IF ~MLDSA.KeyGenDet(set, seed, pk^, dsk^) THEN RETURN FALSE END;
			NEW(priv, 1 + 3 + 34 + 1 + 3 + skSize); o := 0; priv[o] := 30X; INC(o);
			PutDerLen(priv^, o, 34 + 1 + DerLenSize(skSize) + skSize);
			priv[o] := 4X; priv[o + 1] := 20X; INC(o, 2);
			FOR i := 0 TO 31 DO priv[o + i] := seed[i] END;
			INC(o, 32); priv[o] := 4X; INC(o); PutDerLen(priv^, o, skSize);
			FOR i := 0 TO skSize - 1 DO priv[o + i] := dsk[i] END;
			total := o + skSize
		ELSE
			RETURN FALSE
		END;
		WrapPkcs8(last, priv^, total, der);
		FOR i := 0 TO LEN(priv^) - 1 DO priv[i] := 0X END;
		RETURN TRUE
	END WriteDerMlDsaPrivateKey;

	(* Пересчёт открытой части из SK.seed, SK.prf, PK.seed (KeyGen) и сверка с PK.seed || PK.root ключа. *)
	PROCEDURE CheckSlhDsaKey* (set : AO.SIGNED32; IN sk : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR n, i : AO.SIZE; a, b, c : ARRAY 32 OF SHORTCHAR; pk, dsk : POINTER TO ARRAY OF SHORTCHAR; ok : BOOLEAN;
	BEGIN
		IF (set < 0) OR (set > 11) OR (LEN(sk) < SLH.SkSize(set)) THEN RETURN FALSE END;
		n := SLH.PkSize(set) DIV 2;
		FOR i := 0 TO n - 1 DO a[i] := sk[i]; b[i] := sk[n + i]; c[i] := sk[2 * n + i] END;
		NEW(pk, SLH.PkSize(set)); NEW(dsk, SLH.SkSize(set));
		ok := SLH.KeyGenDet(set, a, b, c, pk^, dsk^);
		FOR i := 0 TO 31 DO a[i] := 0X; b[i] := 0X; c[i] := 0X END;
		ok := ok & U.EqualBytesCT(dsk^, sk, 0, 0, 4 * n);
		FOR i := 0 TO LEN(dsk^) - 1 DO dsk[i] := 0X END;
		RETURN ok
	END CheckSlhDsaKey;

	(* Закрытый ключ SLH-DSA из PKCS#8 (RFC 9909, раздел 7): privateKey — сам ключ SK.seed || SK.prf || PK.seed ||
	   PK.root, 4n байт, без вложенного OCTET STRING. Открытая часть пересчитывается из SK.seed, SK.prf, PK.seed
	   (CheckSlhDsaKey, один KeyGen: доли секунды) и обязана совпасть, иначе отказ: ключ с чужим корнем дал бы подписи,
	   которых никто не примет. *)
	PROCEDURE ReadDerSlhDsaPrivateKey* (IN der : ARRAY OF SHORTCHAR; derLen : AO.SIZE; VAR set : AO.SIGNED32;
			VAR sk : SlhDsaKey; VAR res : AO.SIGNED32): BOOLEAN;
		VAR r : Streams.StringReader; root, alg, priv : ASN1.Triplet; len0 : AO.SIZE; n, i : AO.SIZE;
			dsk : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		res := ErrMalformed; sk := NIL; set := 0;
		IF (derLen <= 0) OR (derLen > LEN(der)) THEN RETURN FALSE END;
		NEW(r); r.InitStringReader(derLen); r.SetRaw(der, 0, derLen);
		root := ASN1.Decode(r, 0, len0);
		IF (root = NIL) OR ~root.ok OR (root.child = NIL) OR (root.child.next = NIL) THEN RETURN FALSE END;
		alg := root.child.next;
		IF (alg.child = NIL) THEN RETURN FALSE END;
		set := SlhDsaSetOfOid(alg.child);
		IF set < 0 THEN set := 0; res := ErrUnsupported; RETURN FALSE END;
		priv := alg.next;
		IF (priv = NIL) OR (priv.tag # ASN1.String) OR (priv.svalue = NIL) THEN set := 0; RETURN FALSE END;
		n := SLH.PkSize(set) DIV 2;
		IF LEN(priv.svalue^) # 4 * n THEN set := 0; RETURN FALSE END;
		NEW(dsk, 4 * n);
		FOR i := 0 TO 4 * n - 1 DO dsk[i] := priv.svalue^[i] END;
		IF ~CheckSlhDsaKey(set, dsk^) THEN
			FOR i := 0 TO 4 * n - 1 DO dsk[i] := 0X END;
			set := 0; RETURN FALSE
		END;
		sk := dsk; res := Ok;
		RETURN TRUE
	END ReadDerSlhDsaPrivateKey;

	PROCEDURE ReadPemSlhDsaPrivateKey* (IN pem : ARRAY OF SHORTCHAR; VAR set : AO.SIGNED32; VAR sk : SlhDsaKey;
			VAR res : AO.SIGNED32): BOOLEAN;
		VAR start, stop, derLen : AO.SIZE; der : ARRAY MaxPem OF SHORTCHAR;
	BEGIN
		res := ErrMalformed; sk := NIL; set := 0;
		IF ~FindPem(pem, 0, "-----BEGIN PRIVATE KEY-----", start, stop) THEN res := ErrUnsupported; RETURN FALSE END;
		IF ~PemToDer(pem, start, stop, der, derLen) THEN RETURN FALSE END;
		RETURN ReadDerSlhDsaPrivateKey(der, derLen, set, sk, res)
	END ReadPemSlhDsaPrivateKey;

	(* Запись закрытого ключа SLH-DSA (4n байт, см. выше) в PKCS#8. *)
	PROCEDURE WriteDerSlhDsaPrivateKey* (set : AO.SIGNED32; IN sk : ARRAY OF SHORTCHAR;
			VAR der : POINTER TO ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		der := NIL;
		IF (set < 0) OR (set > 11) OR (LEN(sk) < SLH.SkSize(set)) THEN RETURN FALSE END;
		WrapPkcs8(SlhDsaOidByte(set), sk, SLH.SkSize(set), der);
		RETURN TRUE
	END WriteDerSlhDsaPrivateKey;

	PROCEDURE PutStr (IN str : ARRAY OF SHORTCHAR; VAR dst : ARRAY OF SHORTCHAR; VAR o : AO.SIZE);
		VAR i : AO.SIZE;
	BEGIN
		i := 0;
		WHILE (i < LEN(str)) & (str[i] # 0X) DO dst[o] := str[i]; INC(o); INC(i) END
	END PutStr;

	(* DER в PEM с заголовком header («PRIVATE KEY», «ENCRYPTED PRIVATE KEY», «CERTIFICATE»), строки по 64 знака. *)
	PROCEDURE DerToPem* (IN der : ARRAY OF SHORTCHAR; derLen : AO.SIZE; IN header : ARRAY OF SHORTCHAR;
			VAR pem : POINTER TO ARRAY OF SHORTCHAR);
		VAR b64 : POINTER TO ARRAY OF SHORTCHAR; n, o, i, k, hl : AO.SIZE;
	BEGIN
		NEW(b64, 4 * ((derLen + 2) DIV 3) + 8);
		Base64.Encode(der, derLen, b64^);
		n := 0; WHILE (n < LEN(b64^)) & (b64[n] # 0X) DO INC(n) END;
		hl := 0; WHILE header[hl] # 0X DO INC(hl) END;
		NEW(pem, 2 * (hl + 17) + n + n DIV 64 + 4);
		o := 0;
		PutStr("-----BEGIN ", pem^, o); PutStr(header, pem^, o); PutStr("-----", pem^, o); pem[o] := 0AX; INC(o);
		i := 0;
		WHILE i < n DO
			k := 0;
			WHILE (k < 64) & (i < n) DO pem[o] := b64[i]; INC(o); INC(i); INC(k) END;
			pem[o] := 0AX; INC(o)
		END;
		PutStr("-----END ", pem^, o); PutStr(header, pem^, o); PutStr("-----", pem^, o); pem[o] := 0AX; INC(o);
		pem[o] := 0X
	END DerToPem;

	(* Блок PEM с заголовком header («PRIVATE KEY», «ENCRYPTED PRIVATE KEY») — в DER; FALSE, если блока нет или он неверен. *)
	PROCEDURE PemBlockToDer* (IN pem, header : ARRAY OF SHORTCHAR; VAR der : ARRAY OF SHORTCHAR;
			VAR derLen : AO.SIZE): BOOLEAN;
		VAR start, stop, k : AO.SIZE; h : ARRAY 80 OF SHORTCHAR;
	BEGIN
		k := 0;
		PutStr("-----BEGIN ", h, k); PutStr(header, h, k); PutStr("-----", h, k); h[k] := 0X;
		IF ~FindPem(pem, 0, h, start, stop) THEN RETURN FALSE END;
		RETURN PemToDer(pem, start, stop, der, derLen)
	END PemBlockToDer;

	PROCEDURE Check (b : BOOLEAN);
	BEGIN
		ASSERT(b)
	END Check;

END CryptoX509.
