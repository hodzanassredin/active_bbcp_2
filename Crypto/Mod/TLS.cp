MODULE CryptoTLS;(** AUTHOR "F.N."; PURPOSE "RFC 2246: Transport Layer Security v1.0"; *)
(*
	05.2014 -- Timothée Martiel -- Implemented TLS client connection.
*)

	IMPORT SYSTEM, Cnsa := CryptoCnsa, IP := CryptoAosIP, TCP := CryptoAosTCP, Streams := CryptoAosStreams, Files := CryptoAosFileStreams, StdLog, Kernel, BIT:= CryptoAosBIT, Dates:= CryptoAosDates, Strings := CryptoAosStrings, Ciphers := CryptoCiphers, HMAC := CryptoHMAC, Rng := CryptoFortunaRng, CryptoHashes, CryptoMD5, CryptoSHA1, CryptoRSA, AosBigNumbers := CryptoAosBigNumbers, PKCS1 := CryptoPKCS1, X509 := CryptoX509, AO := CryptoAosCompat, Pipes := CryptoAosPipes, Services, X25519 := CryptoX25519, Gcm := CryptoGcm, U := CryptoUtils, SysFiles := Files,
		EC := CryptoEC, ECDSA := CryptoECDSA, PSS := CryptoPSS, Ed25519 := CryptoEd25519, ChaCha20 := CryptoChaCha20,
		HKDF := CryptoHKDF, MLKEM := CryptoMLKEM, MLDSA := CryptoMLDSA, SLH := CryptoSLHDSA,
		PKCS8 := CryptoPKCS8;

	CONST
		MaxSniContexts = 16;
	(* debugging *)
		Trace = FALSE;
	(** tlsStates *)
		ServerHandshake* = 12;
		ClientHandshake* = 13;
	(* client and server common handshake states *)
		NotAValidHandshakeState = 100;
		HandshakeFinished = 101;
		GenerateChangeCipherSpec = 102;
		AwaitFinished = 103;
	(* server-side handshake states *)
		AwaitClientHello = 201;
		GenerateServerHello = 202;
		GenerateServerHelloDone = 203;
		AwaitClientKeyExchange = 204;
		AwaitChangeSpec = 205;
		GenerateHelloWithResumption = 210;
		AwaitChangeSpecWithResumption = 211;
		AwaitFinishedWithResumption = 212;
	(* server-side handshake states, TLS 1.3 *)
		GenerateHelloRetryRequest = 220;
		AwaitClientHello13Second = 221;
		GenerateServerHello13 = 222;
		AwaitClientCertificate13 = 223;
		AwaitClientCertVerify13 = 224;
		AwaitClientFinished13 = 225;
		AwaitEndOfEarlyData13 = 226;
	(* client-side handshake states *)
		GenerateClientHello = 300;
		AwaitServerHello = 301;
		AwaitCertificate = 302;
		AwaitServerKeyExchange = 303;
		AwaitServerHelloDone = 304;
		GenerateClientKeyExchange = 305;
	(* client-side handshake states, TLS 1.3 *)
		GenerateClientHello13Retry = 320;
		AwaitEncryptedExtensions13 = 321;
		AwaitCertificate13 = 322;
		AwaitCertificateVerify13 = 323;
		AwaitServerFinished13 = 324;
		GenerateClientFlight13 = 325;

	(** available cipher suites *)
		TlsRsaWithNullMd5* = 1H;
		TlsRsaWithNullSha* = 2H;
		TlsRsaWithRc4128Md5* = 4H;
		TlsRsaWithRc4128Sha* = 5H;
		TlsRsaWithIdeaCbcSha* = 7H;
		TlsRsaWithDesCbcSha* = 9H;
		TlsRsaWith3DesEdeCbcSha* = 0AH;
				(* not supported
				TlsDhDssWithDesCbcSha* = 000CH; 
				TlsDhDssWith3DesEdeCbcSha* = 000DH;
				TlsDhRsaWithDesCbcSha* = 000FH; 
				TlsDhRsaWith3DesEdeCbcSha* = 0010H;
				TlsDhAnonWithRc4128Md5* = 0018H; 
				TlsDhAnonWithDesCbcSha* = 001AH; 
				TlsDhAnonWith3DesEdeCbcSha* = 001BH;
				*)
	(* TLS 1.2 cipher suites *)
		TlsRsaWithAes128CbcSha* = 2FH;
				(* not supported
				TlsDhDssWithAes128CbcSha* = 0030H; 
				TlsDhRsaWithAes128CbcSha* = 0031H;
				TlsDheDssWithAes128CbcSha* = 0032H; 
				TlsDheRsaWithAes128CbcSha* = 0033H;
				TlsDhAnonWithAes128CbcSha* = 0034H;
				*)
		TlsRsaWithAes256CbcSha* = 35H; (*TLS_RSA_WITH_AES_256_CBC_SHA*)

				TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256  = 0C027H;(*49191*)
				TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256  = 0C02FH;
		(* Современные наборы TLS 1.2 (RFC 5289, 7905). *)
		TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256* = 0C02BH;
		TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384* = 0C02CH;
		TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384* = 0C030H;
		TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256* = 0CCA8H;
		TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256* = 0CCA9H;
	(* Наборы TLS 1.3 (RFC 8446, 8448). *)
		TLS_AES_128_GCM_SHA256* = 1301H;
		TLS_AES_256_GCM_SHA384* = 1302H;
		TLS_CHACHA20_POLY1305_SHA256* = 1303H;

		(* Группы ECDHE (named groups, RFC 8422, 8446). *)
		GroupSecp256r1* = 23;
		GroupSecp384r1* = 24;
		GroupX25519* = 29;
		(* Гибрид X25519MLKEM768 (кодовая точка 0x11EC): доля клиента — ключ ML-KEM-768 (1184) || открытый X25519 (32),
		   доля сервера — шифртекст ML-KEM-768 (1088) || открытый X25519 (32), общий секрет — ключ ML-KEM (32) || X25519 (32). *)
		GroupX25519MLKEM768* = 4588;
		GroupSecp384r1MLKEM1024* = 4589;	(* 0x11ED: ECDH P-384 и ML-KEM-1024 (CNSA 2.0) *)
		GroupMLKEM1024* = 514;	(* 0x0202: чистый ML-KEM-1024 *)
		KemShare1024 = 1568;	(* ключ шифрования и шифртекст ML-KEM-1024 *)
		P384Share = 97;
		HybridP384Share = 1665;	(* точка P-384 и ML-KEM-1024 *)
		HybridClientShare = 1216;
		HybridServerShare = 1120;
		MaxGroupPublic = 1665;	(* наибольшая доля key_share (гибрид клиента) *)
		MaxEcPublic = 97;	(* наибольшая точка ECDHE TLS 1.2 (P-384) *)
		MaxShareBytes = 1216 + 1665 + 1568 + 97 + 65 + 32;	(* доли всех известных групп, по одной *)
		MaxSharedSecret = 80;

		(* SignatureScheme (RFC 8446, 4.2.3); в TLS 1.2 те же пары
		   (hash, signature) для PKCS#1/ECDSA. *)
		SigRsaPkcs1Sha256* = 0401H;
		SigRsaPkcs1Sha384* = 0501H;
		SigEcdsaP256Sha256* = 0403H;
		SigEcdsaP384Sha384* = 0503H;
		SigRsaPssRsaeSha256* = 0804H;
		SigRsaPssRsaeSha384* = 0805H;
		SigEd25519* = 0807H;
		SigMlDsa44* = 0904H;
		SigMlDsa65* = 0905H;
		SigMlDsa87* = 0906H;
		(* SLH-DSA (draft-reddy-tls-slhdsa-02, 18.11.2025; те же значения в OpenSSL, коммит 4a08aa13 от 23.06.2026):
		   0911H..0916H — SHA-2 (128s, 128f, 192s, 192f, 256s, 256f), 0917H..091CH — SHAKE в том же порядке. *)
		SigSlhDsaFirst* = 0911H;
		SigSlhDsaLast* = 091CH;
				
				(* not supported
				TlsDhDssWithAes256CbcSha* = 0036H; 
				TlsDhRsaWithAes256CbcSha* = 0037H;
				TlsDheDssWithAes256CbcSha* = 0038H; 
				TlsDheRsaWithAes256CbcSha* = 0039H;
				TlsDhAnonWithAes256CbcSha* = 003AH;
				*)

				(** record layer content type *)
		ChangeCipherSpec* = 20;
		Alert* = 21;
		Handshake* = 22;
		ApplicationData* = 23;
		SSLv2ClientHello* = 128;
		HelloRequest* = 0;
		ClientHello* = 1;
		ServerHello* = 2;
		Certificate* = 11;
		CertificateStatus* = 22;
		ServerKeyExchange* = 12;
		CertificateRequest* = 13;
		ServerHelloDone* = 14;
		CertificateVerify* = 15;
		ClientKeyExchange* = 16;
		Finished* = 20;
		NewSessionTicket* = 4;
		EndOfEarlyData = 5;
		EncryptedExtensions* = 8;
		KeyUpdate* = 24;
		V2ClientHello* = 30;
		Warning = 1;
		Fatal = 2;
		NoError = (-1);
		CloseNotify = 0;
		UnexpectedMessage = 10;
		BadRecordMac = 20;
		DecryptionFailed = 21;
		RecordOverflow = 22;
		DecompressionFailure = 30;
		HandshakeFailure = 40;
		NoCertificate = 41;
		BadCertificate = 42;
		UnsupportedCertificate = 43;
		CertificateRevoked = 44;
		CertificateExpired = 45;
		CertificateUnknown = 46;
		IllegalParameter = 47;
		UnknownCA = 48;
		AccessDenied = 49;
		DecodeError = 50;
		DecryptError = 51;
		ExportRestriction = 60;
		ProtocolVersion = 70;
		InsufficientSecurity = 71;
		InternalError = 80;
		UserCancelled = 90;
		NoRenegotiation = 100;
		UnsupportedExtension = 110;
		BadCertificateStatusResponse = 113;
		Ok* = 0;
		TLSHandshakeAborted* = 2;
		Suites* = 20;
		Buflen = 18500;
		MaxPHashKernelLogput = 1024;
		MaxKeyBlock = 144;
		MaxPHashSeed = 128;
		MaxPlaintextLength = 16384;
		MaxCompressedLength = 17408;
		MaxCiphertextLength = 18432;
		SessionIdLength = 16;
		SessionHashtableSize = 1023;
		SessionCleanUpInterval = 60;
		DefaultSessionLifetime = 3600;
		DefaultSuitesNbr = 9;
		MaxSignatureLength = 16300;	(* SLH-DSA-192s: 16224 — самая длинная подпись, что умещается в запись вместе с заголовками *)
		MaxCertificateChain = 8;
	(* TLS 1.3: длины ключей и секретов, число key_share в ClientHello. *)
		MaxTLS13Secret = 48;
		MaxTLS13Key = 32;
		MaxTLS13IV = 12;
		MaxTLS13Shares = 4;
		MaxExtensions = 4096;
	(* TLS 1.3: возобновление по PSK и ранние данные (RFC 8446, 2.2, 2.3, 4.2.9-4.2.11, 4.6.1; ADR 0128). *)
		TicketSlots = 256;	(* тикетов сервера на контекст: кольцо, старые вытесняются *)
		ClientTicketSlots = 16;	(* тикетов клиента на контекст *)
		TicketIdLen = 16;
		MaxTicketLen = 1024;	(* тикет, который клиент согласен хранить *)
		AgeWindowMs = 10000;	(* допуск возраста тикета для ранних данных, мс (RFC 8446, 8.3) *)
		EarlySkipMax = 65536;	(* сколько байтов отвергнутых ранних данных сервер пропускает, не расшифровывая *)
		MaxTicketLifetime = 604800;	(* 7 суток, RFC 8446, 4.6.1 *)
		(** Порчи для тестов (mutations): каждая выключает одну защиту. *)
		mutNoBinder* = 0;	(* binder не проверяется *)
		mutReplay* = 1;	(* тикет с ранними данными не гасится после первого использования *)
		mutNoExpiry* = 2;	(* срок тикета не проверяется *)
		mutNoAge* = 3;	(* возраст тикета не сверяется для ранних данных *)
		mutEarlyOff* = 4;	(* ранние данные принимаются, хотя на сервере выключены *)
		mutClientBadBinder* = 5;	(* клиент портит binder: проверка сервера должна это поймать *)
		mutClientNoExpiry* = 6;	(* клиент предъявляет просроченный тикет: срок должен проверить сервер *)
		mutClientEarlyForce* = 7;	(* клиент предлагает ранние данные, хотя тикет их не разрешает: пределы проверяет сервер *)
		mutTicketNoAuth* = 8;	(* тег AEAD тикета без хранения не проверяется *)
		mutNoStrike* = 9;	(* реестр повторов ранних данных (тикеты без хранения) выключен *)
		mutNoPrevKey* = 10;	(* тикет под прежним ключом после ротации не принимается *)
		mutClientBadTicket* = 11;	(* клиент портит последний байт состояния в тикете: подлинность проверяет сервер *)
		mutNoMustStaple* = 12;	(* клиент не требует OCSP-ответ у сертификата с tls_feature status_request (ADR 0146) *)
		mutAiaHard* = 13;	(* клиент, спрашивающий OCSP по AIA: нет ответа — отказ вместо мягкого пропуска (ADR 0169) *)
		mutAiaIgnore* = 14;	(* клиент: ответ revoked, неверная подпись или nonce по AIA не дают отказа (ADR 0169) *)
		mutAiaAlways* = 15;	(* клиент спрашивает по AIA, хотя запрос не включён (ADR 0169) *)
		mutNoEctx* = 16;	(* QUIC: отпечаток контекста ранних данных из тикета не сверяется (ADR 0145, 0189) *)
		mutNoCaStaple* = 17;	(* клиент не проверяет OCSP-ответы центров цепочки (TLS 1.3, ADR 0192) *)
		mutExp12NoCtxLen* = 18;	(* экспортёр TLS 1.2: пустой контекст как отсутствующий (длина не входит в seed) *)
		maxStaples* = 5;	(* OCSP-ответов в цепочке сервера TLS 1.3: лист (0) и до 4 центров (ADR 0192) *)
	(* Тикеты без хранения (ADR 0140): версия, имя ключа 8, nonce 12, ChaCha20-Poly1305(состояние), тег 16. Версия 2
	   (ADR 0145): в состоянии ещё 16 байтов отпечатка контекста ранних данных QUIC. *)
		TkVersion = 2X;
		EctxLen = 16;	(* отпечаток контекста ранних данных QUIC: начало SHA-256 *)
		TkNameLen* = 8;	(* длина имени ключа тикетов без хранения *)
		TkHead = 1 + TkNameLen + 12;
		TkOverhead = TkHead + 16;
		TkMaxState = 2 + 8 + 4 + 4 + 1 + 1 + 31 + 1 + MaxTLS13Secret + EctxLen;
		StrikeSlots = 4096;	(* реестр отпечатков ClientHello с ранними данными: открытая адресация *)
		StrikeProbe = 16;
		StrikeKeepMs = 2 * AgeWindowMs;	(* повтор старше этого отвергнет проверка возраста *)

	TYPE
		Staple = POINTER TO ARRAY OF SHORTCHAR;	(* DER OCSPResponse *)

		(* Эфемерная группа ECDHE: открытый ключ в формате TLS и
		   общий секрет. Реализации: X25519 (шаг 1), P-256/P-384
		   (шаг 2). *)
		Group = POINTER TO ABSTRACT RECORD
			id : AO.SIGNED32;
			publicLen, secretLen : AO.SIZE;
			client : BOOLEAN;	(* сторона клиента: гибрид сам порождает ключ ML-KEM; сервер получает долю ответом на Shared *)
			publicKey : POINTER TO ARRAY OF SHORTCHAR
		END;
		X25519Group = POINTER TO RECORD(Group)
			keys : X25519.X25519KeyPair
		END;
		(* X25519MLKEM768: у клиента — ключи X25519 и ML-KEM-768, у сервера — только ключ X25519, доля ответа появляется
		   после Shared (инкапсуляция по ключу клиента). *)
		HybridGroup = POINTER TO RECORD(Group)
			keys : X25519.X25519KeyPair;
			kemDk : POINTER TO ARRAY OF SHORTCHAR
		END;
		(* SecP384r1MLKEM1024 (curve # NIL: точка P-384 первой, затем ML-KEM-1024) и MLKEM1024 (curve = NIL). *)
		KemGroup = POINTER TO RECORD(Group)
			curve : EC.Curve;
			priv : EC.BigInt;
			kemDk : POINTER TO ARRAY OF SHORTCHAR
		END;
		EcGroup = POINTER TO RECORD(Group)
			curve : EC.Curve;
			priv : EC.BigInt
		END;

		(* AEAD записи TLS 1.2: Seal/Open, длины nonce и тега.
		   GCM — 4 байта соли и 8 байт явного nonce в записи;
		   ChaCha20-Poly1305 (RFC 7905) — 12 байт соли, nonce из
		   номера записи, явной части нет. *)
		RecordAEAD = POINTER TO ABSTRACT RECORD
			tagLen, explicitLen, saltLen : AO.SIZE
		END;
		GcmRecordAEAD = POINTER TO RECORD(RecordAEAD)
			mode : Gcm.GcmMode;
			cipher : Ciphers.Cipher;
			salt : ARRAY 4 OF SHORTCHAR
		END;
		ChaChaRecordAEAD = POINTER TO RECORD(RecordAEAD)
			key : ARRAY 32 OF SHORTCHAR;
			nonce : ARRAY 12 OF SHORTCHAR
		END;

		(* AEAD записи TLS 1.3 (RFC 8446, 5.2): nonce = iv XOR seq
		   (12 байт, seq справа), явной части в записи нет, открытый
		   текст — данные || внутренний тип. *)
		RecordAEAD13 = POINTER TO ABSTRACT RECORD
			tagLen : AO.SIZE
		END;
		GcmRecordAEAD13 = POINTER TO RECORD(RecordAEAD13)
			mode : Gcm.GcmMode;
			cipher : Ciphers.Cipher;
			iv : ARRAY MaxTLS13IV OF SHORTCHAR
		END;
		ChaChaRecordAEAD13 = POINTER TO RECORD(RecordAEAD13)
			key : ARRAY 32 OF SHORTCHAR;
			iv : ARRAY MaxTLS13IV OF SHORTCHAR
		END;

		SecurityParameters = POINTER TO EXTENSIBLE RECORD
			cipherSuite, cipherKeySize : AO.SIGNED32;
			clientRandom, serverRandom : ARRAY 32 OF SHORTCHAR;
			PRFAlgorithm : ARRAY 32 OF SHORTCHAR
		END;
		ConnectionState = POINTER TO EXTENSIBLE RECORD
			cipher : Ciphers.Cipher;
			aead : RecordAEAD;
			mac : HMAC.HMac;
			recordSeq : DoubleLong;
			cipherKey : ARRAY 32 OF SHORTCHAR;
			iv : ARRAY 16 OF SHORTCHAR;
			macSecret : ARRAY 32 OF SHORTCHAR
		END;
		(* Номер записи (64 бита двумя половинами): значением в Connection (TLS 1.3) и в ConnectionState (TLS 1.2). *)
		SeqRec = RECORD
			numH, numL : AO.SIGNED32
		END;
		DoubleLong = POINTER TO SeqRec;
		PHash = POINTER TO EXTENSIBLE RECORD
			hMac : HMAC.HMac
		END;
		PRF = POINTER TO EXTENSIBLE RECORD
			pMD5, pSHA : PHash;
			pHash : PHash
		END;
		Policy* = POINTER TO EXTENSIBLE RECORD
			cipherSuites : ARRAY Suites OF AO.SIGNED32;
			nofCipherSuites : AO.SIZE;
			sessionResumptionEnabled : BOOLEAN;
			sessionLifetime : AO.SIGNED32;
			version : ARRAY 2 OF SHORTCHAR;
			cnsa : BOOLEAN	(* режим CNSA (Context.SetCnsa, ADR 0082) *)
		END;
		Session = POINTER TO EXTENSIBLE RECORD
			id : ARRAY 32 OF SHORTCHAR;
			idLength : AO.SIZE;
			resumable : BOOLEAN;
			cipherSuite : AO.SIGNED32;
			preMasterSecret, masterSecret : ARRAY 48 OF SHORTCHAR;
			preMasterSecretLen:INTEGER;
			lifetime : AO.SIGNED32;
			next : Session;
			sessionInvalidator : SessionInvalidator;
		END;
		Context* = POINTER TO EXTENSIBLE RECORD
			policy : Policy;
			rsaCertificate : ARRAY 10000 OF SHORTCHAR;
			rsaPrivateKey, rsaPublicKey : CryptoRSA.Key;
			ecCurve : EC.Curve;
			ecPrivate : EC.BigInt;
			mldsaSet : AO.SIGNED32;	(* закрытый ключ ML-DSA сервера: набор 44/65/87 и разобранный ключ *)
			mldsaSk : X509.MlDsaKey;
			slhdsaSet : AO.SIGNED32;	(* закрытый ключ SLH-DSA сервера: набор по CryptoSLHDSA и ключ 4n байт *)
			slhdsaSk : X509.SlhDsaKey;
			lengthOfRsaCertificate : AO.SIZE;
			sessionCache : ARRAY SessionHashtableSize OF Session;
			active : BOOLEAN;
			sessionCacheCleaner : SessionCacheCleaner;
			(* Проверка сертификатов: доверенные корни, своя цепочка,
			   необязательный клиентский сертификат. *)
			trustedRoots : X509.Certificate;
			handshakeMs : LONGINT;	(* общий срок рукопожатия на сервере в Accept, мс; 0 — без срока *)
			alpn : ARRAY 128 OF SHORTCHAR;	(* протоколы ALPN через запятую, по убыванию предпочтения; пусто — без ALPN *)
			sniCtx : ARRAY MaxSniContexts OF Context;	(* виртуальные хосты: контекст со своим сертификатом на имя *)
			sniName : ARRAY MaxSniContexts OF ARRAY 128 OF SHORTCHAR;
			sniCount : INTEGER;
			certChain : X509.Certificate;
			clientCertChain : X509.Certificate;
			clientPrivateKey : CryptoRSA.Key;
			clientEcCurve : EC.Curve;
			clientEcPrivate : EC.BigInt;
			clientMldsaSet : AO.SIGNED32;
			clientMldsaSk : X509.MlDsaKey;
			clientSlhdsaSet : AO.SIGNED32;
			clientSlhdsaSk : X509.SlhDsaKey;
			requireClientCert : BOOLEAN;
			verifyFlags : SET;
			owned : BOOLEAN;
			ticketsOn : BOOLEAN;	(* сервер выдаёт тикеты возобновления (по умолчанию нет) *)
			ticketLifetime : LONGINT;	(* срок тикета, секунды *)
			earlyMax : LONGINT;	(* сервер принимает ранние данные до стольких байтов; 0 — выключено (по умолчанию) *)
			quicEarly : BOOLEAN;	(* клиент QUIC предлагает 0-RTT, если тикет позволяет (ADR 0145) *)
			srvTickets : ServerTickets; srvNext, issued : INTEGER;
			cliTickets : ClientTickets; cliNext : INTEGER;
			stateless : BOOLEAN;	(* тикеты без хранения: состояние зашифровано в самом тикете (ADR 0140) *)
			tkStore : TicketStore;	(* хранилище ключей тикетов и реестра повторов 0-RTT (ADR 0165); NIL — тикетов без хранения нет *)
			tkMem : MemTicketStore;	(* реализация по умолчанию: в памяти процесса *)
			ocspMode : INTEGER;	(* клиент: 0 — не просить OCSP-ответ, 1 — просить и проверять, если пришёл, 2 — требовать *)
			ocspAiaMs : INTEGER;	(* клиент: > 0 — без проверенного степлинга спросить ответчика из AIA листа, предел мс (ADR 0169) *)
			ocspResp : ARRAY maxStaples OF Staple;	(* сервер: готовые OCSPResponse для вложения в записи цепочки (степлинг): 0 — лист, k — k-й центр *)
			noPqHybrid : BOOLEAN	(* политика: гибрид X25519MLKEM768 выключен (по умолчанию включён и предпочитается) *)
		END;
		(* Тикет сервера (запись в памяти, а не зашифрованный тикет): по идентификатору находится PSK. Хранить состояние
		   нужно, чтобы гасить тикет после ранних данных (RFC 8446, 8.1: одноразовость). *)
		ServerTicket = RECORD
			used, earlyUsed, earlyOk : BOOLEAN;
			id : ARRAY TicketIdLen OF SHORTCHAR;
			psk : ARRAY MaxTLS13Secret OF SHORTCHAR;
			pskLen : AO.SIZE;
			suite : AO.SIGNED32;
			ageAdd, issued : LONGINT;
			lifetime : LONGINT;
			alpn : ARRAY 32 OF SHORTCHAR;
			ectx : ARRAY EctxLen OF SHORTCHAR	(* отпечаток контекста ранних данных QUIC при выдаче (нули вне QUIC) *)
		END;
		ServerTickets = POINTER TO ARRAY OF ServerTicket;
		(* Ключ тикетов без хранения: имя (по нему сервер узнаёт ключ) и ключ шифрования выводятся из исходных 32 байтов, поэтому
		   процессы с одним исходным ключом понимают тикеты друг друга. *)
		TicketKey* = RECORD
			on- : BOOLEAN;
			name- : ARRAY TkNameLen OF SHORTCHAR;
			enc- : ARRAY 32 OF SHORTCHAR;
			born- : LONGINT	(* время вывода, мс (NowMs) *)
		END;
		(** Хранилище тикетов без хранения (ADR 0165): ключи тикетов и реестр повторов ранних данных. По умолчанию — в памяти
			процесса (MemTicketStore, Context.SetStatelessTickets / SetTicketKey); другая реализация (например, общая для
			процессов) ставится Context.SetTicketStore. Методы зовутся из рукопожатия сервера, по одному на тикет. *)
		TicketStore* = POINTER TO ABSTRACT RECORD END;
		Strike = RECORD
			on : BOOLEAN;
			fp : ARRAY 16 OF SHORTCHAR;
			at : LONGINT
		END;
		Strikes = POINTER TO ARRAY OF Strike;
		MemTicketStore = POINTER TO RECORD (TicketStore)
			keys : ARRAY 2 OF TicketKey;	(* 0 — текущий (им шифруются новые), 1 — прежний (только расшифровка) *)
			period : LONGINT;	(* автоматическая ротация ключа, секунды; 0 — нет *)
			strikes : Strikes	(* реестр повторов ранних данных; выделяется при первом 0-RTT *)
		END;
		ClientTicket = RECORD
			used : BOOLEAN;
			name : ARRAY 128 OF SHORTCHAR;
			ticket : POINTER TO ARRAY OF SHORTCHAR;
			ticketLen : AO.SIZE;
			psk : ARRAY MaxTLS13Secret OF SHORTCHAR;
			pskLen : AO.SIZE;
			suite : AO.SIGNED32;
			ageAdd, received, lifetime, maxEarly : LONGINT;
			qp : POINTER TO ARRAY OF SHORTCHAR	(* QUIC: параметры транспорта сервера на момент тикета (RFC 9000, 7.4.1) *)
		END;
		ClientTickets = POINTER TO ARRAY OF ClientTicket;
		(** Приёмник открытого текста автомата: вместо трубы приложения. *)
		PlainSink* = POINTER TO ABSTRACT RECORD END;
		(* Состояние одного рукопожатия: нужно, пока оно идёт; после него отпускается (TrimHandshake). *)
		HsState = POINTER TO RECORD
			sharedSecret : ARRAY MaxSharedSecret OF SHORTCHAR;
			sharedLen : AO.SIZE;
			clientSigSchemes : SET;
			haveSigSchemes : BOOLEAN;
			clientGroups : SET;
			haveGroups : BOOLEAN;
			serverScheme : AO.SIGNED32;
			negotiatedSigScheme : AO.SIGNED32;
			finishedDigest : ARRAY 64 OF SHORTCHAR;
			clientHsSecret, serverHsSecret, masterSecret13 : ARRAY MaxTLS13Secret OF SHORTCHAR;
			clientAppSecret, serverAppSecret : ARRAY MaxTLS13Secret OF SHORTCHAR;
			compatSessionId : ARRAY 32 OF SHORTCHAR;
			compatSessionLen : AO.SIZE;
			shareCount : AO.SIZE;
			shareGroup : ARRAY MaxTLS13Shares OF AO.SIGNED32;
			shareLen : ARRAY MaxTLS13Shares OF AO.SIZE;
			shareOfs : ARRAY MaxTLS13Shares OF AO.SIZE;
			sharePub : POINTER TO ARRAY OF SHORTCHAR;	(* доли известных групп подряд; ответ сервера у клиента — с нуля *)
			targetGroup : AO.SIGNED32;
			appDigest : ARRAY 64 OF SHORTCHAR;
			appDigestLen : AO.SIZE;
			(* PSK: клиент — предложенный, сервер — выбранный; тикет клиента; разбор pre_shared_key сервером *)
			psk : ARRAY MaxTLS13Secret OF SHORTCHAR;
			pskLen : AO.SIZE;
			pskSuite : AO.SIGNED32;
			pskAccepted, earlyOffered, earlyAccepted : BOOLEAN;
			ticket : POINTER TO ARRAY OF SHORTCHAR;
			ticketLen : AO.SIZE;
			pskAgeAdd, pskReceived, pskMaxEarly : LONGINT;
			pskTix : INTEGER;	(* сервер: номер тикета в кольце; -1 — тикет без хранения *)
			tk : ServerTicket;	(* сервер: состояние выбранного тикета (копия из кольца или расшифрованное); id — отпечаток binder *)
			pskSel, pskBindersAt, pskBinderPos, pskBinderLen : AO.SIZE;
			pskAgeObf : LONGINT;
			earlyTraffic : ARRAY MaxTLS13Secret OF SHORTCHAR;
			hsReadAEAD : RecordAEAD13;	(* сервер: ключи рукопожатия клиента, пока чтение идёт ранними ключами *)
			(* Перенесены из Connection (ADR 0196): нужны только рукопожатию. *)
			hsMD5send, hsMD5verify : CryptoMD5.Hash;	(* хеши транскрипта TLS 1.0/1.1 *)
			hsSHAsend, hsSHAverify : CryptoSHA1.Hash;
			hsHashSend, hsHashVerify : CryptoHashes.Hash;	(* хеши транскрипта TLS 1.2/1.3 *)
			pendingSecurityParameters : SecurityParameters;	(* итог — Connection.Suite() *)
			pendingWriteState, pendingReadState : ConnectionState;
			group : Group;	(* эфемерная группа ECDHE; итог — doneGroup *)
			group2 : Group;	(* клиент: вторая доля ClientHello (X25519 рядом с гибридом) *)
			(* Копия транскрипта рукопожатия: нужна, чтобы подписать CertificateVerify в середине, не разрушая текущий хеш
			   (GetHash дописывает паддинг). *)
			transcript : POINTER TO ARRAY OF SHORTCHAR;
			transcriptLen, transcriptCap : AO.SIZE;
			clientOffered13, hrrSeen, clientRandomSet : BOOLEAN;
			appReadAEAD, appWriteAEAD : RecordAEAD13;	(* ключи эпохи приложения, пока запись идёт ключами рукопожатия *)
			earlyAEAD : RecordAEAD13; earlySeq : SeqRec;	(* клиент: ключи ранних данных *)
			earlyBuf : POINTER TO ARRAY OF SHORTCHAR; earlyLen : AO.SIZE	(* клиент: ранние данные к отправке *)
		END;
		(* Секреты трафика TLS 1.3 обоих направлений и resumption_master_secret одним блоком (ADR 0196): нужны только
		   KeyUpdate и тикетам, не записи; выделяется при выводе секретов приложения, у TLS 1.2 его нет. *)
		Keys13 = POINTER TO RECORD
			readApp, writeApp, resMaster : ARRAY MaxTLS13Secret OF SHORTCHAR;
			expMaster : ARRAY MaxTLS13Secret OF SHORTCHAR	(* exporter_master_secret (RFC 8446, 7.5): ExportKeyingMaterial *)
		END;
		(* Входы экспортёра TLS 1.2 (RFC 5705): master_secret, client_random + server_random и PRF набора. Выделяется
		   один раз за рукопожатие TLS 1.2 (GenerateKeys), у TLS 1.3 его нет. *)
		Export12 = POINTER TO RECORD
			master : ARRAY 48 OF SHORTCHAR;
			randoms : ARRAY 64 OF SHORTCHAR;
			prf : ARRAY 16 OF SHORTCHAR
		END;
		(* Состояние QUIC (RFC 9001, ADR 0132): только у соединений NewQuic. Сообщения идут по уровням ключей 0 (Initial),
		   1 (Handshake), 2 (1-RTT) в очереди quicBuf, секреты забирает транспорт (QuicSecret). *)
		QuicState = POINTER TO RECORD
			quicLocal, quicPeer : POINTER TO ARRAY OF SHORTCHAR;	(* quic_transport_parameters: свои и второй стороны *)
			quicBuf : ARRAY 3 OF POINTER TO ARRAY OF SHORTCHAR;
			quicLen : ARRAY 3 OF INTEGER;
			quicAlert : INTEGER;
			quicHave : SET;	(* 0 c hs, 1 s hs, 2 c ap, 3 s ap, 4 c early: секрет выведен *)
			quicEctx : ARRAY EctxLen OF SHORTCHAR;	(* отпечаток контекста ранних данных (QuicEarlyContext) *)
			quicRemembered : POINTER TO ARRAY OF SHORTCHAR	(* клиент: параметры сервера из тикета, по которым идёт 0-RTT *)
		END;
		(* Запись соединения (ADR 0196): только то, что живёт всё соединение; поля рукопожатия — в hs (отпускается
		   TrimHandshake), QUIC — в qs, секреты TLS 1.3 — в keys. Булевы поля вместе — без дыр выравнивания. *)
		Connection* = POINTER TO EXTENSIBLE RECORD(TCP.Connection)
			conn : TCP.Connection;
			(* "in", "out" are tcp stream reader writers, decoded data from "in" stream pushes into appdatawriter and finaly to applicationDataPipe, cosumers read decoded data directly from  applicationDataPipe, appDataReader unused, consumers send raw data by Send and write encoded data into out *)
			in, appDataReader : Streams.Reader;
			out, appDataWriter : Streams.Writer;
			(* async bounded buffer*)
			applicationDataPipe : Pipes.Pipe; 
			context : Context;
			session : Session;
			outbuf, inbuf : POINTER TO ARRAY OF SHORTCHAR;	(* свои на соединение; у автомата (push) — общие на процесс *)
			hs : HsState;
			sink : PlainSink;
			currentWriteState, currentReadState : ConnectionState;
			asyncWriter : AsyncWriter;
			serverName : POINTER TO ARRAY OF SHORTCHAR;	(* точная длина; пусто — без имени *)
			clientName : POINTER TO ARRAY OF SHORTCHAR;	(* SNI, присланное клиентом (сторона сервера); NIL — не прислано *)
			(* Результаты проверки сертификатов. *)
			serverCert, clientCert : X509.Certificate;
			(* TLS 1.3 (RFC 8446): эпохи ключей записи. *)
			readAEAD, writeAEAD : RecordAEAD13;
			readSeq, writeSeq : SeqRec;
			keys : Keys13;
			exp12 : Export12;	(* TLS 1.2: входы экспортёра; NIL у TLS 1.3 *)
			earlyBytes, earlyLimit : LONGINT;	(* сервер: принято в ранней фазе и предел *)
			earlySkip : LONGINT;	(* сервер: сколько байтов отвергнутых ранних данных ещё можно пропустить *)
			qs : QuicState;	(* QUIC: NIL у соединений поверх TCP *)
			tlsErrorCause : AO.SIGNED32;
			handshakeState : AO.SIGNED32;
			doneSuite, doneGroup, doneScheme : AO.SIGNED32;	(* набор и группа, согласованные рукопожатием (после TrimHandshake объекты отпущены) *)
			alpnChosen : ARRAY 32 OF SHORTCHAR;	(* согласованный протокол ALPN; пусто — не согласован *)
			hash13 : ARRAY 32 OF SHORTCHAR;	(* имя хеша набора TLS 1.3 *)
			version : ARRAY 2 OF SHORTCHAR;
			push : BOOLEAN;	(* автомат: без трубы открытого текста, буферы общие, открытый текст — в sink *)
			client, trapped : BOOLEAN;
			serverNameSet : BOOLEAN;	(* имя задано SetServerName: не брать из адреса *)
			statusReq : BOOLEAN;	(* сервер: клиент прислал status_request *)
			stapleOk : BOOLEAN;	(* клиент: OCSP-ответ проверен *)
			aiaDone : BOOLEAN;	(* клиент: ответчик из AIA уже спрошен (TLS 1.2 проверяет дважды) *)
			peerVerified, certificateRequested, ownsContext, clientCertVerified : BOOLEAN;
			tls13 : BOOLEAN;
			resumed, earlyAcc, earlyPhase : BOOLEAN;	(* возобновлено по PSK; ранние данные приняты; чтение идёт ранними ключами *)
			quic : BOOLEAN	(* QUIC: qs # NIL *)
		END;
		
		ConnectionReceiver = POINTER TO RECORD(Streams.Receiver) conn: Connection END;
		ConnectionSender = POINTER TO RECORD(Streams.Sender) conn: Connection END;
		QuicRecv = POINTER TO RECORD (Streams.Receiver) END;	(* транспорта у QUIC нет: заглушки для SetConnection *)
		QuicSend = POINTER TO RECORD (Streams.Sender) END;
		AsyncWriter = POINTER TO RECORD(Pipes.AsyncAction);conn: Connection END;
		SessionInvalidator = POINTER TO RECORD(Services.Action) session:Session END;
		SessionCacheCleaner = POINTER TO RECORD(Services.Action) ctx:Context END;
		
	VAR
		pushIn, pushOut : POINTER TO ARRAY OF SHORTCHAR;
		systemCtx : Context;
		defaultCipherPolicy: Policy;
		LastCertError*: AO.SIGNED32;
		mutations*: SET;	(* порчи для тестов: mutNoBinder.. *)
		ocspAia*: PROCEDURE (leaf, issuer : X509.Certificate; ms : INTEGER): INTEGER;
			(* запрос OCSP клиентом по AIA листа (ставит CryptoOcspFetch при загрузке): X509.Ok — good; код CryptoX509 — ответ
			   получен и не принят (ErrRevoked, ErrBadSignature, ErrNonce, ...); -1 — ответа нет (сеть, срок, HTTP, разбор) *)
		LastOcspAia*: AO.SIGNED32;	(* итог последнего запроса по AIA (как у ocspAia); не трогается, если запроса не было *)
		LastCaStaples*: AO.SIGNED32;	(* клиент TLS 1.3: сколько OCSP-ответов центров цепочки проверено в последнем Certificate *)
		clockSkew*: LONGINT;	(* добавка к часам тикетов, мс — для тестов срока и возраста *)
		(** Размер буферов расшифрованных данных на соединение: труба
			приложения и буфер записи в неё. Большой буфер дорог сборщику
			мусора: он консервативно просматривает каждое слово. Транспорт
			узлов уменьшает его; по умолчанию — 1 МиБ. *)
		AppBufferSize*: AO.SIZE;


	(* ------------------- группа ECDHE ------------------- *)

	PROCEDURE (k: PlainSink) Plain* (IN data: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE), NEW, ABSTRACT;

	PROCEDURE (g: Group) Generate* , NEW, ABSTRACT;

	PROCEDURE (g: Group) Shared* (IN peer : ARRAY OF SHORTCHAR; peerLen : AO.SIZE;
			VAR secret : ARRAY OF SHORTCHAR; VAR secretLen : AO.SIZE): BOOLEAN, NEW, ABSTRACT;

	PROCEDURE (g: X25519Group) Generate ;
		VAR i : AO.SIZE;
	BEGIN
		X25519.GenerateKeyPair(g.keys);
		FOR i := 0 TO 31 DO
			g.publicKey[i] := g.keys.PublicKey[i]
		END;
		g.publicLen := 32;
		g.secretLen := 32
	END Generate;

	PROCEDURE (g: X25519Group) Shared (IN peer : ARRAY OF SHORTCHAR; peerLen : AO.SIZE;
			VAR secret : ARRAY OF SHORTCHAR; VAR secretLen : AO.SIZE): BOOLEAN;
		VAR ok : BOOLEAN; i : AO.SIZE; tmp, pk, sk : ARRAY 32 OF SHORTCHAR;
	BEGIN
		secretLen := 0;
		IF peerLen # 32 THEN
			RETURN FALSE
		END;
		FOR i := 0 TO 31 DO
			pk[i] := peer[i];
			sk[i] := g.keys.PrivateKey[i]
		END;
		ok := X25519.AgreementChecked(sk, pk, tmp);
		IF ~ok THEN
			RETURN FALSE
		END;
		FOR i := 0 TO 31 DO
			secret[i] := tmp[i]
		END;
		secretLen := 32;
		RETURN TRUE
	END Shared;

	PROCEDURE (g: HybridGroup) Generate ;
		VAR i : AO.SIZE; ek : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		X25519.GenerateKeyPair(g.keys);
		g.secretLen := 64;
		IF g.client THEN
			NEW(ek, MLKEM.EkSize(768)); NEW(g.kemDk, MLKEM.DkSize(768));
			IF ~MLKEM.GenerateKey(768, ek^, g.kemDk^) THEN g.publicLen := 0; RETURN END;
			FOR i := 0 TO 1183 DO g.publicKey[i] := ek[i] END;
			FOR i := 0 TO 31 DO g.publicKey[1184 + i] := g.keys.PublicKey[i] END;
			g.publicLen := HybridClientShare
		ELSE
			g.publicLen := 0
		END
	END Generate;

	PROCEDURE (g: HybridGroup) Shared (IN peer : ARRAY OF SHORTCHAR; peerLen : AO.SIZE;
			VAR secret : ARRAY OF SHORTCHAR; VAR secretLen : AO.SIZE): BOOLEAN;
		VAR i, kemLen : AO.SIZE; sk, pk, x : ARRAY 32 OF SHORTCHAR; kem, ct : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		secretLen := 0;
		IF g.client THEN kemLen := 1088 ELSE kemLen := 1184 END;
		IF (peerLen # kemLen + 32) OR (g.client & (g.kemDk = NIL)) THEN RETURN FALSE END;
		FOR i := 0 TO 31 DO pk[i] := peer[kemLen + i]; sk[i] := g.keys.PrivateKey[i] END;
		IF ~X25519.AgreementChecked(sk, pk, x) THEN RETURN FALSE END;
		NEW(kem, 32);
		IF g.client THEN
			IF ~MLKEM.Decaps(768, g.kemDk^, peer, kem^) THEN RETURN FALSE END
		ELSE
			NEW(ct, MLKEM.CtSize(768));
			IF ~MLKEM.Encapsulate(768, peer, kem^, ct^) THEN RETURN FALSE END;
			FOR i := 0 TO 1087 DO g.publicKey[i] := ct[i] END;
			FOR i := 0 TO 31 DO g.publicKey[1088 + i] := g.keys.PublicKey[i] END;
			g.publicLen := HybridServerShare
		END;
		FOR i := 0 TO 31 DO secret[i] := kem[i]; secret[32 + i] := x[i]; kem[i] := 0X; sk[i] := 0X; x[i] := 0X END;
		secretLen := 64;
		RETURN TRUE
	END Shared;

	PROCEDURE (g: KemGroup) Generate ;
		VAR raw : ARRAY 64 OF SHORTCHAR; x, y : EC.BigInt; ek : POINTER TO ARRAY OF SHORTCHAR;
			i, n, tries, off : AO.SIZE; ok : BOOLEAN;
	BEGIN
		off := 0; g.publicLen := 0;
		IF g.curve # NIL THEN
			n := 4 * g.curve.n; tries := 0; ok := FALSE;
			WHILE ~ok & (tries < 64) DO
				INC(tries);
				IF ~U.RandomBytesOk(raw, 0, n) THEN tries := 64
				ELSIF EC.OrderFromBytes(g.curve, raw, 0, n, g.priv) & EC.OrderInRange(g.curve, g.priv) THEN
					EC.ScalarMulBase(g.curve, g.priv, x, y, ok)
				END
			END;
			IF ~ok THEN RETURN END;
			EC.PointToBytes(g.curve, x, y, g.publicKey^);
			off := P384Share; g.secretLen := n + 32
		ELSE
			g.secretLen := 32
		END;
		IF g.client THEN
			NEW(ek, MLKEM.EkSize(1024)); NEW(g.kemDk, MLKEM.DkSize(1024));
			IF ~MLKEM.GenerateKey(1024, ek^, g.kemDk^) THEN RETURN END;
			FOR i := 0 TO KemShare1024 - 1 DO g.publicKey[off + i] := ek[i] END;
			g.publicLen := off + KemShare1024
		END
	END Generate;

	PROCEDURE (g: KemGroup) Shared (IN peer : ARRAY OF SHORTCHAR; peerLen : AO.SIZE;
			VAR secret : ARRAY OF SHORTCHAR; VAR secretLen : AO.SIZE): BOOLEAN;
		VAR i, off, n : AO.SIZE; x, y, sx : EC.BigInt; part, kem, ct : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		secretLen := 0;
		IF g.curve # NIL THEN off := P384Share ELSE off := 0 END;
		IF (peerLen # off + KemShare1024) OR (g.client & (g.kemDk = NIL)) THEN RETURN FALSE END;
		n := 0;
		IF g.curve # NIL THEN
			IF ~EC.PointFromBytes(g.curve, peer, P384Share, x, y) THEN RETURN FALSE END;
			IF ~EC.ECDH(g.curve, g.priv, x, y, sx) THEN RETURN FALSE END;
			n := 4 * g.curve.n;
			EC.GetBytes(g.curve, sx, secret, 0)
		END;
		NEW(part, KemShare1024);
		FOR i := 0 TO KemShare1024 - 1 DO part[i] := peer[off + i] END;
		NEW(kem, 32);
		IF g.client THEN
			IF ~MLKEM.Decaps(1024, g.kemDk^, part^, kem^) THEN RETURN FALSE END
		ELSE
			NEW(ct, MLKEM.CtSize(1024));
			IF ~MLKEM.Encapsulate(1024, part^, kem^, ct^) THEN RETURN FALSE END;
			FOR i := 0 TO KemShare1024 - 1 DO g.publicKey[off + i] := ct[i] END;
			g.publicLen := off + KemShare1024
		END;
		FOR i := 0 TO 31 DO secret[n + i] := kem[i]; kem[i] := 0X END;
		secretLen := n + 32;
		RETURN TRUE
	END Shared;

	PROCEDURE (g: EcGroup) Generate ;
		VAR raw : ARRAY 64 OF SHORTCHAR; x, y : EC.BigInt;
			n, tries : AO.SIZE; ok : BOOLEAN;
	BEGIN
		n := 4 * g.curve.n;
		tries := 0;
		ok := FALSE;
		WHILE ~ok & (tries < 64) DO
			INC(tries);
			IF ~U.RandomBytesOk(raw, 0, n) THEN
				tries := 64
			ELSIF EC.OrderFromBytes(g.curve, raw, 0, n, g.priv)
				& EC.OrderInRange(g.curve, g.priv) THEN
				EC.ScalarMulBase(g.curve, g.priv, x, y, ok)
			END
		END;
		IF ~ok THEN
			g.publicLen := 0;
			RETURN
		END;
		EC.PointToBytes(g.curve, x, y, g.publicKey^);
		g.publicLen := 1 + 8 * g.curve.n;
		g.secretLen := n
	END Generate;

	PROCEDURE (g: EcGroup) Shared (IN peer : ARRAY OF SHORTCHAR; peerLen : AO.SIZE;
			VAR secret : ARRAY OF SHORTCHAR; VAR secretLen : AO.SIZE): BOOLEAN;
		VAR x, y, sx : EC.BigInt; n : AO.SIZE;
	BEGIN
		secretLen := 0;
		IF (g.curve = NIL) OR (peerLen # 1 + 8 * g.curve.n) THEN
			RETURN FALSE
		END;
		IF ~EC.PointFromBytes(g.curve, peer, peerLen, x, y) THEN
			RETURN FALSE
		END;
		IF ~EC.ECDH(g.curve, g.priv, x, y, sx) THEN
			RETURN FALSE
		END;
		n := 4 * g.curve.n;
		EC.GetBytes(g.curve, sx, secret, 0);
		secretLen := n;
		RETURN TRUE
	END Shared;

	PROCEDURE NewGroupFor (id : AO.SIGNED32; client : BOOLEAN): Group;
		VAR g : X25519Group; e : EcGroup; h : HybridGroup; k : KemGroup;
	BEGIN
		IF (id = GroupSecp384r1MLKEM1024) OR (id = GroupMLKEM1024) THEN
			NEW(k);
			k.id := id; k.client := client;
			NEW(k.publicKey, HybridP384Share);
			IF id = GroupSecp384r1MLKEM1024 THEN k.curve := EC.P384() END;
			RETURN k
		ELSIF id = GroupX25519MLKEM768 THEN
			NEW(h);
			h.id := id; h.client := client;
			NEW(h.publicKey, HybridClientShare);
			h.secretLen := 64;
			RETURN h
		ELSIF id = GroupX25519 THEN
			NEW(g);
			NEW(g.publicKey, 32);
			g.id := GroupX25519;
			g.publicLen := 32;
			g.secretLen := 32;
			RETURN g
		ELSIF (id = GroupSecp256r1) OR (id = GroupSecp384r1) THEN
			NEW(e);
			e.id := id;
			IF id = GroupSecp256r1 THEN
				e.curve := EC.P256()
			ELSE
				e.curve := EC.P384()
			END;
			e.publicLen := 1 + 8 * e.curve.n;
			e.secretLen := 4 * e.curve.n;
			NEW(e.publicKey, e.publicLen);
			RETURN e
		END;
		RETURN NIL
	END NewGroupFor;

	PROCEDURE NewGroup* (id : AO.SIGNED32): Group;
	BEGIN
		RETURN NewGroupFor(id, FALSE)
	END NewGroup;

	(* ------------------- AEAD записи ------------------- *)

	PROCEDURE (a: RecordAEAD) Init* (cipher : Ciphers.Cipher; IN key : ARRAY OF SHORTCHAR;
			keyLen : AO.SIZE; IN iv : ARRAY OF SHORTCHAR), NEW, ABSTRACT;

	PROCEDURE (a: RecordAEAD) Seal* (IN plain : ARRAY OF SHORTCHAR; plainOfs, plainLen : AO.SIZE;
			IN aad : ARRAY OF SHORTCHAR; aadLen : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			VAR out : ARRAY OF SHORTCHAR; outOfs : AO.SIZE;
			VAR explicit : ARRAY OF SHORTCHAR; VAR tag : ARRAY OF SHORTCHAR), NEW, ABSTRACT;

	PROCEDURE (a: RecordAEAD) Open* (IN cipherText : ARRAY OF SHORTCHAR; cipherOfs, cipherLen : AO.SIZE;
			IN aad : ARRAY OF SHORTCHAR; aadLen : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			IN explicit : ARRAY OF SHORTCHAR; IN tag : ARRAY OF SHORTCHAR;
			VAR plain : ARRAY OF SHORTCHAR; plainOfs : AO.SIZE): BOOLEAN, NEW, ABSTRACT;

	PROCEDURE (a: GcmRecordAEAD) Init (cipher : Ciphers.Cipher; IN key : ARRAY OF SHORTCHAR;
			keyLen : AO.SIZE; IN iv : ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		a.cipher := cipher;
		FOR i := 0 TO 3 DO
			a.salt[i] := iv[i]
		END
	END Init;

	PROCEDURE (a: GcmRecordAEAD) Seal (IN plain : ARRAY OF SHORTCHAR; plainOfs, plainLen : AO.SIZE;
			IN aad : ARRAY OF SHORTCHAR; aadLen : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			VAR out : ARRAY OF SHORTCHAR; outOfs : AO.SIZE;
			VAR explicit : ARRAY OF SHORTCHAR; VAR tag : ARRAY OF SHORTCHAR);
		VAR nonce : ARRAY 12 OF SHORTCHAR; i : AO.SIZE;
	BEGIN
		FOR i := 0 TO 3 DO
			nonce[i] := a.salt[i]
		END;
		FOR i := 0 TO 7 DO
			nonce[4 + i] := seq[i];
			explicit[i] := seq[i]
		END;
		a.mode.Init(a.cipher, nonce, 12);
		a.mode.Encrypt(plain, aad, plainOfs, plainLen, aadLen, 8 * a.tagLen, out, tag, outOfs)
	END Seal;

	PROCEDURE (a: GcmRecordAEAD) Open (IN cipherText : ARRAY OF SHORTCHAR; cipherOfs, cipherLen : AO.SIZE;
			IN aad : ARRAY OF SHORTCHAR; aadLen : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			IN explicit : ARRAY OF SHORTCHAR; IN tag : ARRAY OF SHORTCHAR;
			VAR plain : ARRAY OF SHORTCHAR; plainOfs : AO.SIZE): BOOLEAN;
		VAR nonce : ARRAY 12 OF SHORTCHAR; i, res : AO.SIZE;
	BEGIN
		FOR i := 0 TO 3 DO
			nonce[i] := a.salt[i]
		END;
		FOR i := 0 TO 7 DO
			nonce[4 + i] := explicit[i]
		END;
		a.mode.Init(a.cipher, nonce, 12);
		a.mode.Decrypt(cipherText, aad, tag, cipherOfs, cipherLen, aadLen,
			8 * a.tagLen, plain, plainOfs, res);
		RETURN res = 0
	END Open;

	PROCEDURE (a: ChaChaRecordAEAD) Init (cipher : Ciphers.Cipher; IN key : ARRAY OF SHORTCHAR;
			keyLen : AO.SIZE; IN iv : ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		FOR i := 0 TO 31 DO
			a.key[i] := key[i]
		END;
		FOR i := 0 TO 11 DO
			a.nonce[i] := iv[i]
		END
	END Init;

	(* RFC 7905: nonce = write_iv XOR seq_num(64), дополненный слева
	   четырьмя нулями; явной части nonce в записи нет. *)
	PROCEDURE (a: ChaChaRecordAEAD) Seal (IN plain : ARRAY OF SHORTCHAR; plainOfs, plainLen : AO.SIZE;
			IN aad : ARRAY OF SHORTCHAR; aadLen : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			VAR out : ARRAY OF SHORTCHAR; outOfs : AO.SIZE;
			VAR explicit : ARRAY OF SHORTCHAR; VAR tag : ARRAY OF SHORTCHAR);
		VAR n : ARRAY 12 OF SHORTCHAR; i : AO.SIZE;
	BEGIN
		FOR i := 0 TO 11 DO
			n[i] := a.nonce[i]
		END;
		FOR i := 0 TO 7 DO
			n[4 + i] := SHORT(CHR(ORD(BITS(ORD(n[4 + i])) / BITS(ORD(seq[i])))))
		END;
		ChaCha20.Encrypt(a.key, n, aad, aadLen, plain, plainLen, out, tag)
	END Seal;

	PROCEDURE (a: ChaChaRecordAEAD) Open (IN cipherText : ARRAY OF SHORTCHAR; cipherOfs, cipherLen : AO.SIZE;
			IN aad : ARRAY OF SHORTCHAR; aadLen : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			IN explicit : ARRAY OF SHORTCHAR; IN tag : ARRAY OF SHORTCHAR;
			VAR plain : ARRAY OF SHORTCHAR; plainOfs : AO.SIZE): BOOLEAN;
		VAR n : ARRAY 12 OF SHORTCHAR; i : AO.SIZE; tmp : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		FOR i := 0 TO 11 DO
			n[i] := a.nonce[i]
		END;
		FOR i := 0 TO 7 DO
			n[4 + i] := SHORT(CHR(ORD(BITS(ORD(n[4 + i])) / BITS(ORD(seq[i])))))
		END;
		(* ChaCha20.Decrypt не принимает смещение; копируем фрагмент. *)
		NEW(tmp, cipherLen);
		FOR i := 0 TO cipherLen - 1 DO
			tmp^[i] := cipherText[cipherOfs + i]
		END;
		IF ~ChaCha20.Decrypt(a.key, n, aad, aadLen, tmp^, cipherLen, tag, plain) THEN
			RETURN FALSE
		END;
		(* Результат уже записан в plain с нулевого смещения; переносим. *)
		IF plainOfs > 0 THEN
			FOR i := cipherLen - 1 TO 0 BY (-1) DO
				plain[plainOfs + i] := plain[i]
			END
		END;
		RETURN TRUE
	END Open;

	PROCEDURE NewGcmRecordAEAD (): RecordAEAD;
		VAR a : GcmRecordAEAD;
	BEGIN
		NEW(a);
		NEW(a.mode);
		a.tagLen := 16;
		a.explicitLen := 8;
		a.saltLen := 4;
		RETURN a
	END NewGcmRecordAEAD;

	PROCEDURE NewChaChaRecordAEAD (): RecordAEAD;
		VAR a : ChaChaRecordAEAD;
	BEGIN
		NEW(a);
		a.tagLen := 16;
		a.explicitLen := 0;
		a.saltLen := 12;
		RETURN a
	END NewChaChaRecordAEAD;

	(* ------------------- AEAD записи TLS 1.3 ------------------- *)

	PROCEDURE (a: RecordAEAD13) Init* (cipher : Ciphers.Cipher; IN key : ARRAY OF SHORTCHAR;
			keyLen : AO.SIZE; IN iv : ARRAY OF SHORTCHAR), NEW, ABSTRACT;

	PROCEDURE (a: RecordAEAD13) Seal* (VAR plain : ARRAY OF SHORTCHAR;
			plainOfs, plainLen : AO.SIZE; innerType : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			VAR out : ARRAY OF SHORTCHAR; outOfs : AO.SIZE;
			VAR tag : ARRAY OF SHORTCHAR), NEW, ABSTRACT;

	PROCEDURE (a: RecordAEAD13) Open* (IN cipherText : ARRAY OF SHORTCHAR; cipherOfs, cipherLen : AO.SIZE;
			IN seq : ARRAY OF SHORTCHAR; IN tag : ARRAY OF SHORTCHAR;
			VAR plain : ARRAY OF SHORTCHAR; plainOfs : AO.SIZE;
			VAR innerType, plainLen : AO.SIZE): BOOLEAN, NEW, ABSTRACT;

	PROCEDURE BuildNonce13 (IN iv, seq : ARRAY OF SHORTCHAR; VAR nonce : ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		FOR i := 0 TO MaxTLS13IV - 1 DO
			nonce[i] := iv[i]
		END;
		FOR i := 0 TO 7 DO
			nonce[4 + i] := SHORT(CHR(ORD(BITS(ORD(nonce[4 + i])) / BITS(ORD(seq[i])))))
		END
	END BuildNonce13;

	(* additional_data = opaque_type(23) || legacy_record_version(0303) ||
	   length(шифртекст вместе с тегом). *)
	PROCEDURE BuildAAD13 (cipherLen : AO.SIZE; VAR aad : ARRAY OF SHORTCHAR);
	BEGIN
		aad[0] := 17X;
		aad[1] := 3X;
		aad[2] := 3X;
		aad[3] := (*WARN CONV CAST*)SHORT(CHR(cipherLen DIV 256));
		aad[4] := (*WARN CONV CAST*)SHORT(CHR(cipherLen MOD 256))
	END BuildAAD13;

	PROCEDURE (a: GcmRecordAEAD13) Init (cipher : Ciphers.Cipher; IN key : ARRAY OF SHORTCHAR;
			keyLen : AO.SIZE; IN iv : ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		a.cipher := Ciphers.NewCipher("CryptoAES");
		a.cipher.InitKey(key, 8 * keyLen);
		a.mode.SetKey(a.cipher);	(* ключ один на AEAD: шифр дальше держит режим, на AES-NI — никто *)
		a.cipher := NIL;
		FOR i := 0 TO MaxTLS13IV - 1 DO
			a.iv[i] := iv[i]
		END
	END Init;

	PROCEDURE (a: GcmRecordAEAD13) Seal (VAR plain : ARRAY OF SHORTCHAR;
			plainOfs, plainLen : AO.SIZE; innerType : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			VAR out : ARRAY OF SHORTCHAR; outOfs : AO.SIZE;
			VAR tag : ARRAY OF SHORTCHAR);
		VAR nonce, aad : ARRAY 13 OF SHORTCHAR; total : AO.SIZE;
	BEGIN
		BuildNonce13(a.iv, seq, nonce);
		total := plainLen + 1 + a.tagLen;
		BuildAAD13(total, aad);
		plain[plainOfs + plainLen] := (*WARN CONV CAST*)SHORT(CHR(innerType));
		a.mode.Nonce(nonce, MaxTLS13IV);
		a.mode.Encrypt(plain, aad, plainOfs, plainLen + 1, 5, 8 * a.tagLen, out, tag, outOfs)
	END Seal;

	PROCEDURE (a: GcmRecordAEAD13) Open (IN cipherText : ARRAY OF SHORTCHAR; cipherOfs, cipherLen : AO.SIZE;
			IN seq : ARRAY OF SHORTCHAR; IN tag : ARRAY OF SHORTCHAR;
			VAR plain : ARRAY OF SHORTCHAR; plainOfs : AO.SIZE;
			VAR innerType, plainLen : AO.SIZE): BOOLEAN;
		VAR nonce, aad : ARRAY 13 OF SHORTCHAR; res, i : AO.SIZE;
	BEGIN
		plainLen := 0;
		innerType := 0;
		IF cipherLen < 1 THEN RETURN FALSE END;
		BuildNonce13(a.iv, seq, nonce);
		BuildAAD13(cipherLen + a.tagLen, aad);
		a.mode.Nonce(nonce, MaxTLS13IV);
		a.mode.Decrypt(cipherText, aad, tag, cipherOfs, cipherLen, 5,
			8 * a.tagLen, plain, plainOfs, res);
		IF res # 0 THEN RETURN FALSE END;
		(* RFC 8446, 5.4: тип — последний ненулевой байт; нули после
		   него — заполнение. Запись из одних нулей типа не содержит:
		   innerType остаётся 0, и вызывающий отвергает её. *)
		i := cipherLen - 1;
		WHILE (i > 0) & (ORD(plain[plainOfs + i]) = 0) DO DEC(i) END;
		IF ORD(plain[plainOfs + i]) # 0 THEN
			innerType := ORD(plain[plainOfs + i]);
			plainLen := i
		END;
		RETURN TRUE
	END Open;

	PROCEDURE (a: ChaChaRecordAEAD13) Init (cipher : Ciphers.Cipher; IN key : ARRAY OF SHORTCHAR;
			keyLen : AO.SIZE; IN iv : ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		FOR i := 0 TO 31 DO
			a.key[i] := key[i]
		END;
		FOR i := 0 TO MaxTLS13IV - 1 DO
			a.iv[i] := iv[i]
		END
	END Init;

	PROCEDURE (a: ChaChaRecordAEAD13) Seal (VAR plain : ARRAY OF SHORTCHAR;
			plainOfs, plainLen : AO.SIZE; innerType : AO.SIZE; IN seq : ARRAY OF SHORTCHAR;
			VAR out : ARRAY OF SHORTCHAR; outOfs : AO.SIZE;
			VAR tag : ARRAY OF SHORTCHAR);
		VAR nonce, aad : ARRAY 13 OF SHORTCHAR;
			tmp, tmp2 : POINTER TO ARRAY OF SHORTCHAR;
			i, total : AO.SIZE;
	BEGIN
		BuildNonce13(a.iv, seq, nonce);
		total := plainLen + 1 + a.tagLen;
		BuildAAD13(total, aad);
		(* ChaCha20-Poly1305 принимает только смещение 0: собираем
		   открытый текст с внутренним типом во временном буфере. *)
		NEW(tmp, plainLen + 1);
		NEW(tmp2, plainLen + 1);
		FOR i := 0 TO plainLen - 1 DO
			tmp^[i] := plain[plainOfs + i]
		END;
		tmp^[plainLen] := (*WARN CONV CAST*)SHORT(CHR(innerType));
		ChaCha20.Encrypt(a.key, nonce, aad, 5, tmp^, plainLen + 1, tmp2^, tag);
		FOR i := 0 TO plainLen DO
			out[outOfs + i] := tmp2^[i]
		END
	END Seal;

	PROCEDURE (a: ChaChaRecordAEAD13) Open (IN cipherText : ARRAY OF SHORTCHAR; cipherOfs, cipherLen : AO.SIZE;
			IN seq : ARRAY OF SHORTCHAR; IN tag : ARRAY OF SHORTCHAR;
			VAR plain : ARRAY OF SHORTCHAR; plainOfs : AO.SIZE;
			VAR innerType, plainLen : AO.SIZE): BOOLEAN;
		VAR nonce, aad : ARRAY 13 OF SHORTCHAR; tmp, tmp2 : POINTER TO ARRAY OF SHORTCHAR;
			i : AO.SIZE;
	BEGIN
		plainLen := 0;
		innerType := 0;
		IF cipherLen < 1 THEN RETURN FALSE END;
		BuildNonce13(a.iv, seq, nonce);
		BuildAAD13(cipherLen + a.tagLen, aad);
		NEW(tmp, cipherLen);
		NEW(tmp2, cipherLen);
		FOR i := 0 TO cipherLen - 1 DO
			tmp^[i] := cipherText[cipherOfs + i]
		END;
		IF ~ChaCha20.Decrypt(a.key, nonce, aad, 5, tmp^, cipherLen, tag, tmp2^) THEN
			RETURN FALSE
		END;
		FOR i := 0 TO cipherLen - 1 DO
			plain[plainOfs + i] := tmp2^[i]
		END;
		(* RFC 8446, 5.4: тип — последний ненулевой байт; хвост из нулей
		   — заполнение. Одни нули типа не дают (innerType = 0). *)
		i := cipherLen - 1;
		WHILE (i > 0) & (ORD(tmp2^[i]) = 0) DO DEC(i) END;
		IF ORD(tmp2^[i]) # 0 THEN
			innerType := ORD(tmp2^[i]);
			plainLen := i
		END;
		RETURN TRUE
	END Open;

	PROCEDURE IsTLS13Suite (cipherSuite : AO.SIGNED32): BOOLEAN;
	BEGIN
		RETURN (cipherSuite = TLS_AES_128_GCM_SHA256)
			OR (cipherSuite = TLS_AES_256_GCM_SHA384)
			OR (cipherSuite = TLS_CHACHA20_POLY1305_SHA256)
	END IsTLS13Suite;

	PROCEDURE NewRecordAEAD13 (cipherSuite : AO.SIGNED32): RecordAEAD13;
		VAR a : GcmRecordAEAD13; c : ChaChaRecordAEAD13;
	BEGIN
		IF (cipherSuite = TLS_AES_128_GCM_SHA256) OR (cipherSuite = TLS_AES_256_GCM_SHA384) THEN
			NEW(a);
			NEW(a.mode);
			a.tagLen := 16;
			RETURN a
		ELSIF cipherSuite = TLS_CHACHA20_POLY1305_SHA256 THEN
			NEW(c);
			c.tagLen := 16;
			RETURN c
		END;
		RETURN NIL
	END NewRecordAEAD13;

	(* Имя хеша и длина ключа набора TLS 1.3. *)
	PROCEDURE TLS13HashName (cipherSuite : AO.SIGNED32; VAR name : ARRAY OF SHORTCHAR);
	BEGIN
		(* Присваивание строки открытому массиву не копирует её;
		   имена задаются явно. *)
		(* "CryptoSHA" *)
		name[0] := 43X; name[1] := 72X; name[2] := 79X; name[3] := 70X;
		name[4] := 74X; name[5] := 6FX; name[6] := 53X; name[7] := 48X;
		name[8] := 41X;
		IF cipherSuite = TLS_AES_256_GCM_SHA384 THEN
			(* "384" *)
			name[9] := 33X; name[10] := 38X; name[11] := 34X
		ELSE
			(* "256" *)
			name[9] := 32X; name[10] := 35X; name[11] := 36X
		END;
		name[12] := 0X
	END TLS13HashName;

	PROCEDURE TLS13KeyLen (cipherSuite : AO.SIGNED32): AO.SIZE;
	BEGIN
		IF (cipherSuite = TLS_AES_128_GCM_SHA256) THEN
			RETURN 16
		END;
		RETURN 32
	END TLS13KeyLen;

	(* ------------------- ключевое расписание TLS 1.3 ------------------- *)

	PROCEDURE CopySecret (IN src : ARRAY OF SHORTCHAR; VAR dst : ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		FOR i := 0 TO MaxTLS13Secret - 1 DO
			dst[i] := src[i]
		END
	END CopySecret;

	PROCEDURE HashSize (IN hashName : ARRAY OF SHORTCHAR): AO.SIZE;
		VAR h : CryptoHashes.Hash;
	BEGIN
		h := CryptoHashes.NewHash(hashName);
		IF h = NIL THEN RETURN 0 END;
		RETURN h.size
	END HashSize;

	(* HKDF-Expand-Label (RFC 8446, 7.1):
	   HkdfLabel = uint16 length || uint8 len("tls13 "+label) ||
	               "tls13 " || label || uint8 context_len || context. *)
	PROCEDURE HKDFExpandLabel* (IN hashName : ARRAY OF SHORTCHAR;
			IN secret : ARRAY OF SHORTCHAR; secretLen : AO.SIZE;
			IN label : ARRAY OF SHORTCHAR; labelLen : AO.SIZE;
			IN context : ARRAY OF SHORTCHAR; contextLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; outLen : AO.SIZE): BOOLEAN;
		VAR info : ARRAY 255 OF SHORTCHAR;
			prefix : ARRAY 6 OF SHORTCHAR;
			i, infoLen : AO.SIZE;
	BEGIN
		IF (outLen < 0) OR (outLen > LEN(out)) OR (labelLen > 200)
			OR (contextLen < 0) OR (contextLen > LEN(context)) THEN
			RETURN FALSE
		END;
		(* "tls13 " *)
		prefix[0] := 74X; prefix[1] := 6CX; prefix[2] := 73X;
		prefix[3] := 31X; prefix[4] := 33X; prefix[5] := 20X;
		info[0] := (*WARN CONV CAST*)SHORT(CHR(outLen DIV 256));
		info[1] := (*WARN CONV CAST*)SHORT(CHR(outLen MOD 256));
		info[2] := (*WARN CONV CAST*)SHORT(CHR(6 + labelLen));
		FOR i := 0 TO 5 DO
			info[3 + i] := prefix[i]
		END;
		FOR i := 0 TO labelLen - 1 DO
			info[9 + i] := label[i]
		END;
		info[9 + labelLen] := (*WARN CONV CAST*)SHORT(CHR(contextLen));
		FOR i := 0 TO contextLen - 1 DO
			info[10 + labelLen + i] := context[i]
		END;
		infoLen := 10 + labelLen + contextLen;
		RETURN HKDF.Expand(hashName, secret, secretLen, info, infoLen, out, outLen)
	END HKDFExpandLabel;

	PROCEDURE TranscriptHashWith (IN hashName : ARRAY OF SHORTCHAR;
			IN transcript : ARRAY OF SHORTCHAR; transcriptLen : AO.SIZE;
			VAR digest : ARRAY OF SHORTCHAR; VAR digestLen : AO.SIZE): BOOLEAN;
		VAR h : CryptoHashes.Hash;
	BEGIN
		digestLen := 0;
		h := CryptoHashes.NewHash(hashName);
		IF h = NIL THEN RETURN FALSE END;
		h.Initialize;
		IF transcriptLen > 0 THEN
			IF transcriptLen > LEN(transcript) THEN RETURN FALSE END;
			h.Update(transcript, 0, transcriptLen)
		END;
		h.GetHash(digest, 0);
		digestLen := h.size;
		RETURN TRUE
	END TranscriptHashWith;

	(* Derive-Secret(Secret, Label, Messages):
	   HKDF-Expand-Label(Secret, Label, Transcript-Hash(Messages), Hash.length). *)
	PROCEDURE TLS13DeriveSecret* (IN hashName : ARRAY OF SHORTCHAR;
			IN secret : ARRAY OF SHORTCHAR; secretLen : AO.SIZE;
			IN label : ARRAY OF SHORTCHAR; labelLen : AO.SIZE;
			IN transcript : ARRAY OF SHORTCHAR; transcriptLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; VAR outLen : AO.SIZE): BOOLEAN;
		VAR digest : ARRAY 64 OF SHORTCHAR; digestLen : AO.SIZE;
	BEGIN
		IF ~TranscriptHashWith(hashName, transcript, transcriptLen, digest, digestLen) THEN
			RETURN FALSE
		END;
		RETURN HKDFExpandLabel(hashName, secret, secretLen, label, labelLen,
			digest, digestLen, out, digestLen)
	END TLS13DeriveSecret;

	(* TLS-Exporter (RFC 8446, 7.5): HKDF-Expand-Label(Derive-Secret(exporter_master_secret, label, ""), "exporter",
	   Hash(context), outLen). Метка — целиком, с префиксом «EXPORTER-» (RFC 5705); контекст — байты (пустой и
	   отсутствующий в TLS 1.3 одно и то же). *)
	PROCEDURE TLS13Exporter* (IN hashName : ARRAY OF SHORTCHAR;
			IN expSecret : ARRAY OF SHORTCHAR; secretLen : AO.SIZE;
			IN label : ARRAY OF SHORTCHAR; labelLen : AO.SIZE;
			IN context : ARRAY OF SHORTCHAR; contextLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; outLen : AO.SIZE): BOOLEAN;
		VAR empty : ARRAY 1 OF SHORTCHAR; d1, d2, ch : ARRAY 64 OF SHORTCHAR; n, hl : AO.SIZE;
	BEGIN
		IF (labelLen < 0) OR (labelLen > LEN(label)) OR (outLen <= 0) OR (outLen > LEN(out)) THEN RETURN FALSE END;
		empty[0] := 0X;
		IF ~TranscriptHashWith(hashName, empty, 0, d1, hl) THEN RETURN FALSE END;
		IF ~HKDFExpandLabel(hashName, expSecret, secretLen, label, labelLen, d1, hl, d2, hl) THEN RETURN FALSE END;
		IF ~TranscriptHashWith(hashName, context, contextLen, ch, n) THEN RETURN FALSE END;
		RETURN HKDFExpandLabel(hashName, d2, hl, "exporter", 8, ch, n, out, outLen)
	END TLS13Exporter;

	(* verify_data по готовому хешу транскрипта: в ReceiveFinished
	   транскрипт уже содержит принятый Finished, поэтому нужен
	   снимок до него. *)
	PROCEDURE TLS13FinishedFromHash (IN hashName : ARRAY OF SHORTCHAR;
			IN baseKey : ARRAY OF SHORTCHAR; baseKeyLen : AO.SIZE;
			IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; VAR outLen : AO.SIZE): BOOLEAN;
		VAR fk : ARRAY 64 OF SHORTCHAR; hl : AO.SIZE; h : HMAC.HMac;
	BEGIN
		outLen := 0;
		hl := HashSize(hashName);
		IF (hl = 0) OR (digestLen # hl) THEN RETURN FALSE END;
		IF ~HKDFExpandLabel(hashName, baseKey, baseKeyLen, "finished", 8,
				digest, 0, fk, hl) THEN
			RETURN FALSE
		END;
		NEW(h);
		h.Init(hashName);
		h.Initialize(fk, hl);
		h.Update(digest, 0, digestLen);
		h.GetMac(out, 0);
		outLen := hl;
		RETURN TRUE
	END TLS13FinishedFromHash;

	(* verify_data = HMAC(finished_key, Transcript-Hash(Messages)),
	   finished_key = HKDF-Expand-Label(base_key, "finished", "", Hash.length). *)
	PROCEDURE TLS13Finished* (IN hashName : ARRAY OF SHORTCHAR;
			IN baseKey : ARRAY OF SHORTCHAR; baseKeyLen : AO.SIZE;
			IN transcript : ARRAY OF SHORTCHAR; transcriptLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; VAR outLen : AO.SIZE): BOOLEAN;
		VAR digest : ARRAY 64 OF SHORTCHAR; digestLen : AO.SIZE;
	BEGIN
		outLen := 0;
		IF ~TranscriptHashWith(hashName, transcript, transcriptLen, digest, digestLen) THEN
			RETURN FALSE
		END;
		RETURN TLS13FinishedFromHash(hashName, baseKey, baseKeyLen, digest, digestLen,
			out, outLen)
	END TLS13Finished;

	PROCEDURE^ ParseCertificateChain13 (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; VAR staples : ARRAY OF Staple;
		VAR chain : X509.Certificate): BOOLEAN;

	PROCEDURE^ CertVerifyContent (IN context : ARRAY OF SHORTCHAR; contextLen : AO.SIZE;
		IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
		VAR out : ARRAY OF SHORTCHAR; VAR outLen : AO.SIZE);

	PROCEDURE^ IsGcmSuite (cipherSuite : AO.SIGNED32): BOOLEAN;
	PROCEDURE^ IsChaChaSuite (cipherSuite : AO.SIGNED32): BOOLEAN;

	PROCEDURE NewRecordAEAD (cipherSuite : AO.SIGNED32): RecordAEAD;
	BEGIN
		IF IsGcmSuite(cipherSuite) THEN
			RETURN NewGcmRecordAEAD()
		ELSIF IsChaChaSuite(cipherSuite) THEN
			RETURN NewChaChaRecordAEAD()
		END;
		RETURN NIL
	END NewRecordAEAD;

	(* ------------------- подпись рукопожатия ------------------- *)

	PROCEDURE IsGcmSuite (cipherSuite : AO.SIGNED32): BOOLEAN;
	BEGIN
		RETURN (cipherSuite = TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256)
			OR (cipherSuite = TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256)
			OR (cipherSuite = TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384)
			OR (cipherSuite = TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384)
	END IsGcmSuite;

	PROCEDURE IsChaChaSuite (cipherSuite : AO.SIGNED32): BOOLEAN;
	BEGIN
		RETURN (cipherSuite = TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256)
			OR (cipherSuite = TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256)
	END IsChaChaSuite;

	(* Сертификат сервера обязан быть того же вида, что и набор. *)
	PROCEDURE IsEcdsaSuite (cipherSuite : AO.SIGNED32): BOOLEAN;
	BEGIN
		RETURN (cipherSuite = TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256)
			OR (cipherSuite = TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384)
			OR (cipherSuite = TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256)
	END IsEcdsaSuite;

	PROCEDURE IsEcdheSuite (cipherSuite : AO.SIGNED32): BOOLEAN;
	BEGIN
		RETURN (cipherSuite = TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256)
			OR IsGcmSuite(cipherSuite) OR IsChaChaSuite(cipherSuite)
	END IsEcdheSuite;

	PROCEDURE SchemeBit (scheme : AO.SIGNED32): AO.SIGNED32;
	BEGIN
		CASE scheme OF
			SigRsaPkcs1Sha256 : RETURN 0
		|       SigRsaPkcs1Sha384 : RETURN 1
		|       SigEcdsaP256Sha256 : RETURN 2
		|       SigEcdsaP384Sha384 : RETURN 3
		|       SigRsaPssRsaeSha256 : RETURN 4
		|       SigRsaPssRsaeSha384 : RETURN 5
		|       SigEd25519 : RETURN 6
		|       SigMlDsa44 : RETURN 7
		|       SigMlDsa65 : RETURN 8
		|       SigMlDsa87 : RETURN 9
		ELSE
			IF (scheme >= SigSlhDsaFirst) & (scheme <= SigSlhDsaLast) THEN RETURN 10 + scheme - SigSlhDsaFirst END;
			RETURN (-1)
		END
	END SchemeBit;

	(* SLH-DSA: набор по CryptoSLHDSA (0 SHA2-128s, 1 SHAKE-128s, 2 SHA2-128f, ...) для кодовой точки схемы; -1 для остальных.
	   Кодовые точки идут парами в порядке 128s, 128f, 192s, 192f, 256s, 256f: сначала SHA-2, потом SHAKE. *)
	PROCEDURE SlhDsaSetOf (scheme : AO.SIGNED32): AO.SIGNED32;
	BEGIN
		IF (scheme >= SigSlhDsaFirst) & (scheme < SigSlhDsaFirst + 6) THEN RETURN 2 * (scheme - SigSlhDsaFirst) END;
		IF (scheme >= SigSlhDsaFirst + 6) & (scheme <= SigSlhDsaLast) THEN RETURN 2 * (scheme - SigSlhDsaFirst - 6) + 1 END;
		RETURN -1
	END SlhDsaSetOf;

	PROCEDURE SlhDsaScheme (set : AO.SIGNED32): AO.SIGNED32;
	BEGIN
		IF (set < 0) OR (set > 11) THEN RETURN 0 END;
		IF ODD(set) THEN RETURN SigSlhDsaFirst + 6 + set DIV 2 ELSE RETURN SigSlhDsaFirst + set DIV 2 END
	END SlhDsaScheme;

	(* Схема SLH-DSA, которую мы согласуем в TLS: рукопожатие не фрагментируется, а CertificateVerify вместе с четырьмя
	   байтами заголовка сообщения и четырьмя байтами схемы и длины обязан уместиться в одну запись (16384 байта) —
	   подходят 128s и 192s (подписи 7856 и 16224 байта); варианты f и 256s в сертификатах годятся, в TLS — нет (ADR 0109). *)
	PROCEDURE SlhDsaTlsOk (set : AO.SIGNED32): BOOLEAN;
	BEGIN
		RETURN (set >= 0) & (set <= 11) & (SLH.SigSize(set) + 8 <= MaxPlaintextLength)
	END SlhDsaTlsOk;

	PROCEDURE GroupBit (id : AO.SIGNED32): AO.SIGNED32;
	BEGIN
		CASE id OF
			GroupX25519 : RETURN 0
		|       GroupSecp256r1 : RETURN 1
		|       GroupSecp384r1 : RETURN 2
		|       GroupX25519MLKEM768 : RETURN 3
		|       GroupSecp384r1MLKEM1024 : RETURN 4
		|       GroupMLKEM1024 : RETURN 5
		ELSE
			RETURN (-1)
		END
	END GroupBit;

	PROCEDURE CertKeyCnsa (cert : X509.Certificate): BOOLEAN;
	(* Ключ сертификата из списка CNSA: ECDSA P-384 или RSA от 3072 бит. *)
	BEGIN
		IF cert = NIL THEN RETURN TRUE END;
		IF cert.keyType = X509.KeyRsa THEN
			RETURN (cert.publicKey # NIL) & Cnsa.RsaBitsOk(SHORT(cert.publicKey.modulus.BitSize()))
		ELSIF cert.keyType = X509.KeyEc THEN
			RETURN (cert.ecCurve # NIL) & Cnsa.CurveBitsOk(cert.ecCurve.nbits)
		ELSIF cert.keyType = X509.KeyMlDsa THEN
			RETURN cert.mldsaSet = 87
		END;
		RETURN FALSE
	END CertKeyCnsa;

	PROCEDURE ClientSchemeSupported (scheme : AO.SIGNED32): BOOLEAN;
		VAR b : AO.SIGNED32;
	BEGIN
		b := SchemeBit(scheme);
		RETURN (b >= 0) & (b <= 6)
	END ClientSchemeSupported;

	(* RFC 8446, 4.4.3: в CertificateVerify TLS 1.3 RSA-подпись обязана
	   быть RSASSA-PSS, даже если rsa_pkcs1_* есть в signature_algorithms;
	   схема обязана быть предложена второй стороной. И клиент в
	   signature_algorithms, и сервер в CertificateRequest называют один
	   и тот же набор из пяти схем (PKCS#1-256 они тоже называют, но для
	   CertificateVerify 1.3 он не годится). *)
	PROCEDURE CertificateVerifyScheme13 (scheme : AO.SIGNED32): BOOLEAN;
	BEGIN
		CASE scheme OF
			SigEcdsaP256Sha256, SigEcdsaP384Sha384,
			SigRsaPssRsaeSha256, SigRsaPssRsaeSha384,
			SigEd25519, SigMlDsa44, SigMlDsa65, SigMlDsa87 : RETURN TRUE
		ELSE
			RETURN (SlhDsaSetOf(scheme) >= 0) & SlhDsaTlsOk(SlhDsaSetOf(scheme))
		END
	END CertificateVerifyScheme13;

	PROCEDURE ServerHasEc (ctx : Context): BOOLEAN;
	BEGIN
		RETURN (ctx # NIL) & (ctx.certChain # NIL) & (ctx.certChain.keyType = X509.KeyEc)
			& (ctx.ecCurve # NIL)
	END ServerHasEc;

	PROCEDURE ServerHasRsa (ctx : Context): BOOLEAN;
	BEGIN
		RETURN (ctx # NIL) & (ctx.rsaPrivateKey # NIL)
	END ServerHasRsa;

	(* Набор должен подходить к ключу сертификата. *)
	PROCEDURE SuiteCompatible (ctx : Context; cipherSuite : AO.SIGNED32): BOOLEAN;
	BEGIN
		IF IsEcdsaSuite(cipherSuite) THEN
			RETURN ServerHasEc(ctx)
		END;
		RETURN ServerHasRsa(ctx)
	END SuiteCompatible;

	PROCEDURE ServerScheme (SELF : Connection): AO.SIGNED32;
		VAR offered : SET;
	BEGIN
		offered := SELF.hs.clientSigSchemes;
		IF ServerHasEc(SELF.context) THEN
			IF SELF.context.ecCurve.n = 8 THEN
				IF ~SELF.hs.haveSigSchemes OR (2 IN offered) THEN RETURN SigEcdsaP256Sha256 END
			ELSIF SELF.context.ecCurve.n = 12 THEN
				IF ~SELF.hs.haveSigSchemes OR (3 IN offered) THEN RETURN SigEcdsaP384Sha384 END
			END;
			RETURN 0
		END;
		IF ServerHasRsa(SELF.context) THEN
			IF ~SELF.hs.haveSigSchemes THEN RETURN SigRsaPkcs1Sha256 END;
			IF 4 IN offered THEN RETURN SigRsaPssRsaeSha256 END;
			IF 5 IN offered THEN RETURN SigRsaPssRsaeSha384 END;
			IF 0 IN offered THEN RETURN SigRsaPkcs1Sha256 END;
			IF 1 IN offered THEN RETURN SigRsaPkcs1Sha384 END
		END;
		RETURN 0
	END ServerScheme;

	PROCEDURE ServerGroup (SELF : Connection): AO.SIGNED32;
	BEGIN
		(* OpenSSL (и не только) требует в TLS 1.2, чтобы кривая
		   ECDSA-подписи совпадала с группой ECDHE. *)
		IF ServerHasEc(SELF.context) THEN
			IF SELF.context.ecCurve.n = 8 THEN
				IF ~SELF.hs.haveGroups OR (1 IN SELF.hs.clientGroups) THEN
					RETURN GroupSecp256r1
				END
			ELSIF SELF.context.ecCurve.n = 12 THEN
				IF ~SELF.hs.haveGroups OR (2 IN SELF.hs.clientGroups) THEN
					RETURN GroupSecp384r1
				END
			END;
			RETURN 0
		END;
		IF ~SELF.hs.haveGroups THEN RETURN GroupX25519 END;
		IF 0 IN SELF.hs.clientGroups THEN RETURN GroupX25519 END;
		IF 1 IN SELF.hs.clientGroups THEN RETURN GroupSecp256r1 END;
		IF 2 IN SELF.hs.clientGroups THEN RETURN GroupSecp384r1 END;
		RETURN 0
	END ServerGroup;

	PROCEDURE TLSNewHash (scheme : AO.SIGNED32): CryptoHashes.Hash;
	BEGIN
		CASE scheme OF
			SigRsaPkcs1Sha256, SigEcdsaP256Sha256, SigRsaPssRsaeSha256 :
				RETURN CryptoHashes.NewHash("CryptoSHA256")
		|       SigRsaPkcs1Sha384, SigEcdsaP384Sha384, SigRsaPssRsaeSha384 :
				RETURN CryptoHashes.NewHash("CryptoSHA384")
		ELSE
			RETURN NIL
		END
	END TLSNewHash;

	PROCEDURE DerToBig (c : EC.Curve; IN buf : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE;
			VAR v : EC.BigInt): BOOLEAN;
		VAR tmp : ARRAY 64 OF SHORTCHAR; n, start, i : AO.SIZE;
	BEGIN
		n := 4 * c.n;
		IF len <= 0 THEN RETURN FALSE END;
		start := 0;
		WHILE (start < len - 1) & (buf[ofs + start] = 0X) DO INC(start) END;
		(* Отрицательное число (старший бит без ведущего нуля). *)
		IF (start = 0) & (ORD(buf[ofs]) >= 128) THEN RETURN FALSE END;
		IF len - start > n THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO tmp[i] := 0X END;
		FOR i := start TO len - 1 DO
			tmp[n - (len - start) + (i - start)] := buf[ofs + i]
		END;
		RETURN EC.OrderFromBytes(c, tmp, 0, n, v)
	END DerToBig;

	(* Хеш как целое для ECDSA: если хеш короче порядка, он дополняется
	   нулями слева; если длиннее — берутся старшие 4n байт. *)
	PROCEDURE EcdsaHash (c : EC.Curve; IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
			VAR buf : ARRAY OF SHORTCHAR; VAR len : AO.SIZE): BOOLEAN;
		VAR n, i : AO.SIZE;
	BEGIN
		len := 0;
		IF (c = NIL) OR (digestLen <= 0) THEN RETURN FALSE END;
		n := 4 * c.n;
		FOR i := 0 TO n - 1 DO buf[i] := 0X END;
		IF digestLen >= n THEN
			FOR i := 0 TO n - 1 DO buf[i] := digest[i] END
		ELSE
			FOR i := 0 TO digestLen - 1 DO
				buf[n - digestLen + i] := digest[i]
			END
		END;
		len := n;
		RETURN TRUE
	END EcdsaHash;

	(* ECDSA-Sig-Value ::= SEQUENCE { r INTEGER, s INTEGER }. *)
	PROCEDURE EcdsaVerifyDer (c : EC.Curve; IN qx, qy : EC.BigInt;
			IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
			IN sig : ARRAY OF SHORTCHAR; sigOfs, sigLen : AO.SIZE): BOOLEAN;
		VAR r, s : EC.BigInt; pos, seqLen, rLen, sLen, hLen : AO.SIZE;
			hbuf : ARRAY 64 OF SHORTCHAR;
	BEGIN
		IF (c = NIL) OR (sigLen < 8) OR (sig[sigOfs] # 30X) THEN RETURN FALSE END;
		IF ~EcdsaHash(c, digest, digestLen, hbuf, hLen) THEN RETURN FALSE END;
		seqLen := ORD(sig[sigOfs + 1]);
		IF seqLen + 2 # sigLen THEN RETURN FALSE END;
		pos := sigOfs + 2;
		IF sig[pos] # 02X THEN RETURN FALSE END;
		rLen := ORD(sig[pos + 1]);
		IF pos + 2 + rLen + 2 > sigOfs + sigLen THEN RETURN FALSE END;
		IF ~DerToBig(c, sig, pos + 2, rLen, r) THEN RETURN FALSE END;
		INC(pos, 2 + rLen);
		IF sig[pos] # 02X THEN RETURN FALSE END;
		sLen := ORD(sig[pos + 1]);
		IF pos + 2 + sLen # sigOfs + sigLen THEN RETURN FALSE END;
		IF ~DerToBig(c, sig, pos + 2, sLen, s) THEN RETURN FALSE END;
		RETURN ECDSA.Verify(c, qx, qy, hbuf, hLen, r, s)
	END EcdsaVerifyDer;

	PROCEDURE PutDerInt (c : EC.Curve; IN v : EC.BigInt; VAR out : ARRAY OF SHORTCHAR;
			ofs : AO.SIZE): AO.SIZE;
		VAR raw : ARRAY 64 OF SHORTCHAR; n, start, len, i : AO.SIZE;
	BEGIN
		n := 4 * c.n;
		EC.OrderBytes(c, v, raw, 0);
		start := 0;
		WHILE (start < n - 1) & (raw[start] = 0X) DO INC(start) END;
		len := n - start;
		out[ofs] := 02X;
		IF ORD(raw[start]) >= 128 THEN
			out[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(len + 1));
			out[ofs + 2] := 0X;
			FOR i := 0 TO len - 1 DO out[ofs + 3 + i] := raw[start + i] END;
			RETURN 3 + len
		END;
		out[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(len));
		FOR i := 0 TO len - 1 DO out[ofs + 2 + i] := raw[start + i] END;
		RETURN 2 + len
	END PutDerInt;

	PROCEDURE EcdsaSignDer (c : EC.Curve; IN priv : EC.BigInt;
			IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
			VAR sig : ARRAY OF SHORTCHAR; sigOfs : AO.SIZE; VAR sigLen : AO.SIZE): BOOLEAN;
		VAR r, s : EC.BigInt; body : ARRAY 160 OF SHORTCHAR; n, m, pos, hLen : AO.SIZE;
			hbuf : ARRAY 64 OF SHORTCHAR;
	BEGIN
		sigLen := 0;
		IF (c = NIL) OR ~EcdsaHash(c, digest, digestLen, hbuf, hLen) THEN RETURN FALSE END;
		IF ~ECDSA.Sign(c, priv, hbuf, hLen, r, s) THEN RETURN FALSE END;
		pos := 2;
		INC(pos, PutDerInt(c, r, body, pos));
		INC(pos, PutDerInt(c, s, body, pos));
		n := pos - 2;
		body[0] := 30X;
		body[1] := (*WARN CONV CAST*)SHORT(CHR(n));
		IF n > 127 THEN RETURN FALSE END;
		IF sigOfs + 2 + n > LEN(sig) THEN RETURN FALSE END;
		FOR m := 0 TO 2 + n - 1 DO sig[sigOfs + m] := body[m] END;
		sigLen := 2 + n;
		RETURN TRUE
	END EcdsaSignDer;

	PROCEDURE TLSSignDigest (scheme : AO.SIGNED32; rsaKey : CryptoRSA.Key;
			ecCurve : EC.Curve; IN ecPriv : EC.BigInt;
			IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
			VAR sig : ARRAY OF SHORTCHAR; sigOfs : AO.SIZE; VAR sigLen : AO.SIZE): BOOLEAN;
	BEGIN
		sigLen := 0;
		CASE scheme OF
			SigRsaPkcs1Sha256 :
				IF rsaKey = NIL THEN RETURN FALSE END;
				PKCS1.SignHash("CryptoSHA256", digest, digestLen, rsaKey, sig, sigOfs, sigLen)
		|       SigRsaPkcs1Sha384 :
				IF rsaKey = NIL THEN RETURN FALSE END;
				PKCS1.SignHash("CryptoSHA384", digest, digestLen, rsaKey, sig, sigOfs, sigLen)
		|       SigRsaPssRsaeSha256 :
				IF (rsaKey = NIL) OR (digestLen # 32) THEN RETURN FALSE END;
				PSS.SignHash("CryptoSHA256", digest, digestLen, rsaKey, sig, sigOfs, sigLen)
		|       SigRsaPssRsaeSha384 :
				IF (rsaKey = NIL) OR (digestLen # 48) THEN RETURN FALSE END;
				PSS.SignHash("CryptoSHA384", digest, digestLen, rsaKey, sig, sigOfs, sigLen)
		|       SigEcdsaP256Sha256 :
				IF (ecCurve = NIL) OR (digestLen # 32) THEN RETURN FALSE END;
				RETURN EcdsaSignDer(ecCurve, ecPriv, digest, digestLen, sig, sigOfs, sigLen)
		|       SigEcdsaP384Sha384 :
				IF (ecCurve = NIL) OR (digestLen # 48) THEN RETURN FALSE END;
				RETURN EcdsaSignDer(ecCurve, ecPriv, digest, digestLen, sig, sigOfs, sigLen)
		ELSE
			RETURN FALSE
		END;
		RETURN sigLen > 0
	END TLSSignDigest;

	PROCEDURE TLSVerifyDigest (scheme : AO.SIGNED32; cert : X509.Certificate;
			IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
			IN sig : ARRAY OF SHORTCHAR; sigOfs, sigLen : AO.SIZE): BOOLEAN;
	BEGIN
		IF (cert = NIL) OR (sigLen <= 0) THEN RETURN FALSE END;
		CASE scheme OF
			SigRsaPkcs1Sha256 :
				RETURN (cert.keyType = X509.KeyRsa) & (cert.publicKey # NIL)
					& PKCS1.VerifyHash("CryptoSHA256", digest, digestLen,
						cert.publicKey, sig, sigOfs, sigLen)
		|       SigRsaPkcs1Sha384 :
				RETURN (cert.keyType = X509.KeyRsa) & (cert.publicKey # NIL)
					& PKCS1.VerifyHash("CryptoSHA384", digest, digestLen,
						cert.publicKey, sig, sigOfs, sigLen)
		|       SigRsaPssRsaeSha256 :
				RETURN (cert.keyType = X509.KeyRsa) & (cert.publicKey # NIL)
					& (digestLen = 32)
					& PSS.VerifyHash("CryptoSHA256", digest, digestLen,
						cert.publicKey, sig, sigOfs, sigLen)
		|       SigRsaPssRsaeSha384 :
				RETURN (cert.keyType = X509.KeyRsa) & (cert.publicKey # NIL)
					& (digestLen = 48)
					& PSS.VerifyHash("CryptoSHA384", digest, digestLen,
						cert.publicKey, sig, sigOfs, sigLen)
		|       SigEcdsaP256Sha256 :
				RETURN (cert.keyType = X509.KeyEc) & (cert.ecCurve # NIL)
					& (digestLen = 32)
					& EcdsaVerifyDer(cert.ecCurve, cert.ecX, cert.ecY, digest, digestLen,
						sig, sigOfs, sigLen)
		|       SigEcdsaP384Sha384 :
				RETURN (cert.keyType = X509.KeyEc) & (cert.ecCurve # NIL)
					& (digestLen = 48)
					& EcdsaVerifyDer(cert.ecCurve, cert.ecX, cert.ecY, digest, digestLen,
						sig, sigOfs, sigLen)
		END;
		RETURN FALSE
	END TLSVerifyDigest;

	PROCEDURE TLSSign (scheme : AO.SIGNED32; rsaKey : CryptoRSA.Key;
			ecCurve : EC.Curve; IN ecPriv : EC.BigInt;
			IN data : ARRAY OF SHORTCHAR; dataLen : AO.SIZE;
			VAR sig : ARRAY OF SHORTCHAR; sigOfs : AO.SIZE; VAR sigLen : AO.SIZE): BOOLEAN;
		VAR h : CryptoHashes.Hash; digest : ARRAY 64 OF SHORTCHAR;
	BEGIN
		sigLen := 0;
		(* Ed25519 подписывать не умеем; проверка — в TLSVerify. *)
		h := TLSNewHash(scheme);
		IF h = NIL THEN
			RETURN FALSE
		END;
		h.Initialize;
		h.Update(data, 0, dataLen);
		h.GetHash(digest, 0);
		RETURN TLSSignDigest(scheme, rsaKey, ecCurve, ecPriv, digest, h.size, sig, sigOfs, sigLen)
	END TLSSign;

	PROCEDURE MlDsaSetOf (scheme : AO.SIGNED32): AO.SIGNED32;
		(* набор ML-DSA схемы подписи TLS; 0 для остальных схем *)
	BEGIN
		CASE scheme OF
			SigMlDsa44 : RETURN 44
		|       SigMlDsa65 : RETURN 65
		|       SigMlDsa87 : RETURN 87
		ELSE RETURN 0
		END
	END MlDsaSetOf;

	PROCEDURE MlDsaScheme (set : AO.SIGNED32): AO.SIGNED32;
	BEGIN
		CASE set OF
			44 : RETURN SigMlDsa44
		|       65 : RETURN SigMlDsa65
		|       87 : RETURN SigMlDsa87
		ELSE RETURN 0
		END
	END MlDsaScheme;

	(* Подпись ML-DSA для CertificateVerify (draft-ietf-tls-mldsa): чистый ML-DSA с пустым контекстом над содержимым. *)
	PROCEDURE TLSSignMlDsa (set : AO.SIGNED32; sk : X509.MlDsaKey; IN data : ARRAY OF SHORTCHAR; dataLen : AO.SIZE;
			VAR sig : ARRAY OF SHORTCHAR; sigOfs : AO.SIZE; VAR sigLen : AO.SIZE): BOOLEAN;
		VAR tmp : POINTER TO ARRAY OF SHORTCHAR; i, n : AO.SIZE; ctx : ARRAY 1 OF SHORTCHAR;
	BEGIN
		n := MLDSA.SigSize(set);
		IF (sk = NIL) OR (n = 0) OR (sigOfs + n > LEN(sig)) THEN RETURN FALSE END;
		NEW(tmp, n);
		IF ~MLDSA.SignRandom(set, sk^, ctx, 0, data, dataLen, tmp^) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO sig[sigOfs + i] := tmp[i] END;
		sigLen := n;
		RETURN TRUE
	END TLSSignMlDsa;

	PROCEDURE TLSVerifyMlDsa (scheme : AO.SIGNED32; cert : X509.Certificate;
			IN data : ARRAY OF SHORTCHAR; dataLen : AO.SIZE;
			IN sig : ARRAY OF SHORTCHAR; sigOfs, sigLen : AO.SIZE): BOOLEAN;
		VAR tmp : POINTER TO ARRAY OF SHORTCHAR; i : AO.SIZE; set : AO.SIGNED32; ctx : ARRAY 1 OF SHORTCHAR;
	BEGIN
		set := MlDsaSetOf(scheme);
		IF (cert.keyType # X509.KeyMlDsa) OR (cert.mldsaKey = NIL) OR (cert.mldsaSet # set)
			OR (sigLen # MLDSA.SigSize(set)) OR (sigOfs + sigLen > LEN(sig)) THEN RETURN FALSE END;
		NEW(tmp, sigLen);
		FOR i := 0 TO sigLen - 1 DO tmp[i] := sig[sigOfs + i] END;
		RETURN MLDSA.Verify(set, cert.mldsaKey^, ctx, 0, data, dataLen, tmp^)
	END TLSVerifyMlDsa;

	(* Подпись SLH-DSA для CertificateVerify: чистый SLH-DSA с пустым контекстом над содержимым. *)
	PROCEDURE TLSSignSlh (set : AO.SIGNED32; sk : X509.SlhDsaKey; IN data : ARRAY OF SHORTCHAR; dataLen : AO.SIZE;
			VAR sig : ARRAY OF SHORTCHAR; sigOfs : AO.SIZE; VAR sigLen : AO.SIZE): BOOLEAN;
		VAR tmp : POINTER TO ARRAY OF SHORTCHAR; i, n : AO.SIZE; ctx : ARRAY 1 OF SHORTCHAR;
	BEGIN
		n := SLH.SigSize(set);
		IF (sk = NIL) OR (n = 0) OR (LEN(sk^) # SLH.SkSize(set)) OR (sigOfs + n > LEN(sig)) THEN RETURN FALSE END;
		NEW(tmp, n);
		IF ~SLH.SignRandom(set, sk^, ctx, 0, data, dataLen, tmp^) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO sig[sigOfs + i] := tmp[i] END;
		sigLen := n;
		RETURN TRUE
	END TLSSignSlh;

	PROCEDURE TLSVerifySlh (scheme : AO.SIGNED32; cert : X509.Certificate;
			IN data : ARRAY OF SHORTCHAR; dataLen : AO.SIZE;
			IN sig : ARRAY OF SHORTCHAR; sigOfs, sigLen : AO.SIZE): BOOLEAN;
		VAR tmp : POINTER TO ARRAY OF SHORTCHAR; i : AO.SIZE; set : AO.SIGNED32; ctx : ARRAY 1 OF SHORTCHAR;
	BEGIN
		set := SlhDsaSetOf(scheme);
		IF (cert.keyType # X509.KeySlhDsa) OR (cert.slhdsaKey = NIL) OR (cert.slhdsaSet # set)
			OR (sigLen # SLH.SigSize(set)) OR (sigOfs + sigLen > LEN(sig)) THEN RETURN FALSE END;
		NEW(tmp, sigLen);
		FOR i := 0 TO sigLen - 1 DO tmp[i] := sig[sigOfs + i] END;
		RETURN SLH.Verify(set, cert.slhdsaKey^, ctx, 0, data, dataLen, tmp^)
	END TLSVerifySlh;

	PROCEDURE TLSVerify (scheme : AO.SIGNED32; cert : X509.Certificate;
			IN data : ARRAY OF SHORTCHAR; dataLen : AO.SIZE;
			IN sig : ARRAY OF SHORTCHAR; sigOfs, sigLen : AO.SIZE): BOOLEAN;
		VAR h : CryptoHashes.Hash; digest : ARRAY 64 OF SHORTCHAR;
			edSig : ARRAY 64 OF SHORTCHAR; i : AO.SIZE;
	BEGIN
		IF (cert = NIL) OR (sigLen <= 0) THEN RETURN FALSE END;
		IF MlDsaSetOf(scheme) # 0 THEN RETURN TLSVerifyMlDsa(scheme, cert, data, dataLen, sig, sigOfs, sigLen) END;
		IF SlhDsaSetOf(scheme) >= 0 THEN RETURN TLSVerifySlh(scheme, cert, data, dataLen, sig, sigOfs, sigLen) END;
		IF scheme = SigEd25519 THEN
			IF (cert.keyType # X509.KeyEd25519) OR (sigLen # 64)
				OR (sigOfs + sigLen > LEN(sig)) THEN
				RETURN FALSE
			END;
			FOR i := 0 TO 63 DO edSig[i] := sig[sigOfs + i] END;
			RETURN Ed25519.Verify(cert.edKey, data, dataLen, edSig)
		END;
		h := TLSNewHash(scheme);
		IF h = NIL THEN
			RETURN FALSE
		END;
		h.Initialize;
		h.Update(data, 0, dataLen);
		h.GetHash(digest, 0);
		RETURN TLSVerifyDigest(scheme, cert, digest, h.size, sig, sigOfs, sigLen)
	END TLSVerify;


	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(VAR SELF: SeqRec) Init , NEW;
	BEGIN
		SELF.numH := (-1);
		SELF.numL := (-1)
	END Init;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: ConnectionState) Init* , NEW;

	BEGIN
		NEW(SELF.recordSeq);SELF.recordSeq.Init();
	END Init;

	PROCEDURE (VAR SELF: SeqRec) Inc , NEW;

	BEGIN
		IF SELF.numL # (-1) THEN
			INC(SELF.numL)
		ELSIF SELF.numH = (-1) THEN
			SELF.numH := 0;
			SELF.numL := 0
		ELSE
			INC(SELF.numH);
			SELF.numL := 0
		END
	END Inc;

	PROCEDURE (VAR SELF: SeqRec) GetBytes (VAR buf : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;
		VAR
			p: AO.SIZE;
			val: AO.SIGNED32;


	BEGIN
		p := ofs + 7;
		val := SELF.numL;
		REPEAT
			buf[p] := (*WARN CONV CAST*)SHORT(CHR(val MOD 256));
			IF p = ofs + 4 THEN
				val := SELF.numH
			ELSE
				val := val DIV 256
			END;
			DEC(p)
		UNTIL p < ofs
	END GetBytes;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: PHash) Init* (hashname : ARRAY OF SHORTCHAR), NEW;

	BEGIN
		NEW(SELF.hMac); SELF.hMac.Init(hashname)
	END Init;

	PROCEDURE (SELF: PHash) Expand (IN secret, seed : ARRAY OF SHORTCHAR; VAR outbuf : ARRAY OF SHORTCHAR; secretLen, seedLen, outLen : AO.SIZE), NEW;
		VAR
			a: ARRAY 2 * MaxPHashSeed OF SHORTCHAR;
			i, iterations: AO.SIZE;


	BEGIN
		ASSERT(seedLen <= (MaxPHashSeed));
		ASSERT(outLen <= (MaxPHashKernelLogput));
		SELF.hMac.Initialize(secret, secretLen);
		SELF.hMac.Update(seed, 0, seedLen);
		SELF.hMac.GetMac(a, 0);
		FOR i := 0 TO seedLen - 1 DO
			a[SELF.hMac.size + i] := seed[i]
		END;
		iterations := (outLen DIV SELF.hMac.size) + 1;
		FOR i := 0 TO iterations - 1 DO
			SELF.hMac.Initialize(secret, secretLen);
			SELF.hMac.Update(a, 0, SELF.hMac.size + seedLen);
			SELF.hMac.GetMac(outbuf, i * SELF.hMac.size);
			SELF.hMac.Initialize(secret, secretLen);
			SELF.hMac.Update(a, 0, SELF.hMac.size);
			SELF.hMac.GetMac(a, 0)
		END
	END Expand;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: PRF) Init* (IN algorithm : ARRAY OF SHORTCHAR), NEW;

	BEGIN
		IF algorithm = "SHA1 XOR MD5" THEN
			NEW(SELF.pMD5);SELF.pMD5.Init("CryptoMD5");
			NEW(SELF.pSHA); SELF.pSHA.Init("CryptoSHA1")
		ELSE
			NEW(SELF.pHash); SELF.pHash.Init(algorithm)
		END
	END Init;

	PROCEDURE (SELF: PRF) GetBytes (IN secret, seed : ARRAY OF SHORTCHAR; VAR outbuf : ARRAY OF SHORTCHAR; IN label : ARRAY OF SHORTCHAR; secretLen, seedLen, outLen : AO.SIZE), NEW;
		VAR
			md5Result, shaResult: ARRAY MaxKeyBlock OF SHORTCHAR;
			seedBuf, s1, s2: ARRAY 140 OF SHORTCHAR;
			hashResult: ARRAY 256 OF SHORTCHAR;
			i, j, labelLen: AO.SIZE;


	BEGIN
		labelLen := Strings.Length(label);
		FOR i := 0 TO labelLen - 1 DO
			seedBuf[i] := label[i]
		END;
		FOR i := 0 TO seedLen - 1 DO
			seedBuf[labelLen + i] := seed[i]
		END;
		IF SELF.pHash = NIL THEN
			j := secretLen DIV 2 + secretLen MOD 2;
			FOR i := 0 TO j - 1 DO
				s1[i] := secret[i]
			END;
			FOR i := secretLen - j TO secretLen - 1 DO
				s2[i + j - secretLen] := secret[i]
			END;
			SELF.pMD5.Expand(s1, seedBuf, md5Result, j, seedLen + labelLen, outLen);
			SELF.pSHA.Expand(s2, seedBuf, shaResult, j, seedLen + labelLen, outLen);
			FOR i := 0 TO outLen - 1 DO
				outbuf[i] := BIT.CXOR(md5Result[i], shaResult[i])
			END
		ELSE
			SELF.pHash.Expand(secret, seedBuf, hashResult, secretLen, seedLen + labelLen, outLen);
			FOR i := 0 TO outLen - 1 DO
				outbuf[i] := hashResult[i]
			END
		END
	END GetBytes;

	(* Обёртка для эталонного вектора PRF (RFC 5246, P_SHA256). *)
	PROCEDURE PRFBytes* (IN secret, label, seed : ARRAY OF SHORTCHAR;
			secretLen, seedLen, outLen : AO.SIZE; VAR out : ARRAY OF SHORTCHAR);
		VAR prf : PRF;
	BEGIN
		NEW(prf);
		prf.Init("CryptoSHA256");
		prf.GetBytes(secret, seed, out, label, secretLen, seedLen, outLen)
	END PRFBytes;

	(* Экспортёр TLS 1.2 и ниже (RFC 5705, 4): PRF(master_secret, label, client_random + server_random [+ длина контекста
	   uint16 + контекст]). randoms — client_random и server_random подряд (64 байта); contextLen < 0 — контекста нет
	   (длина в seed не входит), 0 — пустой контекст. prfName — PRF набора («CryptoSHA256», «CryptoSHA384» или
	   «SHA1 XOR MD5»). Метка, контекст и длина ограничены буферами PRF: seed до MaxPHashSeed, выход до 128 байт. *)
	PROCEDURE TLS12Exporter* (IN prfName : ARRAY OF SHORTCHAR;
			IN master, randoms : ARRAY OF SHORTCHAR;
			IN label : ARRAY OF SHORTCHAR; labelLen : AO.SIZE;
			IN context : ARRAY OF SHORTCHAR; contextLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; outLen : AO.SIZE): BOOLEAN;
		VAR lab : ARRAY MaxPHashSeed + 1 OF SHORTCHAR; seed : ARRAY MaxPHashSeed OF SHORTCHAR;
			i, seedLen : AO.SIZE; prf : PRF;
	BEGIN
		IF (labelLen <= 0) OR (labelLen > LEN(label)) OR (outLen <= 0) OR (outLen > LEN(out)) OR (outLen > 128)
			OR (LEN(master) < 48) OR (LEN(randoms) < 64) OR (contextLen > LEN(context)) OR (contextLen > 0FFFFH) THEN
			RETURN FALSE
		END;
		seedLen := 64;
		IF (contextLen = 0) & (mutExp12NoCtxLen IN mutations) THEN contextLen := -1 END;
		IF contextLen >= 0 THEN INC(seedLen, 2 + contextLen) END;
		IF labelLen + seedLen > MaxPHashSeed THEN RETURN FALSE END;
		FOR i := 0 TO labelLen - 1 DO
			IF label[i] = 0X THEN RETURN FALSE END;	(* PRF берёт длину метки по 0X *)
			lab[i] := label[i]
		END;
		lab[labelLen] := 0X;
		FOR i := 0 TO 63 DO seed[i] := randoms[i] END;
		IF contextLen >= 0 THEN
			seed[64] := SHORT(CHR(contextLen DIV 256)); seed[65] := SHORT(CHR(contextLen MOD 256));
			FOR i := 0 TO contextLen - 1 DO seed[66 + i] := context[i] END
		END;
		NEW(prf); prf.Init(prfName);	(* не горячий путь: раз на экспорт, как при выводе ключей *)
		prf.GetBytes(master, seed, out, lab, 48, seedLen, outLen);
		RETURN TRUE
	END TLS12Exporter;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: Policy) Init* , NEW;

	BEGIN
		SELF.sessionResumptionEnabled := TRUE;
		SELF.sessionLifetime := DefaultSessionLifetime
	END Init;

	PROCEDURE (SELF: Policy) SetCipherSuites* (VAR s : ARRAY OF AO.SIGNED32; n : AO.SIZE), NEW;
		VAR
			i: AO.SIZE;


	BEGIN
		ASSERT(n <= Suites);
		FOR i := 0 TO n - 1 DO
			SELF.cipherSuites[i] := s[i]
		END;
		SELF.nofCipherSuites := n
	END SetCipherSuites;

	PROCEDURE (SELF: Policy) IsSupported* (s : AO.SIGNED32): BOOLEAN, NEW;
		VAR
			i: AO.SIZE;


	BEGIN
		FOR i := 0 TO SELF.nofCipherSuites - 1 DO
			IF SELF.cipherSuites[i] = s THEN
				RETURN TRUE
			END
		END;
		RETURN FALSE
	END IsSupported;

	PROCEDURE (SELF: Policy) EnableSessionResumption* (enable : BOOLEAN), NEW;

	BEGIN
		SELF.sessionResumptionEnabled := enable
	END EnableSessionResumption;

	PROCEDURE (SELF: Policy) SetSessionLifetime* (t : AO.SIGNED32), NEW;

	BEGIN
		ASSERT(t >= 0);
		SELF.sessionLifetime := t
	END SetSessionLifetime;

	PROCEDURE (SELF: Policy) SetVersion* (major, minor : AO.SIGNED32), NEW;

	BEGIN
		ASSERT(major = 1);
		ASSERT(minor >= 0);
		ASSERT(minor <= 3);
		SELF.version[0] := (*WARN CONV CAST*)SHORT(CHR(3));
		SELF.version[1] := (*WARN CONV CAST*)SHORT(CHR(1 + minor))
	END SetVersion;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: Session) Init* (caching : BOOLEAN; VAR data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; lifetime : AO.SIGNED32), NEW;
		VAR
			i: AO.SIZE;


	BEGIN
		ASSERT(ofs > (-1));
		ASSERT(len > (-1));
		ASSERT(ofs + len <= LEN(data));
		ASSERT(lifetime > 0);
		SELF.resumable := caching;
		IF caching THEN
			IF len = 0 THEN
				SELF.idLength := SessionIdLength;
				Rng.Generate(SELF.id, 0, SessionIdLength)
			ELSE
				SELF.idLength := len;
				FOR i := 0 TO len - 1 DO
					SELF.id[i] := data[ofs + i]
				END
			END
		END;
		SELF.cipherSuite := 0;
		SELF.lifetime := lifetime;
				
				NEW(SELF.sessionInvalidator);SELF.sessionInvalidator.session := SELF;

				
				Services.DoLater(SELF.sessionInvalidator, Services.now + Services.resolution * lifetime);
	END Init;

	PROCEDURE (SELF: Session) Invalidate , NEW;

	BEGIN
		SELF.resumable := FALSE
	END Invalidate;

	PROCEDURE (SELF: Session) SetPreMasterSecret (data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE), NEW;
		VAR
			i: AO.SIZE;


	BEGIN
		IF (len <= 0) OR (len > LEN(SELF.preMasterSecret)) OR (ofs < 0) OR (LEN(data) < ofs + len) THEN
			RETURN
		END;
		FOR i := 0 TO len - 1 DO
			SELF.preMasterSecret[i] := data[ofs + i]
		END;
		SELF.preMasterSecretLen := len
	END SetPreMasterSecret;



	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: Context) Init* (p : Policy), NEW;

	BEGIN
		SELF.policy := p;
	     (*   NEW(SELF.timer); *)
		SELF.active := TRUE;
		SELF.trustedRoots := NIL;
		SELF.handshakeMs := 10000;
		SELF.certChain := NIL;
		SELF.clientCertChain := NIL;
		SELF.clientPrivateKey := NIL;
		SELF.requireClientCert := FALSE;
		SELF.verifyFlags := {};
		SELF.owned := TRUE;
		SELF.ticketsOn := FALSE; SELF.ticketLifetime := 7200; SELF.earlyMax := 0;
		SELF.srvTickets := NIL; SELF.srvNext := 0; SELF.issued := 0;
		SELF.cliTickets := NIL; SELF.cliNext := 0;
		SELF.stateless := FALSE; SELF.tkStore := NIL; SELF.tkMem := NIL;
				NEW(SELF.sessionCacheCleaner);SELF.sessionCacheCleaner.ctx := SELF;
				Services.DoLater(SELF.sessionCacheCleaner,Services.now + Services.resolution * SessionCleanUpInterval)
	END Init;

	PROCEDURE (SELF: Context) Dispose* , NEW;

	BEGIN
		SELF.active := FALSE;
				Services.RemoveAction(SELF.sessionCacheCleaner);
	END Dispose;

	(* ---- Файлы сертификатов и ключей ---- *)

	PROCEDURE ReadFile* (IN path : ARRAY OF CHAR; VAR buf : ARRAY OF SHORTCHAR; VAR len : INTEGER): BOOLEAN;
		VAR
			dirName, name : SysFiles.Name;
			loc : SysFiles.Locator;
			f : SysFiles.File;
			r : SysFiles.Reader;
			i, last, n : INTEGER;
			b : BYTE;
	BEGIN
		len := 0;
		last := -1;
		i := 0;
		WHILE (i < LEN(path)) & (path[i] # 0X) DO
			IF path[i] = '/' THEN last := i END;
			INC(i)
		END;
		IF last < 0 THEN
			loc := SysFiles.dir.This("");
			i := 0;
			WHILE path[i] # 0X DO name[i] := path[i]; INC(i) END;
			name[i] := 0X
		ELSIF last = 0 THEN
			loc := SysFiles.dir.This("/");
			i := 1;
			n := 0;
			WHILE path[i] # 0X DO name[n] := path[i]; INC(i); INC(n) END;
			name[n] := 0X
		ELSE
			i := 0;
			WHILE i < last DO dirName[i] := path[i]; INC(i) END;
			dirName[i] := 0X;
			loc := SysFiles.dir.This(dirName);
			i := 0;
			WHILE path[last + 1 + i] # 0X DO name[i] := path[last + 1 + i]; INC(i) END;
			name[i] := 0X
		END;
		IF loc = NIL THEN RETURN FALSE END;
		f := SysFiles.dir.Old(loc, name, TRUE);
		IF f = NIL THEN RETURN FALSE END;
		n := f.Length();
		IF (n <= 0) OR (n >= LEN(buf)) THEN
			f.Close;
			RETURN FALSE
		END;
		r := f.NewReader(NIL);
		FOR i := 0 TO n - 1 DO
			r.ReadByte(b);
			buf[i] := SYSTEM.VAL(SHORTCHAR, b)
		END;
		buf[n] := 0X;
		len := n;
		f.Close;
		RETURN TRUE
	END ReadFile;

	PROCEDURE (SELF: Context) AddTrustedPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR c, tail : X509.Certificate; res : AO.SIGNED32;
	BEGIN
		c := X509.ReadPemChain(pem, res);
		IF c = NIL THEN
			RETURN FALSE
		END;
		tail := c;
		WHILE tail.next # NIL DO tail := tail.next END;
		tail.next := SELF.trustedRoots;
		SELF.trustedRoots := c;
		RETURN TRUE
	END AddTrustedPem;

	PROCEDURE (SELF: Context) AddTrustedFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : POINTER TO ARRAY OF SHORTCHAR; len : INTEGER; ok : BOOLEAN;
	BEGIN
		(* Системный набор CA бывает больше 16 КиБ; читаем динамически. *)
		NEW(pem, 1024 * 1024);
		IF ~ReadFile(path, pem^, len) THEN
			RETURN FALSE
		END;
		ok := SELF.AddTrustedPem(pem^);
		RETURN ok
	END AddTrustedFile;

	PROCEDURE (SELF: Context) LoadCertificatePem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR c : X509.Certificate; res : AO.SIGNED32;
	BEGIN
		c := X509.ReadPemChain(pem, res);
		IF c = NIL THEN
			RETURN FALSE
		END;
		SELF.certChain := c;
		SELF.rsaPublicKey := c.publicKey;
		RETURN TRUE
	END LoadCertificatePem;

	PROCEDURE (SELF: Context) LoadCertificateFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN
			RETURN FALSE
		END;
		RETURN SELF.LoadCertificatePem(pem)
	END LoadCertificateFile;

	PROCEDURE (SELF: Context) SetPrivateKey (IN pem : ARRAY OF SHORTCHAR; VAR key : CryptoRSA.Key): BOOLEAN, NEW;
		VAR p, q, e : AosBigNumbers.BigNumber; dummy : CryptoRSA.Key; res : AO.SIGNED32;
	BEGIN
		IF ~X509.ReadPemPrivateKey(pem, p, q, e, res) THEN
			RETURN FALSE
		END;
		NEW(key);
		NEW(dummy);
		CryptoRSA.MakeKeys(p, q, e, "TLS", dummy, key);
		RETURN TRUE
	END SetPrivateKey;

	PROCEDURE (SELF: Context) LoadPrivateKeyPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
	BEGIN
		RETURN SELF.SetPrivateKey(pem, SELF.rsaPrivateKey)
	END LoadPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadPrivateKeyFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN
			RETURN FALSE
		END;
		RETURN SELF.LoadPrivateKeyPem(pem)
	END LoadPrivateKeyFile;

	(* Ключ ECDSA (SEC1 или PKCS#8) для наборов ECDHE-ECDSA. *)
	PROCEDURE (SELF: Context) LoadEcPrivateKeyPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR res : AO.SIGNED32;
	BEGIN
		SELF.ecCurve := NIL;
		RETURN X509.ReadPemEcPrivateKey(pem, SELF.ecCurve, SELF.ecPrivate, res)
	END LoadEcPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadEcPrivateKeyFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN
			RETURN FALSE
		END;
		RETURN SELF.LoadEcPrivateKeyPem(pem)
	END LoadEcPrivateKeyFile;

	(* Закрытый ключ ML-DSA (PKCS#8, PEM; seed, расширенный или оба вида) для CertificateVerify в TLS 1.3. *)
	PROCEDURE (SELF: Context) LoadMlDsaPrivateKeyPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR res : AO.SIGNED32;
	BEGIN
		SELF.mldsaSk := NIL;
		RETURN X509.ReadPemMlDsaPrivateKey(pem, SELF.mldsaSet, SELF.mldsaSk, res)
	END LoadMlDsaPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadMlDsaPrivateKeyFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN RETURN FALSE END;
		RETURN SELF.LoadMlDsaPrivateKeyPem(pem)
	END LoadMlDsaPrivateKeyFile;

	PROCEDURE (SELF: Context) LoadClientMlDsaPrivateKeyPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR res : AO.SIGNED32;
	BEGIN
		SELF.clientMldsaSk := NIL;
		RETURN X509.ReadPemMlDsaPrivateKey(pem, SELF.clientMldsaSet, SELF.clientMldsaSk, res)
	END LoadClientMlDsaPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadClientMlDsaPrivateKeyFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN RETURN FALSE END;
		RETURN SELF.LoadClientMlDsaPrivateKeyPem(pem)
	END LoadClientMlDsaPrivateKeyFile;

	(* DER открытого PKCS#8 из PEM: «ENCRYPTED PRIVATE KEY» расшифровывается паролем pw (UTF-8), «PRIVATE KEY» берётся как
	   есть (pw не читается). Результат — новый массив; при отказе NIL. *)
	PROCEDURE PlainKeyDer (IN pem, pw : ARRAY OF SHORTCHAR; VAR der : POINTER TO ARRAY OF SHORTCHAR;
			VAR derLen : AO.SIZE): BOOLEAN;
		VAR buf : POINTER TO ARRAY OF SHORTCHAR; n, pl, i : AO.SIZE; res : AO.SIGNED32;
	BEGIN
		der := NIL; derLen := 0;
		NEW(buf, 16384);
		IF X509.PemBlockToDer(pem, "ENCRYPTED PRIVATE KEY", buf^, n) THEN
			pl := 0; WHILE (pl < LEN(pw)) & (pw[pl] # 0X) DO INC(pl) END;
			IF ~PKCS8.Decrypt(buf^, n, pw, pl, der, derLen, res) THEN RETURN FALSE END;
			RETURN TRUE
		ELSIF X509.PemBlockToDer(pem, "PRIVATE KEY", buf^, n) THEN
			NEW(der, n);
			FOR i := 0 TO n - 1 DO der[i] := buf[i] END;
			derLen := n;
			FOR i := 0 TO LEN(buf^) - 1 DO buf[i] := 0X END;
			RETURN TRUE
		END;
		RETURN FALSE
	END PlainKeyDer;

	PROCEDURE WipeDer (der : POINTER TO ARRAY OF SHORTCHAR);
		VAR i : AO.SIZE;
	BEGIN
		IF der # NIL THEN FOR i := 0 TO LEN(der^) - 1 DO der[i] := 0X END END
	END WipeDer;

	(* Закрытые ключи ML-DSA и SLH-DSA, в том числе под паролем (ADR 0109): pw — пароль PKCS#8 «ENCRYPTED PRIVATE KEY»;
	   у открытого «PRIVATE KEY» он не читается. *)
	PROCEDURE (SELF: Context) LoadMlDsaPrivateKeyPemPw* (IN pem, pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR der : POINTER TO ARRAY OF SHORTCHAR; n : AO.SIZE; res : AO.SIGNED32; ok : BOOLEAN;
	BEGIN
		SELF.mldsaSk := NIL;
		IF ~PlainKeyDer(pem, pw, der, n) THEN RETURN FALSE END;
		ok := X509.ReadDerMlDsaPrivateKey(der^, n, SELF.mldsaSet, SELF.mldsaSk, res);
		WipeDer(der);
		RETURN ok
	END LoadMlDsaPrivateKeyPemPw;

	PROCEDURE (SELF: Context) LoadMlDsaPrivateKeyFilePw* (IN path : ARRAY OF CHAR; IN pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN RETURN FALSE END;
		RETURN SELF.LoadMlDsaPrivateKeyPemPw(pem, pw)
	END LoadMlDsaPrivateKeyFilePw;

	PROCEDURE (SELF: Context) LoadClientMlDsaPrivateKeyPemPw* (IN pem, pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR der : POINTER TO ARRAY OF SHORTCHAR; n : AO.SIZE; res : AO.SIGNED32; ok : BOOLEAN;
	BEGIN
		SELF.clientMldsaSk := NIL;
		IF ~PlainKeyDer(pem, pw, der, n) THEN RETURN FALSE END;
		ok := X509.ReadDerMlDsaPrivateKey(der^, n, SELF.clientMldsaSet, SELF.clientMldsaSk, res);
		WipeDer(der);
		RETURN ok
	END LoadClientMlDsaPrivateKeyPemPw;

	PROCEDURE (SELF: Context) LoadClientMlDsaPrivateKeyFilePw* (IN path : ARRAY OF CHAR; IN pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN RETURN FALSE END;
		RETURN SELF.LoadClientMlDsaPrivateKeyPemPw(pem, pw)
	END LoadClientMlDsaPrivateKeyFilePw;

	PROCEDURE (SELF: Context) LoadSlhDsaPrivateKeyPem* (IN pem, pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR der : POINTER TO ARRAY OF SHORTCHAR; n : AO.SIZE; res : AO.SIGNED32; ok : BOOLEAN;
	BEGIN
		SELF.slhdsaSk := NIL;
		IF ~PlainKeyDer(pem, pw, der, n) THEN RETURN FALSE END;
		ok := X509.ReadDerSlhDsaPrivateKey(der^, n, SELF.slhdsaSet, SELF.slhdsaSk, res);
		WipeDer(der);
		RETURN ok
	END LoadSlhDsaPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadSlhDsaPrivateKeyFile* (IN path : ARRAY OF CHAR; IN pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN RETURN FALSE END;
		RETURN SELF.LoadSlhDsaPrivateKeyPem(pem, pw)
	END LoadSlhDsaPrivateKeyFile;

	PROCEDURE (SELF: Context) LoadClientSlhDsaPrivateKeyPem* (IN pem, pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR der : POINTER TO ARRAY OF SHORTCHAR; n : AO.SIZE; res : AO.SIGNED32; ok : BOOLEAN;
	BEGIN
		SELF.clientSlhdsaSk := NIL;
		IF ~PlainKeyDer(pem, pw, der, n) THEN RETURN FALSE END;
		ok := X509.ReadDerSlhDsaPrivateKey(der^, n, SELF.clientSlhdsaSet, SELF.clientSlhdsaSk, res);
		WipeDer(der);
		RETURN ok
	END LoadClientSlhDsaPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadClientSlhDsaPrivateKeyFile* (IN path : ARRAY OF CHAR; IN pw : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN RETURN FALSE END;
		RETURN SELF.LoadClientSlhDsaPrivateKeyPem(pem, pw)
	END LoadClientSlhDsaPrivateKeyFile;

	PROCEDURE (SELF: Context) LoadClientCertificatePem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR c : X509.Certificate; res : AO.SIGNED32;
	BEGIN
		c := X509.ReadPemChain(pem, res);
		IF c = NIL THEN
			RETURN FALSE
		END;
		SELF.clientCertChain := c;
		RETURN TRUE
	END LoadClientCertificatePem;

	PROCEDURE (SELF: Context) LoadClientCertificateFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN
			RETURN FALSE
		END;
		RETURN SELF.LoadClientCertificatePem(pem)
	END LoadClientCertificateFile;

	PROCEDURE (SELF: Context) LoadClientPrivateKeyPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
	BEGIN
		RETURN SELF.SetPrivateKey(pem, SELF.clientPrivateKey)
	END LoadClientPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadClientPrivateKeyFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN
			RETURN FALSE
		END;
		RETURN SELF.LoadClientPrivateKeyPem(pem)
	END LoadClientPrivateKeyFile;

	PROCEDURE (SELF: Context) LoadClientEcPrivateKeyPem* (IN pem : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
		VAR res : AO.SIGNED32;
	BEGIN
		SELF.clientEcCurve := NIL;
		RETURN X509.ReadPemEcPrivateKey(pem, SELF.clientEcCurve, SELF.clientEcPrivate, res)
	END LoadClientEcPrivateKeyPem;

	PROCEDURE (SELF: Context) LoadClientEcPrivateKeyFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
		VAR pem : ARRAY 16384 OF SHORTCHAR; len : INTEGER;
	BEGIN
		IF ~ReadFile(path, pem, len) THEN
			RETURN FALSE
		END;
		RETURN SELF.LoadClientEcPrivateKeyPem(pem)
	END LoadClientEcPrivateKeyFile;

	PROCEDURE (SELF: Context) RequireClientCertificate* (require : BOOLEAN), NEW;
	BEGIN
		SELF.requireClientCert := require
	END RequireClientCertificate;

	PROCEDURE (SELF: Context) AllowOutdated* (on : BOOLEAN), NEW;
	(** Не проверять сроки (notBefore, notAfter) сертификатов второй стороны: для узлов без часов и для порчи в тестах.
		По умолчанию срок проверяется при рукопожатии (CryptoX509.VerifyChain). *)
	BEGIN
		IF on THEN INCL(SELF.verifyFlags, X509.AllowOutdated) ELSE EXCL(SELF.verifyFlags, X509.AllowOutdated) END
	END AllowOutdated;

	PROCEDURE (SELF: Context) VerifyPeer* (leaf, chain : X509.Certificate; IN host : ARRAY OF SHORTCHAR; VAR err : AO.SIGNED32): BOOLEAN, NEW;
	BEGIN
		RETURN X509.VerifyChain(leaf, chain, SELF.trustedRoots, host, SELF.verifyFlags, err)
	END VerifyPeer;


	PROCEDURE (SELF: Context) PrintRsaCertificate* , NEW;

	BEGIN
		StdLog.String("Certificate [");
		StdLog.Int(SELF.lengthOfRsaCertificate);
		StdLog.String("]");
		StdLog.Ln;
		AO.LogBuffer(SELF.rsaCertificate, 6, SELF.lengthOfRsaCertificate)
	END PrintRsaCertificate;

	PROCEDURE (SELF: Context) LoadRsaCertificate* (filename : ARRAY OF SHORTCHAR): AO.SIGNED32, NEW;
		VAR
			f: Files.File;
			r: Files.Reader;
			i: AO.SIZE;


	BEGIN
		f := Files.Old(filename);
		IF f # NIL THEN
			Files.OpenReader(r, f, 0);
			i := 0;
			WHILE r.res # Streams.EOF DO
				SELF.rsaCertificate[i + 6] := r.Get();
				INC(i)
			END;
			SELF.lengthOfRsaCertificate := i - 1;
			IF Trace THEN
				SELF.PrintRsaCertificate()
			END;
			SELF.rsaCertificate[0] := (*WARN CONV CAST*)SHORT(CHR((SELF.lengthOfRsaCertificate + 3) DIV (256 * 256)));
			SELF.rsaCertificate[1] := (*WARN CONV CAST*)SHORT(CHR((SELF.lengthOfRsaCertificate + 3) DIV 256 MOD 256));
			SELF.rsaCertificate[2] := (*WARN CONV CAST*)SHORT(CHR((SELF.lengthOfRsaCertificate + 3) MOD 256));
			SELF.rsaCertificate[3] := (*WARN CONV CAST*)SHORT(CHR((SELF.lengthOfRsaCertificate) DIV (256 * 256)));
			SELF.rsaCertificate[4] := (*WARN CONV CAST*)SHORT(CHR((SELF.lengthOfRsaCertificate) DIV 256 MOD 256));
			SELF.rsaCertificate[5] := (*WARN CONV CAST*)SHORT(CHR((SELF.lengthOfRsaCertificate) MOD 256));
			INC(SELF.lengthOfRsaCertificate, 6);
			RETURN Ok
		ELSE
			StdLog.String("RSA Certificate file not found");
			StdLog.Ln;
			RETURN (-1)
		END
	END LoadRsaCertificate;

	PROCEDURE (SELF: Context) LoadRsaPrivateKey* (pHex, qHex, eHex : ARRAY OF SHORTCHAR; pLen, qLen, eLen : AO.SIGNED16), NEW;
		VAR
			p, q, e: AosBigNumbers.BigNumber;
			dummy: CryptoRSA.Key;


	BEGIN
		AosBigNumbers.AssignHex(p, pHex, pLen);
		AosBigNumbers.AssignHex(q, qHex, qLen);
		AosBigNumbers.AssignHex(e, eHex, eLen);
		NEW(SELF.rsaPrivateKey);
		NEW(dummy);
		CryptoRSA.MakeKeys(p, q, e, "AosTLS", dummy, SELF.rsaPrivateKey);
		IF Trace THEN
			StdLog.String("RSA-key loaded");
			StdLog.Ln;
			StdLog.String("   prime p:");
			StdLog.Ln;
			AosBigNumbers.Print(p);
			StdLog.String("   prime q:");
			StdLog.Ln;
			AosBigNumbers.Print(q);
			StdLog.String("   public exponent:");
			StdLog.Ln;
			AosBigNumbers.Print(e);
			StdLog.String("   modulus:");
			StdLog.Ln;
			AosBigNumbers.Print(SELF.rsaPrivateKey.modulus);
			StdLog.String("   private exponent:");
			StdLog.Ln;
			AosBigNumbers.Print(SELF.rsaPrivateKey.exponent)
		END
	END LoadRsaPrivateKey;

	PROCEDURE (SELF: Context) GetRsaPublicKey* , NEW;
		VAR
			certificate: X509.Certificate;
			reader: Streams.StringReader;


	BEGIN
		IF SELF.rsaPublicKey = NIL THEN
			NEW(certificate);
			NEW(reader); reader.InitStringReader(SELF.lengthOfRsaCertificate);
			reader.SetRaw(SELF.rsaCertificate, 6, SELF.lengthOfRsaCertificate);
			certificate := X509.Read(reader);
			IF certificate # NIL THEN
				SELF.rsaPublicKey := certificate.publicKey
			END
		END
	END GetRsaPublicKey;



	PROCEDURE (SELF: Context) GetNewServerSession* (): Session, NEW;
		VAR
			dummy: ARRAY 1 OF SHORTCHAR;
			s: Session;


	BEGIN
		NEW(s); s.Init( SELF.policy.sessionResumptionEnabled, dummy, 0, 0, SELF.policy.sessionLifetime);
		RETURN s
	END GetNewServerSession;

	PROCEDURE (SELF: Context) EqualSessionID (VAR data1, data2 : ARRAY OF SHORTCHAR; ofs1, ofs2, len : AO.SIZE): BOOLEAN, NEW;
		VAR
			i: AO.SIZE;


	BEGIN
		FOR i := 0 TO len - 1 DO
			IF data1[ofs1 + i] # data2[ofs2 + i] THEN
				RETURN FALSE
			END
		END;
		RETURN TRUE
	END EqualSessionID;

	PROCEDURE (SELF: Context) FindSessionByID* (VAR data : ARRAY OF SHORTCHAR; ofs, idLen : AO.SIZE): Session, NEW;
		VAR
			i: AO.SIZE;
			current, previous: Session;


	BEGIN
		IF (idLen < 2) OR (idLen > 32) OR (ofs < 0) OR (LEN(data) < ofs + idLen) THEN
			RETURN NIL
		END;
		IF ~SELF.policy.sessionResumptionEnabled THEN
			RETURN NIL
		END;
		i := (ORD(data[ofs]) + 256 * ORD(data[ofs + 1])) MOD SessionHashtableSize;
		current := SELF.sessionCache[i];
		previous := SELF.sessionCache[i];
		WHILE current # NIL DO
			IF SELF.EqualSessionID(current.id, data, 0, ofs, idLen) THEN
				IF current.resumable THEN
					IF current # previous THEN
						previous.next := current.next;
						current.next := SELF.sessionCache[i];
						SELF.sessionCache[i] := current
					END;
					RETURN current
				ELSE
					RETURN NIL
				END
			ELSE
				previous := current;
				current := current.next
			END
		END;
		RETURN NIL
	END FindSessionByID;

	PROCEDURE (SELF: Context) StoreSession (s : Session), NEW;
		VAR
			i: AO.SIGNED32;


	BEGIN
		(* Сеанс, ставший негодным до конца рукопожатия (срок, отказ), в кэш не кладём. *)
		IF (s # NIL) & s.resumable THEN
			i := ORD(s.id[0]) + 256 * ORD(s.id[1]);
			i := i MOD SessionHashtableSize;
			s.next := SELF.sessionCache[i];
			SELF.sessionCache[i] := s
		END
	END StoreSession;



	PROCEDURE (SELF: Context) DeleteUnresumableSessions (s : Session): Session, NEW;

	BEGIN
		IF s = NIL THEN
			RETURN NIL
		END;
		IF s.resumable THEN
			s.next := SELF.DeleteUnresumableSessions(s.next);
			RETURN s
		ELSE
			RETURN SELF.DeleteUnresumableSessions(s.next)
		END
	END DeleteUnresumableSessions;

	PROCEDURE (SELF: Context) CleanUpSessionCache , NEW;
		VAR
			i: AO.SIGNED32;


	BEGIN
		FOR i := 0 TO SessionHashtableSize - 1 DO
			SELF.sessionCache[i] := SELF.DeleteUnresumableSessions(SELF.sessionCache[i])
		END
	END CleanUpSessionCache;

		PROCEDURE (SELF:SessionCacheCleaner) Do;
		BEGIN
			IF SELF.ctx.active THEN
				IF Trace THEN
					StdLog.String("TLS CleanUpSessionCache"); StdLog.Ln;
				END;
				SELF.ctx.CleanUpSessionCache;
				Services.DoLater(SELF,Services.now + Services.resolution * SessionCleanUpInterval)
			END
		END Do;

	PROCEDURE (*WARN CONV NOT SUPPORTED: &*)
(SELF: Connection) Init* ;

	BEGIN
		NEW(SELF.hs);
		NEW(SELF.serverName, 1); SELF.serverName[0] := 0X;
		SELF.state := TCP.Unused;
		SELF.tlsErrorCause := NoError;

		IF SELF.push THEN
			IF pushIn = NIL THEN NEW(pushIn, Buflen); NEW(pushOut, Buflen) END;
			SELF.inbuf := pushIn; SELF.outbuf := pushOut
		ELSE
			NEW(SELF.inbuf, Buflen); NEW(SELF.outbuf, Buflen);
			NEW(SELF.asyncWriter); SELF.asyncWriter.conn := SELF;
			NEW(SELF.applicationDataPipe); SELF.applicationDataPipe.Init(AppBufferSize,SELF.asyncWriter);
			NEW(SELF.appDataWriter);
			SELF.appDataWriter.InitWriter(SELF.applicationDataPipe.sender, AppBufferSize);
			Streams.OpenReader(SELF.appDataReader, SELF.applicationDataPipe.receiver)
		END;
		NEW(SELF.hs.pendingWriteState);SELF.hs.pendingWriteState.Init();
		NEW(SELF.currentWriteState);SELF.currentWriteState.Init();
		NEW(SELF.hs.pendingReadState);SELF.hs.pendingReadState.Init();
		NEW(SELF.currentReadState);SELF.currentReadState.Init();
		NEW(SELF.hs.pendingSecurityParameters);
		SELF.hs.group := NIL;	(* группа рождается при согласовании (ClientHello или выбор сервера) *)
		SELF.hs.sharedLen := 0;
		SELF.ownsContext := FALSE;
		SELF.tls13 := FALSE;
		SELF.readAEAD := NIL;
		SELF.writeAEAD := NIL;
		SELF.readSeq.Init;
		SELF.writeSeq.Init;
		SELF.hs.shareCount := 0;
		SELF.hs.targetGroup := 0;
		SELF.hs.appDigestLen := 0;
		SELF.hs.pskLen := 0; SELF.hs.pskAccepted := FALSE; SELF.hs.earlyOffered := FALSE; SELF.hs.earlyAccepted := FALSE;
		SELF.hs.ticket := NIL; SELF.hs.pskTix := -1; SELF.hs.hsReadAEAD := NIL;
		SELF.resumed := FALSE; SELF.earlyAcc := FALSE; SELF.earlyPhase := FALSE;
		SELF.earlyBytes := 0; SELF.earlyLimit := 0; SELF.earlySkip := 0;
		SELF.hash13[0] := 0X
	END Init;

	(* ------------------- TLS 1.3: тикеты возобновления и ранние данные (ADR 0128) ------------------- *)

	PROCEDURE NowMs (): LONGINT;
	BEGIN
		RETURN Kernel.Time() + clockSkew
	END NowMs;

	PROCEDURE NamesEq (IN a, b : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i : INTEGER;
	BEGIN
		i := 0;
		WHILE (i < LEN(a)) & (i < LEN(b)) & (a[i] # 0X) & (a[i] = b[i]) DO INC(i) END;
		RETURN (i < LEN(a)) & (i < LEN(b)) & (a[i] = b[i])
	END NamesEq;

	PROCEDURE d4 (VAR b : ARRAY OF SHORTCHAR; pos : AO.SIZE; v : LONGINT);
		VAR i : INTEGER;
	BEGIN
		FOR i := 3 TO 0 BY -1 DO b[pos + i] := SHORT(CHR(SHORT(v MOD 256))); v := v DIV 256 END
	END d4;

	PROCEDURE U32 (IN b : ARRAY OF SHORTCHAR; pos : AO.SIZE): LONGINT;
	(* 32 бита без знака; по шагам в LONGINT: выражение ((ORD * 256 + ...) * 256 ...) считается в INTEGER и даёт -1 для
	   0xffffffff, даже с LONG у первого множителя (ADR 0145) *)
		VAR v : LONGINT; i : INTEGER;
	BEGIN
		v := 0; FOR i := 0 TO 3 DO v := v * 256 + ORD(b[pos + i]) END;
		RETURN v
	END U32;

	(* early_secret = HKDF-Extract(0, PSK); без PSK — от нулей (RFC 8446, 7.1). *)
	PROCEDURE EarlySecret (IN hashName : ARRAY OF SHORTCHAR; IN psk : ARRAY OF SHORTCHAR; pskLen : AO.SIZE;
			VAR early : ARRAY OF SHORTCHAR);
		VAR zeros : ARRAY 64 OF SHORTCHAR; hl, i : AO.SIZE;
	BEGIN
		hl := HashSize(hashName);
		FOR i := 0 TO hl - 1 DO zeros[i] := 0X END;
		IF pskLen > 0 THEN HKDF.Extract(hashName, zeros, hl, psk, pskLen, early)
		ELSE HKDF.Extract(hashName, zeros, hl, zeros, hl, early) END
	END EarlySecret;

	(* binder = HMAC(finished_key(binder_key), Transcript-Hash(усечённый ClientHello)); binder_key = Derive-Secret(early,
	   "res binder", ""). digest — хеш усечённого ClientHello (RFC 8446, 4.2.11.2). *)
	PROCEDURE BinderOf (IN hashName : ARRAY OF SHORTCHAR; IN psk : ARRAY OF SHORTCHAR; pskLen : AO.SIZE;
			IN digest : ARRAY OF SHORTCHAR; VAR binder : ARRAY OF SHORTCHAR; VAR len : AO.SIZE): BOOLEAN;
		VAR early, bk : ARRAY 64 OF SHORTCHAR; empty : ARRAY 1 OF SHORTCHAR; hl, n : AO.SIZE;
	BEGIN
		len := 0; empty[0] := 0X;
		hl := HashSize(hashName);
		IF hl = 0 THEN RETURN FALSE END;
		EarlySecret(hashName, psk, pskLen, early);
		IF ~TLS13DeriveSecret(hashName, early, hl, "res binder", 10, empty, 0, bk, n) THEN RETURN FALSE END;
		RETURN TLS13FinishedFromHash(hashName, bk, hl, digest, hl, binder, len)
	END BinderOf;

	PROCEDURE (SELF: Context) SetTickets* (on : BOOLEAN), NEW;
	(** Сервер выдаёт тикеты возобновления TLS 1.3 после рукопожатия (по умолчанию нет). Клиент тикеты принимает всегда и
		предъявляет при следующем соединении с тем же именем сервера. *)
	BEGIN
		SELF.ticketsOn := on
	END SetTickets;

	PROCEDURE (SELF: Context) SetTicketLifetime* (seconds : LONGINT), NEW;
	(** Срок тикета, секунды (не больше семи суток, по умолчанию два часа). *)
	BEGIN
		IF seconds < 0 THEN seconds := 0 END;
		IF seconds > MaxTicketLifetime THEN seconds := MaxTicketLifetime END;
		SELF.ticketLifetime := seconds
	END SetTicketLifetime;

	PROCEDURE (SELF: Context) SetEarlyData* (maxBytes : LONGINT), NEW;
	(** Ранние данные (0-RTT, RFC 8446, 2.3): сервер принимает до maxBytes байтов в первом полёте клиента. 0 — выключено, по
		умолчанию. Ранние данные можно переиграть: приложение обязано решить, какие запросы допустимы (WebServer отвечает
		425 на небезопасные методы). Каждый тикет годен для ранних данных один раз. *)
	BEGIN
		IF maxBytes < 0 THEN maxBytes := 0 END;
		SELF.earlyMax := maxBytes
	END SetEarlyData;

	PROCEDURE (SELF: Context) SetOcsp* (mode : INTEGER), NEW;
	(** Клиент: status_request (RFC 6066, 8; RFC 8446, 4.4.2.1). 0 — не просить (по умолчанию); 1 — просить, присланный
		ответ проверить (подпись издателя или назначенного ответчика, срок, статус good), отсутствие ответа не ошибка;
		2 — требовать: без ответа рукопожатие отвергается. Ответ о отозванном сертификате отвергается всегда. *)
	BEGIN
		IF (mode < 0) OR (mode > 2) THEN mode := 0 END;
		SELF.ocspMode := mode
	END SetOcsp;

	PROCEDURE (SELF: Context) SetOcspAia* (ms : INTEGER): BOOLEAN, NEW;
	(** Клиент: если сервер не прислал проверенный OCSP-ответ, после проверки цепочки спросить ответчика OCSP из AIA листа
		(ADR 0169; решение владельца 08.12.2026). Мягкий отказ: ответчик недоступен, URL нет, ответ не пришёл за ms мс или не
		разобран — соединение идёт; ответ revoked, с неверной подписью или чужим nonce — отказ (certificate_revoked или
		bad_certificate_status_response). Рукопожатие ждёт ответчика до ms мс (запрос блокирующий). ms <= 0 — выключено
		(по умолчанию). Нужен загруженный CryptoOcspFetch (ставит ocspAia); без него — FALSE и запрос не включается. *)
	BEGIN
		IF ms <= 0 THEN SELF.ocspAiaMs := 0; RETURN TRUE END;
		IF ocspAia = NIL THEN RETURN FALSE END;
		SELF.ocspAiaMs := ms;
		RETURN TRUE
	END SetOcspAia;

	PROCEDURE (SELF: Context) SetOcspResponseAt* (k : INTEGER; IN der : ARRAY OF SHORTCHAR; len : AO.SIZE): BOOLEAN, NEW;
	(** Сервер: готовый DER OCSPResponse о k-м сертификате собственной цепочки (0 — лист, 1.. — центры, k < maxStaples);
		уходит клиенту в записи этого сертификата, если клиент просил status_request. Ответы центров — только в TLS 1.3
		(RFC 8446, 4.4.2.1); в TLS 1.2 (RFC 6066) — только лист. len = 0 снимает ответ. Ответ разбирается сразу (ReadOcsp):
		непригодный не принимается (ADR 0192). *)
		VAR o : X509.Ocsp; res : AO.SIGNED32; i : AO.SIZE; st : Staple;
	BEGIN
		IF (k < 0) OR (k >= maxStaples) THEN RETURN FALSE END;
		IF len = 0 THEN SELF.ocspResp[k] := NIL; RETURN TRUE END;
		IF (len < 0) OR (len > LEN(der)) OR (len > 16000) THEN RETURN FALSE END;
		o := X509.ReadOcsp(der, 0, len, res);
		IF o = NIL THEN RETURN FALSE END;
		NEW(st, len);
		FOR i := 0 TO len - 1 DO st[i] := der[i] END;
		SELF.ocspResp[k] := st;
		RETURN TRUE
	END SetOcspResponseAt;

	PROCEDURE (SELF: Context) SetOcspResponse* (IN der : ARRAY OF SHORTCHAR; len : AO.SIZE): BOOLEAN, NEW;
	(** Сервер: готовый DER OCSPResponse о листе, который уходит клиенту в сертификате, если тот просил status_request.
		len = 0 снимает ответ. Ответ разбирается сразу (ReadOcsp): непригодный не принимается. *)
	BEGIN
		RETURN SELF.SetOcspResponseAt(0, der, len)
	END SetOcspResponse;

	PROCEDURE (SELF: Context) OwnChain* (): X509.Certificate, NEW;
	(** Сервер: собственный сертификат (лист, затем центры из того же текста) или NIL; для запроса OCSP по AIA (ADR 0146). *)
	BEGIN
		RETURN SELF.certChain
	END OwnChain;

	PROCEDURE (SELF: Context) LoadOcspFileAt* (k : INTEGER; IN path : ARRAY OF CHAR): BOOLEAN, NEW;
	(** Сервер: ответ OCSP о k-м сертификате цепочки из файла в DER (как SetOcspResponseAt). *)
		VAR buf : POINTER TO ARRAY OF SHORTCHAR; len : INTEGER;
	BEGIN
		NEW(buf, 16384);
		IF ~ReadFile(path, buf^, len) THEN RETURN FALSE END;
		RETURN SELF.SetOcspResponseAt(k, buf^, len)
	END LoadOcspFileAt;

	PROCEDURE (SELF: Context) LoadOcspFile* (IN path : ARRAY OF CHAR): BOOLEAN, NEW;
	(** Сервер: ответ OCSP о листе из файла в DER (так его пишет «openssl ocsp -respout»). *)
	BEGIN
		RETURN SELF.LoadOcspFileAt(0, path)
	END LoadOcspFile;

	PROCEDURE (SELF: Context) TicketsIssued* (): INTEGER, NEW;
	BEGIN
		RETURN SELF.issued
	END TicketsIssued;

	PROCEDURE (SELF: Context) FindServerTicket (IN data : ARRAY OF SHORTCHAR; ofs : AO.SIZE): INTEGER, NEW;
		VAR i, k : INTEGER; same : BOOLEAN;
	BEGIN
		IF SELF.srvTickets = NIL THEN RETURN -1 END;
		FOR i := 0 TO TicketSlots - 1 DO
			IF SELF.srvTickets[i].used THEN
				same := TRUE; k := 0;
				WHILE same & (k < TicketIdLen) DO
					same := SELF.srvTickets[i].id[k] = data[ofs + k]; INC(k)
				END;
				IF same THEN RETURN i END
			END
		END;
		RETURN -1
	END FindServerTicket;

	PROCEDURE (SELF: Context) AddServerTicket (IN id, psk : ARRAY OF SHORTCHAR; pskLen : AO.SIZE; suite : AO.SIGNED32;
			ageAdd : LONGINT; earlyOk : BOOLEAN; IN alpn, ectx : ARRAY OF SHORTCHAR), NEW;
		VAR i, n : INTEGER;
	BEGIN
		IF SELF.srvTickets = NIL THEN NEW(SELF.srvTickets, TicketSlots); SELF.srvNext := 0 END;
		n := SELF.srvNext; SELF.srvNext := (SELF.srvNext + 1) MOD TicketSlots;
		SELF.srvTickets[n].used := TRUE; SELF.srvTickets[n].earlyUsed := FALSE; SELF.srvTickets[n].earlyOk := earlyOk;
		FOR i := 0 TO TicketIdLen - 1 DO SELF.srvTickets[n].id[i] := id[i] END;
		FOR i := 0 TO pskLen - 1 DO SELF.srvTickets[n].psk[i] := psk[i] END;
		SELF.srvTickets[n].pskLen := pskLen; SELF.srvTickets[n].suite := suite;
		SELF.srvTickets[n].ageAdd := ageAdd; SELF.srvTickets[n].issued := NowMs();
		SELF.srvTickets[n].lifetime := SELF.ticketLifetime;
		i := 0; WHILE (i < 31) & (i < LEN(alpn)) & (alpn[i] # 0X) DO SELF.srvTickets[n].alpn[i] := alpn[i]; INC(i) END;
		SELF.srvTickets[n].alpn[i] := 0X;
		FOR i := 0 TO EctxLen - 1 DO SELF.srvTickets[n].ectx[i] := ectx[i] END;
		INC(SELF.issued)
	END AddServerTicket;

	PROCEDURE (SELF: Context) AddClientTicket (IN name : ARRAY OF SHORTCHAR; IN ticket : ARRAY OF SHORTCHAR; tofs, ticketLen : AO.SIZE;
			IN psk : ARRAY OF SHORTCHAR; pskLen : AO.SIZE; suite : AO.SIGNED32; ageAdd, lifetime, maxEarly : LONGINT;
			qp : POINTER TO ARRAY OF SHORTCHAR), NEW;
		VAR i, n : INTEGER; found : BOOLEAN;
	BEGIN
		IF SELF.cliTickets = NIL THEN NEW(SELF.cliTickets, ClientTicketSlots); SELF.cliNext := 0 END;
		n := -1; found := FALSE;
		FOR i := 0 TO ClientTicketSlots - 1 DO	(* новый тикет того же имени заменяет прежний *)
			IF ~found & SELF.cliTickets[i].used & NamesEq(SELF.cliTickets[i].name, name) THEN n := i; found := TRUE END
		END;
		IF n < 0 THEN n := SELF.cliNext; SELF.cliNext := (SELF.cliNext + 1) MOD ClientTicketSlots END;
		SELF.cliTickets[n].used := TRUE;
		i := 0; WHILE (i < 127) & (i < LEN(name)) & (name[i] # 0X) DO SELF.cliTickets[n].name[i] := name[i]; INC(i) END;
		SELF.cliTickets[n].name[i] := 0X;
		NEW(SELF.cliTickets[n].ticket, ticketLen);
		FOR i := 0 TO ticketLen - 1 DO SELF.cliTickets[n].ticket[i] := ticket[tofs + i] END;
		SELF.cliTickets[n].ticketLen := ticketLen;
		FOR i := 0 TO pskLen - 1 DO SELF.cliTickets[n].psk[i] := psk[i] END;
		SELF.cliTickets[n].pskLen := pskLen; SELF.cliTickets[n].suite := suite;
		SELF.cliTickets[n].ageAdd := ageAdd; SELF.cliTickets[n].received := NowMs();
		SELF.cliTickets[n].lifetime := lifetime; SELF.cliTickets[n].maxEarly := maxEarly;
		SELF.cliTickets[n].qp := NIL;
		IF qp # NIL THEN
			NEW(SELF.cliTickets[n].qp, LEN(qp^));
			FOR i := 0 TO LEN(qp^) - 1 DO SELF.cliTickets[n].qp[i] := qp[i] END
		END
	END AddClientTicket;

	PROCEDURE (SELF: Context) HasClientTicket* (IN name : ARRAY OF SHORTCHAR): BOOLEAN, NEW;
	(** Есть ли у клиента неиспользованный тикет для этого имени сервера. *)
		VAR i : INTEGER;
	BEGIN
		IF SELF.cliTickets = NIL THEN RETURN FALSE END;
		FOR i := 0 TO ClientTicketSlots - 1 DO
			IF SELF.cliTickets[i].used & NamesEq(SELF.cliTickets[i].name, name) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END HasClientTicket;

	PROCEDURE (SELF: Context) ForgetTickets* , NEW;
	(** Забыть все тикеты клиента и сервера. *)
		VAR i : INTEGER;
	BEGIN
		IF SELF.cliTickets # NIL THEN FOR i := 0 TO ClientTicketSlots - 1 DO SELF.cliTickets[i].used := FALSE; SELF.cliTickets[i].ticket := NIL END END;
		IF SELF.srvTickets # NIL THEN FOR i := 0 TO TicketSlots - 1 DO SELF.srvTickets[i].used := FALSE END END
	END ForgetTickets;

	(* ------------------- Тикеты без хранения (ADR 0140) ------------------- *)

	PROCEDURE (s : TicketStore) SealKey* (OUT k : TicketKey): BOOLEAN, NEW, ABSTRACT;
	(** Ключ, которым шифруется новый тикет. FALSE — ключа нет: сервер выдаёт тикет кольца (с состоянием). *)

	PROCEDURE (s : TicketStore) OpenKey* (IN name : ARRAY OF SHORTCHAR; OUT k : TicketKey): BOOLEAN, NEW, ABSTRACT;
	(** Ключ по имени из тикета (TkNameLen байт). FALSE — ключ неизвестен: тикет пропускается, рукопожатие полное. *)

	PROCEDURE (s : TicketStore) Fresh* (IN fp : ARRAY OF SHORTCHAR): BOOLEAN, NEW, ABSTRACT;
	(** Реестр повторов ранних данных (RFC 8446, 8.2): fp — отпечаток ClientHello, 16 байт. TRUE — впервые за 2 окна возраста
		(StrikeKeepMs), отпечаток записан; FALSE — повтор или реестр полон: ранние данные отвергаются, рукопожатие идёт. *)

	PROCEDURE DeriveTicketKey* (IN raw : ARRAY OF SHORTCHAR; OUT k : TicketKey);
	(** Исходные 32 байта -> имя и ключ шифрования (HKDF): процессы с одними исходными байтами понимают тикеты друг друга. *)
		VAR hn : ARRAY 16 OF SHORTCHAR; lab : ARRAY 32 OF SHORTCHAR; out : ARRAY 64 OF SHORTCHAR; i : INTEGER;
	BEGIN
		ASSERT(LEN(raw) >= 32, 20);
		hn := "CryptoSHA256";
		lab := "tls13 ticket name";
		HKDF.Extract(hn, lab, 17, raw, 32, out);
		FOR i := 0 TO TkNameLen - 1 DO k.name[i] := out[i] END;
		lab := "tls13 ticket enc";
		HKDF.Extract(hn, lab, 16, raw, 32, out);
		FOR i := 0 TO 31 DO k.enc[i] := out[i]; out[i] := 0X END;
		k.born := NowMs(); k.on := TRUE
	END DeriveTicketKey;

	PROCEDURE (s : MemTicketStore) Install (IN raw : ARRAY OF SHORTCHAR), NEW;
	(* текущий ключ становится прежним *)
	BEGIN
		s.keys[1] := s.keys[0];
		DeriveTicketKey(raw, s.keys[0])
	END Install;

	PROCEDURE (s : MemTicketStore) Rotate, NEW;
		VAR raw : ARRAY 32 OF SHORTCHAR; i : INTEGER;
	BEGIN
		Rng.Generate(raw, 0, 32);
		s.Install(raw);
		FOR i := 0 TO 31 DO raw[i] := 0X END
	END Rotate;

	PROCEDURE (s : MemTicketStore) Tick, NEW;
		VAR age : LONGINT;
	BEGIN
		IF (s.period > 0) & s.keys[0].on THEN
			age := NowMs() - s.keys[0].born;
			IF age > 2 * s.period * 1000 THEN s.keys[0].on := FALSE; s.Rotate; s.keys[1].on := FALSE
			ELSIF age > s.period * 1000 THEN s.Rotate
			END
		END
	END Tick;

	PROCEDURE (s : MemTicketStore) SealKey* (OUT k : TicketKey): BOOLEAN;
	BEGIN
		s.Tick;
		k := s.keys[0];
		RETURN k.on
	END SealKey;

	PROCEDURE (s : MemTicketStore) OpenKey* (IN name : ARRAY OF SHORTCHAR; OUT k : TicketKey): BOOLEAN;
		VAR i, p : INTEGER; same : BOOLEAN;
	BEGIN
		s.Tick;
		FOR i := 0 TO 1 DO
			IF s.keys[i].on & ((i = 0) OR ~(mutNoPrevKey IN mutations)) THEN
				same := TRUE; p := 0;
				WHILE same & (p < TkNameLen) DO same := s.keys[i].name[p] = name[p]; INC(p) END;
				IF same THEN k := s.keys[i]; RETURN TRUE END
			END
		END;
		k.on := FALSE;
		RETURN FALSE
	END OpenKey;

	PROCEDURE (s : MemTicketStore) Fresh* (IN fp : ARRAY OF SHORTCHAR): BOOLEAN;
	(* открытая адресация: StrikeSlots слотов, StrikeProbe проб *)
		VAR h, j, k, free, i : INTEGER; now : LONGINT; same : BOOLEAN;
	BEGIN
		IF s.strikes = NIL THEN NEW(s.strikes, StrikeSlots) END;
		now := NowMs();
		h := (ORD(fp[0]) + 256 * ORD(fp[1]) + 65536 * ORD(fp[2])) MOD StrikeSlots;
		free := -1;
		FOR k := 0 TO StrikeProbe - 1 DO
			j := (h + k) MOD StrikeSlots;
			IF s.strikes[j].on & (now - s.strikes[j].at <= StrikeKeepMs) THEN
				same := TRUE; i := 0;
				WHILE same & (i < 16) DO same := s.strikes[j].fp[i] = fp[i]; INC(i) END;
				IF same THEN RETURN FALSE END
			ELSIF free < 0 THEN free := j
			END
		END;
		IF free < 0 THEN RETURN FALSE END;
		s.strikes[free].on := TRUE; s.strikes[free].at := now;
		FOR i := 0 TO 15 DO s.strikes[free].fp[i] := fp[i] END;
		RETURN TRUE
	END Fresh;

	PROCEDURE (SELF: Context) Mem (): MemTicketStore, NEW;
	(* хранилище по умолчанию; настройка ключей делает его текущим *)
	BEGIN
		IF SELF.tkMem = NIL THEN NEW(SELF.tkMem) END;
		SELF.tkStore := SELF.tkMem;
		RETURN SELF.tkMem
	END Mem;

	PROCEDURE (SELF: Context) RotateTicketKey* , NEW;
	(** Новый случайный ключ тикетов без хранения; прежний остаётся для расшифровки, позапрошлый забывается (тикеты под ним
		дают полное рукопожатие). Делает текущим хранилище по умолчанию. *)
	BEGIN
		SELF.Mem().Rotate
	END RotateTicketKey;

	PROCEDURE (SELF: Context) SetStatelessTickets* (on : BOOLEAN), NEW;
	(** Тикеты без хранения: сервер не помнит тикетов, состояние сеанса (PSK, набор, время выдачи, срок, ageAdd, ALPN, допуск
		ранних данных) шифруется ключом сервера в сам тикет (ADR 0140). Ключ — случайный, если не задан SetTicketKey. Выдача
		тикетов по-прежнему включается SetTickets. Ранние данные защищает от повтора реестр отпечатков ClientHello в окне возраста.
		Хранилище — заданное SetTicketStore, иначе в памяти процесса. *)
		VAR m : MemTicketStore;
	BEGIN
		SELF.stateless := on;
		IF on & ((SELF.tkStore = NIL) OR (SELF.tkStore = SELF.tkMem)) THEN
			m := SELF.Mem();
			IF ~m.keys[0].on THEN m.Rotate END
		END
	END SetStatelessTickets;

	PROCEDURE (SELF: Context) SetTicketKey* (IN key : ARRAY OF SHORTCHAR; len : AO.SIZE): BOOLEAN, NEW;
	(** Общий ключ тикетов без хранения (32 байта), например для нескольких процессов за одним адресом: тикет одного годен
		другому. Текущий ключ становится прежним (ротация извне). Включает тикеты без хранения с хранилищем по умолчанию. *)
	BEGIN
		IF (len # 32) OR (LEN(key) < 32) THEN RETURN FALSE END;
		SELF.Mem().Install(key);
		SELF.stateless := TRUE;
		RETURN TRUE
	END SetTicketKey;

	PROCEDURE (SELF: Context) SetTicketKeyRotation* (seconds : LONGINT), NEW;
	(** Автоматическая ротация ключа тикетов без хранения: ключ старше seconds сменяется при выдаче или проверке тикета;
		старше двух периодов — забываются оба. 0 — без ротации (по умолчанию). Срок тикета разумно держать не длиннее периода.
		Касается хранилища по умолчанию. *)
		VAR m : MemTicketStore;
	BEGIN
		IF seconds < 0 THEN seconds := 0 END;
		IF SELF.tkMem = NIL THEN NEW(SELF.tkMem) END;
		m := SELF.tkMem; m.period := seconds
	END SetTicketKeyRotation;

	PROCEDURE (SELF: Context) SetTicketStore* (s : TicketStore), NEW;
	(** Своё хранилище ключей тикетов и реестра повторов (ADR 0165), например общее для процессов за одним адресом; включает
		тикеты без хранения. NIL — назад к хранилищу по умолчанию (в памяти процесса). *)
	BEGIN
		IF s = NIL THEN SELF.tkStore := NIL; SELF.SetStatelessTickets(SELF.stateless)
		ELSE SELF.tkStore := s; SELF.stateless := TRUE
		END
	END SetTicketStore;

	PROCEDURE SealTicket (IN key : TicketKey; IN st : ServerTicket; VAR out : ARRAY OF SHORTCHAR; ofs : AO.SIZE): AO.SIZE;
	(* состояние -> тикет под ключом key в out[ofs..]; итог — длина *)
		VAR plain, ct : ARRAY TkMaxState OF SHORTCHAR; nonce : ARRAY 12 OF SHORTCHAR; tag : ARRAY 16 OF SHORTCHAR;
			aad : ARRAY TkHead OF SHORTCHAR; n, i, al : AO.SIZE;
	BEGIN
		plain[0] := SHORT(CHR(st.suite DIV 256)); plain[1] := SHORT(CHR(st.suite MOD 256));
		d4(plain, 2, st.issued DIV 4294967296); d4(plain, 6, st.issued MOD 4294967296);
		d4(plain, 10, st.lifetime); d4(plain, 14, st.ageAdd);
		IF st.earlyOk THEN plain[18] := 1X ELSE plain[18] := 0X END;
		al := 0; WHILE (al < 31) & (st.alpn[al] # 0X) DO plain[20 + al] := st.alpn[al]; INC(al) END;
		plain[19] := SHORT(CHR(al)); n := 20 + al;
		plain[n] := SHORT(CHR(st.pskLen)); INC(n);
		FOR i := 0 TO st.pskLen - 1 DO plain[n + i] := st.psk[i] END;
		INC(n, st.pskLen);
		FOR i := 0 TO EctxLen - 1 DO plain[n + i] := st.ectx[i] END;
		INC(n, EctxLen);
		Rng.Generate(nonce, 0, 12);
		aad[0] := TkVersion;
		FOR i := 0 TO TkNameLen - 1 DO aad[1 + i] := key.name[i] END;
		FOR i := 0 TO 11 DO aad[1 + TkNameLen + i] := nonce[i] END;
		ChaCha20.Encrypt(key.enc, nonce, aad, TkHead, plain, n, ct, tag);
		FOR i := 0 TO TkHead - 1 DO out[ofs + i] := aad[i] END;
		FOR i := 0 TO n - 1 DO out[ofs + TkHead + i] := ct[i]; plain[i] := 0X END;
		FOR i := 0 TO 15 DO out[ofs + TkHead + n + i] := tag[i] END;
		RETURN TkOverhead + n
	END SealTicket;

	PROCEDURE (SELF: Context) OpenTicket (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; VAR st : ServerTicket): BOOLEAN, NEW;
	(* тикет без хранения -> состояние; FALSE — чужой ключ, подделка или битый формат (тогда полное рукопожатие) *)
		VAR plain, ct : ARRAY TkMaxState OF SHORTCHAR; nonce : ARRAY 12 OF SHORTCHAR; tag : ARRAY 16 OF SHORTCHAR;
			aad : ARRAY TkHead OF SHORTCHAR; n, i, al : AO.SIZE; ok : BOOLEAN; name : ARRAY TkNameLen OF SHORTCHAR; key : TicketKey;
	BEGIN
		n := len - TkOverhead;
		IF (n < 21) OR (n > TkMaxState) OR (data[ofs] # TkVersion) THEN RETURN FALSE END;
		FOR i := 0 TO TkNameLen - 1 DO name[i] := data[ofs + 1 + i] END;
		IF ~SELF.tkStore.OpenKey(name, key) THEN RETURN FALSE END;
		FOR i := 0 TO TkHead - 1 DO aad[i] := data[ofs + i] END;
		FOR i := 0 TO 11 DO nonce[i] := data[ofs + 1 + TkNameLen + i] END;
		FOR i := 0 TO n - 1 DO ct[i] := data[ofs + TkHead + i] END;
		FOR i := 0 TO 15 DO tag[i] := data[ofs + TkHead + n + i] END;
		ok := ChaCha20.Decrypt(key.enc, nonce, aad, TkHead, ct, n, tag, plain);
		IF ~ok & (mutTicketNoAuth IN mutations) THEN ChaCha20.StreamXor(key.enc, nonce, 1, ct, n, plain); ok := TRUE END;
		IF ~ok THEN RETURN FALSE END;
		st.suite := ORD(plain[0]) * 256 + ORD(plain[1]);
		st.issued := U32(plain, 2) * 4294967296 + U32(plain, 6);	(* r4 в INTEGER давал отрицательное при бите 31 (ADR 0146) *)
		st.lifetime := U32(plain, 10); st.ageAdd := U32(plain, 14);
		st.earlyOk := plain[18] = 1X;
		al := ORD(plain[19]);
		IF (al > 31) OR (21 + al > n) THEN RETURN FALSE END;
		FOR i := 0 TO al - 1 DO st.alpn[i] := plain[20 + i] END;
		st.alpn[al] := 0X;
		st.pskLen := ORD(plain[20 + al]);
		IF (st.pskLen = 0) OR (st.pskLen > MaxTLS13Secret) OR (21 + al + st.pskLen + EctxLen # n) THEN RETURN FALSE END;
		FOR i := 0 TO st.pskLen - 1 DO st.psk[i] := plain[21 + al + i]; plain[21 + al + i] := 0X END;
		FOR i := 0 TO EctxLen - 1 DO st.ectx[i] := plain[21 + al + st.pskLen + i] END;
		st.used := TRUE; st.earlyUsed := FALSE;
		RETURN TRUE
	END OpenTicket;

	PROCEDURE (SELF: Connection) AppendTranscript (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE), NEW;
		VAR buf : POINTER TO ARRAY OF SHORTCHAR; cap, i : AO.SIZE;
	BEGIN
		IF len <= 0 THEN RETURN END;
		IF SELF.hs.transcript = NIL THEN
			cap := 2048;
			NEW(SELF.hs.transcript, cap);
			SELF.hs.transcriptCap := cap;
			SELF.hs.transcriptLen := 0
		END;
		IF SELF.hs.transcriptLen + len > SELF.hs.transcriptCap THEN
			cap := SELF.hs.transcriptCap;
			WHILE cap < SELF.hs.transcriptLen + len DO
				cap := cap * 2
			END;
			NEW(buf, cap);
			FOR i := 0 TO SELF.hs.transcriptLen - 1 DO
				buf^[i] := SELF.hs.transcript^[i]
			END;
			SELF.hs.transcript := buf;
			SELF.hs.transcriptCap := cap
		END;
		FOR i := 0 TO len - 1 DO
			SELF.hs.transcript^[SELF.hs.transcriptLen + i] := data[ofs + i]
		END;
		INC(SELF.hs.transcriptLen, len)
	END AppendTranscript;

	PROCEDURE (SELF: Connection) TranscriptDigestAt (len : AO.SIZE; VAR digest : ARRAY OF SHORTCHAR), NEW;
		VAR h : CryptoHashes.Hash;
	BEGIN
		(* TLS 1.3: хеш набора (SHA-256 или SHA-384);
		   TLS 1.2: хеш PRF. *)
		IF SELF.tls13 THEN
			h := CryptoHashes.NewHash(SELF.hash13)
		ELSIF SELF.version[1] >= 3X THEN
			h := CryptoHashes.NewHash(SELF.hs.pendingSecurityParameters.PRFAlgorithm)
		ELSE
			h := CryptoHashes.NewHash("CryptoSHA256")
		END;
		IF h = NIL THEN
			h := CryptoHashes.NewHash("CryptoSHA256")
		END;
		h.Initialize;
		IF (SELF.hs.transcript # NIL) & (len > 0) THEN
			IF len > SELF.hs.transcriptLen THEN len := SELF.hs.transcriptLen END;
			h.Update(SELF.hs.transcript^, 0, len)
		END;
		h.GetHash(digest, 0)
	END TranscriptDigestAt;

	PROCEDURE (SELF: Connection) PrfDigestLen (): AO.SIZE, NEW;
	BEGIN
		IF (SELF.version[1] >= 3X)
			& (SELF.hs.pendingSecurityParameters.PRFAlgorithm = "CryptoSHA384") THEN
			RETURN 48
		END;
		RETURN 32
	END PrfDigestLen;

	PROCEDURE (SELF: Connection) TranscriptDigest (VAR digest : ARRAY OF SHORTCHAR), NEW;
	BEGIN
		SELF.TranscriptDigestAt(SELF.hs.transcriptLen, digest)
	END TranscriptDigest;

	(* Хеш транскрипта хешем схемы подписи (CertificateVerify TLS 1.2). *)
	PROCEDURE (SELF: Connection) TranscriptHash (scheme : AO.SIGNED32;
			VAR digest : ARRAY OF SHORTCHAR; VAR digestLen : AO.SIZE): BOOLEAN, NEW;
		VAR h : CryptoHashes.Hash;
	BEGIN
		digestLen := 0;
		h := TLSNewHash(scheme);
		IF h = NIL THEN RETURN FALSE END;
		h.Initialize;
		IF (SELF.hs.transcript # NIL) & (SELF.hs.transcriptLen > 0) THEN
			h.Update(SELF.hs.transcript^, 0, SELF.hs.transcriptLen)
		END;
		h.GetHash(digest, 0);
		digestLen := h.size;
		RETURN TRUE
	END TranscriptHash;

	(* ------------------- TLS 1.3: транскрипт и расписание ------------------- *)

	PROCEDURE (SELF: Connection) TranscriptHash13 (VAR digest : ARRAY OF SHORTCHAR;
			VAR digestLen : AO.SIZE), NEW;
		VAR ok : BOOLEAN; empty : ARRAY 1 OF SHORTCHAR;
	BEGIN
		empty[0] := 0X;
		IF SELF.hs.transcript = NIL THEN
			ok := TranscriptHashWith(SELF.hash13, empty, 0, digest, digestLen)
		ELSE
			ok := TranscriptHashWith(SELF.hash13, SELF.hs.transcript^, SELF.hs.transcriptLen, digest, digestLen)
		END;
		IF ~ok THEN digestLen := 0 END
	END TranscriptHash13;

	PROCEDURE (SELF: Connection) HashLen13 (): AO.SIZE, NEW;
	BEGIN
		RETURN HashSize(SELF.hash13)
	END HashLen13;

	(* Ключ и iv эпохи из traffic secret; seq обнуляет вызывающий. *)
	PROCEDURE (SELF: Connection) InitAEAD13 (VAR a : RecordAEAD13;
			IN secret : ARRAY OF SHORTCHAR; secretLen, keyLen : AO.SIZE), NEW;
		VAR key, iv, empty : ARRAY 32 OF SHORTCHAR;
	BEGIN
		a := NewRecordAEAD13(SELF.hs.pendingSecurityParameters.cipherSuite);
		IF a = NIL THEN RETURN END;
		empty[0] := 0X;
		IF ~HKDFExpandLabel(SELF.hash13, secret, secretLen, "key", 3,
				empty, 0, key, keyLen) THEN
			a := NIL; RETURN
		END;
		IF ~HKDFExpandLabel(SELF.hash13, secret, secretLen, "iv", 2,
				empty, 0, iv, MaxTLS13IV) THEN
			a := NIL; RETURN
		END;
		a.Init(NIL, key, keyLen, iv)
	END InitAEAD13;

	(* HKDF-Expand-Label с уже вычисленным контекстом (хешем
	   транскрипта; для "derived" и "traffic upd" контекст особый). *)
	PROCEDURE (SELF: Connection) DeriveSecret13 (IN secret : ARRAY OF SHORTCHAR;
			secretLen : AO.SIZE; IN label : ARRAY OF SHORTCHAR; labelLen : AO.SIZE;
			IN context : ARRAY OF SHORTCHAR; contextLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR), NEW;
		VAR len, hl : AO.SIZE;
	BEGIN
		hl := SELF.HashLen13();
		IF ~HKDFExpandLabel(SELF.hash13, secret, secretLen, label, labelLen,
				context, contextLen, out, hl) THEN
			FOR len := 0 TO MaxTLS13Secret - 1 DO out[len] := 0X END
		END
	END DeriveSecret13;

	PROCEDURE (SELF: Connection) SetupHash13 (cipherSuite : AO.SIGNED32), NEW;
	BEGIN
		TLS13HashName(cipherSuite, SELF.hash13)
	END SetupHash13;

	(* RFC 8446, 4.4.1: при HelloRetryRequest ClientHello1 в
	   транскрипте заменяется синтетическим message_hash. *)
	PROCEDURE (SELF: Connection) ReplaceClientHelloWithHash13 , NEW;
		VAR h : CryptoHashes.Hash; digest : ARRAY 64 OF SHORTCHAR;
			hlen, i, total : AO.SIZE;
	BEGIN
		h := CryptoHashes.NewHash(SELF.hash13);
		IF h = NIL THEN RETURN END;
		h.Initialize;
		IF SELF.hs.transcript # NIL THEN
			h.Update(SELF.hs.transcript^, 0, SELF.hs.transcriptLen)
		END;
		h.GetHash(digest, 0);
		hlen := h.size;
		total := 4 + hlen;
		IF (SELF.hs.transcript = NIL) OR (SELF.hs.transcriptCap < total) THEN
			NEW(SELF.hs.transcript, total);
			SELF.hs.transcriptCap := total
		END;
		SELF.hs.transcript^[0] := 0FEX;
		SELF.hs.transcript^[1] := 0X;
		SELF.hs.transcript^[2] := 0X;
		SELF.hs.transcript^[3] := (*WARN CONV CAST*)SHORT(CHR(hlen));
		FOR i := 0 TO hlen - 1 DO
			SELF.hs.transcript^[4 + i] := digest[i]
		END;
		SELF.hs.transcriptLen := total
	END ReplaceClientHelloWithHash13;

	(* Готовит handshake- и master-секреты по ClientHello..ServerHello.
	   Клиент вызывает после ServerHello, сервер — после отправки
	   ServerHello (транскрипт к этому моменту уже содержит его). *)
	PROCEDURE (SELF: Connection) DeriveHandshakeSecrets13 , NEW;
		VAR zeros, empty, digest, early, derived, hs, derived2, emptyHash : ARRAY 64 OF SHORTCHAR;
			digestLen, hl, keyLen, i, emptyHashLen : AO.SIZE;
	BEGIN
		hl := SELF.HashLen13();
		keyLen := TLS13KeyLen(SELF.hs.pendingSecurityParameters.cipherSuite);
		FOR i := 0 TO hl - 1 DO zeros[i] := 0X END;
		empty[0] := 0X;
		(* early_secret = HKDF-Extract(0, PSK); без PSK — от нулей. *)
		EarlySecret(SELF.hash13, SELF.hs.psk, SELF.hs.pskLen, early);
		(* Context для "derived" — Transcript-Hash(""), а не пустая строка. *)
		IF ~TranscriptHashWith(SELF.hash13, empty, 0, emptyHash, emptyHashLen) THEN
			emptyHashLen := 0
		END;
		SELF.DeriveSecret13(early, hl, "derived", 7, emptyHash, emptyHashLen, derived);
		HKDF.Extract(SELF.hash13, derived, hl, SELF.hs.sharedSecret, SELF.hs.sharedLen, hs);
		SELF.DeriveSecret13(hs, hl, "derived", 7, emptyHash, emptyHashLen, derived2);
		HKDF.Extract(SELF.hash13, derived2, hl, zeros, hl, SELF.hs.masterSecret13);
		SELF.TranscriptHash13(digest, digestLen);
		SELF.DeriveSecret13(hs, hl, "c hs traffic", 12, digest, digestLen, SELF.hs.clientHsSecret);
		SELF.DeriveSecret13(hs, hl, "s hs traffic", 12, digest, digestLen, SELF.hs.serverHsSecret);
		IF SELF.client THEN
			SELF.InitAEAD13(SELF.readAEAD, SELF.hs.serverHsSecret, hl, keyLen);
			SELF.InitAEAD13(SELF.writeAEAD, SELF.hs.clientHsSecret, hl, keyLen)
		ELSE
			SELF.InitAEAD13(SELF.writeAEAD, SELF.hs.serverHsSecret, hl, keyLen);
			SELF.InitAEAD13(SELF.readAEAD, SELF.hs.clientHsSecret, hl, keyLen);
			IF SELF.hs.earlyAccepted & ~SELF.quic THEN
				(* ранние данные принятые: до EndOfEarlyData читаем ранними ключами, ключи рукопожатия ждут *)
				SELF.hs.hsReadAEAD := SELF.readAEAD;
				SELF.InitAEAD13(SELF.readAEAD, SELF.hs.earlyTraffic, hl, keyLen);
				SELF.earlyPhase := TRUE
			END
		END;
		SELF.readSeq.Init;
		SELF.writeSeq.Init;
		IF SELF.qs # NIL THEN SELF.qs.quicHave := SELF.qs.quicHave + {0, 1} END
	END DeriveHandshakeSecrets13;

	(* resumption_master_secret по транскрипту до клиентского Finished включительно (RFC 8446, 7.1). *)
	PROCEDURE (SELF: Connection) DeriveResumption13 , NEW;
		VAR digest : ARRAY 64 OF SHORTCHAR; dl : AO.SIZE;
	BEGIN
		SELF.TranscriptHash13(digest, dl);
		IF SELF.keys = NIL THEN NEW(SELF.keys) END;
		SELF.DeriveSecret13(SELF.hs.masterSecret13, SELF.HashLen13(), "res master", 10, digest, dl, SELF.keys.resMaster)
	END DeriveResumption13;

	(* application-секреты по ClientHello..server Finished. appDigest
	   снимается вызывающим: у клиента после проверки Finished, у
	   сервера после его отправки. *)
	PROCEDURE (SELF: Connection) DeriveAppSecrets13 , NEW;
		VAR hl, keyLen : AO.SIZE;
	BEGIN
		hl := SELF.HashLen13();
		keyLen := TLS13KeyLen(SELF.hs.pendingSecurityParameters.cipherSuite);
		SELF.DeriveSecret13(SELF.hs.masterSecret13, hl, "c ap traffic", 12,
			SELF.hs.appDigest, SELF.hs.appDigestLen, SELF.hs.clientAppSecret);
		SELF.DeriveSecret13(SELF.hs.masterSecret13, hl, "s ap traffic", 12,
			SELF.hs.appDigest, SELF.hs.appDigestLen, SELF.hs.serverAppSecret);
		IF SELF.keys = NIL THEN NEW(SELF.keys) END;
		SELF.DeriveSecret13(SELF.hs.masterSecret13, hl, "exp master", 10,
			SELF.hs.appDigest, SELF.hs.appDigestLen, SELF.keys.expMaster);
		IF SELF.client THEN
			SELF.InitAEAD13(SELF.hs.appReadAEAD, SELF.hs.serverAppSecret, hl, keyLen);
			SELF.InitAEAD13(SELF.hs.appWriteAEAD, SELF.hs.clientAppSecret, hl, keyLen);
			CopySecret(SELF.hs.serverAppSecret, SELF.keys.readApp);
			CopySecret(SELF.hs.clientAppSecret, SELF.keys.writeApp)
		ELSE
			SELF.InitAEAD13(SELF.hs.appReadAEAD, SELF.hs.clientAppSecret, hl, keyLen);
			SELF.InitAEAD13(SELF.hs.appWriteAEAD, SELF.hs.serverAppSecret, hl, keyLen);
			CopySecret(SELF.hs.clientAppSecret, SELF.keys.readApp);
			CopySecret(SELF.hs.serverAppSecret, SELF.keys.writeApp)
		END;
		IF SELF.qs # NIL THEN SELF.qs.quicHave := SELF.qs.quicHave + {2, 3} END
	END DeriveAppSecrets13;

	PROCEDURE (SELF: Connection) NextTrafficSecret13 (IN cur : ARRAY OF SHORTCHAR;
			VAR next : ARRAY OF SHORTCHAR), NEW;
		VAR empty : ARRAY 1 OF SHORTCHAR;
	BEGIN
		empty[0] := 0X;
		SELF.DeriveSecret13(cur, SELF.HashLen13(), "traffic upd", 11,
			empty, 0, next)
	END NextTrafficSecret13;

	PROCEDURE (SELF: Connection) Suite (): AO.SIGNED32, NEW;
	(* Набор шифров: выбранный в рукопожатии, после TrimHandshake — запомненный итог. *)
	BEGIN
		IF (SELF.hs # NIL) & (SELF.hs.pendingSecurityParameters # NIL) THEN
			RETURN SELF.hs.pendingSecurityParameters.cipherSuite
		END;
		RETURN SELF.doneSuite
	END Suite;

	PROCEDURE (SELF: Connection) UpdateReadKeys13 , NEW;
		VAR next : ARRAY MaxTLS13Secret OF SHORTCHAR;
	BEGIN
		SELF.NextTrafficSecret13(SELF.keys.readApp, next);
		CopySecret(next, SELF.keys.readApp);
		SELF.InitAEAD13(SELF.readAEAD, next, SELF.HashLen13(),
			TLS13KeyLen(SELF.Suite()));
		SELF.readSeq.Init
	END UpdateReadKeys13;

	PROCEDURE (SELF: Connection) UpdateWriteKeys13 , NEW;
		VAR next : ARRAY MaxTLS13Secret OF SHORTCHAR;
	BEGIN
		SELF.NextTrafficSecret13(SELF.keys.writeApp, next);
		CopySecret(next, SELF.keys.writeApp);
		SELF.InitAEAD13(SELF.writeAEAD, next, SELF.HashLen13(),
			TLS13KeyLen(SELF.Suite()));
		SELF.writeSeq.Init
	END UpdateWriteKeys13;

	PROCEDURE (SELF: Connection) PqOn (): BOOLEAN, NEW;
	BEGIN
		RETURN (SELF.context # NIL) & ~SELF.context.noPqHybrid
	END PqOn;

	PROCEDURE (SELF: Connection) CnsaOn* (): BOOLEAN, NEW;
	(** Включён ли режим CNSA (Context.SetCnsa). *)
	BEGIN
		RETURN (SELF.context # NIL) & (SELF.context.policy # NIL) & SELF.context.policy.cnsa
	END CnsaOn;

	PROCEDURE (SELF: Connection) ShareLenOk (group, len : AO.SIZE): BOOLEAN, NEW;
		(* доля известной группы нужной длины; гибрид — только когда он не выключен политикой *)
	BEGIN
		IF SELF.CnsaOn() THEN
			RETURN ((group = GroupSecp384r1MLKEM1024) & (len = HybridP384Share))
				OR ((group = GroupMLKEM1024) & (len = KemShare1024))
		END;
		RETURN ((group = GroupX25519) & (len = 32))
			OR ((group = GroupSecp256r1) & (len = 65))
			OR ((group = GroupSecp384r1) & (len = 97))
			OR ((group = GroupX25519MLKEM768) & (len = HybridClientShare) & SELF.PqOn())
			OR ((group = GroupSecp384r1MLKEM1024) & (len = HybridP384Share) & SELF.PqOn())
			OR ((group = GroupMLKEM1024) & (len = KemShare1024) & SELF.PqOn())
	END ShareLenOk;

	PROCEDURE (SELF: Connection) FindShare (group : AO.SIGNED32;
			VAR pub : ARRAY OF SHORTCHAR; VAR len : AO.SIZE): BOOLEAN, NEW;
		VAR i, j : AO.SIZE;
	BEGIN
		len := 0;
		FOR i := 0 TO SELF.hs.shareCount - 1 DO
			IF SELF.hs.shareGroup[i] = group THEN
				len := SELF.hs.shareLen[i];
				FOR j := 0 TO len - 1 DO
					pub[j] := SELF.hs.sharePub[SELF.hs.shareOfs[i] + j]
				END;
				RETURN TRUE
			END
		END;
		RETURN FALSE
	END FindShare;

	PROCEDURE (SELF: Connection) ClientSignScheme (): AO.SIGNED32, NEW;
	BEGIN
		IF (SELF.context # NIL) & (SELF.context.clientEcCurve # NIL) THEN
			IF SELF.context.clientEcCurve.n = 8 THEN RETURN SigEcdsaP256Sha256 END;
			IF SELF.context.clientEcCurve.n = 12 THEN RETURN SigEcdsaP384Sha384 END;
			RETURN 0
		END;
		IF (SELF.context # NIL) & (SELF.context.clientPrivateKey # NIL) THEN
			RETURN SigRsaPkcs1Sha256
		END;
		RETURN 0
	END ClientSignScheme;

	PROCEDURE (SELF: Connection) AwaitStateNotEqual* (s : AO.SIGNED32) : BOOLEAN, NEW;

	BEGIN

		RETURN ( SELF.state #  s);

	END AwaitStateNotEqual;

	PROCEDURE (SELF: Connection) AwaitStateEqual* (s : AO.SIGNED32) : BOOLEAN, NEW;

	BEGIN

		RETURN ( SELF.state =  s)

	END AwaitStateEqual; 

	PROCEDURE (SELF: Connection) SetState* (s : AO.SIGNED8), NEW;

	BEGIN

		SELF.state := s
	END SetState;

	PROCEDURE (SELF: Connection) ChangeWriteState , NEW;

	BEGIN
		SELF.currentWriteState := SELF.hs.pendingWriteState;
		NEW(SELF.hs.pendingWriteState); SELF.hs.pendingWriteState.Init();
	END ChangeWriteState;

	PROCEDURE (SELF: Connection) ChangeReadState , NEW;

	BEGIN
		SELF.currentReadState := SELF.hs.pendingReadState;
		NEW(SELF.hs.pendingReadState);SELF.hs.pendingReadState.Init();
	END ChangeReadState;

	PROCEDURE (SELF: Connection) SetServerName* (IN name : ARRAY OF SHORTCHAR), NEW;
	(** Ожидаемое имя сервера для проверки сертификата (SAN/CN) в
		клиентском Open. Без вызова имя берётся из remoteAdr до ":".
		Транспорту узлов нужно имя узла, а не IP-адрес. *)
		VAR i : AO.SIZE;
	BEGIN
		i := 0;
		WHILE (i < 255) & (i < LEN(name)) & (name[i] # 0X) DO INC(i) END;
		NEW(SELF.serverName, i + 1);
		i := 0;
		WHILE (i < LEN(SELF.serverName^) - 1) DO SELF.serverName[i] := name[i]; INC(i) END;
		SELF.serverName[i] := 0X;
		SELF.serverNameSet := TRUE
	END SetServerName;

	PROCEDURE (SELF: Context) SetHandshakeTimeout* (ms : LONGINT), NEW;
	(** Общий срок серверного рукопожатия в Accept (по умолчанию 10 с; 0 — без срока): молчащий или
		«капающий по байту» клиент не держит Accept дольше. Срок проверяется между записями; одно
		чтение ограничено тайм-аутом потока (10 с). *)
	BEGIN
		SELF.handshakeMs := ms
	END SetHandshakeTimeout;

	PROCEDURE (SELF: Context) SetAlpn* (IN list : ARRAY OF SHORTCHAR), NEW;
	(** Протоколы ALPN через запятую, например "h2,http/1.1". Клиент предлагает их все,
		сервер выбирает первый из своего списка, который предложил клиент; без общего
		протокола рукопожатие идёт без ALPN. *)
		VAR i : AO.SIZE;
	BEGIN
		i := 0;
		WHILE (i < LEN(SELF.alpn) - 1) & (i < LEN(list)) & (list[i] # 0X) DO SELF.alpn[i] := list[i]; INC(i) END;
		SELF.alpn[i] := 0X
	END SetAlpn;

	PROCEDURE (SELF: Context) AddServerName* (IN name : ARRAY OF SHORTCHAR; ctx : Context): BOOLEAN, NEW;
	(** Виртуальный хост: клиент с SNI = name получит сертификат контекста ctx (политика
		набора шифров — этого же контекста). До 16 имён. *)
		VAR i : AO.SIZE;
	BEGIN
		IF (SELF.sniCount >= MaxSniContexts) OR (ctx = NIL) THEN RETURN FALSE END;
		i := 0;
		WHILE (i < 127) & (i < LEN(name)) & (name[i] # 0X) DO SELF.sniName[SELF.sniCount][i] := name[i]; INC(i) END;
		SELF.sniName[SELF.sniCount][i] := 0X;
		SELF.sniCtx[SELF.sniCount] := ctx;
		INC(SELF.sniCount);
		RETURN TRUE
	END AddServerName;

	PROCEDURE SameName (IN a, b : ARRAY OF SHORTCHAR): BOOLEAN;
	(* сравнение имён хостов без учёта регистра ASCII *)
		VAR i : AO.SIZE; x, y : SHORTCHAR;
	BEGIN
		i := 0;
		LOOP
			IF (i >= LEN(a)) OR (i >= LEN(b)) THEN RETURN (i >= LEN(a)) OR (a[i] = 0X) & ((i >= LEN(b)) OR (b[i] = 0X)) END;
			x := a[i]; y := b[i];
			IF (x >= "A") & (x <= "Z") THEN x := SHORT(CHR(ORD(x) + 32)) END;
			IF (y >= "A") & (y <= "Z") THEN y := SHORT(CHR(ORD(y) + 32)) END;
			IF x # y THEN RETURN FALSE END;
			IF x = 0X THEN RETURN TRUE END;
			INC(i)
		END
	END SameName;

	PROCEDURE (SELF: Connection) ExportKeyingMaterial* (IN label : ARRAY OF SHORTCHAR; labelLen : AO.SIZE;
			IN context : ARRAY OF SHORTCHAR; contextLen : AO.SIZE; VAR out : ARRAY OF SHORTCHAR; outLen : AO.SIZE): BOOLEAN, NEW;
	(** Экспортёр ключевого материала (RFC 5705; TLS 1.3 — RFC 8446, 7.5) после рукопожатия: outLen байтов в out по метке
		label[0, labelLen) и контексту context[0, contextLen). contextLen < 0 — без контекста (в TLS 1.2 это не то же,
		что пустой контекст; в TLS 1.3 одно и то же). FALSE — рукопожатие не закончено или длины неверны. *)
	BEGIN
		IF ~SELF.tls13 THEN
			IF (SELF.exp12 = NIL) OR (SELF.State() # TCP.Established) THEN RETURN FALSE END;
			RETURN TLS12Exporter(SELF.exp12.prf, SELF.exp12.master, SELF.exp12.randoms, label, labelLen,
				context, contextLen, out, outLen)
		END;
		IF (SELF.keys = NIL) OR (SELF.hash13[0] = 0X) THEN RETURN FALSE END;
		IF contextLen < 0 THEN contextLen := 0 END;
		RETURN TLS13Exporter(SELF.hash13, SELF.keys.expMaster, SELF.HashLen13(), label, labelLen, context, contextLen, out, outLen)
	END ExportKeyingMaterial;

	PROCEDURE (SELF: Connection) NegotiatedAlpn* (OUT proto : ARRAY OF SHORTCHAR), NEW;
	(** Согласованный протокол ALPN после рукопожатия; пустая строка — не согласован. *)
		VAR i : AO.SIZE;
	BEGIN
		i := 0;
		WHILE (i < LEN(proto) - 1) & (SELF.alpnChosen[i] # 0X) DO proto[i] := SELF.alpnChosen[i]; INC(i) END;
		proto[i] := 0X
	END NegotiatedAlpn;

	PROCEDURE (SELF: Connection) ClientServerName* (OUT name : ARRAY OF SHORTCHAR), NEW;
	(** На стороне сервера: имя из SNI клиента (пусто, если клиент его не прислал). *)
		VAR i : AO.SIZE;
	BEGIN
		i := 0;
		IF SELF.clientName # NIL THEN
			WHILE (i < LEN(name) - 1) & (SELF.clientName[i] # 0X) DO name[i] := SELF.clientName[i]; INC(i) END
		END;
		name[i] := 0X
	END ClientServerName;

	(* Выбор ALPN на сервере: wire — список ProtocolName (2 байта длины списка, затем 1-байтовые длины). *)
	PROCEDURE (SELF: Connection) PickAlpn (IN data : ARRAY OF SHORTCHAR; epos, elen : AO.SIZE), NEW;
		VAR listEnd, ipos, k, n, j, ps, pe : AO.SIZE; ok : BOOLEAN;
	BEGIN
		SELF.alpnChosen[0] := 0X;
		IF (SELF.context.alpn[0] = 0X) OR (elen < 2) THEN RETURN END;
		listEnd := epos + 2 + 256 * ORD(data[epos]) + ORD(data[epos + 1]);
		IF listEnd > epos + elen THEN RETURN END;
		(* по предпочтению сервера: каждый протокол своего списка ищем в предложении клиента *)
		ps := 0;
		WHILE SELF.context.alpn[ps] # 0X DO
			pe := ps;
			WHILE (SELF.context.alpn[pe] # 0X) & (SELF.context.alpn[pe] # ",") DO INC(pe) END;
			n := pe - ps;
			IF (n > 0) & (n < 32) THEN
				ipos := epos + 2;
				WHILE ipos < listEnd DO
					k := ORD(data[ipos]);
					IF (k = n) & (ipos + 1 + k <= listEnd) THEN
						ok := TRUE; j := 0;
						WHILE ok & (j < n) DO
							IF data[ipos + 1 + j] # SELF.context.alpn[ps + j] THEN ok := FALSE END;
							INC(j)
						END;
						IF ok THEN
							FOR j := 0 TO n - 1 DO SELF.alpnChosen[j] := SELF.context.alpn[ps + j] END;
							SELF.alpnChosen[n] := 0X;
							RETURN
						END
					END;
					INC(ipos, 1 + k)
				END
			END;
			ps := pe;
			IF SELF.context.alpn[ps] = "," THEN INC(ps) END
		END
	END PickAlpn;

	(* Клиент: ALPN из ServerHello/EncryptedExtensions — ровно один протокол из предложенных. *)
	PROCEDURE (SELF: Connection) TakeAlpn (IN data : ARRAY OF SHORTCHAR; epos, elen : AO.SIZE): BOOLEAN, NEW;
		VAR k, j : AO.SIZE;
	BEGIN
		SELF.alpnChosen[0] := 0X;
		IF elen < 3 THEN RETURN FALSE END;
		IF 256 * ORD(data[epos]) + ORD(data[epos + 1]) + 2 # elen THEN RETURN FALSE END;
		k := ORD(data[epos + 2]);
		IF (k = 0) OR (k >= 32) OR (3 + k # elen) THEN RETURN FALSE END;
		FOR j := 0 TO k - 1 DO SELF.alpnChosen[j] := data[epos + 3 + j] END;
		SELF.alpnChosen[k] := 0X;
		RETURN TRUE
	END TakeAlpn;

	(* ext ALPN в ClientHello/ServerHello/EncryptedExtensions: type 16, одно или несколько имён *)
	PROCEDURE PutAlpn (VAR data : ARRAY OF SHORTCHAR; VAR pos : AO.SIZE; IN list : ARRAY OF SHORTCHAR);
		VAR i, ps, pe, listLen, lenPos : AO.SIZE;
	BEGIN
		data[pos] := 0X; data[pos + 1] := 10X; INC(pos, 2);
		lenPos := pos; INC(pos, 4);	(* длина расширения и длина списка — после *)
		listLen := 0; ps := 0;
		WHILE list[ps] # 0X DO
			pe := ps;
			WHILE (list[pe] # 0X) & (list[pe] # ",") DO INC(pe) END;
			IF (pe > ps) & (pe - ps < 32) THEN
				data[pos] := SHORT(CHR(pe - ps)); INC(pos);
				FOR i := ps TO pe - 1 DO data[pos] := list[i]; INC(pos) END;
				INC(listLen, 1 + pe - ps)
			END;
			ps := pe;
			IF list[ps] = "," THEN INC(ps) END
		END;
		data[lenPos] := SHORT(CHR((listLen + 2) DIV 256)); data[lenPos + 1] := SHORT(CHR((listLen + 2) MOD 256));
		data[lenPos + 2] := SHORT(CHR(listLen DIV 256)); data[lenPos + 3] := SHORT(CHR(listLen MOD 256))
	END PutAlpn;

	PROCEDURE (SELF: Connection) EctxAt (i : INTEGER): SHORTCHAR, NEW;
	(* Байт отпечатка контекста ранних данных; вне QUIC — нули. *)
	BEGIN
		IF SELF.qs = NIL THEN RETURN 0X END;
		RETURN SELF.qs.quicEctx[i]
	END EctxAt;

	PROCEDURE (SELF: Connection) TakeQuicParams (IN data : ARRAY OF SHORTCHAR; pos, len : AO.SIZE), NEW;
		VAR i : INTEGER;
	BEGIN
		IF SELF.qs = NIL THEN RETURN END;	(* параметры QUIC поверх TCP не нужны *)
		NEW(SELF.qs.quicPeer, len);
		FOR i := 0 TO SHORT(len) - 1 DO SELF.qs.quicPeer[i] := data[pos + i] END
	END TakeQuicParams;

	PROCEDURE (SELF: Connection) PutQuicParams (VAR data : ARRAY OF SHORTCHAR; VAR pos : AO.SIZE), NEW;
		(* расширение quic_transport_parameters (57) со своими параметрами *)
		VAR i, n : AO.SIZE;
	BEGIN
		IF SELF.quic & (SELF.qs.quicLocal # NIL) THEN
			n := LEN(SELF.qs.quicLocal^);
			data[pos] := 0X; data[pos + 1] := 39X;
			data[pos + 2] := SHORT(CHR(n DIV 256)); data[pos + 3] := SHORT(CHR(n MOD 256));
			INC(pos, 4);
			FOR i := 0 TO n - 1 DO data[pos + i] := SELF.qs.quicLocal[i] END;
			INC(pos, n)
		END
	END PutQuicParams;

	PROCEDURE (SELF: Connection) HandshakeState* (): AO.SIGNED32, NEW;
	(** Шаг рукопожатия (для диагностики транспорта). *)
	BEGIN
		RETURN SELF.handshakeState
	END HandshakeState;

	PROCEDURE (SELF: Connection) ConnAlive* (): BOOLEAN, NEW;
	(** Состояние нижнего TCP-соединения без разыменования NIL. *)
	BEGIN
		RETURN (SELF.conn # NIL) & SELF.conn.Alive()
	END ConnAlive;

	PROCEDURE (SELF: Connection) ListenHandle* (): INTEGER, NEW;
	(** Пост: дескриптор слушателя для ожидания готовности; -1 — это
		соединение не слушает. *)
	BEGIN
		IF SELF.conn = NIL THEN RETURN -1 ELSE RETURN SELF.conn.ListenerHandle() END
	END ListenHandle;

	PROCEDURE (SELF: Connection) SafeClose*, NEW;
	(** Закрыть, не посылая close_notify в уже оборванное соединение:
		Close в этом случае обращается к отсутствующему потоку. *)
	BEGIN
		IF SELF.conn = NIL THEN SELF.SetState(TCP.Closed); RETURN END;
		IF SELF.conn.Alive() THEN SELF.Close
		ELSE
			SELF.conn.Close;
			IF SELF.applicationDataPipe # NIL THEN SELF.applicationDataPipe.Close END;
			IF SELF.ownsContext & (SELF.context # NIL) THEN SELF.context.Dispose END;
			SELF.SetState(TCP.Closed)
		END
	END SafeClose;

	PROCEDURE (SELF: Connection) PeerCertificate* (): X509.Certificate, NEW;
	(** Пост: сертификат второй стороны после рукопожатия (клиент —
		серверный, сервер — клиентский); NIL до проверки. *)
	BEGIN
		IF SELF.client THEN RETURN SELF.serverCert ELSE RETURN SELF.clientCert END
	END PeerCertificate;

	PROCEDURE (SELF: Connection) SetContext* (ctx : Context), NEW;

	BEGIN
		ASSERT(SELF.conn = NIL);
		SELF.context := ctx;
		SELF.version[0] := ctx.policy.version[0];
		SELF.version[1] := ctx.policy.version[1];
		IF SELF.version[1] < 3X THEN
			NEW(SELF.hs.hsMD5send);
			NEW(SELF.hs.hsSHAsend);
			NEW(SELF.hs.hsMD5verify);
			NEW(SELF.hs.hsSHAverify);
			SELF.hs.hsMD5send.Initialize;
			SELF.hs.hsSHAsend.Initialize;
			SELF.hs.hsMD5verify.Initialize;
			SELF.hs.hsSHAverify.Initialize
		ELSE
			SELF.hs.hsHashSend := CryptoHashes.NewHash("CryptoSHA256");
			SELF.hs.hsHashVerify := CryptoHashes.NewHash("CryptoSHA256");
			IF SELF.hs.hsHashSend = SELF.hs.hsHashVerify THEN HALT(20) END;
			SELF.hs.hsHashSend.Initialize;
			SELF.hs.hsHashVerify.Initialize
		END
	END SetContext;

	PROCEDURE (SELF: Connection) SetDefaultPolicy* , NEW;
		VAR
			ctx: Context;
	BEGIN
		NEW(ctx); ctx.Init(defaultCipherPolicy);
		SELF.SetContext(ctx);
		SELF.ownsContext := TRUE
	END SetDefaultPolicy;


	PROCEDURE (SELF: Connection) Connect* , NEW;

	BEGIN
		Streams.OpenReader(SELF.in, SELF.conn. receiver);
		Streams.OpenWriter(SELF.out, SELF.conn.sender);
		SELF.SetState((*WARN CONV CAST*)SHORT(ClientHandshake));
		SELF.handshakeState := GenerateClientHello
	END Connect;


		PROCEDURE (s: Connection) IsConnected* (): BOOLEAN;
		BEGIN
			RETURN s.conn.IsConnected();
		END IsConnected;

	PROCEDURE (SELF: Connection) NegotiatedVersion* (): AO.SIGNED32, NEW;
	BEGIN
		RETURN 256 * ORD(SELF.version[0]) + ORD(SELF.version[1])
	END NegotiatedVersion;

	PROCEDURE (SELF: Connection) NegotiatedSuite* (): AO.SIGNED32, NEW;
	BEGIN
		RETURN SELF.Suite()
	END NegotiatedSuite;

	PROCEDURE (SELF: Connection) NegotiatedGroup* (): AO.SIGNED32, NEW;
	BEGIN
		IF (SELF.hs # NIL) & (SELF.hs.group # NIL) THEN
			RETURN SELF.hs.group.id
		END;
		RETURN SELF.doneGroup
	END NegotiatedGroup;

	PROCEDURE (SELF: Connection) NegotiatedScheme* (): AO.SIGNED32, NEW;
	BEGIN
		IF SELF.hs # NIL THEN RETURN SELF.hs.negotiatedSigScheme END;
		RETURN SELF.doneScheme
	END NegotiatedScheme;

	PROCEDURE (SELF: Connection) CnsaReasons* (): SET, NEW;
	(** Что в согласованном соединении не из списка CNSA: биты CryptoCnsa.ReasonVersion/Suite/Group/Scheme/Cert.
		Пусто — соединение CNSA. Пока рукопожатие идёт, оценка предварительная. *)
		VAR r: SET; v: AO.SIGNED32; cert: X509.Certificate;
	BEGIN
		r := {};
		IF SELF.tls13 THEN v := Cnsa.Tls13 ELSE v := SELF.NegotiatedVersion() END;
		IF ~Cnsa.VersionOk(v) THEN INCL(r, Cnsa.ReasonVersion) END;
		IF ~Cnsa.SuiteOk(SELF.NegotiatedSuite()) THEN INCL(r, Cnsa.ReasonSuite) END;
		IF ~Cnsa.GroupOk(SELF.NegotiatedGroup()) THEN INCL(r, Cnsa.ReasonGroup) END;
		IF ~Cnsa.SchemeOk(SELF.NegotiatedScheme()) THEN INCL(r, Cnsa.ReasonScheme) END;
		IF SELF.client THEN cert := SELF.serverCert
		ELSIF SELF.context # NIL THEN cert := SELF.context.certChain
		ELSE cert := NIL
		END;
		IF ~CertKeyCnsa(cert) THEN INCL(r, Cnsa.ReasonCert) END;
		RETURN r
	END CnsaReasons;

	PROCEDURE (SELF: Connection) NegotiatedCnsa* (): BOOLEAN, NEW;
	(** TRUE, если версия, набор шифров, группа, схема подписи и ключ сертификата — все из списка CNSA. *)
	BEGIN
		RETURN SELF.CnsaReasons() = {}
	END NegotiatedCnsa;

	PROCEDURE (SELF: Connection) NonCnsaReasons* (OUT s: ARRAY OF SHORTCHAR), NEW;
	(** Причины «не CNSA» словами; пусто для соединения CNSA. *)
	BEGIN
		Cnsa.ReasonText(SELF.CnsaReasons(), s)
	END NonCnsaReasons;

	PROCEDURE (SELF: Connection) NoteCnsa* , NEW;
	(** Предупреждения CryptoCnsa о согласованном не-CNSA: по одной строке на значение за процесс. *)
		VAR r: SET;
	BEGIN
		r := SELF.CnsaReasons();
		IF r = {} THEN RETURN END;
		IF Cnsa.ReasonVersion IN r THEN
			IF SELF.tls13 THEN Cnsa.NoteNum("TLS version", 772) ELSE Cnsa.NoteNum("TLS version", SELF.NegotiatedVersion()) END
		END;
		IF Cnsa.ReasonSuite IN r THEN Cnsa.NoteNum("TLS cipher suite", SELF.NegotiatedSuite()) END;
		IF Cnsa.ReasonGroup IN r THEN Cnsa.NoteNum("TLS key exchange group", SELF.NegotiatedGroup()) END;
		IF Cnsa.ReasonScheme IN r THEN Cnsa.NoteNum("TLS signature scheme", SELF.NegotiatedScheme()) END;
		IF Cnsa.ReasonCert IN r THEN Cnsa.Note("TLS certificate key") END
	END NoteCnsa;


	PROCEDURE (SELF: Connection) SetConnection* (c : TCP.Connection), NEW;

	BEGIN
		ASSERT(SELF.conn = NIL);
		ASSERT(SELF.State() = TCP.Unused);
		SELF.conn := c;
		IF SELF.push THEN
			(* Автомат: транспорт — память, буферы потоков не нужны (4 КиБ на каждый по умолчанию). *)
			NEW(SELF.in); SELF.in.InitReader(SELF.conn.receiver, 16);
			NEW(SELF.out); SELF.out.InitWriter(SELF.conn.sender, 16)
		ELSE
			Streams.OpenReader(SELF.in, SELF.conn.receiver);
			Streams.OpenWriter(SELF.out, SELF.conn.sender)
		END;
		SELF.SetState((*WARN CONV CAST*)SHORT(ServerHandshake));
		SELF.handshakeState := AwaitClientHello
	END SetConnection;



	PROCEDURE (SELF: Connection) PrintDirection (send : BOOLEAN), NEW;

	BEGIN
		IF SELF.client & send THEN
			StdLog.String("CLIENT: C > S ")
		ELSIF SELF.client & ~send THEN
			StdLog.String("CLIENT: S > C ")
		ELSIF ~SELF.client & send THEN
			StdLog.String("SERVER: S > C ")
		ELSE
			StdLog.String("SERVER: C > S ")
		END
	END PrintDirection;

	(* Запись TLS 1.3: внешний тип всегда application_data, версия
	   записи 0303, открытый текст — данные || внутренний тип. *)
	PROCEDURE (SELF: Connection) SendRecord13 (VAR data : ARRAY OF SHORTCHAR;
			contentType, ofs, len : AO.SIZE), NEW;
		VAR seq : ARRAY 8 OF SHORTCHAR; tag : ARRAY 16 OF SHORTCHAR;
			total : AO.SIZE;
	BEGIN
		SELF.writeSeq.Inc();
		SELF.writeSeq.GetBytes(seq, 0);
		total := len + 1 + SELF.writeAEAD.tagLen;
		SELF.writeAEAD.Seal(data, ofs, len, contentType, seq, data, ofs, tag);
		SELF.out.Char(SHORT(CHR(23)));
		SELF.out.Char(3X);
		SELF.out.Char(3X);
		SELF.out.Char((*WARN CONV CAST*)SHORT(CHR(total DIV 256)));
		SELF.out.Char((*WARN CONV CAST*)SHORT(CHR(total MOD 256)));
		SELF.out.Bytes(data, ofs, len + 1);
		SELF.out.Bytes(tag, 0, SELF.writeAEAD.tagLen);
		SELF.out.Update
	END SendRecord13;

	PROCEDURE (SELF: Connection) SendRecord (VAR data : ARRAY OF SHORTCHAR; contentType, ofs, len : AO.SIZE), NEW;
		VAR
			macInput: ARRAY 13 OF SHORTCHAR;
						additionalData: ARRAY 13 OF SHORTCHAR;
						tag: ARRAY 16 OF SHORTCHAR;
			iv: ARRAY 16 OF SHORTCHAR;
			seq, explicit: ARRAY 8 OF SHORTCHAR;
			i, length, padLen, blocksize: AO.SIZE;
			sendIV: BOOLEAN;


	BEGIN
				blocksize := 0;
		ASSERT(len <= MaxPlaintextLength);
		IF SELF.tls13 & (SELF.writeAEAD # NIL) THEN
			SELF.SendRecord13(data, contentType, ofs, len);
			RETURN
		END;
		SELF.currentWriteState.recordSeq.Inc();
		length := len;

				(*IF Trace & (SELF.currentWriteState.aeadCipher# NIL) THEN
					StdLog.String("AEAD MODE "); StdLog.Ln;
					StdLog.String("Payload len:");StdLog.Int(len);StdLog.Ln;
					StdLog.String("Payload:");AO.LogBuffer(data, ofs, len);StdLog.Ln;U.PrintHex(data, ofs, len); StdLog.Ln;
				END;*)
		IF (SELF.currentWriteState.mac # NIL) & (SELF.currentWriteState.aead = NIL) THEN
			SELF.currentWriteState.recordSeq.GetBytes(macInput, 0);
			macInput[8] := (*WARN CONV CAST*)SHORT(CHR(contentType));
			macInput[9] := SELF.version[0];
			macInput[10] := SELF.version[1];
			macInput[11] := (*WARN CONV CAST*)SHORT(CHR(len DIV 256));
			macInput[12] := (*WARN CONV CAST*)SHORT(CHR(len));
			SELF.currentWriteState.mac.Initialize(SELF.currentWriteState.macSecret, SELF.currentWriteState.mac.size);
			SELF.currentWriteState.mac.Update(macInput, 0, 13);
			SELF.currentWriteState.mac.Update(data, ofs, len);
			SELF.currentWriteState.mac.GetMac(data, ofs + len);
			INC(length, SELF.currentWriteState.mac.size)
		END;
		IF (SELF.currentWriteState.cipher # NIL) & (SELF.currentWriteState.aead = NIL) THEN
			blocksize := SELF.currentWriteState.cipher.blockSize;
			IF blocksize > 1 THEN
				sendIV := ORD(SELF.version[1]) >= 2;
				IF sendIV THEN
					Rng.Generate(iv, 0, blocksize);
					SELF.currentWriteState.cipher.Encrypt(iv, 0, blocksize)
				END;
				padLen := (blocksize - ((length + 1) MOD blocksize)) MOD blocksize;
				IF padLen > 0 THEN
					ASSERT(padLen < 255);
					FOR i := 0 TO padLen - 1 DO
						data[ofs + length + i] := SHORT(CHR(padLen MOD 100H))
					END
				END;
				data[ofs + length + padLen] := SHORT(CHR(padLen MOD 100H));
				length := length + padLen + 1
			END;
			ASSERT(length MOD blocksize = 0);
			SELF.currentWriteState.cipher.Encrypt(data, ofs, length)
		END;
				IF SELF.currentWriteState.aead # NIL THEN
					(*additional_data = seq_num + TLSCompressed.type +
			TLSCompressed.version + TLSCompressed.length;*)
					SELF.currentWriteState.recordSeq.GetBytes(additionalData, 0);
					additionalData[8] := SHORT(CHR(contentType));
		    additionalData[9] := SELF.version[0];
		    additionalData[10] := SELF.version[1];
		    additionalData[11] := SHORT(CHR(len DIV 256));
		    additionalData[12] := SHORT(CHR(len));
					SELF.currentWriteState.recordSeq.GetBytes(seq, 0);
					(* nonce строит AEAD: GCM — salt(4) || seq(8) с явной
					   частью seq в записи; ChaCha — соль(12), номер
					   записи в nonce, явной части нет. *)
					SELF.currentWriteState.aead.Seal(data, ofs, length,
						additionalData, LEN(additionalData), seq,
						data, ofs, explicit, tag);
					sendIV := TRUE
				END;

		IF sendIV THEN
						IF SELF.currentWriteState.aead # NIL THEN
							INC(length, SELF.currentWriteState.aead.explicitLen);
							INC(length, SELF.currentWriteState.aead.tagLen)
						ELSE
				INC(length, blocksize)
						END;
		END;
		SELF.out.Char(SHORT(CHR(contentType)));
		SELF.out.Char(SELF.version[0]);
		(* Пока 1.3 не согласован, legacy_record_version не бывает 0304:
		   ClientHello/ServerHello и записи 1.2 идут с версией 0303. *)
		IF ORD(SELF.version[1]) > 3 THEN
			SELF.out.Char(3X)
		ELSE
			SELF.out.Char(SELF.version[1])
		END;
		SELF.out.Char(SHORT(CHR(length DIV 256)));
		SELF.out.Char(SHORT(CHR(length)));
		IF sendIV THEN

						IF SELF.currentWriteState.aead # NIL THEN
							SELF.out.Bytes(explicit, 0, SELF.currentWriteState.aead.explicitLen);
		       	 DEC(length, SELF.currentWriteState.aead.explicitLen);
							DEC(length, SELF.currentWriteState.aead.tagLen)
						ELSE
				SELF.out.Bytes(iv, 0, blocksize);
				DEC(length, blocksize)
						END;
		END;
		SELF.out.Bytes(data, ofs, length);
				IF SELF.currentWriteState.aead # NIL THEN
					SELF.out.Bytes(tag, 0, SELF.currentWriteState.aead.tagLen);
				END;
		SELF.out.Update;
	END SendRecord;

	PROCEDURE (SELF: Connection) SendWarning (alertType : AO.SIGNED32), NEW;

	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("Warning");
			StdLog.Ln;
			StdLog.String("  alertType: ");
			StdLog.Int(alertType);
			StdLog.Ln
		END;
		SELF.outbuf[0] := (*WARN CONV CAST*)SHORT(CHR(1));
		SELF.outbuf[1] := (*WARN CONV CAST*)SHORT(CHR(alertType));
		SELF.SendRecord(SELF.outbuf, Alert, 0, 2)
	END SendWarning;

	PROCEDURE (SELF: Connection) Close* ;

	BEGIN
		IF Trace THEN
			StdLog.String("Close");
			StdLog.Ln
		END;
		ASSERT(SELF.conn # NIL);
				IF (SELF.conn.State() = TCP.Established) THEN
			IF SELF.State() = TCP.Established THEN
		 	       SELF.SendWarning(CloseNotify)
			END;
				END;
		SELF.conn.Close();
				
		IF SELF.applicationDataPipe # NIL THEN SELF.applicationDataPipe.Close() END;
		SELF.handshakeState := NotAValidHandshakeState;
				IF SELF.ownsContext & (SELF.context # NIL) THEN
					SELF.context.Dispose()
				END;
				IF SELF.session # NIL THEN
					Services.RemoveAction(SELF.session.sessionInvalidator);
				END;
		SELF.SetState(TCP.Closed)
	END Close;

	PROCEDURE (SELF: Connection) CanSend* (): BOOLEAN, NEW;
	(** Можно писать открытый текст: рукопожатие завершено либо сервер принял ранние данные и уже отправил свой Finished (ответ на
		запрос из ранних данных уходит, не дожидаясь клиентского Finished; RFC 8446, 2.3). *)
	BEGIN
		RETURN (SELF.state = TCP.Established)
			OR (SELF.tls13 & ~SELF.client & SELF.earlyAcc & ((SELF.handshakeState = AwaitEndOfEarlyData13) OR (SELF.handshakeState = AwaitClientFinished13)))
	END CanSend;

	PROCEDURE (SELF: Connection) Send* (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; propagate : BOOLEAN; VAR res : INTEGER), NEW;
		VAR
			i, size: AO.SIZE;
	BEGIN
				(*StdLog.String("TLS Client Send App Data: ");AO.LogBuffer(data, ofs, len);StdLog.Ln;*)
				ASSERT (  SELF.CanSend() OR   (SELF.state =  TCP.Closed ));
		res := Streams.Ok;
		IF SELF.CanSend() THEN
			WHILE len > 0 DO
				IF Trace THEN
					SELF.PrintDirection(TRUE);
					StdLog.String("Application Data");
					StdLog.Ln
				END;
				size := len;
				IF size > MaxPlaintextLength THEN
					size := MaxPlaintextLength
				END;
				FOR i := 0 TO size - 1 DO
					SELF.outbuf[i] := data[ofs + i]
				END;
								
				SELF.SendRecord(SELF.outbuf, ApplicationData, 0, size);
				INC(ofs, size);
				DEC(len, size)
			END;
		ELSE
			res := Streams.EOF
		END
	END Send;

	PROCEDURE (SELF: ConnectionSender) Send* (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE; propagate : BOOLEAN; VAR res : INTEGER);

	BEGIN
				SELF.conn.Send(data, ofs, len,propagate, res);;
	END Send;

	PROCEDURE (SELF: Connection) Receive* (VAR data : ARRAY OF SHORTCHAR; ofs, size, min : AO.SIZE; VAR len : AO.SIZE; VAR res : INTEGER), NEW;

	BEGIN
		SELF.applicationDataPipe.Receive(data, ofs, size, min, len, res)
	END Receive;


	PROCEDURE (SELF: ConnectionReceiver) Receive* (VAR data : ARRAY OF SHORTCHAR; ofs, size, min : AO.SIZE; VAR len : AO.SIZE; VAR res : INTEGER);

	BEGIN
		SELF.conn.Receive(data, ofs, size, min, len, res)
	END Receive;

	PROCEDURE (SELF: Connection) GenerateMasterSecret , NEW;
		VAR
			prf: PRF;
			seed: ARRAY 64 OF SHORTCHAR;
			i: AO.SIZE;


	BEGIN
		FOR i := 0 TO 31 DO
			seed[i] := SELF.hs.pendingSecurityParameters.clientRandom[i];
			seed[i + 32] := SELF.hs.pendingSecurityParameters.serverRandom[i]
		END;
				ASSERT(SELF.session.preMasterSecretLen # 0);
		NEW(prf); prf.Init(SELF.hs.pendingSecurityParameters.PRFAlgorithm);
		prf.GetBytes(SELF.session.preMasterSecret, seed, SELF.session.masterSecret, "master secret", SELF.session.preMasterSecretLen, 64, 48);
		FOR i := 0 TO 47 DO
			SELF.session.preMasterSecret[i] := SHORT(CHR(0))
		END
	END GenerateMasterSecret;

	PROCEDURE (SELF: Connection) GenerateKeys , NEW;
		VAR
			prf: PRF;
			keyBlock: ARRAY 136 OF SHORTCHAR;
			seed: ARRAY 64 OF SHORTCHAR;
			i, keyBlockLen, ofs, macSecretSize, cipherKeySize, cipherBlockSize: AO.SIZE;


	BEGIN
				
		macSecretSize := 0;
		IF SELF.hs.pendingWriteState.mac # NIL THEN
			macSecretSize := SELF.hs.pendingWriteState.mac.size
		END;
				IF SELF.hs.pendingWriteState.aead # NIL THEN
					macSecretSize := 0;
				END;
		cipherKeySize := SELF.hs.pendingSecurityParameters.cipherKeySize;
		IF SELF.hs.pendingWriteState.aead # NIL THEN
			cipherBlockSize := SELF.hs.pendingWriteState.aead.saltLen
		ELSIF SELF.hs.pendingWriteState.cipher # NIL THEN
			cipherBlockSize := SELF.hs.pendingWriteState.cipher.blockSize
		ELSE
			cipherBlockSize := 0
		END;
		keyBlockLen := 2 * macSecretSize + 2 * cipherKeySize;
		IF cipherBlockSize > 1 THEN
			INC(keyBlockLen, 2 * cipherBlockSize)
		END;
				(*StdLog.String("keyBlockLen=");StdLog.Int(keyBlockLen);StdLog.Ln;*)
		ASSERT(keyBlockLen <= 136);
		FOR i := 0 TO 31 DO
			seed[i] := SELF.hs.pendingSecurityParameters.serverRandom[i];
			seed[i + 32] := SELF.hs.pendingSecurityParameters.clientRandom[i]
		END;
		NEW(prf); prf.Init(SELF.hs.pendingSecurityParameters.PRFAlgorithm);
		prf.GetBytes(SELF.session.masterSecret, seed, keyBlock, "key expansion", 48, 64, keyBlockLen);
		(* входы экспортёра (RFC 5705): master_secret, client_random + server_random (в seed — наоборот), PRF *)
		IF SELF.exp12 = NIL THEN NEW(SELF.exp12) END;
		FOR i := 0 TO 47 DO SELF.exp12.master[i] := SELF.session.masterSecret[i] END;
		FOR i := 0 TO 31 DO
			SELF.exp12.randoms[i] := seed[32 + i]; SELF.exp12.randoms[32 + i] := seed[i]
		END;
		SELF.exp12.prf := SELF.hs.pendingSecurityParameters.PRFAlgorithm$;
				(*StdLog.String("Key block key expansion:");StdLog.Ln;U.PrintHex(keyBlock, 0, keyBlockLen); StdLog.Ln;*)
		FOR i := 0 TO macSecretSize - 1 DO
			IF SELF.client THEN
				SELF.hs.pendingWriteState.macSecret[i] := keyBlock[i];
				SELF.hs.pendingReadState.macSecret[i] := keyBlock[macSecretSize + i]
			ELSE
				SELF.hs.pendingReadState.macSecret[i] := keyBlock[i];
				SELF.hs.pendingWriteState.macSecret[i] := keyBlock[macSecretSize + i]
			END
		END;
		ofs := 2 * macSecretSize;
		FOR i := 0 TO cipherKeySize - 1 DO
			IF SELF.client THEN
				SELF.hs.pendingWriteState.cipherKey[i] := keyBlock[ofs + i];
				SELF.hs.pendingReadState.cipherKey[i] := keyBlock[ofs + cipherKeySize + i]
			ELSE
				SELF.hs.pendingReadState.cipherKey[i] := keyBlock[ofs + i];
				SELF.hs.pendingWriteState.cipherKey[i] := keyBlock[ofs + cipherKeySize + i]
			END
		END;
		IF cipherBlockSize > 1 THEN
						(*StdLog.String("Generation iv from key:"); StdLog.Int(cipherBlockSize); StdLog.Ln;*)
			ofs := 2 * macSecretSize + 2 * cipherKeySize;
			FOR i := 0 TO cipherBlockSize - 1 DO
				IF SELF.client THEN
					SELF.hs.pendingWriteState.iv[i] := keyBlock[ofs + i];
					SELF.hs.pendingReadState.iv[i] := keyBlock[ofs + cipherBlockSize + i]
				ELSE
					SELF.hs.pendingReadState.iv[i] := keyBlock[ofs + i];
					SELF.hs.pendingWriteState.iv[i] := keyBlock[ofs + cipherBlockSize + i]
				END
			END;
						(*StdLog.String("Created iv for writing:");StdLog.Ln;U.PrintHex(SELF.hs.pendingWriteState.iv, 0, cipherBlockSize); StdLog.Ln;*)
						(*StdLog.String("Created iv for reading:");StdLog.Ln;U.PrintHex(SELF.hs.pendingReadState.iv, 0, cipherBlockSize); StdLog.Ln;*)

		END
	END GenerateKeys;

	PROCEDURE (SELF: Connection) InitializeConnectionState (state : ConnectionState; sp : SecurityParameters), NEW;

	BEGIN
		IF state.cipher # NIL THEN
						(*StdLog.String('Cipher key: ');U.PrintHex(state.cipherKey, 0, sp.cipherKeySize); StdLog.Ln;*)
			state.cipher.InitKey(state.cipherKey, 8 * sp.cipherKeySize);
			IF (state.cipher.blockSize > 0) & (state.aead = NIL) THEN
				state.cipher.SetIV(state.iv, Ciphers.CBC)
			END
		END;
		IF state.aead # NIL THEN
			state.aead.Init(state.cipher, state.cipherKey, sp.cipherKeySize, state.iv)
		END

	END InitializeConnectionState;

	PROCEDURE (SELF: Connection) PrepareConnectionState (state : ConnectionState; cipherSuite : AO.SIGNED32; VAR res : INTEGER), NEW;

	BEGIN
		ASSERT(cipherSuite # 0);
		res := Ok;
		IF IsGcmSuite(cipherSuite) THEN
			(* HMAC не используется, но GenerateKeys читает его длину. *)
			NEW(state.mac); state.mac.Init("CryptoSHA256");
			state.cipher := Ciphers.NewCipher("CryptoAES");
			state.aead := NewRecordAEAD(cipherSuite)
		ELSIF IsChaChaSuite(cipherSuite) THEN
			NEW(state.mac); state.mac.Init("CryptoSHA256");
			state.cipher := NIL;
			state.aead := NewRecordAEAD(cipherSuite)
		ELSE
		CASE cipherSuite OF
			TlsRsaWithNullMd5 :
							NEW(state.mac); state.mac.Init( "CryptoMD5");
					state.cipher := NIL
		|       TlsRsaWithNullSha :
							NEW(state.mac); state.mac.Init( "CryptoSHA1");
					state.cipher := NIL
		|       TlsRsaWithRc4128Md5 :
							NEW(state.mac); state.mac.Init( "CryptoMD5");
					state.cipher := Ciphers.NewCipher("CryptoARC4")
		|       TlsRsaWithRc4128Sha :
							NEW(state.mac); state.mac.Init( "CryptoSHA1");
					state.cipher := Ciphers.NewCipher("CryptoARC4")
		|       TlsRsaWithIdeaCbcSha :
							NEW(state.mac); state.mac.Init("CryptoSHA1");
					state.cipher := Ciphers.NewCipher("CryptoIDEA")
		|       TlsRsaWithDesCbcSha :
							NEW(state.mac); state.mac.Init( "CryptoSHA1");
					state.cipher := Ciphers.NewCipher("CryptoDES")
		|       TlsRsaWith3DesEdeCbcSha :
							NEW(state.mac); state.mac.Init(  "CryptoSHA1");
					state.cipher := Ciphers.NewCipher("CryptoDES3")
		|       TlsRsaWithAes128CbcSha,TlsRsaWithAes256CbcSha :
							NEW(state.mac); state.mac.Init( "CryptoSHA1");
					state.cipher := Ciphers.NewCipher("CryptoAES")
		 		|       TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256 :
							NEW(state.mac); state.mac.Init( "CryptoSHA256");
					state.cipher := Ciphers.NewCipher("CryptoAES")
		ELSE
			res := (-1)
		END
		END
	END PrepareConnectionState;

	PROCEDURE (SELF: Connection) PrepareSecurityParameters (sp : SecurityParameters; cipherSuite : AO.SIGNED32; VAR res : INTEGER), NEW;

	BEGIN
		ASSERT(cipherSuite # 0);
		res := Ok;
		sp.cipherSuite := cipherSuite;
		CASE cipherSuite OF
			TlsRsaWithNullMd5 :	     sp.cipherKeySize := 0
		|       TlsRsaWithNullSha :	     sp.cipherKeySize := 0
		|       TlsRsaWithRc4128Md5 :	   sp.cipherKeySize := 16
		|       TlsRsaWithRc4128Sha :	   sp.cipherKeySize := 16
		|       TlsRsaWithIdeaCbcSha :	 	sp.cipherKeySize := 16
		|       TlsRsaWithDesCbcSha :	  sp.cipherKeySize := 8
		|       TlsRsaWith3DesEdeCbcSha :    sp.cipherKeySize := 24
		|       TlsRsaWithAes128CbcSha :      sp.cipherKeySize := 16
		|       TlsRsaWithAes256CbcSha :      sp.cipherKeySize := 32
				|       TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256 :  sp.cipherKeySize := 16
				|       TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
						TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256 : sp.cipherKeySize := 16
				|       TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
						TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384,
						TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
						TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256 : sp.cipherKeySize := 32
		ELSE
			res := (-1)
		END;

		IF SELF.version[1] < 3X THEN
			sp.PRFAlgorithm := "SHA1 XOR MD5"
		ELSIF (cipherSuite = TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384)
			OR (cipherSuite = TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384) THEN
			sp.PRFAlgorithm := "CryptoSHA384"
		ELSE
			sp.PRFAlgorithm := "CryptoSHA256"
		END
	END PrepareSecurityParameters;


	PROCEDURE (SELF: Connection) SendError (alertType : AO.SIGNED32), NEW;

	BEGIN

		IF SELF.state = TCP.Closed THEN
			RETURN
		END;
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("Error");
			StdLog.Ln;
			StdLog.String("  alertType: ");
			StdLog.Int(alertType);
			StdLog.Ln
		END;
		IF SELF.quic THEN
			(* QUIC: тревоги TLS нет, транспорт закроет соединение кодом 0x100 + alertType (RFC 9001, 4.8) *)
			SELF.qs.quicAlert := alertType;
			SELF.handshakeState := NotAValidHandshakeState;
			SELF.SetState(TCP.Closed);
			RETURN
		END;
		SELF.outbuf[0] := (*WARN CONV CAST*)SHORT(CHR(2));
		SELF.outbuf[1] := (*WARN CONV CAST*)SHORT(CHR(alertType));
		SELF.SendRecord(SELF.outbuf, Alert, 0, 2);
		IF SELF.session # NIL THEN
			SELF.session.Invalidate()
		END;
		SELF.Close();

	END SendError;

	PROCEDURE (SELF: Connection) ReceiveChangeCipherSpec (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;

	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("ChangeCipherSpec");
			StdLog.Ln
		END;
		IF ORD(data[ofs]) # 1 THEN
			SELF.SendError(IllegalParameter)
		ELSE
			SELF.ChangeReadState()
		END
	END ReceiveChangeCipherSpec;


	PROCEDURE (SELF: Connection) QuicEmit (VAR data : ARRAY OF SHORTCHAR; hsType : AO.SIGNED32; ofs, len : AO.SIZE), NEW;
		(* сообщение рукопожатия — в очередь своего уровня: ClientHello и ServerHello (и HRR) — Initial, NewSessionTicket — 1-RTT,
		   остальное — Handshake *)
		VAR lv, i : INTEGER; nb : POINTER TO ARRAY OF SHORTCHAR;
	BEGIN
		IF (hsType = ClientHello) OR (hsType = ServerHello) THEN lv := 0
		ELSIF hsType = NewSessionTicket THEN lv := 2
		ELSE lv := 1 END;
		IF (SELF.qs.quicBuf[lv] = NIL) OR (SELF.qs.quicLen[lv] + len > LEN(SELF.qs.quicBuf[lv]^)) THEN
			NEW(nb, 2 * (SELF.qs.quicLen[lv] + SHORT(len)) + 256);
			FOR i := 0 TO SELF.qs.quicLen[lv] - 1 DO nb[i] := SELF.qs.quicBuf[lv][i] END;
			SELF.qs.quicBuf[lv] := nb
		END;
		FOR i := 0 TO SHORT(len) - 1 DO SELF.qs.quicBuf[lv][SELF.qs.quicLen[lv] + i] := data[ofs + i] END;
		INC(SELF.qs.quicLen[lv], SHORT(len))
	END QuicEmit;

	PROCEDURE (SELF: Connection) SendHandshake (VAR data : ARRAY OF SHORTCHAR; hsType : AO.SIGNED32; ofs, len : AO.SIZE), NEW;
		VAR
			l: AO.SIZE;


	BEGIN
		ASSERT(len < 256 * 256 * 256);
		l := len;
		data[ofs] := (*WARN CONV CAST*)SHORT(CHR(hsType));
		data[ofs + 3] := (*WARN CONV CAST*)SHORT(CHR(l MOD 256));
		l := l DIV 256;
		data[ofs + 2] := (*WARN CONV CAST*)SHORT(CHR(l MOD 256));
		l := l DIV 256;
		data[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(l MOD 256));
		IF (hsType # HelloRequest) & (SELF.hs # NIL) THEN	(* после TrimHandshake хешей нет *)
			IF SELF.version[1] < 03X THEN
				IF (hsType # Finished) OR (hsType # ClientHello) THEN
					SELF.hs.hsMD5send.Update(data, ofs, len + 4);
					SELF.hs.hsSHAsend.Update(data, ofs, len + 4)
				END;
				SELF.hs.hsMD5verify.Update(data, ofs, len + 4);
				SELF.hs.hsSHAverify.Update(data, ofs, len + 4)
			ELSIF SELF.hs.hsHashSend # NIL THEN
				IF (hsType # Finished) OR (hsType # ClientHello) THEN
					SELF.hs.hsHashSend.Update(data, ofs, len + 4)
				END;
				SELF.hs.hsHashVerify.Update(data, ofs, len + 4)
			END
		END;
		IF SELF.hs # NIL THEN SELF.AppendTranscript(data, ofs, len + 4) END;
		IF SELF.quic THEN SELF.QuicEmit(data, hsType, ofs, len + 4)
		ELSE SELF.SendRecord(data, Handshake, ofs, len + 4) END
	END SendHandshake;

	PROCEDURE (SELF: Connection) SendCertificateChain (chain : X509.Certificate; VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;
		VAR
			c : X509.Certificate;
			listLen, pos, i, n : AO.SIZE;
	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("Certificate");
			StdLog.Ln
		END;
		listLen := 0;
		c := chain;
		WHILE c # NIL DO
			IF (c.raw = NIL) OR (c.rawLen <= 0) THEN
				SELF.SendError(InternalError);
				RETURN
			END;
			INC(listLen, 3 + c.rawLen);
			c := c.next
		END;
		IF ofs + 3 + listLen > LEN(data) THEN
			SELF.SendError(InternalError);
			RETURN
		END;
		data[ofs] := (*WARN CONV CAST*)SHORT(CHR(listLen DIV (256 * 256)));
		data[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(listLen DIV 256 MOD 256));
		data[ofs + 2] := (*WARN CONV CAST*)SHORT(CHR(listLen MOD 256));
		pos := ofs + 3;
		c := chain;
		WHILE c # NIL DO
			n := c.rawLen;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV (256 * 256)));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256 MOD 256));
			data[pos + 2] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			INC(pos, 3);
			FOR i := 0 TO n - 1 DO
				data[pos + i] := c.raw^[i]
			END;
			INC(pos, n);
			c := c.next
		END;
		SELF.SendHandshake(data, Certificate, ofs - 4, 3 + listLen)
	END SendCertificateChain;

	PROCEDURE (SELF: Connection) SendCertificate (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;
		VAR i : AO.SIZE;
	BEGIN
		IF SELF.client THEN
			SELF.SendCertificateChain(SELF.context.clientCertChain, data, ofs)
		ELSIF SELF.context.certChain # NIL THEN
			SELF.SendCertificateChain(SELF.context.certChain, data, ofs)
		ELSIF (SELF.context.lengthOfRsaCertificate > 0)
			& (SELF.context.lengthOfRsaCertificate <= LEN(data) - ofs) THEN
			(* Совместимость со старым LoadRsaCertificate: там уже лежит
			   готовое тело Certificate вместе с длиной списка. *)
			FOR i := 0 TO SELF.context.lengthOfRsaCertificate - 1 DO
				data[ofs + i] := SELF.context.rsaCertificate[i]
			END;
			SELF.SendHandshake(data, Certificate, ofs - 4, SELF.context.lengthOfRsaCertificate)
		ELSE
			SELF.SendCertificateChain(NIL, data, ofs)
		END
	END SendCertificate;

	PROCEDURE (SELF: Connection) SendServerKeyExchange (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE): BOOLEAN, NEW;
		VAR
			params : ARRAY 4 + MaxEcPublic OF SHORTCHAR;
			signedData : ARRAY 64 + 4 + MaxEcPublic OF SHORTCHAR;
			scheme : AO.SIGNED32;
			i, sigLen, signedLen : AO.SIZE;
	BEGIN
		params[0] := 3X;	(* named_curve *)
		params[1] := 0X;
		params[2] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.group.id));
		params[3] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.group.publicLen));
		FOR i := 0 TO SELF.hs.group.publicLen - 1 DO
			params[4 + i] := SELF.hs.group.publicKey[i]
		END;
		FOR i := 0 TO 31 DO
			signedData[i] := SELF.hs.pendingSecurityParameters.clientRandom[i];
			signedData[i + 32] := SELF.hs.pendingSecurityParameters.serverRandom[i]
		END;
		signedLen := 64 + 4 + SELF.hs.group.publicLen;
		FOR i := 0 TO 4 + SELF.hs.group.publicLen - 1 DO
			signedData[64 + i] := params[i]
		END;
		scheme := SELF.hs.serverScheme;
		IF scheme = 0 THEN
			SELF.SendError(HandshakeFailure);
			RETURN FALSE
		END;
		sigLen := 0;
		IF ~TLSSign(scheme, SELF.context.rsaPrivateKey, SELF.context.ecCurve,
				SELF.context.ecPrivate, signedData, signedLen,
				data, ofs + 4 + SELF.hs.group.publicLen + 4, sigLen) THEN
			SELF.SendError(InternalError);
			RETURN FALSE
		END;
		FOR i := 0 TO 4 + SELF.hs.group.publicLen - 1 DO
			data[ofs + i] := params[i]
		END;
		data[ofs + 4 + SELF.hs.group.publicLen] := (*WARN CONV CAST*)SHORT(CHR(scheme DIV 256));
		data[ofs + 5 + SELF.hs.group.publicLen] := (*WARN CONV CAST*)SHORT(CHR(scheme MOD 256));
		data[ofs + 6 + SELF.hs.group.publicLen] := (*WARN CONV CAST*)SHORT(CHR(sigLen DIV 256));
		data[ofs + 7 + SELF.hs.group.publicLen] := (*WARN CONV CAST*)SHORT(CHR(sigLen MOD 256));
		SELF.SendHandshake(data, ServerKeyExchange, ofs - 4, 8 + SELF.hs.group.publicLen + sigLen);
		RETURN TRUE
	END SendServerKeyExchange;

	PROCEDURE (SELF: Connection) SendCertificateRequest (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;
		VAR schemes : ARRAY 5 OF AO.SIGNED32; i, pos : AO.SIZE;
	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("CertificateRequest");
			StdLog.Ln
		END;
		(* certificate_types: rsa_sign(1), ecdsa_sign(64). *)
		data[ofs] := 2X;
		data[ofs + 1] := 1X;
		data[ofs + 2] := 40X;
		pos := ofs + 3;
		(* supported_signature_algorithms: 5 схем по 2 байта. *)
		schemes[0] := SigRsaPkcs1Sha256;
		schemes[1] := SigRsaPssRsaeSha256;
		schemes[2] := SigEcdsaP256Sha256;
		schemes[3] := SigEcdsaP384Sha384;
		schemes[4] := SigEd25519;
		data[pos] := 0X; data[pos + 1] := 0AX;
		INC(pos, 2);
		FOR i := 0 TO 4 DO
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(schemes[i] DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(schemes[i] MOD 256));
			INC(pos, 2)
		END;
		(* Нет имён CA. *)
		data[pos] := 0X; data[pos + 1] := 0X;
		INC(pos, 2);
		SELF.SendHandshake(data, CertificateRequest, ofs - 4, pos - ofs)
	END SendCertificateRequest;

	PROCEDURE (SELF: Connection) SendCertificateVerify (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE): BOOLEAN, NEW;
		VAR digest : ARRAY 64 OF SHORTCHAR; scheme : AO.SIGNED32;
			sigLen, digestLen : AO.SIZE;
	BEGIN
		IF (SELF.context.clientCertChain = NIL)
			OR ((SELF.context.clientPrivateKey = NIL) & (SELF.context.clientEcCurve = NIL)) THEN
			SELF.SendError(InternalError);
			RETURN FALSE
		END;
		scheme := SELF.ClientSignScheme();
		IF scheme = 0 THEN
			SELF.SendError(InternalError);
			RETURN FALSE
		END;
		IF ~SELF.TranscriptHash(scheme, digest, digestLen) THEN
			SELF.SendError(InternalError);
			RETURN FALSE
		END;
		IF ~TLSSignDigest(scheme, SELF.context.clientPrivateKey, SELF.context.clientEcCurve,
				SELF.context.clientEcPrivate, digest, digestLen,
				data, ofs + 4, sigLen) THEN
			SELF.SendError(InternalError);
			RETURN FALSE
		END;
		data[ofs] := (*WARN CONV CAST*)SHORT(CHR(scheme DIV 256));
		data[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(scheme MOD 256));
		data[ofs + 2] := (*WARN CONV CAST*)SHORT(CHR(sigLen DIV 256));
		data[ofs + 3] := (*WARN CONV CAST*)SHORT(CHR(sigLen MOD 256));
		SELF.SendHandshake(data, CertificateVerify, ofs - 4, 4 + sigLen);
		RETURN TRUE
	END SendCertificateVerify;

	PROCEDURE (SELF: Connection) ReceiveClientCertificate (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): BOOLEAN, NEW;
		VAR
			listLen, pos, endPos, certLen, i : AO.SIZE;
			der : POINTER TO ARRAY OF SHORTCHAR;
			chain, tail, cert : X509.Certificate;
			res, err : AO.SIGNED32;
			emptyHost : ARRAY 1 OF SHORTCHAR;
	BEGIN
		IF (len < 3) OR (ofs + 3 > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		listLen := ORD(data[ofs]) * 256 * 256 + ORD(data[ofs + 1]) * 256 + ORD(data[ofs + 2]);
		IF listLen + 3 > len THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		pos := ofs + 3;
		endPos := pos + listLen;
		chain := NIL;
		tail := NIL;
		WHILE pos < endPos DO
			IF pos + 3 > endPos THEN
				SELF.SendError(DecodeError);
				RETURN FALSE
			END;
			certLen := ORD(data[pos]) * 256 * 256 + ORD(data[pos + 1]) * 256 + ORD(data[pos + 2]);
			IF (certLen = 0) OR (pos + 3 + certLen > endPos) THEN
				SELF.SendError(DecodeError);
				RETURN FALSE
			END;
			NEW(der, certLen);
			FOR i := 0 TO certLen - 1 DO
				der^[i] := data[pos + 3 + i]
			END;
			cert := X509.ReadCert(der^, 0, certLen, res);
			IF cert = NIL THEN
				LastCertError := 100 + res;
				SELF.SendError(BadCertificate);
				RETURN FALSE
			END;
			IF chain = NIL THEN chain := cert ELSE tail.next := cert END;
			tail := cert;
			INC(pos, 3 + certLen)
		END;
		IF chain = NIL THEN
			LastCertError := 200;
			SELF.SendError(BadCertificate);
			RETURN FALSE
		END;
		emptyHost[0] := 0X;
		IF ~SELF.context.VerifyPeer(chain, chain, emptyHost, err) THEN
			LastCertError := err;
			SELF.SendError(BadCertificate);
			RETURN FALSE
		END;
		SELF.clientCert := chain;
		RETURN TRUE
	END ReceiveClientCertificate;

	PROCEDURE (SELF: Connection) ReceiveCertificateVerify (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): BOOLEAN, NEW;
		VAR digest : ARRAY 64 OF SHORTCHAR; dummy : ARRAY 1 OF SHORTCHAR;
			scheme, sigLen, digestLen : AO.SIZE; ok : BOOLEAN;
	BEGIN
		IF (len < 4) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		scheme := 256 * ORD(data[ofs]) + ORD(data[ofs + 1]);
		sigLen := 256 * ORD(data[ofs + 2]) + ORD(data[ofs + 3]);
		IF (sigLen = 0) OR (sigLen > MaxSignatureLength) OR (4 + sigLen > len) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		IF SELF.clientCert = NIL THEN
			LastCertError := 300;
			SELF.SendError(BadCertificate);
			RETURN FALSE
		END;
		IF scheme = SigEd25519 THEN
			IF SELF.hs.transcript # NIL THEN
				ok := TLSVerify(scheme, SELF.clientCert, SELF.hs.transcript^,
					SELF.hs.transcriptLen, data, ofs + 4, sigLen)
			ELSE
				ok := TLSVerify(scheme, SELF.clientCert, dummy, 0,
					data, ofs + 4, sigLen)
			END
		ELSE
			ok := SELF.TranscriptHash(scheme, digest, digestLen)
				& TLSVerifyDigest(scheme, SELF.clientCert, digest, digestLen,
					data, ofs + 4, sigLen)
		END;
		IF ~ok THEN
			SELF.SendError(DecryptError);
			RETURN FALSE
		END;
		RETURN TRUE
	END ReceiveCertificateVerify;

	(* ------------------- TLS 1.3: сертификат клиента ------------------- *)

	PROCEDURE (SELF: Connection) ReceiveClientCertificate13 (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE): BOOLEAN, NEW;
		VAR chain : X509.Certificate; err : AO.SIGNED32;
			emptyHost : ARRAY 1 OF SHORTCHAR;
			unused : ARRAY 1 OF Staple;
	BEGIN
		IF ~ParseCertificateChain13(data, ofs, len, unused, chain) THEN
			LastCertError := 200;
			SELF.SendError(BadCertificate);
			RETURN FALSE
		END;
		emptyHost[0] := 0X;
		IF ~SELF.context.VerifyPeer(chain, chain, emptyHost, err) THEN
			LastCertError := err;
			SELF.SendError(BadCertificate);
			RETURN FALSE
		END;
		SELF.clientCert := chain;
		RETURN TRUE
	END ReceiveClientCertificate13;

	PROCEDURE (SELF: Connection) ReceiveClientCertificateVerify13 (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE): BOOLEAN, NEW;
		VAR scheme, sigLen, digestLen, contentLen : AO.SIZE;
			digest : ARRAY 64 OF SHORTCHAR;
			content : ARRAY 160 OF SHORTCHAR;
			context : ARRAY 40 OF SHORTCHAR;
	BEGIN
		IF (len < 4) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		scheme := 256 * ORD(data[ofs]) + ORD(data[ofs + 1]);
		sigLen := 256 * ORD(data[ofs + 2]) + ORD(data[ofs + 3]);
		IF (sigLen = 0) OR (sigLen > MaxSignatureLength) OR (4 + sigLen > len) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		IF SELF.clientCert = NIL THEN
			LastCertError := 300;
			SELF.SendError(BadCertificate);
			RETURN FALSE
		END;
		IF ~CertificateVerifyScheme13(scheme) THEN
			SELF.SendError(IllegalParameter);
			RETURN FALSE
		END;
		IF SELF.CnsaOn() & (~Cnsa.SchemeOk(scheme) OR ~CertKeyCnsa(SELF.clientCert)) THEN
			SELF.SendError(InsufficientSecurity);
			RETURN FALSE
		END;
		SELF.TranscriptHash13(digest, digestLen);
		context := "TLS 1.3, client CertificateVerify";
		CertVerifyContent(context, 33, digest, digestLen, content, contentLen);
		IF ~TLSVerify(scheme, SELF.clientCert, content, contentLen,
				data, ofs + 4, sigLen) THEN
			SELF.SendError(DecryptError);
			RETURN FALSE
		END;
		RETURN TRUE
	END ReceiveClientCertificateVerify13;


	(* ------------------- TLS 1.3: PSK, тикеты, ранние данные ------------------- *)

	PROCEDURE (SELF: Connection) SelectPsk (IN data : ARRAY OF SHORTCHAR; xofs, xlen, sufPos, nofSuites : AO.SIZE): INTEGER, NEW;
	(* Сервер: разбор pre_shared_key ClientHello и выбор первого годного тикета. 1 — выбран (итог в hs), 0 — нет, -1 — битое
	   расширение. Тикет годен, если известен, не просрочен, его набор предложен клиентом и поддержан политикой. *)
		VAR idsLen, p, e, idl, i, k, b0, bl, bp, bi : AO.SIZE; t : INTEGER; suite : AO.SIGNED32; offered, found : BOOLEAN; c : Context;
	BEGIN
		IF xlen < 2 + 2 + 2 THEN RETURN -1 END;
		idsLen := 256 * ORD(data[xofs]) + ORD(data[xofs + 1]);
		b0 := xofs + 2 + idsLen;
		IF b0 + 2 > xofs + xlen THEN RETURN -1 END;
		bl := 256 * ORD(data[b0]) + ORD(data[b0 + 1]);
		IF b0 + 2 + bl # xofs + xlen THEN RETURN -1 END;
		c := SELF.context;
		p := xofs + 2; e := b0; i := 0; bp := b0 + 2;
		WHILE p + 2 <= e DO
			idl := 256 * ORD(data[p]) + ORD(data[p + 1]);
			IF p + 2 + idl + 4 > e THEN RETURN -1 END;
			IF bp + 1 > b0 + 2 + bl THEN RETURN -1 END;
			bi := ORD(data[bp]);
			IF bp + 1 + bi > b0 + 2 + bl THEN RETURN -1 END;
			found := FALSE; t := -1;
			IF idl = TicketIdLen THEN
				t := c.FindServerTicket(data, p + 2);
				IF t >= 0 THEN SELF.hs.tk := c.srvTickets[t]; found := TRUE END
			ELSIF c.stateless & (idl > TkOverhead) THEN
				found := c.OpenTicket(data, p + 2, idl, SELF.hs.tk)
			END;
			IF found THEN
				suite := SELF.hs.tk.suite;
				offered := FALSE;
				FOR k := 0 TO nofSuites - 1 DO
					IF 256 * ORD(data[sufPos + 2 * k]) + ORD(data[sufPos + 2 * k + 1]) = suite THEN offered := TRUE END
				END;
				IF offered & IsTLS13Suite(suite) & c.policy.IsSupported(suite)
					& (~SELF.hs.hrrSeen OR (suite = SELF.hs.pendingSecurityParameters.cipherSuite))
					& ((mutNoExpiry IN mutations) OR (NowMs() - SELF.hs.tk.issued <= SELF.hs.tk.lifetime * 1000)) THEN
					SELF.hs.pskSel := i; SELF.hs.pskTix := t;
					IF t < 0 THEN	(* отпечаток для реестра повторов — начало binder: он покрывает весь ClientHello *)
						FOR k := 0 TO 15 DO
							IF k < bi THEN SELF.hs.tk.id[k] := data[bp + 1 + k] ELSE SELF.hs.tk.id[k] := 0X END
						END
					END;
					SELF.hs.pskBindersAt := b0; SELF.hs.pskBinderPos := bp + 1; SELF.hs.pskBinderLen := bi;
					SELF.hs.pskAgeObf := U32(data, p + 2 + idl);
					RETURN 1
				END
			END;
			p := p + 2 + idl + 4; bp := bp + 1 + bi; INC(i)
		END;
		RETURN 0
	END SelectPsk;

	PROCEDURE (SELF: Connection) BinderOk (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): BOOLEAN, NEW;
	(* Сервер: binder выбранного тикета по хешу ClientHello до списка binders (RFC 8446, 4.2.11.2). Транскрипт уже
	   содержит ClientHello целиком. *)
		VAR digest, calc : ARRAY 64 OF SHORTCHAR; cl, hl : AO.SIZE; t : INTEGER;
	BEGIN
		IF mutNoBinder IN mutations THEN RETURN TRUE END;
		t := SELF.hs.pskTix; hl := SELF.HashLen13();
		IF (hl = 0) OR (SELF.hs.pskBinderLen # hl) THEN RETURN FALSE END;
		SELF.TranscriptDigestAt(SELF.hs.transcriptLen - (ofs + len - SELF.hs.pskBindersAt), digest);
		IF ~BinderOf(SELF.hash13, SELF.hs.tk.psk, SELF.hs.tk.pskLen, digest, calc, cl) THEN
			RETURN FALSE
		END;
		RETURN U.EqualBytesCT(calc, data, 0, SELF.hs.pskBinderPos, hl)
	END BinderOk;

	PROCEDURE (SELF: Connection) AcceptPsk, NEW;
	(* Сервер: тикет принят (binder сошёлся): PSK в расписание; решение о ранних данных (RFC 8446, 4.2.10, 8.1-8.3) —
	   выключено по умолчанию, только первым предъявленным тикетом, без HRR, один раз на тикет, в окне возраста, при том же
	   ALPN. *)
		VAR t, i : INTEGER; c : Context; age, d : LONGINT; ok : BOOLEAN; digest, early : ARRAY 64 OF SHORTCHAR; dl, hl : AO.SIZE;
	BEGIN
		t := SELF.hs.pskTix; c := SELF.context;
		SELF.hs.pskLen := SELF.hs.tk.pskLen;
		FOR i := 0 TO SELF.hs.pskLen - 1 DO SELF.hs.psk[i] := SELF.hs.tk.psk[i] END;
		SELF.hs.pskAccepted := TRUE; SELF.resumed := TRUE;
		IF SELF.hs.earlyOffered THEN
			ok := ((c.earlyMax > 0) OR (mutEarlyOff IN mutations)) & ~SELF.hs.hrrSeen & (SELF.hs.pskSel = 0)
				& (SELF.hs.tk.earlyOk OR (mutEarlyOff IN mutations))
				& ((t < 0) OR ~c.srvTickets[t].earlyUsed OR (mutReplay IN mutations))
				& NamesEq(SELF.hs.tk.alpn, SELF.alpnChosen);
			(* QUIC: ранние данные — только при том же контексте (параметры транспорта не уменьшены, RFC 9000, 7.4.1) *)
			i := 0; WHILE ok & (i < EctxLen) & ~(mutNoEctx IN mutations) DO ok := SELF.hs.tk.ectx[i] = SELF.EctxAt(i); INC(i) END;
			IF ok & ~(mutNoAge IN mutations) THEN
				age := (SELF.hs.pskAgeObf - SELF.hs.tk.ageAdd) MOD 4294967296;
				d := age - (NowMs() - SELF.hs.tk.issued);
				IF d < 0 THEN d := -d END;
				ok := d <= AgeWindowMs
			END;
			IF ok & (t < 0) & ~(mutNoStrike IN mutations) THEN ok := c.tkStore.Fresh(SELF.hs.tk.id) END;	(* без хранения: повтор ловит реестр отпечатков *)
			IF ok THEN
				SELF.hs.earlyAccepted := TRUE; SELF.earlyAcc := TRUE; SELF.earlySkip := 0;
				SELF.earlyLimit := c.earlyMax; IF SELF.earlyLimit = 0 THEN SELF.earlyLimit := 16384 END;
				IF (t >= 0) & ~(mutReplay IN mutations) THEN c.srvTickets[t].earlyUsed := TRUE END;
				hl := SELF.HashLen13();
				SELF.TranscriptHash13(digest, dl);
				EarlySecret(SELF.hash13, SELF.hs.psk, SELF.hs.pskLen, early);
				SELF.DeriveSecret13(early, hl, "c e traffic", 11, digest, dl, SELF.hs.earlyTraffic);
				IF SELF.qs # NIL THEN INCL(SELF.qs.quicHave, 4) END
			END
		END
	END AcceptPsk;

	PROCEDURE (SELF: Connection) SendNewSessionTicket , NEW;
	(* Сервер, после клиентского Finished: один тикет; PSK выводится из resumption_master_secret и nonce (RFC 8446, 4.6.1). *)
		VAR id, psk, nonce, ab : ARRAY 64 OF SHORTCHAR; ageAdd, maxE : LONGINT; pos, i, hl, tl : AO.SIZE; data : POINTER TO ARRAY OF SHORTCHAR;
			st : ServerTicket; c : Context; key : TicketKey; ectx : ARRAY EctxLen OF SHORTCHAR;
	BEGIN
		c := SELF.context;
		hl := SELF.HashLen13();
		Rng.Generate(id, 0, TicketIdLen);
		Rng.Generate(ab, 0, 4);
		ageAdd := U32(ab, 0);
		nonce[0] := 0X;
		IF (SELF.keys = NIL) OR ~HKDFExpandLabel(SELF.hash13, SELF.keys.resMaster, hl, "resumption", 10, nonce, 1, psk, hl) THEN RETURN END;
		data := SELF.outbuf;
		pos := 4;
		d4(data, pos, c.ticketLifetime); INC(pos, 4);
		d4(data, pos, ageAdd); INC(pos, 4);
		data[pos] := 1X; data[pos + 1] := 0X; INC(pos, 2);	(* nonce: один байт 0 *)
		IF c.stateless & c.tkStore.SealKey(key) THEN	(* состояние — в тикет, сервер ничего не хранит *)
			st.suite := SELF.Suite(); st.issued := NowMs(); st.lifetime := c.ticketLifetime;
			st.ageAdd := ageAdd; st.earlyOk := c.earlyMax > 0; st.pskLen := hl;
			FOR i := 0 TO EctxLen - 1 DO st.ectx[i] := SELF.EctxAt(i) END;
			FOR i := 0 TO hl - 1 DO st.psk[i] := psk[i] END;
			i := 0; WHILE (i < 31) & (i < LEN(SELF.alpnChosen)) & (SELF.alpnChosen[i] # 0X) DO st.alpn[i] := SELF.alpnChosen[i]; INC(i) END;
			st.alpn[i] := 0X;
			tl := SealTicket(key, st, data, pos + 2);
			FOR i := 0 TO hl - 1 DO st.psk[i] := 0X END;
			INC(c.issued)
		ELSE
			FOR i := 0 TO EctxLen - 1 DO ectx[i] := SELF.EctxAt(i) END;
			c.AddServerTicket(id, psk, hl, SELF.Suite(), ageAdd, c.earlyMax > 0, SELF.alpnChosen, ectx);
			tl := TicketIdLen;
			FOR i := 0 TO TicketIdLen - 1 DO data[pos + 2 + i] := id[i] END
		END;
		data[pos] := SHORT(CHR(tl DIV 256)); data[pos + 1] := SHORT(CHR(tl MOD 256)); INC(pos, 2 + tl);
		IF SELF.context.earlyMax > 0 THEN
			maxE := SELF.context.earlyMax; IF (maxE > 4294967295) OR SELF.quic THEN maxE := 4294967295 END;	(* QUIC: только 0xffffffff (RFC 9001, 4.6.1) *)
			data[pos] := 0X; data[pos + 1] := 8X; INC(pos, 2);
			data[pos] := 0X; data[pos + 1] := 2AX; data[pos + 2] := 0X; data[pos + 3] := 4X; INC(pos, 4);
			d4(data, pos, maxE); INC(pos, 4)
		ELSE
			data[pos] := 0X; data[pos + 1] := 0X; INC(pos, 2)
		END;
		SELF.SendHandshake(data, NewSessionTicket, 0, pos - 4)
	END SendNewSessionTicket;

	PROCEDURE (SELF: Connection) ReceiveNewSessionTicket (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE), NEW;
	(* Клиент: тикет — в кэш контекста под именем сервера; PSK = HKDF-Expand-Label(resumption_master_secret, "resumption", nonce). *)
		VAR e, p, nl, tl, xl, et, el, hl : AO.SIZE; lifetime, ageAdd, maxEarly : LONGINT; nonce, psk : ARRAY 256 OF SHORTCHAR; i : AO.SIZE; suite : AO.SIGNED32;
	BEGIN
		IF ~SELF.client THEN SELF.SendError(UnexpectedMessage); RETURN END;
		e := ofs + len;
		IF len < 4 + 4 + 1 + 2 + 2 THEN SELF.SendError(DecodeError); RETURN END;
		lifetime := U32(data, ofs);
		ageAdd := U32(data, ofs + 4);
		nl := ORD(data[ofs + 8]); p := ofs + 9;
		IF p + nl + 2 > e THEN SELF.SendError(DecodeError); RETURN END;
		FOR i := 0 TO nl - 1 DO nonce[i] := data[p + i] END;
		INC(p, nl);
		tl := 256 * ORD(data[p]) + ORD(data[p + 1]); INC(p, 2);
		IF (tl = 0) OR (p + tl + 2 > e) THEN SELF.SendError(DecodeError); RETURN END;
		xl := 256 * ORD(data[p + tl]) + ORD(data[p + tl + 1]);
		IF p + tl + 2 + xl # e THEN SELF.SendError(DecodeError); RETURN END;
		maxEarly := 0;
		i := p + tl + 2;
		WHILE i + 4 <= e DO
			et := 256 * ORD(data[i]) + ORD(data[i + 1]); el := 256 * ORD(data[i + 2]) + ORD(data[i + 3]);
			IF i + 4 + el > e THEN SELF.SendError(DecodeError); RETURN END;
			IF (et = 42) & (el = 4) THEN
				maxEarly := U32(data, i + 4)
			END;
			INC(i, 4 + el)
		END;
		IF (lifetime = 0) OR (tl > MaxTicketLen) THEN RETURN END;
		IF lifetime > MaxTicketLifetime THEN lifetime := MaxTicketLifetime END;
		hl := SELF.HashLen13();
		IF (hl = 0) OR (SELF.keys = NIL) OR ~HKDFExpandLabel(SELF.hash13, SELF.keys.resMaster, hl, "resumption", 10, nonce, nl, psk, hl) THEN RETURN END;
		suite := SELF.Suite();
		IF SELF.quic THEN SELF.context.AddClientTicket(SELF.serverName^, data, p, tl, psk, hl, suite, ageAdd, lifetime, maxEarly, SELF.qs.quicPeer)
		ELSE SELF.context.AddClientTicket(SELF.serverName^, data, p, tl, psk, hl, suite, ageAdd, lifetime, maxEarly, NIL) END
	END ReceiveNewSessionTicket;

	PROCEDURE (SELF: Connection) TakeTicket , NEW;
	(* Клиент: годный тикет для имени сервера — в hs, из кэша он изымается (тикет предъявляют один раз). *)
		VAR i : INTEGER; c : Context; k : AO.SIZE;
	BEGIN
		c := SELF.context;
		IF c.cliTickets = NIL THEN RETURN END;
		FOR i := 0 TO ClientTicketSlots - 1 DO
			IF (SELF.hs.pskLen = 0) & c.cliTickets[i].used & NamesEq(c.cliTickets[i].name, SELF.serverName^) THEN
				c.cliTickets[i].used := FALSE;
				IF ((mutClientNoExpiry IN mutations) OR (NowMs() - c.cliTickets[i].received <= c.cliTickets[i].lifetime * 1000))
					& IsTLS13Suite(c.cliTickets[i].suite) & c.policy.IsSupported(c.cliTickets[i].suite) THEN
					SELF.hs.pskLen := c.cliTickets[i].pskLen;
					FOR k := 0 TO SELF.hs.pskLen - 1 DO SELF.hs.psk[k] := c.cliTickets[i].psk[k] END;
					SELF.hs.pskSuite := c.cliTickets[i].suite;
					SELF.hs.ticket := c.cliTickets[i].ticket; SELF.hs.ticketLen := c.cliTickets[i].ticketLen;
					SELF.hs.pskAgeAdd := c.cliTickets[i].ageAdd; SELF.hs.pskReceived := c.cliTickets[i].received;
					SELF.hs.pskMaxEarly := c.cliTickets[i].maxEarly;
					IF SELF.qs # NIL THEN SELF.qs.quicRemembered := c.cliTickets[i].qp END;
					c.cliTickets[i].ticket := NIL; c.cliTickets[i].qp := NIL
				END
			END
		END
	END TakeTicket;

	PROCEDURE (SELF: Connection) SendEarlyRecords , NEW;
	(* Клиент: ранние данные записями под ранними ключами сразу за ClientHello. *)
		VAR n, k, i : AO.SIZE; wa : RecordAEAD13; ws : SeqRec;
	BEGIN
		wa := SELF.writeAEAD; ws := SELF.writeSeq;
		SELF.writeAEAD := SELF.hs.earlyAEAD; SELF.writeSeq := SELF.hs.earlySeq;
		n := 0;
		WHILE n < SELF.hs.earlyLen DO
			k := SELF.hs.earlyLen - n; IF k > 16000 THEN k := 16000 END;
			FOR i := 0 TO k - 1 DO SELF.outbuf[4 + i] := SELF.hs.earlyBuf[n + i] END;
			SELF.SendRecord13(SELF.outbuf, ApplicationData, 4, k);
			INC(n, k)
		END;
		SELF.hs.earlySeq := SELF.writeSeq; SELF.writeAEAD := wa; SELF.writeSeq := ws
	END SendEarlyRecords;

	PROCEDURE (SELF: Connection) SendEndOfEarlyData , NEW;
	(* Клиент: EndOfEarlyData под ранними ключами, затем запись переходит на ключи рукопожатия (RFC 8446, 4.5). *)
		VAR wa : RecordAEAD13; ws : SeqRec;
	BEGIN
		wa := SELF.writeAEAD; ws := SELF.writeSeq;
		SELF.writeAEAD := SELF.hs.earlyAEAD; SELF.writeSeq := SELF.hs.earlySeq;
		SELF.SendHandshake(SELF.outbuf, EndOfEarlyData, 0, 0);
		SELF.hs.earlySeq := SELF.writeSeq; SELF.writeAEAD := wa; SELF.writeSeq := ws
	END SendEndOfEarlyData;

	PROCEDURE (SELF: Connection) SetEarlyData* (IN data : ARRAY OF SHORTCHAR; len : AO.SIZE), NEW;
	(** Клиент, до рукопожатия: данные для 0-RTT. Уходят сразу за ClientHello, если есть тикет, сервер его разрешил и
		предел достаточен; иначе (и при отказе сервера) уходят обычным путём сразу после рукопожатия. Ранние данные можно
		переиграть: только то, что безопасно повторить. *)
		VAR i : AO.SIZE;
	BEGIN
		IF len <= 0 THEN SELF.hs.earlyBuf := NIL; SELF.hs.earlyLen := 0; RETURN END;
		NEW(SELF.hs.earlyBuf, len);
		FOR i := 0 TO len - 1 DO SELF.hs.earlyBuf[i] := data[i] END;
		SELF.hs.earlyLen := len
	END SetEarlyData;

	PROCEDURE (SELF: Connection) Resumed* (): BOOLEAN, NEW;
	(** Соединение возобновлено по PSK тикета: сертификатов не было. *)
	BEGIN
		RETURN SELF.resumed
	END Resumed;

	PROCEDURE (SELF: Connection) EarlyDataAccepted* (): BOOLEAN, NEW;
	(** Сервер принял ранние данные (у клиента — принял, у сервера — принял от клиента). *)
	BEGIN
		RETURN SELF.earlyAcc
	END EarlyDataAccepted;

	PROCEDURE (SELF: Connection) InEarlyData* (): BOOLEAN, NEW;
	(** Сервер: чтение идёт ранними ключами; полученное сейчас — ранние данные, их можно переиграть. *)
	BEGIN
		RETURN SELF.earlyPhase
	END InEarlyData;

	PROCEDURE (SELF: Connection) ReceiveClientHello (VAR data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): AO.SIGNED32, NEW;
		VAR
			nofSuites, i, idLen, cipherSuite, major, minor, suiteBytes, chosen: AO.SIGNED32;
			idPos, pos, endPos, compPos, extPos, extEnd, epos, extType, elen, listLen, ipos, klen, k, total, cnt: AO.SIZE;
			gid, scheme, b: AO.SIGNED32;
			pub : ARRAY MaxGroupPublic OF SHORTCHAR;
			pubLen, g : AO.SIZE;
			haveShare : BOOLEAN;
			res: INTEGER;
			found: BOOLEAN;
			modeDhe, pskSeen : BOOLEAN; pskXofs, pskXlen : AO.SIZE; pr : INTEGER;


	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("ClientHello");
			StdLog.Ln
		END;
		IF (len < 2 + 32 + 1) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		pos := ofs;
		endPos := ofs + len;
		major := ORD(data[pos]);
		minor := ORD(data[pos + 1]);
		IF Trace THEN
			StdLog.String("  version: "); StdLog.Int(major); StdLog.String("."); StdLog.Int(minor);
			StdLog.Ln
		END;
		(* Сервер говорит только TLS 1.2. *)
		IF (major # 3) OR (minor < 3) THEN
			SELF.SendError(ProtocolVersion);
			RETURN (-1)
		END;
		INC(pos, 2);
		FOR i := 0 TO 31 DO
			SELF.hs.pendingSecurityParameters.clientRandom[i] := data[pos + i]
		END;
		INC(pos, 32);
		idLen := ORD(data[pos]);
		idPos := pos + 1;
		IF (idLen > 32) OR (pos + 1 + idLen + 2 > endPos) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		IF SELF.quic & (idLen # 0) THEN
			(* RFC 9001, 8.4: режима совместимости нет, непустой legacy_session_id — ошибка *)
			SELF.SendError(IllegalParameter);
			RETURN (-1)
		END;
		(* legacy_session_id клиента — эхо в ServerHello 1.3. *)
		SELF.hs.compatSessionLen := idLen;
		FOR i := 0 TO idLen - 1 DO
			SELF.hs.compatSessionId[i] := data[idPos + i]
		END;
		SELF.hs.clientOffered13 := FALSE;
		SELF.hs.shareCount := 0;
		SELF.hs.earlyOffered := FALSE; SELF.hs.pskAccepted := FALSE; SELF.hs.earlyAccepted := FALSE;
		SELF.hs.pskLen := 0; SELF.hs.pskTix := -1;
		modeDhe := FALSE; pskSeen := FALSE; pskXofs := 0; pskXlen := 0;
		INC(pos, idLen + 1);
		suiteBytes := 256 * ORD(data[pos]) + ORD(data[pos + 1]);
		IF ODD(suiteBytes) OR (suiteBytes = 0) OR (pos + 2 + suiteBytes + 1 > endPos) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		nofSuites := suiteBytes DIV 2;
		INC(pos, 2);
		IF (idLen = SessionIdLength) & SELF.context.policy.sessionResumptionEnabled THEN
			SELF.session := SELF.context.FindSessionByID(data, idPos, idLen);
			IF SELF.session # NIL THEN
				FOR i := 0 TO nofSuites - 1 DO
					cipherSuite := 256 * ORD(data[pos + 2 * i]) + ORD(data[pos + 2 * i + 1]);
					IF cipherSuite = SELF.session.cipherSuite THEN
						SELF.hs.pendingSecurityParameters.cipherSuite := SELF.session.cipherSuite;
						RETURN GenerateHelloWithResumption
					END
				END
			END
		END;
		SELF.session := SELF.context.GetNewServerSession();
		(* Разбор расширений: supported_groups (10), signature_algorithms
		   (13), ec_point_formats (11), server_name (0), renegotiation_info
		   (0xff01). Остальные пропускаются. *)
		SELF.hs.haveSigSchemes := FALSE;
		SELF.hs.clientSigSchemes := {};
		SELF.hs.haveGroups := FALSE;
		SELF.hs.clientGroups := {};
		compPos := pos + suiteBytes;
		IF compPos + 1 > endPos THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		extPos := compPos + 1 + ORD(data[compPos]);
		IF extPos > endPos THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		IF extPos + 2 <= endPos THEN
			extEnd := extPos + 2 + 256 * ORD(data[extPos]) + ORD(data[extPos + 1]);
			IF extEnd > endPos THEN
				SELF.SendError(DecodeError);
				RETURN (-1)
			END;
			epos := extPos + 2;
			WHILE epos + 4 <= extEnd DO
				extType := 256 * ORD(data[epos]) + ORD(data[epos + 1]);
				elen := 256 * ORD(data[epos + 2]) + ORD(data[epos + 3]);
				IF epos + 4 + elen > extEnd THEN
					SELF.SendError(DecodeError);
					RETURN (-1)
				END;
				IF extType = 0 THEN
					(* server_name: список (2) || тип (1) = 0 || длина (2) || имя. *)
					IF (elen >= 5) & (data[epos + 6] = 0X) THEN
						klen := 256 * ORD(data[epos + 7]) + ORD(data[epos + 8]);
						IF (klen > 0) & (klen < 255) & (klen + 5 <= elen) THEN
							NEW(SELF.clientName, klen + 1);
							FOR k := 0 TO klen - 1 DO SELF.clientName[k] := data[epos + 9 + k] END;
							SELF.clientName[klen] := 0X
						END
					END
				ELSIF extType = 16 THEN
					SELF.PickAlpn(data, epos + 4, elen)
				ELSIF (extType = 5) & (elen >= 1) & (data[epos + 4] = 1X) THEN
					(* status_request, status_type ocsp (RFC 6066, 8): клиент ждёт OCSP-ответ в сертификате *)
					SELF.statusReq := TRUE
				ELSIF (extType = 57) & SELF.quic THEN
					SELF.TakeQuicParams(data, epos + 4, elen)
				ELSIF (extType = 13) & (elen >= 2) THEN
					(* signature_algorithms: список по 2 байта. *)
					listLen := 256 * ORD(data[epos + 4]) + ORD(data[epos + 5]);
					IF listLen + 2 <= elen THEN
						SELF.hs.haveSigSchemes := TRUE;
						ipos := epos + 6;
						WHILE ipos + 2 <= epos + 6 + listLen DO
							scheme := 256 * ORD(data[ipos]) + ORD(data[ipos + 1]);
							b := SchemeBit(scheme);
							IF b >= 0 THEN INCL(SELF.hs.clientSigSchemes, SHORT(b)) END;
							INC(ipos, 2)
						END
					END
				ELSIF (extType = 10) & (elen >= 2) THEN
					(* supported_groups: список по 2 байта. *)
					listLen := 256 * ORD(data[epos + 4]) + ORD(data[epos + 5]);
					IF listLen + 2 <= elen THEN
						SELF.hs.haveGroups := TRUE;
						ipos := epos + 6;
						WHILE ipos + 2 <= epos + 6 + listLen DO
							gid := 256 * ORD(data[ipos]) + ORD(data[ipos + 1]);
							b := GroupBit(gid);
							IF b >= 0 THEN INCL(SELF.hs.clientGroups, SHORT(b)) END;
							INC(ipos, 2)
						END
					END
				ELSIF extType = 43 THEN
					(* supported_versions: 1-байтовая длина списка. *)
					IF elen >= 1 THEN
						listLen := ORD(data[epos + 4]);
						IF listLen + 1 <= elen THEN
							ipos := epos + 5;
							WHILE ipos + 2 <= epos + 5 + listLen DO
								IF (ORD(data[ipos]) = 3) & (ORD(data[ipos + 1]) = 4) THEN
									SELF.hs.clientOffered13 := TRUE
								END;
								INC(ipos, 2)
							END
						END
					END
				ELSIF extType = 45 THEN
					(* psk_key_exchange_modes: список по байту; нужен psk_dhe_ke (1). *)
					IF elen >= 1 THEN
						FOR k := 1 TO ORD(data[epos + 4]) DO
							IF (k + 1 <= elen) & (data[epos + 4 + k] = 1X) THEN modeDhe := TRUE END
						END
					END
				ELSIF extType = 42 THEN
					SELF.hs.earlyOffered := TRUE; SELF.earlySkip := EarlySkipMax
				ELSIF extType = 41 THEN
					(* pre_shared_key — последнее расширение (RFC 8446, 4.2.11). *)
					IF epos + 4 + elen # extEnd THEN
						SELF.SendError(IllegalParameter);
						RETURN (-1)
					END;
					pskSeen := TRUE; pskXofs := epos + 4; pskXlen := elen
				ELSIF extType = 51 THEN
					(* key_share: client_shares (2) || { group, len, key }. *)
					IF elen >= 2 THEN
						listLen := 256 * ORD(data[epos + 4]) + ORD(data[epos + 5]);
						IF listLen + 2 <= elen THEN
							ipos := epos + 6;
							(* Первый проход: сколько байтов нужно долям известных групп (длина точно по группе); второй — копия. *)
							total := 0; cnt := 0; ipos := epos + 6;
							WHILE (ipos + 4 <= epos + 6 + listLen) & (cnt < MaxTLS13Shares) DO
								gid := 256 * ORD(data[ipos]) + ORD(data[ipos + 1]);
								klen := 256 * ORD(data[ipos + 2]) + ORD(data[ipos + 3]);
								IF ipos + 4 + klen > epos + 6 + listLen THEN
									SELF.SendError(DecodeError);
									RETURN (-1)
								END;
								IF SELF.ShareLenOk(gid, klen) THEN INC(total, klen); INC(cnt) END;
								INC(ipos, 4 + klen)
							END;
							SELF.hs.shareCount := 0;
							IF total > 0 THEN NEW(SELF.hs.sharePub, total) ELSE SELF.hs.sharePub := NIL END;
							total := 0; cnt := 0; ipos := epos + 6;
							WHILE (ipos + 4 <= epos + 6 + listLen) & (cnt < MaxTLS13Shares) DO
								gid := 256 * ORD(data[ipos]) + ORD(data[ipos + 1]);
								klen := 256 * ORD(data[ipos + 2]) + ORD(data[ipos + 3]);
								(* Доля чужой группы (или иной длины) — пропускаем, не отказываем: выберется доля известной. *)
								IF SELF.ShareLenOk(gid, klen) THEN
									SELF.hs.shareGroup[SELF.hs.shareCount] := gid;
									SELF.hs.shareLen[SELF.hs.shareCount] := klen;
									SELF.hs.shareOfs[SELF.hs.shareCount] := total;
									FOR k := 0 TO klen - 1 DO
										SELF.hs.sharePub[total + k] := data[ipos + 4 + k]
									END;
									INC(total, klen); INC(cnt);
									INC(SELF.hs.shareCount)
								END;
								INC(ipos, 4 + klen)
							END
						END
					END
				END;
				INC(epos, 4 + elen)
			END
		END;
		(* Виртуальный хост: контекст со своим сертификатом по имени из SNI. *)
		IF (SELF.clientName # NIL) & (SELF.clientName[0] # 0X) THEN
			FOR i := 0 TO SELF.context.sniCount - 1 DO
				IF (SELF.context.sniCtx[i] # NIL) & SameName(SELF.context.sniName[i], SELF.clientName) THEN
					SELF.context := SELF.context.sniCtx[i];
					i := SELF.context.sniCount	(* выход *)
				END
			END
		END;
		(* TLS 1.3: если клиент прислал supported_versions с 0304 и в
		   политике разрешён 1.3. *)
		IF SELF.hs.clientOffered13 & (ORD(SELF.context.policy.version[1]) >= 4) THEN
			chosen := 0;
			IF SELF.hs.hrrSeen THEN
				(* Второй ClientHello: набор и группа уже названы в HRR. *)
				chosen := SELF.hs.pendingSecurityParameters.cipherSuite;
				found := FALSE;
				FOR i := 0 TO nofSuites - 1 DO
					cipherSuite := 256 * ORD(data[pos + 2 * i]) + ORD(data[pos + 2 * i + 1]);
					IF cipherSuite = chosen THEN found := TRUE END
				END;
				IF ~found THEN
					SELF.SendError(IllegalParameter);
					RETURN (-1)
				END
			ELSE
				FOR i := 0 TO nofSuites - 1 DO
					cipherSuite := 256 * ORD(data[pos + 2 * i]) + ORD(data[pos + 2 * i + 1]);
					IF (chosen = 0) & IsTLS13Suite(cipherSuite)
						& SELF.context.policy.IsSupported(cipherSuite) THEN
						chosen := cipherSuite
					END
				END
			END;
			pr := 0;
			IF (chosen # 0) & pskSeen & modeDhe & SELF.context.ticketsOn & ~SELF.context.requireClientCert THEN
				(* возобновление по тикету: набор берётся из тикета, чтобы хеш PSK совпал с хешем расписания *)
				pr := SELF.SelectPsk(data, pskXofs, pskXlen, pos, nofSuites);
				IF pr < 0 THEN
					SELF.SendError(DecodeError);
					RETURN (-1)
				ELSIF pr = 1 THEN
					chosen := SELF.hs.tk.suite
				END
			END;
			IF chosen # 0 THEN
				SELF.hs.pendingSecurityParameters.cipherSuite := chosen;
				SELF.hs.pendingSecurityParameters.cipherKeySize := TLS13KeyLen(chosen);
				SELF.SetupHash13(chosen);
				SELF.tls13 := TRUE;
				SELF.version[0] := 3X;
				SELF.version[1] := 4X;
				haveShare := FALSE;
				g := 0;
				IF SELF.hs.hrrSeen THEN
					g := SELF.hs.targetGroup;
					haveShare := SELF.FindShare(g, pub, pubLen)
				ELSE
					IF SELF.CnsaOn() THEN
						IF SELF.FindShare(GroupSecp384r1MLKEM1024, pub, pubLen) THEN
							g := GroupSecp384r1MLKEM1024; haveShare := TRUE
						ELSIF SELF.FindShare(GroupMLKEM1024, pub, pubLen) THEN
							g := GroupMLKEM1024; haveShare := TRUE
						ELSIF SELF.hs.haveGroups & (4 IN SELF.hs.clientGroups) THEN
							g := GroupSecp384r1MLKEM1024
						ELSIF SELF.hs.haveGroups & (5 IN SELF.hs.clientGroups) THEN
							g := GroupMLKEM1024
						END
					ELSIF SELF.PqOn() & SELF.FindShare(GroupSecp384r1MLKEM1024, pub, pubLen) THEN
						g := GroupSecp384r1MLKEM1024; haveShare := TRUE
					ELSIF SELF.PqOn() & SELF.FindShare(GroupX25519MLKEM768, pub, pubLen) THEN
						g := GroupX25519MLKEM768; haveShare := TRUE
					ELSIF SELF.PqOn() & SELF.FindShare(GroupMLKEM1024, pub, pubLen) THEN
						g := GroupMLKEM1024; haveShare := TRUE
					ELSIF SELF.FindShare(GroupX25519, pub, pubLen) THEN
						g := GroupX25519; haveShare := TRUE
					ELSIF SELF.FindShare(GroupSecp256r1, pub, pubLen) THEN
						g := GroupSecp256r1; haveShare := TRUE
					ELSIF SELF.FindShare(GroupSecp384r1, pub, pubLen) THEN
						g := GroupSecp384r1; haveShare := TRUE
					ELSIF SELF.PqOn() & SELF.hs.haveGroups & (4 IN SELF.hs.clientGroups) THEN
						g := GroupSecp384r1MLKEM1024
					ELSIF SELF.PqOn() & SELF.hs.haveGroups & (3 IN SELF.hs.clientGroups) THEN
						g := GroupX25519MLKEM768
					ELSIF SELF.hs.haveGroups & (0 IN SELF.hs.clientGroups) THEN
						g := GroupX25519
					ELSIF SELF.hs.haveGroups & (1 IN SELF.hs.clientGroups) THEN
						g := GroupSecp256r1
					ELSIF SELF.hs.haveGroups & (2 IN SELF.hs.clientGroups) THEN
						g := GroupSecp384r1
					END
				END;
				IF (g = 0) OR (SELF.hs.hrrSeen & ~haveShare) THEN
					SELF.SendError(HandshakeFailure);
					RETURN (-1)
				END;
				SELF.hs.targetGroup := g;
				SELF.hs.group := NewGroup(g);
				IF SELF.hs.group = NIL THEN
					SELF.SendError(HandshakeFailure);
					RETURN (-1)
				END;
				SELF.hs.group.Generate;
				IF ~haveShare THEN
					(* Нет подходящего key_share: HelloRetryRequest. *)
					SELF.hs.hrrSeen := TRUE;
					RETURN GenerateHelloRetryRequest
				END;
				IF ~SELF.hs.group.Shared(pub, pubLen, SELF.hs.sharedSecret, SELF.hs.sharedLen) THEN
					SELF.SendError(IllegalParameter);
					RETURN (-1)
				END;
				IF pr = 1 THEN
					IF ~SELF.BinderOk(data, ofs, len) THEN
						SELF.SendError(DecryptError);
						RETURN (-1)
					END;
					SELF.AcceptPsk
				END;
				RETURN GenerateServerHello13
			END
		END;
		found := FALSE;
		chosen := 0;
		FOR i := 0 TO nofSuites - 1 DO
			cipherSuite := 256 * ORD(data[pos + 2 * i]) + ORD(data[pos + 2 * i + 1]);
			IF ~found & ~IsTLS13Suite(cipherSuite)
				& SELF.context.policy.IsSupported(cipherSuite)
				& SuiteCompatible(SELF.context, cipherSuite) THEN
				chosen := cipherSuite;
				found := TRUE
			END
		END;
		IF ~found THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		cipherSuite := chosen;
		SELF.hs.serverScheme := ServerScheme(SELF);
		SELF.hs.negotiatedSigScheme := SELF.hs.serverScheme;
		gid := ServerGroup(SELF);
		IF (SELF.hs.serverScheme = 0) OR (gid = 0) THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		SELF.hs.group := NewGroup(gid);
		IF SELF.hs.group = NIL THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		SELF.hs.group.Generate;
		IF Trace THEN
			StdLog.String("cipherSuite:");AO.LogHex(cipherSuite, -4);StdLog.Ln
		END;
		SELF.session.cipherSuite := cipherSuite;
		SELF.PrepareSecurityParameters(SELF.hs.pendingSecurityParameters, cipherSuite, res);
		IF res < 0 THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		SELF.PrepareConnectionState(SELF.hs.pendingWriteState, cipherSuite, res);
		IF res < 0 THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		SELF.PrepareConnectionState(SELF.hs.pendingReadState, cipherSuite, res);
		IF res < 0 THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		SELF.tls13 := FALSE;
		SELF.version[0] := 3X;
		SELF.version[1] := 3X;
		RETURN GenerateServerHello
	END ReceiveClientHello;




	PROCEDURE (SELF: Connection) Create32RandomBytes (VAR data : ARRAY OF SHORTCHAR), NEW;
		VAR
			i, timestamp, d, h, m: AO.SIGNED32;
			unixEpoch, now: Dates.DateTime;


	BEGIN
		ASSERT(LEN(data) > 31);
		Rng.Generate(data, 0, 32);
				
		unixEpoch.year := 1970;
		unixEpoch.month := 1;
		unixEpoch.day := 1;
				unixEpoch.hour := 0;
				unixEpoch.minute := 0;
				unixEpoch.second := 0;
		ASSERT(Dates.ValidDateTime(unixEpoch));
				now := Dates.Now();
		Dates.TimeDifference(now, unixEpoch, d, h, m, timestamp);

		INC(timestamp, m * 60);
		INC(timestamp, h * 3600);
		INC(timestamp, d * 86400);

		FOR i := 3 TO 0 BY (-1) DO
			data[i] := (*WARN CONV CAST*)SHORT(CHR(timestamp));
			timestamp := timestamp DIV 256
		END
	END Create32RandomBytes;

	PROCEDURE (SELF: Connection) SendServerHello (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;
		VAR
			i, pos, lp: AO.SIZE;


	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("ServerHello");
			StdLog.Ln
		END;
		ASSERT(ofs > 3);
		pos := ofs;
		data[pos] := SELF.version[0];
		data[pos + 1] := SELF.version[1];
		INC(pos, 2);
		SELF.Create32RandomBytes(SELF.hs.pendingSecurityParameters.serverRandom);
		(* Сигнал понижения RFC 8446, 4.1.3: сервер, умеющий 1.3,
		   но согласовавший 1.2, обязан пометить random. *)
		IF ~SELF.tls13 & (ORD(SELF.context.policy.version[1]) >= 4) THEN
			SELF.hs.pendingSecurityParameters.serverRandom[24] := 44X;	(* D *)
			SELF.hs.pendingSecurityParameters.serverRandom[25] := 4FX;	(* O *)
			SELF.hs.pendingSecurityParameters.serverRandom[26] := 57X;	(* W *)
			SELF.hs.pendingSecurityParameters.serverRandom[27] := 4EX;	(* N *)
			SELF.hs.pendingSecurityParameters.serverRandom[28] := 47X;	(* G *)
			SELF.hs.pendingSecurityParameters.serverRandom[29] := 52X;	(* R *)
			SELF.hs.pendingSecurityParameters.serverRandom[30] := 44X;	(* D *)
			IF ORD(SELF.version[1]) = 3 THEN
				SELF.hs.pendingSecurityParameters.serverRandom[31] := 01X
			ELSE
				SELF.hs.pendingSecurityParameters.serverRandom[31] := 00X
			END
		END;
		FOR i := 0 TO 31 DO
			data[pos + i] := SELF.hs.pendingSecurityParameters.serverRandom[i]
		END;
		INC(pos, 32);
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.session.idLength));
		INC(pos);
		FOR i := 0 TO SELF.session.idLength - 1 DO
			data[pos + i] := SELF.session.id[i]
		END;
		INC(pos, SELF.session.idLength);
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pendingSecurityParameters.cipherSuite DIV 256));
		data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pendingSecurityParameters.cipherSuite MOD 256));
		INC(pos, 2);
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(0));
		INC(pos);
		(* Расширения: renegotiation_info (RFC 5746) с пустой связкой.
		   Без него OpenSSL 3 отвергает рукопожатие как небезопасное. *)
		lp := pos;
		data[pos + 2] := 0FFX;
		data[pos + 3] := 01X;	(* тип renegotiation_info *)
		data[pos + 4] := 0X;
		data[pos + 5] := 1X;	(* длина данных *)
		data[pos + 6] := 0X;	(* пустая renegotiated_connection *)
		INC(pos, 7);
		IF SELF.alpnChosen[0] # 0X THEN PutAlpn(data, pos, SELF.alpnChosen) END;
		data[lp] := (*WARN CONV CAST*)SHORT(CHR((pos - lp - 2) DIV 256));	(* длина списка расширений *)
		data[lp + 1] := (*WARN CONV CAST*)SHORT(CHR((pos - lp - 2) MOD 256));
		SELF.SendHandshake(data, ServerHello, ofs - 4, pos - ofs)
	END SendServerHello;

	(* ServerHello TLS 1.3: legacy_version 0303, echo legacy_session_id,
	   supported_versions и key_share. *)
	PROCEDURE (SELF: Connection) SendServerHello13 (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;
		VAR pos, i, pubLen, extLen : AO.SIZE;
	BEGIN
		ASSERT(ofs > 3);
		pos := ofs;
		data[pos] := 3X; data[pos + 1] := 3X;
		INC(pos, 2);
		SELF.Create32RandomBytes(SELF.hs.pendingSecurityParameters.serverRandom);
		FOR i := 0 TO 31 DO
			data[pos + i] := SELF.hs.pendingSecurityParameters.serverRandom[i]
		END;
		INC(pos, 32);
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.compatSessionLen));
		INC(pos);
		FOR i := 0 TO SELF.hs.compatSessionLen - 1 DO
			data[pos + i] := SELF.hs.compatSessionId[i]
		END;
		INC(pos, SELF.hs.compatSessionLen);
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pendingSecurityParameters.cipherSuite DIV 256));
		data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pendingSecurityParameters.cipherSuite MOD 256));
		INC(pos, 2);
		data[pos] := 0X;
		INC(pos);
		pubLen := SELF.hs.group.publicLen;
		extLen := 6 + (4 + 4 + pubLen);
		IF SELF.hs.pskAccepted THEN INC(extLen, 6) END;
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(extLen DIV 256));
		data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(extLen MOD 256));
		INC(pos, 2);
		(* supported_versions = 0304. *)
		data[pos] := 0X; data[pos + 1] := 2BX;
		data[pos + 2] := 0X; data[pos + 3] := 2X;
		data[pos + 4] := 3X; data[pos + 5] := 4X;
		INC(pos, 6);
		(* key_share = group || key. *)
		data[pos] := 0X; data[pos + 1] := 33X;
		data[pos + 2] := (*WARN CONV CAST*)SHORT(CHR((4 + pubLen) DIV 256));
		data[pos + 3] := (*WARN CONV CAST*)SHORT(CHR((4 + pubLen) MOD 256));
		data[pos + 4] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.group.id DIV 256));
		data[pos + 5] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.group.id MOD 256));
		data[pos + 6] := (*WARN CONV CAST*)SHORT(CHR(pubLen DIV 256));
		data[pos + 7] := (*WARN CONV CAST*)SHORT(CHR(pubLen MOD 256));
		INC(pos, 8);
		FOR i := 0 TO pubLen - 1 DO
			data[pos + i] := SELF.hs.group.publicKey[i]
		END;
		INC(pos, pubLen);
		IF SELF.hs.pskAccepted THEN
			(* pre_shared_key: выбранный идентификатор *)
			data[pos] := 0X; data[pos + 1] := 29X; data[pos + 2] := 0X; data[pos + 3] := 2X;
			data[pos + 4] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pskSel DIV 256));
			data[pos + 5] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pskSel MOD 256));
			INC(pos, 6)
		END;
		SELF.SendHandshake(data, ServerHello, ofs - 4, pos - ofs)
	END SendServerHello13;

	(* HelloRetryRequest: ServerHello со случайным значением HRR и
	   key_share, называющим только выбранную группу. *)
	PROCEDURE (SELF: Connection) SendHelloRetryRequest (VAR data : ARRAY OF SHORTCHAR;
			ofs : AO.SIZE), NEW;
		VAR pos, i : AO.SIZE;
	BEGIN
		ASSERT(ofs > 3);
		pos := ofs;
		data[pos] := 3X; data[pos + 1] := 3X;
		INC(pos, 2);
		data[pos] := 0CFX; data[pos + 1] := 21X; data[pos + 2] := 0ADX; data[pos + 3] := 74X;
		data[pos + 4] := 0E5X; data[pos + 5] := 9AX; data[pos + 6] := 61X; data[pos + 7] := 11X;
		data[pos + 8] := 0BEX; data[pos + 9] := 1DX; data[pos + 10] := 8CX; data[pos + 11] := 02X;
		data[pos + 12] := 1EX; data[pos + 13] := 65X; data[pos + 14] := 0B8X; data[pos + 15] := 91X;
		data[pos + 16] := 0C2X; data[pos + 17] := 0A2X; data[pos + 18] := 11X; data[pos + 19] := 16X;
		data[pos + 20] := 7AX; data[pos + 21] := 0BBX; data[pos + 22] := 8CX; data[pos + 23] := 5EX;
		data[pos + 24] := 07X; data[pos + 25] := 9EX; data[pos + 26] := 09X; data[pos + 27] := 0E2X;
		data[pos + 28] := 0C8X; data[pos + 29] := 0A8X; data[pos + 30] := 33X; data[pos + 31] := 9CX;
		FOR i := 0 TO 31 DO
			SELF.hs.pendingSecurityParameters.serverRandom[i] := data[pos + i]
		END;
		INC(pos, 32);
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.compatSessionLen));
		INC(pos);
		FOR i := 0 TO SELF.hs.compatSessionLen - 1 DO
			data[pos + i] := SELF.hs.compatSessionId[i]
		END;
		INC(pos, SELF.hs.compatSessionLen);
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pendingSecurityParameters.cipherSuite DIV 256));
		data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.pendingSecurityParameters.cipherSuite MOD 256));
		INC(pos, 2);
		data[pos] := 0X;
		INC(pos);
		(* extensions: supported_versions(0304), key_share(group). *)
		data[pos] := 0X; data[pos + 1] := 0AX;
		INC(pos, 2);
		data[pos] := 0X; data[pos + 1] := 2BX;
		data[pos + 2] := 0X; data[pos + 3] := 2X;
		data[pos + 4] := 3X; data[pos + 5] := 4X;
		INC(pos, 6);
		data[pos] := 0X; data[pos + 1] := 33X;
		data[pos + 2] := 0X; data[pos + 3] := 2X;
		data[pos + 4] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.targetGroup DIV 256));
		data[pos + 5] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.targetGroup MOD 256));
		INC(pos, 6);
		SELF.SendHandshake(data, ServerHello, ofs - 4, pos - ofs)
	END SendHelloRetryRequest;

	PROCEDURE (SELF: Connection) SendEncryptedExtensions (VAR data : ARRAY OF SHORTCHAR;
			ofs : AO.SIZE), NEW;
		VAR pos : AO.SIZE;
	BEGIN
		pos := ofs + 2;
		IF SELF.alpnChosen[0] # 0X THEN PutAlpn(data, pos, SELF.alpnChosen) END;
		IF SELF.hs.earlyAccepted THEN
			(* early_data: принято (RFC 8446, 4.2.10) *)
			data[pos] := 0X; data[pos + 1] := 2AX; data[pos + 2] := 0X; data[pos + 3] := 0X;
			INC(pos, 4)
		END;
		SELF.PutQuicParams(data, pos);
		data[ofs] := (*WARN CONV CAST*)SHORT(CHR((pos - ofs - 2) DIV 256));
		data[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR((pos - ofs - 2) MOD 256));
		SELF.SendHandshake(data, EncryptedExtensions, ofs - 4, pos - ofs)
	END SendEncryptedExtensions;

	PROCEDURE (SELF: Connection) SendCertificateRequest13 (VAR data : ARRAY OF SHORTCHAR;
			ofs : AO.SIZE), NEW;
		VAR pos : AO.SIZE;
	BEGIN
		pos := ofs;
		data[pos] := 0X;	(* certificate_request_context *)
		INC(pos);
		(* extensions: signature_algorithms (13). *)
		data[pos] := 0X; data[pos + 1] := 20X;
		INC(pos, 2);
		data[pos] := 0X; data[pos + 1] := 0DX;
		data[pos + 2] := 0X; data[pos + 3] := 1CX;
		data[pos + 4] := 0X; data[pos + 5] := 1AX;
		INC(pos, 6);
		(* P-256, P-384, PSS-256, PSS-384, Ed25519, PKCS#1-256. *)
		data[pos] := 04X; data[pos + 1] := 03X; INC(pos, 2);
		data[pos] := 05X; data[pos + 1] := 03X; INC(pos, 2);
		data[pos] := 08X; data[pos + 1] := 04X; INC(pos, 2);
		data[pos] := 08X; data[pos + 1] := 05X; INC(pos, 2);
		data[pos] := 08X; data[pos + 1] := 07X; INC(pos, 2);
		data[pos] := 04X; data[pos + 1] := 01X; INC(pos, 2);
		data[pos] := 09X; data[pos + 1] := 04X; INC(pos, 2);
		data[pos] := 09X; data[pos + 1] := 05X; INC(pos, 2);
		data[pos] := 09X; data[pos + 1] := 06X; INC(pos, 2);
		(* SLH-DSA-SHA2-128s, SHAKE-128s, SHA2-192s, SHAKE-192s *)
		data[pos] := 09X; data[pos + 1] := 11X; INC(pos, 2);
		data[pos] := 09X; data[pos + 1] := 17X; INC(pos, 2);
		data[pos] := 09X; data[pos + 1] := 13X; INC(pos, 2);
		data[pos] := 09X; data[pos + 1] := 19X; INC(pos, 2);
		SELF.SendHandshake(data, CertificateRequest, ofs - 4, pos - ofs)
	END SendCertificateRequest13;

	PROCEDURE (SELF: Connection) SendServerHelloDone (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;

	BEGIN
		ASSERT(ofs > 3);
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("ServerHelloDone");
			StdLog.Ln
		END;
		SELF.SendHandshake(data, ServerHelloDone, ofs - 4, 0)
	END SendServerHelloDone;

	PROCEDURE (SELF: Connection) ReceiveClientKeyExchange (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): BOOLEAN, NEW;
		VAR
			remotePubKey: ARRAY MaxEcPublic OF SHORTCHAR;
			tmp: ARRAY 512 OF SHORTCHAR;
			rnd: ARRAY 48 OF SHORTCHAR;
			i, plen: AO.SIZE;
			ok: BOOLEAN;


	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("ClientKeyExchange");
			StdLog.Ln
		END;
		IF (len < 1) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		IF IsEcdheSuite(SELF.hs.pendingSecurityParameters.cipherSuite) THEN
			IF (len # 1 + SELF.hs.group.publicLen) OR (ORD(data[ofs]) # SELF.hs.group.publicLen) THEN
				SELF.SendError(DecodeError);
				RETURN FALSE
			END;
			FOR i := 0 TO SELF.hs.group.publicLen - 1 DO
				remotePubKey[i] := data[ofs + 1 + i]
			END;
			ok := SELF.hs.group.Shared(remotePubKey, SELF.hs.group.publicLen,
				SELF.hs.sharedSecret, SELF.hs.sharedLen);
			IF ~ok THEN
				SELF.SendError(IllegalParameter);
				RETURN FALSE
			END;
			SELF.session.preMasterSecretLen := SELF.hs.sharedLen;
			SELF.session.SetPreMasterSecret(SELF.hs.sharedSecret, 0, SELF.hs.sharedLen)
		ELSE
			(* RSA key transport: только при явно заданном наборе. *)
			IF (SELF.context.rsaPrivateKey = NIL) OR (len < 3) THEN
				SELF.SendError(IllegalParameter);
				RETURN FALSE
			END;
			IF ~U.RandomBytesOk(rnd, 0, 48) THEN
				SELF.SendError(InternalError);
				RETURN FALSE
			END;
			plen := 0;
			PKCS1.Decrypt(data, ofs + 2, len - 2, SELF.context.rsaPrivateKey, 2, tmp, 0, plen);
			IF plen = 48 THEN
				SELF.session.SetPreMasterSecret(tmp, 0, 48)
			ELSE
				(* Ошибка дополнения не должна менять ход рукопожатия
				   заметно для атакующего (Bleichenbacher). *)
				SELF.session.SetPreMasterSecret(rnd, 0, 48)
			END
		END;
		SELF.GenerateMasterSecret();
		SELF.GenerateKeys();
		SELF.InitializeConnectionState(SELF.hs.pendingWriteState, SELF.hs.pendingSecurityParameters);
		SELF.InitializeConnectionState(SELF.hs.pendingReadState, SELF.hs.pendingSecurityParameters);
		RETURN TRUE
	END ReceiveClientKeyExchange;

	PROCEDURE (SELF: Connection) ReceiveFinished (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): BOOLEAN, NEW;
		VAR
			seed: ARRAY 64 OF SHORTCHAR;
			verifyData: ARRAY 64 OF SHORTCHAR;
			prf: PRF;
			i, seedSize: AO.SIZE;


	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("Finished");
			StdLog.Ln
		END;
		IF SELF.tls13 THEN
			IF len # SELF.HashLen13() THEN
				SELF.SendError(DecodeError);
				RETURN FALSE
			END;
			IF SELF.client THEN
				IF ~TLS13FinishedFromHash(SELF.hash13, SELF.hs.serverHsSecret, SELF.HashLen13(),
						SELF.hs.finishedDigest, len, verifyData, seedSize) THEN
					SELF.SendError(InternalError);
					RETURN FALSE
				END
			ELSE
				IF ~TLS13FinishedFromHash(SELF.hash13, SELF.hs.clientHsSecret, SELF.HashLen13(),
						SELF.hs.finishedDigest, len, verifyData, seedSize) THEN
					SELF.SendError(InternalError);
					RETURN FALSE
				END
			END;
			IF ~U.EqualBytesCT(verifyData, data, 0, ofs, len) THEN
				SELF.SendError(DecryptError);
				RETURN FALSE
			END;
			RETURN TRUE
		END;
		IF len # 12 THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		IF SELF.version[1] < 03X THEN
			SELF.hs.hsMD5verify.GetHash(seed, 0);
			SELF.hs.hsSHAverify.GetHash(seed, 16);
			seedSize := 36
		ELSE
			seedSize := SELF.PrfDigestLen();
			FOR i := 0 TO seedSize - 1 DO
				seed[i] := SELF.hs.finishedDigest[i]
			END
		END;
		NEW(prf); prf.Init(SELF.hs.pendingSecurityParameters.PRFAlgorithm);
		IF SELF.client THEN
			prf.GetBytes(SELF.session.masterSecret, seed, verifyData, "server finished", 48, seedSize, 12)
		ELSE
			prf.GetBytes(SELF.session.masterSecret, seed, verifyData, "client finished", 48, seedSize, 12)
		END;
		(* Сравнение постоянного времени: verify_data — секрет. *)
		IF ~U.EqualBytesCT(verifyData, data, 0, ofs, 12) THEN
			SELF.SendError(DecryptError);
			RETURN FALSE
		END;
		RETURN TRUE
	END ReceiveFinished;
	PROCEDURE (SELF: Connection) SendChangeCipherSpec , NEW;

	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("ChangeCipherSpec");
			StdLog.Ln
		END;
		SELF.outbuf[0] := (*WARN CONV CAST*)SHORT(CHR(1));
		SELF.SendRecord(SELF.outbuf, ChangeCipherSpec, 0, 1);
		SELF.ChangeWriteState()
	END SendChangeCipherSpec;

	PROCEDURE (SELF: Connection) SendFinished (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE), NEW;
		VAR
			seed: ARRAY 64 OF SHORTCHAR;
			verifyData: ARRAY 64 OF SHORTCHAR;
			i, seedSize: AO.SIZE;
			prf: PRF;


	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("Finished");
			StdLog.Ln
		END;
		ASSERT(ofs > 3);
		IF SELF.tls13 THEN
			IF SELF.client THEN
				IF ~TLS13Finished(SELF.hash13, SELF.hs.clientHsSecret, SELF.HashLen13(),
						SELF.hs.transcript^, SELF.hs.transcriptLen, verifyData, seedSize) THEN
					SELF.SendError(InternalError);
					RETURN
				END
			ELSE
				IF ~TLS13Finished(SELF.hash13, SELF.hs.serverHsSecret, SELF.HashLen13(),
						SELF.hs.transcript^, SELF.hs.transcriptLen, verifyData, seedSize) THEN
					SELF.SendError(InternalError);
					RETURN
				END
			END;
			FOR i := 0 TO seedSize - 1 DO
				data[ofs + i] := verifyData[i]
			END;
			SELF.SendHandshake(data, Finished, ofs - 4, seedSize);
			RETURN
		END;
		IF SELF.version[1] < 03X THEN
			SELF.hs.hsMD5send.GetHash(seed, 0);
			SELF.hs.hsSHAsend.GetHash(seed, 16);
			seedSize := 36
		ELSE
			seedSize := SELF.PrfDigestLen();
			SELF.TranscriptDigest(seed)
		END;
		NEW(prf); prf.Init(SELF.hs.pendingSecurityParameters.PRFAlgorithm);
		IF SELF.client THEN
			prf.GetBytes(SELF.session.masterSecret, seed, verifyData, "client finished", 48, seedSize, 12)
		ELSE
			prf.GetBytes(SELF.session.masterSecret, seed, verifyData, "server finished", 48, seedSize, 12)
		END;
		FOR i := 0 TO 11 DO
			data[ofs + i] := verifyData[i]
		END;
		SELF.SendHandshake(data, Finished, ofs - 4, 12)
	END SendFinished;

	PROCEDURE IsHrrRandom (IN r : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR a : ARRAY 32 OF SHORTCHAR; i : AO.SIZE;
	BEGIN
		(* SHA-256("HelloRetryRequest") *)
		a[0] := 0CFX; a[1] := 21X; a[2] := 0ADX; a[3] := 74X;
		a[4] := 0E5X; a[5] := 9AX; a[6] := 61X; a[7] := 11X;
		a[8] := 0BEX; a[9] := 1DX; a[10] := 8CX; a[11] := 02X;
		a[12] := 1EX; a[13] := 65X; a[14] := 0B8X; a[15] := 91X;
		a[16] := 0C2X; a[17] := 0A2X; a[18] := 11X; a[19] := 16X;
		a[20] := 7AX; a[21] := 0BBX; a[22] := 8CX; a[23] := 5EX;
		a[24] := 07X; a[25] := 9EX; a[26] := 09X; a[27] := 0E2X;
		a[28] := 0C8X; a[29] := 0A8X; a[30] := 33X; a[31] := 9CX;
		FOR i := 0 TO 31 DO
			IF r[i] # a[i] THEN RETURN FALSE END
		END;
		RETURN TRUE
	END IsHrrRandom;

	(* Сигнал понижения RFC 8446, 4.1.3: клиент обязан отвергнуть
	   ServerHello, в random которого стоит DOWNGRD\x01 (1.2) или
	   DOWNGRD\x00 (1.1 и ниже): так выглядит ответ сервера,
	   умеющего 1.3, которого вынудили говорить 1.2. *)
	PROCEDURE HasDowngradeSentinel (IN r : ARRAY OF SHORTCHAR): BOOLEAN;
		VAR i : AO.SIZE;
	BEGIN
		IF r[24] # 44X THEN RETURN FALSE END;	(* D *)
		IF r[25] # 4FX THEN RETURN FALSE END;	(* O *)
		IF r[26] # 57X THEN RETURN FALSE END;	(* W *)
		IF r[27] # 4EX THEN RETURN FALSE END;	(* N *)
		IF r[28] # 47X THEN RETURN FALSE END;	(* G *)
		IF r[29] # 52X THEN RETURN FALSE END;	(* R *)
		IF r[30] # 44X THEN RETURN FALSE END;	(* D *)
		RETURN (r[31] = 01X) OR (r[31] = 00X)
	END HasDowngradeSentinel;

	PROCEDURE (SELF: Connection) ReceiveServerHello (VAR data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): AO.SIGNED32, NEW;
		VAR
			major, minor, i, idLen, cipherSuite: AO.SIGNED32;
			idPos, pos, endPos, epos, extEnd, extType, elen: AO.SIZE;
			svSeen, sv13, ksSeen, hrr, pskSeen: BOOLEAN;
			ksGroup, ksLen, ksPos, pskSel: AO.SIZE;
			hn1, hn2: ARRAY 32 OF SHORTCHAR;
			res: INTEGER;
			empty: ARRAY 1 OF SHORTCHAR;

	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("ServerHello");
			StdLog.Ln
		END;
		IF (len < 2 + 32 + 1 + 2 + 1) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		pos := ofs;
		endPos := ofs + len;
		major := ORD(data[pos]);
		minor := ORD(data[pos + 1]);
		IF (major # 3) OR (minor # 3) THEN
			SELF.SendError(ProtocolVersion);
			RETURN (-1)
		END;
		INC(pos, 2);
		FOR i := 0 TO 31 DO
			SELF.hs.pendingSecurityParameters.serverRandom[i] := data[pos + i]
		END;
		INC(pos, 32);
		idLen := ORD(data[pos]);
		idPos := pos + 1;
		IF (idLen > 32) OR (pos + 1 + idLen + 3 > endPos) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		INC(pos, idLen + 1);
		cipherSuite := 256 * ORD(data[pos]) + ORD(data[pos + 1]);
		IF ~SELF.context.policy.IsSupported(cipherSuite) THEN
			(* Сервер не вправе выбрать набор, которого мы не предлагали. *)
			SELF.SendError(IllegalParameter);
			RETURN (-1)
		END;
		IF ORD(data[pos + 2]) # 0 THEN
			SELF.SendError(IllegalParameter);
			RETURN (-1)
		END;
		(* Разбор расширений: supported_versions (43), key_share (51). *)
		svSeen := FALSE; sv13 := FALSE; pskSeen := FALSE; pskSel := 0;
		ksSeen := FALSE; ksGroup := 0; ksLen := 0; ksPos := 0;
		epos := pos + 3;
		IF epos + 2 <= endPos THEN
			extEnd := epos + 2 + 256 * ORD(data[epos]) + ORD(data[epos + 1]);
			IF extEnd > endPos THEN
				SELF.SendError(DecodeError);
				RETURN (-1)
			END;
			INC(epos, 2);
			WHILE epos + 4 <= extEnd DO
				extType := 256 * ORD(data[epos]) + ORD(data[epos + 1]);
				elen := 256 * ORD(data[epos + 2]) + ORD(data[epos + 3]);
				IF epos + 4 + elen > extEnd THEN
					SELF.SendError(DecodeError);
					RETURN (-1)
				END;
				IF extType = 16 THEN
					IF ~SELF.TakeAlpn(data, epos + 4, elen) THEN
						SELF.SendError(DecodeError);
						RETURN (-1)
					END
				ELSIF (extType = 41) & (elen = 2) THEN
					pskSeen := TRUE; pskSel := 256 * ORD(data[epos + 4]) + ORD(data[epos + 5])
				ELSIF (extType = 43) & (elen = 2) THEN
					svSeen := TRUE;
					IF (ORD(data[epos + 4]) = 3) & (ORD(data[epos + 5]) = 4) THEN
						sv13 := TRUE
					END
				ELSIF extType = 51 THEN
					(* В ServerHello — group || key; в HRR — только group. *)
					IF elen = 2 THEN
						ksSeen := TRUE;
						ksGroup := 256 * ORD(data[epos + 4]) + ORD(data[epos + 5]);
						ksLen := 0
					ELSIF elen >= 4 THEN
						ksGroup := 256 * ORD(data[epos + 4]) + ORD(data[epos + 5]);
						ksLen := 256 * ORD(data[epos + 6]) + ORD(data[epos + 7]);
						ksPos := epos + 8;
						ksSeen := 4 + ksLen = elen
					ELSE
						ksSeen := FALSE
					END
				END;
				INC(epos, 4 + elen)
			END
		END;
		IF SELF.CnsaOn() & ~sv13 THEN
			(* режим CNSA: только TLS 1.3 *)
			SELF.SendError(InsufficientSecurity);
			RETURN (-1)
		END;
		hrr := IsHrrRandom(SELF.hs.pendingSecurityParameters.serverRandom);
		IF hrr THEN
			(* HelloRetryRequest: выбрать группу и повторить ClientHello. *)
			IF SELF.hs.hrrSeen THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			IF ~sv13 THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			IF ~ksSeen OR (ksLen # 0) THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			IF SELF.CnsaOn() THEN
				IF (ksGroup # GroupSecp384r1MLKEM1024) & (ksGroup # GroupMLKEM1024) THEN
					SELF.SendError(IllegalParameter);
					RETURN (-1)
				END
			ELSIF (ksGroup # GroupX25519) & (ksGroup # GroupSecp256r1)
				& (ksGroup # GroupSecp384r1) & ~((ksGroup = GroupX25519MLKEM768) & SELF.PqOn())
				& ~(((ksGroup = GroupSecp384r1MLKEM1024) OR (ksGroup = GroupMLKEM1024)) & SELF.PqOn()) THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			SELF.hs.hrrSeen := TRUE;
			SELF.hs.targetGroup := ksGroup;
			RETURN GenerateClientHello13Retry
		END;
		IF sv13 THEN
			(* TLS 1.3. *)
			IF SELF.hs.compatSessionLen > 0 THEN
				IF (idLen # SELF.hs.compatSessionLen) THEN
					SELF.SendError(IllegalParameter);
					RETURN (-1)
				END;
				FOR i := 0 TO idLen - 1 DO
					IF data[idPos + i] # SELF.hs.compatSessionId[i] THEN
						SELF.SendError(IllegalParameter);
						RETURN (-1)
					END
				END
			END;
			IF ~IsTLS13Suite(cipherSuite) OR (SELF.CnsaOn() & ~SELF.context.policy.IsSupported(cipherSuite)) THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			IF ~ksSeen OR (ksLen = 0) THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			(* Без HRR сервер обязан взять группу из нашего key_share (из первой или из второй доли). *)
			IF (SELF.hs.group2 # NIL) & (ksGroup = SELF.hs.group2.id) & (SELF.hs.group # NIL) & (ksGroup # SELF.hs.group.id) THEN
				SELF.hs.group := SELF.hs.group2
			END;
			SELF.hs.group2 := NIL;
			IF (SELF.hs.group = NIL) OR (ksGroup # SELF.hs.group.id) THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			IF ksPos + ksLen > endPos THEN
				SELF.SendError(DecodeError);
				RETURN (-1)
			END;
			NEW(SELF.hs.sharePub, ksLen);
			FOR i := 0 TO ksLen - 1 DO
				SELF.hs.sharePub[i] := data[ksPos + i]
			END;
			IF ~SELF.hs.group.Shared(SELF.hs.sharePub^, ksLen, SELF.hs.sharedSecret, SELF.hs.sharedLen) THEN
				SELF.SendError(IllegalParameter);
				RETURN (-1)
			END;
			SELF.tls13 := TRUE;
			SELF.version[0] := 3X;
			SELF.version[1] := 4X;
			SELF.hs.pendingSecurityParameters.cipherSuite := cipherSuite;
			SELF.hs.pendingSecurityParameters.cipherKeySize := TLS13KeyLen(cipherSuite);
			SELF.SetupHash13(cipherSuite);
			IF pskSeen THEN
				(* сервер принял тикет: выбран первый (и единственный) идентификатор, хеш набора — хеш PSK *)
				TLS13HashName(cipherSuite, hn1); TLS13HashName(SELF.hs.pskSuite, hn2);
				IF (SELF.hs.pskLen = 0) OR (pskSel # 0) OR (hn1 # hn2) THEN
					SELF.SendError(IllegalParameter);
					RETURN (-1)
				END;
				SELF.hs.pskAccepted := TRUE; SELF.resumed := TRUE
			ELSE
				SELF.hs.pskLen := 0
			END;
			SELF.DeriveHandshakeSecrets13();
			IF (SELF.readAEAD = NIL) OR (SELF.writeAEAD = NIL) THEN
				SELF.SendError(InternalError);
				RETURN (-1)
			END;
			RETURN AwaitEncryptedExtensions13
		END;
		(* TLS 1.2 или ниже: если предлагали 1.3, метка DOWNGRD в random
		   означает, что сервер умеет 1.3, но его понизили. *)
		IF SELF.hs.clientOffered13
			& HasDowngradeSentinel(SELF.hs.pendingSecurityParameters.serverRandom) THEN
			SELF.SendError(IllegalParameter);
			RETURN (-1)
		END;
		SELF.tls13 := FALSE;
		SELF.version[0] := 3X;
		SELF.version[1] := 3X;
		empty[0] := 0X;
		SELF.session := NIL;
		IF (idLen >= 2) & (idLen <= 32) THEN
			SELF.session := SELF.context.FindSessionByID(data, idPos, idLen)
		END;
		IF SELF.session = NIL THEN
			NEW(SELF.session); SELF.session.Init(FALSE, empty, 0, 0, SELF.context.policy.sessionLifetime)
		END;
		SELF.session.cipherSuite := cipherSuite;
		SELF.PrepareSecurityParameters(SELF.hs.pendingSecurityParameters, cipherSuite, res);
		IF res < 0 THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		SELF.PrepareConnectionState(SELF.hs.pendingWriteState, cipherSuite, res);
		IF res < 0 THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		SELF.PrepareConnectionState(SELF.hs.pendingReadState, cipherSuite, res);
		IF res < 0 THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		RETURN AwaitCertificate
	END ReceiveServerHello;

	PROCEDURE (SELF: Connection) SendClientHello (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIGNED32), NEW;
		VAR
			pos, i, sniLen, extLenPos, extStart, extLen: AO.SIZE;
			n, id, pubLen, bodyLen, ng, shift, totalBody, e, nsig: AO.SIGNED32; g : Group;
			pskOn : BOOLEAN; hn : ARRAY 32 OF SHORTCHAR; hl, bindersAt, dl : AO.SIZE;
			digest, binder, early : ARRAY 64 OF SHORTCHAR; ob : LONGINT;
	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("ClientHello");
			StdLog.Ln
		END;
		ASSERT(ofs > 3);
		pos := ofs;
		(* legacy_version: для TLS 1.3 всегда 0303. *)
		data[pos] := 3X;
		data[pos + 1] := 3X;
		INC(pos, 2);
		IF ~SELF.hs.clientRandomSet THEN
			SELF.Create32RandomBytes(SELF.hs.pendingSecurityParameters.clientRandom);
			SELF.hs.clientRandomSet := TRUE
		END;
		FOR i := 0 TO 31 DO
			data[pos + i] := SELF.hs.pendingSecurityParameters.clientRandom[i]
		END;
		INC(pos, 32);
		SELF.hs.clientOffered13 := ORD(SELF.context.policy.version[1]) >= 4;
		IF SELF.hs.clientOffered13 THEN
			(* legacy_session_id для совместимости с middlebox;
			   при повторном ClientHello после HRR он тот же. *)
			IF (SELF.hs.compatSessionLen = 0) & ~SELF.quic THEN
				Rng.Generate(SELF.hs.compatSessionId, 0, 32);
				SELF.hs.compatSessionLen := 32
			END;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.compatSessionLen));
			INC(pos);
			FOR i := 0 TO SELF.hs.compatSessionLen - 1 DO
				data[pos + i] := SELF.hs.compatSessionId[i]
			END;
			INC(pos, SELF.hs.compatSessionLen)
		ELSIF SELF.session # NIL THEN
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.session.idLength));
			INC(pos);
			FOR i := 0 TO SELF.session.idLength - 1 DO
				data[pos + i] := SELF.session.id[i]
			END;
			INC(pos, SELF.session.idLength)
		ELSE
			data[pos] := 0X;
			INC(pos)
		END;
		n := 2 * SELF.context.policy.nofCipherSuites;
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256));
		data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
		INC(pos, 2);
		FOR i := 0 TO SELF.context.policy.nofCipherSuites - 1 DO
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(SELF.context.policy.cipherSuites[i] DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(SELF.context.policy.cipherSuites[i] MOD 256));
			INC(pos, 2)
		END;
		(* Только null-сжатие. *)
		data[pos] := 1X;
		INC(pos);
		data[pos] := 0X;
		INC(pos);
		extLenPos := pos;
		INC(pos, 2);
		extStart := pos;
		(* SNI: нужно для выбора виртуального хоста. *)
		sniLen := 0;
		WHILE (sniLen < 255) & (sniLen < LEN(SELF.serverName^) - 1) & (SELF.serverName[sniLen] # 0X) DO INC(sniLen) END;
		IF sniLen > 0 THEN
			data[pos] := 0X; data[pos + 1] := 0X; INC(pos, 2);
			n := 5 + sniLen;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			INC(pos, 2);
			n := 3 + sniLen;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			INC(pos, 2);
			data[pos] := 0X; INC(pos);
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(sniLen DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(sniLen MOD 256));
			INC(pos, 2);
			FOR i := 0 TO sniLen - 1 DO
				data[pos + i] := SELF.serverName[i]
			END;
			INC(pos, sniLen)
		END;
		IF SELF.context.alpn[0] # 0X THEN PutAlpn(data, pos, SELF.context.alpn) END;
		IF SELF.context.ocspMode > 0 THEN
			(* status_request: status_type ocsp, пустые responder_id_list и request_extensions *)
			data[pos] := 0X; data[pos + 1] := 5X; data[pos + 2] := 0X; data[pos + 3] := 5X;
			data[pos + 4] := 1X; data[pos + 5] := 0X; data[pos + 6] := 0X; data[pos + 7] := 0X; data[pos + 8] := 0X;
			INC(pos, 9)
		END;
		SELF.PutQuicParams(data, pos);
		(* supported_groups: гибрид X25519MLKEM768 (если не выключен), x25519, secp256r1, secp384r1. *)
		IF SELF.CnsaOn() THEN ng := 2; shift := 0
		ELSIF SELF.PqOn() & SELF.hs.clientOffered13 THEN ng := 4; shift := 1 ELSE ng := 3; shift := 0 END;
		data[pos] := 0X; data[pos + 1] := 0AX; INC(pos, 2);
		n := 2 + 2 * ng;
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256)); data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256)); INC(pos, 2);
		n := 2 * ng;
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256)); data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256)); INC(pos, 2);
		FOR i := 0 TO ng - 1 DO
			e := i - shift;
			IF SELF.CnsaOn() THEN
				IF i = 0 THEN id := GroupSecp384r1MLKEM1024 ELSE id := GroupMLKEM1024 END
			ELSIF e < 0 THEN id := GroupX25519MLKEM768
			ELSIF e = 0 THEN id := GroupX25519
			ELSIF e = 1 THEN id := GroupSecp256r1
			ELSE id := GroupSecp384r1
			END;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(id DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(id MOD 256));
			INC(pos, 2)
		END;
		(* ec_point_formats: только uncompressed. *)
		data[pos] := 0X; data[pos + 1] := 0BX; INC(pos, 2);
		data[pos] := 0X; data[pos + 1] := 2X; INC(pos, 2);
		data[pos] := 1X; INC(pos);
		data[pos] := 0X; INC(pos);
		(* signature_algorithms: ECDSA P-256/P-384, RSA-PSS 256/384,
		   RSA PKCS#1 SHA-256, Ed25519 (только проверка). *)
		IF SELF.CnsaOn() THEN nsig := 3 ELSE nsig := 13 END;
		data[pos] := 0X; data[pos + 1] := 0DX; INC(pos, 2);
		n := 2 + 2 * nsig;
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256)); data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256)); INC(pos, 2);
		n := 2 * nsig;
		data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256)); data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256)); INC(pos, 2);
		FOR i := 0 TO nsig - 1 DO
			IF SELF.CnsaOn() THEN
				IF i = 0 THEN n := SigEcdsaP384Sha384 ELSIF i = 1 THEN n := SigRsaPssRsaeSha384 ELSE n := SigMlDsa87 END
			ELSE
			CASE i OF
				0 : n := SigEcdsaP256Sha256
			| 1 : n := SigEcdsaP384Sha384
			| 2 : n := SigRsaPssRsaeSha256
			| 3 : n := SigRsaPssRsaeSha384
			| 4 : n := SigRsaPkcs1Sha256
			| 5 : n := SigEd25519
			| 6 : n := SigMlDsa44
			| 7 : n := SigMlDsa65
			| 8 : n := SigMlDsa87
			| 9 : n := SigSlhDsaFirst	(* SLH-DSA-SHA2-128s *)
			| 10 : n := SigSlhDsaFirst + 6	(* SLH-DSA-SHAKE-128s *)
			| 11 : n := SigSlhDsaFirst + 2	(* SLH-DSA-SHA2-192s *)
			ELSE n := SigSlhDsaFirst + 8	(* SLH-DSA-SHAKE-192s *)
			END
			END;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			INC(pos, 2)
		END;
		IF SELF.hs.clientOffered13 THEN
			(* supported_versions: 1.3, затем 1.2 (в режиме CNSA — только 1.3). *)
			data[pos] := 0X; data[pos + 1] := 2BX; INC(pos, 2);
			IF SELF.CnsaOn() THEN
				data[pos] := 0X; data[pos + 1] := 3X; INC(pos, 2);
				data[pos] := 2X; INC(pos);
				data[pos] := 3X; data[pos + 1] := 4X; INC(pos, 2)
			ELSE
				data[pos] := 0X; data[pos + 1] := 5X; INC(pos, 2);
				data[pos] := 4X; INC(pos);
				data[pos] := 3X; data[pos + 1] := 4X; INC(pos, 2);
				data[pos] := 3X; data[pos + 1] := 3X; INC(pos, 2)
			END;
			(* key_share: гибрид и x25519 (две доли, как у браузеров; X25519 отдельно — на случай сервера без гибрида),
			   либо одна группа из HelloRetryRequest. *)
			SELF.hs.group2 := NIL;
			IF SELF.hs.hrrSeen THEN
				SELF.hs.group := NewGroupFor(SELF.hs.targetGroup, TRUE);
				IF SELF.hs.group # NIL THEN SELF.hs.group.Generate END
			ELSIF SELF.CnsaOn() THEN
				SELF.hs.group := NewGroupFor(GroupSecp384r1MLKEM1024, TRUE);
				IF SELF.hs.group # NIL THEN SELF.hs.group.Generate END
			ELSIF SELF.PqOn() THEN
				SELF.hs.group := NewGroupFor(GroupX25519MLKEM768, TRUE);
				IF SELF.hs.group # NIL THEN SELF.hs.group.Generate END;
				SELF.hs.group2 := NewGroupFor(GroupX25519, TRUE);
				IF SELF.hs.group2 # NIL THEN SELF.hs.group2.Generate END
			ELSIF (SELF.hs.group = NIL) OR (SELF.hs.group.id # GroupX25519) THEN
				SELF.hs.group := NewGroupFor(GroupX25519, TRUE);
				IF SELF.hs.group # NIL THEN SELF.hs.group.Generate END
			END;
			IF (SELF.hs.group = NIL) OR (SELF.hs.group.publicLen = 0)
				OR (SELF.PqOn() & ~SELF.CnsaOn() & ~SELF.hs.hrrSeen & ((SELF.hs.group2 = NIL) OR (SELF.hs.group2.publicLen = 0))) THEN
				SELF.SendError(InternalError);
				RETURN
			END;
			totalBody := 4 + SELF.hs.group.publicLen;
			IF SELF.hs.group2 # NIL THEN INC(totalBody, 4 + SELF.hs.group2.publicLen) END;
			bodyLen := 2 + totalBody;
			data[pos] := 0X; data[pos + 1] := 33X; INC(pos, 2);
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(bodyLen DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(bodyLen MOD 256));
			INC(pos, 2);
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(totalBody DIV 256));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(totalBody MOD 256));
			INC(pos, 2);
			g := SELF.hs.group;
			WHILE g # NIL DO
				id := g.id; pubLen := g.publicLen;
				data[pos] := (*WARN CONV CAST*)SHORT(CHR(id DIV 256));
				data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(id MOD 256));
				INC(pos, 2);
				data[pos] := (*WARN CONV CAST*)SHORT(CHR(pubLen DIV 256));
				data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(pubLen MOD 256));
				INC(pos, 2);
				FOR i := 0 TO pubLen - 1 DO
					data[pos + i] := g.publicKey[i]
				END;
				INC(pos, pubLen);
				IF g = SELF.hs.group THEN g := SELF.hs.group2 ELSE g := NIL END
			END
		ELSE
			(* renegotiation_info (RFC 5746), пустая связка. *)
			data[pos] := 0FFX; data[pos + 1] := 01X; INC(pos, 2);
			data[pos] := 0X; data[pos + 1] := 1X; INC(pos, 2);
			data[pos] := 0X; INC(pos)
		END;
		(* Возобновление по тикету (RFC 8446, 4.2.9, 4.2.10, 4.2.11): psk_key_exchange_modes (psk_dhe_ke) и последним — pre_shared_key.
		   После HelloRetryRequest тикет не предъявляется. *)
		pskOn := FALSE; hl := 0;
		IF SELF.hs.clientOffered13 THEN
			IF SELF.hs.hrrSeen THEN SELF.hs.pskLen := 0; SELF.hs.earlyOffered := FALSE
			ELSE SELF.TakeTicket END;
			IF SELF.hs.pskLen > 0 THEN
				TLS13HashName(SELF.hs.pskSuite, hn); hl := HashSize(hn);
				pskOn := hl > 0
			END
		END;
		IF pskOn THEN
			SELF.hs.earlyOffered := (SELF.hs.earlyBuf # NIL) & (SELF.hs.earlyLen > 0) & ((SELF.hs.pskMaxEarly >= SELF.hs.earlyLen) OR (mutClientEarlyForce IN mutations))
				OR SELF.quic & SELF.context.quicEarly & (SELF.hs.pskMaxEarly = 4294967295) & (SELF.qs.quicRemembered # NIL);
			IF SELF.hs.earlyOffered THEN
				data[pos] := 0X; data[pos + 1] := 2AX; data[pos + 2] := 0X; data[pos + 3] := 0X; INC(pos, 4)
			END;
			data[pos] := 0X; data[pos + 1] := 2DX; data[pos + 2] := 0X; data[pos + 3] := 2X;
			data[pos + 4] := 1X; data[pos + 5] := 1X; INC(pos, 6);
			n := 2 + (2 + SELF.hs.ticketLen + 4) + 2 + (1 + hl);
			data[pos] := 0X; data[pos + 1] := 29X;
			data[pos + 2] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256)); data[pos + 3] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			INC(pos, 4);
			n := 2 + SELF.hs.ticketLen + 4;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256)); data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			data[pos + 2] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.ticketLen DIV 256));
			data[pos + 3] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.ticketLen MOD 256));
			INC(pos, 4);
			FOR i := 0 TO SELF.hs.ticketLen - 1 DO data[pos + i] := SELF.hs.ticket[i] END;
			IF (mutClientBadTicket IN mutations) & (SELF.hs.ticketLen > 17) THEN
				data[pos + SELF.hs.ticketLen - 17] := SHORT(CHR((ORD(data[pos + SELF.hs.ticketLen - 17]) + 1) MOD 256))
			END;
			INC(pos, SELF.hs.ticketLen);
			ob := (NowMs() - SELF.hs.pskReceived + SELF.hs.pskAgeAdd) MOD 4294967296;
			d4(data, pos, ob); INC(pos, 4);
			n := 1 + hl;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256)); data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			data[pos + 2] := (*WARN CONV CAST*)SHORT(CHR(hl));
			INC(pos, 3);
			FOR i := 0 TO hl - 1 DO data[pos + i] := 0X END;	(* место binder, заполняется ниже *)
			INC(pos, hl)
		END;
		extLen := pos - extStart;
		data[extLenPos] := (*WARN CONV CAST*)SHORT(CHR(extLen DIV 256));
		data[extLenPos + 1] := (*WARN CONV CAST*)SHORT(CHR(extLen MOD 256));
		IF pskOn THEN
			(* binder считается по ClientHello вместе с заголовком, без списка binders; перед этим сообщением в транскрипте
			   ничего нет (без HRR) *)
			ASSERT(ofs = 4);
			data[0] := 1X;
			data[1] := (*WARN CONV CAST*)SHORT(CHR((pos - ofs) DIV 65536));
			data[2] := (*WARN CONV CAST*)SHORT(CHR(((pos - ofs) DIV 256) MOD 256));
			data[3] := (*WARN CONV CAST*)SHORT(CHR((pos - ofs) MOD 256));
			bindersAt := pos - hl - 3;
			IF ~TranscriptHashWith(hn, data, bindersAt, digest, dl) OR ~BinderOf(hn, SELF.hs.psk, SELF.hs.pskLen, digest, binder, dl) THEN
				SELF.SendError(InternalError);
				RETURN
			END;
			FOR i := 0 TO hl - 1 DO data[pos - hl + i] := binder[i] END;
			IF mutClientBadBinder IN mutations THEN data[pos - 1] := SHORT(CHR((ORD(data[pos - 1]) + 1) MOD 256)) END
		END;
		SELF.SendHandshake(data, ClientHello, ofs - 4, pos - ofs);
		IF pskOn & SELF.hs.earlyOffered THEN
			(* ранние данные: ключи от PSK и хеша ClientHello, записи уходят сразу *)
			SELF.SetupHash13(SELF.hs.pskSuite);
			SELF.hs.pendingSecurityParameters.cipherSuite := SELF.hs.pskSuite;
			EarlySecret(SELF.hash13, SELF.hs.psk, SELF.hs.pskLen, early);
			SELF.TranscriptHash13(digest, dl);
			SELF.DeriveSecret13(early, hl, "c e traffic", 11, digest, dl, SELF.hs.earlyTraffic);
			SELF.InitAEAD13(SELF.hs.earlyAEAD, SELF.hs.earlyTraffic, hl, TLS13KeyLen(SELF.hs.pskSuite));
			IF SELF.hs.earlyAEAD = NIL THEN
				SELF.SendError(InternalError);
				RETURN
			END;
			SELF.hs.earlySeq.Init;
			IF SELF.quic THEN INCL(SELF.qs.quicHave, 4) ELSE SELF.SendEarlyRecords END
		END
	END SendClientHello;

	PROCEDURE (SELF: Connection) CheckStaple (staple : Staple; chain : X509.Certificate): BOOLEAN, NEW;
	(** Проверка OCSP-ответа к сертификату сервера (клиент; RFC 6960, RFC 8446, 4.4.2.1). Режим 0 — ничего не проверять;
		1 — отсутствие ответа допустимо; 2 — нужен. Ответ: разобран, о нашем сертификате, подписан издателем или его
		ответчиком, в сроке, good. Иначе — тревога bad_certificate_status_response, для отозванного — certificate_revoked. *)
		VAR o : X509.Ocsp; res, err : AO.SIGNED32; issuer : X509.Certificate;
	BEGIN
		IF SELF.context.ocspMode = 0 THEN RETURN TRUE END;
		IF staple = NIL THEN
			IF (SELF.context.ocspMode = 2) OR (chain # NIL) & chain.mustStaple & ~(mutNoMustStaple IN mutations) THEN
				LastCertError := 300;
				SELF.SendError(BadCertificate);
				RETURN FALSE
			END;
			RETURN TRUE
		END;
		o := X509.ReadOcsp(staple^, 0, LEN(staple^), res);
		IF o = NIL THEN
			LastCertError := 300 + res;
			SELF.SendError(BadCertificateStatusResponse);
			RETURN FALSE
		END;
		issuer := X509.IssuerOf(chain, chain, SELF.context.trustedRoots);
		IF issuer = NIL THEN
			LastCertError := 320;
			SELF.SendError(BadCertificateStatusResponse);
			RETURN FALSE
		END;
		err := X509.CheckOcsp(o, chain, issuer, SELF.context.verifyFlags);
		IF err # X509.Ok THEN
			LastCertError := 340 + err;
			IF err = X509.ErrRevoked THEN SELF.SendError(CertificateRevoked)
			ELSE SELF.SendError(BadCertificateStatusResponse) END;
			RETURN FALSE
		END;
		SELF.stapleOk := TRUE;
		RETURN TRUE
	END CheckStaple;

	PROCEDURE (SELF: Connection) AiaCheck (chain : X509.Certificate): BOOLEAN, NEW;
	(** Клиент, SetOcspAia: без проверенного степлинга спросить ответчика из AIA листа chain (ADR 0169). FALSE — отказ
		отправлен. Выключено — одно сравнение, без выделений. *)
		VAR issuer : X509.Certificate; err, ms : INTEGER;
	BEGIN
		ms := SELF.context.ocspAiaMs;
		IF ms <= 0 THEN
			IF ~(mutAiaAlways IN mutations) THEN RETURN TRUE END;
			ms := 1000
		END;
		IF SELF.aiaDone OR SELF.stapleOk OR (chain = NIL) THEN RETURN TRUE END;
		SELF.aiaDone := TRUE;
		issuer := NIL;
		IF (ocspAia # NIL) & (chain.ocspUrl # NIL) THEN issuer := X509.IssuerOf(chain, chain, SELF.context.trustedRoots) END;
		IF issuer = NIL THEN err := -1 ELSE err := ocspAia(chain, issuer, ms); LastOcspAia := err END;
		IF ((err = X509.ErrRevoked) OR (err = X509.ErrBadSignature) OR (err = X509.ErrNonce)) & ~(mutAiaIgnore IN mutations) THEN
			LastCertError := 380 + err;
			IF err = X509.ErrRevoked THEN SELF.SendError(CertificateRevoked)
			ELSE SELF.SendError(BadCertificateStatusResponse) END;
			RETURN FALSE
		END;
		IF (err # X509.Ok) & (mutAiaHard IN mutations) THEN
			LastCertError := 380;
			SELF.SendError(BadCertificate);
			RETURN FALSE
		END;
		RETURN TRUE
	END AiaCheck;

	PROCEDURE (SELF: Connection) CheckCaStaples (IN staples : ARRAY OF Staple; chain : X509.Certificate): BOOLEAN, NEW;
	(** Клиент TLS 1.3: OCSP-ответы центров цепочки (staples[k] — о k-м сертификате, RFC 8446, 4.4.2.1; ADR 0192). Только
		при ocspMode > 0 (status_request послан). Пришедший ответ обязан пройти проверку (издатель — следующий сертификат
		цепочки или доверенный корень, подпись, срок, good); отсутствие ответа центра не ошибка. FALSE — отказ отправлен:
		certificate_revoked или bad_certificate_status_response, LastCertError 520 (издатель не найден) или 540 + код. *)
		VAR c, issuer : X509.Certificate; k : INTEGER; o : X509.Ocsp; res, err : AO.SIGNED32;
	BEGIN
		LastCaStaples := 0;
		IF (SELF.context.ocspMode = 0) OR (chain = NIL) OR (mutNoCaStaple IN mutations) THEN RETURN TRUE END;
		c := chain.next; k := 1;
		WHILE (c # NIL) & (k < LEN(staples)) DO
			IF staples[k] # NIL THEN
				o := X509.ReadOcsp(staples[k]^, 0, LEN(staples[k]^), res);
				IF o = NIL THEN
					LastCertError := 540 + res; SELF.SendError(BadCertificateStatusResponse); RETURN FALSE
				END;
				issuer := X509.IssuerOf(c, chain, SELF.context.trustedRoots);
				IF issuer = NIL THEN
					LastCertError := 520; SELF.SendError(BadCertificateStatusResponse); RETURN FALSE
				END;
				err := X509.CheckOcsp(o, c, issuer, SELF.context.verifyFlags);
				IF err # X509.Ok THEN
					LastCertError := 540 + err;
					IF err = X509.ErrRevoked THEN SELF.SendError(CertificateRevoked)
					ELSE SELF.SendError(BadCertificateStatusResponse) END;
					RETURN FALSE
				END;
				INC(LastCaStaples)
			END;
			c := c.next; INC(k)
		END;
		RETURN TRUE
	END CheckCaStaples;

	PROCEDURE (SELF: Connection) ReceiveCertificateStatus (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): BOOLEAN, NEW;
	(* TLS 1.2: CertificateStatus (RFC 6066, 8) после Certificate; в TLS 1.3 OCSP-ответ едет в записи сертификата. *)
		VAR staple : Staple; sl, i : AO.SIZE;
	BEGIN
		IF SELF.context.ocspMode = 0 THEN
			SELF.SendError(UnexpectedMessage);
			RETURN FALSE
		END;
		IF (len < 4) OR (ofs + len > LEN(data)) OR (data[ofs] # 1X) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		sl := ORD(data[ofs + 1]) * 256 * 256 + ORD(data[ofs + 2]) * 256 + ORD(data[ofs + 3]);
		IF (sl = 0) OR (sl + 4 # len) THEN
			SELF.SendError(DecodeError);
			RETURN FALSE
		END;
		NEW(staple, sl);
		FOR i := 0 TO sl - 1 DO staple[i] := data[ofs + 4 + i] END;
		RETURN SELF.CheckStaple(staple, SELF.serverCert)
	END ReceiveCertificateStatus;

	PROCEDURE (SELF: Connection) StapleMissing (): BOOLEAN, NEW;
	(* TLS 1.2, ocspMode 2: к концу сообщений сертификата OCSP-ответа нет. *)
	BEGIN
		IF ((SELF.context.ocspMode = 2) OR (SELF.context.ocspMode = 1) & (SELF.serverCert # NIL) & SELF.serverCert.mustStaple
				& ~(mutNoMustStaple IN mutations)) & ~SELF.stapleOk THEN
			LastCertError := 300;
			SELF.SendError(BadCertificate);
			RETURN TRUE
		END;
		RETURN FALSE
	END StapleMissing;

	PROCEDURE (SELF: Connection) ReceiveCertificate (VAR data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): AO.SIGNED32, NEW;
		VAR
			listLen, pos, endPos, certLen, i : AO.SIZE;
			der : POINTER TO ARRAY OF SHORTCHAR;
			chain, tail, cert : X509.Certificate;
			res, err : AO.SIGNED32;
	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("Certificate");
			StdLog.Ln
		END;
		IF (len < 6) OR (ofs + 6 > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		listLen := ORD(data[ofs]) * 256 * 256 + ORD(data[ofs + 1]) * 256 + ORD(data[ofs + 2]);
		IF listLen + 3 > len THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		pos := ofs + 3;
		endPos := pos + listLen;
		chain := NIL;
		tail := NIL;
		WHILE pos < endPos DO
			IF pos + 3 > endPos THEN
				SELF.SendError(DecodeError);
				RETURN (-1)
			END;
			certLen := ORD(data[pos]) * 256 * 256 + ORD(data[pos + 1]) * 256 + ORD(data[pos + 2]);
			IF (certLen = 0) OR (pos + 3 + certLen > endPos) THEN
				SELF.SendError(DecodeError);
				RETURN (-1)
			END;
			NEW(der, certLen);
			FOR i := 0 TO certLen - 1 DO
				der^[i] := data[pos + 3 + i]
			END;
			cert := X509.ReadCert(der^, 0, certLen, res);
			IF cert = NIL THEN
				SELF.SendError(BadCertificate);
				RETURN (-1)
			END;
			IF chain = NIL THEN chain := cert ELSE tail.next := cert END;
			tail := cert;
			INC(pos, 3 + certLen)
		END;
		IF chain = NIL THEN
			SELF.SendError(BadCertificate);
			RETURN (-1)
		END;
		SELF.serverCert := chain;
		IF ~SELF.context.VerifyPeer(chain, chain, SELF.serverName, err) THEN
			LastCertError := err;
			IF Trace THEN
				StdLog.String("Certificate rejected, code "); StdLog.Int(err); StdLog.Ln
			END;
			CASE err OF
				X509.ErrExpired, X509.ErrNotYetValid :    SELF.SendError(CertificateExpired)
			|       X509.ErrHostname :	         SELF.SendError(BadCertificate)
			|       X509.ErrUnsupported :	       SELF.SendError(UnsupportedCertificate)
			ELSE
				SELF.SendError(BadCertificate)
			END;
			RETURN (-1)
		END;
		SELF.peerVerified := TRUE;
		IF IsEcdheSuite(SELF.hs.pendingSecurityParameters.cipherSuite) THEN
			RETURN AwaitServerKeyExchange
		END;
		RETURN AwaitServerHelloDone
	END ReceiveCertificate;

	PROCEDURE (SELF: Connection) ReceiveServerKeyExchange (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): AO.SIGNED32, NEW;
			VAR
				remotePubKey : ARRAY MaxEcPublic OF SHORTCHAR;
				signedData : ARRAY 64 + 4 + MaxEcPublic OF SHORTCHAR;
				curveId, scheme, pubLen, pos, sigLen, signedLen, paramsLen : AO.SIZE;
				ok : BOOLEAN;
	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("ReceiveServerKeyExchange");
			StdLog.Ln
		END;
		(* ServerECDHParams: curve_type(1) + named_curve(2) + pubkey_len(1)
		   + pubkey, затем SignatureScheme(2), sig_len(2), подпись.
		   Все длины проверяются до копирования. *)
		IF (len < 4 + 1 + 4) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		IF ORD(data[ofs]) # 3 THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		curveId := 256 * ORD(data[ofs + 1]) + ORD(data[ofs + 2]);
		pubLen := ORD(data[ofs + 3]);
		(* Группу сервер выбирает из supported_groups; ключ
		   генерируем под неё. *)
		IF (curveId = GroupX25519) OR (curveId = GroupSecp256r1)
			OR (curveId = GroupSecp384r1) THEN
			IF (SELF.hs.group = NIL) OR (SELF.hs.group.id # curveId) THEN
				SELF.hs.group := NewGroup(curveId);
				IF SELF.hs.group # NIL THEN SELF.hs.group.Generate END
			END
		ELSE
			SELF.hs.group := NIL
		END;
		IF (SELF.hs.group = NIL) OR (pubLen # SELF.hs.group.publicLen)
			OR (4 + pubLen + 4 > len) THEN
			SELF.SendError(IllegalParameter);
			RETURN (-1)
		END;
		paramsLen := 4 + pubLen;
		scheme := 256 * ORD(data[ofs + paramsLen]) + ORD(data[ofs + paramsLen + 1]);
		sigLen := 256 * ORD(data[ofs + paramsLen + 2]) + ORD(data[ofs + paramsLen + 3]);
		IF (sigLen = 0) OR (sigLen > MaxSignatureLength) OR (paramsLen + 4 + sigLen > len) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		IF ~ClientSchemeSupported(scheme) THEN
			SELF.SendError(HandshakeFailure);
			RETURN (-1)
		END;
		(* Подпись покрывает client_random || server_random || params. *)
		FOR pos := 0 TO 31 DO
			signedData[pos] := SELF.hs.pendingSecurityParameters.clientRandom[pos];
			signedData[pos + 32] := SELF.hs.pendingSecurityParameters.serverRandom[pos]
		END;
		signedLen := 64 + paramsLen;
		FOR pos := 0 TO paramsLen - 1 DO
			signedData[64 + pos] := data[ofs + pos]
		END;
		IF SELF.serverCert = NIL THEN
			SELF.SendError(BadCertificate);
			RETURN (-1)
		END;
		IF ~TLSVerify(scheme, SELF.serverCert, signedData, signedLen,
				data, ofs + paramsLen + 4, sigLen) THEN
			IF Trace THEN
				StdLog.String("ServerKeyExchange signature is invalid"); StdLog.Ln
			END;
			SELF.SendError(DecryptError);
			RETURN (-1)
		END;
		SELF.hs.negotiatedSigScheme := scheme;
		FOR pos := 0 TO pubLen - 1 DO
			remotePubKey[pos] := data[ofs + 4 + pos]
		END;
		ok := SELF.hs.group.Shared(remotePubKey, pubLen, SELF.hs.sharedSecret, SELF.hs.sharedLen);
		IF ~ok THEN
			SELF.SendError(IllegalParameter);
			RETURN (-1)
		END;
		RETURN AwaitServerHelloDone
	END ReceiveServerKeyExchange;

	PROCEDURE (SELF: Connection) ReceiveServerHelloDone (IN data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE): AO.SIGNED32, NEW;

	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("ServerHelloDone");
			StdLog.Ln
		END;
		RETURN GenerateClientKeyExchange
	END ReceiveServerHelloDone;

	(* ------------------- TLS 1.3: сертификаты и полёт клиента ------------------- *)

	(* Certificate TLS 1.3: certificate_request_context (1) ||
	   certificate_list (3) || { cert_data (3) || extensions (2) }. *)
	PROCEDURE ParseCertificateChain13 (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE; VAR staples : ARRAY OF Staple; VAR chain : X509.Certificate): BOOLEAN;
	(* staples[k] — OCSP-ответ из расширений k-й записи (k < LEN(staples)) или NIL *)
		VAR ctxLen, listLen, pos, endPos, certLen, extLen, i, xp, et, el, sl, k : AO.SIZE;
			der : POINTER TO ARRAY OF SHORTCHAR;
			cert, tail : X509.Certificate;
			res : AO.SIGNED32;
	BEGIN
		chain := NIL;
		FOR k := 0 TO LEN(staples) - 1 DO staples[k] := NIL END;
		k := 0;
		IF (len < 4) OR (ofs + 4 > LEN(data)) THEN RETURN FALSE END;
		ctxLen := ORD(data[ofs]);
		IF 1 + ctxLen + 3 > len THEN RETURN FALSE END;
		pos := ofs + 1 + ctxLen;
		listLen := ORD(data[pos]) * 256 * 256 + ORD(data[pos + 1]) * 256 + ORD(data[pos + 2]);
		IF pos + 3 + listLen > ofs + len THEN RETURN FALSE END;
		INC(pos, 3);
		endPos := pos + listLen;
		tail := NIL;
		WHILE pos < endPos DO
			IF pos + 3 > endPos THEN RETURN FALSE END;
			certLen := ORD(data[pos]) * 256 * 256 + ORD(data[pos + 1]) * 256 + ORD(data[pos + 2]);
			IF (certLen = 0) OR (pos + 3 + certLen > endPos) THEN RETURN FALSE END;
			NEW(der, certLen);
			FOR i := 0 TO certLen - 1 DO
				der^[i] := data[pos + 3 + i]
			END;
			cert := X509.ReadCert(der^, 0, certLen, res);
			IF cert = NIL THEN
				LastCertError := 100 + res;
				RETURN FALSE
			END;
			IF chain = NIL THEN chain := cert ELSE tail.next := cert END;
			tail := cert;
			INC(pos, 3 + certLen);
			IF pos + 2 > endPos THEN RETURN FALSE END;
			extLen := 256 * ORD(data[pos]) + ORD(data[pos + 1]);
			INC(pos, 2);
			IF pos + extLen > endPos THEN RETURN FALSE END;
			IF k < LEN(staples) THEN
				(* расширения записи: status_request с OCSP-ответом (RFC 8446, 4.4.2.1) *)
				xp := pos;
				WHILE xp + 4 <= pos + extLen DO
					et := 256 * ORD(data[xp]) + ORD(data[xp + 1]);
					el := 256 * ORD(data[xp + 2]) + ORD(data[xp + 3]);
					IF xp + 4 + el > pos + extLen THEN RETURN FALSE END;
					IF et = 5 THEN
						IF (el < 4) OR (data[xp + 4] # 1X) THEN RETURN FALSE END;
						sl := ORD(data[xp + 5]) * 256 * 256 + ORD(data[xp + 6]) * 256 + ORD(data[xp + 7]);
						IF (sl = 0) OR (sl + 4 # el) THEN RETURN FALSE END;
						NEW(staples[k], sl);
						FOR i := 0 TO sl - 1 DO staples[k][i] := data[xp + 8 + i] END
					END;
					INC(xp, 4 + el)
				END
			END;
			INC(k);
			INC(pos, extLen)
		END;
		RETURN chain # NIL
	END ParseCertificateChain13;

	(* Подписываемое содержимое CertificateVerify TLS 1.3. *)
	PROCEDURE CertVerifyContent (IN context : ARRAY OF SHORTCHAR; contextLen : AO.SIZE;
			IN digest : ARRAY OF SHORTCHAR; digestLen : AO.SIZE;
			VAR out : ARRAY OF SHORTCHAR; VAR outLen : AO.SIZE);
		VAR i : AO.SIZE;
	BEGIN
		FOR i := 0 TO 63 DO out[i] := 20X END;
		FOR i := 0 TO contextLen - 1 DO out[64 + i] := context[i] END;
		out[64 + contextLen] := 0X;
		FOR i := 0 TO digestLen - 1 DO out[65 + contextLen + i] := digest[i] END;
		outLen := 65 + contextLen + digestLen
	END CertVerifyContent;

	PROCEDURE (SELF: Connection) ReceiveEncryptedExtensions13 (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE): AO.SIGNED32, NEW;
		VAR extLen, epos, et, el : AO.SIZE;
	BEGIN
		IF (len < 2) OR (ofs + 2 > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		extLen := 256 * ORD(data[ofs]) + ORD(data[ofs + 1]);
		IF 2 + extLen > len THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		epos := ofs + 2;
		WHILE epos + 4 <= ofs + 2 + extLen DO
			et := 256 * ORD(data[epos]) + ORD(data[epos + 1]);
			el := 256 * ORD(data[epos + 2]) + ORD(data[epos + 3]);
			IF epos + 4 + el > ofs + 2 + extLen THEN
				SELF.SendError(DecodeError);
				RETURN (-1)
			END;
			IF et = 16 THEN
				IF ~SELF.TakeAlpn(data, epos + 4, el) THEN
					SELF.SendError(DecodeError);
					RETURN (-1)
				END
			ELSIF et = 42 THEN
				(* early_data в EncryptedExtensions: сервер принял ранние данные; без PSK и без нашего предложения — нельзя *)
				IF ~SELF.hs.earlyOffered OR ~SELF.hs.pskAccepted OR (el # 0) THEN
					SELF.SendError(UnsupportedExtension);
					RETURN (-1)
				END;
				SELF.hs.earlyAccepted := TRUE; SELF.earlyAcc := TRUE
			ELSIF (et = 57) & SELF.quic THEN
				SELF.TakeQuicParams(data, epos + 4, el)
			END;
			INC(epos, 4 + el)
		END;
		IF SELF.hs.pskAccepted THEN RETURN AwaitServerFinished13 END;
		RETURN AwaitCertificate13
	END ReceiveEncryptedExtensions13;

	PROCEDURE (SELF: Connection) ReceiveCertificateRequest13 (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE): AO.SIGNED32, NEW;
		VAR ctxLen, extLen : AO.SIZE;
	BEGIN
		IF (len < 3) OR (ofs + 3 > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		ctxLen := ORD(data[ofs]);
		IF 1 + ctxLen + 2 > len THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		extLen := 256 * ORD(data[ofs + 1 + ctxLen]) + ORD(data[ofs + 2 + ctxLen]);
		IF 1 + ctxLen + 2 + extLen > len THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		SELF.certificateRequested := TRUE;
		RETURN AwaitCertificate13
	END ReceiveCertificateRequest13;

	PROCEDURE (SELF: Connection) ReceiveCertificate13 (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE): AO.SIGNED32, NEW;
		VAR chain : X509.Certificate; err : AO.SIGNED32; staples : ARRAY maxStaples OF Staple;
	BEGIN
		IF ~ParseCertificateChain13(data, ofs, len, staples, chain) THEN
			SELF.SendError(BadCertificate);
			RETURN (-1)
		END;
		SELF.serverCert := chain;
		IF ~SELF.context.VerifyPeer(chain, chain, SELF.serverName, err) THEN
			LastCertError := err;
			CASE err OF
				X509.ErrExpired, X509.ErrNotYetValid :    SELF.SendError(CertificateExpired)
			|       X509.ErrHostname :	         SELF.SendError(BadCertificate)
			|       X509.ErrUnsupported :	       SELF.SendError(UnsupportedCertificate)
			ELSE
				SELF.SendError(BadCertificate)
			END;
			RETURN (-1)
		END;
		IF ~SELF.CheckStaple(staples[0], chain) OR ~SELF.CheckCaStaples(staples, chain) OR ~SELF.AiaCheck(chain) THEN
			RETURN (-1)
		END;
		SELF.peerVerified := TRUE;
		RETURN AwaitCertificateVerify13
	END ReceiveCertificate13;

	PROCEDURE (SELF: Connection) ReceiveCertificateVerify13 (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE): AO.SIGNED32, NEW;
		VAR scheme, sigLen, digestLen, contentLen : AO.SIZE;
			digest : ARRAY 64 OF SHORTCHAR;
			content : ARRAY 160 OF SHORTCHAR;
			context : ARRAY 40 OF SHORTCHAR;
	BEGIN
		IF (len < 4) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		scheme := 256 * ORD(data[ofs]) + ORD(data[ofs + 1]);
		sigLen := 256 * ORD(data[ofs + 2]) + ORD(data[ofs + 3]);
		IF (sigLen = 0) OR (sigLen > MaxSignatureLength) OR (4 + sigLen > len) THEN
			SELF.SendError(DecodeError);
			RETURN (-1)
		END;
		IF SELF.serverCert = NIL THEN
			SELF.SendError(BadCertificate);
			RETURN (-1)
		END;
		IF ~CertificateVerifyScheme13(scheme) THEN
			SELF.SendError(IllegalParameter);
			RETURN (-1)
		END;
		IF SELF.CnsaOn() & (~Cnsa.SchemeOk(scheme) OR ~CertKeyCnsa(SELF.serverCert)) THEN
			SELF.SendError(InsufficientSecurity);
			RETURN (-1)
		END;
		SELF.TranscriptHash13(digest, digestLen);
		context := "TLS 1.3, server CertificateVerify";
		CertVerifyContent(context, 33, digest, digestLen, content, contentLen);
		IF ~TLSVerify(scheme, SELF.serverCert, content, contentLen,
				data, ofs + 4, sigLen) THEN
			SELF.SendError(DecryptError);
			RETURN (-1)
		END;
		SELF.hs.negotiatedSigScheme := scheme;
		RETURN AwaitServerFinished13
	END ReceiveCertificateVerify13;

	PROCEDURE (SELF: Connection) ServerScheme13 (): AO.SIGNED32, NEW;
		VAR offered : SET; b : AO.SIGNED32;
	BEGIN
		offered := SELF.hs.clientSigSchemes;
		IF (SELF.context # NIL) & (SELF.context.mldsaSk # NIL) & (SELF.context.certChain # NIL)
				& (SELF.context.certChain.keyType = X509.KeyMlDsa) THEN
			(* ключ ML-DSA: набор сертификата; клиент обязан назвать схему; в режиме CNSA — только ML-DSA-87 *)
			IF SELF.context.mldsaSet # SELF.context.certChain.mldsaSet THEN RETURN 0 END;
			IF SELF.CnsaOn() & (SELF.context.mldsaSet # 87) THEN RETURN 0 END;
			b := SchemeBit(MlDsaScheme(SELF.context.mldsaSet));
			IF SELF.hs.haveSigSchemes & (b >= 0) & (SHORT(b) IN offered) THEN RETURN MlDsaScheme(SELF.context.mldsaSet) END;
			RETURN 0
		END;
		IF (SELF.context # NIL) & (SELF.context.slhdsaSk # NIL) & (SELF.context.certChain # NIL)
				& (SELF.context.certChain.keyType = X509.KeySlhDsa) THEN
			(* ключ SLH-DSA: набор сертификата, открытая часть ключа та же, что в сертификате; клиент обязан назвать схему;
			   в режиме CNSA SLH-DSA не входит в список (ADR 0102) *)
			IF SELF.CnsaOn() OR (SELF.context.slhdsaSet # SELF.context.certChain.slhdsaSet)
				OR ~SlhDsaTlsOk(SELF.context.slhdsaSet) OR (SELF.context.certChain.slhdsaKey = NIL)
				OR (LEN(SELF.context.slhdsaSk^) # SLH.SkSize(SELF.context.slhdsaSet))
				OR ~U.EqualBytesCT(SELF.context.slhdsaSk^, SELF.context.certChain.slhdsaKey^, SLH.SkSize(SELF.context.slhdsaSet) DIV 2,
					0, SLH.PkSize(SELF.context.slhdsaSet)) THEN RETURN 0 END;
			b := SchemeBit(SlhDsaScheme(SELF.context.slhdsaSet));
			IF SELF.hs.haveSigSchemes & (b >= 0) & (SHORT(b) IN offered) THEN RETURN SlhDsaScheme(SELF.context.slhdsaSet) END;
			RETURN 0
		END;
		IF SELF.CnsaOn() THEN
			(* режим CNSA: ECDSA P-384 с SHA-384 или RSA-PSS с SHA-384 при ключе от 3072 бит; клиент должен их назвать *)
			IF ServerHasEc(SELF.context) THEN
				IF (SELF.context.ecCurve.n = 12) & SELF.hs.haveSigSchemes & (3 IN offered) THEN RETURN SigEcdsaP384Sha384 END
			ELSIF ServerHasRsa(SELF.context) THEN
				IF Cnsa.RsaBitsOk(SHORT(SELF.context.rsaPrivateKey.modulus.BitSize()))
					& SELF.hs.haveSigSchemes & (5 IN offered) THEN RETURN SigRsaPssRsaeSha384 END
			END;
			RETURN 0
		END;
		IF ServerHasEc(SELF.context) THEN
			IF SELF.context.ecCurve.n = 8 THEN
				IF ~SELF.hs.haveSigSchemes OR (2 IN offered) THEN RETURN SigEcdsaP256Sha256 END
			ELSIF SELF.context.ecCurve.n = 12 THEN
				IF ~SELF.hs.haveSigSchemes OR (3 IN offered) THEN RETURN SigEcdsaP384Sha384 END
			END;
			RETURN 0
		END;
		IF ServerHasRsa(SELF.context) THEN
			IF ~SELF.hs.haveSigSchemes OR (4 IN offered) THEN RETURN SigRsaPssRsaeSha256 END;
			IF 5 IN offered THEN RETURN SigRsaPssRsaeSha384 END
		END;
		RETURN 0
	END ServerScheme13;

	PROCEDURE (SELF: Connection) ClientSignScheme13 (): AO.SIGNED32, NEW;
	BEGIN
		IF (SELF.context # NIL) & (SELF.context.clientMldsaSk # NIL) THEN RETURN MlDsaScheme(SELF.context.clientMldsaSet) END;
		IF (SELF.context # NIL) & (SELF.context.clientSlhdsaSk # NIL) & SlhDsaTlsOk(SELF.context.clientSlhdsaSet) THEN
			RETURN SlhDsaScheme(SELF.context.clientSlhdsaSet)
		END;
		IF (SELF.context # NIL) & (SELF.context.clientEcCurve # NIL) THEN
			IF SELF.context.clientEcCurve.n = 8 THEN RETURN SigEcdsaP256Sha256 END;
			IF SELF.context.clientEcCurve.n = 12 THEN RETURN SigEcdsaP384Sha384 END;
			RETURN 0
		END;
		IF (SELF.context # NIL) & (SELF.context.clientPrivateKey # NIL) THEN
			RETURN SigRsaPssRsaeSha256
		END;
		RETURN 0
	END ClientSignScheme13;

	PROCEDURE (SELF: Connection) SendCertificateChain13 (chain : X509.Certificate;
			VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE): BOOLEAN, NEW;
		VAR c : X509.Certificate; listLen, pos, i, n, stl, k : AO.SIZE; st : Staple; staple : BOOLEAN;
	BEGIN
		listLen := 0;
		c := chain;
		staple := ~SELF.client & SELF.statusReq;
		k := 0;
		WHILE c # NIL DO
			IF (c.raw = NIL) OR (c.rawLen <= 0) THEN RETURN FALSE END;
			INC(listLen, 3 + c.rawLen + 2);
			IF staple & (k < maxStaples) & (SELF.context.ocspResp[k] # NIL) THEN INC(listLen, 8 + LEN(SELF.context.ocspResp[k]^)) END;
			c := c.next; INC(k)
		END;
		IF ofs + 1 + 3 + listLen > LEN(data) THEN RETURN FALSE END;
		data[ofs] := 0X;
		data[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(listLen DIV (256 * 256)));
		data[ofs + 2] := (*WARN CONV CAST*)SHORT(CHR(listLen DIV 256 MOD 256));
		data[ofs + 3] := (*WARN CONV CAST*)SHORT(CHR(listLen MOD 256));
		pos := ofs + 4;
		c := chain;
		k := 0;
		WHILE c # NIL DO
			n := c.rawLen;
			data[pos] := (*WARN CONV CAST*)SHORT(CHR(n DIV (256 * 256)));
			data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256 MOD 256));
			data[pos + 2] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
			INC(pos, 3);
			FOR i := 0 TO n - 1 DO
				data[pos + i] := c.raw^[i]
			END;
			INC(pos, n);
			st := NIL;
			IF staple & (k < maxStaples) THEN st := SELF.context.ocspResp[k] END;
			IF st # NIL THEN
				(* status_request записи: status_type ocsp и готовый OCSPResponse (лист и центры, RFC 8446, 4.4.2.1) *)
				n := LEN(st^); stl := 8 + n;
				data[pos] := (*WARN CONV CAST*)SHORT(CHR(stl DIV 256));
				data[pos + 1] := (*WARN CONV CAST*)SHORT(CHR(stl MOD 256));
				data[pos + 2] := 0X; data[pos + 3] := 5X;
				data[pos + 4] := (*WARN CONV CAST*)SHORT(CHR((n + 4) DIV 256));
				data[pos + 5] := (*WARN CONV CAST*)SHORT(CHR((n + 4) MOD 256));
				data[pos + 6] := 1X;
				data[pos + 7] := (*WARN CONV CAST*)SHORT(CHR(n DIV (256 * 256)));
				data[pos + 8] := (*WARN CONV CAST*)SHORT(CHR(n DIV 256 MOD 256));
				data[pos + 9] := (*WARN CONV CAST*)SHORT(CHR(n MOD 256));
				INC(pos, 10);
				FOR i := 0 TO n - 1 DO data[pos + i] := st[i] END;
				INC(pos, n)
			ELSE
				data[pos] := 0X;
				data[pos + 1] := 0X;
				INC(pos, 2)
			END;
			c := c.next; INC(k)
		END;
		SELF.SendHandshake(data, Certificate, ofs - 4, 4 + listLen);
		RETURN TRUE
	END SendCertificateChain13;

	PROCEDURE (SELF: Connection) SendCertificate13 (VAR data : ARRAY OF SHORTCHAR;
			ofs : AO.SIZE): BOOLEAN, NEW;
		VAR chain : X509.Certificate;
	BEGIN
		IF SELF.client THEN
			chain := SELF.context.clientCertChain
		ELSE
			chain := SELF.context.certChain
		END;
		IF chain = NIL THEN
			(* Пустой список: context_len=0, list_len=0. *)
			IF ofs + 4 > LEN(data) THEN RETURN FALSE END;
			data[ofs] := 0X;
			data[ofs + 1] := 0X; data[ofs + 2] := 0X; data[ofs + 3] := 0X;
			SELF.SendHandshake(data, Certificate, ofs - 4, 4);
			RETURN TRUE
		END;
		RETURN SELF.SendCertificateChain13(chain, data, ofs)
	END SendCertificate13;

	PROCEDURE (SELF: Connection) SendCertificateVerify13 (VAR data : ARRAY OF SHORTCHAR;
			ofs : AO.SIZE): BOOLEAN, NEW;
		VAR digest : ARRAY 64 OF SHORTCHAR; digestLen, sigLen, contentLen, scheme : AO.SIZE;
			content : ARRAY 160 OF SHORTCHAR;
			context : ARRAY 40 OF SHORTCHAR;
	BEGIN
		IF SELF.client THEN
			context := "TLS 1.3, client CertificateVerify";
			scheme := SELF.ClientSignScheme13()
		ELSE
			context := "TLS 1.3, server CertificateVerify";
			scheme := SELF.ServerScheme13()
		END;
		IF (scheme = 0) OR (SELF.CnsaOn() & ~Cnsa.SchemeOk(scheme)) THEN
			SELF.SendError(HandshakeFailure);
			RETURN FALSE
		END;
		SELF.TranscriptHash13(digest, digestLen);
		CertVerifyContent(context, 33, digest, digestLen, content, contentLen);
		sigLen := 0;
		IF SlhDsaSetOf(scheme) >= 0 THEN
			IF SELF.client THEN
				IF ~TLSSignSlh(SlhDsaSetOf(scheme), SELF.context.clientSlhdsaSk, content, contentLen, data, ofs + 4, sigLen) THEN
					SELF.SendError(InternalError); RETURN FALSE
				END
			ELSIF ~TLSSignSlh(SlhDsaSetOf(scheme), SELF.context.slhdsaSk, content, contentLen, data, ofs + 4, sigLen) THEN
				SELF.SendError(InternalError); RETURN FALSE
			END
		ELSIF MlDsaSetOf(scheme) # 0 THEN
			IF SELF.client THEN
				IF ~TLSSignMlDsa(MlDsaSetOf(scheme), SELF.context.clientMldsaSk, content, contentLen, data, ofs + 4, sigLen) THEN
					SELF.SendError(InternalError); RETURN FALSE
				END
			ELSIF ~TLSSignMlDsa(MlDsaSetOf(scheme), SELF.context.mldsaSk, content, contentLen, data, ofs + 4, sigLen) THEN
				SELF.SendError(InternalError); RETURN FALSE
			END
		ELSIF SELF.client THEN
			IF ~TLSSign(scheme, SELF.context.clientPrivateKey, SELF.context.clientEcCurve,
					SELF.context.clientEcPrivate, content, contentLen,
					data, ofs + 4, sigLen) THEN
				SELF.SendError(InternalError);
				RETURN FALSE
			END
		ELSE
			IF ~TLSSign(scheme, SELF.context.rsaPrivateKey, SELF.context.ecCurve,
					SELF.context.ecPrivate, content, contentLen,
					data, ofs + 4, sigLen) THEN
				SELF.SendError(InternalError);
				RETURN FALSE
			END
		END;
		data[ofs] := (*WARN CONV CAST*)SHORT(CHR(scheme DIV 256));
		data[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(scheme MOD 256));
		data[ofs + 2] := (*WARN CONV CAST*)SHORT(CHR(sigLen DIV 256));
		data[ofs + 3] := (*WARN CONV CAST*)SHORT(CHR(sigLen MOD 256));
		(* согласованной остаётся схема сервера: клиентская подпись её не меняет *)
		IF ~SELF.client THEN SELF.hs.negotiatedSigScheme := scheme END;
		SELF.SendHandshake(data, CertificateVerify, ofs - 4, 4 + sigLen);
		RETURN TRUE
	END SendCertificateVerify13;

	PROCEDURE (SELF: Connection) SendClientFlight13 , NEW;
		VAR hasCert : BOOLEAN;
	BEGIN
		hasCert := (SELF.context.clientCertChain # NIL)
			& ((SELF.context.clientPrivateKey # NIL) OR (SELF.context.clientEcCurve # NIL)
				OR (SELF.context.clientMldsaSk # NIL) OR (SELF.context.clientSlhdsaSk # NIL));
		IF SELF.certificateRequested THEN
			IF ~SELF.SendCertificate13(SELF.outbuf, 4) THEN
				SELF.SendError(InternalError);
				RETURN
			END;
			IF hasCert THEN
				IF ~SELF.SendCertificateVerify13(SELF.outbuf, 4) THEN RETURN END
			END
		END;
		SELF.SendFinished(SELF.outbuf, 4)
	END SendClientFlight13;

	PROCEDURE (SELF: Connection) SendKeyUpdate* (requested : BOOLEAN), NEW;
	BEGIN
		IF requested THEN
			SELF.outbuf[0] := 1X
		ELSE
			SELF.outbuf[0] := 0X
		END;
		SELF.SendHandshake(SELF.outbuf, KeyUpdate, 0, 1)
	END SendKeyUpdate;

	PROCEDURE (SELF: Connection) ReceiveKeyUpdate (IN data : ARRAY OF SHORTCHAR;
			ofs, len : AO.SIZE), NEW;
	BEGIN
		IF (len # 1) OR (ORD(data[ofs]) > 1) THEN
			SELF.SendError(DecodeError);
			RETURN
		END;
		SELF.UpdateReadKeys13();
		IF ORD(data[ofs]) = 1 THEN
			(* Ответить своим KeyUpdate и только затем сменить ключи
			   записи: сообщение уходит под старыми ключами. *)
			SELF.SendKeyUpdate(FALSE);
			SELF.UpdateWriteKeys13()
		END
	END ReceiveKeyUpdate;

	PROCEDURE (SELF: Connection) ReceiveWarning (desc : AO.SIGNED32), NEW;

	BEGIN
		SELF.tlsErrorCause := desc;
		SELF.SendError(CloseNotify)
	END ReceiveWarning;

	PROCEDURE (SELF: Connection) PeerClosed* (): BOOLEAN, NEW;
		(** Собеседник закрыл сеанс предупреждением close_notify — конец данных честный, а не обрыв (усечение). *)
	BEGIN
		RETURN SELF.tlsErrorCause = CloseNotify
	END PeerClosed;

	PROCEDURE (SELF: Connection) ReceiveError (alertType : AO.SIGNED32), NEW;

	BEGIN
		IF Trace THEN
			SELF.PrintDirection(FALSE);
			StdLog.String("Error");
			StdLog.Ln;
			StdLog.String("  alertType: ");
			StdLog.Int(alertType);
			StdLog.Ln
		END;
		IF SELF.session # NIL THEN
			SELF.session.Invalidate()
		END;
		SELF.Close();


	END ReceiveError;


	PROCEDURE (SELF: Connection) ReceiveAlert (VAR data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE), NEW;
		VAR
			level, description: AO.SIGNED32;
			ptr: AO.SIZE;


	BEGIN
		ptr := ofs;
		WHILE ptr < ofs + len DO
			level := ORD(data[ptr]);
			description := ORD(data[ptr + 1]);
			IF level = Warning THEN
				SELF.ReceiveWarning(description)
			ELSIF level = Fatal THEN
				SELF.ReceiveError(description)
			ELSE
				SELF.SendError(IllegalParameter)
			END;
			INC(ptr, 2)
		END
	END ReceiveAlert;


	PROCEDURE (SELF: Connection) SendClientKeyExchange (VAR data : ARRAY OF SHORTCHAR; ofs : AO.SIZE): AO.SIGNED32, NEW;
		VAR
			length, bodyLen: AO.SIZE;
						i : INTEGER;

	BEGIN
		IF Trace THEN
			SELF.PrintDirection(TRUE);
			StdLog.String("Client Key Exchange");
			StdLog.Ln
		END;
		(* Взаимная проверка: если сервер попросил сертификат, сначала
		   отправляем свою цепочку. *)
		IF SELF.certificateRequested & (SELF.context.clientCertChain # NIL) THEN
			SELF.SendCertificate(data, ofs)
		END;
		IF IsEcdheSuite(SELF.hs.pendingSecurityParameters.cipherSuite) THEN
			SELF.session.preMasterSecretLen := SELF.hs.sharedLen;
			data[ofs] := (*WARN CONV CAST*)SHORT(CHR(SELF.hs.group.publicLen));
			FOR i := 0 TO SELF.hs.sharedLen - 1 DO
				SELF.session.preMasterSecret[i] := SELF.hs.sharedSecret[i]
			END;
			FOR i := 0 TO SELF.hs.group.publicLen - 1 DO
				data[ofs + 1 + i] := SELF.hs.group.publicKey[i]
			END;
			bodyLen := 1 + SELF.hs.group.publicLen
		ELSE
			SELF.context.GetRsaPublicKey;
			IF SELF.context.rsaPublicKey = NIL THEN
				SELF.SendError(InternalError);
				RETURN (-1)
			END;
			SELF.session.preMasterSecretLen := 48;
			length := 0;
			IF ~U.RandomBytesOk(SELF.session.preMasterSecret, 0, 48) THEN
				SELF.SendError(InternalError);
				RETURN (-1)
			END;
			SELF.session.preMasterSecret[0] := SELF.version[0];
			SELF.session.preMasterSecret[1] := SELF.version[1];
			PKCS1.Encrypt(SELF.session.preMasterSecret, 0, SELF.session.preMasterSecretLen,
				SELF.context.rsaPublicKey, 2, data, ofs + 2, length);
			IF length = 0 THEN
				SELF.SendError(InternalError);
				RETURN (-1)
			END;
			data[ofs] := (*WARN CONV CAST*)SHORT(CHR(length DIV 256));
			data[ofs + 1] := (*WARN CONV CAST*)SHORT(CHR(length MOD 256));
			bodyLen := length + 2
		END;
		SELF.SendHandshake(data, ClientKeyExchange, ofs - 4, bodyLen);
		IF SELF.certificateRequested & (SELF.context.clientCertChain # NIL) THEN
			IF ~SELF.SendCertificateVerify(data, ofs) THEN
				RETURN (-1)
			END
		END;
		SELF.GenerateMasterSecret;
		SELF.GenerateKeys;
		SELF.InitializeConnectionState(SELF.hs.pendingWriteState, SELF.hs.pendingSecurityParameters);
		SELF.InitializeConnectionState(SELF.hs.pendingReadState, SELF.hs.pendingSecurityParameters);
		RETURN GenerateChangeCipherSpec
	END SendClientKeyExchange;


	PROCEDURE (SELF: Connection) Transition (VAR data : ARRAY OF SHORTCHAR; action, subAction : AO.SIGNED32; ofs, len : AO.SIZE), NEW;
		VAR
			dummy: ARRAY 1 OF SHORTCHAR;
			res: INTEGER;


	BEGIN
		IF action = ChangeCipherSpec THEN
			CASE SELF.handshakeState OF
				AwaitChangeSpec :		       SELF.ReceiveChangeCipherSpec(data, ofs);
			SELF.handshakeState := AwaitFinished
			|       AwaitChangeSpecWithResumption :			 SELF.ReceiveChangeCipherSpec(data, ofs);
			SELF.handshakeState := AwaitFinishedWithResumption
			ELSE
				SELF.SendError(UnexpectedMessage)
			END
		ELSIF action = Handshake THEN
			IF SELF.State() = ServerHandshake THEN
				CASE SELF.handshakeState OF
					AwaitClientHello :
						IF subAction = ClientHello THEN
							SELF.handshakeState := SELF.ReceiveClientHello(data, ofs, len);
							SELF.Transition(dummy, Handshake, 0, 0, 0)
						ELSE
							(* SSLv2 ClientHello: разбор старого формата не
							   поддерживается. *)
							SELF.SendError(ProtocolVersion)
						END
				|       GenerateHelloRetryRequest :
						SELF.ReplaceClientHelloWithHash13();
						SELF.SendHelloRetryRequest(SELF.outbuf, 4);
						SELF.handshakeState := AwaitClientHello13Second
				|       AwaitClientHello13Second :
						IF subAction = ClientHello THEN
							SELF.handshakeState := SELF.ReceiveClientHello(data, ofs, len);
							SELF.Transition(dummy, Handshake, 0, 0, 0)
						ELSE
							SELF.SendError(UnexpectedMessage)
						END
				|       GenerateServerHello13 :
						SELF.SendServerHello13(SELF.outbuf, 4);
						SELF.DeriveHandshakeSecrets13();
						SELF.SendEncryptedExtensions(SELF.outbuf, 4);
						IF ~SELF.hs.pskAccepted THEN	(* возобновление по PSK: сертификатов нет *)
							IF SELF.context.requireClientCert THEN
								SELF.SendCertificateRequest13(SELF.outbuf, 4)
							END;
							IF ~SELF.SendCertificate13(SELF.outbuf, 4) THEN RETURN END;
							IF ~SELF.SendCertificateVerify13(SELF.outbuf, 4) THEN RETURN END
						END;
						SELF.SendFinished(SELF.outbuf, 4);
						(* application-секреты — по транскрипту вместе с
						   отправленным server Finished. *)
						SELF.TranscriptHash13(SELF.hs.appDigest, SELF.hs.appDigestLen);
						SELF.DeriveAppSecrets13();
						SELF.writeAEAD := SELF.hs.appWriteAEAD;
						SELF.writeSeq.Init;
						IF SELF.hs.earlyAccepted & ~SELF.quic THEN	(* в QUIC EndOfEarlyData нет (RFC 9001, 8.3) *)
							SELF.handshakeState := AwaitEndOfEarlyData13
						ELSIF SELF.context.requireClientCert THEN
							SELF.handshakeState := AwaitClientCertificate13
						ELSE
							SELF.handshakeState := AwaitClientFinished13
						END
				|       AwaitEndOfEarlyData13 :
						IF (subAction = EndOfEarlyData) & (len = 0) THEN
							SELF.readAEAD := SELF.hs.hsReadAEAD;
							SELF.readSeq.Init;
							SELF.earlyPhase := FALSE;
							SELF.handshakeState := AwaitClientFinished13
						ELSE
							SELF.SendError(UnexpectedMessage)
						END
				|       AwaitClientCertificate13 :
						IF subAction = Certificate THEN
							IF ~SELF.ReceiveClientCertificate13(data, ofs, len) THEN
								RETURN
							END;
							SELF.handshakeState := AwaitClientCertVerify13
						ELSE
							SELF.SendError(UnexpectedMessage)
						END
				|       AwaitClientCertVerify13 :
						IF subAction = CertificateVerify THEN
							IF ~SELF.ReceiveClientCertificateVerify13(data, ofs, len) THEN
								RETURN
							END;
							SELF.clientCertVerified := TRUE;
							SELF.handshakeState := AwaitClientFinished13
						ELSE
							SELF.SendError(UnexpectedMessage)
						END
				|       AwaitClientFinished13 :
						IF subAction = Finished THEN
							IF ~SELF.ReceiveFinished(data, ofs, len) THEN
								RETURN
							END;
							SELF.readAEAD := SELF.hs.appReadAEAD;
							SELF.readSeq.Init;
							SELF.handshakeState := HandshakeFinished;
							SELF.earlySkip := 0;
							SELF.SetState(TCP.Established);
							SELF.DeriveResumption13;
							IF SELF.context.ticketsOn THEN SELF.SendNewSessionTicket END
						ELSE
							SELF.SendError(UnexpectedMessage)
						END
				|       GenerateServerHello :			   SELF.SendServerHello(SELF.outbuf, 4);
				SELF.SendCertificate(SELF.outbuf, 4);
					IF IsEcdheSuite(SELF.hs.pendingSecurityParameters.cipherSuite) THEN
						IF ~SELF.SendServerKeyExchange(SELF.outbuf, 4) THEN
							RETURN
						END
					END;
					IF SELF.context.requireClientCert THEN
						SELF.SendCertificateRequest(SELF.outbuf, 4)
					END;
				SELF.handshakeState := GenerateServerHelloDone;
				SELF.Transition(dummy, Handshake, 0, 0, 0)
				|       GenerateServerHelloDone :			       SELF.SendServerHelloDone(SELF.outbuf, 4);
				SELF.handshakeState := AwaitClientKeyExchange
				|       AwaitClientKeyExchange :
										IF subAction = Certificate THEN
						IF ~SELF.ReceiveClientCertificate(data, ofs, len) THEN
							RETURN
						END
					ELSIF subAction = CertificateVerify THEN
						IF ~SELF.ReceiveCertificateVerify(data, ofs, len) THEN
							RETURN
						END;
						SELF.clientCertVerified := TRUE;
						SELF.handshakeState := AwaitChangeSpec
					ELSIF subAction = ClientKeyExchange THEN
						IF ~SELF.ReceiveClientKeyExchange(data, ofs, len) THEN
							RETURN
						END;
						IF SELF.context.requireClientCert & ~SELF.clientCertVerified THEN
							SELF.handshakeState := AwaitClientKeyExchange
						ELSE
							SELF.handshakeState := AwaitChangeSpec
						END
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       AwaitFinished :				 
										IF subAction = Finished THEN
						IF SELF.context.requireClientCert & ~SELF.clientCertVerified THEN
							LastCertError := 400;
							SELF.SendError(BadCertificate);
							RETURN
						END;
						IF ~SELF.ReceiveFinished(data, ofs, len) THEN
							RETURN
						END;
						SELF.handshakeState := GenerateChangeCipherSpec;
						SELF.Transition(dummy, Handshake, 0, 0, 0)
						ELSE
						SELF.SendError(UnexpectedMessage)
	    				    END
				|       GenerateChangeCipherSpec :			      
										SELF.SendChangeCipherSpec;
						SELF.SendFinished(SELF.outbuf, 4);
						SELF.handshakeState := HandshakeFinished;
						SELF.SetState(TCP.Established);
						IF SELF.context.policy.sessionResumptionEnabled THEN
						SELF.context.StoreSession(SELF.session)
						END
				|       GenerateHelloWithResumption :			   			
										SELF.SendServerHello(SELF.outbuf, 4);
						SELF.PrepareSecurityParameters(SELF.hs.pendingSecurityParameters, 			SELF.hs.pendingSecurityParameters.cipherSuite, res);
						IF res < 0 THEN
						SELF.SendError(UnexpectedMessage)
	    				    END;
		    			    SELF.PrepareConnectionState(SELF.hs.pendingWriteState, SELF.hs.pendingSecurityParameters.cipherSuite, res);
			    		    IF res < 0 THEN
				    	    SELF.SendError(HandshakeFailure)
						END;
						SELF.PrepareConnectionState(SELF.hs.pendingReadState, SELF.hs.pendingSecurityParameters.cipherSuite, res);
						IF res < 0 THEN
						SELF.SendError(HandshakeFailure)
						END;
						SELF.GenerateKeys();
						SELF.InitializeConnectionState(SELF.hs.pendingWriteState, SELF.hs.pendingSecurityParameters);
						SELF.InitializeConnectionState(SELF.hs.pendingReadState, SELF.hs.pendingSecurityParameters);
						SELF.SendChangeCipherSpec;
						SELF.SendFinished(SELF.outbuf, 4);
						SELF.handshakeState := AwaitChangeSpecWithResumption
				|       AwaitFinishedWithResumption :			   
										IF subAction = Finished THEN
						IF ~SELF.ReceiveFinished(data, ofs, len) THEN
							RETURN
						END;
						SELF.handshakeState := HandshakeFinished;
						SELF.SetState(TCP.Established)
						ELSE
						SELF.SendError(UnexpectedMessage)
	    				    END
				END
			ELSIF SELF.State() = ClientHandshake THEN
				CASE SELF.handshakeState OF
				GenerateClientHello :
					SELF.SendClientHello(SELF.outbuf, 4);
					SELF.handshakeState := AwaitServerHello
				|       AwaitServerHello :
					IF subAction = ServerHello THEN
						SELF.handshakeState := SELF.ReceiveServerHello(data, ofs, len);
						IF SELF.handshakeState = GenerateClientHello13Retry THEN
							SELF.Transition(dummy, Handshake, 0, 0, 0)
						END
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       GenerateClientHello13Retry :
					SELF.SendClientHello(SELF.outbuf, 4);
					SELF.handshakeState := AwaitServerHello
				|       AwaitEncryptedExtensions13 :
					IF subAction = EncryptedExtensions THEN
						SELF.handshakeState := SELF.ReceiveEncryptedExtensions13(data, ofs, len)
					ELSIF subAction = CertificateRequest THEN
						SELF.handshakeState := SELF.ReceiveCertificateRequest13(data, ofs, len)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       AwaitCertificate13 :
					IF subAction = CertificateRequest THEN
						SELF.handshakeState := SELF.ReceiveCertificateRequest13(data, ofs, len)
					ELSIF subAction = Certificate THEN
						SELF.handshakeState := SELF.ReceiveCertificate13(data, ofs, len)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       AwaitCertificateVerify13 :
					IF subAction = CertificateVerify THEN
						SELF.handshakeState := SELF.ReceiveCertificateVerify13(data, ofs, len)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       AwaitServerFinished13 :
					IF subAction = Finished THEN
						IF ~SELF.ReceiveFinished(data, ofs, len) THEN
							RETURN
						END;
						SELF.TranscriptHash13(SELF.hs.appDigest, SELF.hs.appDigestLen);
						SELF.DeriveAppSecrets13();
						(* Сервер переключил ключи записи сразу после своего
						   Finished; клиент — после отправки своего. *)
						SELF.readAEAD := SELF.hs.appReadAEAD;
						SELF.readSeq.Init;
						IF SELF.hs.earlyAccepted & ~SELF.quic THEN SELF.SendEndOfEarlyData END;
						SELF.SendClientFlight13;
						SELF.writeAEAD := SELF.hs.appWriteAEAD;
						SELF.writeSeq.Init;
						SELF.DeriveResumption13;
						SELF.handshakeState := HandshakeFinished;
						SELF.SetState(TCP.Established);
						IF SELF.hs.earlyBuf # NIL THEN
							IF ~SELF.hs.earlyAccepted THEN
								(* ранние данные не ушли или сервер их отверг: обычным путём сразу после рукопожатия *)
								SELF.Send(SELF.hs.earlyBuf^, 0, SELF.hs.earlyLen, TRUE, res)
							END;
							SELF.hs.earlyBuf := NIL
						END
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       AwaitCertificate :
					IF subAction = Certificate THEN
						SELF.handshakeState := SELF.ReceiveCertificate(data, ofs, len)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       AwaitServerKeyExchange :
					IF subAction = CertificateStatus THEN
						IF ~SELF.ReceiveCertificateStatus(data, ofs, len) THEN RETURN END
					ELSIF subAction = ServerKeyExchange THEN
						IF SELF.StapleMissing() OR ~SELF.AiaCheck(SELF.serverCert) THEN RETURN END;
						SELF.handshakeState := SELF.ReceiveServerKeyExchange(data, ofs, len)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       AwaitServerHelloDone :
					IF subAction = CertificateRequest THEN
						SELF.certificateRequested := TRUE
					ELSIF subAction = CertificateStatus THEN
						IF ~SELF.ReceiveCertificateStatus(data, ofs, len) THEN RETURN END
					ELSIF subAction = ServerHelloDone THEN
						IF SELF.StapleMissing() OR ~SELF.AiaCheck(SELF.serverCert) THEN RETURN END;
						SELF.handshakeState := SELF.ReceiveServerHelloDone(data, ofs, len);
						SELF.Transition(dummy, Handshake, 0, 0, 0)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				|       GenerateClientKeyExchange :
					SELF.handshakeState := SELF.SendClientKeyExchange(SELF.outbuf, 4);
					SELF.Transition(dummy, Handshake, 0, 0, 0)
				|       GenerateChangeCipherSpec :
					SELF.SendChangeCipherSpec;
					SELF.SendFinished(SELF.outbuf, 4);
					SELF.handshakeState := AwaitChangeSpec
				|       AwaitChangeSpec :
					(* ChangeCipherSpec приходит отдельным действием; handshake
					   здесь — нарушение порядка. *)
					SELF.SendError(UnexpectedMessage)
				|       AwaitFinished :
					IF subAction = Finished THEN
						IF ~SELF.ReceiveFinished(data, ofs, len) THEN
							RETURN
						END;
						SELF.SetState(TCP.Established)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				END
			ELSIF SELF.State() = TCP.Established THEN
				IF SELF.tls13 THEN
					IF subAction = NewSessionTicket THEN
						SELF.ReceiveNewSessionTicket(data, ofs, len)
					ELSIF subAction = KeyUpdate THEN
						SELF.ReceiveKeyUpdate(data, ofs, len)
					ELSIF subAction = ClientHello THEN
						SELF.SendError(NoRenegotiation)
					ELSE
						SELF.SendError(UnexpectedMessage)
					END
				ELSIF subAction = ClientHello THEN
					SELF.SetState((*WARN CONV CAST*)SHORT(ServerHandshake));
					SELF.handshakeState := SELF.ReceiveClientHello(data, ofs, len);
					SELF.Transition(dummy, Handshake, 0, 0, 0)
				ELSE
					SELF.SendError(UnexpectedMessage)
				END
			END
		END
	END Transition;



	PROCEDURE (SELF: Connection) ReceiveHandshake (VAR data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE), NEW;
		VAR
			msgLen, hsType: AO.SIGNED32;
			ptr, sidLen, i, cipher: AO.SIZE;
			updateVerify: BOOLEAN;
			rnd: ARRAY 32 OF SHORTCHAR;
			isHrr: BOOLEAN;


	BEGIN
		IF (ofs < 0) OR (len < 0) OR (ofs + len > LEN(data)) THEN
			SELF.SendError(DecodeError);
			RETURN
		END;
		ptr := ofs;
		WHILE ptr < ofs + len DO
			IF ptr + 4 > ofs + len THEN
				SELF.SendError(DecodeError);
				RETURN
			END;
			hsType := ORD(data[ptr]);
			msgLen := 256 * 256 * ORD(data[ptr + 1]) + 256 * ORD(data[ptr + 2]) + ORD(data[ptr + 3]);
			IF ptr + 4 + msgLen > ofs + len THEN
				SELF.SendError(DecodeError);
				RETURN
			END;
			IF (hsType = ServerHello) & ~SELF.hs.hrrSeen & (msgLen >= 38) THEN
				FOR i := 0 TO 31 DO
					rnd[i] := data[ptr + 6 + i]
				END;
				isHrr := IsHrrRandom(rnd);
				IF isHrr THEN
					(* Набор назван в HRR; до замены CH1 на message_hash
					   нужен хеш набора. *)
					sidLen := ORD(data[ptr + 4 + 34]);
					IF 4 + 35 + sidLen + 2 <= 4 + msgLen THEN
						cipher := 256 * ORD(data[ptr + 4 + 35 + sidLen])
							+ ORD(data[ptr + 4 + 36 + sidLen]);
						SELF.SetupHash13(cipher);
						SELF.hs.pendingSecurityParameters.cipherSuite := cipher;
						SELF.ReplaceClientHelloWithHash13()
					END
				END
			END;
			IF hsType = Finished THEN
				(* Снимок транскрипта до этого Finished: он и есть
				   вход PRF для проверки verify_data. *)
				SELF.TranscriptDigestAt(SELF.hs.transcriptLen, SELF.hs.finishedDigest)
			END;
			IF SELF.hs = NIL THEN	(* после TrimHandshake хешей нет: сообщения после рукопожатия в них не входят *)
			ELSIF SELF.version[1] < 3X THEN
				SELF.hs.hsMD5send.Update(data, ptr, msgLen + 4);
				SELF.hs.hsSHAsend.Update(data, ptr, msgLen + 4);
				IF hsType # Finished THEN
					SELF.hs.hsMD5verify.Update(data, ptr, msgLen + 4);
					SELF.hs.hsSHAverify.Update(data, ptr, msgLen + 4)
				END
			ELSIF SELF.hs.hsHashSend # NIL THEN
				SELF.hs.hsHashSend.Update(data, ptr, msgLen + 4);
				IF hsType # Finished THEN
					SELF.hs.hsHashVerify.Update(data, ptr, msgLen + 4)
				END
			END;
			IF (hsType # CertificateVerify) & (SELF.hs # NIL) THEN
				SELF.AppendTranscript(data, ptr, msgLen + 4)
			END;
			SELF.Transition(data, Handshake, hsType, ptr + 4, msgLen);
			IF hsType = CertificateVerify THEN
				(* CertificateVerify подписывает транскрипт без себя;
				   в хеш он входит только после проверки. *)
				IF SELF.hs = NIL THEN
				ELSIF SELF.version[1] < 3X THEN
					SELF.hs.hsMD5send.Update(data, ptr, msgLen + 4);
					SELF.hs.hsSHAsend.Update(data, ptr, msgLen + 4);
					SELF.hs.hsMD5verify.Update(data, ptr, msgLen + 4);
					SELF.hs.hsSHAverify.Update(data, ptr, msgLen + 4)
				ELSIF SELF.hs.hsHashSend # NIL THEN
					SELF.hs.hsHashSend.Update(data, ptr, msgLen + 4);
					SELF.hs.hsHashVerify.Update(data, ptr, msgLen + 4)
				END;
				IF SELF.hs # NIL THEN SELF.AppendTranscript(data, ptr, msgLen + 4) END
			END;
			ptr := ptr + 4 + msgLen
		END
	END ReceiveHandshake;

	(* Запись TLS 1.3 после ServerHello: все сообщения идут во внешнем
	   application_data и расшифровываются ключами текущей эпохи. *)
	PROCEDURE (SELF: Connection) ReceiveRecord13 (type, len : AO.SIZE), NEW;
		VAR seq, tag : ARRAY 16 OF SHORTCHAR; i, innerType, plainLen : AO.SIZE; sh, sl : AO.SIGNED32;
	BEGIN
		IF type = ChangeCipherSpec THEN
			(* RFC 8446, 5: незашифрованный CCS принимается, только пока
			   рукопожатие не завершено, и только как ровно один байт
			   0x01; после Finished — unexpected_message. *)
			IF (SELF.State() = TCP.Established) OR (len # 1)
				OR (ORD(SELF.inbuf[0]) # 1) THEN
				SELF.SendError(UnexpectedMessage);
				RETURN
			END;
			RETURN
		END;
		IF type # ApplicationData THEN
			SELF.SendError(UnexpectedMessage);
			RETURN
		END;
		(* Минимум: байт внутреннего типа и тег AEAD. Пустой
		   TLSInnerPlaintext (len = tagLen) — ошибка декодирования, а не
		   запись, которую можно открыть. *)
		IF len < SELF.readAEAD.tagLen + 1 THEN
			SELF.SendError(DecodeError);
			RETURN
		END;
		FOR i := 0 TO SELF.readAEAD.tagLen - 1 DO
			tag[i] := SELF.inbuf[len - SELF.readAEAD.tagLen + i]
		END;
		DEC(len, SELF.readAEAD.tagLen);
		sh := SELF.readSeq.numH; sl := SELF.readSeq.numL;
		SELF.readSeq.Inc();
		SELF.readSeq.GetBytes(seq, 0);
		IF ~SELF.readAEAD.Open(SELF.inbuf, 0, len, seq, tag,
				SELF.inbuf, 0, innerType, plainLen) THEN
			IF SELF.earlySkip > 0 THEN
				(* ранние данные отвергнуты, клиент всё же прислал их под ранними ключами: пропуск без расшифровки в пределах
				   EarlySkipMax (RFC 8446, 4.2.10), счётчик записей не двигается *)
				DEC(SELF.earlySkip, len + SELF.readAEAD.tagLen);
				IF SELF.earlySkip < 0 THEN SELF.earlySkip := 0 END;
				SELF.readSeq.numH := sh; SELF.readSeq.numL := sl;
				RETURN
			END;
			SELF.SendError(BadRecordMac);
			RETURN
		END;
		CASE innerType OF
			Handshake :
				SELF.ReceiveHandshake(SELF.inbuf, 0, plainLen)
		|       ApplicationData :
				(* Пустая запись приложения законна (RFC 8446, 5.4):
				   передавать в поток нечего. *)
				IF plainLen > 0 THEN
					IF SELF.earlyPhase THEN
						INC(SELF.earlyBytes, plainLen);
						IF SELF.earlyBytes > SELF.earlyLimit THEN
							SELF.SendError(UnexpectedMessage);
							RETURN
						END
					END;
					IF SELF.push THEN
						SELF.sink.Plain(SELF.inbuf, 0, plainLen)
					ELSE
						SELF.appDataWriter.Bytes(SELF.inbuf, 0, plainLen);
						SELF.appDataWriter.Update
					END
				END
		|       Alert :
				IF plainLen # 2 THEN
					SELF.SendError(DecodeError);
					RETURN
				END;
				SELF.ReceiveAlert(SELF.inbuf, 0, plainLen)
		ELSE
			SELF.SendError(UnexpectedMessage)
		END
	END ReceiveRecord13;

	PROCEDURE (SELF: Connection) PlainAvailable* (): AO.SIZE, NEW;
	(** Сколько расшифрованных байтов приложения уже лежит в очереди (Receive их отдаст без ожидания). *)
	BEGIN
		IF SELF.push THEN RETURN 0 END;
		RETURN SELF.applicationDataPipe.Available()
	END PlainAvailable;

	PROCEDURE (SELF: Connection) ReceiveRecord , NEW;
		VAR
			macInput: ARRAY 13 OF SHORTCHAR;
			verify: ARRAY 32 OF SHORTCHAR;
			i, padd, len, type, macSize, major, minor, ofs, length, bs: AO.SIZE;
			badRecordMac: BOOLEAN;
			additionalData: ARRAY 13 OF SHORTCHAR;
			tag: ARRAY 16 OF SHORTCHAR;
			seq, explicit: ARRAY 8 OF SHORTCHAR;
	BEGIN
		badRecordMac := FALSE;
		len := 0;
		type := 0;
		macSize := 0;
		major := 0;
		minor := 0;
		ofs := 0;
		length := 0;
		type := ORD(SELF.in.Get());
		IF SELF.in.res # Streams.Ok THEN
			SELF.Close;
			RETURN
		END;
		IF type = 128 THEN
			(* SSLv2 ClientHello не поддерживаем: непроверенный разбор
			   старого формата — лишняя поверхность атаки. *)
			SELF.SendError(ProtocolVersion);
			RETURN
		END;
		major := ORD(SELF.in.Get());
		minor := ORD(SELF.in.Get());
		len := 256 * ORD(SELF.in.Get()) + ORD(SELF.in.Get());
		IF SELF.in.res # Streams.Ok THEN
			SELF.Close;
			RETURN
		END;
		IF (major < 3) OR (minor < 1) OR (major > ORD(SELF.version[0])) OR (minor > ORD(SELF.version[1])) THEN
			SELF.SendError(ProtocolVersion);
			RETURN
		END;
		IF (len > MaxCiphertextLength) OR (len > LEN(SELF.inbuf)) THEN
			SELF.SendError(RecordOverflow);
			RETURN
		END;
		SELF.in.Bytes(SELF.inbuf, 0, len, length);
		IF (SELF.in.res # Streams.Ok) OR (length # len) THEN
			IF Trace THEN
				StdLog.String("Can't read record: supposed to read:");
				StdLog.Int(len);
				StdLog.String(" read: ");
				StdLog.Int(length)
			END;
			SELF.Close;
			RETURN
		END;
		(* CCS в 1.3 разбирает ReceiveRecord13: он проверяет RFC 8446, 5.
		   До первого ClientHello tls13 ещё не выставлен, и CCS проходит
		   обычный путь 1.2, где состояние AwaitClientHello отвергает его
		   как unexpected_message. *)
		IF (type = ChangeCipherSpec) & (SELF.tls13 OR SELF.hs.hrrSeen) THEN
			SELF.ReceiveRecord13(type, len);
			RETURN
		END;
		IF (type < 20) OR (type > 23) THEN
			RETURN
		END;
		IF SELF.tls13 THEN
			IF SELF.readAEAD # NIL THEN
				SELF.ReceiveRecord13(type, len);
				RETURN
			END;
			IF (type # Handshake) & (type # Alert) & (type # ChangeCipherSpec) THEN
				SELF.SendError(UnexpectedMessage);
				RETURN
			END
		END;
		SELF.currentReadState.recordSeq.Inc();
		IF (SELF.currentReadState.cipher # NIL) & (SELF.currentReadState.aead = NIL) THEN
			bs := SELF.currentReadState.cipher.blockSize;
			IF (bs > 1) & ((len < bs) OR (len MOD bs # 0)) THEN
				SELF.SendError(BadRecordMac);
				RETURN
			END;
			SELF.currentReadState.cipher.Decrypt(SELF.inbuf, 0, len);
			IF (minor >= 2) & (bs > 1) THEN
				IF len <= bs THEN
					SELF.SendError(BadRecordMac);
					RETURN
				END;
				ofs := bs;
				DEC(len, bs)
			END;
			IF bs > 1 THEN
				IF len < 1 THEN
					SELF.SendError(BadRecordMac);
					RETURN
				END;
				padd := ORD(SELF.inbuf[ofs + len - 1]);
				IF padd + 1 > len THEN
					badRecordMac := TRUE
				ELSE
					FOR i := 0 TO padd DO
						IF ORD(SELF.inbuf[ofs + len - 1 - i]) # padd THEN
							badRecordMac := TRUE
						END
					END;
					DEC(len, padd + 1)
				END
			END
		END;
		IF SELF.currentReadState.aead # NIL THEN
			IF len < SELF.currentReadState.aead.tagLen + SELF.currentReadState.aead.explicitLen THEN
				SELF.SendError(BadRecordMac);
				RETURN
			END;
			DEC(len, SELF.currentReadState.aead.tagLen);
			FOR i := 0 TO SELF.currentReadState.aead.tagLen - 1 DO
				tag[i] := SELF.inbuf[ofs + len + i]
			END;
			FOR i := 0 TO SELF.currentReadState.aead.explicitLen - 1 DO
				explicit[i] := SELF.inbuf[ofs + i]
			END;
			DEC(len, SELF.currentReadState.aead.explicitLen);
			INC(ofs, SELF.currentReadState.aead.explicitLen);
			SELF.currentReadState.recordSeq.GetBytes(seq, 0);
			SELF.currentReadState.recordSeq.GetBytes(additionalData, 0);
			additionalData[8] := SHORT(CHR(type));
			additionalData[9] := SHORT(CHR(major));
			additionalData[10] := SHORT(CHR(minor));
			additionalData[11] := SHORT(CHR(len DIV 256));
			additionalData[12] := SHORT(CHR(len));
			IF ~SELF.currentReadState.aead.Open(SELF.inbuf, ofs, len,
					additionalData, LEN(additionalData), seq, explicit, tag,
					SELF.inbuf, ofs) THEN
				badRecordMac := TRUE
			END
		END;
		IF (SELF.currentReadState.mac # NIL) & (SELF.currentReadState.aead = NIL) THEN
			macSize := SELF.currentReadState.mac.size;
			IF (len < macSize) OR badRecordMac THEN
				badRecordMac := TRUE;
				macSize := 0
			ELSE
				DEC(len, macSize)
			END;
			IF ~badRecordMac THEN
				SELF.currentReadState.recordSeq.GetBytes(macInput, 0);
				macInput[8] := SHORT(CHR(type));
				macInput[9] := SHORT(CHR(major));
				macInput[10] := SHORT(CHR(minor));
				macInput[11] := SHORT(CHR(len DIV 256));
				macInput[12] := SHORT(CHR(len));
				SELF.currentReadState.mac.Initialize(SELF.currentReadState.macSecret, macSize);
				SELF.currentReadState.mac.Update(macInput, 0, 13);
				SELF.currentReadState.mac.Update(SELF.inbuf, ofs, len);
				SELF.currentReadState.mac.GetMac(verify, 0);
				IF ~U.EqualBytesCT(SELF.inbuf, verify, ofs + len, 0, macSize) THEN
					badRecordMac := TRUE
				END
			END
		END;
		IF badRecordMac THEN
			SELF.SendError(BadRecordMac);
			RETURN
		END;
		CASE type OF
			Handshake :
				SELF.ReceiveHandshake(SELF.inbuf, ofs, len)
		|       ApplicationData :
				IF SELF.push THEN
					SELF.sink.Plain(SELF.inbuf, ofs, len)
				ELSE
					SELF.appDataWriter.Bytes(SELF.inbuf, ofs, len);
					SELF.appDataWriter.Update
				END
		|       Alert :
				IF len # 2 THEN
					SELF.SendError(DecodeError);
					RETURN
				END;
				SELF.ReceiveAlert(SELF.inbuf, ofs, len)
		|       ChangeCipherSpec :
				IF len # 1 THEN
					SELF.SendError(DecodeError);
					RETURN
				END;
				SELF.Transition(SELF.inbuf, ChangeCipherSpec, 0, ofs, len)
		ELSE
			SELF.SendError(UnexpectedMessage);
			RETURN
		END
		END ReceiveRecord;

	PROCEDURE (SELF: Connection) ProcessRecord* , NEW;
	(** Разобрать одну запись из входного потока; для автомата (CryptoTLSPush) звать, только когда запись
		целиком в потоке: чтение тогда не блокируется. *)
	BEGIN
		SELF.ReceiveRecord
	END ProcessRecord;

	PROCEDURE (SELF: Connection) StartHandshake , NEW;

	BEGIN

		Streams.OpenReader(SELF.in, SELF.conn.receiver);
		Streams.OpenWriter(SELF.out, SELF.conn.sender);
		SELF.SetState((*WARN CONV CAST*)SHORT(ClientHandshake));
		SELF.handshakeState := GenerateClientHello;
		SELF.Transition(SELF.outbuf, Handshake, 0, 0, 0)
	END StartHandshake;

	PROCEDURE GetConnection* (): Connection;
		VAR
			con: Connection;


	BEGIN
		NEW(con); con.Init();
		RETURN con
	END GetConnection;

	PROCEDURE (SELF: Connection) TrimHandshake* , NEW;
	(** После рукопожатия: отпустить то, что нужно только ему (запись транскрипта — килобайты на соединение). *)
	BEGIN
		SELF.NoteCnsa();
		(* Итоги согласования для NegotiatedSuite/NegotiatedGroup — до того, как состояние рукопожатия отпущено. *)
		IF SELF.hs # NIL THEN
			SELF.doneScheme := SELF.hs.negotiatedSigScheme;
			IF SELF.hs.pendingSecurityParameters # NIL THEN SELF.doneSuite := SELF.hs.pendingSecurityParameters.cipherSuite END;
			IF SELF.hs.group # NIL THEN SELF.doneGroup := SELF.hs.group.id END
		END;
		(* Транскрипт, хеши транскрипта, параметры и ожидающие состояния записи TLS 1.2, группа ECDHE, ранние ключи —
		   всё в hs. *)
		SELF.hs := NIL;
		IF SELF.tls13 & (SELF.session # NIL) THEN
			(* TLS 1.3: возобновления по идентификатору сессии нет; запись и таймер её срока не нужны. *)
			Services.RemoveAction(SELF.session.sessionInvalidator); SELF.session := NIL
		END;
		IF SELF.tls13 & (SELF.readAEAD # NIL) & (SELF.writeAEAD # NIL) THEN
			(* TLS 1.3: записи ведут AEAD эпохи приложения; состояния записи TLS 1.2 не читаются. *)
			SELF.currentWriteState := NIL; SELF.currentReadState := NIL
		END
	END TrimHandshake;

	PROCEDURE (SELF: Connection) StartPushClient* (IN name : ARRAY OF SHORTCHAR), NEW;
	(** Клиент автомата: после SetContext и SetConnection — имя сервера для SNI и проверки сертификата, ClientHello
		кладётся в транспорт сразу. *)
	BEGIN
		SELF.client := TRUE;
		SELF.SetServerName(name);
		SELF.SetState((*WARN CONV CAST*)SHORT(ClientHandshake));
		SELF.handshakeState := GenerateClientHello;
		SELF.Transition(SELF.outbuf, Handshake, 0, 0, 0)
	END StartPushClient;

	(* --- QUIC (RFC 9001, ADR 0132): рукопожатие TLS 1.3 без записей --- *)

	PROCEDURE (r: QuicRecv) Receive (VAR buf: ARRAY OF SHORTCHAR; ofs, size, min: AO.SIZE; VAR len: AO.SIZE; VAR res: INTEGER);
	BEGIN
		len := 0; res := Streams.EOF
	END Receive;

	PROCEDURE (w: QuicSend) Send (IN buf: ARRAY OF SHORTCHAR; ofs, len: AO.SIZE; propagate: BOOLEAN; VAR res: INTEGER);
	BEGIN
		res := Streams.Ok
	END Send;

	PROCEDURE NewQuic* (ctx: Context; client: BOOLEAN; IN name: ARRAY OF SHORTCHAR;
			IN params: ARRAY OF SHORTCHAR; plen: INTEGER): Connection;
	(** Соединение TLS 1.3 для QUIC: записей нет, сообщения рукопожатия идут через QuicFeed и QuicTake по уровням ключей
		(0 Initial, 1 Handshake, 2 1-RTT). params — свои quic_transport_parameters (plen байт). Клиент: ClientHello
		уже в очереди уровня 0; name — для SNI и проверки сертификата. *)
		VAR con: Connection; tcp: TCP.Connection; r: QuicRecv; w: QuicSend; i: INTEGER;
	BEGIN
		NEW(con); con.push := TRUE; con.Init();
		con.quic := TRUE; NEW(con.qs);
		NEW(con.qs.quicLocal, plen);
		FOR i := 0 TO plen - 1 DO con.qs.quicLocal[i] := params[i] END;
		NEW(tcp); tcp.Init();
		NEW(r); NEW(w);
		tcp.receiver := r; tcp.sender := w; tcp.state := TCP.Established;
		con.SetContext(ctx);
		con.SetConnection(tcp);
		IF client THEN con.StartPushClient(name) END;
		RETURN con
	END NewQuic;

	PROCEDURE (SELF: Connection) QuicFeed* (VAR data : ARRAY OF SHORTCHAR; ofs, len : AO.SIZE), NEW;
	(** Целые сообщения рукопожатия, принятые во CRYPTO-кадрах. Ответ — в очередях QuicTake, ошибка — State = Closed. *)
	BEGIN
		IF SELF.State() # TCP.Closed THEN SELF.ReceiveHandshake(data, ofs, len) END
	END QuicFeed;

	PROCEDURE (SELF: Connection) QuicPending* (level : INTEGER): INTEGER, NEW;
	BEGIN
		IF SELF.qs = NIL THEN RETURN 0 END;
		RETURN SELF.qs.quicLen[level]
	END QuicPending;

	PROCEDURE (SELF: Connection) QuicTake* (level : INTEGER; VAR buf : ARRAY OF SHORTCHAR; OUT n : INTEGER), NEW;
	(** Забрать накопленные сообщения уровня (не больше LEN(buf); остаток остаётся). *)
		VAR i, k : INTEGER;
	BEGIN
		n := SELF.qs.quicLen[level];
		IF n > LEN(buf) THEN n := SHORT(LEN(buf)) END;
		FOR i := 0 TO n - 1 DO buf[i] := SELF.qs.quicBuf[level][i] END;
		k := SELF.qs.quicLen[level] - n;
		FOR i := 0 TO k - 1 DO SELF.qs.quicBuf[level][i] := SELF.qs.quicBuf[level][n + i] END;
		SELF.qs.quicLen[level] := k
	END QuicTake;

	PROCEDURE (SELF: Connection) QuicSecret* (which : INTEGER; VAR s : ARRAY OF SHORTCHAR): INTEGER, NEW;
	(** Секрет трафика: 0 клиента Handshake, 1 сервера Handshake, 2 клиента 1-RTT, 3 сервера 1-RTT, 4 клиента 0-RTT. Длина
		или 0, если ещё не выведен (или после QuicTrim). *)
		VAR i, n : INTEGER;
	BEGIN
		IF (SELF.hs = NIL) OR (SELF.qs = NIL) OR ~(which IN SELF.qs.quicHave) THEN RETURN 0 END;
		n := SHORT(SELF.HashLen13());
		FOR i := 0 TO n - 1 DO
			CASE which OF
				0: s[i] := SELF.hs.clientHsSecret[i]
			| 1: s[i] := SELF.hs.serverHsSecret[i]
			| 2: s[i] := SELF.hs.clientAppSecret[i]
			| 3: s[i] := SELF.hs.serverAppSecret[i]
			| 4: s[i] := SELF.hs.earlyTraffic[i]
			END
		END;
		RETURN n
	END QuicSecret;

	PROCEDURE (SELF: Connection) QuicParams* (VAR buf : ARRAY OF SHORTCHAR): INTEGER, NEW;
	(** quic_transport_parameters второй стороны: длина; -1 — не прислала. *)
		VAR i : INTEGER;
	BEGIN
		IF (SELF.qs = NIL) OR (SELF.qs.quicPeer = NIL) THEN RETURN -1 END;
		IF LEN(SELF.qs.quicPeer^) > LEN(buf) THEN RETURN -1 END;
		FOR i := 0 TO SHORT(LEN(SELF.qs.quicPeer^)) - 1 DO buf[i] := SELF.qs.quicPeer[i] END;
		RETURN SHORT(LEN(SELF.qs.quicPeer^))
	END QuicParams;

	PROCEDURE (SELF: Connection) QuicEarlyContext* (IN ctx : ARRAY OF SHORTCHAR; n : INTEGER), NEW;
	(** Сервер, до первого QuicFeed: контекст ранних данных (параметры транспорта и приложения, от которых зависит 0-RTT).
		Отпечаток уходит в тикет; 0-RTT принимается только с тикетом того же отпечатка (RFC 9000, 7.4.1). *)
		VAR d : ARRAY 64 OF SHORTCHAR; dl : AO.SIZE; i : INTEGER;
	BEGIN
		IF (SELF.qs # NIL) & TranscriptHashWith("CryptoSHA256", ctx, n, d, dl) THEN
			FOR i := 0 TO EctxLen - 1 DO SELF.qs.quicEctx[i] := d[i] END
		END
	END QuicEarlyContext;

	PROCEDURE (SELF: Connection) QuicEarlyOffered* (): BOOLEAN, NEW;
	(** Клиент: ClientHello предложил 0-RTT (QuicSecret(4) готов, параметры сервера — QuicRemembered). *)
	BEGIN
		RETURN (SELF.hs # NIL) & SELF.hs.earlyOffered OR SELF.earlyAcc
	END QuicEarlyOffered;

	PROCEDURE (SELF: Connection) QuicEarlyAccepted* (): BOOLEAN, NEW;
	(** 0-RTT принят: у сервера — после ClientHello, у клиента — после EncryptedExtensions. *)
	BEGIN
		RETURN SELF.earlyAcc
	END QuicEarlyAccepted;

	PROCEDURE (SELF: Connection) QuicRemembered* (VAR buf : ARRAY OF SHORTCHAR): INTEGER, NEW;
	(** Клиент с 0-RTT: параметры транспорта сервера, запомненные с тикетом; длина или -1. *)
		VAR i : INTEGER;
	BEGIN
		IF (SELF.qs = NIL) OR (SELF.qs.quicRemembered = NIL) OR (LEN(SELF.qs.quicRemembered^) > LEN(buf)) THEN RETURN -1 END;
		FOR i := 0 TO LEN(SELF.qs.quicRemembered^) - 1 DO buf[i] := SELF.qs.quicRemembered[i] END;
		RETURN LEN(SELF.qs.quicRemembered^)
	END QuicRemembered;

	PROCEDURE (SELF: Context) SetQuicEarly* (on : BOOLEAN), NEW;
	(** Клиент QUIC: предлагать 0-RTT по тикету, если сервер разрешил (max_early_data_size = 0xffffffff). *)
	BEGIN
		SELF.quicEarly := on
	END SetQuicEarly;

	PROCEDURE (SELF: Connection) QuicAlert* (): INTEGER, NEW;
	(** Код тревоги TLS, по которому рукопожатие оборвано (0 — не оборвано); QUIC закрывает соединение кодом 0x100 + код. *)
	BEGIN
		IF SELF.qs = NIL THEN RETURN 0 END;
		RETURN SELF.qs.quicAlert
	END QuicAlert;

	PROCEDURE (SELF: Connection) QuicComplete* (): BOOLEAN, NEW;
	BEGIN
		RETURN SELF.State() = TCP.Established
	END QuicComplete;

	PROCEDURE (SELF: Connection) QuicSuite* (): INTEGER, NEW;
	(** Согласованный набор (после выбора сервером; 0 — ещё нет). *)
	BEGIN
		RETURN SHORT(SELF.Suite())
	END QuicSuite;

	PROCEDURE (SELF: Connection) QuicTrim* , NEW;
	(** После вывода всех секретов: отпустить состояние рукопожатия. *)
	BEGIN
		SELF.TrimHandshake
	END QuicTrim;

	PROCEDURE SuiteInfo* (suite : INTEGER; OUT hash : ARRAY OF SHORTCHAR; OUT keyLen : INTEGER);
	(** Хеш и длина ключа набора TLS 1.3 (для ключей пакетов QUIC). *)
	BEGIN
		TLS13HashName(suite, hash); keyLen := SHORT(TLS13KeyLen(suite))
	END SuiteInfo;

	PROCEDURE GetPushConnection* (sink: PlainSink): Connection;
		(** Соединение для автомата (CryptoTLSPush): без трубы открытого текста, буферы записи общие на процесс
			(запись разбирается и отправляется за один вызов), открытый текст — в sink.Plain. *)
		VAR con: Connection;
	BEGIN
		NEW(con); con.push := TRUE; con.sink := sink; con.Init();
		RETURN con
	END GetPushConnection;

	PROCEDURE (SELF: Context) SetPqHybrid* (on : BOOLEAN), NEW;
	(** Гибрид X25519MLKEM768 (постквантовый обмен ключами TLS 1.3, ML-KEM-768 вместе с X25519): по умолчанию включён и
		предпочитается; клиент предлагает его первым, сервер выбирает при предложении клиента. Выключение возвращает
		прежний набор групп. *)
	BEGIN
		SELF.noPqHybrid := ~on
	END SetPqHybrid;

	PROCEDURE (SELF: Context) SetCnsa* (on : BOOLEAN), NEW;
	(** Режим CNSA (ADR 0082): только TLS 1.3, набор TLS_AES_256_GCM_SHA384, обмен ключами SecP384r1MLKEM1024 или MLKEM1024
		(ML-KEM-1024), подписи ECDSA P-384 и RSA-PSS с SHA-384 при ключе от 3072 бит. Остальное отвергается: клиент не
		предлагает, сервер не выбирает, а чужой выбор (набор, группа, схема, ключ сертификата) обрывает рукопожатие.
		Вызывать до использования контекста; выключение возвращает общую политику по умолчанию. *)
		VAR p : Policy; s : ARRAY 1 OF AO.SIGNED32;
	BEGIN
		IF on THEN
			NEW(p); p.Init();
			s[0] := TLS_AES_256_GCM_SHA384;
			p.SetCipherSuites(s, 1);
			p.SetVersion(1, 3);
			p.cnsa := TRUE;
			SELF.policy := p
		ELSE
			SELF.policy := defaultCipherPolicy
		END
	END SetCnsa;

	PROCEDURE NewContext* (): Context;
		VAR
			ctx: Context;
	BEGIN
		NEW(ctx);
		ctx.Init(defaultCipherPolicy);
		RETURN ctx
	END NewContext;

	PROCEDURE SystemContext* (): Context;
	(** Контекст клиента с корнями системного хранилища (/etc/ssl/certs/ca-certificates.crt,
		затем пути RHEL и BSD); один на процесс, строится при первом вызове. Корни не найдены —
		контекст без корней (все сертификаты отвергаются). *)
		VAR ok : BOOLEAN;
	BEGIN
		IF systemCtx = NIL THEN
			systemCtx := NewContext();
			ok := systemCtx.AddTrustedFile("/etc/ssl/certs/ca-certificates.crt");
			IF ~ok THEN ok := systemCtx.AddTrustedFile("/etc/pki/tls/certs/ca-bundle.crt") END;
			IF ~ok THEN ok := systemCtx.AddTrustedFile("/etc/ssl/cert.pem") END
		END;
		RETURN systemCtx
	END SystemContext;

	PROCEDURE GetServerConnection* (IN certificate, pHex, qHex, eHex : ARRAY OF SHORTCHAR; pLen, qLen, eLen : AO.SIGNED32): Connection;
		VAR
			con: Connection;
			ctx: Context;


	BEGIN
		NEW(ctx); ctx.Init(defaultCipherPolicy);
		IF ctx.LoadRsaCertificate(certificate) # Ok THEN
			RETURN NIL
		END;
		ctx.LoadRsaPrivateKey(pHex, qHex, eHex, SHORT(pLen), SHORT(qLen), SHORT(eLen));
		NEW(con);
		con.SetContext(ctx);
		RETURN con
	END GetServerConnection;

	PROCEDURE DefaultSuites* (VAR suites : ARRAY OF AO.SIGNED32; VAR n : AO.SIZE);
		VAR i : AO.SIZE;
	BEGIN
		n := defaultCipherPolicy.nofCipherSuites;
		IF n > LEN(suites) THEN n := LEN(suites) END;
		FOR i := 0 TO n - 1 DO
			suites[i] := defaultCipherPolicy.cipherSuites[i]
		END
	END DefaultSuites;

	PROCEDURE InitDefaults ;
		VAR
			defaultSuites: ARRAY DefaultSuitesNbr OF AO.SIGNED32;
	BEGIN
		(* По умолчанию: TLS 1.3, затем TLS 1.2 только ECDHE+AEAD. CBC,
		   3DES, RC4, NULL и RSA key transport остаются в коде, но
		   включаются лишь явным SetCipherSuites. *)
		defaultSuites[0] := TLS_AES_256_GCM_SHA384;
		defaultSuites[1] := TLS_CHACHA20_POLY1305_SHA256;
		defaultSuites[2] := TLS_AES_128_GCM_SHA256;
		defaultSuites[3] := TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384;
		defaultSuites[4] := TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384;
		defaultSuites[5] := TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256;
		defaultSuites[6] := TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256;
		defaultSuites[7] := TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256;
		defaultSuites[8] := TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256;
		NEW(defaultCipherPolicy);defaultCipherPolicy.Init();
		defaultCipherPolicy.SetCipherSuites(defaultSuites, DefaultSuitesNbr);
		defaultCipherPolicy.SetVersion(1, 3);
		AppBufferSize := 1024 * 1024
	END InitDefaults;

	PROCEDURE (SELF: Connection) Accept* (VAR client : TCP.Connection; VAR res : INTEGER);
		VAR
			newTLSConn: Connection;
			newTCPConn: TCP.Connection;
			deadline : LONGINT; saved : INTEGER;

	BEGIN
		res := (-1);
		IF SELF.State() # TCP.Listen THEN
			RETURN
		END;
		IF SELF.conn = NIL THEN
			RETURN
		END;
		NEW(newTCPConn);
		newTCPConn.Init();
		(* чтения рукопожатия — не дольше срока рукопожатия, потом прежний предел чтения *)
		saved := SELF.conn.timeoutSeconds;
		IF SELF.context.handshakeMs > 0 THEN
			SELF.conn.timeoutSeconds := SHORT((SELF.context.handshakeMs + 999) DIV 1000)
		END;
		SELF.conn.Accept(newTCPConn, res);
		SELF.conn.timeoutSeconds := saved;
		IF res # TCP.Ok THEN
			res := (-1);
			RETURN
		END;
		NEW(newTLSConn);
		newTLSConn.Init();
		newTLSConn.SetContext(SELF.context);
		newTLSConn.SetConnection(newTCPConn);
		(* Рукопожатие сервера ведём до конца: клиент уже подключён; общий срок — Context.SetHandshakeTimeout. *)
		deadline := Services.Ticks() + SELF.context.handshakeMs * Services.resolution DIV 1000;
		REPEAT
			newTLSConn.ReceiveRecord
		UNTIL (newTLSConn.State() = TCP.Established) OR (newTLSConn.State() = TCP.Closed)
			OR ((SELF.context.handshakeMs > 0) & (Services.Ticks() > deadline));
		IF newTLSConn.State() = TCP.Established THEN
			newTCPConn.SetReadTimeout(saved)
		ELSIF newTLSConn.State() # TCP.Closed THEN
			newTLSConn.Close	(* срок вышел *)
		END;
		IF newTLSConn.State() # TCP.Established THEN
			res := (-2);	(* TCP-клиент был, рукопожатие не удалось *)
			RETURN
		END;
		client := newTLSConn;
		res := Ok
	END Accept;

	PROCEDURE (SELF: Connection) Open* (llocalAdr, remoteAdr: ARRAY OF CHAR;  VAR res : INTEGER);
			VAR cr : ConnectionReceiver;
					cs : ConnectionSender;
					i : INTEGER;
	BEGIN
		ASSERT(SELF.conn = NIL);
		IF SELF.context = NIL THEN
			SELF.SetDefaultPolicy
		END;
		SELF.client := (LEN(remoteAdr) > 0) & (remoteAdr[0] # 0X);
		NEW(SELF.conn);SELF.conn.Init();
		SELF.conn.Open(llocalAdr, remoteAdr, res);
		IF res # TCP.Ok THEN
						SELF.Close;
			RETURN
		END;
				SELF.remoteAdr := SELF.conn.remoteAdr;
				
				IF ~SELF.serverNameSet THEN
					i := 0;
					WHILE (i < LEN(remoteAdr)) & (i < 255) & (remoteAdr[i] # ':') & (remoteAdr[i] # 0X) DO INC(i) END;
					NEW(SELF.serverName, i + 1);
					i := 0;
					WHILE i < LEN(SELF.serverName^) - 1 DO
						SELF.serverName[i] := SHORT(remoteAdr[i]);
						INC(i)
					END;
					SELF.serverName[i] := 0X
				END;
				StdLog.String("Server name:");StdLog.String(LONG(SELF.serverName^));
				StdLog.Ln;
				
				NEW(cr);cr.conn := SELF; SELF.receiver := cr;
				NEW(cs);cs.conn := SELF; SELF.sender := cs;
		SELF.SetState(SELF.conn.state);
		res := Ok;
		IF SELF.client THEN
			SELF.Connect
		END;
		ASSERT(SELF.conn # NIL);
				IF SELF.client THEN
					SELF.StartHandshake;
					
					REPEAT
						SELF.ReceiveRecord
					UNTIL (SELF.State() = TCP.Established) OR (SELF.State() = TCP.Closed);
				ELSE
					(* TODO *)
					IF SELF.State() # TCP.Listen THEN
						(* listen for incoming messages *)
						REPEAT
							SELF.ReceiveRecord( )
						UNTIL (SELF.State() = TCP.Closed) OR (SELF.in.res # Streams.Ok);
						SELF.Close();
					END;
				END
	END Open;

		PROCEDURE (SELF: AsyncWriter) Do* () : BOOLEAN;
		BEGIN

			IF (SELF.conn.State() = TCP.Closed) OR (SELF.conn.in.res # Streams.Ok)THEN
				SELF.conn.Close;
				RETURN FALSE;
			ELSE
				SELF.conn.ReceiveRecord;
				RETURN TRUE;
			END
		END Do;
		
		PROCEDURE (SELF:SessionInvalidator) Do;
		BEGIN
			IF Trace THEN
				StdLog.String("TLS session.Invalidate"); StdLog.Ln;
			END;
			SELF.session.Invalidate;
		END Do;


BEGIN
	InitDefaults
END CryptoTLS.
(*
 .\openssl.exe s_client -cipher 'ECDHE-RSA-AES128-GCM-SHA256' -connect www.microsoft.com:443 -tls1_2


 .\openssl.exe req -x509 -newkey rsa:2048 -keyout key.pem -out cert.pem -days 365 -nodes
 .\openssl.exe s_server -key key.pem -cert cert.pem -accept 44330 -www -cipher 'ECDHE-RSA-AES128-GCM-SHA256' -tls1_2

https://www.ssllabs.com/ssltest/index.html

https://tls.dxdt.ru/tls.html#logic







*)
