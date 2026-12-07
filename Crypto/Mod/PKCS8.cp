MODULE CryptoPKCS8;
(**
	Закрытый ключ PKCS#8 под паролем: EncryptedPrivateKeyInfo (RFC 5958) с PBES2 (RFC 8018).

	Вывод ключа — PBKDF2 с HMAC-SHA-256, -384 или -512 (hmacWithSHA1 не принимается). Шифр — AES-256-CBC с
	дополнением PKCS#7 (aes256-CBC-PAD, IV 16 байт) или AES-256-GCM (RFC 5084: nonce 12 байт, тег в конце
	шифртекста, длина тега — в параметрах, 12..16, по умолчанию 12). Параметр keyLength у PBKDF2 при чтении
	необязателен, но обязан быть 32. Число итераций: от 1 до MaxIterations (чужой файл не должен занимать процессор
	часами); при записи по умолчанию DefaultIterations = 600000 (OWASP 2023 для PBKDF2-HMAC-SHA256).

	Модуль работает с DER; PEM («ENCRYPTED PRIVATE KEY») — CryptoX509.DerToPem и PemBlockToDer. Результат
	расшифровки — обычный PKCS#8 (его читают CryptoX509.ReadDer…PrivateKey). Неверный пароль у GCM узнаётся по тегу,
	у CBC — по дополнению и по строению PrivateKeyInfo: дополнение случайный мусор проходит в одном случае из 255
	(последний байт 01), поэтому результат обязан быть PrivateKeyInfo (RFC 5958, п. 2): SEQUENCE ровно во всю длину,
	version 0 или 1, SEQUENCE с OID алгоритма, OCTET STRING, затем необязательные [0] и [1] (ADR 0120). *)

	IMPORT AO := CryptoAosCompat, Hashes := CryptoHashes, HMAC := CryptoHMAC, Ciphers := CryptoCiphers,
		Gcm := CryptoGcm, Rng := CryptoFortunaRng, U := CryptoUtils, BIT := CryptoAosBIT;

	CONST
		PrfSha256* = 0; PrfSha384* = 1; PrfSha512* = 2;
		SchemeCbc* = 0; SchemeGcm* = 1;
		Ok* = 0; ErrMalformed* = 1; ErrUnsupported* = 2; ErrBadPassword* = 3;
		DefaultIterations* = 600000;
		MaxIterations* = 20000000;
		MaxSalt = 256;
		TagLen = 16;
		GcmNonce = 12;

		OidPbes2 = "2A864886F70D01050D";
		OidPbkdf2 = "2A864886F70D01050C";
		OidHmacSha256 = "2A864886F70D0209";
		OidHmacSha384 = "2A864886F70D020A";
		OidHmacSha512 = "2A864886F70D020B";
		OidAes256Cbc = "60864801650304012A";
		OidAes256Gcm = "60864801650304012E";

	(* ---------- PBKDF2 (RFC 8018, 5.2) ---------- *)

	PROCEDURE PrfName (prf : INTEGER; VAR name : ARRAY OF SHORTCHAR): BOOLEAN;
	BEGIN
		IF prf = PrfSha256 THEN name := "CryptoSHA256"
		ELSIF prf = PrfSha384 THEN name := "CryptoSHA384"
		ELSIF prf = PrfSha512 THEN name := "CryptoSHA512"
		ELSE RETURN FALSE
		END;
		RETURN TRUE
	END PrfName;

	PROCEDURE Pbkdf2* (prf : INTEGER; IN pw : ARRAY OF SHORTCHAR; pwLen : AO.SIZE; IN salt : ARRAY OF SHORTCHAR;
			saltLen : AO.SIZE; iter, dkLen : AO.SIZE; VAR dk : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR mac : HMAC.HMac; name : ARRAY 16 OF SHORTCHAR;
			u, t : ARRAY 64 OF SHORTCHAR; msg : POINTER TO ARRAY OF SHORTCHAR;
			hLen, blocks, i, j, k, n : AO.SIZE;
	BEGIN
		IF ~PrfName(prf, name) OR (iter < 1) OR (dkLen < 1) OR (dkLen > LEN(dk)) OR (pwLen < 0) OR (pwLen > LEN(pw))
			OR (saltLen < 0) OR (saltLen > LEN(salt)) THEN RETURN FALSE END;
		NEW(mac); mac.Init(name);
		hLen := mac.size;
		blocks := (dkLen + hLen - 1) DIV hLen;
		NEW(msg, saltLen + 4);
		FOR i := 0 TO saltLen - 1 DO msg[i] := salt[i] END;
		FOR i := 1 TO blocks DO
			msg[saltLen] := SHORT(CHR(i DIV 16777216 MOD 256)); msg[saltLen + 1] := SHORT(CHR(i DIV 65536 MOD 256));
			msg[saltLen + 2] := SHORT(CHR(i DIV 256 MOD 256)); msg[saltLen + 3] := SHORT(CHR(i MOD 256));
			mac.Initialize(pw, pwLen); mac.Update(msg^, 0, saltLen + 4); mac.GetMac(u, 0);
			FOR k := 0 TO hLen - 1 DO t[k] := u[k] END;
			FOR j := 2 TO iter DO
				mac.Initialize(pw, pwLen); mac.Update(u, 0, hLen); mac.GetMac(u, 0);
				FOR k := 0 TO hLen - 1 DO t[k] := BIT.CXOR(t[k], u[k]) END
			END;
			n := dkLen - (i - 1) * hLen; IF n > hLen THEN n := hLen END;
			FOR k := 0 TO n - 1 DO dk[(i - 1) * hLen + k] := t[k] END
		END;
		FOR k := 0 TO 63 DO u[k] := 0X; t[k] := 0X END;
		RETURN TRUE
	END Pbkdf2;

	(* ---------- DER ---------- *)

	PROCEDURE LenSize (n : AO.SIZE): AO.SIZE;
	BEGIN
		IF n < 128 THEN RETURN 1 ELSIF n < 256 THEN RETURN 2 ELSIF n < 65536 THEN RETURN 3 ELSE RETURN 4 END
	END LenSize;

	PROCEDURE TlvSize (n : AO.SIZE): AO.SIZE;
	BEGIN
		RETURN 1 + LenSize(n) + n
	END TlvSize;

	PROCEDURE PutHdr (VAR b : ARRAY OF SHORTCHAR; VAR o : AO.SIZE; tag : INTEGER; n : AO.SIZE);
	BEGIN
		b[o] := SHORT(CHR(tag)); INC(o);
		IF n < 128 THEN b[o] := SHORT(CHR(n)); INC(o)
		ELSIF n < 256 THEN b[o] := 81X; b[o + 1] := SHORT(CHR(n)); INC(o, 2)
		ELSIF n < 65536 THEN b[o] := 82X; b[o + 1] := SHORT(CHR(n DIV 256)); b[o + 2] := SHORT(CHR(n MOD 256)); INC(o, 3)
		ELSE
			b[o] := 83X; b[o + 1] := SHORT(CHR(n DIV 65536)); b[o + 2] := SHORT(CHR(n DIV 256 MOD 256));
			b[o + 3] := SHORT(CHR(n MOD 256)); INC(o, 4)
		END
	END PutHdr;

	PROCEDURE PutBytes (IN src : ARRAY OF SHORTCHAR; from, n : AO.SIZE; VAR b : ARRAY OF SHORTCHAR; VAR o : AO.SIZE);
		VAR i : AO.SIZE;
	BEGIN
		FOR i := 0 TO n - 1 DO b[o + i] := src[from + i] END;
		INC(o, n)
	END PutBytes;

	PROCEDURE PutOid (IN hex : ARRAY OF SHORTCHAR; VAR b : ARRAY OF SHORTCHAR; VAR o : AO.SIZE);
		VAR n : AO.SIZE; tmp : ARRAY 16 OF SHORTCHAR;
	BEGIN
		n := 0; WHILE hex[n] # 0X DO INC(n) END;
		n := n DIV 2;
		U.Hex2Bin(hex, 0, tmp, 0, n);
		PutHdr(b, o, 6, n); PutBytes(tmp, 0, n, b, o)
	END PutOid;

	PROCEDURE OidSize (IN hex : ARRAY OF SHORTCHAR): AO.SIZE;
		VAR n : AO.SIZE;
	BEGIN
		n := 0; WHILE hex[n] # 0X DO INC(n) END;
		RETURN TlvSize(n DIV 2)
	END OidSize;

	(* Целое без знака в минимальной DER-записи; возвращает число байт содержимого (1..4). *)
	PROCEDURE IntBytes (v : AO.SIZE; VAR b : ARRAY OF SHORTCHAR): AO.SIZE;
		VAR n, i : AO.SIZE; t : ARRAY 5 OF SHORTCHAR;
	BEGIN
		n := 0;
		REPEAT t[n] := SHORT(CHR(v MOD 256)); v := v DIV 256; INC(n) UNTIL v = 0;
		IF ORD(t[n - 1]) >= 128 THEN t[n] := 0X; INC(n) END;
		FOR i := 0 TO n - 1 DO b[i] := t[n - 1 - i] END;
		RETURN n
	END IntBytes;

	PROCEDURE HmacOid (prf : INTEGER; VAR hex : ARRAY OF SHORTCHAR);
	BEGIN
		IF prf = PrfSha256 THEN hex := OidHmacSha256 ELSIF prf = PrfSha384 THEN hex := OidHmacSha384 ELSE hex := OidHmacSha512 END
	END HmacOid;

	(* ---------- шифрование ---------- *)

	PROCEDURE NewAes (IN key : ARRAY OF SHORTCHAR): Ciphers.Cipher;
		VAR c : Ciphers.Cipher;
	BEGIN
		c := Ciphers.NewCipher("CryptoAES");
		c.InitKey(key, 256);
		RETURN c
	END NewAes;

	(* Запись EncryptedPrivateKeyInfo с явными salt (saltLen байт) и iv (16 байт для CBC, 12 для GCM). Для векторов;
	   боевой вход — Encrypt. Результат — новый массив ровно по длине DER. *)
	PROCEDURE EncryptDet* (IN der : ARRAY OF SHORTCHAR; derLen : AO.SIZE; IN pw : ARRAY OF SHORTCHAR; pwLen : AO.SIZE;
			prf, scheme : INTEGER; iter : AO.SIZE; IN salt : ARRAY OF SHORTCHAR; saltLen : AO.SIZE;
			IN iv : ARRAY OF SHORTCHAR; VAR out : POINTER TO ARRAY OF SHORTCHAR): BOOLEAN;
		VAR key : ARRAY 32 OF SHORTCHAR; cipher : Ciphers.Cipher; gcm : Gcm.GcmMode;
			data, pad : POINTER TO ARRAY OF SHORTCHAR; dataLen, ivLen, i, o, iterN, prfLen, kdfPar, kdfLen, encPar, encLen, p2Len, algLen, total : AO.SIZE;
			iterB : ARRAY 8 OF SHORTCHAR; hmacHex : ARRAY 24 OF SHORTCHAR; aad : ARRAY 1 OF SHORTCHAR;
			tag : ARRAY 16 OF SHORTCHAR; padN : INTEGER;
	BEGIN
		out := NIL;
		IF (scheme # SchemeCbc) & (scheme # SchemeGcm) THEN RETURN FALSE END;
		IF (prf < PrfSha256) OR (prf > PrfSha512) OR (iter < 1) OR (iter > MaxIterations) OR (saltLen < 1) OR (saltLen > MaxSalt)
			OR (saltLen > LEN(salt)) OR (derLen < 0) OR (derLen > LEN(der)) OR (pwLen < 0) OR (pwLen > LEN(pw)) THEN RETURN FALSE END;
		IF scheme = SchemeCbc THEN ivLen := 16 ELSE ivLen := GcmNonce END;
		IF LEN(iv) < ivLen THEN RETURN FALSE END;
		IF ~Pbkdf2(prf, pw, pwLen, salt, saltLen, iter, 32, key) THEN RETURN FALSE END;
		cipher := NewAes(key);
		IF scheme = SchemeCbc THEN
			padN := SHORT(16 - derLen MOD 16);
			dataLen := derLen + padN;
			NEW(data, dataLen);
			FOR i := 0 TO derLen - 1 DO data[i] := der[i] END;
			FOR i := derLen TO dataLen - 1 DO data[i] := SHORT(CHR(padN)) END;
			cipher.SetIV(iv, Ciphers.CBC);
			cipher.Encrypt(data^, 0, dataLen)
		ELSE
			NEW(data, derLen + TagLen); NEW(pad, derLen + 1);
			FOR i := 0 TO derLen - 1 DO pad[i] := der[i] END;
			NEW(gcm); gcm.Init(cipher, iv, GcmNonce);
			gcm.Encrypt(pad^, aad, 0, derLen, 0, 8 * TagLen, data^, tag, 0);
			FOR i := 0 TO TagLen - 1 DO data[derLen + i] := tag[i] END;
			dataLen := derLen + TagLen
		END;
		FOR i := 0 TO 31 DO key[i] := 0X END;
		(* длины снизу вверх *)
		iterN := IntBytes(iter, iterB);
		HmacOid(prf, hmacHex);
		prfLen := TlvSize(OidSize(hmacHex) + 2);	(* SEQUENCE { OID, NULL } *)
		kdfPar := TlvSize(TlvSize(saltLen) + TlvSize(iterN) + prfLen);
		kdfLen := TlvSize(OidSize(OidPbkdf2) + kdfPar);
		IF scheme = SchemeCbc THEN
			encPar := TlvSize(ivLen);
			encLen := TlvSize(OidSize(OidAes256Cbc) + encPar)
		ELSE
			encPar := TlvSize(TlvSize(ivLen) + 3);	(* SEQUENCE { OCTET nonce, INTEGER 16 } *)
			encLen := TlvSize(OidSize(OidAes256Gcm) + encPar)
		END;
		p2Len := TlvSize(kdfLen + encLen);
		algLen := TlvSize(OidSize(OidPbes2) + p2Len);
		total := TlvSize(algLen + TlvSize(dataLen));
		NEW(out, total);
		o := 0;
		PutHdr(out^, o, 30H, algLen + TlvSize(dataLen));
		PutHdr(out^, o, 30H, OidSize(OidPbes2) + p2Len); PutOid(OidPbes2, out^, o);
		PutHdr(out^, o, 30H, kdfLen + encLen);
		PutHdr(out^, o, 30H, OidSize(OidPbkdf2) + kdfPar); PutOid(OidPbkdf2, out^, o);
		PutHdr(out^, o, 30H, TlvSize(saltLen) + TlvSize(iterN) + prfLen);
		PutHdr(out^, o, 4, saltLen); PutBytes(salt, 0, saltLen, out^, o);
		PutHdr(out^, o, 2, iterN); PutBytes(iterB, 0, iterN, out^, o);
		PutHdr(out^, o, 30H, OidSize(hmacHex) + 2); PutOid(hmacHex, out^, o); out[o] := 5X; out[o + 1] := 0X; INC(o, 2);
		IF scheme = SchemeCbc THEN
			PutHdr(out^, o, 30H, OidSize(OidAes256Cbc) + encPar); PutOid(OidAes256Cbc, out^, o);
			PutHdr(out^, o, 4, ivLen); PutBytes(iv, 0, ivLen, out^, o)
		ELSE
			PutHdr(out^, o, 30H, OidSize(OidAes256Gcm) + encPar); PutOid(OidAes256Gcm, out^, o);
			PutHdr(out^, o, 30H, TlvSize(ivLen) + 3);
			PutHdr(out^, o, 4, ivLen); PutBytes(iv, 0, ivLen, out^, o);
			out[o] := 2X; out[o + 1] := 1X; out[o + 2] := SHORT(CHR(TagLen)); INC(o, 3)
		END;
		PutHdr(out^, o, 4, dataLen); PutBytes(data^, 0, dataLen, out^, o);
		ASSERT(o = total);
		FOR i := 0 TO LEN(data^) - 1 DO data[i] := 0X END;
		RETURN TRUE
	END EncryptDet;

	PROCEDURE Encrypt* (IN der : ARRAY OF SHORTCHAR; derLen : AO.SIZE; IN pw : ARRAY OF SHORTCHAR; pwLen : AO.SIZE;
			prf, scheme : INTEGER; iter : AO.SIZE; VAR out : POINTER TO ARRAY OF SHORTCHAR): BOOLEAN;
		VAR salt, iv : ARRAY 16 OF SHORTCHAR;
	BEGIN
		Rng.Generate(salt, 0, 16); Rng.Generate(iv, 0, 16);
		RETURN EncryptDet(der, derLen, pw, pwLen, prf, scheme, iter, salt, 16, iv, out)
	END Encrypt;

	(* ---------- чтение ---------- *)

	(* Один TLV с позиции o в пределах [.., end): tag, начало и длина содержимого; o — за элементом. *)
	PROCEDURE Tlv (IN b : ARRAY OF SHORTCHAR; VAR o : AO.SIZE; end : AO.SIZE; VAR tag : INTEGER;
			VAR vs, vl : AO.SIZE): BOOLEAN;
		VAR l, n, i : AO.SIZE;
	BEGIN
		IF o + 2 > end THEN RETURN FALSE END;
		tag := ORD(b[o]); l := ORD(b[o + 1]); INC(o, 2);
		IF l >= 128 THEN
			n := l - 128;
			IF (n < 1) OR (n > 3) OR (o + n > end) THEN RETURN FALSE END;
			l := 0;
			FOR i := 0 TO n - 1 DO l := l * 256 + ORD(b[o + i]) END;
			INC(o, n);
			IF l < 128 THEN RETURN FALSE END	(* не минимальная запись длины *)
		END;
		IF (l < 0) OR (o + l > end) THEN RETURN FALSE END;
		vs := o; vl := l; INC(o, l);
		RETURN TRUE
	END Tlv;

	PROCEDURE OidAt (IN b : ARRAY OF SHORTCHAR; vs, vl : AO.SIZE; IN hex : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR want : ARRAY 16 OF SHORTCHAR; n : AO.SIZE;
	BEGIN
		n := 0; WHILE hex[n] # 0X DO INC(n) END;
		n := n DIV 2;
		IF vl # n THEN RETURN FALSE END;
		U.Hex2Bin(hex, 0, want, 0, n);
		RETURN U.EqualBytesCT(want, b, 0, vs, n)
	END OidAt;

	PROCEDURE ReadInt (IN b : ARRAY OF SHORTCHAR; vs, vl : AO.SIZE; VAR v : AO.SIZE): BOOLEAN;
		VAR i : AO.SIZE;
	BEGIN
		IF (vl < 1) OR (vl > 4) OR (ORD(b[vs]) >= 128) THEN RETURN FALSE END;
		v := 0;
		FOR i := 0 TO vl - 1 DO v := v * 256 + ORD(b[vs + i]) END;
		RETURN TRUE
	END ReadInt;

	(* Результат расшифровки — PrivateKeyInfo (RFC 5958): SEQUENCE { version INTEGER 0|1, privateKeyAlgorithm SEQUENCE
	   { OID, .. }, privateKey OCTET STRING, [0] attributes?, [1] publicKey? } ровно на n байт. Без этой проверки
	   расшифровка чужим паролем с случайно верным дополнением CBC (1 из 255) выдавала мусор как успех. *)
	PROCEDURE ValidPki (IN b : ARRAY OF SHORTCHAR; n : AO.SIZE): BOOLEAN;
		VAR o, e0, e1, vs, vl, p : AO.SIZE; tag : INTEGER;
	BEGIN
		IF (n < 2) OR (n > LEN(b)) THEN RETURN FALSE END;
		o := 0;
		IF ~Tlv(b, o, n, tag, vs, vl) OR (tag # 30H) OR (o # n) THEN RETURN FALSE END;
		e0 := vs + vl; o := vs;
		IF ~Tlv(b, o, e0, tag, vs, vl) OR (tag # 2) OR (vl # 1) OR (ORD(b[vs]) > 1) THEN RETURN FALSE END;
		IF ~Tlv(b, o, e0, tag, vs, vl) OR (tag # 30H) THEN RETURN FALSE END;
		p := vs; e1 := vs + vl;
		IF ~Tlv(b, p, e1, tag, vs, vl) OR (tag # 6) OR (vl < 1) THEN RETURN FALSE END;
		IF ~Tlv(b, o, e0, tag, vs, vl) OR (tag # 4) THEN RETURN FALSE END;
		IF o < e0 THEN
			IF ~Tlv(b, o, e0, tag, vs, vl) THEN RETURN FALSE END;
			IF tag = 0A0H THEN
				IF o < e0 THEN
					IF ~Tlv(b, o, e0, tag, vs, vl) THEN RETURN FALSE END
				ELSE tag := -1 END
			END;
			IF tag = 81H THEN IF vl < 1 THEN RETURN FALSE END
			ELSIF tag # -1 THEN RETURN FALSE
			END;
			IF o # e0 THEN RETURN FALSE END
		END;
		RETURN TRUE
	END ValidPki;

	(* Расшифровка EncryptedPrivateKeyInfo; der — новый массив ровно по длине открытого PKCS#8. res: Ok,
	   ErrMalformed, ErrUnsupported (не PBES2, не PBKDF2, hmacWithSHA1, не AES-256-CBC/GCM) или ErrBadPassword. *)
	PROCEDURE Decrypt* (IN enc : ARRAY OF SHORTCHAR; encLen : AO.SIZE; IN pw : ARRAY OF SHORTCHAR; pwLen : AO.SIZE;
			VAR der : POINTER TO ARRAY OF SHORTCHAR; VAR derLen : AO.SIZE; VAR res : AO.SIGNED32): BOOLEAN;
		VAR o, o2, o3, o4, e0, e1, e2, e3, vs, vl, ss, sl, is, il, ds, dl, ps, pl, saltS, saltL, iter, keyLen, dkLen: AO.SIZE;
			tag : INTEGER; prf, scheme : INTEGER; key : ARRAY 32 OF SHORTCHAR; icv, i : AO.SIZE;
			cipher : Ciphers.Cipher; gcm : Gcm.GcmMode; buf, plain, salt : POINTER TO ARRAY OF SHORTCHAR;
			iv : ARRAY 16 OF SHORTCHAR; aad : ARRAY 1 OF SHORTCHAR; tg : ARRAY 16 OF SHORTCHAR; r : INTEGER; padN : INTEGER;
			ok : BOOLEAN;
	BEGIN
		der := NIL; derLen := 0; res := ErrMalformed;
		IF (encLen <= 0) OR (encLen > LEN(enc)) OR (pwLen < 0) OR (pwLen > LEN(pw)) THEN RETURN FALSE END;
		o := 0;
		IF ~Tlv(enc, o, encLen, tag, vs, vl) OR (tag # 30H) OR (o # encLen) THEN RETURN FALSE END;
		e0 := vs + vl; o := vs;
		(* encryptionAlgorithm *)
		IF ~Tlv(enc, o, e0, tag, vs, vl) OR (tag # 30H) THEN RETURN FALSE END;
		e1 := vs + vl; o2 := vs;
		IF ~Tlv(enc, o2, e1, tag, vs, vl) OR (tag # 6) THEN RETURN FALSE END;
		IF ~OidAt(enc, vs, vl, OidPbes2) THEN res := ErrUnsupported; RETURN FALSE END;
		(* PBES2-params *)
		IF ~Tlv(enc, o2, e1, tag, vs, vl) OR (tag # 30H) OR (o2 # e1) THEN RETURN FALSE END;
		e2 := vs + vl; o3 := vs;
		(* keyDerivationFunc *)
		IF ~Tlv(enc, o3, e2, tag, vs, vl) OR (tag # 30H) THEN RETURN FALSE END;
		e3 := vs + vl; o4 := vs;
		IF ~Tlv(enc, o4, e3, tag, vs, vl) OR (tag # 6) THEN RETURN FALSE END;
		IF ~OidAt(enc, vs, vl, OidPbkdf2) THEN res := ErrUnsupported; RETURN FALSE END;
		IF ~Tlv(enc, o4, e3, tag, vs, vl) OR (tag # 30H) OR (o4 # e3) THEN RETURN FALSE END;
		(* PBKDF2-params: salt, iterationCount, [keyLength], [prf] *)
		ps := vs; pl := vs + vl;
		IF ~Tlv(enc, ps, pl, tag, vs, vl) OR (tag # 4) OR (vl < 1) OR (vl > MaxSalt) THEN RETURN FALSE END;
		saltS := vs; saltL := vl;
		IF ~Tlv(enc, ps, pl, tag, vs, vl) OR (tag # 2) OR ~ReadInt(enc, vs, vl, iter) THEN RETURN FALSE END;
		IF (iter < 1) OR (iter > MaxIterations) THEN RETURN FALSE END;
		keyLen := 32; prf := -1;
		IF ps < pl THEN
			IF ~Tlv(enc, ps, pl, tag, vs, vl) THEN RETURN FALSE END;
			IF tag = 2 THEN
				IF ~ReadInt(enc, vs, vl, keyLen) OR (keyLen # 32) THEN res := ErrUnsupported; RETURN FALSE END;
				IF ps < pl THEN
					IF ~Tlv(enc, ps, pl, tag, vs, vl) THEN RETURN FALSE END
				ELSE tag := -1 END
			END;
			IF tag = 30H THEN
				o4 := vs; e3 := vs + vl;
				IF ~Tlv(enc, o4, e3, tag, vs, vl) OR (tag # 6) THEN RETURN FALSE END;
				IF OidAt(enc, vs, vl, OidHmacSha256) THEN prf := PrfSha256
				ELSIF OidAt(enc, vs, vl, OidHmacSha384) THEN prf := PrfSha384
				ELSIF OidAt(enc, vs, vl, OidHmacSha512) THEN prf := PrfSha512
				ELSE res := ErrUnsupported; RETURN FALSE
				END;
				IF o4 < e3 THEN
					IF ~Tlv(enc, o4, e3, tag, vs, vl) OR (tag # 5) OR (vl # 0) OR (o4 # e3) THEN RETURN FALSE END
				END;
				IF ps # pl THEN RETURN FALSE END
			ELSIF tag # -1 THEN RETURN FALSE
			END
		END;
		IF prf < 0 THEN res := ErrUnsupported; RETURN FALSE END;	(* умолчание RFC 8018 — HMAC-SHA-1 *)
		IF ~Tlv(enc, o3, e2, tag, vs, vl) OR (tag # 30H) OR (o3 # e2) THEN RETURN FALSE END;
		ss := vs; sl := vs + vl;
		IF ~Tlv(enc, ss, sl, tag, vs, vl) OR (tag # 6) THEN RETURN FALSE END;
		IF OidAt(enc, vs, vl, OidAes256Cbc) THEN scheme := SchemeCbc
		ELSIF OidAt(enc, vs, vl, OidAes256Gcm) THEN scheme := SchemeGcm
		ELSE res := ErrUnsupported; RETURN FALSE
		END;
		icv := TagLen;
		IF scheme = SchemeCbc THEN
			IF ~Tlv(enc, ss, sl, tag, vs, vl) OR (tag # 4) OR (vl # 16) OR (ss # sl) THEN RETURN FALSE END;
			FOR i := 0 TO 15 DO iv[i] := enc[vs + i] END
		ELSE
			IF ~Tlv(enc, ss, sl, tag, vs, vl) OR (tag # 30H) OR (ss # sl) THEN RETURN FALSE END;
			is := vs; il := vs + vl;
			IF ~Tlv(enc, is, il, tag, vs, vl) OR (tag # 4) OR (vl # GcmNonce) THEN RETURN FALSE END;
			FOR i := 0 TO GcmNonce - 1 DO iv[i] := enc[vs + i] END;
			icv := 12;
			IF is < il THEN
				IF ~Tlv(enc, is, il, tag, vs, vl) OR (tag # 2) OR ~ReadInt(enc, vs, vl, icv) OR (is # il) THEN RETURN FALSE END;
				IF (icv < 12) OR (icv > 16) THEN res := ErrUnsupported; RETURN FALSE END
			END
		END;
		(* encryptedData *)
		IF ~Tlv(enc, o, e0, tag, vs, vl) OR (tag # 4) OR (o # e0) THEN RETURN FALSE END;
		ds := vs; dl := vl;
		dkLen := 32;
		NEW(salt, saltL);
		FOR i := 0 TO saltL - 1 DO salt[i] := enc[saltS + i] END;
		IF ~Pbkdf2(prf, pw, pwLen, salt^, saltL, iter, dkLen, key) THEN RETURN FALSE END;
		cipher := NewAes(key);
		FOR i := 0 TO 31 DO key[i] := 0X END;
		NEW(buf, dl + 1);
		FOR i := 0 TO dl - 1 DO buf[i] := enc[ds + i] END;
		IF scheme = SchemeCbc THEN
			IF (dl < 16) OR (dl MOD 16 # 0) THEN RETURN FALSE END;
			cipher.SetIV(iv, Ciphers.CBC);
			cipher.Decrypt(buf^, 0, dl);
			padN := ORD(buf[dl - 1]);
			ok := (padN >= 1) & (padN <= 16) & (padN <= dl);
			IF ok THEN
				FOR i := dl - padN TO dl - 1 DO IF ORD(buf[i]) # padN THEN ok := FALSE END END
			END;
			IF ~ok THEN
				FOR i := 0 TO LEN(buf^) - 1 DO buf[i] := 0X END;
				res := ErrBadPassword; RETURN FALSE
			END;
			derLen := dl - padN;
			IF ~ValidPki(buf^, derLen) THEN
				FOR i := 0 TO LEN(buf^) - 1 DO buf[i] := 0X END;
				res := ErrBadPassword; derLen := 0; RETURN FALSE
			END
		ELSE
			IF dl < icv THEN RETURN FALSE END;
			derLen := dl - icv;
			NEW(plain, derLen + 1);
			FOR i := 0 TO 15 DO tg[i] := 0X END;
			FOR i := 0 TO icv - 1 DO tg[i] := buf[derLen + i] END;
			NEW(gcm); gcm.Init(cipher, iv, GcmNonce);
			gcm.Decrypt(buf^, aad, tg, 0, derLen, 0, 8 * icv, plain^, 0, r);
			IF r # 0 THEN
				FOR i := 0 TO LEN(plain^) - 1 DO plain[i] := 0X END;
				res := ErrBadPassword; RETURN FALSE
			END;
			FOR i := 0 TO derLen - 1 DO buf[i] := plain[i] END;
			FOR i := 0 TO LEN(plain^) - 1 DO plain[i] := 0X END;
			IF ~ValidPki(buf^, derLen) THEN
				FOR i := 0 TO LEN(buf^) - 1 DO buf[i] := 0X END;
				res := ErrMalformed; derLen := 0; RETURN FALSE
			END
		END;
		NEW(der, derLen);
		FOR i := 0 TO derLen - 1 DO der[i] := buf[i] END;
		FOR i := 0 TO LEN(buf^) - 1 DO buf[i] := 0X END;
		res := Ok;
		RETURN TRUE
	END Decrypt;

END CryptoPKCS8.
