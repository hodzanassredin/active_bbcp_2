MODULE WebQuic;
(** QUIC версии 1 (RFC 9000, 9001, 9002), сторона сервера и клиента, без сокетов и без часов: ввод — датаграммы
	(Recv), вывод — датаграммы (Send), время — аргумент now в миллисекундах; ближайший срок — NextTimer, обработка —
	OnTimer. Сокет, опрос и часы — WebQuicUdp; так обмен проверяется в памяти с детерминированными потерями.

	Рукопожатие TLS 1.3 ведёт CryptoTLS (CryptoTLS.NewQuic: без записей, сообщения по уровням ключей через
	CRYPTO-кадры), защиту пакетов — WebQuicCrypto. Приложение — объект App: Recv зовёт Opened, Readable, Writable,
	Closed; данные потоков читает Read, пишет Write (принимает не больше места буфера, остальное — после Writable).

	Что есть. Пространства номеров Initial, Handshake, 1-RTT, свои ключи у каждого; кадры PADDING, PING, ACK, CRYPTO,
	STREAM, RESET_STREAM, STOP_SENDING, MAX_DATA, MAX_STREAM_DATA, MAX_STREAMS, *_BLOCKED, NEW_CONNECTION_ID (принимается,
	лишние идентификаторы не используются), RETIRE_CONNECTION_ID, PATH_CHALLENGE/RESPONSE, CONNECTION_CLOSE, HANDSHAKE_DONE,
	NEW_TOKEN (игнорируется); управление потоком соединения и потоков (окна обновляются по мере чтения); подтверждения
	(ACK с отсрочкой по max_ack_delay, сразу при Initial/Handshake и при пропуске номера); обнаружение потерь и PTO по RFC 9002
	(порог 3 пакета и 9/8 RTT, PTO с экспоненциальным ростом, зонды), управление перегрузкой NewReno; защита от усиления
	(3 × принятого до проверки адреса); Retry с токеном (HMAC) на сервере и обработка Retry у клиента; Version Negotiation.
	Закрытие: CONNECTION_CLOSE, состояния closing/draining, тихое закрытие по простою.

	Обновление ключей 1-RTT (RFC 9001, 6; ADR 0145): UpdateKeys или само после Config.keyUpdate пакетов фазы; ответ на
	обновление второй стороны; прошлые ключи приёма живут 3 × PTO для опоздавших пакетов.

	Миграция (RFC 9000, 9; ADR 0145): обе стороны выдают по два запасных идентификатора (NEW_CONNECTION_ID), отзывают
	(RETIRE_CONNECTION_ID); сервер переходит на новый адрес второй стороны по наибольшему незондирующему пакету, проверяет
	путь PATH_CHALLENGE/RESPONSE (до проверки — не больше трёх принятых, окно и RTT сначала), при неудаче возвращается;
	на зонд с чужого адреса отвечает туда же. Клиент: Migrate (новый идентификатор сервера и PING), ProbePath. Адрес
	получателя датаграммы — dest после Send.

	Stateless reset (RFC 9000, 10.3; ADR 0186): токены своих идентификаторов — HMAC ключа конечной точки (Endpoint.SetKey —
	тот же ключ после перезапуска), нулевого — параметр stateless_reset_token сервера; конечная точка отвечает сбросом на
	короткий пакет к незнакомому идентификатору (короче вызвавшего, не короче 21 байта); соединение, получившее невскрываемый
	пакет с токеном второй стороны в хвосте, замолкает (draining, код -2, resetRecv).

	Предпочтительный адрес (RFC 9000, 9.6; ADR 0186): Config.prefAddr сервера — параметр preferred_address (IPv4, идентификатор
	номер 1 с токеном); конечная точка знает, на какой свой сокет пришла датаграмма (DatagramAt, local; Poll отдаёт local
	отправки), и отвечает с того же. Клиент после подтверждения рукопожатия проверяет путь к адресу (PATH_CHALLENGE с новым
	идентификатором) и по ответу с него переходит; без ответа — остаётся (prefState). Config.noMigration —
	disable_active_migration: клиент не мигрирует сам (Migrate — FALSE), кроме как после перехода на предпочтительный адрес.

	Подбор размера датаграммы (DPLPMTUD, RFC 9000, 14.3; RFC 8899; ADR 0185): после подтверждения рукопожатия — зонды
	PING+PADDING размера от Config.mtu (0 — 1452) и max_udp_payload_size второй стороны вниз, по одному в полёте; три потери
	размера — верхняя граница ниже, двоичный поиск до шага 16. Потеря зонда не уменьшает окно перегрузки. Три PTO подряд или пять
	потерь больших пакетов без подтверждённого большого при датаграмме больше 1200 — «чёрная дыра»: назад к 1200 и поиск
	ниже прежнего. Смена пути — с 1200 заново. Mtu — текущий.

	Пейсинг (RFC 9002, 7.7; ADR 0185): после первого замера RTT пакеты с данными идут не быстрее 5/4 × cwnd / srtt байт в мс
	(ведро на max(10 датаграмм, 2 мс скорости)); ждущий пейсинга — срок в NextTimer. ACK, зонды PTO и закрытие не ждут.

	Чего нет (ADR 0132): ECN, постоянной перегрузки, IPv6. Одна нить.

	RESET_STREAM_AT (draft-ietf-quic-reliable-stream-reset; ADR 0203): Config.resetAt объявляет параметр reset_stream_at (0x1D, как
	у aioquic 1.9) и разрешает приём кадра 0x24; ResetStreamAt — сброс, после которого первые rel байтов потока всё равно
	доставляются (шлются и повторяются); получатель отдаёт приложению данные до надёжного размера, Reset — после них.
	Export — экспортёр TLS 1.3 соединения.

	DATAGRAM (RFC 9221, ADR 0137): параметр max_datagram_frame_size (Config.dgram, 0 — выключено), кадры 0x30 и 0x31. Отправка —
	SendDatagram (копия в кольце на 32 места, без выделений; не повторяется при потере, идёт раньше потоков, учитывается в окне
	перегрузки); приём — кольцо на 32 места, App.Datagram зовётся после обработки пакета; кольцо полное — датаграмма
	отбрасывается (счётчик dgramDropped). *)

	IMPORT S := SYSTEM, W := WebQuicWire, C := WebQuicCrypto, CryptoTLS, CryptoFortunaRng, CryptoHMAC;

	CONST
		version* = 1;

		(** порчи, mutations *)
		mutNoTurn* = 0;	(** планировщик не смотрит порядок потоков (SetPriority): данные всех потоков по кругу *)
		mutNoPmtu* = 1;	(** зондов размера нет: датаграмма остаётся 1200 *)
		mutProbeCc* = 2;	(** потеря зонда размера уменьшает окно перегрузки *)
		mutNoBlackHole* = 3;	(** три PTO подряд не возвращают датаграмму к 1200 *)
		mutNoPace* = 4;	(** без пейсинга: всё окно сразу *)
		lvInit = 0; lvHs = 1; lvApp = 2;
		cidLen* = 8;
		minInitial = 1200;
		maxPktBuf = 2048;
		defMtu = 1452;						(* верх подбора по умолчанию: Ethernet 1500 без заголовков IPv6 и UDP *)
		mtuStep = 16;						(* поиск размера кончается, когда граница точнее *)
		mtuTries = 3;						(* потерь зонда одного размера до снижения границы (RFC 8899, MAX_PROBES) *)
		blackPto = 3;						(* PTO подряд, после которых датаграмма возвращается к 1200 *)
		blackLost = 5;						(* потерь пакетов больше 1200 подряд (без подтверждённого большого) — то же *)

		(* типы кадров *)
		fPadding = 0; fPing = 1; fAck = 2; fAckEcn = 3; fReset = 4; fStop = 5; fCrypto = 6; fToken = 7;
		fStream = 8;					(* 08..0f *)
		fMaxData = 10H; fMaxStreamData = 11H; fMaxStreamsBidi = 12H; fMaxStreamsUni = 13H;
		fDataBlocked = 14H; fStreamDataBlocked = 15H; fStreamsBlockedBidi = 16H; fStreamsBlockedUni = 17H;
		fNewCid = 18H; fRetireCid = 19H; fPathChallenge = 1AH; fPathResponse = 1BH; fCloseT = 1CH; fCloseA = 1DH;
		fHsDone = 1EH;
		fResetAt = 24H;						(* RESET_STREAM_AT (draft-ietf-quic-reliable-stream-reset) *)
		pResetAtId = 1DH;					(* параметр reset_stream_at (тот же номер, что у aioquic 1.9) *)
		fDgram = 30H; fDgramLen = 31H;			(* DATAGRAM (RFC 9221) *)

		(* коды ошибок транспорта *)
		eNone* = 0; eInternal* = 1; eRefused* = 2; eFlow* = 3; eStreamLimit* = 4; eStreamState* = 5; eFinalSize* = 6;
		eFrame* = 7; eParam* = 8; eCidLimit* = 9; eProto* = 10; eToken* = 11; eApp* = 12; eCryptoBuf* = 13;
		eCrypto* = 256;						(* 0x100 + тревога TLS *)

		(* состояния соединения *)
		stOpen = 0; stClosing = 1; stDraining = 2; stClosed = 3;

		(* отправленные кадры, что надо повторить *)
		kCrypto = 1; kStream = 2; kStreamFin = 3; kMaxData = 4; kMaxStream = 5; kMaxStreams = 6; kHsDone = 7;
		kReset = 8; kStop = 9; kPathChal = 10; kPing = 11; kNewCid = 12; kRetireCid = 13;
		maxCids = 4;							(* своих и чужих идентификаторов соединения в ходу *)
		liveCids = 3;							(* своих живых: нулевой и два выданных NEW_CONNECTION_ID *)
		maxItems = 14;

		initialRtt = 333;
		granularity = 1;
		dqSlots = 32; dqSlot = 1200;			(* кольца датаграмм: мест и байт на место *)
		maxDgramPayload = 1100;				(* наибольшее тело своей датаграммы: влезает в пакет с заголовком, ACK и тегом *)
		initCwnd = 12000;
		keyLimit = 4194304;					(* 2^22 пакетов на фазу: вдвое ниже предела конфиденциальности AES-GCM (RFC 9001, 6.6) *)
		minCwnd = 2400;
		resetMax = 43;						(* наибольший свой stateless reset *)

		(** порчи — только для тестов (mutations; ADR 0186) *)
		mutNoResetRecv* = 5;				(** сброс не узнаётся *)
		mutResetAnyTail* = 6;				(** любой невскрытый короткий пакет — сброс *)
		mutResetNotSmaller* = 7;			(** сброс не короче вызвавшего пакета *)
		mutNoResetParam* = 8;				(** сервер не шлёт stateless_reset_token *)
		mutResetRandTok* = 9;				(** токены NEW_CONNECTION_ID случайны, не от ключа *)
		mutPrefNoProbe* = 10;				(** переход на предпочтительный адрес без проверки пути *)
		mutPrefNoSwitch* = 11;				(** ответ с предпочтительного адреса не переводит *)
		mutPrefSameLocal* = 12;				(** ответ на зонд — с текущего сокета, не с того, куда пришёл *)
		mutIgnoreNoMig* = 13;				(** disable_active_migration не соблюдается *)
		mutNoMigAfterPref* = 14;				(** запрет миграции и после перехода на предпочтительный адрес *)
		mutResetAtEarly* = 15;				(** RESET_STREAM_AT: сброс виден приложению сразу, данные до надёжного размера не ждутся *)
		mutResetAtNoData* = 16;				(** RESET_STREAM_AT: данные до надёжного размера после сброса не шлются и не повторяются *)
		mutRequeueAcked* = 17;				(** потеря пакета снова ставит HANDSHAKE_DONE, NEW_CONNECTION_ID, RETIRE_CONNECTION_ID и пределы MAX_*, уже подтверждённые в другом пакете *)
		mutProbeAfterAck* = 18;				(** ACK нового пакета не отменяет зонды PTO, ещё не ушедшие *)
		mutKeepInitial* = 19;				(** сервер отбрасывает Initial, только если пакет Handshake пришёл до проверки адреса *)
		mutProbeNoAck* = 20;				(** зонд PTO без ACK, когда вторая сторона нашего последнего ACK не получила *)
		mutIdleNoPto* = 21;				(** срок простоя не растёт до трёх PTO *)
		mutPtoOldestAny* = 22;				(** PTO повторяет два самых старых пакета, даже если в них только ACK или зонд размера *)
		mutNoPersistent* = 23;				(** устойчивая перегрузка (RFC 9002, 7.6) не сбрасывает окно к минимуму *)
		mutAckAllRanges* = 24;				(** ACK несёт и диапазоны ниже подтверждённого второй стороной (RFC 9000, 13.2.4) *)
		mutAckNoPing* = 25;				(** пакет из одного ACK со многими диапазонами не получает PING раз в RTT *)
		pingRanges = 4;						(* диапазонов в ACK, с которых пакет из одного ACK получает PING (не чаще раза в RTT) *)

	TYPE
		Buf = POINTER TO ARRAY OF BYTE;
		Chars = POINTER TO ARRAY OF SHORTCHAR;

		(* идентификатор соединения с номером (RFC 9000, 5.1) *)
		Cid = RECORD
			id: ARRAY 20 OF BYTE; len: INTEGER;
			seq: LONGINT;
			live: BOOLEAN;						(* в ходу *)
			sent: BOOLEAN;						(* свой: NEW_CONNECTION_ID отправлен *)
			acked: BOOLEAN;						(* свой: NEW_CONNECTION_ID подтверждён — потеря другой копии его не повторяет *)
			tk: BOOLEAN;						(* чужой: токен известен *)
			tok: ARRAY 16 OF BYTE				(* stateless reset token *)
		END;

		(** Параметры соединения и пределы (RFC 9000, 18.2). *)
		Config* = RECORD
			maxData*: LONGINT;				(* initial_max_data *)
			streamData*: LONGINT;			(* initial_max_stream_data_* *)
			bidi*, uni*: LONGINT;			(* initial_max_streams_* *)
			idleMs*: LONGINT;				(* max_idle_timeout *)
			maxAckDelay*: LONGINT;			(* мс *)
			sendBuf*: INTEGER;				(* предел буфера отправки на поток, байт *)
			dgram*: INTEGER;					(* max_datagram_frame_size: наибольший кадр DATAGRAM, который принимаем; 0 — не принимаем *)
			keyUpdate*: LONGINT;				(* пакетов 1-RTT на фазу ключа, после чего ключи обновляются сами; 0 — keyLimit *)
			mtu*: INTEGER;					(* наибольшая датаграмма подбора (и наш max_udp_payload_size); 0 — 1452; 1200 — без подбора *)
			prefAddr*: LONGINT;				(* сервер: предпочтительный адрес IPv4 (preferred_address) в виде WebQuicServer.Peer; 0 — нет *)
			noMigration*: BOOLEAN;			(* сервер: disable_active_migration *)
			resetAt*: BOOLEAN				(* объявить reset_stream_at: принимаем RESET_STREAM_AT *)
		END;

		(** Поток: исходящая и входящая половины. Поля читает приложение через методы Conn. *)
		Stream* = POINTER TO RECORD
			id-: LONGINT;
			crypto: BOOLEAN;
			(* отправка *)
			sb: Buf; sbase, send: LONGINT;		(* sb[0] — смещение sbase; send — записано всего *)
			snext: LONGINT;					(* первое ещё не отправленное смещение *)
			sacked, slost: W.Ranges;
			finQ, finSent, finAcked, finLost: BOOLEAN;
			smax: LONGINT;					(* предел смещения от второй стороны *)
			resetQ, resetSent: BOOLEAN; resetCode: LONGINT;
			srel, sfinal: LONGINT;			(* RESET_STREAM_AT: надёжный размер (0 — простой RESET_STREAM) и конечный размер сброса *)
			resetAcked: BOOLEAN;				(* кадр сброса подтверждён *)
			stopped: BOOLEAN; stopCode: LONGINT;	(* вторая сторона прислала STOP_SENDING *)
			(* приём *)
			rb: Buf; rbase, rhigh: LONGINT;		(* rb[0] — смещение rbase; rhigh — наибольший принятый конец *)
			rrecv: W.Ranges;
			rfin: LONGINT;					(* конечный размер, -1 — неизвестен *)
			rmax: LONGINT;					(* предел, объявленный второй стороне *)
			rreset: BOOLEAN; rresetCode: LONGINT;
			rAt: BOOLEAN; rrel: LONGINT;		(* пришёл RESET_STREAM_AT: данные до rrel доставляются, сброс виден после них *)
			stopQ, stopSent: BOOLEAN; stopOut: LONGINT;
			notified: BOOLEAN;
			cap: INTEGER;					(* предел буфера отправки *)
			prio: INTEGER;					(* порядок отправки (SetPriority): 2 * срочность + инкрементальность; -1 — вне порядка *)
			needMsd: BOOLEAN;					(* надо объявить новый предел MAX_STREAM_DATA *)
			msdAcked: LONGINT;					(* наибольший подтверждённый второй стороной MAX_STREAM_DATA *)
			sdone, rdone: BOOLEAN				(* половины закончены *)
		END;

		(** Приложение. Вызовы идут из Recv/OnTimer на нити соединения. *)
		App* = POINTER TO ABSTRACT RECORD END;

		Sent = POINTER TO RECORD
			pn, time: LONGINT; size: INTEGER;
			elicit, inflight: BOOLEAN;
			zero: BOOLEAN;						(* пакет 0-RTT *)
			mtu: INTEGER;						(* зонд размера: длина датаграммы; 0 — не зонд *)
			ackL: LONGINT;						(* кадр ACK в пакете: наибольший подтверждённый им номер + 1; 0 — ACK нет *)
			ni: INTEGER;
			ik: ARRAY maxItems OF INTEGER;
			ia, ib, ic: ARRAY maxItems OF LONGINT
		END;
		SentArr = POINTER TO ARRAY OF Sent;

		Space = POINTER TO RECORD
			rx, tx: C.Keys;
			gone: BOOLEAN;						(* ключи отброшены *)
			nextPn, largestAcked, largestRecv, largestRecvTime: LONGINT;
			recvd: W.Ranges;
			ackPending, ackNow: BOOLEAN; ackDue: LONGINT; elicitSince: INTEGER;
			ackSeen: LONGINT;					(* вторая сторона получила наш ACK до этого номера (наибольший + 1; RFC 9000, 13.2.4) *)
			sent: SentArr; ns: INTEGER;
			lossTime, lastElicit: LONGINT;
			cr: Stream
		END;

		Conn* = POINTER TO RECORD
			client-: BOOLEAN;
			ep: Endpoint;						(* сервер: своя точка (счётчики 0-RTT); клиент — NIL *)
			cfg: Config;
			app*: App;
			peer*: LONGINT;
			state: INTEGER;
			now: LONGINT;
			scid, dcid, odcid, rcid, initCid: ARRAY 20 OF BYTE;
			dlen, olen, rlen, initLen: INTEGER;
			cidSet: BOOLEAN;						(* клиент принял идентификатор сервера из его пакета *)
			hasRetry: BOOLEAN;					(* клиент получил Retry / сервер отправил Retry *)
			token: Buf;
			sp: ARRAY 3 OF Space;
			tls: CryptoTLS.Connection;
			hsDone, confirmed, paramsOk, appKeysTx, appKeysRx, hsKeys, dropHs, idleArm: BOOLEAN;
			(* параметры второй стороны *)
			pMaxData, pBidiLocal, pBidiRemote, pUni: LONGINT; pMaxBidi, pMaxUni: LONGINT;
			pAckExp, pMaxAckDelay, pIdle: LONGINT;
			(* управление потоком соединения *)
			sentTotal, recvTotal, consumed, recvMax, sendMax: LONGINT;
			needMaxData: BOOLEAN;
			maxDataAcked: LONGINT;				(* наибольший подтверждённый MAX_DATA *)
			st: ARRAY 4 OF POINTER TO ARRAY OF Stream;
			cnt: ARRAY 4 OF LONGINT;			(* открыто потоков каждого вида (наибольший индекс + 1) *)
			inLimit: ARRAY 2 OF LONGINT;		(* сколько потоков вторая сторона может открыть *)
			closedIn: ARRAY 2 OF LONGINT;		(* закрытых потоков второй стороны *)
			peerLimit: ARRAY 2 OF LONGINT;		(* сколько потоков можем открыть мы *)
			needMaxStreams: ARRAY 2 OF BOOLEAN;
			maxStreamsAcked: ARRAY 2 OF LONGINT;	(* наибольший подтверждённый MAX_STREAMS каждого вида *)
			(* RTT и перегрузка *)
			latestRtt, srtt, rttvar, minRtt: LONGINT; hasRtt: BOOLEAN;
			rttFirst: LONGINT;					(* время первого замера RTT на пути: устойчивая перегрузка — по пакетам позже (RFC 9002, 7.6.2) *)
			persistent-: INTEGER;				(* сколько раз найдена устойчивая перегрузка *)
			ackFrames-, ackRanges-: LONGINT;	(* отправлено кадров ACK и диапазонов в них *)
			cwnd, ssthresh, inflight, recStart: LONGINT;
			ptoCount: INTEGER; lossTimer: LONGINT; probeLv, probes: INTEGER;
			idleMs, idleAt: LONGINT;
			bytesRecv, bytesSent: LONGINT; validated: BOOLEAN;
			closeCode: LONGINT; closeApp: BOOLEAN; closeQ, closeRemote: BOOLEAN; closeAt: LONGINT; closeFrame: LONGINT;
			closeReason: ARRAY 64 OF SHORTCHAR;
			hsDoneQ, hsDoneAcked: BOOLEAN;	(* HANDSHAKE_DONE ждёт отправки; подтверждён (потеря другой копии не повторяет) *)
			pathResp: ARRAY 8 OF BYTE; pathRespQ: BOOLEAN;
			writable: BOOLEAN;
			nready: INTEGER; ready: POINTER TO ARRAY OF LONGINT;
			opened: BOOLEAN;
			pDgram: LONGINT;					(* max_datagram_frame_size второй стороны; 0 — она датаграмм не принимает *)
			dsq, drq: Buf;						(* кольца отправки и приёма датаграмм: dqSlots мест по dqSlot байт, создаются при первом использовании *)
			dsLen, drLen: ARRAY dqSlots OF INTEGER;
			dsHead, dsCount, drHead, drCount: INTEGER;
			dgramDropped-: LONGINT;			(* принятых датаграмм отброшено: кольцо приёма полно *)
			errText-: ARRAY 96 OF SHORTCHAR;
			(* обновление ключей 1-RTT (RFC 9001, 6): фазы отправки и приёма, ключи следующей и прошлой фазы приёма *)
			txPhase-, rxPhase-: INTEGER;
			rxNext, rxPrev: C.Keys;
			prevUntil: LONGINT;				(* прошлые ключи приёма годны до этого срока (3 × PTO после смены) *)
			phaseStart: LONGINT;				(* первый номер, отправленный в текущей фазе; -1 — ещё не отправляли *)
			rxPhaseStart: LONGINT;			(* первый номер, принятый в текущей фазе приёма *)
			phasePkts: LONGINT;				(* отправлено пакетов 1-RTT в текущей фазе *)
			keyUpdates-: INTEGER;				(* сколько раз сменилась фаза отправки *)
			(* идентификаторы и миграция (RFC 9000, 5.1, 8.2, 9) *)
			own, pc: ARRAY maxCids OF Cid;		(* свои выданные и полученные от второй стороны *)
			ownNext: LONGINT;					(* номер следующего своего *)
			pcSeq: LONGINT;					(* номер текущего DCID (из pc) *)
			pAcl: LONGINT;						(* active_connection_id_limit второй стороны *)
			retireQ: ARRAY 8 OF LONGINT; nRetire: INTEGER;
			retAcked: ARRAY 8 OF LONGINT; nRetAcked: INTEGER;	(* подтверждённые RETIRE_CONNECTION_ID: последние номера, кольцо *)
			retireSent-: INTEGER;				(* сколько кадров RETIRE_CONNECTION_ID отправлено *)
			from: LONGINT;						(* адрес обрабатываемой датаграммы *)
			nonProbe, largest: BOOLEAN;		(* пакет: есть кадры кроме зондирующих; номер — наибольший *)
			pktSeq, peerSeq: LONGINT;			(* номер своего идентификатора в пакете и в последнем наибольшем *)
			chal: ARRAY 8 OF BYTE; chalQ, chalPad: BOOLEAN;
			validating-: BOOLEAN;				(* новый путь ещё не проверен *)
			chalAt: LONGINT;					(* срок проверки пути *)
			prevPeer: LONGINT;					(* прежний проверенный адрес *)
			pathRecv, pathSent: LONGINT;		(* байты на непроверенном пути: предел 3x *)
			respTo: LONGINT; respLen: INTEGER; respOnly: BOOLEAN;	(* PATH_RESPONSE на адрес зонда *)
			pingQ: BOOLEAN;
			dest-: LONGINT;					(* адрес получателя последней датаграммы Send *)
			migrations-: INTEGER;				(* сколько раз сменился адрес второй стороны *)
			pathOk-: BOOLEAN;					(* последний PATH_CHALLENGE подтверждён *)
			moveCand: BOOLEAN;					(* в датаграмме был наибольший незондирующий пакет 1-RTT *)
			fromLen: INTEGER;					(* длина обрабатываемой датаграммы *)
			(* 0-RTT (RFC 9001, 4.6; ADR 0145) *)
			zTx, zRx: C.Keys;					(* ключи 0-RTT: клиента на отправку, сервера на приём *)
			zeroOn: BOOLEAN;					(* клиент шлёт 0-RTT (до ключей 1-RTT) *)
			zeroPkt, inZero: BOOLEAN;			(* строится / разбирается пакет 0-RTT *)
			zeroPkts-: INTEGER;				(* сервер: принято пакетов 0-RTT; клиент: отправлено *)
			zeroLost: BOOLEAN;					(* клиент: сервер отверг 0-RTT — его пакеты считать потерянными *)
			(* подбор размера датаграммы (RFC 8899) и пейсинг (RFC 9002, 7.7); ADR 0185 *)
			mtu-: INTEGER;						(* наибольшая своя датаграмма сейчас *)
			pMaxUdp: LONGINT;					(* max_udp_payload_size второй стороны *)
			mtuState: INTEGER;					(* 0 — поиск не начат, 1 — идёт, 2 — кончен *)
			mtuLo, mtuHi, mtuTry, mtuFails: INTEGER;	(* проверенный размер, граница сверху, размер зонда, его потерь *)
			mtuWait, mtuPkt: BOOLEAN;			(* зонд в полёте; строится зонд *)
			mtuProbes-: INTEGER;				(* отправлено зондов размера *)
			bigLost: INTEGER;					(* потеряно пакетов больше 1200 с последнего подтверждённого такого *)
			paceTok, paceT, paceAt: LONGINT;	(* байт в ведре, время пополнения, срок, к которому ведро наполнится; -1 — не ждём *)
			paced: BOOLEAN;						(* в этой Send данные ждут пейсинга *)
			(* stateless reset, предпочтительный адрес, свой сокет (RFC 9000, 10.3, 9.6; ADR 0186) *)
			rkey: ARRAY 32 OF SHORTCHAR; hasKey: BOOLEAN;	(* ключ токенов сброса (сервер — ключ конечной точки) *)
			srTok0: ARRAY 16 OF BYTE; srHave0: BOOLEAN;	(* клиент: stateless_reset_token сервера *)
			undec: BOOLEAN;					(* в датаграмме короткий пакет, который не вскрылся *)
			resetRecv-: BOOLEAN;				(* соединение закрыто принятым stateless reset *)
			pNoMig-: BOOLEAN;
			pResetAt-: BOOLEAN;				(* вторая сторона объявила reset_stream_at: можно ResetStreamAt *)					(* вторая сторона прислала disable_active_migration *)
			prefAddr-: LONGINT;				(* клиент: предпочтительный адрес сервера; 0 — нет *)
			prefCid: Cid;
			prefState-: INTEGER;				(* 0 — нет, 1 — ждёт подтверждения рукопожатия, 2 — проверка пути, 3 — перешли, 4 — не вышло *)
			prefChalQ: BOOLEAN;				(* зонд на предпочтительный адрес ждёт отправки *)
			chalOnly: BOOLEAN;					(* строится зонд: только PATH_CHALLENGE и PADDING *)
			lcl-: INTEGER;						(* сервер: свой сокет текущего пути (Endpoint.DatagramAt) *)
			lclIn, respLcl: INTEGER;			(* сокет обрабатываемой датаграммы; сокет, на который пришёл PATH_CHALLENGE *)
			destLcl-: INTEGER					(* сокет отправки последней датаграммы Send *)
		END;

		(** Приёмщик: даёт новому соединению приложение (c.app := ...) до первого вызова. *)
		Acceptor* = POINTER TO ABSTRACT RECORD END;

		Endpoint* = POINTER TO RECORD
			cfg*: Config;
			ctx: CryptoTLS.Context;
			acc: Acceptor;
			retry*: BOOLEAN;				(* требовать Retry (проверка адреса) до создания соединения *)
			key: ARRAY 32 OF SHORTCHAR;
			conns: POINTER TO ARRAY OF Conn; n: INTEGER;
			rr: INTEGER;
			sq: ARRAY 8 OF Buf; sqTo: ARRAY 8 OF LONGINT; sqLcl: ARRAY 8 OF INTEGER; nsq: INTEGER;
			local-: INTEGER;					(* свой сокет датаграммы последнего Poll *)
			accepted-, dropped-, retries-, vneg-, resets-: LONGINT;
			early-, earlyPkts-: LONGINT		(* рукопожатий с принятым 0-RTT и разобранных в них пакетов 0-RTT (ADR 0189) *)
		END;

	VAR
		mutations*: SET;
		rng: BOOLEAN;
		hb: Chars;							(* сообщения рукопожатия на подачу в TLS и обратно *)
		pk: ARRAY 4 OF RECORD lv, start, pnOfs, lenPos, plen: INTEGER; pn: LONGINT; sent: Sent; key: C.Keys; long: BOOLEAN END;
		npk: INTEGER;
		ackr: W.Ranges;
		testZero*: ARRAY 16 OF BYTE;		(** тесты: байты, дописываемые в каждый пакет 0-RTT клиента (кадр, запрещённый в 0-RTT; ADR 0145) *)
		testZeroLen*: INTEGER;				(** сколько байтов testZero дописывать; 0 — ничего *)

	PROCEDURE (a: App) Opened* (c: Conn), NEW, ABSTRACT;
		(** Рукопожатие завершено, можно открывать потоки. *)

	PROCEDURE (a: App) Readable* (c: Conn; id: LONGINT), NEW, ABSTRACT;
		(** В потоке появились данные, конец потока или сброс; повторяется, пока приложение не прочитает всё. *)

	PROCEDURE (a: App) Writable* (c: Conn), NEW, ABSTRACT;
		(** В буферах отправки освободилось место (после подтверждений). *)

	PROCEDURE (a: App) Datagram* (c: Conn; IN b: ARRAY OF BYTE; beg, len: INTEGER), NEW, EMPTY;
		(** Принята датаграмма (RFC 9221). b живёт до возврата: копировать надо самому. *)

	PROCEDURE (a: App) Closed* (c: Conn; code: LONGINT; remote, byApp: BOOLEAN), NEW, ABSTRACT;
		(** Соединение закрыто: code — код ошибки; remote — закрыла вторая сторона (иначе мы или простой, code = -1). *)

	(* --- байты --- *)

	PROCEDURE Copy (IN src: ARRAY OF BYTE; sp: INTEGER; VAR dst: ARRAY OF BYTE; dp, n: INTEGER);
	BEGIN
		IF n > 0 THEN
			ASSERT((sp >= 0) & (n <= LEN(src) - sp) & (dp >= 0) & (n <= LEN(dst) - dp), 20);	(* S.MOVE границ не проверяет *)
			S.MOVE(S.ADR(src[sp]), S.ADR(dst[dp]), n)
		END
	END Copy;

	PROCEDURE Rand (VAR b: ARRAY OF BYTE; n: INTEGER);
		VAR t: ARRAY 64 OF SHORTCHAR; i: INTEGER;
	BEGIN
		ASSERT(n <= 64, 20);
		CryptoFortunaRng.Generate(t, 0, n);
		FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, ORD(t[i])) END
	END Rand;

	PROCEDURE Min (a, b: LONGINT): LONGINT;
	BEGIN
		IF a < b THEN RETURN a ELSE RETURN b END
	END Min;

	PROCEDURE Max (a, b: LONGINT): LONGINT;
	BEGIN
		IF a > b THEN RETURN a ELSE RETURN b END
	END Max;

	(* --- потоки --- *)

	PROCEDURE NewStream (id: LONGINT; crypto: BOOLEAN): Stream;
		VAR f: Stream;
	BEGIN
		NEW(f); f.id := id; f.crypto := crypto;
		f.sacked := W.NewRanges(); f.slost := W.NewRanges(); f.rrecv := W.NewRanges();
		f.rfin := -1; f.smax := 0; f.rmax := 0; f.prio := -1;
		NEW(f.sb, 256); NEW(f.rb, 256);
		RETURN f
	END NewStream;

	PROCEDURE (f: Stream) Avail* (): INTEGER, NEW;
		(** Сколько байтов можно прочитать сразу. *)
		VAR n: LONGINT;
	BEGIN
		n := f.rrecv.CoveredTo(f.rbase) - f.rbase + 1;
		IF f.rAt & (n > f.rrel - f.rbase) THEN n := f.rrel - f.rbase END;	(* за надёжным размером данных нет *)
		IF n < 0 THEN n := 0 END;
		IF n > 1073741824 THEN n := 1073741824 END;
		RETURN SHORT(n)
	END Avail;

	PROCEDURE (f: Stream) AtEnd* (): BOOLEAN, NEW;
		(** Весь поток прочитан до конца (FIN). *)
	BEGIN
		RETURN (f.rfin >= 0) & (f.rbase = f.rfin)
	END AtEnd;

	PROCEDURE (f: Stream) Reset* (): BOOLEAN, NEW;
		(** Вторая сторона сбросила поток. После RESET_STREAM_AT — когда прочитано всё до надёжного размера. *)
	BEGIN
		RETURN f.rreset & (~f.rAt OR (f.rbase >= f.rrel) OR (mutResetAtEarly IN mutations))
	END Reset;

	PROCEDURE (f: Stream) ResetCode* (): LONGINT, NEW;
	BEGIN
		RETURN f.rresetCode
	END ResetCode;

	PROCEDURE (f: Stream) Stopped* (): BOOLEAN, NEW;
		(** Вторая сторона попросила прекратить отправку (STOP_SENDING). *)
	BEGIN
		RETURN f.stopped
	END Stopped;

	PROCEDURE (f: Stream) StopCode* (): LONGINT, NEW;
		(** Код STOP_SENDING второй стороны (после Stopped). *)
	BEGIN
		RETURN f.stopCode
	END StopCode;

	PROCEDURE (f: Stream) GrowRecv (need: LONGINT), NEW;
		VAR nb: Buf; n: INTEGER;
	BEGIN
		IF need > LEN(f.rb^) THEN
			n := LEN(f.rb^);
			WHILE n < need DO n := n * 2 END;
			NEW(nb, n);
			(* rhigh может уйти дальше буфера пустым FIN — переносится не больше старого буфера *)
			Copy(f.rb^, 0, nb^, 0, SHORT(Min(f.rhigh - f.rbase, LEN(f.rb^))));
			f.rb := nb
		END
	END GrowRecv;

	PROCEDURE (f: Stream) Put (off: LONGINT; IN b: ARRAY OF BYTE; pos, n: INTEGER; fin: BOOLEAN; OUT err: BOOLEAN), NEW;
		(* принять данные потока по смещению off; err — нарушение конечного размера *)
		VAR e, skip: LONGINT;
	BEGIN
		err := FALSE; e := off + n;
		IF fin THEN
			IF ((f.rfin >= 0) & (f.rfin # e)) OR (e < f.rhigh) THEN err := TRUE; RETURN END;
			f.rfin := e
		ELSIF (f.rfin >= 0) & (e > f.rfin) THEN err := TRUE; RETURN
		END;
		IF (n > 0) & (e > f.rbase) THEN
			skip := 0;
			IF off < f.rbase THEN skip := f.rbase - off END;
			f.GrowRecv(e - f.rbase);	(* до сдвига rhigh: переносится то, что уже лежит в буфере (ADR 0147) *)
			Copy(b, pos + SHORT(skip), f.rb^, SHORT(off + skip - f.rbase), SHORT(n - skip));
			f.rrecv.Add(off + skip, e - 1)
		END;
		IF e > f.rhigh THEN f.rhigh := e END
	END Put;

	PROCEDURE (f: Stream) Take (VAR b: ARRAY OF BYTE; pos, max: INTEGER; OUT n: INTEGER), NEW;
		(* прочитать подряд лежащие данные *)
		VAR k: INTEGER;
	BEGIN
		n := f.Avail();
		IF n > max THEN n := max END;
		IF n <= 0 THEN n := 0; RETURN END;
		Copy(f.rb^, 0, b, pos, n);
		k := SHORT(Min(f.rhigh - f.rbase, LEN(f.rb^))) - n;	(* rhigh за буфером (пустой FIN) — сдвигается только буфер *)
		Copy(f.rb^, n, f.rb^, 0, k);	(* сдвиг влево: S.MOVE переносит и перекрывающиеся участки *)
		INC(f.rbase, n);
		f.rrecv.DropBelow(f.rbase)
	END Take;

	PROCEDURE (f: Stream) Queue (IN b: ARRAY OF BYTE; pos, n: INTEGER), NEW;
		(* дописать в буфер отправки; место обеспечивает вызывающий *)
		VAR nb: Buf; k: INTEGER;
	BEGIN
		k := SHORT(f.send - f.sbase);
		IF k + n > LEN(f.sb^) THEN
			k := LEN(f.sb^);
			WHILE k < SHORT(f.send - f.sbase) + n DO k := k * 2 END;
			NEW(nb, k);
			Copy(f.sb^, 0, nb^, 0, SHORT(f.send - f.sbase));
			f.sb := nb
		END;
		Copy(b, pos, f.sb^, SHORT(f.send - f.sbase), n);
		INC(f.send, n)
	END Queue;

	PROCEDURE (f: Stream) Trim (), NEW;
		(* подтверждённое начало буфера отправки отпустить *)
		VAR to, k: LONGINT;
	BEGIN
		to := f.sacked.CoveredTo(f.sbase) + 1;		(* первое неподтверждённое смещение *)
		IF to > f.send THEN to := f.send END;
		IF to > f.sbase THEN
			k := f.send - to;
			IF k > 0 THEN S.MOVE(S.ADR(f.sb[SHORT(to - f.sbase)]), S.ADR(f.sb[0]), SHORT(k)) END;
			f.sbase := to
		END;
		f.sacked.DropBelow(f.sbase); f.slost.DropBelow(f.sbase)
	END Trim;

	(* --- пространства --- *)

	PROCEDURE NewSpace (lv: INTEGER): Space;
		VAR s: Space;
	BEGIN
		NEW(s); s.nextPn := 0; s.largestAcked := -1; s.largestRecv := -1;
		s.recvd := W.NewRanges(); NEW(s.sent, 16); s.lossTime := -1; s.lastElicit := 0;
		s.cr := NewStream(-1 - lv, TRUE);
		RETURN s
	END NewSpace;

	PROCEDURE StreamIdx (id: LONGINT): LONGINT;
	BEGIN
		RETURN id DIV 4
	END StreamIdx;

	PROCEDURE (c: Conn) Find (id: LONGINT): Stream, NEW;
		VAR t: INTEGER; i: LONGINT;
	BEGIN
		t := SHORT(id MOD 4); i := id DIV 4;
		IF (i >= c.cnt[t]) OR (i >= LEN(c.st[t]^)) THEN RETURN NIL END;
		RETURN c.st[t][SHORT(i)]
	END Find;

	PROCEDURE (c: Conn) Store (f: Stream), NEW;
		VAR t: INTEGER; i: LONGINT; n: POINTER TO ARRAY OF Stream; k: INTEGER;
	BEGIN
		t := SHORT(f.id MOD 4); i := f.id DIV 4;
		IF i >= LEN(c.st[t]^) THEN
			k := LEN(c.st[t]^);
			WHILE k <= i DO k := k * 2 END;
			NEW(n, k);
			FOR k := 0 TO LEN(c.st[t]^) - 1 DO n[k] := c.st[t][k] END;
			c.st[t] := n
		END;
		c.st[t][SHORT(i)] := f
	END Store;

	PROCEDURE (c: Conn) Notify (f: Stream), NEW;
		VAR n: POINTER TO ARRAY OF LONGINT; i: INTEGER;
	BEGIN
		IF f.notified THEN RETURN END;
		f.notified := TRUE;
		IF c.nready = LEN(c.ready^) THEN
			NEW(n, 2 * c.nready);
			FOR i := 0 TO c.nready - 1 DO n[i] := c.ready[i] END;
			c.ready := n
		END;
		c.ready[c.nready] := f.id; INC(c.nready)
	END Notify;

	PROCEDURE (c: Conn) Fail (code: LONGINT; IN why: ARRAY OF SHORTCHAR), NEW;
		(* ошибка соединения: CONNECTION_CLOSE уйдёт при ближайшей отправке *)
		VAR i: INTEGER;
	BEGIN
		IF c.state # stOpen THEN RETURN END;
		c.closeCode := code; c.closeApp := FALSE; c.closeQ := TRUE; c.closeFrame := 0;
		i := 0; WHILE (why[i] # 0X) & (i < LEN(c.errText) - 1) DO c.errText[i] := why[i]; INC(i) END; c.errText[i] := 0X;
		i := 0; WHILE (why[i] # 0X) & (i < LEN(c.closeReason) - 1) DO c.closeReason[i] := why[i]; INC(i) END; c.closeReason[i] := 0X;
		c.state := stClosing
	END Fail;

	(* --- параметры транспорта --- *)

	PROCEDURE MacKey (IN key: ARRAY OF SHORTCHAR; IN data: ARRAY OF BYTE; n: INTEGER; OUT tag: ARRAY OF BYTE);
		(* первые 16 байт HMAC-SHA256 ключом key (32 байта) *)
		VAR h: CryptoHMAC.HMac; t: ARRAY 512 OF SHORTCHAR; m: ARRAY 64 OF SHORTCHAR; i: INTEGER;
	BEGIN
		FOR i := 0 TO n - 1 DO t[i] := SHORT(CHR(data[i] MOD 256)) END;
		NEW(h); h.Init("CryptoSHA256"); h.Initialize(key, 32); h.Update(t, 0, n); h.GetMac(m, 0);
		FOR i := 0 TO 15 DO tag[i] := S.VAL(BYTE, ORD(m[i])) END
	END MacKey;

	PROCEDURE ResetTok (IN key: ARRAY OF SHORTCHAR; IN id: ARRAY OF BYTE; pos: INTEGER; OUT tok: ARRAY OF BYTE);
		(* токен stateless reset идентификатора id[pos, pos+cidLen): HMAC ключа над «S» и идентификатором (RFC 9000, 10.3.2) *)
		VAR b: ARRAY 1 + cidLen OF BYTE; i: INTEGER;
	BEGIN
		b[0] := ORD("S"); FOR i := 0 TO cidLen - 1 DO b[1 + i] := id[pos + i] END;
		MacKey(key, b, 1 + cidLen, tok)
	END ResetTok;

	PROCEDURE (c: Conn) OwnTok (k: INTEGER), NEW;
		(* токен своего идентификатора own[k]: от ключа конечной точки (сброс переживает потерю состояния); у клиента — случайный *)
	BEGIN
		IF c.hasKey & ~((k > 0) & (mutResetRandTok IN mutations)) THEN ResetTok(c.rkey, c.own[k].id, 0, c.own[k].tok)
		ELSE Rand(c.own[k].tok, 16) END
	END OwnTok;

	PROCEDURE PutParam (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; id, v: LONGINT);
	BEGIN
		W.PutVar(b, pos, id); W.PutVar(b, pos, W.VarLen(v)); W.PutVar(b, pos, v)
	END PutParam;

	PROCEDURE PutParamBytes (VAR b: ARRAY OF BYTE; VAR pos: INTEGER; id: LONGINT; IN v: ARRAY OF BYTE; n: INTEGER);
	BEGIN
		W.PutVar(b, pos, id); W.PutVar(b, pos, n); Copy(v, 0, b, pos, n); INC(pos, n)
	END PutParamBytes;

	PROCEDURE (c: Conn) MtuCap (): INTEGER, NEW;
		(* верх подбора размера: Config.mtu (0 — defMtu), не меньше 1200 и не больше буфера приёма *)
		VAR m: INTEGER;
	BEGIN
		m := c.cfg.mtu; IF m <= 0 THEN m := defMtu END;
		IF m < minInitial THEN m := minInitial END;
		IF m > maxPktBuf - 100 THEN m := maxPktBuf - 100 END;
		RETURN m
	END MtuCap;

	PROCEDURE (c: Conn) PutPref (VAR b: ARRAY OF BYTE; VAR pos: INTEGER), NEW;
		(* preferred_address (RFC 9000, 18.2): IPv4 и порт, пустой IPv6, идентификатор own[1] и его токен. Адрес — как у
		   WebQuicServer.Peer: ip (байты в порядке сети, первый — младший) × 65536 + порт *)
		VAR ip: LONGINT; i: INTEGER;
	BEGIN
		W.PutVar(b, pos, 13); W.PutVar(b, pos, 4 + 2 + 16 + 2 + 1 + cidLen + 16);
		ip := c.cfg.prefAddr DIV 65536;
		FOR i := 0 TO 3 DO b[pos + i] := S.VAL(BYTE, SHORT(ip MOD 256)); ip := ip DIV 256 END; INC(pos, 4);
		b[pos] := S.VAL(BYTE, SHORT(c.cfg.prefAddr MOD 65536 DIV 256)); b[pos + 1] := S.VAL(BYTE, SHORT(c.cfg.prefAddr MOD 256));
		INC(pos, 2);
		FOR i := 0 TO 17 DO b[pos + i] := 0 END; INC(pos, 18);
		b[pos] := cidLen; INC(pos);
		Copy(c.own[1].id, 0, b, pos, cidLen); INC(pos, cidLen);
		Copy(c.own[1].tok, 0, b, pos, 16); INC(pos, 16)
	END PutPref;

	PROCEDURE (c: Conn) EncodeParams (VAR out: ARRAY OF SHORTCHAR): INTEGER, NEW;
		VAR b: ARRAY 256 OF BYTE; pos, i: INTEGER;
	BEGIN
		pos := 0;
		IF ~c.client THEN
			PutParamBytes(b, pos, 0, c.odcid, c.olen);
			IF c.hasRetry THEN PutParamBytes(b, pos, 16, c.rcid, c.rlen) END;
			IF ~(mutNoResetParam IN mutations) THEN PutParamBytes(b, pos, 2, c.own[0].tok, 16) END;
			IF c.cfg.noMigration THEN W.PutVar(b, pos, 12); W.PutVar(b, pos, 0) END;
			IF c.cfg.prefAddr # 0 THEN c.PutPref(b, pos) END
		END;
		PutParam(b, pos, 1, c.cfg.idleMs);
		PutParam(b, pos, 3, c.MtuCap());
		PutParam(b, pos, 4, c.cfg.maxData);
		PutParam(b, pos, 5, c.cfg.streamData); PutParam(b, pos, 6, c.cfg.streamData); PutParam(b, pos, 7, c.cfg.streamData);
		PutParam(b, pos, 8, c.cfg.bidi); PutParam(b, pos, 9, c.cfg.uni);
		PutParam(b, pos, 11, c.cfg.maxAckDelay);
		PutParam(b, pos, 14, maxCids);
		IF c.cfg.dgram > 0 THEN PutParam(b, pos, 32, c.cfg.dgram) END;
		IF c.cfg.resetAt THEN W.PutVar(b, pos, pResetAtId); W.PutVar(b, pos, 0) END;
		PutParamBytes(b, pos, 15, c.scid, cidLen);
		FOR i := 0 TO pos - 1 DO out[i] := SHORT(CHR(b[i] MOD 256)) END;
		RETURN pos
	END EncodeParams;

	PROCEDURE (c: Conn) ParsePref (IN b: ARRAY OF BYTE; pos, len: INTEGER): BOOLEAN, NEW;
		(* preferred_address: IPv4 запоминается (IPv6 не поддержан: адрес IPv6 без IPv4 не используется); идентификатор
		   номер 1 с токеном. Пустой идентификатор — ошибка (RFC 9000, 18.2) *)
		VAR cl, i: INTEGER; ip, port: LONGINT;
	BEGIN
		IF len < 4 + 2 + 16 + 2 + 1 THEN RETURN FALSE END;
		cl := b[pos + 24] MOD 256;
		IF (cl < 1) OR (cl > 20) OR (len # 25 + cl + 16) THEN RETURN FALSE END;
		ip := 0; FOR i := 3 TO 0 BY -1 DO ip := ip * 256 + b[pos + i] MOD 256 END;
		port := (b[pos + 4] MOD 256) * 256 + b[pos + 5] MOD 256;
		Copy(b, pos + 25, c.prefCid.id, 0, cl); c.prefCid.len := cl; c.prefCid.seq := 1;
		Copy(b, pos + 25 + cl, c.prefCid.tok, 0, 16); c.prefCid.tk := TRUE; c.prefCid.live := TRUE;
		IF port # 0 THEN c.prefAddr := ip * 65536 + port END;
		RETURN TRUE
	END ParsePref;

	PROCEDURE (c: Conn) ParseParams (IN raw: ARRAY OF SHORTCHAR; n: INTEGER; remembered: BOOLEAN): INTEGER, NEW;
		(* разобрать и проверить параметры второй стороны (RFC 9000, 7.4, 18.2): 1 — приняты, 2 — неверны. remembered —
		   запомненные с тикетом для 0-RTT (7.4.1): берутся пределы, идентификаторы не сверяются *)
		VAR b: ARRAY 1024 OF BYTE; pos, i, vl: INTEGER; id, len, v: LONGINT;
			gotO, gotS, gotR: BOOLEAN; seen: SET; ci: INTEGER;
	BEGIN
		IF n > LEN(b) THEN RETURN 2 END;
		FOR i := 0 TO n - 1 DO b[i] := S.VAL(BYTE, ORD(raw[i])) END;
		c.pMaxData := 0; c.pBidiLocal := 0; c.pBidiRemote := 0; c.pUni := 0; c.pMaxBidi := 0; c.pMaxUni := 0;
		c.pAckExp := 3; c.pMaxAckDelay := 25; c.pIdle := 0; c.pDgram := 0; c.pAcl := 2; c.pMaxUdp := 65527;
		c.pNoMig := FALSE; c.pResetAt := FALSE;
		IF ~remembered THEN c.srHave0 := FALSE; c.prefAddr := 0 END;
		gotO := FALSE; gotS := FALSE; gotR := FALSE; seen := {};
		pos := 0;
		WHILE pos < n DO
			IF ~W.GetVar(b, pos, n, id) OR ~W.GetVar(b, pos, n, len) OR (pos + len > n) THEN RETURN 2 END;
			IF id < 32 THEN
				IF SHORT(id) IN seen THEN RETURN 2 END;
				INCL(seen, SHORT(id))
			END;
			vl := pos + SHORT(len);
			IF id > 64 THEN ci := 64 ELSE ci := SHORT(id) END;
			IF remembered & ((ci = 0) OR (ci = 2) OR (ci = 13) OR (ci = 15) OR (ci = 16)) THEN ci := 64 END;
			CASE ci OF
				0: IF c.client THEN
						IF (len # c.olen) THEN RETURN 2 END;
						FOR i := 0 TO c.olen - 1 DO IF b[pos + i] # c.odcid[i] THEN RETURN 2 END END;
						gotO := TRUE
					ELSE RETURN 2 END
			| 16: IF c.client THEN
						IF ~c.hasRetry OR (len # c.rlen) THEN RETURN 2 END;
						FOR i := 0 TO c.rlen - 1 DO IF b[pos + i] # c.rcid[i] THEN RETURN 2 END END;
						gotR := TRUE
					ELSE RETURN 2 END
			| 15: IF len # c.dlen THEN RETURN 2 END;
					FOR i := 0 TO c.dlen - 1 DO IF b[pos + i] # c.dcid[i] THEN RETURN 2 END END;
					gotS := TRUE
			| 2: IF ~c.client OR (len # 16) THEN RETURN 2 END;
					Copy(b, pos, c.srTok0, 0, 16); c.srHave0 := TRUE
			| 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 14:
					IF ~W.GetVar(b, pos, vl, v) OR (pos # vl) THEN RETURN 2 END;
					CASE ci OF
						1: c.pIdle := v
					| 3: IF v < 1200 THEN RETURN 2 END; c.pMaxUdp := v
					| 4: c.pMaxData := v
					| 5: c.pBidiLocal := v
					| 6: c.pBidiRemote := v
					| 7: c.pUni := v
					| 8: IF v > 1152921504606846976 THEN RETURN 2 END; c.pMaxBidi := v
					| 9: IF v > 1152921504606846976 THEN RETURN 2 END; c.pMaxUni := v
					| 10: IF v > 20 THEN RETURN 2 END; c.pAckExp := v
					| 11: IF v >= 16384 THEN RETURN 2 END; c.pMaxAckDelay := v
					| 14: IF v < 2 THEN RETURN 2 END; c.pAcl := v
					ELSE
					END
			| 32: IF ~W.GetVar(b, pos, vl, v) OR (pos # vl) THEN RETURN 2 END; c.pDgram := v
			| 12: IF len # 0 THEN RETURN 2 END;
					c.pNoMig := TRUE
			| pResetAtId: IF len # 0 THEN RETURN 2 END;
					c.pResetAt := TRUE
			| 13: IF ~c.client OR ~c.ParsePref(b, pos, SHORT(len)) THEN RETURN 2 END
			ELSE	(* неизвестные параметры игнорируются *)
			END;
			pos := vl
		END;
		IF ~remembered & ~gotS THEN RETURN 2 END;
		IF ~remembered & c.client & (~gotO OR (c.hasRetry & ~gotR)) THEN RETURN 2 END;
		c.sendMax := c.pMaxData;
		c.peerLimit[0] := c.pMaxBidi; c.peerLimit[1] := c.pMaxUni;
		RETURN 1
	END ParseParams;

	PROCEDURE (c: Conn) ApplyParams (): INTEGER, NEW;
		(* параметры второй стороны из рукопожатия: 0 — ещё не пришли, 1 — приняты, 2 — неверны. Потоки, открытые в 0-RTT
		   по запомненным пределам, получают объявленные теперь *)
		VAR raw: ARRAY 1024 OF SHORTCHAR; n, k, t: INTEGER; i: LONGINT; f: Stream;
	BEGIN
		n := c.tls.QuicParams(raw);
		IF n < 0 THEN RETURN 0 END;
		k := c.ParseParams(raw, n, FALSE);
		IF (k = 1) & c.client THEN
			FOR t := 0 TO 2 BY 2 DO
				FOR i := 0 TO c.cnt[t] - 1 DO
					f := c.st[t][SHORT(i)];
					IF f # NIL THEN
						IF t = 0 THEN f.smax := Max(f.smax, c.pBidiRemote) ELSE f.smax := Max(f.smax, c.pUni) END
					END
				END
			END
		END;
		RETURN k
	END ApplyParams;

	(* --- идентификаторы соединения (RFC 9000, 5.1) --- *)

	PROCEDURE (c: Conn) OwnSeq (IN d: ARRAY OF BYTE; pos: INTEGER): LONGINT, NEW;
		(* номер своего идентификатора в коротком заголовке; -1 — не наш *)
		VAR i, j: INTEGER; ok: BOOLEAN;
	BEGIN
		FOR i := 0 TO maxCids - 1 DO
			IF c.own[i].live THEN
				ok := TRUE; FOR j := 0 TO cidLen - 1 DO IF d[pos + j] # c.own[i].id[j] THEN ok := FALSE END END;
				IF ok THEN RETURN c.own[i].seq END
			END
		END;
		RETURN -1
	END OwnSeq;

	PROCEDURE (c: Conn) IssueCids (), NEW;
		(* свои идентификаторы до liveCids (и не больше предела второй стороны) — к отправке NEW_CONNECTION_ID *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0; FOR i := 0 TO maxCids - 1 DO IF c.own[i].live THEN INC(n) END END;
		i := 0;
		WHILE (i < maxCids) & (n < liveCids) & (n < c.pAcl) DO
			IF ~c.own[i].live THEN
				Rand(c.own[i].id, cidLen); c.own[i].len := cidLen; c.OwnTok(i);
				c.own[i].seq := c.ownNext; INC(c.ownNext); c.own[i].live := TRUE; c.own[i].sent := FALSE; c.own[i].acked := FALSE;
				INC(n)
			END;
			INC(i)
		END
	END IssueCids;

	PROCEDURE (c: Conn) RetireOwn (seq: LONGINT), NEW;
		(* вторая сторона больше не пользуется своим идентификатором seq: взамен — новый *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO maxCids - 1 DO
			IF c.own[i].live & (c.own[i].seq = seq) THEN c.own[i].live := FALSE END
		END;
		IF c.hsDone THEN c.IssueCids() END
	END RetireOwn;

	PROCEDURE (c: Conn) QueueRetire (seq: LONGINT), NEW;
	BEGIN
		IF c.nRetire < LEN(c.retireQ) THEN c.retireQ[c.nRetire] := seq; INC(c.nRetire) END
	END QueueRetire;

	PROCEDURE (c: Conn) RetireAcked (seq: LONGINT): BOOLEAN, NEW;
		(* RETIRE_CONNECTION_ID с номером seq уже подтверждён (из последних LEN(retAcked); забытый повторится — это лишь
		   лишний кадр, RFC 9000, 19.16) *)
		VAR i, n: INTEGER;
	BEGIN
		n := c.nRetAcked; IF n > LEN(c.retAcked) THEN n := LEN(c.retAcked) END;
		FOR i := 0 TO n - 1 DO IF c.retAcked[i] = seq THEN RETURN TRUE END END;
		RETURN FALSE
	END RetireAcked;

	PROCEDURE (c: Conn) SwitchCid (): BOOLEAN, NEW;
		(* DCID — следующий из полученных, текущий отозвать (RETIRE_CONNECTION_ID); FALSE — запасного нет *)
		VAR i, k: INTEGER;
	BEGIN
		k := -1;
		FOR i := 0 TO maxCids - 1 DO
			IF c.pc[i].live & (c.pc[i].seq # c.pcSeq) & ((k < 0) OR (c.pc[i].seq < c.pc[k].seq)) THEN k := i END
		END;
		IF k < 0 THEN RETURN FALSE END;
		FOR i := 0 TO maxCids - 1 DO
			IF c.pc[i].live & (c.pc[i].seq = c.pcSeq) THEN c.pc[i].live := FALSE; c.QueueRetire(c.pcSeq) END
		END;
		Copy(c.pc[k].id, 0, c.dcid, 0, c.pc[k].len); c.dlen := c.pc[k].len; c.pcSeq := c.pc[k].seq;
		RETURN TRUE
	END SwitchCid;

	PROCEDURE (c: Conn) PeerCid (seq, rpt: LONGINT; IN b: ARRAY OF BYTE; p, cl: INTEGER): BOOLEAN, NEW;
		(* NEW_CONNECTION_ID: запомнить; отозвать номера ниже retire_prior_to; FALSE — нет места (CONNECTION_ID_LIMIT) *)
		VAR i, k: INTEGER;
	BEGIN
		k := -1;
		FOR i := 0 TO maxCids - 1 DO
			IF (c.pc[i].len > 0) & (c.pc[i].seq = seq) THEN k := -2 END
		END;
		IF k = -1 THEN
			FOR i := 0 TO maxCids - 1 DO IF (k < 0) & ~c.pc[i].live THEN k := i END END;
			IF k < 0 THEN RETURN FALSE END;
			Copy(b, p, c.pc[k].id, 0, cl); c.pc[k].len := cl; c.pc[k].seq := seq; c.pc[k].live := seq >= rpt;
			Copy(b, p + cl, c.pc[k].tok, 0, 16); c.pc[k].tk := TRUE;
			IF seq < rpt THEN c.QueueRetire(seq) END
		END;
		FOR i := 0 TO maxCids - 1 DO
			IF c.pc[i].live & (c.pc[i].seq < rpt) & (c.pc[i].seq # c.pcSeq) THEN c.pc[i].live := FALSE; c.QueueRetire(c.pc[i].seq) END
		END;
		IF (c.pcSeq < rpt) & ~c.SwitchCid() THEN RETURN FALSE END;
		RETURN TRUE
	END PeerCid;

	(* --- ключи и рукопожатие --- *)

	PROCEDURE (c: Conn) MakeKeys (suite, which: INTEGER; OUT k: C.Keys): BOOLEAN, NEW;
		VAR sec: ARRAY 64 OF SHORTCHAR; hash: ARRAY 24 OF SHORTCHAR; keyLen, n, kind: INTEGER;
	BEGIN
		k := NIL;
		n := c.tls.QuicSecret(which, sec);
		IF n = 0 THEN RETURN FALSE END;
		CryptoTLS.SuiteInfo(suite, hash, keyLen);
		IF keyLen = 16 THEN kind := C.aes128 ELSIF suite = 1303H THEN kind := C.chacha ELSE kind := C.aes256 END;
		C.Derive(hash, sec, n, kind, k);
		RETURN TRUE
	END MakeKeys;

	PROCEDURE (c: Conn) CollectKeys (), NEW;
		(* ключи уровней, которые TLS уже вывел *)
		VAR suite: INTEGER; k: C.Keys; w, r: INTEGER;
	BEGIN
		suite := c.tls.QuicSuite();
		IF suite = 0 THEN RETURN END;
		IF ~c.hsDone & (c.zTx = NIL) & (c.zRx = NIL) & c.MakeKeys(suite, 4, k) THEN
			IF c.client THEN c.zTx := k ELSE c.zRx := k END
		END;
		IF ~c.hsKeys THEN
			IF c.client THEN w := 0; r := 1 ELSE w := 1; r := 0 END;
			IF c.MakeKeys(suite, w, k) THEN
				c.sp[lvHs].tx := k;
				IF c.MakeKeys(suite, r, k) THEN c.sp[lvHs].rx := k; c.hsKeys := TRUE END
			END
		END;
		IF ~c.appKeysTx THEN
			IF c.client THEN w := 2 ELSE w := 3 END;
			IF c.MakeKeys(suite, w, k) THEN c.sp[lvApp].tx := k; c.appKeysTx := TRUE END
		END;
		IF ~c.appKeysRx THEN
			IF c.client THEN r := 3 ELSE r := 2 END;
			IF c.MakeKeys(suite, r, k) THEN c.sp[lvApp].rx := k; c.appKeysRx := TRUE; k.Next(c.rxNext) END
		END
	END CollectKeys;

	PROCEDURE (c: Conn) CryptoOut (), NEW;
		(* то, что TLS приготовил, — в потоки CRYPTO уровней *)
		VAR lv, n: INTEGER; bb: Buf;
	BEGIN
		FOR lv := 0 TO 2 DO		(* 2 — NewSessionTicket после рукопожатия *)
			IF c.tls.QuicPending(lv) > 0 THEN
				c.tls.QuicTake(lv, hb^, n);
				NEW(bb, n);
				S.MOVE(S.ADR(hb[0]), S.ADR(bb[0]), n);
				c.sp[lv].cr.Queue(bb^, 0, n)
			END
		END
	END CryptoOut;

	PROCEDURE (c: Conn) TlsInput (lv: INTEGER), NEW;
		(* целые сообщения рукопожатия из потока CRYPTO уровня — в TLS *)
		VAR f: Stream; av, len, n, k, alert, i: INTEGER; tmp: Buf; a: ARRAY 32 OF SHORTCHAR;
	BEGIN
		f := c.sp[lv].cr;
		LOOP
			av := f.Avail();
			IF av < 4 THEN EXIT END;
			(* заголовок сообщения без чтения: данные лежат в rb[0..] *)
			len := (f.rb[1] MOD 256) * 65536 + (f.rb[2] MOD 256) * 256 + (f.rb[3] MOD 256);
			IF len + 4 > LEN(hb^) THEN c.Fail(eCryptoBuf, "handshake message too large"); RETURN END;
			IF av < len + 4 THEN EXIT END;
			NEW(tmp, len + 4);
			f.Take(tmp^, 0, len + 4, n);
			S.MOVE(S.ADR(tmp[0]), S.ADR(hb[0]), len + 4);
			(* после рукопожатия допустим только NewSessionTicket-подобный поток: чужое отвергается TLS *)
			c.tls.QuicFeed(hb^, 0, len + 4);
			alert := c.tls.QuicAlert();
			IF alert # 0 THEN c.Fail(eCrypto + alert, "TLS handshake failed"); RETURN END;
			c.CryptoOut();
			c.CollectKeys();
			IF ~c.paramsOk THEN
				k := c.ApplyParams();
				IF k = 2 THEN c.Fail(eParam, "bad transport parameters"); RETURN END;
				c.paramsOk := k = 1
			END
		END;
		IF ~c.hsDone & c.tls.QuicComplete() THEN
			c.tls.NegotiatedAlpn(a);
			IF ~c.paramsOk THEN c.Fail(eCrypto + 109, "no quic_transport_parameters"); RETURN END;
			IF a[0] = 0X THEN c.Fail(eCrypto + 120, "no ALPN"); RETURN END;
			c.hsDone := TRUE;
			(* конец 0-RTT: сервер забывает ключи приёма; клиент, если сервер не принял, повторит кадры в 1-RTT *)
			c.zeroOn := FALSE; c.zRx := NIL;
			IF c.client & (c.zTx # NIL) & ~c.tls.QuicEarlyAccepted() THEN c.zeroLost := TRUE END;
			IF (c.ep # NIL) & c.tls.QuicEarlyAccepted() THEN INC(c.ep.early); INC(c.ep.earlyPkts, c.zeroPkts) END;
			c.pc[0].len := c.dlen; Copy(c.dcid, 0, c.pc[0].id, 0, c.dlen); c.pc[0].seq := 0; c.pc[0].live := TRUE;
			c.pc[0].tk := c.client & c.srHave0; IF c.pc[0].tk THEN Copy(c.srTok0, 0, c.pc[0].tok, 0, 16) END;
			IF c.client & (c.prefAddr # 0) THEN
				(* идентификатор предпочтительного адреса — номер 1 среди полученных (RFC 9000, 5.1.1) *)
				i := 0; WHILE (i < maxCids) & ((c.pc[i].len > 0) OR c.pc[i].live) DO INC(i) END;
				IF i < maxCids THEN c.pc[i] := c.prefCid; c.prefState := 1 END
			END;
			c.IssueCids();
			c.CollectKeys();
			c.tls.QuicTrim();
			IF ~c.client THEN c.confirmed := TRUE; c.hsDoneQ := TRUE; c.dropHs := TRUE; c.validated := TRUE END
		END
	END TlsInput;

	(* --- время, RTT, перегрузка --- *)

	PROCEDURE (c: Conn) PtoBase (lv: INTEGER): LONGINT, NEW;
		VAR d: LONGINT;
	BEGIN
		d := c.srtt + Max(4 * c.rttvar, granularity);
		IF (lv = lvApp) & c.confirmed THEN d := d + c.pMaxAckDelay END;
		RETURN d
	END PtoBase;

	PROCEDURE (c: Conn) UpdateRtt (sample, ackDelay: LONGINT), NEW;
		VAR adj, dev: LONGINT;
	BEGIN
		c.latestRtt := sample;
		IF ~c.hasRtt THEN
			c.minRtt := sample; c.srtt := sample; c.rttvar := sample DIV 2; c.hasRtt := TRUE; c.rttFirst := c.now
		ELSE
			IF sample < c.minRtt THEN c.minRtt := sample END;
			IF c.confirmed & (ackDelay > c.pMaxAckDelay) THEN ackDelay := c.pMaxAckDelay END;
			adj := sample;
			IF sample >= c.minRtt + ackDelay THEN adj := sample - ackDelay END;
			dev := c.srtt - adj; IF dev < 0 THEN dev := -dev END;
			c.rttvar := (3 * c.rttvar + dev) DIV 4;
			c.srtt := (7 * c.srtt + adj) DIV 8
		END
	END UpdateRtt;

	PROCEDURE (c: Conn) OnAcked (s: Sent), NEW;
		(* NewReno: рост окна (RFC 9002, 7.3) *)
	BEGIN
		IF ~s.inflight THEN RETURN END;
		DEC(c.inflight, s.size);
		IF s.time <= c.recStart THEN RETURN END;
		IF c.cwnd < c.ssthresh THEN INC(c.cwnd, s.size)
		ELSE INC(c.cwnd, (c.mtu * s.size) DIV SHORT(c.cwnd)) END
	END OnAcked;

	PROCEDURE (c: Conn) OnLossCc (sentTime: LONGINT), NEW;
		(* первая потеря за эпоху восстановления вдвое уменьшает окно *)
	BEGIN
		IF sentTime <= c.recStart THEN RETURN END;
		c.recStart := c.now;
		c.ssthresh := Max(c.cwnd DIV 2, minCwnd);
		c.cwnd := c.ssthresh
	END OnLossCc;

	(* --- подбор размера датаграммы (RFC 8899; ADR 0185) --- *)

	PROCEDURE (c: Conn) MtuNext (), NEW;
		(* следующий размер зонда или конец поиска *)
	BEGIN
		c.mtuFails := 0;
		IF c.mtuHi - c.mtuLo < mtuStep THEN c.mtuState := 2 ELSE c.mtuTry := (c.mtuLo + c.mtuHi + 1) DIV 2 END
	END MtuNext;

	PROCEDURE (c: Conn) MtuReset (hi: INTEGER), NEW;
		(* к 1200 и поиск заново с верхом hi; до подтверждения рукопожатия поиск не начат. Чёрная дыра: blackPto PTO подряд
		   (OnLossTimeout) или blackLost потерь пакетов больше 1200 без подтверждённого такого между ними (DetectLost) *)
	BEGIN
		c.mtu := minInitial; c.mtuLo := minInitial; c.mtuWait := FALSE; c.mtuFails := 0; c.bigLost := 0;
		IF c.mtuState = 0 THEN RETURN END;
		c.mtuHi := hi; c.mtuTry := hi; c.mtuState := 1;
		IF hi - minInitial < mtuStep THEN c.mtuState := 2 END
	END MtuReset;

	PROCEDURE (c: Conn) MtuStart (), NEW;
		VAR hi: LONGINT;
	BEGIN
		hi := c.MtuCap(); IF c.pMaxUdp < hi THEN hi := c.pMaxUdp END;
		c.mtuState := 1; c.MtuReset(SHORT(hi))
	END MtuStart;

	PROCEDURE (c: Conn) MtuAcked (size: INTEGER), NEW;
	BEGIN
		c.mtuWait := FALSE;
		IF (c.mtuState # 1) OR (size <= c.mtuLo) THEN RETURN END;
		c.mtuLo := size; IF size > c.mtu THEN c.mtu := size END;
		c.MtuNext()
	END MtuAcked;

	PROCEDURE (c: Conn) MtuLost (size: INTEGER), NEW;
	BEGIN
		c.mtuWait := FALSE;
		IF (c.mtuState # 1) OR (size # c.mtuTry) THEN RETURN END;
		INC(c.mtuFails);
		IF c.mtuFails >= mtuTries THEN c.mtuHi := size - 1; c.MtuNext() END
	END MtuLost;

	(* --- завершённые потоки --- *)

	PROCEDURE (c: Conn) CheckDone (f: Stream), NEW;
		VAR t, k: INTEGER; i: LONGINT;
	BEGIN
		IF f.crypto THEN RETURN END;
		IF ~f.sdone & ((f.finQ & f.finAcked & (f.sbase = f.send)) OR f.resetAcked & (f.sbase >= f.srel)) THEN f.sdone := TRUE END;
		IF ~f.rdone & (f.Reset() OR ((f.rfin >= 0) & (f.rbase = f.rfin))) THEN f.rdone := TRUE END;
		IF f.sdone & f.rdone THEN
			t := SHORT(f.id MOD 4); i := f.id DIV 4;
			IF c.st[t][SHORT(i)] = f THEN
				c.st[t][SHORT(i)] := NIL;
				IF (t MOD 2 = 0) = c.client THEN
					(* свой поток: лимит второй стороны не меняется *)
				ELSE
					k := t DIV 2;
					INC(c.closedIn[k]); INC(c.inLimit[k]); c.needMaxStreams[k] := TRUE
				END
			END
		END
	END CheckDone;

	(* --- повтор потерянного --- *)

	PROCEDURE (c: Conn) Requeue (lv: INTEGER; s: Sent), NEW;
		(* кадры потерянного пакета снова ждут отправки *)
		VAR i, k: INTEGER; f: Stream;
	BEGIN
		FOR i := 0 TO s.ni - 1 DO
			CASE s.ik[i] OF
				kCrypto: c.sp[lv].cr.slost.Add(s.ia[i], s.ia[i] + s.ib[i] - 1)
			| kStream, kStreamFin:
					f := c.Find(s.ia[i]);
					IF f # NIL THEN
						IF s.ic[i] > 0 THEN f.slost.Add(s.ib[i], s.ib[i] + s.ic[i] - 1) END;
						IF f.resetQ THEN IF f.send > f.srel THEN f.slost.Remove(f.srel, f.send - 1) END END;	(* после сброса повторяется только надёжная часть *)
						IF (s.ik[i] = kStreamFin) & ~f.finAcked THEN f.finLost := TRUE END
					END
			(* пределы (RFC 9000, 13.3): повторяется текущий, если его ещё не подтвердила другая копия *)
			| kMaxData: IF (c.maxDataAcked < c.recvMax) OR (mutRequeueAcked IN mutations) THEN c.needMaxData := TRUE END
			| kMaxStream:
					f := c.Find(s.ia[i]);
					IF (f # NIL) & ((f.msdAcked < f.rmax) OR (mutRequeueAcked IN mutations)) THEN f.needMsd := TRUE END
			| kMaxStreams:
					k := SHORT(s.ia[i]);
					IF (c.maxStreamsAcked[k] < c.inLimit[k]) OR (mutRequeueAcked IN mutations) THEN c.needMaxStreams[k] := TRUE END
			| kHsDone: IF ~c.hsDoneAcked OR (mutRequeueAcked IN mutations) THEN c.hsDoneQ := TRUE END
			| kReset: f := c.Find(s.ia[i]); IF f # NIL THEN f.resetSent := FALSE END
			| kStop: f := c.Find(s.ia[i]); IF f # NIL THEN f.stopSent := FALSE END
			| kNewCid:
					FOR k := 0 TO maxCids - 1 DO
						IF c.own[k].live & (c.own[k].seq = s.ia[i]) & (~c.own[k].acked OR (mutRequeueAcked IN mutations)) THEN
							c.own[k].sent := FALSE
						END
					END
			| kRetireCid: IF ~c.RetireAcked(s.ia[i]) OR (mutRequeueAcked IN mutations) THEN c.QueueRetire(s.ia[i]) END
			| kPathChal: IF c.prefState = 2 THEN c.prefChalQ := TRUE ELSIF c.chalAt > 0 THEN c.chalQ := TRUE END
			ELSE
			END
		END
	END Requeue;

	PROCEDURE (c: Conn) ItemsAcked (lv: INTEGER; s: Sent), NEW;
		VAR i, k: INTEGER; f: Stream;
	BEGIN
		FOR i := 0 TO s.ni - 1 DO
			CASE s.ik[i] OF
				kCrypto: c.sp[lv].cr.sacked.Add(s.ia[i], s.ia[i] + s.ib[i] - 1); c.sp[lv].cr.Trim()
			| kStream, kStreamFin:
					f := c.Find(s.ia[i]);
					IF f # NIL THEN
						IF s.ic[i] > 0 THEN f.sacked.Add(s.ib[i], s.ib[i] + s.ic[i] - 1); f.Trim(); c.writable := TRUE END;
						IF s.ik[i] = kStreamFin THEN f.finAcked := TRUE END;
						c.CheckDone(f)
					END
			| kReset:
					f := c.Find(s.ia[i]);
					IF f # NIL THEN f.resetAcked := TRUE; c.CheckDone(f) END
			| kHsDone: c.hsDoneAcked := TRUE
			| kMaxData: IF s.ib[i] > c.maxDataAcked THEN c.maxDataAcked := s.ib[i] END
			| kMaxStream: f := c.Find(s.ia[i]); IF (f # NIL) & (s.ib[i] > f.msdAcked) THEN f.msdAcked := s.ib[i] END
			| kMaxStreams: k := SHORT(s.ia[i]); IF s.ib[i] > c.maxStreamsAcked[k] THEN c.maxStreamsAcked[k] := s.ib[i] END
			| kNewCid: FOR k := 0 TO maxCids - 1 DO IF c.own[k].live & (c.own[k].seq = s.ia[i]) THEN c.own[k].acked := TRUE END END
			| kRetireCid:
					IF ~c.RetireAcked(s.ia[i]) THEN
						c.retAcked[c.nRetAcked MOD LEN(c.retAcked)] := s.ia[i]; INC(c.nRetAcked)
					END
			ELSE
			END
		END
	END ItemsAcked;

	(* --- пространства: сброс ключей, таймер потерь --- *)

	PROCEDURE (c: Conn) SetLossTimer (), NEW;
		VAR lv, i: INTEGER; t, best, pto: LONGINT; any: BOOLEAN; sp: Space; sh: INTEGER;
	BEGIN
		c.lossTimer := -1;
		best := -1;
		FOR lv := 0 TO 2 DO
			sp := c.sp[lv];
			IF ~sp.gone & (sp.lossTime >= 0) & ((best < 0) OR (sp.lossTime < best)) THEN best := sp.lossTime END
		END;
		IF best >= 0 THEN c.lossTimer := best; RETURN END;
		any := FALSE;
		FOR lv := 0 TO 2 DO
			sp := c.sp[lv];
			IF ~sp.gone THEN
				FOR i := 0 TO sp.ns - 1 DO IF sp.sent[i].elicit & sp.sent[i].inflight THEN any := TRUE END END
			END
		END;
		IF ~any THEN
			IF c.client & ~c.confirmed & ~c.sp[lvInit].gone OR c.client & ~c.confirmed & ~c.sp[lvHs].gone THEN
				IF c.hsKeys & ~c.sp[lvHs].gone THEN lv := lvHs ELSE lv := lvInit END;
				pto := c.PtoBase(lv);
				FOR i := 1 TO c.ptoCount DO pto := pto * 2 END;
				c.lossTimer := c.now + pto
			END;
			RETURN
		END;
		best := -1;
		FOR lv := 0 TO 2 DO
			sp := c.sp[lv];
			IF ~sp.gone & ((lv < lvApp) OR c.confirmed) THEN
				any := FALSE;
				FOR i := 0 TO sp.ns - 1 DO IF sp.sent[i].elicit & sp.sent[i].inflight THEN any := TRUE END END;
				IF any THEN
					pto := c.PtoBase(lv);
					FOR i := 1 TO c.ptoCount DO pto := pto * 2 END;
					t := sp.lastElicit + pto;
					IF (best < 0) OR (t < best) THEN best := t END
				END
			END
		END;
		c.lossTimer := best
	END SetLossTimer;

	PROCEDURE (c: Conn) DropSpace (lv: INTEGER), NEW;
		(* ключи уровня отброшены (RFC 9001, 4.9): его пакеты забыты, окно освобождено *)
		VAR sp: Space; i: INTEGER;
	BEGIN
		sp := c.sp[lv];
		IF sp.gone THEN RETURN END;
		FOR i := 0 TO sp.ns - 1 DO
			IF sp.sent[i].inflight THEN DEC(c.inflight, sp.sent[i].size) END;
			sp.sent[i] := NIL
		END;
		sp.ns := 0; sp.gone := TRUE; sp.rx := NIL; sp.tx := NIL; sp.lossTime := -1; sp.ackPending := FALSE;
		sp.ackNow := FALSE; sp.cr := NIL;
		c.ptoCount := 0;
		c.SetLossTimer()
	END DropSpace;

	PROCEDURE (c: Conn) DetectLost (lv: INTEGER), NEW;
		(* RFC 9002, 6.1: потерян пакет, отставший от подтверждённого на 3 номера или на 9/8 RTT *)
		VAR sp: Space; i, j: INTEGER; s: Sent; delay, lostSend, last: LONGINT; lost, pers: BOOLEAN; rt: LONGINT;
			pcDur, pcStart, pcPn: LONGINT;
	BEGIN
		sp := c.sp[lv];
		IF sp.gone THEN RETURN END;
		sp.lossTime := -1;
		IF c.hasRtt THEN rt := Max(c.latestRtt, c.srtt) ELSE rt := initialRtt END;
		delay := Max((rt * 9) DIV 8, granularity);
		lostSend := c.now - delay;
		lost := FALSE; last := -1; j := 0;
		(* устойчивая перегрузка (RFC 9002, 7.6): потеряны все пакеты, вызывающие ACK, за период не короче трёх PTO без
		   удвоений, начатый после первого замера RTT. «Ничего между не подтверждено» — потерянные идут подряд по номерам:
		   подтверждённые и прежде потерянные из sent уже убраны и рвут цепочку (так строже RFC: цепочка из нескольких
		   вызовов не складывается) *)
		pers := FALSE; pcStart := -1; pcPn := -2;
		pcDur := 3 * (c.srtt + Max(4 * c.rttvar, granularity) + c.pMaxAckDelay);
		FOR i := 0 TO sp.ns - 1 DO
			s := sp.sent[i];
			IF s.pn > sp.largestAcked THEN
				sp.sent[j] := s; INC(j)
			ELSIF (s.time <= lostSend) OR (sp.largestAcked >= s.pn + 3) THEN
				IF s.inflight THEN DEC(c.inflight, s.size) END;
				IF s.pn # pcPn + 1 THEN pcStart := -1 END;
				pcPn := s.pn;
				IF s.elicit & (s.mtu = 0) & c.hasRtt & (s.time > c.rttFirst) THEN
					IF pcStart < 0 THEN pcStart := s.time ELSIF s.time - pcStart >= pcDur THEN pers := TRUE END
				END;
				c.Requeue(lv, s);
				IF s.mtu > 0 THEN c.MtuLost(s.mtu)
				ELSIF s.size > minInitial THEN INC(c.bigLost) END;
				(* потеря зонда размера — не признак перегрузки (RFC 9000, 14.4) *)
				IF s.elicit & ((s.mtu = 0) OR (mutProbeCc IN mutations)) THEN
					lost := TRUE; IF s.time > last THEN last := s.time END
				END
			ELSE
				IF (sp.lossTime < 0) OR (s.time + delay < sp.lossTime) THEN sp.lossTime := s.time + delay END;
				pcStart := -1;
				sp.sent[j] := s; INC(j)
			END
		END;
		FOR i := j TO sp.ns - 1 DO sp.sent[i] := NIL END;
		sp.ns := j;
		IF (c.bigLost >= blackLost) & (c.mtu > minInitial) & ~(mutNoBlackHole IN mutations) THEN
			(* чёрная дыра (RFC 8899, 4.3): большие пакеты теряются подряд, а малые доходят *)
			c.MtuReset(c.mtu - 1)
		END;
		IF lost THEN c.OnLossCc(last) END;
		IF pers & ~(mutNoPersistent IN mutations) THEN
			c.cwnd := minCwnd; INC(c.persistent)
		END
	END DetectLost;

	PROCEDURE (c: Conn) OnLossTimeout (), NEW;
		VAR lv, i, k, n: INTEGER; sp: Space; best: LONGINT; t, pto: LONGINT; any, found: BOOLEAN; s: Sent;
	BEGIN
		(* потеря по времени *)
		best := -1; found := FALSE;
		FOR lv := 0 TO 2 DO
			sp := c.sp[lv];
			IF ~sp.gone & (sp.lossTime >= 0) & ((best < 0) OR (sp.lossTime < best)) THEN best := sp.lossTime; k := lv END
		END;
		IF best >= 0 THEN
			c.DetectLost(k); c.SetLossTimer(); RETURN
		END;
		(* PTO: зонд в пространстве с самым ранним сроком *)
		best := -1;
		FOR lv := 0 TO 2 DO
			sp := c.sp[lv];
			IF ~sp.gone & ((lv < lvApp) OR c.confirmed) THEN
				any := FALSE;
				FOR i := 0 TO sp.ns - 1 DO IF sp.sent[i].elicit & sp.sent[i].inflight THEN any := TRUE END END;
				IF any THEN
					pto := c.PtoBase(lv);
					FOR i := 1 TO c.ptoCount DO pto := pto * 2 END;
					t := sp.lastElicit + pto;
					IF (best < 0) OR (t < best) THEN best := t; k := lv; found := TRUE END
				END
			END
		END;
		IF ~found THEN
			(* ничего не в полёте: клиент до подтверждения шлёт зонд в самом высоком уровне рукопожатия *)
			IF c.client & ~c.confirmed THEN
				IF c.hsKeys & ~c.sp[lvHs].gone THEN k := lvHs ELSE k := lvInit END;
				c.probeLv := k; c.probes := 1;
				INC(c.ptoCount)
			END;
			c.SetLossTimer(); RETURN
		END;
		INC(c.ptoCount);
		IF (c.ptoCount >= blackPto) & (c.mtu > minInitial) & ~(mutNoBlackHole IN mutations) THEN
			(* чёрная дыра (RFC 8899, 4.3): большие датаграммы перестали доходить *)
			c.MtuReset(c.mtu - 1)
		END;
		c.probeLv := k; c.probes := 2;
		(* два самых старых пакета уровня с кадрами на повтор идут на повтор, их кадры уйдут в зонде. Пакеты из одного ACK
		   и зонды размера пропускаются: иначе, пока они старше всех, повтора нет вовсе — HANDSHAKE_DONE из потерянного
		   пакета не уходил ни в одном зонде, и клиент без подтверждения рукопожатия не слал зондов 1-RTT (ADR 0207) *)
		sp := c.sp[k]; i := 0; n := 0;
		WHILE (i < sp.ns) & (n < 2) DO
			s := sp.sent[i];
			IF s.elicit & ((s.mtu = 0) OR (mutPtoOldestAny IN mutations)) THEN c.Requeue(k, s); INC(n)
			ELSIF mutPtoOldestAny IN mutations THEN INC(n)
			END;
			INC(i)
		END;
		c.SetLossTimer()
	END OnLossTimeout;

	(* --- подтверждения --- *)

	PROCEDURE (c: Conn) HandleAck (lv: INTEGER; IN b: ARRAY OF BYTE; VAR p: INTEGER; end: INTEGER; ecn: BOOLEAN): BOOLEAN, NEW;
		VAR sp: Space; largest, delay, cnt, first, lo, hi, gap, len, v: LONGINT; k: LONGINT; i, j: INTEGER; s, lp: Sent;
			elicitNew, any: BOOLEAN; dms: LONGINT;
	BEGIN
		sp := c.sp[lv];
		IF ~W.GetVar(b, p, end, largest) OR ~W.GetVar(b, p, end, delay) OR ~W.GetVar(b, p, end, cnt)
			OR ~W.GetVar(b, p, end, first) THEN RETURN FALSE END;
		IF (first > largest) OR (cnt > 1000) THEN RETURN FALSE END;
		ackr.Clear();
		hi := largest; lo := hi - first; ackr.Add(lo, hi);
		k := 0;
		WHILE k < cnt DO
			IF ~W.GetVar(b, p, end, gap) OR ~W.GetVar(b, p, end, len) THEN RETURN FALSE END;
			hi := lo - gap - 2;
			IF hi < 0 THEN RETURN FALSE END;
			lo := hi - len;
			IF lo < 0 THEN RETURN FALSE END;
			ackr.Add(lo, hi);
			INC(k)
		END;
		IF ecn THEN
			IF ~W.GetVar(b, p, end, v) OR ~W.GetVar(b, p, end, v) OR ~W.GetVar(b, p, end, v) THEN RETURN FALSE END
		END;
		IF largest >= sp.nextPn THEN RETURN FALSE END;		(* подтверждено неотправленное *)
		lp := NIL; elicitNew := FALSE; j := 0; any := FALSE;
		FOR i := 0 TO sp.ns - 1 DO
			s := sp.sent[i];
			IF ackr.Contains(s.pn) THEN
				any := TRUE;
				IF s.pn = largest THEN lp := s END;
				IF s.elicit THEN elicitNew := TRUE END;
				IF s.mtu > 0 THEN c.MtuAcked(s.mtu) END;
				IF s.size > minInitial THEN c.bigLost := 0 END;
				IF s.ackL > sp.ackSeen THEN sp.ackSeen := s.ackL END;
				c.ItemsAcked(lv, s);
				c.OnAcked(s)
			ELSE
				sp.sent[j] := s; INC(j)
			END
		END;
		FOR i := j TO sp.ns - 1 DO sp.sent[i] := NIL END;
		sp.ns := j;
		IF largest > sp.largestAcked THEN sp.largestAcked := largest END;
		IF (lp # NIL) & elicitNew THEN
			IF lv = lvApp THEN
				dms := ASH(delay, SHORT(c.pAckExp)) DIV 1000
			ELSE dms := 0 END;
			c.UpdateRtt(Max(c.now - lp.time, granularity), dms)
		END;
		c.DetectLost(lv);
		(* RFC 9002, A.7: счёт PTO сбрасывает только подтверждение нового пакета; повтор старого ACK — нет (иначе чёрная
		   дыра больших пакетов не видна по PTO) *)
		IF any THEN
			c.ptoCount := 0;
			(* зонды PTO, ещё не ушедшие, больше не нужны: подтверждение пришло. Иначе второй зонд после ACK — новый пакет
			   в полёте, и при его потере PTO снова шлёт два зонда, без конца (ADR 0205) *)
			IF ~(mutProbeAfterAck IN mutations) THEN c.probes := 0 END
		END;
		c.SetLossTimer();
		RETURN TRUE
	END HandleAck;

	PROCEDURE (c: Conn) WriteAck (sp: Space; VAR b: ARRAY OF BYTE; VAR p: INTEGER; pend: INTEGER): BOOLEAN, NEW;
		VAR r: W.Ranges; largest, delay, prevLo: LONGINT; nfit, k, i: INTEGER;
	BEGIN
		r := sp.recvd;
		IF (r.n = 0) OR (p + 40 > pend) THEN RETURN FALSE END;
		nfit := (pend - p - 40) DIV 16;
		IF nfit > r.n - 1 THEN nfit := r.n - 1 END;
		IF nfit > 40 THEN nfit := 40 END;
		(* диапазоны ниже наибольшего номера из ACK, который вторая сторона подтвердила, она уже знает (RFC 9000, 13.2.4) *)
		IF ~(mutAckAllRanges IN mutations) THEN
			WHILE (nfit > 0) & (r.Hi(r.n - 1 - nfit) < sp.ackSeen) DO DEC(nfit) END
		END;
		largest := r.Hi(r.n - 1);
		delay := ((c.now - sp.largestRecvTime) * 1000) DIV 8;
		IF delay < 0 THEN delay := 0 END;
		b[p] := fAck; INC(p);
		W.PutVar(b, p, largest); W.PutVar(b, p, delay); W.PutVar(b, p, nfit);
		W.PutVar(b, p, largest - r.Lo(r.n - 1));
		prevLo := r.Lo(r.n - 1);
		FOR k := 1 TO nfit DO
			i := r.n - 1 - k;
			W.PutVar(b, p, prevLo - r.Hi(i) - 2);
			W.PutVar(b, p, r.Hi(i) - r.Lo(i));
			prevLo := r.Lo(i)
		END;
		INC(c.ackFrames); INC(c.ackRanges, nfit + 1);
		RETURN TRUE
	END WriteAck;

	(* --- потоки: создание и окна --- *)

	PROCEDURE (c: Conn) NewState (id: LONGINT): Stream, NEW;
		(* поток со своими пределами: окно приёма из Config, предел отправки из параметров второй стороны *)
		VAR f: Stream; t: INTEGER; local: BOOLEAN;
	BEGIN
		t := SHORT(id MOD 4);
		f := NewStream(id, FALSE);
		f.rmax := c.cfg.streamData; f.cap := c.cfg.sendBuf;
		local := ((t MOD 2) = 0) = c.client;
		IF t >= 2 THEN
			f.smax := c.pUni;
			IF local THEN f.rdone := TRUE ELSE f.sdone := TRUE END
		ELSIF local THEN f.smax := c.pBidiRemote
		ELSE f.smax := c.pBidiLocal END;
		RETURN f
	END NewState;

	PROCEDURE (c: Conn) StreamFor (id: LONGINT; OUT err: BOOLEAN): Stream, NEW;
		(* поток, которому адресован кадр второй стороны; peer-инициированные создаются по мере надобности;
		   NIL без err — поток уже закрыт и забыт *)
		VAR t, k: INTEGER; idx, j: LONGINT; f: Stream; local: BOOLEAN;
	BEGIN
		err := FALSE;
		t := SHORT(id MOD 4); idx := id DIV 4;
		local := ((t MOD 2) = 0) = c.client;
		IF local THEN
			IF idx >= c.cnt[t] THEN err := TRUE; RETURN NIL END;
			RETURN c.Find(id)
		END;
		k := t DIV 2;
		IF idx >= c.inLimit[k] THEN err := TRUE; RETURN NIL END;
		IF idx >= c.cnt[t] THEN
			FOR j := c.cnt[t] TO idx DO
				c.Store(c.NewState(j * 4 + t))
			END;
			c.cnt[t] := idx + 1
		END;
		RETURN c.Find(id)
	END StreamFor;

	PROCEDURE (c: Conn) Window (f: Stream), NEW;
		(* окна приёма растут по мере чтения (RFC 9000, 4.2) *)
	BEGIN
		IF (f.rfin < 0) & ~f.rreset & (f.rmax - f.rbase < c.cfg.streamData DIV 2) THEN
			f.rmax := f.rbase + c.cfg.streamData; f.needMsd := TRUE
		END;
		IF c.recvMax - c.consumed < c.cfg.maxData DIV 2 THEN
			c.recvMax := c.consumed + c.cfg.maxData; c.needMaxData := TRUE
		END
	END Window;

	(* --- закрытие --- *)

	PROCEDURE (c: Conn) PtoTotal (): LONGINT, NEW;
		VAR d: LONGINT; i: INTEGER;
	BEGIN
		d := c.PtoBase(lvApp);
		RETURN 3 * d
	END PtoTotal;

	PROCEDURE (c: Conn) IdleDue (): LONGINT, NEW;
		(* срок простоя: idleAt — начало простоя плюс max_idle_timeout; не раньше трёх текущих PTO (с удвоениями) от начала
		   (RFC 9000, 10.1), но не дальше десяти max_idle_timeout (иначе с пропавшей второй стороной удвоения PTO держали бы
		   соединение без конца). На пути с потерями RTT и PTO растут, и простой иначе закрывал бы соединение, пока стороны
		   ждут зонда (ADR 0207). Считается при каждой проверке: PTO растёт и после начала простоя *)
		VAR d: LONGINT; i: INTEGER;
	BEGIN
		IF mutIdleNoPto IN mutations THEN RETURN c.idleAt END;
		d := 3 * c.PtoBase(lvApp); i := 0;
		WHILE (i < c.ptoCount) & (d < 10 * c.idleMs) DO d := 2 * d; INC(i) END;
		RETURN c.idleAt - c.idleMs + Max(c.idleMs, Min(d, 10 * c.idleMs))
	END IdleDue;

	PROCEDURE (c: Conn) Enter (st: INTEGER), NEW;
		(* closing: свой CONNECTION_CLOSE ушёл; draining: получен чужой — молчим; оба ждут 3 × PTO *)
	BEGIN
		IF c.state >= st THEN RETURN END;
		c.state := st;
		c.closeAt := c.now + c.PtoTotal()
	END Enter;

	PROCEDURE (c: Conn) RemoteClose (code: LONGINT; app: BOOLEAN), NEW;
		VAR a: App;
	BEGIN
		IF c.state >= stDraining THEN RETURN END;
		c.closeCode := code; c.closeApp := app; c.closeRemote := TRUE; c.closeQ := FALSE;
		c.Enter(stDraining);
		a := c.app;
		IF a # NIL THEN c.app := NIL; a.Closed(c, code, TRUE, app) END
	END RemoteClose;

	(* --- идентификаторы соединения и проверка пути (RFC 9000, 5.1, 8.2, 9) --- *)

	PROCEDURE (c: Conn) Challenge (), NEW;
		(* PATH_CHALLENGE на текущий адрес; срок проверки — 3 × PTO, не меньше 6 начальных RTT (8.2.4) *)
	BEGIN
		Rand(c.chal, 8); c.chalQ := TRUE; c.pathOk := FALSE;
		c.chalAt := c.now + Max(c.PtoTotal(), 6 * initialRtt)
	END Challenge;

	PROCEDURE (c: Conn) PathValid (), NEW;
	BEGIN
		c.pathOk := TRUE; c.chalAt := 0; c.chalQ := FALSE;
		IF c.validating THEN c.validating := FALSE; c.prevPeer := c.peer END
	END PathValid;

	PROCEDURE (c: Conn) MoveTo (addr: LONGINT; len: INTEGER), NEW;
		(* сервер: наибольший незондирующий пакет пришёл с нового адреса (9.3): отвечаем туда, проверяем путь, окно и RTT
		   сначала; на прежний проверенный адрес возвращаемся без проверки *)
	BEGIN
		IF c.validating & (addr = c.prevPeer) THEN
			c.peer := addr; c.validating := FALSE; c.chalAt := 0; c.chalQ := FALSE; c.pathOk := TRUE; INC(c.migrations); RETURN
		END;
		IF ~c.validating THEN c.prevPeer := c.peer END;
		c.peer := addr; c.validating := TRUE; c.pathRecv := len; c.pathSent := 0;
		c.Challenge();
		c.cwnd := initCwnd; c.ssthresh := MAX(LONGINT); c.recStart := c.now;
		c.hasRtt := FALSE; c.srtt := initialRtt; c.rttvar := initialRtt DIV 2;
		IF c.mtuState # 0 THEN c.MtuStart() END;	(* новый путь: размер с 1200 (RFC 9000, 14.2) *)
		(* вторая сторона перешла на другой наш идентификатор — и мы на другой её (9.5) *)
		IF c.pktSeq # c.peerSeq THEN IF c.SwitchCid() THEN END END;
		INC(c.migrations)
	END MoveTo;

	PROCEDURE (c: Conn) UsePref (), NEW;
		(* путь к предпочтительному адресу подтверждён: туда — с его идентификатором, прежний идентификатор отозвать (9.5);
		   окно и RTT — сначала (9.4) *)
		VAR i, k: INTEGER;
	BEGIN
		c.chalAt := 0; c.prefChalQ := FALSE; c.pathOk := TRUE;
		k := -1; FOR i := 0 TO maxCids - 1 DO IF c.pc[i].live & (c.pc[i].seq = 1) THEN k := i END END;
		IF k >= 0 THEN
			FOR i := 0 TO maxCids - 1 DO
				IF c.pc[i].live & (c.pc[i].seq = c.pcSeq) & (i # k) THEN c.pc[i].live := FALSE; c.QueueRetire(c.pcSeq) END
			END;
			Copy(c.pc[k].id, 0, c.dcid, 0, c.pc[k].len); c.dlen := c.pc[k].len; c.pcSeq := 1
		END;
		c.prevPeer := c.peer; c.peer := c.prefAddr; c.prefState := 3; INC(c.migrations);
		c.cwnd := initCwnd; c.ssthresh := MAX(LONGINT); c.recStart := c.now;
		c.hasRtt := FALSE; c.srtt := initialRtt; c.rttvar := initialRtt DIV 2;
		IF c.mtuState # 0 THEN c.MtuStart() END	(* новый путь: размер с 1200 (RFC 9000, 14.2) *)
	END UsePref;

	PROCEDURE (c: Conn) StartPref (), NEW;
		(* клиент, рукопожатие подтверждено: проверить путь к предпочтительному адресу сервера (9.6.1) — зонд с идентификатором
		   из preferred_address, отдельной датаграммой туда *)
	BEGIN
		IF mutPrefNoProbe IN mutations THEN c.UsePref(); RETURN END;
		Rand(c.chal, 8); c.prefChalQ := TRUE; c.prefState := 2; c.pathOk := FALSE;
		c.chalAt := c.now + Max(c.PtoTotal(), 6 * initialRtt)
	END StartPref;

	PROCEDURE (c: Conn) Migrate* (): BOOLEAN, NEW;
		(** Клиент: перед сменой своего адреса перейти на новый идентификатор сервера (9.5) и послать PING; FALSE — запасного
			идентификатора нет или сервер запретил миграцию (disable_active_migration; после перехода на предпочтительный адрес
			запрет снят, RFC 9000, 18.2). Адрес меняет сам вызывающий (сокет). *)
	BEGIN
		IF ~c.client OR ~c.hsDone OR (c.state # stOpen) THEN RETURN FALSE END;
		IF c.pNoMig & ~(mutIgnoreNoMig IN mutations) & ((c.prefState # 3) OR (mutNoMigAfterPref IN mutations)) THEN RETURN FALSE END;
		IF ~c.SwitchCid() THEN RETURN FALSE END;
		c.pingQ := TRUE;
		RETURN TRUE
	END Migrate;

	PROCEDURE (c: Conn) ProbePath* (), NEW;
		(** Послать PATH_CHALLENGE (проверка пути со своей стороны); ответ — pathOk. *)
	BEGIN
		IF c.hsDone & (c.state = stOpen) THEN c.Challenge() END
	END ProbePath;

	(* --- разбор кадров --- *)

	PROCEDURE (c: Conn) PutDatagram (IN b: ARRAY OF BYTE; pos, n: INTEGER), NEW;
		(* принятая датаграмма в кольцо приёма; кольцо полно или она не помещается — отброшена *)
		VAR i, at: INTEGER;
	BEGIN
		IF (c.drCount = dqSlots) OR (n > dqSlot) THEN INC(c.dgramDropped); RETURN END;
		IF c.drq = NIL THEN NEW(c.drq, dqSlots * dqSlot) END;
		at := (c.drHead + c.drCount) MOD dqSlots;
		S.MOVE(S.ADR(b[pos]), S.ADR(c.drq[at * dqSlot]), n);
		c.drLen[at] := n; INC(c.drCount)
	END PutDatagram;

	PROCEDURE (c: Conn) Frames (lv: INTEGER; IN b: ARRAY OF BYTE; p, end: INTEGER; OUT elicit: BOOLEAN): BOOLEAN, NEW;
		VAR t, v, id, off, len, code, fsz, lim, rel: LONGINT; ft, n, i, cl: INTEGER; f: Stream; err, fin, ok: BOOLEAN;
			sp: Space; delta, e: LONGINT; k, fp: INTEGER;
	BEGIN
		elicit := FALSE; sp := c.sp[lv];
		WHILE p < end DO
			fp := p;
			IF ~W.GetVar(b, p, end, t) OR (t > 255) THEN c.Fail(eFrame, "bad frame type"); RETURN FALSE END;
			ft := SHORT(t);
			IF (lv < lvApp) & ~((ft = fPadding) OR (ft = fPing) OR (ft = fAck) OR (ft = fAckEcn) OR (ft = fCrypto) OR (ft = fCloseT)) THEN
				c.Fail(eProto, "frame not allowed at this level"); RETURN FALSE
			END;
			IF ~((ft = fPadding) OR (ft = fAck) OR (ft = fAckEcn) OR (ft = fCloseT) OR (ft = fCloseA)) THEN elicit := TRUE END;
			IF ~((ft = fPadding) OR (ft = fPathChallenge) OR (ft = fPathResponse) OR (ft = fNewCid)) THEN c.nonProbe := TRUE END;
			IF c.inZero & ((ft = fAck) OR (ft = fAckEcn) OR (ft = fCrypto) OR (ft = fHsDone) OR (ft = fToken)
				OR (ft = fPathResponse) OR (ft = fRetireCid)) THEN
				c.Fail(eProto, "frame not allowed in 0-RTT"); RETURN FALSE
			END;
			CASE ft OF
				fPadding:
					WHILE (p < end) & (b[p] = 0) DO INC(p) END
			| fPing:
			| fAck, fAckEcn:
					IF ~c.HandleAck(lv, b, p, end, ft = fAckEcn) THEN c.Fail(eProto, "bad ACK"); RETURN FALSE END
			| fReset, fResetAt:
					IF ~W.GetVar(b, p, end, id) OR ~W.GetVar(b, p, end, code) OR ~W.GetVar(b, p, end, fsz) THEN
						c.Fail(eFrame, "bad RESET_STREAM"); RETURN FALSE END;
					rel := 0;
					IF ft = fResetAt THEN
						(* draft-ietf-quic-reliable-stream-reset, 4: без объявленного параметра — нарушение протокола;
						   надёжный размер больше конечного — ошибка кодировки кадра *)
						IF ~W.GetVar(b, p, end, rel) THEN c.Fail(eFrame, "bad RESET_STREAM_AT"); RETURN FALSE END;
						IF ~c.cfg.resetAt THEN c.Fail(eProto, "RESET_STREAM_AT not negotiated"); RETURN FALSE END;
						IF rel > fsz THEN c.Fail(eFrame, "RESET_STREAM_AT reliable size"); RETURN FALSE END
					END;
					f := c.StreamFor(id, err);
					IF err THEN c.Fail(eStreamState, "RESET_STREAM on unopened stream"); RETURN FALSE END;
					IF f # NIL THEN
						IF ((f.rfin >= 0) & (f.rfin # fsz)) OR (fsz < f.rhigh) OR (f.sdone & f.rdone) THEN
							c.Fail(eFinalSize, "RESET_STREAM final size"); RETURN FALSE END;
						delta := fsz - f.rhigh;
						IF delta > 0 THEN
							INC(c.recvTotal, delta); f.rhigh := fsz;
							IF c.recvTotal > c.recvMax THEN c.Fail(eFlow, "connection flow control"); RETURN FALSE END
						END;
						(* повторный сброс: код первого; надёжный размер только уменьшается (там же, 5.2) *)
						IF ~f.rreset THEN f.rresetCode := code; f.rrel := rel
						ELSIF rel < f.rrel THEN f.rrel := rel
						END;
						IF ft = fResetAt THEN f.rAt := TRUE END;
						f.rreset := TRUE; f.rfin := fsz;
						c.Notify(f)
					END
			| fStop:
					IF ~W.GetVar(b, p, end, id) OR ~W.GetVar(b, p, end, code) THEN c.Fail(eFrame, "bad STOP_SENDING"); RETURN FALSE END;
					f := c.StreamFor(id, err);
					IF err THEN c.Fail(eStreamState, "STOP_SENDING on unopened stream"); RETURN FALSE END;
					IF (f # NIL) & ~f.sdone THEN
						IF (id MOD 4 >= 2) & (((id MOD 2) = 0) # c.client) THEN
							c.Fail(eStreamState, "STOP_SENDING on receive-only stream"); RETURN FALSE END;
						f.stopped := TRUE; f.stopCode := code;
						IF ~f.resetSent THEN f.resetQ := TRUE; f.resetCode := code END;
						c.Notify(f)
					END
			| fCrypto:
					IF ~W.GetVar(b, p, end, off) OR ~W.GetVar(b, p, end, len) OR (p + len > end) THEN
						c.Fail(eFrame, "bad CRYPTO"); RETURN FALSE END;
					IF off + len > 131072 THEN c.Fail(eCryptoBuf, "CRYPTO buffer"); RETURN FALSE END;
					IF sp.cr # NIL THEN
						sp.cr.Put(off, b, p, SHORT(len), FALSE, err);
						INC(p, SHORT(len));
						c.TlsInput(lv);
						IF c.state # stOpen THEN RETURN FALSE END
					ELSE INC(p, SHORT(len)) END
			| fToken:
					IF ~c.client THEN c.Fail(eProto, "NEW_TOKEN from client"); RETURN FALSE END;
					IF ~W.GetVar(b, p, end, len) OR (p + len > end) THEN c.Fail(eFrame, "bad NEW_TOKEN"); RETURN FALSE END;
					INC(p, SHORT(len))
			| 8..15:
					IF ~W.GetVar(b, p, end, id) THEN c.Fail(eFrame, "bad STREAM"); RETURN FALSE END;
					off := 0;
					IF ODD(ft DIV 4) & ~W.GetVar(b, p, end, off) THEN c.Fail(eFrame, "bad STREAM"); RETURN FALSE END;
					IF ODD(ft DIV 2) THEN
						IF ~W.GetVar(b, p, end, len) OR (p + len > end) THEN c.Fail(eFrame, "bad STREAM"); RETURN FALSE END
					ELSE len := end - p END;
					fin := ODD(ft);
					IF off + len > W.maxVar THEN c.Fail(eFinalSize, "STREAM offset"); RETURN FALSE END;
					IF (id MOD 4 >= 2) & (((id MOD 2) = 0) = c.client) THEN
						c.Fail(eStreamState, "STREAM on send-only stream"); RETURN FALSE END;
					f := c.StreamFor(id, err);
					IF err THEN
						IF ((id MOD 2) = 0) = c.client THEN c.Fail(eStreamState, "STREAM on unopened stream")
						ELSE c.Fail(eStreamLimit, "stream limit") END;
						RETURN FALSE
					END;
					IF f # NIL THEN
						IF off + len > f.rmax THEN c.Fail(eFlow, "stream flow control"); RETURN FALSE END;
						delta := off + len - f.rhigh;
						IF delta > 0 THEN
							INC(c.recvTotal, delta);
							IF c.recvTotal > c.recvMax THEN c.Fail(eFlow, "connection flow control"); RETURN FALSE END
						END;
						f.Put(off, b, p, SHORT(len), fin, err);
						IF err THEN c.Fail(eFinalSize, "final size"); RETURN FALSE END;
						c.Notify(f)
					END;
					INC(p, SHORT(len))
			| fMaxData:
					IF ~W.GetVar(b, p, end, v) THEN c.Fail(eFrame, "bad MAX_DATA"); RETURN FALSE END;
					IF v > c.sendMax THEN c.sendMax := v; c.writable := TRUE END
			| fMaxStreamData:
					IF ~W.GetVar(b, p, end, id) OR ~W.GetVar(b, p, end, v) THEN c.Fail(eFrame, "bad MAX_STREAM_DATA"); RETURN FALSE END;
					IF (id MOD 4 >= 2) & (((id MOD 2) = 0) # c.client) THEN
						c.Fail(eStreamState, "MAX_STREAM_DATA on receive-only stream"); RETURN FALSE END;
					f := c.StreamFor(id, err);
					IF err THEN c.Fail(eStreamState, "MAX_STREAM_DATA on unopened stream"); RETURN FALSE END;
					IF (f # NIL) & (v > f.smax) THEN f.smax := v; c.writable := TRUE END
			| fMaxStreamsBidi, fMaxStreamsUni:
					IF ~W.GetVar(b, p, end, v) OR (v > 1152921504606846976) THEN c.Fail(eFrame, "bad MAX_STREAMS"); RETURN FALSE END;
					k := ft - fMaxStreamsBidi;
					IF v > c.peerLimit[k] THEN c.peerLimit[k] := v; c.writable := TRUE END
			| fDataBlocked:
					IF ~W.GetVar(b, p, end, v) THEN c.Fail(eFrame, "bad DATA_BLOCKED"); RETURN FALSE END
			| fStreamDataBlocked:
					IF ~W.GetVar(b, p, end, id) OR ~W.GetVar(b, p, end, v) THEN c.Fail(eFrame, "bad STREAM_DATA_BLOCKED"); RETURN FALSE END
			| fStreamsBlockedBidi, fStreamsBlockedUni:
					IF ~W.GetVar(b, p, end, v) THEN c.Fail(eFrame, "bad STREAMS_BLOCKED"); RETURN FALSE END
			| fNewCid:
					IF ~W.GetVar(b, p, end, v) OR ~W.GetVar(b, p, end, id) OR (p >= end) THEN c.Fail(eFrame, "bad NEW_CONNECTION_ID"); RETURN FALSE END;
					cl := b[p] MOD 256; INC(p);
					IF (cl < 1) OR (cl > 20) OR (p + cl + 16 > end) OR (id > v) THEN c.Fail(eFrame, "bad NEW_CONNECTION_ID"); RETURN FALSE END;
					IF (c.dlen = 0) OR ~c.PeerCid(v, id, b, p, cl) THEN c.Fail(eCidLimit, "connection ID limit"); RETURN FALSE END;
					INC(p, cl + 16)
			| fRetireCid:
					IF ~W.GetVar(b, p, end, v) THEN c.Fail(eFrame, "bad RETIRE_CONNECTION_ID"); RETURN FALSE END;
					IF v >= c.ownNext THEN c.Fail(eProto, "RETIRE_CONNECTION_ID of unissued"); RETURN FALSE END;
					c.RetireOwn(v)
			| fPathChallenge:
					IF p + 8 > end THEN c.Fail(eFrame, "bad PATH_CHALLENGE"); RETURN FALSE END;
					FOR i := 0 TO 7 DO c.pathResp[i] := b[p + i] END;
					c.pathRespQ := TRUE; c.respTo := c.from; c.respLen := c.fromLen; INC(p, 8);
					IF ~(mutPrefSameLocal IN mutations) THEN c.respLcl := c.lclIn ELSE c.respLcl := c.lcl END
			| fPathResponse:
					IF p + 8 > end THEN c.Fail(eFrame, "bad PATH_RESPONSE"); RETURN FALSE END;
					ok := TRUE; FOR i := 0 TO 7 DO IF b[p + i] # c.chal[i] THEN ok := FALSE END END;
					IF ok & (c.chalAt > 0) THEN
						IF c.prefState = 2 THEN
							(* ответ на зонд предпочтительного адреса — только с него (8.2.2) *)
							IF (c.from = c.prefAddr) & ~(mutPrefNoSwitch IN mutations) THEN c.UsePref() END
						ELSE c.PathValid() END
					END;
					INC(p, 8)
			| fCloseT, fCloseA:
					IF ~W.GetVar(b, p, end, code) THEN c.Fail(eFrame, "bad CONNECTION_CLOSE"); RETURN FALSE END;
					IF ft = fCloseT THEN
						IF ~W.GetVar(b, p, end, v) THEN c.Fail(eFrame, "bad CONNECTION_CLOSE"); RETURN FALSE END
					END;
					IF ~W.GetVar(b, p, end, len) OR (p + len > end) THEN c.Fail(eFrame, "bad CONNECTION_CLOSE"); RETURN FALSE END;
					INC(p, SHORT(len));
					c.RemoteClose(code, ft = fCloseA);
					RETURN FALSE
			| fDgram, fDgramLen:
					IF c.cfg.dgram <= 0 THEN c.Fail(eProto, "DATAGRAM not negotiated"); RETURN FALSE END;
					IF ft = fDgramLen THEN
						IF ~W.GetVar(b, p, end, len) OR (p + len > end) THEN c.Fail(eFrame, "bad DATAGRAM"); RETURN FALSE END
					ELSE len := end - p END;
					IF p + len - fp > c.cfg.dgram THEN c.Fail(eProto, "DATAGRAM too big"); RETURN FALSE END;
					c.PutDatagram(b, p, SHORT(len));
					INC(p, SHORT(len))
			| fHsDone:
					IF ~c.client THEN c.Fail(eProto, "HANDSHAKE_DONE from client"); RETURN FALSE END;
					c.confirmed := TRUE;
					c.DropSpace(lvHs);
					IF c.prefState = 1 THEN c.StartPref() END
			ELSE
				c.Fail(eFrame, "unknown frame type"); RETURN FALSE
			END
		END;
		RETURN TRUE
	END Frames;

	(* --- обновление ключей (RFC 9001, 6) --- *)

	PROCEDURE (c: Conn) NextTx (), NEW;
		(* фаза отправки — следующая *)
		VAR k: C.Keys;
	BEGIN
		c.sp[lvApp].tx.Next(k); c.sp[lvApp].tx := k;
		c.txPhase := 1 - c.txPhase; c.phaseStart := -1; c.phasePkts := 0;
		INC(c.keyUpdates)
	END NextTx;

	PROCEDURE (c: Conn) PeerPhase (pn: LONGINT), NEW;
		(* пакет новой фазы открылся: приём переходит на неё, прошлые ключи живут 3 × PTO для опоздавших; если обновила вторая
		   сторона, отвечаем своим (6.2) *)
		VAR k: C.Keys;
	BEGIN
		c.rxPrev := c.sp[lvApp].rx; c.prevUntil := c.now + c.PtoTotal();
		c.sp[lvApp].rx := c.rxNext; c.rxNext.Next(k); c.rxNext := k;
		c.rxPhase := 1 - c.rxPhase; c.rxPhaseStart := pn;
		IF c.txPhase # c.rxPhase THEN c.NextTx() END
	END PeerPhase;

	PROCEDURE (c: Conn) CanUpdate (): BOOLEAN, NEW;
		(* 6.1, 6.5: после подтверждения рукопожатия, когда вторая сторона уже перешла на нашу фазу и подтвердила пакет в ней *)
	BEGIN
		RETURN (c.state = stOpen) & c.confirmed & c.appKeysTx & (c.txPhase = c.rxPhase) & (c.phaseStart >= 0)
			& (c.sp[lvApp].largestAcked >= c.phaseStart)
	END CanUpdate;

	PROCEDURE (c: Conn) UpdateKeys* (): BOOLEAN, NEW;
		(** Начать обновление ключей 1-RTT; FALSE — сейчас нельзя (рукопожатие не подтверждено или прошлое обновление ещё
			не подтверждено второй стороной). Сами ключи обновляются после Config.keyUpdate пакетов фазы. *)
	BEGIN
		IF ~c.CanUpdate() THEN RETURN FALSE END;
		c.NextTx();
		RETURN TRUE
	END UpdateKeys;

	(* --- приём пакетов --- *)

	PROCEDURE (c: Conn) InitKeys (IN dcid: ARRAY OF BYTE; n: INTEGER), NEW;
		VAR ck, sk: C.Keys;
	BEGIN
		C.Initial(dcid, n, ck, sk);
		IF c.client THEN c.sp[lvInit].tx := ck; c.sp[lvInit].rx := sk ELSE c.sp[lvInit].tx := sk; c.sp[lvInit].rx := ck END
	END InitKeys;

	PROCEDURE (c: Conn) LoseZero (), NEW;
		(* отправленные пакеты 0-RTT — потеряны: их кадры снова ждут отправки (в 1-RTT или новым 0-RTT после Retry) *)
		VAR sp: Space; i, j: INTEGER; s: Sent;
	BEGIN
		sp := c.sp[lvApp]; j := 0;
		FOR i := 0 TO sp.ns - 1 DO
			s := sp.sent[i];
			IF s.zero THEN
				IF s.inflight THEN DEC(c.inflight, s.size) END;
				c.Requeue(lvApp, s)
			ELSE sp.sent[j] := s; INC(j) END
		END;
		FOR i := j TO sp.ns - 1 DO sp.sent[i] := NIL END;
		sp.ns := j
	END LoseZero;

	PROCEDURE (c: Conn) EarlyOffered* (): BOOLEAN, NEW;
		(** Клиент: ClientHello предложил 0-RTT, данные потоков до рукопожатия уходят в пакетах 0-RTT. *)
	BEGIN
		RETURN c.zTx # NIL
	END EarlyOffered;

	PROCEDURE (c: Conn) EarlyAccepted* (): BOOLEAN, NEW;
		(** 0-RTT принят (сервер — после ClientHello, клиент — после EncryptedExtensions). *)
	BEGIN
		RETURN (c.tls # NIL) & c.tls.QuicEarlyAccepted()
	END EarlyAccepted;

	PROCEDURE (c: Conn) OnRetry (IN d: ARRAY OF BYTE; pos, end: INTEGER), NEW;
		(* RFC 9000, 17.2.5: Retry принимается один раз, до первого пакета сервера, с верным тегом целостности *)
		VAR p, dl, sl, n, i, tl: INTEGER; tag, want: ARRAY 16 OF BYTE; sp: Space; ok: BOOLEAN; pkt: ARRAY 1500 OF BYTE;
	BEGIN
		IF ~c.client OR c.hasRetry OR (c.sp[lvInit].largestRecv >= 0) THEN RETURN END;
		n := end - pos;
		IF (n < 7 + 16) OR (n > 1500) THEN RETURN END;
		p := pos + 5; dl := d[p] MOD 256; INC(p, 1 + dl);
		IF p >= end THEN RETURN END;
		sl := d[p] MOD 256; INC(p);
		IF (sl > 20) OR (p + sl + 16 > end) THEN RETURN END;
		FOR i := 0 TO n - 1 DO pkt[i] := d[pos + i] END;
		C.RetryTag(c.odcid, c.olen, pkt, n - 16, want);
		ok := TRUE;
		FOR i := 0 TO 15 DO IF want[i] # d[end - 16 + i] THEN ok := FALSE END END;
		IF ~ok THEN RETURN END;
		c.hasRetry := TRUE;
		FOR i := 0 TO sl - 1 DO c.rcid[i] := d[p + i]; c.dcid[i] := d[p + i] END;
		c.rlen := sl; c.dlen := sl;
		tl := end - 16 - (p + sl);
		NEW(c.token, tl);
		FOR i := 0 TO tl - 1 DO c.token[i] := d[p + sl + i] END;
		(* новые начальные ключи по новому DCID; ClientHello уходит заново *)
		sp := c.sp[lvInit];
		FOR i := 0 TO sp.ns - 1 DO IF sp.sent[i].inflight THEN DEC(c.inflight, sp.sent[i].size) END; sp.sent[i] := NIL END;
		sp.ns := 0; sp.lossTime := -1;
		sp.cr.snext := 0; sp.cr.slost.Clear();
		c.InitKeys(c.dcid, c.dlen);
		c.LoseZero();		(* 0-RTT до Retry сервер отбросил: кадры — заново (17.2.5.3) *)
		c.ptoCount := 0;
		c.SetLossTimer()
	END OnRetry;

	PROCEDURE (c: Conn) RecvPacket (IN d: ARRAY OF BYTE; pos, end: INTEGER): INTEGER, NEW;
		(* один пакет датаграммы: сколько байтов занял; 0 — остаток датаграммы не разбирается *)
		VAR pb: ARRAY maxPktBuf OF BYTE; first, lv, p, dl, sl, typ, pnOfs, pktEnd, size, pnLen, plen, i, ph: INTEGER;
			ver, tl, ln, pn, oldLargest: LONGINT; sp: Space; elicit, ok, promote, zero: BOOLEAN; sc: ARRAY 20 OF BYTE; scl: INTEGER;
			k: C.Keys;
	BEGIN
		first := d[pos] MOD 256; scl := 0; zero := FALSE;
		IF first >= 128 THEN
			IF end - pos < 7 THEN RETURN 0 END;
			ver := W.GetU32(d, pos + 1);
			p := pos + 5; dl := d[p] MOD 256;
			IF (ver # 0) & (ver # version) THEN RETURN 0 END;
			IF dl > 20 THEN RETURN 0 END;
			INC(p, 1 + dl);
			IF p >= end THEN RETURN 0 END;
			sl := d[p] MOD 256; INC(p);
			IF (sl > 20) OR (p + sl > end) THEN RETURN 0 END;
			FOR i := 0 TO sl - 1 DO sc[i] := d[p + i] END; scl := sl;
			INC(p, sl);
			IF ver = 0 THEN
				IF c.client & (c.sp[lvInit].largestRecv < 0) THEN c.Fail(eProto, "no common version"); c.state := stClosed END;
				RETURN 0
			END;
			typ := (first DIV 16) MOD 4;
			IF typ = 3 THEN c.OnRetry(d, pos, end); RETURN 0 END;
			IF typ = 0 THEN
				IF ~W.GetVar(d, p, end, tl) OR (p + tl > end) THEN RETURN 0 END;
				INC(p, SHORT(tl))
			END;
			IF ~W.GetVar(d, p, end, ln) OR (p + ln > end) THEN RETURN 0 END;
			pnOfs := p; pktEnd := p + SHORT(ln);
			IF typ = 1 THEN
				(* 0-RTT: только сервер, пока есть ключи (до конца рукопожатия) *)
				IF c.client OR (c.zRx = NIL) THEN RETURN pktEnd - pos END;
				lv := lvApp; zero := TRUE
			ELSIF typ = 0 THEN lv := lvInit ELSE lv := lvHs END
		ELSE
			c.undec := TRUE;		(* снимается, если пакет вскрылся *)
			IF (first DIV 64) MOD 2 = 0 THEN RETURN 0 END;
			lv := lvApp; pnOfs := pos + 1 + cidLen; pktEnd := end;
			c.pktSeq := c.OwnSeq(d, pos + 1)
		END;
		size := pktEnd - pos;
		IF (pnOfs >= pktEnd) OR (size > maxPktBuf) THEN RETURN size END;
		sp := c.sp[lv];
		IF sp.gone OR (sp.rx = NIL) & ~zero THEN RETURN size END;
		FOR i := 0 TO size - 1 DO pb[i] := d[pos + i] END;
		promote := FALSE;
		IF zero THEN
			IF ~c.zRx.Unprotect(pb, pnOfs - pos, size, sp.largestRecv, pn, pnLen, plen) THEN RETURN size END
		ELSIF lv = lvApp THEN
			(* фаза ключа видна после снятия защиты заголовка (ключ заголовка у фаз общий) *)
			IF ~sp.rx.Unmask(pb, pnOfs - pos, size, sp.largestRecv, pn, pnLen) THEN RETURN size END;
			ph := (pb[0] MOD 256) DIV 4 MOD 2;
			k := sp.rx;
			IF ph # c.rxPhase THEN
				IF pn < c.rxPhaseStart THEN
					(* опоздавший пакет прошлой фазы *)
					IF (c.rxPrev = NIL) OR (c.now >= c.prevUntil) THEN RETURN size END;
					k := c.rxPrev
				ELSE k := c.rxNext; promote := TRUE END
			END;
			IF ~k.OpenBody(pb, pn, pnOfs - pos + pnLen, size, plen) THEN RETURN size END;
			IF promote THEN c.PeerPhase(pn) END
		ELSIF ~sp.rx.Unprotect(pb, pnOfs - pos, size, sp.largestRecv, pn, pnLen, plen) THEN RETURN size
		END;
		IF first < 128 THEN c.undec := FALSE END;
		IF (first >= 128) & (((pb[0] MOD 256) DIV 4) MOD 4 # 0) THEN
			c.Fail(eProto, "reserved bits"); RETURN size END;
		IF c.client & ~c.cidSet & (first >= 128) THEN
			FOR i := 0 TO scl - 1 DO c.dcid[i] := sc[i] END;
			c.dlen := scl; c.cidSet := TRUE
		END;
		IF c.idleMs > 0 THEN c.idleAt := c.now + c.idleMs END;
		IF sp.recvd.Contains(pn) THEN sp.ackPending := TRUE; sp.ackNow := TRUE; RETURN size END;
		oldLargest := sp.largestRecv;
		c.largest := pn > oldLargest; c.nonProbe := FALSE;
		sp.recvd.Add(pn, pn); sp.recvd.Trim(100);
		IF pn > sp.largestRecv THEN sp.largestRecv := pn; sp.largestRecvTime := c.now END;
		c.inZero := zero;
		ok := c.Frames(lv, pb, pnOfs - pos + pnLen, pnOfs - pos + pnLen + plen, elicit);
		c.inZero := FALSE;
		IF ok & zero THEN INC(c.zeroPkts) END;
		IF c.zeroLost THEN c.zeroLost := FALSE; c.LoseZero() END;
		IF elicit & (c.state = stOpen) THEN
			sp.ackPending := TRUE;
			IF (lv < lvApp) OR ((oldLargest >= 0) & (pn # oldLargest + 1)) THEN sp.ackNow := TRUE
			ELSE
				INC(sp.elicitSince);
				IF sp.elicitSince >= 2 THEN sp.ackNow := TRUE
				ELSIF sp.ackDue = 0 THEN sp.ackDue := c.now + c.cfg.maxAckDelay END
			END
		END;
		(* RFC 9001, 4.9.1: сервер отбрасывает ключи Initial, впервые разобрав пакет Handshake, — и тогда, когда адрес уже
		   проверен (Retry) или этот пакет сам завершил рукопожатие (Finished проверяет адрес раньше этой строки). Иначе
		   пакеты Initial сервера, которые клиент уже не подтвердит, вечно занимают окно перегрузки (ADR 0207) *)
		IF ok & ~c.client & (lv = lvHs) & (~c.sp[lvInit].gone & ~(mutKeepInitial IN mutations) OR ~c.validated) THEN
			c.validated := TRUE; c.DropSpace(lvInit)
		END;
		IF ok & (lv = lvApp) & c.largest & c.nonProbe THEN c.moveCand := TRUE END;
		RETURN size
	END RecvPacket;

	(* --- сборка пакетов --- *)

	PROCEDURE (f: Stream) NextSend (newLimit: LONGINT; OUT lo, n: LONGINT; OUT lost: BOOLEAN): BOOLEAN, NEW;
		(* следующий кусок к отправке: потерянное раньше нового; новое — не больше newLimit *)
		VAR hi: LONGINT;
	BEGIN
		lost := FALSE;
		(* потерянный отрезок мог оказаться ниже начала буфера: его уже подтвердила повторная отправка *)
		f.slost.DropBelow(f.sbase);
		WHILE f.slost.n > 0 DO
			lo := f.slost.Lo(0); hi := f.slost.Hi(0);
			IF f.sacked.Contains(lo) THEN
				f.slost.Remove(lo, f.sacked.CoveredTo(lo))
			ELSE
				n := hi - lo + 1; lost := TRUE;
				RETURN TRUE
			END
		END;
		IF (f.snext < f.send) & (newLimit > 0) THEN
			lo := f.snext; n := Min(f.send - f.snext, newLimit); RETURN TRUE
		END;
		RETURN FALSE
	END NextSend;

	PROCEDURE (c: Conn) HdrSize (lv: INTEGER): INTEGER, NEW;
		VAR n: INTEGER;
	BEGIN
		IF lv = lvApp THEN RETURN 1 + c.dlen + 4 END;
		n := 1 + 4 + 1 + c.dlen + 1 + cidLen + 2 + 4;
		IF lv = lvInit THEN
			IF c.token # NIL THEN n := n + W.VarLen(LEN(c.token^)) + LEN(c.token^) ELSE n := n + 1 END
		END;
		RETURN n
	END HdrSize;

	PROCEDURE (c: Conn) WriteCrypto (lv: INTEGER; VAR b: ARRAY OF BYTE; VAR p: INTEGER; pend: INTEGER; s: Sent;
			VAR elicit: BOOLEAN; room: BOOLEAN), NEW;
		VAR f: Stream; lo, n: LONGINT; lost: BOOLEAN; k: INTEGER;
	BEGIN
		f := c.sp[lv].cr;
		WHILE room & (s.ni < maxItems) & f.NextSend(1073741824, lo, n, lost) DO
			k := pend - p - 1 - W.VarLen(lo) - 2;
			IF k <= 0 THEN RETURN END;
			IF n > k THEN n := k END;
			b[p] := fCrypto; INC(p);
			W.PutVar(b, p, lo); W.PutVar(b, p, n);
			Copy(f.sb^, SHORT(lo - f.sbase), b, p, SHORT(n));
			INC(p, SHORT(n));
			s.ik[s.ni] := kCrypto; s.ia[s.ni] := lo; s.ib[s.ni] := n; INC(s.ni);
			elicit := TRUE;
			IF lost THEN f.slost.Remove(lo, lo + n - 1) ELSE INC(f.snext, n) END
		END
	END WriteCrypto;

	PROCEDURE (f: Stream) Due (c: Conn): BOOLEAN, NEW;
		(* есть что слать кадром данных: потерянное, новое в пределах окон или конец потока *)
	BEGIN
		IF f.sdone THEN RETURN FALSE END;
		IF f.resetQ OR f.resetSent THEN	(* после RESET_STREAM_AT — только данные до надёжного размера *)
			IF (f.srel = 0) OR (mutResetAtNoData IN mutations) THEN RETURN FALSE END;
			RETURN (f.slost.n > 0) OR (f.snext < f.srel) & (f.smax > f.snext) & (c.sendMax > c.sentTotal)
		END;
		IF f.slost.n > 0 THEN RETURN TRUE END;
		IF (f.snext < f.send) & (f.smax > f.snext) & (c.sendMax > c.sentTotal) THEN RETURN TRUE END;
		RETURN f.finQ & ~f.finAcked & (f.snext = f.send) & (~f.finSent OR f.finLost)
	END Due;

	PROCEDURE (c: Conn) Turn (): INTEGER, NEW;
		(* порядок, чей черёд слать данные (RFC 9218, 4: планировщик HTTP/3 — тот же принцип, что у HTTP/2, ADR 0177): наименьший
		   prio среди потоков, которым есть что слать; потоки без порядка (-1: управляющие, QPACK, WebTransport) шлют всегда. 1000 —
		   таких нет. Чётный (неинкрементальный) — только первый такой поток, нечётный — все по кругу, по кадру за проход. *)
		VAR t: INTEGER; i: LONGINT; f: Stream; best: INTEGER;
	BEGIN
		best := 1000;
		IF mutNoTurn IN mutations THEN RETURN best END;
		FOR t := 0 TO 3 DO
			FOR i := 0 TO c.cnt[t] - 1 DO
				f := c.st[t][SHORT(i)];
				IF (f # NIL) & (f.prio >= 0) & (f.prio < best) & f.Due(c) THEN best := f.prio END
			END
		END;
		RETURN best
	END Turn;

	PROCEDURE (c: Conn) WriteStream (f: Stream; VAR b: ARRAY OF BYTE; VAR p: INTEGER; pend: INTEGER; s: Sent;
			VAR elicit: BOOLEAN; room: BOOLEAN): BOOLEAN, NEW;
		(* управляющие кадры потока и не больше одного кадра данных (room = FALSE — только управляющие); TRUE — кадр данных записан *)
		VAR lo, n, wl: LONGINT; lost, fin, got: BOOLEAN; k, ty: INTEGER;
	BEGIN
		(* управляющие кадры приёмной половины идут и после конца отправки: окно потока растёт, пока читают *)
		IF ~f.sdone & (f.resetQ & ~f.resetSent) & (pend - p >= 40) & (s.ni < maxItems) THEN
			IF f.srel > 0 THEN
				b[p] := fResetAt; INC(p);
				W.PutVar(b, p, f.id); W.PutVar(b, p, f.resetCode); W.PutVar(b, p, f.sfinal); W.PutVar(b, p, f.srel)
			ELSE
				b[p] := fReset; INC(p);
				IF f.sfinal < f.snext THEN f.sfinal := f.snext END;
				W.PutVar(b, p, f.id); W.PutVar(b, p, f.resetCode); W.PutVar(b, p, f.sfinal)
			END;
			f.resetSent := TRUE;
			s.ik[s.ni] := kReset; s.ia[s.ni] := f.id; INC(s.ni); elicit := TRUE
		END;
		IF (f.stopQ & ~f.stopSent) & (pend - p >= 30) & (s.ni < maxItems) THEN
			b[p] := fStop; INC(p);
			W.PutVar(b, p, f.id); W.PutVar(b, p, f.stopOut);
			f.stopSent := TRUE;
			s.ik[s.ni] := kStop; s.ia[s.ni] := f.id; INC(s.ni); elicit := TRUE
		END;
		IF f.needMsd & (pend - p >= 30) & (s.ni < maxItems) & ~f.rreset THEN
			b[p] := fMaxStreamData; INC(p);
			W.PutVar(b, p, f.id); W.PutVar(b, p, f.rmax);
			f.needMsd := FALSE;
			s.ik[s.ni] := kMaxStream; s.ia[s.ni] := f.id; s.ib[s.ni] := f.rmax; INC(s.ni); elicit := TRUE
		END;
		IF f.sdone OR (f.resetQ OR f.resetSent) & ((f.srel = 0) OR (mutResetAtNoData IN mutations)) THEN RETURN FALSE END;
		IF ~room OR (s.ni >= maxItems) THEN RETURN FALSE END;
		wl := Min(f.smax - f.snext, c.sendMax - c.sentTotal);
		IF f.resetQ THEN wl := Min(wl, f.srel - f.snext) END;	(* RESET_STREAM_AT: новое — только до надёжного размера *)
		IF wl < 0 THEN wl := 0 END;
		got := f.NextSend(wl, lo, n, lost);
		IF ~got THEN
			IF f.finQ & ~f.resetQ & ~f.finAcked & (f.snext = f.send) & (~f.finSent OR f.finLost) THEN lo := f.send; n := 0; lost := TRUE
			ELSE RETURN FALSE END
		END;
		k := pend - p - 1 - W.VarLen(f.id) - W.VarLen(lo) - 2;
		IF k < 0 THEN RETURN FALSE END;
		IF n > k THEN n := k END;
		IF (n = 0) & ~(f.finQ & (lo = f.send)) THEN RETURN FALSE END;
		fin := f.finQ & ~f.resetQ & (lo + n = f.send);
		ty := fStream + 4 + 2;
		IF fin THEN INC(ty) END;
		b[p] := SHORT(SHORT(ty)); INC(p);
		W.PutVar(b, p, f.id); W.PutVar(b, p, lo); W.PutVar(b, p, n);
		Copy(f.sb^, SHORT(lo - f.sbase), b, p, SHORT(n));
		INC(p, SHORT(n));
		IF lost THEN
			IF n > 0 THEN f.slost.Remove(lo, lo + n - 1) END
		ELSE
			INC(f.snext, n); INC(c.sentTotal, n)
		END;
		IF fin THEN s.ik[s.ni] := kStreamFin; f.finSent := TRUE; f.finLost := FALSE ELSE s.ik[s.ni] := kStream END;
		s.ia[s.ni] := f.id; s.ib[s.ni] := lo; s.ic[s.ni] := n; INC(s.ni);
		elicit := TRUE;
		RETURN TRUE
	END WriteStream;

	PROCEDURE (c: Conn) WriteApp (VAR b: ARRAY OF BYTE; VAR p: INTEGER; pend: INTEGER; s: Sent; VAR elicit: BOOLEAN;
			room: BOOLEAN), NEW;
		VAR t, k, turn: INTEGER; i: LONGINT; f: Stream; progress, go, first: BOOLEAN;
	BEGIN
		IF c.hsDoneQ & (pend - p >= 2) & (s.ni < maxItems) THEN
			b[p] := fHsDone; INC(p); c.hsDoneQ := FALSE;
			s.ik[s.ni] := kHsDone; INC(s.ni); elicit := TRUE
		END;
		IF c.pathRespQ & (c.respTo = c.peer) & (c.respLcl = c.lcl) & (pend - p >= 10) THEN
			b[p] := fPathResponse; INC(p);
			FOR k := 0 TO 7 DO b[p + k] := c.pathResp[k] END;
			INC(p, 8); c.pathRespQ := FALSE; elicit := TRUE
		END;
		IF c.chalQ & (pend - p >= 10) & (s.ni < maxItems) THEN
			b[p] := fPathChallenge; INC(p);
			FOR k := 0 TO 7 DO b[p + k] := c.chal[k] END;
			INC(p, 8); c.chalQ := FALSE; c.chalPad := TRUE;
			s.ik[s.ni] := kPathChal; INC(s.ni); elicit := TRUE
		END;
		IF c.pingQ & (pend - p >= 1) THEN b[p] := fPing; INC(p); c.pingQ := FALSE; elicit := TRUE END;
		FOR k := 0 TO maxCids - 1 DO
			IF c.own[k].live & ~c.own[k].sent & (pend - p >= 2 + 16 + 1 + cidLen + 16) & (s.ni < maxItems) THEN
				b[p] := fNewCid; INC(p);
				W.PutVar(b, p, c.own[k].seq); W.PutVar(b, p, 0);
				b[p] := cidLen; INC(p);
				Copy(c.own[k].id, 0, b, p, cidLen); INC(p, cidLen);
				Copy(c.own[k].tok, 0, b, p, 16); INC(p, 16);
				c.own[k].sent := TRUE;
				s.ik[s.ni] := kNewCid; s.ia[s.ni] := c.own[k].seq; INC(s.ni); elicit := TRUE
			END
		END;
		WHILE (c.nRetire > 0) & (pend - p >= 10) & (s.ni < maxItems) DO
			DEC(c.nRetire);
			b[p] := fRetireCid; INC(p); W.PutVar(b, p, c.retireQ[c.nRetire]);
			s.ik[s.ni] := kRetireCid; s.ia[s.ni] := c.retireQ[c.nRetire]; INC(s.ni); elicit := TRUE; INC(c.retireSent)
		END;
		IF c.needMaxData & (pend - p >= 12) & (s.ni < maxItems) THEN
			b[p] := fMaxData; INC(p); W.PutVar(b, p, c.recvMax); c.needMaxData := FALSE;
			s.ik[s.ni] := kMaxData; s.ib[s.ni] := c.recvMax; INC(s.ni); elicit := TRUE
		END;
		FOR k := 0 TO 1 DO
			IF c.needMaxStreams[k] & (pend - p >= 12) & (s.ni < maxItems) THEN
				b[p] := SHORT(SHORT(fMaxStreamsBidi + k)); INC(p); W.PutVar(b, p, c.inLimit[k]); c.needMaxStreams[k] := FALSE;
				s.ik[s.ni] := kMaxStreams; s.ia[s.ni] := k; s.ib[s.ni] := c.inLimit[k]; INC(s.ni); elicit := TRUE
			END
		END;
		WHILE room & (c.dsCount > 0) & (pend - p >= c.dsLen[c.dsHead] + 4) DO
			(* DATAGRAM с длиной (0x31); не повторяется при потере, но занимает окно перегрузки *)
			k := c.dsLen[c.dsHead];
			b[p] := fDgramLen; INC(p); W.PutVar(b, p, k);
			S.MOVE(S.ADR(c.dsq[c.dsHead * dqSlot]), S.ADR(b[p]), k); INC(p, k);
			c.dsHead := (c.dsHead + 1) MOD dqSlots; DEC(c.dsCount);
			elicit := TRUE
		END;
		REPEAT
			progress := FALSE;
			turn := c.Turn(); first := FALSE;
			FOR t := 0 TO 3 DO
				FOR i := 0 TO c.cnt[t] - 1 DO
					f := c.st[t][SHORT(i)];
					IF f # NIL THEN
						(* данные — потокам без порядка и тем, чей черёд; неинкрементальный черёд — только первому *)
						go := room & ((f.prio < 0) OR (turn = 1000) OR (f.prio = turn) & (ODD(turn) OR ~first));
						IF go & (f.prio = turn) & f.Due(c) THEN first := TRUE END;
						IF c.WriteStream(f, b, p, pend, s, elicit, go) THEN progress := TRUE END
					END
				END
			END;
			IF progress & (c.inflight + p >= c.cwnd) & (c.probes = 0) THEN room := FALSE END
		UNTIL ~progress OR ~room OR (s.ni >= maxItems) OR (pend - p < 40)
	END WriteApp;

	PROCEDURE (c: Conn) Build (lv: INTEGER; VAR out: ARRAY OF BYTE; VAR pos: INTEGER; limit: INTEGER; closing: BOOLEAN): BOOLEAN, NEW;
		VAR sp: Space; hl, p0, p, pend, i, typ, pnOfs: INTEGER; s: Sent; elicit, probe, room: BOOLEAN; pn: LONGINT; n: INTEGER;
			r0: LONGINT;
			ns: SentArr; a: Sent; rl: INTEGER; zero: BOOLEAN; ackW: BOOLEAN;
	BEGIN
		sp := c.sp[lv]; ackW := FALSE;
		zero := c.zeroPkt;
		IF zero THEN hl := c.HdrSize(lvHs) ELSE hl := c.HdrSize(lv) END;
		IF pos + hl + 1 + C.tagLen + 16 > limit THEN RETURN FALSE END;
		p0 := pos + hl; p := p0; pend := limit - C.tagLen;
		NEW(s); elicit := FALSE; r0 := c.ackRanges;
		probe := (c.probes > 0) & (c.probeLv = lv);
		room := probe OR (c.inflight < c.cwnd) & ~((lv = lvApp) & c.paced);
		IF closing THEN
			IF (lv = lvApp) & c.closeApp & c.hsDone THEN out[p] := fCloseA ELSE out[p] := fCloseT END; INC(p);
			W.PutVar(out, p, c.closeCode);
			IF ~((lv = lvApp) & c.closeApp & c.hsDone) THEN W.PutVar(out, p, c.closeFrame) END;
			n := 0; WHILE c.closeReason[n] # 0X DO INC(n) END;
			IF pend - p < n + 4 THEN n := 0 END;
			W.PutVar(out, p, n);
			FOR i := 0 TO n - 1 DO out[p + i] := S.VAL(BYTE, ORD(c.closeReason[i])) END;
			INC(p, n)
		ELSIF c.chalOnly THEN
			(* зонд нового пути: PATH_CHALLENGE и PADDING до 1200 (8.2.1) *)
			out[p] := fPathChallenge; INC(p);
			FOR i := 0 TO 7 DO out[p + i] := c.chal[i] END; INC(p, 8);
			s.ik[s.ni] := kPathChal; INC(s.ni); elicit := TRUE;
			WHILE p < pend DO out[p] := 0; INC(p) END
		ELSIF c.respOnly THEN
			(* ответ на зонд с чужого адреса: только PATH_RESPONSE и PADDING (8.2.2) *)
			out[p] := fPathResponse; INC(p);
			FOR i := 0 TO 7 DO out[p + i] := c.pathResp[i] END; INC(p, 8);
			WHILE p < pend DO out[p] := 0; INC(p) END
		ELSIF c.mtuPkt THEN
			(* зонд размера: ACK, PING и PADDING до конца датаграммы (RFC 9000, 14.4) *)
			IF sp.ackPending & c.WriteAck(sp, out, p, pend) THEN
				ackW := TRUE; sp.ackPending := FALSE; sp.ackNow := FALSE; sp.ackDue := 0; sp.elicitSince := 0
			END;
			out[p] := fPing; INC(p); elicit := TRUE;
			WHILE p < pend DO out[p] := 0; INC(p) END;
			s.mtu := limit
		ELSIF zero THEN
			(* 0-RTT: без ACK и CRYPTO (RFC 9000, 12.5) *)
			c.WriteApp(out, p, pend, s, elicit, room);
			IF (p > p0) & (testZeroLen > 0) & (pend - p >= testZeroLen) THEN
				FOR i := 0 TO testZeroLen - 1 DO out[p] := testZero[i]; INC(p) END
			END
		ELSE
			(* зонд PTO несёт ACK, пока вторая сторона не подтвердила пакет с нашим последним ACK (RFC 9000, 13.2.4): ACK, ушедший
			   один раз отдельным пакетом и потерянный, иначе не повторяется, и обе стороны стоят на PTO (ADR 0207) *)
			IF sp.ackPending & (sp.ackNow OR ((sp.ackDue > 0) & (sp.ackDue <= c.now)))
					OR probe & (sp.recvd.n > 0) & (sp.recvd.Hi(sp.recvd.n - 1) >= sp.ackSeen) & ~(mutProbeNoAck IN mutations) THEN
				IF c.WriteAck(sp, out, p, pend) THEN ackW := TRUE; sp.ackPending := FALSE; sp.ackNow := FALSE; sp.ackDue := 0; sp.elicitSince := 0 END
			END;
			c.WriteCrypto(lv, out, p, pend, s, elicit, room);
			IF (lv = lvApp) & c.hsDone THEN c.WriteApp(out, p, pend, s, elicit, room) END;
			IF probe & ~elicit & (pend - p >= 1) THEN out[p] := fPing; INC(p); elicit := TRUE END;
			IF (p > p0) & sp.ackPending THEN
				IF c.WriteAck(sp, out, p, pend) THEN ackW := TRUE; sp.ackPending := FALSE; sp.ackNow := FALSE; sp.ackDue := 0; sp.elicitSince := 0 END
			END;
			(* кто шлёт одни ACK, тот не узнаёт, что его ACK дошли, и диапазоны не обрезаются: PING раз в RTT, когда диапазонов
			   много (RFC 9000, 13.2.4) *)
			IF ackW & ~elicit & (lv = lvApp) & (c.ackRanges - r0 >= pingRanges) & (c.now - sp.lastElicit >= c.srtt)
					& (pend - p >= 1) & ~(mutAckNoPing IN mutations) THEN
				out[p] := fPing; INC(p); elicit := TRUE
			END
		END;
		IF p = p0 THEN RETURN FALSE END;
		IF probe & elicit THEN DEC(c.probes) END;
		pn := sp.nextPn; INC(sp.nextPn);
		(* заголовок *)
		IF (lv = lvApp) & ~zero THEN
			out[pos] := SHORT(SHORT(43H + 4 * c.txPhase));
			IF c.phaseStart < 0 THEN c.phaseStart := pn END;
			INC(c.phasePkts);
			FOR i := 0 TO c.dlen - 1 DO out[pos + 1 + i] := c.dcid[i] END;
			pnOfs := pos + 1 + c.dlen;
			rl := 0
		ELSE
			IF lv = lvInit THEN typ := 0 ELSIF zero THEN typ := 1 ELSE typ := 2 END;
			out[pos] := S.VAL(BYTE, 0C0H + typ * 16 + 3);
			W.PutU32(out, pos + 1, version);
			out[pos + 5] := SHORT(SHORT(c.dlen));
			FOR i := 0 TO c.dlen - 1 DO out[pos + 6 + i] := c.dcid[i] END;
			i := pos + 6 + c.dlen;
			out[i] := cidLen; INC(i);
			FOR n := 0 TO cidLen - 1 DO out[i + n] := c.scid[n] END;
			INC(i, cidLen);
			IF lv = lvInit THEN
				IF c.token # NIL THEN
					W.PutVar(out, i, LEN(c.token^));
					FOR n := 0 TO LEN(c.token^) - 1 DO out[i + n] := c.token[n] END;
					INC(i, LEN(c.token^))
				ELSE out[i] := 0; INC(i) END
			END;
			rl := i;
			pnOfs := i + 2
		END;
		W.PutU32(out, pnOfs, pn MOD 4294967296);
		IF (lv # lvApp) OR zero THEN W.PutVar2(out, rl, 4 + (p - p0) + C.tagLen) END;
		pk[npk].lv := lv; pk[npk].start := pos; pk[npk].pnOfs := pnOfs; pk[npk].lenPos := rl; pk[npk].plen := p - p0;
		pk[npk].pn := pn; pk[npk].sent := s; pk[npk].long := (lv # lvApp) OR zero;
		IF zero THEN pk[npk].key := c.zTx; s.zero := TRUE; INC(c.zeroPkts) ELSE pk[npk].key := sp.tx END;
		INC(npk);
		IF ackW THEN s.ackL := sp.recvd.Hi(sp.recvd.n - 1) + 1 END;
		s.pn := pn; s.time := c.now; s.elicit := elicit; s.inflight := elicit; s.size := p - pos + C.tagLen;
		IF sp.ns = LEN(sp.sent^) THEN
			NEW(ns, 2 * sp.ns);
			FOR i := 0 TO sp.ns - 1 DO ns[i] := sp.sent[i] END;
			sp.sent := ns
		END;
		sp.sent[sp.ns] := s; INC(sp.ns);
		IF elicit THEN sp.lastElicit := c.now; INC(c.inflight, s.size) END;
		pos := p + C.tagLen;
		RETURN TRUE
	END Build;

	PROCEDURE (c: Conn) Refill (), NEW;
		(* пейсинг (RFC 9002, 7.7): ведро пополняется со скоростью 5/4 × cwnd / srtt байт в мс, вмещает max(10 датаграмм,
		   2 мс скорости); меньше датаграммы — данные ждут до paceAt *)
		VAR rate, cap: LONGINT;
	BEGIN
		rate := (5 * c.cwnd) DIV (4 * Max(c.srtt, 1)); IF rate < 1 THEN rate := 1 END;
		cap := Max(10 * c.mtu, 2 * rate);
		IF c.paceT < 0 THEN c.paceTok := cap ELSIF c.now > c.paceT THEN INC(c.paceTok, rate * (c.now - c.paceT)) END;
		IF c.paceTok > cap THEN c.paceTok := cap END;
		c.paceT := c.now;
		IF c.paceTok < c.mtu THEN c.paced := TRUE; c.paceAt := c.now + (c.mtu - c.paceTok + rate - 1) DIV rate
		ELSE c.paceAt := -1 END
	END Refill;

	PROCEDURE (c: Conn) Send* (VAR out: ARRAY OF BYTE; now: LONGINT): INTEGER, NEW;
		(** Следующая датаграмма на отправку (длина) или 0. Звать, пока не вернёт 0. *)
		VAR pos, lv, limit, full, i, k, pad, sl: INTEGER; closing, hasInit, initElicit, any, resp: BOOLEAN; budget, lim: LONGINT; sp: Space;
			sc: ARRAY 20 OF BYTE;
	BEGIN
		c.now := now; npk := 0; pos := 0; c.dest := c.peer; c.destLcl := c.lcl;
		IF (c.state = stDraining) OR (c.state = stClosed) THEN RETURN 0 END;
		IF c.prefChalQ & c.hsDone & (c.state = stOpen) & (LEN(out) >= minInitial) THEN
			(* зонд предпочтительного адреса: своя датаграмма туда, с идентификатором из preferred_address *)
			c.prefChalQ := FALSE;
			Copy(c.dcid, 0, sc, 0, c.dlen); sl := c.dlen;
			FOR i := 0 TO maxCids - 1 DO
				IF c.pc[i].live & (c.pc[i].seq = 1) THEN Copy(c.pc[i].id, 0, c.dcid, 0, c.pc[i].len); c.dlen := c.pc[i].len END
			END;
			c.chalOnly := TRUE;
			IF c.Build(lvApp, out, pos, minInitial, FALSE) THEN END;
			c.chalOnly := FALSE;
			Copy(sc, 0, c.dcid, 0, sl); c.dlen := sl;
			IF npk = 0 THEN RETURN 0 END;
			pk[0].key.Protect(pk[0].pn, pk[0].start, pk[0].pnOfs, 4, pk[0].plen, out);
			INC(c.bytesSent, pos); c.dest := c.prefAddr; c.SetLossTimer();
			RETURN pos
		END;
		limit := maxPktBuf;
		resp := c.pathRespQ & ((c.respTo # c.peer) OR (c.respLcl # c.lcl)) & c.hsDone & (c.state = stOpen);
		IF resp THEN
			IF 3 * c.respLen < limit THEN limit := 3 * c.respLen END
		ELSIF c.validating & ~c.client THEN
			(* новый адрес второй стороны не проверен: не больше трёх принятых с него (8.2) *)
			budget := 3 * c.pathRecv - c.pathSent;
			IF budget < 60 THEN RETURN 0 END;
			IF budget < limit THEN limit := SHORT(budget) END
		END;
		IF ~c.client & ~c.validated THEN
			budget := 3 * c.bytesRecv - c.bytesSent;
			IF budget < 60 THEN RETURN 0 END;
			IF budget < limit THEN limit := SHORT(budget) END
		END;
		IF LEN(out) < limit THEN limit := LEN(out) END;
		full := limit;						(* предел без размера пути: для зонда *)
		IF c.mtu < limit THEN limit := c.mtu END;
		closing := (c.state = stClosing) & c.closeQ;
		lim := c.cfg.keyUpdate; IF lim <= 0 THEN lim := keyLimit END;
		IF (c.phasePkts >= lim) & c.CanUpdate() THEN c.NextTx() END;
		c.paced := FALSE;
		IF c.hasRtt & (c.state = stOpen) & ~(mutNoPace IN mutations) THEN c.Refill() END;
		IF (c.mtuState = 0) & c.confirmed & (c.state = stOpen) & ~(mutNoPmtu IN mutations) THEN c.MtuStart() END;
		IF resp THEN
			c.respOnly := TRUE;
			IF c.Build(lvApp, out, pos, limit, FALSE) THEN c.dest := c.respTo; c.destLcl := c.respLcl END;
			c.respOnly := FALSE; c.pathRespQ := FALSE
		ELSIF c.state = stClosing THEN
			IF ~closing THEN RETURN 0 END;
			(* самый высокий уровень с ключами *)
			lv := lvApp;
			WHILE (lv > 0) & (c.sp[lv].gone OR (c.sp[lv].tx = NIL)) DO DEC(lv) END;
			IF c.sp[lv].tx = NIL THEN c.closeQ := FALSE; RETURN 0 END;
			IF c.Build(lv, out, pos, limit, TRUE) THEN END;
			c.closeQ := FALSE
		ELSIF (c.mtuState = 1) & ~c.mtuWait & ~c.validating & ~c.paced & (c.probes = 0) 
				& (c.mtuTry <= full) & (c.inflight + c.mtuTry <= c.cwnd) & ~c.sp[lvApp].gone & (c.sp[lvApp].tx # NIL) THEN
			(* зонд размера — отдельной датаграммой *)
			c.mtuPkt := TRUE;
			IF c.Build(lvApp, out, pos, c.mtuTry, FALSE) THEN c.mtuWait := TRUE; INC(c.mtuProbes) END;
			c.mtuPkt := FALSE
		ELSE
			FOR lv := 0 TO 2 DO
				sp := c.sp[lv];
				IF ~sp.gone & (sp.tx # NIL) THEN
					IF c.Build(lv, out, pos, limit, FALSE) THEN END;
				END
			END;
			IF c.zeroOn & ~c.appKeysTx & (npk < LEN(pk)) THEN
				(* клиент до ключей 1-RTT: данные приложения — пакетом 0-RTT вслед за Initial *)
				c.zeroPkt := TRUE;
				IF c.Build(lvApp, out, pos, limit, FALSE) THEN END;
				c.zeroPkt := FALSE
			END
		END;
		IF npk = 0 THEN RETURN 0 END;
		hasInit := FALSE; initElicit := FALSE;
		FOR i := 0 TO npk - 1 DO
			IF pk[i].lv = lvInit THEN hasInit := TRUE; IF pk[i].sent.elicit THEN initElicit := TRUE END END
		END;
		IF (hasInit & (c.client OR initElicit) OR c.chalPad) & (pos < minInitial) & (limit >= minInitial) THEN
			(* RFC 9000, 14.1: датаграмма с Initial не короче 1200 байт: PADDING в последнем пакете; так же — с PATH_CHALLENGE (8.2.1) *)
			pad := minInitial - pos;
			i := npk - 1;
			FOR k := 0 TO pad - 1 DO out[pos - C.tagLen + k] := 0 END;
			INC(pk[i].plen, pad); INC(pos, pad);
			INC(pk[i].sent.size, pad);
			IF pk[i].sent.inflight THEN INC(c.inflight, pad) END;
			IF pk[i].long THEN W.PutVar2(out, pk[i].lenPos, 4 + pk[i].plen + C.tagLen) END
		END;
		FOR i := 0 TO npk - 1 DO
			pk[i].key.Protect(pk[i].pn, pk[i].start, pk[i].pnOfs, 4, pk[i].plen, out)
		END;
		(* ключи Handshake отбрасываются после защиты пакетов этой датаграммы *)
		IF c.dropHs & ~c.sp[lvHs].gone THEN c.dropHs := FALSE; c.DropSpace(lvHs) END;
		any := FALSE;
		FOR i := 0 TO npk - 1 DO IF pk[i].sent.elicit THEN any := TRUE END END;
		IF any & c.idleArm & (c.idleMs > 0) THEN c.idleAt := now + c.idleMs; c.idleArm := FALSE END;
		INC(c.bytesSent, pos); c.chalPad := FALSE;
		IF any & c.hasRtt THEN DEC(c.paceTok, pos); IF c.paceTok < 0 THEN c.paceTok := 0 END END;
		IF c.validating & ~resp THEN INC(c.pathSent, pos) END;
		(* клиент отбрасывает Initial, отправив первый пакет Handshake (RFC 9001, 4.9.1) *)
		IF c.client THEN
			FOR i := 0 TO npk - 1 DO
				IF (pk[i].lv = lvHs) & ~c.sp[lvInit].gone THEN c.DropSpace(lvInit) END
			END
		END;
		IF c.state = stClosing THEN c.Enter(stClosing); c.closeAt := now + c.PtoTotal() END;
		c.SetLossTimer();
		RETURN pos
	END Send;

	(* --- вызовы из цикла событий --- *)

	PROCEDURE (c: Conn) Epilogue (), NEW;
		(* уведомления приложению после обработки датаграммы или срока *)
		VAR a: App; i: INTEGER; f: Stream; id: LONGINT; again: BOOLEAN;
	BEGIN
		a := c.app;
		IF a = NIL THEN c.nready := 0; RETURN END;
		IF (c.state = stOpen) & c.hsDone & ~c.opened THEN c.opened := TRUE; a.Opened(c); a := c.app END;
		WHILE (a # NIL) & (c.nready > 0) & c.hsDone DO		(* данные 0-RTT ждут Opened *)
			(* очередь могут пополнять вызовы приложения: берём с конца и повторяем *)
			DEC(c.nready); id := c.ready[c.nready];
			f := c.Find(id);
			IF f # NIL THEN f.notified := FALSE; IF c.state = stOpen THEN a.Readable(c, id) END END;
			a := c.app
		END;
		WHILE (a # NIL) & (c.drCount > 0) & (c.state = stOpen) DO
			(* кольцо приёма: место освобождается после вызова; вызов может звать SendDatagram, но не Recv *)
			i := c.drHead;
			a.Datagram(c, c.drq^, i * dqSlot, c.drLen[i]);
			c.drHead := (c.drHead + 1) MOD dqSlots; DEC(c.drCount);
			a := c.app
		END;
		IF (a # NIL) & c.writable & (c.state = stOpen) THEN c.writable := FALSE; a.Writable(c) END;
		IF (c.app # NIL) & (c.state >= stClosing) & ~c.closeRemote THEN
			a := c.app; c.app := NIL; a.Closed(c, c.closeCode, FALSE, c.closeApp)
		END
	END Epilogue;

	PROCEDURE (c: Conn) IsReset (IN d: ARRAY OF BYTE; at: INTEGER): BOOLEAN, NEW;
		(* хвост d[at, at+16) — токен сброса живого идентификатора второй стороны; сравнение без ветвлений по байтам *)
		VAR i, j: INTEGER; diff: SET;
	BEGIN
		IF mutNoResetRecv IN mutations THEN RETURN FALSE END;
		IF mutResetAnyTail IN mutations THEN RETURN TRUE END;
		FOR i := 0 TO maxCids - 1 DO
			IF c.pc[i].live & c.pc[i].tk THEN
				diff := {};
				FOR j := 0 TO 15 DO diff := diff + (BITS(d[at + j] MOD 256) / BITS(c.pc[i].tok[j] MOD 256)) END;
				IF diff = {} THEN RETURN TRUE END
			END
		END;
		RETURN FALSE
	END IsReset;

	PROCEDURE (c: Conn) Recv* (IN d: ARRAY OF BYTE; pos, len: INTEGER; from, now: LONGINT), NEW;
		(** Датаграмма d[pos, pos+len) с адреса from. *)
		VAR n, end: INTEGER; other: BOOLEAN;
	BEGIN
		c.now := now;
		IF c.state >= stDraining THEN RETURN END;
		other := from # c.peer;
		(* чужой адрес: у клиента (кроме проверяемого предпочтительного) и до подтверждения рукопожатия отбрасывается (9) *)
		IF other & (c.client & ~((c.prefState = 2) & (from = c.prefAddr)) OR ~c.confirmed) THEN RETURN END;
		c.from := from; c.fromLen := len; c.moveCand := FALSE; c.undec := FALSE;
		INC(c.bytesRecv, len);
		IF c.state = stClosing THEN c.closeQ := TRUE END;
		c.idleArm := TRUE;
		end := pos + len;
		WHILE pos < end DO
			n := c.RecvPacket(d, pos, end);
			IF n <= 0 THEN pos := end ELSE INC(pos, n) END;
			IF c.state >= stDraining THEN pos := end END
		END;
		IF c.undec & (len >= 21) & (c.state = stOpen) & c.IsReset(d, end - 16) THEN
			(* stateless reset (10.3.1): молчим, приложению — закрытие *)
			c.resetRecv := TRUE; c.RemoteClose(-2, FALSE); c.Epilogue(); RETURN
		END;
		IF other & c.moveCand & (c.state = stOpen) & ~c.client THEN c.lcl := c.lclIn; c.MoveTo(from, len)
		ELSIF ~other & c.validating THEN INC(c.pathRecv, len) END;
		IF ~other & c.moveCand & (c.lclIn # c.lcl) & ~c.client & (c.state = stOpen) THEN
			(* клиент перешёл на другой наш сокет (предпочтительный адрес): отвечаем с него, своим новым идентификатором ему (9.5) *)
			c.lcl := c.lclIn;
			IF c.pktSeq # c.peerSeq THEN IF c.SwitchCid() THEN END END
		END;
		IF c.moveCand THEN c.peerSeq := c.pktSeq END;
		c.Epilogue()
	END Recv;

	PROCEDURE (c: Conn) NextTimer* (): LONGINT, NEW;
		(** Ближайший срок (мс), к которому звать OnTimer; -1 — сроков нет. *)
		VAR t: LONGINT; lv: INTEGER; sp: Space;
	PROCEDURE Upd (x: LONGINT);
	BEGIN
		IF (x >= 0) & ((t < 0) OR (x < t)) THEN t := x END
	END Upd;
	BEGIN
		t := -1;
		IF c.state = stClosed THEN RETURN -1 END;
		IF c.state >= stClosing THEN RETURN c.closeAt END;
		Upd(c.lossTimer);
		IF c.idleMs > 0 THEN Upd(c.IdleDue()) END;
		IF c.chalAt > 0 THEN Upd(c.chalAt) END;
		Upd(c.paceAt);
		FOR lv := 0 TO 2 DO
			sp := c.sp[lv];
			IF ~sp.gone & sp.ackPending & (sp.ackDue > 0) & ~sp.ackNow THEN Upd(sp.ackDue) END
		END;
		RETURN t
	END NextTimer;

	PROCEDURE (c: Conn) OnTimer* (now: LONGINT), NEW;
		VAR lv: INTEGER; sp: Space; a: App;
	BEGIN
		c.now := now;
		IF c.state = stClosed THEN RETURN END;
		IF c.state >= stClosing THEN
			IF now >= c.closeAt THEN c.state := stClosed END;
			RETURN
		END;
		IF (c.idleMs > 0) & (now >= c.IdleDue()) THEN
			(* простой: тихое закрытие *)
			c.state := stClosed; c.closeCode := -1;
			a := c.app; c.app := NIL;
			IF a # NIL THEN a.Closed(c, -1, FALSE, FALSE) END;
			RETURN
		END;
		FOR lv := 0 TO 2 DO
			sp := c.sp[lv];
			IF ~sp.gone & sp.ackPending & (sp.ackDue > 0) & (sp.ackDue <= now) THEN sp.ackNow := TRUE END
		END;
		IF (c.paceAt >= 0) & (now >= c.paceAt) THEN c.paceAt := -1 END;	(* ведро полно: Send пошлёт *)
		IF (c.lossTimer >= 0) & (now >= c.lossTimer) THEN c.OnLossTimeout() END;
		IF (c.chalAt > 0) & (now >= c.chalAt) THEN
			(* путь не подтвердился: назад на прежний проверенный адрес (9.3.2) *)
			c.chalAt := 0; c.chalQ := FALSE;
			IF c.prefState = 2 THEN c.prefState := 4; c.prefChalQ := FALSE	(* предпочтительный адрес недоступен: остаёмся *)
			ELSIF c.validating THEN c.validating := FALSE; c.peer := c.prevPeer END
		END;
		c.Epilogue()
	END OnTimer;

	PROCEDURE (c: Conn) IsClosed* (): BOOLEAN, NEW;
	BEGIN
		RETURN c.state = stClosed
	END IsClosed;

	PROCEDURE (c: Conn) IsOpen* (): BOOLEAN, NEW;
	BEGIN
		RETURN c.state = stOpen
	END IsOpen;

	PROCEDURE (c: Conn) Established* (): BOOLEAN, NEW;
	BEGIN
		RETURN c.hsDone
	END Established;

	PROCEDURE (c: Conn) Alpn* (OUT a: ARRAY OF SHORTCHAR), NEW;
	BEGIN
		IF c.tls # NIL THEN c.tls.NegotiatedAlpn(a) ELSE a[0] := 0X END
	END Alpn;

	PROCEDURE (c: Conn) Rtt* (): LONGINT, NEW;
		(** Сглаженный RTT, мс (0 — ещё не измерен). *)
	BEGIN
		IF c.hasRtt THEN RETURN c.srtt ELSE RETURN 0 END
	END Rtt;

	PROCEDURE (c: Conn) Cwnd* (): LONGINT, NEW;
	BEGIN
		RETURN c.cwnd
	END Cwnd;

	PROCEDURE (c: Conn) InFlight* (): LONGINT, NEW;
	BEGIN
		RETURN c.inflight
	END InFlight;

	PROCEDURE (c: Conn) CloseCode* (): LONGINT, NEW;
	BEGIN
		RETURN c.closeCode
	END CloseCode;

	(* --- потоки для приложения --- *)

	PROCEDURE (c: Conn) OpenStream* (bidi: BOOLEAN): LONGINT, NEW;
		(** Новый поток; -1 — предел потоков второй стороны исчерпан. Клиент с 0-RTT (EarlyOffered) открывает потоки до
			рукопожатия: данные уходят в 0-RTT по запомненным пределам. *)
		VAR k, t: INTEGER; idx: LONGINT;
	BEGIN
		IF (c.state # stOpen) OR ~c.hsDone & ~c.zeroOn THEN RETURN -1 END;
		IF bidi THEN k := 0 ELSE k := 1 END;
		IF c.client THEN t := 2 * k ELSE t := 2 * k + 1 END;
		idx := c.cnt[t];
		IF idx >= c.peerLimit[k] THEN RETURN -1 END;
		c.cnt[t] := idx + 1;
		c.Store(c.NewState(idx * 4 + t));
		RETURN idx * 4 + t
	END OpenStream;

	PROCEDURE (c: Conn) Export* (IN label: ARRAY OF SHORTCHAR; labelLen: INTEGER; IN ctx: ARRAY OF SHORTCHAR; ctxLen: INTEGER;
			VAR out: ARRAY OF SHORTCHAR; outLen: INTEGER): BOOLEAN, NEW;
		(** Экспортёр TLS 1.3 соединения (RFC 8446, 7.5; CryptoTLS.Connection.ExportKeyingMaterial) после рукопожатия. *)
	BEGIN
		RETURN c.hsDone & c.tls.ExportKeyingMaterial(label, labelLen, ctx, ctxLen, out, outLen)
	END Export;

	PROCEDURE (c: Conn) Get* (id: LONGINT): Stream, NEW;
		(** Поток по номеру (NIL — не открыт или закрыт). *)
	BEGIN
		RETURN c.Find(id)
	END Get;

	PROCEDURE (c: Conn) Read* (id: LONGINT; VAR b: ARRAY OF BYTE; pos, max: INTEGER; OUT n: INTEGER; OUT fin: BOOLEAN), NEW;
		(** Прочитать подряд лежащие данные; fin — весь поток прочитан до конца. Сброс потока — Get(id).Reset(). *)
		VAR f: Stream;
	BEGIN
		n := 0; fin := FALSE;
		f := c.Find(id);
		IF f = NIL THEN RETURN END;
		f.Take(b, pos, max, n);
		INC(c.consumed, n);
		fin := f.AtEnd();
		c.Window(f);
		IF f.rAt & (n > 0) & f.Reset() THEN
			c.Notify(f)		(* надёжная часть прочитана: сброс объявляется ещё раз, поток отпускает следующий Read *)
		ELSE c.CheckDone(f)
		END;
		IF f.Avail() > 0 THEN c.Notify(f) END		(* сброшенный поток заново не объявляется: CheckDone выше уже отметил его прочитанным, иначе Epilogue ходил бы по кругу *)
	END Read;

	PROCEDURE (c: Conn) Write* (id: LONGINT; IN b: ARRAY OF BYTE; pos, len: INTEGER; fin: BOOLEAN): INTEGER, NEW;
		(** Записать в буфер отправки; сколько принято (остальное — после Writable). -1 — запись закрыта или потока нет. *)
		VAR f: Stream; n, room: INTEGER;
	BEGIN
		f := c.Find(id);
		IF (f = NIL) OR f.finQ OR f.resetQ OR f.stopped OR (c.state # stOpen) THEN RETURN -1 END;
		room := f.cap - SHORT(f.send - f.sbase);
		IF room < 0 THEN room := 0 END;
		n := len; IF n > room THEN n := room END;
		IF n > 0 THEN f.Queue(b, pos, n) END;
		IF fin & (n = len) THEN f.finQ := TRUE END;
		RETURN n
	END Write;

	PROCEDURE (c: Conn) Settled* (): BOOLEAN, NEW;
		(** Всё записанное во все потоки подтверждено второй стороной (с концом потока, если он заказан); сброшенные и
			остановленные второй стороной потоки не ждутся. Так закрытие соединения не обрывает отправленное. *)
		VAR t: INTEGER; i: LONGINT; f: Stream;
	BEGIN
		FOR t := 0 TO 3 DO
			FOR i := 0 TO c.cnt[t] - 1 DO
				f := c.st[t][SHORT(i)];
				IF (f # NIL) & ~f.sdone & ~f.stopped & (~f.resetQ & ((f.sbase < f.send) OR f.finQ & ~f.finAcked)
					OR f.resetQ & (f.sbase < f.srel)) THEN RETURN FALSE END
			END
		END;
		RETURN TRUE
	END Settled;

	PROCEDURE (c: Conn) SetPriority* (id: LONGINT; urg: INTEGER; incr: BOOLEAN), NEW;
		(** Порядок отправки данных потока (RFC 9218, 4): срочность 0..7 (меньше — раньше), incr — инкрементальный. Пока есть
			что слать потоку с меньшей срочностью (или неинкрементальному той же), данные остальных потоков с порядком ждут;
			неинкрементальные одной срочности идут по одному, инкрементальные — по кругу кадрами. Поток без порядка (по
			умолчанию) шлёт всегда, по кругу со всеми. *)
		VAR f: Stream;
	BEGIN
		f := c.Find(id);
		IF f = NIL THEN RETURN END;
		IF urg < 0 THEN urg := 0 ELSIF urg > 7 THEN urg := 7 END;
		f.prio := 2 * urg; IF incr THEN INC(f.prio) END
	END SetPriority;

	PROCEDURE (c: Conn) ResetStream* (id, code: LONGINT), NEW;
		(** Прекратить отправку (RESET_STREAM). После ResetStreamAt — надёжный размер снижается до 0, код прежний. *)
		VAR f: Stream;
	BEGIN
		f := c.Find(id);
		IF (f = NIL) OR f.sdone THEN RETURN END;
		IF ~f.resetQ THEN f.resetQ := TRUE; f.resetCode := code
		ELSIF f.srel > 0 THEN f.srel := 0; f.resetSent := FALSE; f.slost.Clear; c.CheckDone(f)
		END
	END ResetStream;

	PROCEDURE (c: Conn) ResetStreamAt* (id, code, rel: LONGINT): BOOLEAN, NEW;
		(** Прекратить отправку, доставив первые rel байтов (RESET_STREAM_AT, draft-ietf-quic-reliable-stream-reset):
			данные до rel шлются и повторяются и после сброса, вторая сторона прочтёт их до того, как увидит сброс. Нужен
			параметр reset_stream_at второй стороны (pResetAt). Повторный вызов только снижает rel (код прежний). FALSE —
			второй стороне не объявлено, rel больше записанного или растёт; rel = 0 — простой RESET_STREAM. *)
		VAR f: Stream;
	BEGIN
		f := c.Find(id);
		IF (f = NIL) OR f.sdone THEN RETURN f # NIL END;
		IF ~c.pResetAt OR (rel < 0) OR (rel > f.send) OR f.resetQ & (rel > f.srel) THEN RETURN FALSE END;
		IF ~f.resetQ THEN
			f.resetQ := TRUE; f.resetCode := code; f.sfinal := Max(f.snext, rel)
		ELSIF rel = f.srel THEN RETURN TRUE
		ELSE f.resetSent := FALSE		(* снижение: кадр заново *)
		END;
		f.srel := rel;
		IF f.send > rel THEN f.slost.Remove(rel, f.send - 1) END;
		c.CheckDone(f);
		RETURN TRUE
	END ResetStreamAt;

	PROCEDURE (c: Conn) StopSending* (id, code: LONGINT), NEW;
		(** Попросить вторую сторону прекратить отправку (STOP_SENDING). *)
		VAR f: Stream;
	BEGIN
		f := c.Find(id);
		IF (f # NIL) & ~f.stopQ & ~f.rdone THEN f.stopQ := TRUE; f.stopOut := code END
	END StopSending;

	PROCEDURE (c: Conn) MaxDatagram* (): INTEGER, NEW;
		(** Наибольшее тело датаграммы, которое примет вторая сторона и поместит наш пакет; 0 — датаграммы не согласованы. *)
		VAR m: LONGINT;
	BEGIN
		IF (c.pDgram <= 3) OR ~c.hsDone THEN RETURN 0 END;
		m := c.pDgram - 3;
		IF m > maxDgramPayload THEN m := maxDgramPayload END;
		RETURN SHORT(m)
	END MaxDatagram;

	PROCEDURE (c: Conn) SendDatagram* (IN b: ARRAY OF BYTE; pos, len: INTEGER): BOOLEAN, NEW;
		(** Поставить датаграмму (RFC 9221) в очередь отправки: копия, без выделений. FALSE — не согласованы, слишком велика,
			очередь (32) полна или соединение закрывается.
			Пред: 0 <= pos, 0 <= len <= LEN(b) - pos — 20 (S.MOVE границ не проверяет: иначе чужая память ушла бы в датаграмме). *)
		VAR at: INTEGER;
	BEGIN
		ASSERT((pos >= 0) & (len >= 0) & (len <= LEN(b) - pos), 20);	(* без переноса pos + len *)
		IF (c.state # stOpen) OR (len < 0) OR (len > c.MaxDatagram()) OR (c.dsCount = dqSlots) THEN RETURN FALSE END;
		IF c.dsq = NIL THEN NEW(c.dsq, dqSlots * dqSlot) END;
		at := (c.dsHead + c.dsCount) MOD dqSlots;
		IF len > 0 THEN S.MOVE(S.ADR(b[pos]), S.ADR(c.dsq[at * dqSlot]), len) END;
		c.dsLen[at] := len; INC(c.dsCount);
		RETURN TRUE
	END SendDatagram;

	PROCEDURE (c: Conn) Close* (code: LONGINT; IN reason: ARRAY OF SHORTCHAR), NEW;
		(** Закрыть соединение кодом приложения. *)
		VAR i: INTEGER;
	BEGIN
		IF c.state # stOpen THEN RETURN END;
		c.closeCode := code; c.closeApp := TRUE; c.closeQ := TRUE; c.closeFrame := 0;
		i := 0; WHILE (reason[i] # 0X) & (i < LEN(c.closeReason) - 1) DO c.closeReason[i] := reason[i]; INC(i) END;
		c.closeReason[i] := 0X;
		c.state := stClosing;
		(* приложение вызвало сам, Closed ему не нужен *)
		c.app := NIL
	END Close;

	(* --- создание соединений --- *)

	PROCEDURE (c: Conn) InitOwn (), NEW;
		(* свой идентификатор номер 0 — SCID рукопожатия *)
	BEGIN
		Copy(c.scid, 0, c.own[0].id, 0, cidLen); c.own[0].len := cidLen; c.own[0].seq := 0;
		c.own[0].live := TRUE; c.own[0].sent := TRUE; c.ownNext := 1; c.pAcl := 2;
		c.OwnTok(0);
		IF ~c.client & (c.cfg.prefAddr # 0) THEN
			(* идентификатор номер 1 — в preferred_address, NEW_CONNECTION_ID для него не нужен *)
			Rand(c.own[1].id, cidLen); c.own[1].len := cidLen; c.own[1].seq := 1; c.OwnTok(1);
			c.own[1].live := TRUE; c.own[1].sent := TRUE; c.ownNext := 2
		END
	END InitOwn;

	PROCEDURE DefaultConfig* (OUT cfg: Config);
	BEGIN
		cfg.maxData := 1048576; cfg.streamData := 262144; cfg.bidi := 100; cfg.uni := 100;
		cfg.idleMs := 30000; cfg.maxAckDelay := 25; cfg.sendBuf := 262144; cfg.dgram := 0; cfg.keyUpdate := 0; cfg.mtu := defMtu;
		cfg.prefAddr := 0; cfg.noMigration := FALSE
	END DefaultConfig;

	PROCEDURE NewConn (IN cfg: Config; client: BOOLEAN; peer, now: LONGINT): Conn;
		VAR c: Conn; lv, t: INTEGER;
	BEGIN
		NEW(c); c.cfg := cfg; c.client := client; c.peer := peer; c.now := now;
		FOR lv := 0 TO 2 DO c.sp[lv] := NewSpace(lv) END;
		FOR t := 0 TO 3 DO NEW(c.st[t], 8) END;
		c.recvMax := cfg.maxData; c.inLimit[0] := cfg.bidi; c.inLimit[1] := cfg.uni;
		c.pAckExp := 3; c.pMaxAckDelay := 25;
		c.cwnd := initCwnd; c.ssthresh := MAX(LONGINT); c.recStart := -1;
		c.mtu := minInitial; c.pMaxUdp := 65527; c.paceT := -1; c.paceAt := -1;
		c.lossTimer := -1; c.probeLv := -1; c.phaseStart := -1;
		c.srtt := initialRtt; c.rttvar := initialRtt DIV 2;
		c.idleMs := cfg.idleMs; c.idleAt := now + c.idleMs;
		NEW(c.ready, 8);
		c.sp[lvInit].ackDue := 0;
		RETURN c
	END NewConn;

	PROCEDURE NewClient* (IN cfg: Config; ctx: CryptoTLS.Context; IN name: ARRAY OF SHORTCHAR; peer, now: LONGINT): Conn;
		(** Клиент: ClientHello готов к отправке (Send). ctx — контекст TLS с ALPN и доверенными корнями. С тикетом сервера
			и ctx.SetQuicEarly(TRUE) — 0-RTT (EarlyOffered): потоки можно открывать и писать сразу. *)
		VAR c: Conn; pr: ARRAY 1024 OF SHORTCHAR; n: INTEGER;
	BEGIN
		c := NewConn(cfg, TRUE, peer, now);
		Rand(c.scid, cidLen); Rand(c.odcid, cidLen); c.InitOwn();
		c.olen := cidLen; c.dlen := cidLen;
		Copy(c.odcid, 0, c.dcid, 0, cidLen);
		c.InitKeys(c.odcid, cidLen);
		n := c.EncodeParams(pr);
		c.tls := CryptoTLS.NewQuic(ctx, TRUE, name, pr, n);
		c.CryptoOut();
		IF c.tls.QuicEarlyOffered() THEN
			(* 0-RTT по тикету: ключи из секрета ранних данных, пределы — запомненные параметры сервера (RFC 9000, 7.4.1) *)
			c.CollectKeys();
			n := c.tls.QuicRemembered(pr);
			IF (c.zTx # NIL) & (n > 0) & (c.ParseParams(pr, n, TRUE) = 1) THEN c.zeroOn := TRUE END
		END;
		RETURN c
	END NewClient;

	PROCEDURE EarlyCtx (IN cfg: Config; VAR out: ARRAY OF SHORTCHAR): INTEGER;
		(* контекст ранних данных сервера: пределы, которые клиент запоминает для 0-RTT (RFC 9000, 7.4.1) *)
		VAR b: ARRAY 64 OF BYTE; pos, i: INTEGER;
	BEGIN
		pos := 0;
		W.PutVar(b, pos, cfg.maxData); W.PutVar(b, pos, cfg.streamData); W.PutVar(b, pos, cfg.bidi);
		W.PutVar(b, pos, cfg.uni); W.PutVar(b, pos, cfg.dgram);
		FOR i := 0 TO pos - 1 DO out[i] := SHORT(CHR(b[i] MOD 256)) END;
		RETURN pos
	END EarlyCtx;

	PROCEDURE NewServer (IN cfg: Config; ctx: CryptoTLS.Context; peer, now: LONGINT; IN initCid: ARRAY OF BYTE; icl: INTEGER;
			IN clientCid: ARRAY OF BYTE; ccl: INTEGER; IN odcid: ARRAY OF BYTE; ol: INTEGER; retry: BOOLEAN;
			IN key: ARRAY OF SHORTCHAR; local: INTEGER): Conn;
		(* сервер по первому Initial: initCid — DCID пакета (из него начальные ключи), clientCid — SCID клиента;
		   odcid — DCID первого Initial клиента (после Retry — из токена) *)
		VAR c: Conn; pr: ARRAY 256 OF SHORTCHAR; n, i: INTEGER;
	BEGIN
		c := NewConn(cfg, FALSE, peer, now);
		FOR i := 0 TO 31 DO c.rkey[i] := key[i] END; c.hasKey := TRUE; c.lcl := local; c.lclIn := local;
		Rand(c.scid, cidLen); c.InitOwn();
		FOR i := 0 TO ccl - 1 DO c.dcid[i] := clientCid[i] END; c.dlen := ccl;
		FOR i := 0 TO ol - 1 DO c.odcid[i] := odcid[i] END; c.olen := ol;
		c.hasRetry := retry;
		IF retry THEN FOR i := 0 TO icl - 1 DO c.rcid[i] := initCid[i] END; c.rlen := icl END;
		c.validated := retry;
		FOR i := 0 TO icl - 1 DO c.initCid[i] := initCid[i] END; c.initLen := icl;
		c.InitKeys(initCid, icl);
		n := c.EncodeParams(pr);
		c.tls := CryptoTLS.NewQuic(ctx, FALSE, "", pr, n);
		n := EarlyCtx(cfg, pr);
		c.tls.QuicEarlyContext(pr, n);
		RETURN c
	END NewServer;

	PROCEDURE (c: Conn) Owns (IN cid: ARRAY OF BYTE; pos, n: INTEGER): BOOLEAN, NEW;
		(* идентификатор — один из наших (в том числе DCID первого Initial, пока клиент не перешёл на наш) *)
		VAR i: INTEGER; ok: BOOLEAN;
	BEGIN
		IF (n = cidLen) & (c.OwnSeq(cid, pos) >= 0) THEN RETURN TRUE END;
		IF c.initLen = n THEN
			ok := TRUE;
			FOR i := 0 TO n - 1 DO IF cid[pos + i] # c.initCid[i] THEN ok := FALSE END END;
			RETURN ok
		END;
		RETURN FALSE
	END Owns;

	(* --- конечная точка сервера: разбор датаграмм по соединениям --- *)

	PROCEDURE (a: Acceptor) Accept* (c: Conn), NEW, ABSTRACT;

	PROCEDURE NewEndpoint* (IN cfg: Config; ctx: CryptoTLS.Context; acc: Acceptor): Endpoint;
		VAR e: Endpoint;
	BEGIN
		NEW(e); e.cfg := cfg; e.ctx := ctx; e.acc := acc; NEW(e.conns, 16);
		CryptoFortunaRng.Generate(e.key, 0, 32);
		RETURN e
	END NewEndpoint;

	PROCEDURE (e: Endpoint) Count* (): INTEGER, NEW;
	BEGIN
		RETURN e.n
	END Count;

	PROCEDURE (e: Endpoint) SetKey* (IN key: ARRAY OF SHORTCHAR), NEW;
		(** Ключ конечной точки (32 байта): токены Retry и stateless reset. Тот же ключ после перезапуска — сброс соединений,
			которых процесс уже не знает, узнаётся клиентами (RFC 9000, 10.3.2). По умолчанию — случайный. Звать до соединений. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO 31 DO e.key[i] := key[i] END
	END SetKey;

	PROCEDURE Mac (e: Endpoint; IN data: ARRAY OF BYTE; n: INTEGER; OUT tag: ARRAY OF BYTE);
	BEGIN
		MacKey(e.key, data, n, tag)
	END Mac;

	PROCEDURE PutAddr (VAR b: ARRAY OF BYTE; pos: INTEGER; a: LONGINT);
		VAR i: INTEGER;
	BEGIN
		FOR i := 7 TO 0 BY -1 DO b[pos + i] := S.VAL(BYTE, SHORT(a MOD 256)); a := a DIV 256 END
	END PutAddr;

	PROCEDURE (e: Endpoint) MakeToken (IN od: ARRAY OF BYTE; ol: INTEGER; from, now: LONGINT; OUT tok: Buf), NEW;
		VAR b: ARRAY 64 OF BYTE; n, i: INTEGER; tag: ARRAY 16 OF BYTE;
	BEGIN
		b[0] := SHORT(SHORT(ol));
		FOR i := 0 TO ol - 1 DO b[1 + i] := od[i] END;
		n := 1 + ol;
		W.PutU32(b, n, now DIV 1000 MOD 4294967296); INC(n, 4);
		PutAddr(b, n, from); INC(n, 8);
		Mac(e, b, n, tag);
		NEW(tok, n + 16);
		FOR i := 0 TO n - 1 DO tok[i] := b[i] END;
		FOR i := 0 TO 15 DO tok[n + i] := tag[i] END
	END MakeToken;

	PROCEDURE (e: Endpoint) CheckToken (IN d: ARRAY OF BYTE; pos, tl: INTEGER; from, now: LONGINT;
			OUT od: ARRAY OF BYTE; OUT ol: INTEGER): BOOLEAN, NEW;
		VAR b: ARRAY 64 OF BYTE; n, i: INTEGER; tag: ARRAY 16 OF BYTE; ok: BOOLEAN; a: ARRAY 8 OF BYTE; ts: LONGINT;
	BEGIN
		ol := 0;
		IF (tl < 1 + 4 + 8 + 16) OR (tl > 60) THEN RETURN FALSE END;
		n := d[pos] MOD 256;
		IF (n < 1) OR (n > 20) OR (1 + n + 12 + 16 # tl) THEN RETURN FALSE END;
		FOR i := 0 TO tl - 17 DO b[i] := d[pos + i] END;
		Mac(e, b, tl - 16, tag);
		ok := TRUE;
		FOR i := 0 TO 15 DO IF tag[i] # d[pos + tl - 16 + i] THEN ok := FALSE END END;
		IF ~ok THEN RETURN FALSE END;
		PutAddr(a, 0, from);
		FOR i := 0 TO 7 DO IF a[i] # b[1 + n + 4 + i] THEN ok := FALSE END END;
		ts := W.GetU32(b, 1 + n);
		IF ~ok OR (ABS(now DIV 1000 - ts) > 60) THEN RETURN FALSE END;
		FOR i := 0 TO n - 1 DO od[i] := b[1 + i] END;
		ol := n;
		RETURN TRUE
	END CheckToken;

	PROCEDURE (e: Endpoint) Queue (pkt: Buf; to: LONGINT; local: INTEGER), NEW;
	BEGIN
		IF e.nsq < LEN(e.sq) THEN e.sq[e.nsq] := pkt; e.sqTo[e.nsq] := to; e.sqLcl[e.nsq] := local; INC(e.nsq) END
	END Queue;

	PROCEDURE (e: Endpoint) Reset (IN d: ARRAY OF BYTE; pos, len: INTEGER; from: LONGINT; local: INTEGER), NEW;
		(* короткий пакет к незнакомому идентификатору: stateless reset (RFC 9000, 10.3) — короче вызвавшего (петля двух
		   сторон затухает), не короче 21 байта, в хвосте токен идентификатора от ключа. Пакет похож на обычный короткий *)
		VAR pkt: Buf; n: INTEGER; tok: ARRAY 16 OF BYTE; r: ARRAY 1 OF BYTE;
	BEGIN
		IF e.nsq >= LEN(e.sq) THEN RETURN END;	(* очередь полна: поток мусора не выделяет памяти *)
		n := len - 1; IF n > resetMax THEN n := resetMax END;
		IF mutResetNotSmaller IN mutations THEN n := len END;
		IF n < 21 THEN RETURN END;
		ResetTok(e.key, d, pos + 1, tok);
		NEW(pkt, n);
		IF n - 16 <= 64 THEN Rand(pkt^, n - 16) ELSE Rand(pkt^, 64) END;	(* больше 64 — только порча *)
		Rand(r, 1); pkt[0] := SHORT(SHORT(40H + r[0] MOD 64));
		Copy(tok, 0, pkt^, n - 16, 16);
		e.Queue(pkt, from, local); INC(e.resets)
	END Reset;

	PROCEDURE (e: Endpoint) Version (IN d: ARRAY OF BYTE; dp, dl, sp, sl: INTEGER; from: LONGINT), NEW;
		(* Version Negotiation (RFC 9000, 17.2.1) *)
		VAR pkt: Buf; n, i: INTEGER; r: ARRAY 1 OF BYTE;
	BEGIN
		NEW(pkt, 7 + dl + sl + 4);
		Rand(r, 1);
		pkt[0] := S.VAL(BYTE, 128 + (r[0] MOD 128));
		W.PutU32(pkt^, 1, 0);
		pkt[5] := SHORT(SHORT(sl)); n := 6;
		FOR i := 0 TO sl - 1 DO pkt[n + i] := d[sp + i] END; INC(n, sl);
		pkt[n] := SHORT(SHORT(dl)); INC(n);
		FOR i := 0 TO dl - 1 DO pkt[n + i] := d[dp + i] END; INC(n, dl);
		W.PutU32(pkt^, n, version);
		e.Queue(pkt, from, 0); INC(e.vneg)
	END Version;

	PROCEDURE (e: Endpoint) SendRetry (IN d: ARRAY OF BYTE; dp, dl, sp, sl: INTEGER; from, now: LONGINT), NEW;
		VAR pkt: Buf; n, i, tl: INTEGER; r: ARRAY 8 OF BYTE; tok: Buf; tag, od: ARRAY 20 OF BYTE; full: ARRAY 160 OF BYTE;
	BEGIN
		Rand(r, cidLen);
		FOR i := 0 TO dl - 1 DO od[i] := d[dp + i] END;
		e.MakeToken(od, dl, from, now, tok);
		tl := LEN(tok^);
		n := 0;
		full[0] := S.VAL(BYTE, 0F0H); W.PutU32(full, 1, version);
		full[5] := SHORT(SHORT(sl)); n := 6;
		FOR i := 0 TO sl - 1 DO full[n + i] := d[sp + i] END; INC(n, sl);
		full[n] := cidLen; INC(n);
		FOR i := 0 TO cidLen - 1 DO full[n + i] := r[i] END; INC(n, cidLen);
		FOR i := 0 TO tl - 1 DO full[n + i] := tok[i] END; INC(n, tl);
		C.RetryTag(od, dl, full, n, tag);
		NEW(pkt, n + 16);
		FOR i := 0 TO n - 1 DO pkt[i] := full[i] END;
		FOR i := 0 TO 15 DO pkt[n + i] := tag[i] END;
		e.Queue(pkt, from, 0); INC(e.retries)
	END SendRetry;

	PROCEDURE (e: Endpoint) Lookup (IN d: ARRAY OF BYTE; pos, n: INTEGER): Conn, NEW;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO e.n - 1 DO
			IF e.conns[i].Owns(d, pos, n) THEN RETURN e.conns[i] END
		END;
		RETURN NIL
	END Lookup;

	PROCEDURE (e: Endpoint) Add (c: Conn), NEW;
		VAR nc: POINTER TO ARRAY OF Conn; i: INTEGER;
	BEGIN
		IF e.n = LEN(e.conns^) THEN
			NEW(nc, 2 * e.n);
			FOR i := 0 TO e.n - 1 DO nc[i] := e.conns[i] END;
			e.conns := nc
		END;
		e.conns[e.n] := c; INC(e.n); c.ep := e
	END Add;

	PROCEDURE (e: Endpoint) DatagramAt* (IN d: ARRAY OF BYTE; pos, len: INTEGER; from: LONGINT; local: INTEGER; now: LONGINT), NEW;
		(** Датаграмма, принятая своим сокетом номер local (0 — основной, 1 — предпочтительного адреса) с адреса from. Ответ
			уходит с того сокета, который назовёт Poll (local). *)
		VAR first, dl, sl, dp, sp, p, end, typ: INTEGER; ver, tl, k: LONGINT; c: Conn; od, ic, cc: ARRAY 20 OF BYTE; ol: INTEGER;
			ok: BOOLEAN;
	BEGIN
		end := pos + len;
		IF len < 1 THEN RETURN END;
		first := d[pos] MOD 256;
		IF first < 128 THEN
			(* короткий заголовок: DCID — наш идентификатор фиксированной длины *)
			IF len < 1 + cidLen THEN INC(e.dropped); RETURN END;
			c := e.Lookup(d, pos + 1, cidLen);
			IF c = NIL THEN INC(e.dropped); e.Reset(d, pos, len, from, local) ELSE c.lclIn := local; c.Recv(d, pos, len, from, now) END;
			RETURN
		END;
		IF len < 7 THEN INC(e.dropped); RETURN END;
		ver := W.GetU32(d, pos + 1);
		dl := d[pos + 5] MOD 256; dp := pos + 6;
		IF dp + dl + 1 > end THEN INC(e.dropped); RETURN END;
		sl := d[dp + dl] MOD 256; sp := dp + dl + 1;
		IF sp + sl > end THEN INC(e.dropped); RETURN END;
		IF ver # version THEN
			IF (ver # 0) & (len >= minInitial) & (dl <= 255) THEN e.Version(d, dp, dl, sp, sl, from) ELSE INC(e.dropped) END;
			RETURN
		END;
		IF (dl > 20) OR (sl > 20) THEN INC(e.dropped); RETURN END;
		typ := (first DIV 16) MOD 4;
		c := e.Lookup(d, dp, dl);
		IF c # NIL THEN c.lclIn := local; c.Recv(d, pos, len, from, now); RETURN END;
		IF (typ # 0) OR (len < minInitial) OR (dl < 8) THEN INC(e.dropped); RETURN END;
		(* новое соединение: Initial *)
		p := sp + sl;
		IF ~W.GetVar(d, p, end, tl) OR (p + tl > end) THEN INC(e.dropped); RETURN END;
		ok := TRUE; ol := dl;
		FOR k := 0 TO dl - 1 DO od[SHORT(k)] := d[dp + SHORT(k)] END;
		IF e.retry THEN
			IF tl = 0 THEN e.SendRetry(d, dp, dl, sp, sl, from, now); RETURN END;
			IF ~e.CheckToken(d, p, SHORT(tl), from, now, od, ol) THEN INC(e.dropped); RETURN END
		END;
		FOR k := 0 TO dl - 1 DO ic[SHORT(k)] := d[dp + SHORT(k)] END;
		FOR k := 0 TO sl - 1 DO cc[SHORT(k)] := d[sp + SHORT(k)] END;
		c := NewServer(e.cfg, e.ctx, from, now, ic, dl, cc, sl, od, ol, e.retry, e.key, local);
		e.Add(c); INC(e.accepted);
		IF e.acc # NIL THEN e.acc.Accept(c) END;
		c.Recv(d, pos, len, from, now)
	END DatagramAt;

	PROCEDURE (e: Endpoint) Datagram* (IN d: ARRAY OF BYTE; pos, len: INTEGER; from, now: LONGINT), NEW;
		(** Датаграмма, принятая (основным) сокетом с адреса from. *)
	BEGIN
		e.DatagramAt(d, pos, len, from, 0, now)
	END Datagram;

	PROCEDURE (e: Endpoint) Reap (), NEW;
		VAR i, j: INTEGER;
	BEGIN
		j := 0;
		FOR i := 0 TO e.n - 1 DO
			IF ~e.conns[i].IsClosed() THEN e.conns[j] := e.conns[i]; INC(j) END
		END;
		FOR i := j TO e.n - 1 DO e.conns[i] := NIL END;
		e.n := j
	END Reap;

	PROCEDURE (e: Endpoint) Poll* (VAR out: ARRAY OF BYTE; OUT to: LONGINT; now: LONGINT): INTEGER, NEW;
		(** Следующая датаграмма на отправку: длина (0 — нечего) и адрес получателя. *)
		VAR n, i, k: INTEGER;
	BEGIN
		to := 0; e.local := 0;
		IF e.nsq > 0 THEN
			n := LEN(e.sq[0]^);
			FOR i := 0 TO n - 1 DO out[i] := e.sq[0][i] END;
			to := e.sqTo[0]; e.local := e.sqLcl[0];
			FOR i := 1 TO e.nsq - 1 DO e.sq[i - 1] := e.sq[i]; e.sqTo[i - 1] := e.sqTo[i]; e.sqLcl[i - 1] := e.sqLcl[i] END;
			e.sq[e.nsq - 1] := NIL; DEC(e.nsq);
			RETURN n
		END;
		FOR k := 0 TO e.n - 1 DO
			i := (e.rr + k) MOD e.n;
			n := e.conns[i].Send(out, now);
			IF n > 0 THEN e.rr := (i + 1) MOD e.n; to := e.conns[i].dest; e.local := e.conns[i].destLcl; RETURN n END
		END;
		RETURN 0
	END Poll;

	PROCEDURE (e: Endpoint) NextTimer* (): LONGINT, NEW;
		VAR i: INTEGER; t, x: LONGINT;
	BEGIN
		t := -1;
		FOR i := 0 TO e.n - 1 DO
			x := e.conns[i].NextTimer();
			IF (x >= 0) & ((t < 0) OR (x < t)) THEN t := x END
		END;
		RETURN t
	END NextTimer;

	PROCEDURE (e: Endpoint) OnTimer* (now: LONGINT), NEW;
		VAR i: INTEGER; x: LONGINT;
	BEGIN
		FOR i := 0 TO e.n - 1 DO
			x := e.conns[i].NextTimer();
			IF (x >= 0) & (x <= now) THEN e.conns[i].OnTimer(now) END
		END;
		e.Reap()
	END OnTimer;

	PROCEDURE (e: Endpoint) Close* (), NEW;
		(** Закрыть все соединения кодом 0. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO e.n - 1 DO e.conns[i].Close(0, "") END
	END Close;

BEGIN
	ackr := W.NewRanges();
	NEW(hb, 131072)
END WebQuic.
