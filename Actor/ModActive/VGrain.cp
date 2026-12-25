MODULE ActorVGrain;
(** Интерфейс одобрен владельцем 03.12.2026.

	Виртуальные акторы поверх ядра ActorV (docs/vactors-plan.md, шаг 3;
	ADR 0046). Адрес — значение Id: вид и ключ (целое 64 бита; строка
	превращается в ключ процедурой KeyOf). Актора нет, пока ему не
	написали: первое письмо поднимает его (ячейка ActorV, состояние из
	снимка хранилища), простаивающий выгружается (Tick: снимок и
	остановка), следующее письмо поднимает снова.

	Состояние — две записи без указателей вне кучи:
	- сохраняемая — расширение State; это состояние ячейки ActorV, снимок —
	  копия её байтов с заголовком версии; указатель или раскладка,
	  разная на i386 и amd64, — отказ при регистрации вида;
	- временная — расширение Temp; в снимок не идёт, после каждого подъёма
	  и перезапуска заполнена нулями (наблюдатели, кеш).
	Вид без хранилища (store = NIL) — «без журнала»: выгрузка просто
	забывает актора, подъём начинается с нулей.

	Снимок (как Stores): заголовок 16 байт — номер имени типа состояния по
	словарю хранилища, байт версии, длина, ноль; затем байты записи.
	Подъём: имя типа и версия совпали, длина равна размеру — копия байтов;
	версия другая и для неё есть перевод (AddConverter) — запись старого
	типа на байтах снимка и Converter.Convert; иначе актор «чужой»: письмо
	отвергается (alien), байты в хранилище не трогаются.

	Журнал пачками (шаг 4, ADR 0048). Вид с хранилищем при заданном
	журнале (SetLog) — журнальный: каждое разобранное письмо его акторов
	(кроме Started и Stopping) дописывается байтами в общую пачку узла
	(ключ, номер вида и типа письма в словаре пачки, длина, байты); Flush
	пишет пачку одной записью журнала (Log.Append: на носитель) и затем
	редкие снимки (SetSnapEvery) с номером этой записи. Порядок «сначала
	данные, потом состояние»: снимок с номером записи N кладётся в
	хранилище только после того, как запись N стала стойкой; выгрузка и
	SaveAll сначала сбрасывают пачку. Подъём после падения — Recover:
	записи журнала по порядку, письмо ключа с номером записи больше номера
	его снимка снова кладётся в ящик (актор поднимается из снимка), письма
	с номером не больше — пропускаются. На проигрыше Replaying() = TRUE:
	Tell и Request этого модуля молчат. Checkpoint — снимки всех поднятых,
	Sync хранилищ, Trim журнала. Вид без хранилища в журнал не пишет.

	Исполнение — ActorV.Run. Трап в обработчике решает стратегия корня
	ActorV (SetRootStrategy); перезапуск снова поднимает состояние из
	снимка, у журнального вида затем проигрывает хвост журнала — письма
	ключа после снимка из записей журнала и из несброшенной пачки
	(ActorV.Replay; Tell и Request молчат); у вида без журнала изменения
	после снимка теряются. Письмо, на котором случился трап, в журнал не
	попало и не повторяется. Запрос без ожидания —
	Request, ответ — ActorV.Reply; актор с запросом в пути не выгружается,
	пока не прошёл его срок. Ask (с ожиданием) — только вне Run; из
	любого обработчика — трап askInHandler. Passivate(self) из обработчика
	откладывается до конца разбора письма и пустого ящика (у журнального
	вида — до Flush): снимок включает это письмо.

	Небезопасный код (SYSTEM) — в этом модуле и в ActorV; модуль
	пользователя SYSTEM не импортирует. Память вне кучи — ActorVOs (Linux, Windows). *)

	IMPORT S := SYSTEM, Kernel, Services, Os := ActorVOs, SysOs := Os, ActorV;

	CONST
		retryMax = 20000;	(* Passivate, With: уступок процессора в ожидании занятого актора (режим нитей) *)
		(** результаты: res у RegisterKind/AddConverter, lastRes после отказа *)
		ok* = 0;
		hasPointers* = 1;	(** в записи указатель *)
		notPortable* = 2;	(** раскладка i386 и amd64 расходится (подсказка — ActorV.hint) *)
		noMemory* = 4;	(** система не дала памяти *)
		alien* = 7;	(** снимок ключа не читается: чужой тип или версия без перевода *)
		storeFailed* = 8;	(** хранилище не приняло снимок: актор не выгружен *)
		askTimeout* = 9;	(** Ask: ответа нет в срок *)
		wrongAnswer* = 10;	(** Ask: ответ другого типа *)
		refused* = 11;	(** ActorV отказал (причина — ActorV.lastRes) *)
		badVersion* = 12;	(** AddConverter: версия равна текущей или вне 0..255 *)
		logFailed* = 13;	(** журнал не принял пачку или не прочитан *)
		remote* = 14;	(** Request и Ask: ключ живёт на другом узле (SetRouter) — запросы между узлами не сделаны *)

		askInHandler* = 24;	(** трап: Ask из обработчика письма *)

		(** порчи — только для тестов (mutation) *)
		mutNoTempZero* = 0;	(** временная часть не обнуляется при подъёме *)
		mutNoSave* = 1;	(** выгрузка не пишет снимок *)
		mutNoVersionCheck* = 2;	(** версия снимка не сверяется *)
		mutNoPtrCheck* = 3;	(** указатель в состоянии не отвергается *)
		mutKeepStale* = 4;	(** запись таблицы не убирается при выгрузке *)
		mutNoShift* = 5;	(** удаление из таблицы без сдвига (дыра рвёт цепочку) *)
		mutIgnoreMailbox* = 6;	(** выгружается и актор с письмами в ящике *)
		mutNoAskTrap* = 7;	(** Ask из обработчика не трап *)
		mutSaveTemp* = 8;	(** в снимок идёт временная часть вместо сохраняемой *)
		mutNoTypeCheck* = 9;	(** имя типа в заголовке снимка не сверяется *)
		mutNoJournal* = 10;	(** письма журнального вида в пачку не пишутся *)
		mutReplayAll* = 11;	(** проигрыш не сверяет номер записи с номером снимка *)
		mutSnapBeforeLog* = 12;	(** снимок пишется, не сбросив пачку *)
		mutNoReplayMute* = 13;	(** на проигрыше Tell и Request уходят *)
		mutKeepBatchDict* = 14;	(** словарь пачки не сбрасывается после записи *)
		mutTrimEarly* = 15;	(** Checkpoint режет журнал, не записав снимков *)
		mutPassNow* = 16;	(** Passivate(self) выгружает сразу, посреди обработчика *)
		mutIgnoreRequest* = 17;	(** выгружается и актор с запросом в пути *)
		mutJournalAll* = 18;	(** в журнал пишет и вид без хранилища *)
		mutCompactStale* = 19;	(** MemStore.Compact не переносит адреса записей *)
		mutKeepMoved* = 20;	(** TakeOut не удаляет снимок ушедшего ключа *)
		mutAfterDirect* = 21;	(** After ставит таймер прямо на ячейку: после выгрузки письмо мёртвое *)
		mutNoTail* = 22;	(** перезапуск журнального актора — только снимок, без хвоста журнала *)
		mutSplitBit* = 23;	(** деление куска таблицы ключей идёт не по тому биту хеша: ключи уходят не в свой кусок *)
		mutSegEdge* = 24;	(** адресация таблицы ключей: последнее место куска — это его первое место *)
		mutClaimLeak* = 25;	(** письмо с подъёмом (LocTell): поднятая ячейка не отпускается после письма — Started и письмо не разбираются *)
		mutProfKeyCell0* = 27;	(** профиль по ключу: все ключи копятся в одной записи (ячейка 0), не в своей (ADR 0198) *)
		mutNoSeq* = 26;	(** запись таблицы ключей не меняет версию шарда: читатель без замка видит смесь двух записей (ADR 0124) *)

		snapHead = 24;	(* typeNo, версия, длина, 0, номер записи журнала (8) *)
		chunkCells = 4096;
		nShards = 64;	(* таблица ключей вида — по шардам ключа (ADR 0079): замок и таблица на шард *)
		shardSpan = 33554432;	(* позиций на шард в сквозной позиции p = шард * shardSpan + место *)
		segBits = 12; segCap = 4096;	(* таблица ключей: кусок — 4096 мест по 16 байт (64 КБ) *)
		segFill = 3072;	(* в куске не больше 3/4 занятых мест; полный кусок делится надвое *)
		maxDirBits = 18;	(* каталог — до 2^18 кусков (старшие биты хеша; младшие 12 — место в куске) *)
		maxEsz = 32;	(* самая большая запись таблицы кусками (MemStore) *)
		sideBytes = 40;
		pkBytes = 32;	(* запись профиля по ключу: ключ, писем, время Handle — сумма и наибольшее (ADR 0198) *)
		page = 4096;
		arenaBytes = 100000H;
		memShards = 16;	(* долей MemStore *)

		fUp = 0;	(* ячейка получила Started: следующий Started — перезапуск *)
		fDue = 1;	(* ячейка в списке дел Flush *)
		fPass = 2;	(* просили выгрузить (Passivate из своего обработчика) *)
		fSnap = 3;	(* пора снимка (SetSnapEvery) *)

		(* пачка журнала: заголовок (магия, число писем), записи по 16 байт
		   заголовка (ключ 8, вид * 65536 + тип, длина) и байты до кратного 4;
		   вид 0 — запись словаря: ключ — номер, тип — opKind или opType,
		   байты — имя по два байта на знак *)
		bHead = 8; recHead = 16;
		batchMagic = 56474231H;	(* "VGB1" *)
		opKind = 1; opType = 2;
		maxBt = 250;	(* типов писем в словаре пачки *)
		dueBytes = 16;

	TYPE
		(** Адрес виртуального актора: вид и ключ. 16 байт, одинаково на i386
			и amd64 — можно класть в письма и состояния. *)
		Id* = RECORD
			kind-, pad-: INTEGER;
			key-: LONGINT
		END;

		(** Сохраняемая часть состояния: запись без указателей. *)
		State* = ABSTRACT RECORD (ActorV.State) END;

		(** Временная часть состояния: не в снимок, после подъёма нули. *)
		Temp* = ABSTRACT RECORD END;
		NoTemp* = RECORD (Temp) END;	(** вид без временной части *)

		(** Перевод снимка старой версии в текущую. *)
		Converter* = POINTER TO ABSTRACT RECORD END;

		(** Хранилище снимков. Записи — по паре (номер вида, ключ); номера
			имён — словарь хранилища: то же имя — тот же номер. *)
		Store* = POINTER TO ABSTRACT RECORD END;

		Addrs = POINTER TO ARRAY OF S.ADDRESS;
		Ints = POINTER TO ARRAY OF INTEGER;

		(** Таблица «(вид, ключ) -> запись» вне кучи, растущая кусками (ADR 0058, 0059): расширяемое
			хеширование. Запись — esz байт, ключ (LONGINT) в её начале; вид — INTEGER по смещению
			kindOff (-1 — вида нет, хеш от 0); занятость — INTEGER по смещению usedOff, не 0 — место
			занято. Позиция записи p — номер куска * 4096 + место: обходы идут по p от 0 до Limit()-1.
			Внутреннее устройство для ActorVGrain и ActorVJournal; записи читают и пишут по адресу At(p). *)
		Chunks* = RECORD
			esz, kindOff, usedOff: INTEGER;
			dir: Ints; dbits: INTEGER;	(* каталог: 2^dbits номеров кусков, индекс — старшие dbits бит хеша *)
			segs: Addrs; segCnt, segDep: Ints; nseg: INTEGER	(* куски: адрес, занято, глубина деления *)
		END;

		(** Доля MemStore: своя таблица, свои участки, свой замок (ADR 0079, шаг 4). *)
		MemShard = RECORD
			lk: INTEGER;	(* спин-замок доли; лист, но Compact держит одну долю, пока переносит записи *)
			t: Chunks;	(* таблица «(вид, ключ) -> запись» кусками *)
			arena: S.ADDRESS; used: INTEGER; garbage: LONGINT;
			arenas: Addrs; nAr: INTEGER	(* все участки доли: Compact возвращает их системе *)
		END;

		MemStore* = POINTER TO LIMITED RECORD (Store)
			count-: INTEGER;	(** записей *)
			bytes-, garbage-: LONGINT;	(** байт в записях; байт, брошенных при росте и удалении записей (до Compact) *)
			cl: INTEGER;	(* короткий спин-замок счётчиков выше *)
			sh: ARRAY memShards OF MemShard;	(* записи делятся по хешу (вид, ключ): вызовы Put, Get, Delete разных долей не мешают друг другу *)
			names: POINTER TO ARRAY OF POINTER TO ARRAY OF CHAR; nNames: INTEGER
		END;

		(** Маршрутизатор кластера (ActorVNet, шаг 5): решает, на каком узле
			живёт ключ, и уносит письма чужих ключей. *)
		Router* = POINTER TO ABSTRACT RECORD END;

		(** Журнал пачек узла: записи — байты пачки, номера записей растут с 1
			без пропусков. *)
		Log* = POINTER TO ABSTRACT RECORD END;

		(** Приёмник записей Log.Read. *)
		LogReader* = POINTER TO ABSTRACT RECORD END;

		Conv = POINTER TO RECORD
			version: INTEGER;
			typ: Kernel.Type;
			c: Converter;
			next: Conv
		END;

		Kind* = POINTER TO LIMITED RECORD
			id-: INTEGER;	(** номер вида, с 1; он же Id.kind *)
			version-: INTEGER;	(** версия снимка, 0..255 *)
			idle-: INTEGER;	(** тиков без писем до выгрузки; 0 — не выгружать *)
			clock-: INTEGER;	(** проходов Tick *)
			active-: INTEGER;	(** поднятых сейчас *)
			activations-, passivations-, loads-, saves-, converted-, aliens-: LONGINT;
			noJournal-: BOOLEAN;	(** вид с хранилищем не пишет журнал (SetJournal) *)
			snapEvery-: INTEGER;	(** журнальный вид: снимок актора после стольких писем; 0 — только при выгрузке *)
			journaled-: LONGINT;	(** писем записано в пачки *)
			store-: Store;	(** NIL — вид без журнала *)
			conc: BOOLEAN;	(* хранилище многонитевое (Store.Concurrent): вызовы без замка stl *)
			name: POINTER TO ARRAY OF CHAR;
			vk: ActorV.Kind;
			typ, ttyp: Kernel.Type;
			size, tsize, stride: INTEGER;
			kindNo, typeNo: INTEGER;	(* номера в словаре хранилища *)
			convs: Conv;
			side: Addrs; nside: INTEGER;
			pk: Addrs;	(* профиль по ключу: куски по ячейкам параллельно side, вне кучи; 0 — нет (ADR 0198) *)
			tab: ARRAY nShards OF Chunks;	(* таблицы «ключ -> ячейка» кусками, по шардам ключа *)
			cursor-: INTEGER;	(** ячейка, с которой продолжит проход Tick; 0 — проход окончен (ADR 0178) *)
			bstamp, bidx: INTEGER	(* номер пачки и номер вида в её словаре *)
		END;

		(* боковая запись ячейки: ключ, номер записи журнала снимка, срок
		   запроса в пути (Services.Ticks), поколение, проход последнего
		   письма, флаги, писем с последнего снимка; затем временная часть *)
		SideRec = RECORD key, snap, until: LONGINT; gen, last, flags, cnt: INTEGER END;
		PkRec = RECORD key, msgs, hNs, hMax: LONGINT END;	(* pkBytes *)
		Pk = POINTER [untagged] TO PkRec;

		(** Профиль виртуального актора по ключу (ProfileOfKey, ProfileTopKeys): с подъёма в ячейке или ProfileKeysReset. *)
		KeyProfile* = RECORD
			key-: LONGINT;
			msgs-: LONGINT;	(** писем разобрано Handle (с Started и Stopping) *)
			handlerNs-, handlerMaxNs-: LONGINT	(** время в Handle, нс: сумма и наибольшее *)
		END;
		Side = POINTER [untagged] TO SideRec;
		TabRec = RECORD key: LONGINT; i, gen: INTEGER END;
		TE = POINTER [untagged] TO TabRec;
		StRec = RECORD key: LONGINT; type, len, cap, pad: INTEGER; adr: S.ADDRESS END;
		SE = POINTER [untagged] TO StRec;

		(* Ask: местный актор-посредник *)
		AskBox = RECORD (ActorV.State)
			phase, id, len, timedOut, ms, pad: INTEGER;
			to: ActorV.Ref;
			typ: S.ADDRESS;
			buf: ARRAY ActorV.maxMsg OF BYTE
		END;

		Loader = RECORD (ActorV.Visitor) k: Kind; res, bi, len: INTEGER END;	(* снимок длины len уже в буфере bi *)
		Saver = RECORD (ActorV.Visitor) k: Kind; bi: INTEGER END;
		DueRec = RECORD kid, i, gen, pad: INTEGER END;
		DE = POINTER [untagged] TO DueRec;
		Replayer = POINTER TO RECORD (LogReader)
			kinds: ARRAY 256 OF Kind;
			types: ARRAY maxBt + 1 OF Kernel.Type;
			tail: BOOLEAN;	(* хвост одного ключа при перезапуске: письма — ActorV.Replay *)
			tk: Kind; tkey, tsnap: LONGINT; tself: ActorV.Ref
		END;
		AskSet = RECORD (ActorV.Visitor) to: ActorV.Ref; ms: INTEGER END;

		(* After: письмо виртуальному актору в конверте местному посреднику *)
		Envelope = RECORD (ActorV.Msg)
			to: Id;	(* 0 *)
			typ: LONGINT;	(* 16: описатель типа письма (адрес) *)
			len, pad: INTEGER;	(* 24 *)
			buf: ARRAY ActorV.maxMsg - 32 OF BYTE	(* 32: занятая часть письма *)
		END;
		Relay = RECORD (ActorV.State) END;
		AskGet = RECORD (ActorV.Visitor) phase, timedOut, len: INTEGER; typ, dst: S.ADDRESS END;

	VAR
		lastRes-: INTEGER;	(** причина последнего отказа *)
		mutations*: SET;	(** порчи для тестов *)
		keyProf: BOOLEAN;	(* профиль по ключу включён (ProfileKeys) *)

		kinds: POINTER TO ARRAY OF Kind; nKinds: INTEGER;
		byV: POINTER TO ARRAY OF Kind;	(* номер вида ActorV -> вид *)
		scratch: S.ADDRESS;	(* копия делимого куска таблицы (до maxEsz байт на место); одна на модуль *)
		scr: S.ADDRESS; scrBytes: INTEGER;	(* выровненная копия старого снимка для перевода *)
		gl: ActorV.RLock;	(* общий замок вида зёрен: журнал, пачка, обходы, Ask, Relay; порядок замков: gl -> sl -> leaf *)
		sl: ARRAY nShards OF ActorV.RLock;	(* замок операций над ключами шарда: подъём, выгрузка, остановка, Tell с подъёмом *)
		ext: ActorV.RLock;	(* буфер снимка внешней нити (не рабочей): одна на всех таких нитей *)
		stl: ActorV.RLock;	(* хранилища видов: Store не обязан быть многонитевым (вызовы под этим замком) *)
		scrl: ActorV.RLock;	(* scr: перевод старого снимка *)
		sidel, scl: INTEGER;	(* короткие спин-замки: рост боковых массивов; scratch *)
		bufNeed: INTEGER;	(* наибольший снимок видов: буфер нити не меньше *)
		bufs: ARRAY ActorV.maxW + 1 OF POINTER TO ARRAY OF BYTE;	(* снимок: заголовок и байты; на нить своя (BI) *)
		tlock: ARRAY nShards * 16 OF INTEGER;	(* замки шардов таблиц: пишут под ним и общим замком; читатель (Tell) его не берёт (ADR 0124) *)
		tver: ARRAY nShards * 16 OF INTEGER;	(* версия таблицы шарда: нечётная — идёт запись; читатель без замка сверяет её до и после поиска (ADR 0124) *)
		saveBusyT: ARRAY ActorV.maxW + 1 OF BOOLEAN;	(* последний отказ снимка или выгрузки на нити — актор занят письмом (Claim): позже *)

		(** журнал пачек *)
		log-: Log;	(** NIL — журнала нет *)
		lastSeq-: LONGINT;	(** номер последней стойкой записи *)
		batches-, records-, logBytes-: LONGINT;	(** записей (пачек), писем в них, байт *)
		replayed-, skipped-, lost-, muted-: LONGINT;	(** проигрыш: писем в ящики; старше снимка; не поднято (вид, тип, чужой); не ушло писем *)
		tails-, tailed-, tailFailures-: LONGINT;	(** перезапуск журнального актора: проигрышей хвоста; писем в них; журнал не прочитан *)
		logFailures-: LONGINT;	(** отказов журнала *)
		batchLimit-: INTEGER;	(** пачка больше — пишется сразу *)
		bb: POINTER TO ARRAY OF BYTE; bn, bcount, bno, nbk, nbt: INTEGER;
		btypes: ARRAY maxBt OF S.ADDRESS; lastT: S.ADDRESS; lastTi: INTEGER;
		due: S.ADDRESS; dueCap, nDue: INTEGER;
		replaying: BOOLEAN; replayer, tailer: Replayer; rscr: S.ADDRESS;
		msgBase: Kernel.Type;

		router: Router;

		askKind: ActorV.Kind; asker: ActorV.Ref; askSample: AskBox; startedSample: ActorV.Started;

		relayKind: ActorV.Kind; relay: ActorV.Ref; relaySample: Relay; env: Envelope; escr: S.ADDRESS;
		timerLetters-, timerLost-: LONGINT;	(** After: писем доставлено адресату; не доставлено (отказ Tell) *)

	(* --- методы, которые пишет пользователь ------------------------------------------- *)

	PROCEDURE (VAR s: State) Handle* (IN self: Id; VAR t: Temp; IN m: ActorV.Msg), NEW, ABSTRACT;
	(** Обработчик письма. self — адрес актора, t — временная часть, m —
		письмо (лежит в блоке ActorV до возврата). Первое письмо после
		подъёма — ActorV.Started (состояние уже из снимка), последнее —
		ActorV.Stopping (изменения в нём в снимок не попадают). *)

	PROCEDURE (c: Converter) Convert* (IN old: State; VAR s: State): BOOLEAN, NEW, ABSTRACT;
	(** old — снимок старой версии в виде её типа; s — новое состояние
		(нули). FALSE — перевод невозможен: актор «чужой». *)

	PROCEDURE (s: Store) TypeNo* (IN name: ARRAY OF CHAR): INTEGER, NEW, ABSTRACT;
	(** Пост: номер имени в словаре хранилища, с 1; то же имя — тот же номер. *)

	PROCEDURE (s: Store) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — первые len байт b записаны под (kind, key) вместо прежних. *)

	PROCEDURE (s: Store) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — запись есть, len — её длина, в b — первые MIN(len, LEN(b)) байт. *)

	PROCEDURE (s: Store) Delete* (kind: INTEGER; key: LONGINT), NEW, ABSTRACT;

	PROCEDURE (s: Store) Concurrent* (): BOOLEAN, NEW, EXTENSIBLE;
	(** Пост: TRUE — Put, Get, Delete, Next, Compact и Sync можно звать с нескольких нитей сразу (хранилище само берёт свои замки).
		По умолчанию FALSE: надстройка зовёт хранилище под одним замком (режим нитей ActorV, ADR 0079). *)
	BEGIN
		RETURN FALSE
	END Concurrent;

	PROCEDURE (s: Store) Sync* (): BOOLEAN, NEW, EXTENSIBLE;
	(** Пост: TRUE — всё записанное на носителе. По умолчанию TRUE (память). *)
	BEGIN
		RETURN TRUE
	END Sync;

	PROCEDURE (s: Store) Compact* (): BOOLEAN, NEW, EXTENSIBLE;
	(** Уборка байтов, брошенных при переписывании и удалении записей.
		Пост: TRUE — убрано (или убирать нечего). *)
	BEGIN
		RETURN TRUE
	END Compact;

	PROCEDURE (r: Router) Here* (IN to: Id): BOOLEAN, NEW, ABSTRACT;
	(** Пост: ключ to живёт на этом узле. Зовётся на каждое письмо: без
		выделений. *)

	PROCEDURE (r: Router) Forward* (IN to: Id; IN m: ActorV.Msg): BOOLEAN, NEW, ABSTRACT;
	(** Письмо чужому ключу: байты m уходят на узел-владелец (пачкой).
		Пост: TRUE — письмо принято к отправке. *)

	PROCEDURE (s: Store) Next* (kind: INTEGER; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN, NEW, EXTENSIBLE;
	(** Обход ключей вида kind (номер в словаре хранилища): начать с pos = 0.
		Пост: TRUE — key — следующий ключ, pos сдвинут; FALSE — ключей больше
		нет. По умолчанию хранилище не обходится (FALSE): ключи такого
		хранилища переезжают, только пока их акторы подняты. *)
	BEGIN
		key := 0; RETURN FALSE
	END Next;

	PROCEDURE (l: Log) Append* (IN b: ARRAY OF BYTE; len: INTEGER; OUT seq: LONGINT): BOOLEAN, NEW, ABSTRACT;
	(** Пред: 0 < len <= LEN(b).
		Пост: TRUE — b[0 .. len-1] записаны следующей записью seq и стойки
		(на носителе или большинстве узлов); FALSE — не записаны или неизвестно. *)

	PROCEDURE (l: Log) Read* (r: LogReader): BOOLEAN, NEW, ABSTRACT;
	(** Пост: r.Batch получил все записи после последнего Trim по порядку,
		пока не вернул FALSE; FALSE — ошибка чтения. *)

	PROCEDURE (l: Log) Trim* (upto: LONGINT): BOOLEAN, NEW, ABSTRACT;
	(** Пост: TRUE — записи с номером <= upto больше не читаются (Read). *)

	PROCEDURE (r: LogReader) Batch* (seq: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN, NEW, ABSTRACT;
	(** Запись seq: байты b[0 .. len-1]. FALSE — читать дальше не нужно. *)

	(* --- память вне кучи ------------------------------------------------------------ *)

	PROCEDURE Map (bytes: S.ADDRESS): S.ADDRESS;
		VAR a: S.ADDRESS;
	BEGIN
		RETURN Os.hook.Map(bytes)
	END Map;

	PROCEDURE Unmap (a, bytes: S.ADDRESS);
		VAR res: INTEGER;
	BEGIN
		Os.hook.Unmap(a, bytes)
	END Unmap;

	PROCEDURE Off (i, unit: INTEGER): S.ADDRESS;
	(* i * unit в разрядности адреса: в INTEGER произведение переполняется у
	   таблиц больше 2 ГБ (трап 203 у 67 млн ключей, найден tools/stress-vants.sh) *)
		VAR a: S.ADDRESS;
	BEGIN
		a := i; RETURN a * unit
	END Off;

	PROCEDURE Pages (n, unit: INTEGER): S.ADDRESS;
		VAR b: S.ADDRESS;
	BEGIN
		b := n; b := b * unit;
		RETURN (b + (page - 1)) DIV page * page
	END Pages;

	PROCEDURE Zero (a: S.ADDRESS; n: INTEGER);
		VAR z: BYTE;
	BEGIN
		z := 0;
		WHILE (n > 0) & (a MOD 4 # 0) DO S.PUT(a, z); INC(a); DEC(n) END;
		WHILE n >= 4 DO S.PUT(a, 0); INC(a, 4); DEC(n, 4) END;
		WHILE n > 0 DO S.PUT(a, z); INC(a); DEC(n) END
	END Zero;

	(* LONGINT по 16 бит. На i386 умножение LONGINT идёт через FPU и при
	   переполнении даёт трап 143, поэтому хеши считаются без переполнения
	   LONGINT: частями по 16 бит (INTEGER-умножение переносится по модулю). *)

	PROCEDURE BI (): INTEGER;
	(* Номер буфера нити: рабочая нить — 1 + номер, остальные — 0. *)
	BEGIN
		RETURN ActorV.WorkerIndex() + 1
	END BI;

	PROCEDURE SetBusy (b: BOOLEAN);
	BEGIN
		saveBusyT[BI()] := b
	END SetBusy;

	PROCEDURE Busy (): BOOLEAN;
	BEGIN
		RETURN saveBusyT[BI()]
	END Busy;

	PROCEDURE CntI (VAR n: INTEGER; d: INTEGER);
	BEGIN
		ActorV.AtomicAdd(n, d)
	END CntI;

	PROCEDURE CntL (VAR n: LONGINT);
	BEGIN
		ActorV.AtomicInc(n)
	END CntL;

	PROCEDURE BufTake (i: INTEGER): INTEGER;
	(* BufLock с готовым номером буфера нити i = BI() (ADR 0107). *)
	BEGIN
		IF i = 0 THEN ext.Lock END;
		IF (bufs[i] = NIL) OR (LEN(bufs[i]) < bufNeed) THEN NEW(bufs[i], bufNeed) END;
		RETURN i
	END BufTake;

	PROCEDURE BufLock (): INTEGER;
	(* Буфер снимка этой нити — в её распоряжение до BufUnlock (внешняя нить делит буфер с такими же — под замком ext).
	   Пост: номер буфера нити (BI) — его передают дальше, а не спрашивают номер нити снова (ADR 0097). *)
	BEGIN
		RETURN BufTake(BI())
	END BufLock;

	PROCEDURE BufUnlock (bi: INTEGER);
	BEGIN
		IF bi = 0 THEN ext.Unlock END
	END BufUnlock;

	PROCEDURE Split (x: LONGINT; VAR l: ARRAY OF INTEGER);
		VAR j: INTEGER;
	BEGIN
		FOR j := 0 TO 2 DO l[j] := SHORT(x MOD 10000H); x := x DIV 10000H END;
		l[3] := SHORT(x MOD 10000H)
	END Split;

	PROCEDURE Join (IN l: ARRAY OF INTEGER): LONGINT;
		VAR top: INTEGER;
	BEGIN
		top := l[3]; IF top >= 8000H THEN DEC(top, 10000H) END;
		RETURN ((LONG(top) * 10000H + l[2]) * 10000H + l[1]) * 10000H + l[0]
	END Join;

	PROCEDURE Hash (key: LONGINT; kind: INTEGER): INTEGER;
	(* Части по 16 бит — из двух слов ключа сдвигами (как Split, но без деления LONGINT: горячий путь таблиц, ADR 0097);
	   младшее слово первым на i386 и amd64. *)
		VAR lo, hi, x: INTEGER;
	BEGIN
		S.GET(S.ADR(key), lo); S.GET(S.ADR(key) + 4, hi);
		x := ((ASH(hi, -16) MOD 10000H * 31 + hi MOD 10000H) * 65599 + ASH(lo, -16) MOD 10000H) * 65599 + lo MOD 10000H + kind;
		x := x * (-1640531535);	(* 9E3779B1H *)
		x := ORD(BITS(x) / BITS(ASH(x, -15)));
		x := x * (-2048144789);	(* 85EBCA6BH *)
		x := ORD(BITS(x) / BITS(ASH(x, -13)));
		RETURN x
	END Hash;

	PROCEDURE Slot (key: LONGINT; kind, cap: INTEGER): INTEGER;
	(* Пост: 0 <= результат < cap (cap — степень двойки). *)
	BEGIN
		RETURN Hash(key, kind) MOD cap
	END Slot;

	(* --- ключ из строки ---------------------------------------------------------------- *)

	PROCEDURE Mix (h: LONGINT; b: INTEGER): LONGINT;
	(* (h XOR b) * (2^40 + 1B3H) по модулю 2^64 — шаг FNV-1a 64. *)
		VAR l, r: ARRAY 4 OF INTEGER; c: LONGINT; j: INTEGER;
	BEGIN
		Split(h, l);
		l[0] := ORD(BITS(l[0]) / BITS(b));
		c := 0;
		FOR j := 0 TO 3 DO
			c := c + LONG(l[j]) * 1B3H;
			IF j >= 2 THEN c := c + LONG(l[j - 2]) * 100H END;	(* 2^40 = 100H в части 2 *)
			r[j] := SHORT(c MOD 10000H); c := c DIV 10000H
		END;
		RETURN Join(r)
	END Mix;

	PROCEDURE KeyOf* (IN s: ARRAY OF CHAR): LONGINT;
	(** Ключ из строки: FNV-1a 64 по знакам (по два байта на знак) до 0X.
		Разные строки могут дать один ключ (вероятность ~ n²/2^65 при n
		строках): строки, которым это недопустимо, держат справочник. *)
		VAR h: LONGINT; i: INTEGER;
	BEGIN
		h := -3750763034362895579; i := 0;
		WHILE (i < LEN(s)) & (s[i] # 0X) DO
			h := Mix(Mix(h, ORD(s[i]) MOD 256), ORD(s[i]) DIV 256); INC(i)
		END;
		RETURN h
	END KeyOf;

	(* --- таблица кусками (расширяемое хеширование) ------------------------------------ *)

	(* Таблица состоит из кусков по segCap мест, вне кучи; каталог — по старшим битам
	   хеша, место в куске — по младшим (линейный проб по кругу внутри куска). Полный
	   кусок делится надвое по следующему биту хеша (расширяемое хеширование): рост —
	   один новый кусок и копия одного куска, а не копия всей таблицы, пик памяти при
	   росте не растёт. Позиция p — номер куска * segCap + место. Одна реализация на
	   три таблицы: ключи вида (ActorVGrain), MemStore, FileStore (ADR 0058, 0059). *)

	PROCEDURE (VAR t: Chunks) Init* (esz, kindOff, usedOff: INTEGER), NEW;
	(** Пред: 8 <= esz <= 32; ключ — первые 8 байт записи; kindOff = -1 или смещение INTEGER-вида;
		usedOff — смещение INTEGER, не равного 0 у занятой записи. Таблица пуста, памяти не держит. *)
	BEGIN
		ASSERT((esz >= 8) & (esz <= maxEsz), 20);
		t.esz := esz; t.kindOff := kindOff; t.usedOff := usedOff;
		t.dir := NIL; t.dbits := 0; t.segs := NIL; t.segCnt := NIL; t.segDep := NIL; t.nseg := 0
	END Init;

	PROCEDURE (VAR t: Chunks) At* (p: INTEGER): S.ADDRESS, NEW;
	(** Адрес записи на позиции p (0 <= p < Limit()). *)
		VAR i: INTEGER;
	BEGIN
		i := p MOD segCap;
		IF (mutSegEdge IN mutations) & (i = segCap - 1) THEN i := 0 END;
		RETURN t.segs[p DIV segCap] + Off(i, t.esz)
	END At;

	PROCEDURE (VAR t: Chunks) Limit* (): INTEGER, NEW;
	(** Позиции 0 .. Limit()-1 — все места таблицы (занятые и свободные); растёт, не убывает. *)
	BEGIN
		RETURN t.nseg * segCap
	END Limit;

	PROCEDURE DirIdx (VAR t: Chunks; h: INTEGER): INTEGER;
	BEGIN
		IF t.dbits = 0 THEN RETURN 0 END;
		RETURN ASH(h, t.dbits - 32) MOD ASH(1, t.dbits)
	END DirIdx;

	PROCEDURE EntryKind (VAR t: Chunks; a: S.ADDRESS): INTEGER;
		VAR kd: INTEGER;
	BEGIN
		kd := 0; IF t.kindOff >= 0 THEN S.GET(a + t.kindOff, kd) END;
		RETURN kd
	END EntryKind;

	PROCEDURE EntryHash (VAR t: Chunks; a: S.ADDRESS): INTEGER;
		VAR key: LONGINT;
	BEGIN
		S.GET(a, key); RETURN Hash(key, EntryKind(t, a))
	END EntryHash;

	PROCEDURE FindH (VAR t: Chunks; kind: INTEGER; key: LONGINT; h: INTEGER; OUT p: INTEGER): BOOLEAN;
	(* Find с готовым хешем h = Hash(key, kind) (kind = 0 у таблицы без вида). Адрес места — шагом от начала куска, без At
	   на каждую пробу (ADR 0097); порча mutSegEdge — через At, как раньше. *)
		VAR a, sa: S.ADDRESS; seg, i, u, esz, uo, ko, ekd: INTEGER; ek: LONGINT;
	BEGIN
		p := 0;
		IF t.nseg = 0 THEN RETURN FALSE END;
		seg := t.dir[DirIdx(t, h)]; i := h MOD segCap;
		IF mutSegEdge IN mutations THEN
			LOOP
				a := t.At(seg * segCap + i);
				S.GET(a + t.usedOff, u);
				IF u = 0 THEN p := seg * segCap + i; RETURN FALSE END;
				S.GET(a, ek);
				IF (ek = key) & (EntryKind(t, a) = kind) THEN p := seg * segCap + i; RETURN TRUE END;
				i := (i + 1) MOD segCap
			END
		END;
		sa := t.segs[seg]; esz := t.esz; uo := t.usedOff; ko := t.kindOff;
		a := sa + Off(i, esz);
		LOOP
			S.GET(a + uo, u);
			IF u = 0 THEN p := seg * segCap + i; RETURN FALSE END;
			S.GET(a, ek);
			IF ek = key THEN
				ekd := 0; IF ko >= 0 THEN S.GET(a + ko, ekd) END;
				IF ekd = kind THEN p := seg * segCap + i; RETURN TRUE END
			END;
			INC(i); INC(a, esz);
			IF i = segCap THEN i := 0; a := sa END
		END
	END FindH;

	PROCEDURE (VAR t: Chunks) Find* (kind: INTEGER; key: LONGINT; OUT p: INTEGER): BOOLEAN, NEW;
	(** Пост: TRUE — p — позиция записи (kind, key); FALSE — p — свободное место, куда она ляжет
		(после Reserve(kind, key); у пустой таблицы p = 0). Без выделений. *)
	BEGIN
		IF t.kindOff < 0 THEN kind := 0 END;
		RETURN FindH(t, kind, key, Hash(key, kind), p)
	END Find;

	PROCEDURE NewSeg (VAR t: Chunks; depth: INTEGER): INTEGER;
	(* Номер нового пустого куска или -1. *)
		VAR a: S.ADDRESS; na: Addrs; nc, nd: Ints; j: INTEGER;
	BEGIN
		a := Map(Pages(segCap, t.esz)); IF a = 0 THEN RETURN -1 END;
		IF t.nseg = LEN(t.segs) THEN
			NEW(na, 2 * t.nseg); NEW(nc, 2 * t.nseg); NEW(nd, 2 * t.nseg);
			FOR j := 0 TO t.nseg - 1 DO na[j] := t.segs[j]; nc[j] := t.segCnt[j]; nd[j] := t.segDep[j] END;
			t.segs := na; t.segCnt := nc; t.segDep := nd
		END;
		j := t.nseg; INC(t.nseg);
		t.segs[j] := a; t.segCnt[j] := 0; t.segDep[j] := depth;
		RETURN j
	END NewSeg;

	PROCEDURE SegPut (VAR t: Chunks; seg: INTEGER; e: S.ADDRESS; h: INTEGER);
	(* Запись e в кусок seg на свободное место с домашним местом h. *)
		VAR i, base, u: INTEGER;
	BEGIN
		base := seg * segCap; i := h MOD segCap;
		LOOP
			S.GET(t.At(base + i) + t.usedOff, u);
			IF u = 0 THEN EXIT END;
			i := (i + 1) MOD segCap
		END;
		S.MOVE(e, t.At(base + i), t.esz); INC(t.segCnt[seg])
	END SegPut;

	PROCEDURE SplitSegX (VAR t: Chunks; s: INTEGER): BOOLEAN;
	(* Делит полный кусок s надвое по следующему биту хеша. *)
		VAR ld, n, j, h, lo, cnt, bit, u: INTEGER; nd: Ints; e, sa: S.ADDRESS; found: BOOLEAN;
	BEGIN
		ld := t.segDep[s];
		IF ld = t.dbits THEN	(* каталог не различает половин: удвоить (копируются только номера) *)
			IF t.dbits = maxDirBits THEN RETURN FALSE END;
			NEW(nd, 2 * LEN(t.dir));
			FOR j := 0 TO LEN(t.dir) - 1 DO nd[2 * j] := t.dir[j]; nd[2 * j + 1] := t.dir[j] END;
			t.dir := nd; INC(t.dbits)
		END;
		IF scratch = 0 THEN scratch := Map(Pages(segCap, maxEsz)); IF scratch = 0 THEN RETURN FALSE END END;
		n := NewSeg(t, ld + 1); IF n < 0 THEN RETURN FALSE END;
		t.segDep[s] := ld + 1;
		sa := t.segs[s];
		S.MOVE(sa, scratch, segCap * t.esz); Zero(sa, segCap * t.esz); t.segCnt[s] := 0;
		bit := 31 - ld; IF mutSplitBit IN mutations THEN DEC(bit) END;
		found := FALSE; lo := 0;
		FOR j := 0 TO segCap - 1 DO
			e := scratch + Off(j, t.esz);
			S.GET(e + t.usedOff, u);
			IF u # 0 THEN
				h := EntryHash(t, e);
				IF ~found THEN	(* первый каталожный номер куска: общий префикс из ld бит *)
					lo := DirIdx(t, h) DIV ASH(1, t.dbits - ld) * ASH(1, t.dbits - ld); found := TRUE
				END;
				IF ASH(h, -bit) MOD 2 = 1 THEN SegPut(t, n, e, h) ELSE SegPut(t, s, e, h) END
			END
		END;
		cnt := ASH(1, t.dbits - ld);	(* места каталога куска s: верхняя половина переходит к новому *)
		FOR j := lo + cnt DIV 2 TO lo + cnt - 1 DO t.dir[j] := n END;
		RETURN TRUE
	END SplitSegX;

	PROCEDURE SplitSeg (VAR t: Chunks; s: INTEGER): BOOLEAN;
	(* scratch один на модуль: куски таблиц разных шардов делятся по одному. *)
		VAR res0: BOOLEAN;
	BEGIN
		ActorV.SpinLock(scl); res0 := SplitSegX(t, s); ActorV.SpinUnlock(scl);
		RETURN res0
	END SplitSeg;

	PROCEDURE ReserveH (VAR t: Chunks; h: INTEGER): BOOLEAN;
	(* Reserve с готовым хешем ключа. *)
		VAR s: INTEGER;
	BEGIN
		IF t.nseg = 0 THEN
			NEW(t.dir, 1); t.dbits := 0;
			NEW(t.segs, 4); NEW(t.segCnt, 4); NEW(t.segDep, 4);
			IF NewSeg(t, 0) < 0 THEN RETURN FALSE END;
			t.dir[0] := 0
		END;
		LOOP
			s := t.dir[DirIdx(t, h)];
			IF t.segCnt[s] < segFill THEN RETURN TRUE END;
			IF ~SplitSeg(t, s) THEN RETURN FALSE END
		END
	END ReserveH;

	PROCEDURE (VAR t: Chunks) Reserve* (kind: INTEGER; key: LONGINT): BOOLEAN, NEW;
	(** Пост: TRUE — в куске ключа (kind, key) есть свободное место для записи (кусок при нужде
		поделён: позиции записей этого куска могли смениться — Find после Reserve). FALSE — нет
		памяти или каталог полон. *)
	BEGIN
		IF t.kindOff < 0 THEN kind := 0 END;
		RETURN ReserveH(t, Hash(key, kind))
	END Reserve;

	PROCEDURE (VAR t: Chunks) Added* (p: INTEGER), NEW;
	(** Запись на свободное место p (из Find после Reserve) заполнена: место занято. *)
	BEGIN
		INC(t.segCnt[p DIV segCap])
	END Added;

	PROCEDURE (VAR t: Chunks) Remove* (p: INTEGER), NEW;
	(** Запись на позиции p убрана; хвост цепочки сдвигается назад, позиции других записей куска
		могут смениться (обход их не должен ждать стабильности). *)
		VAR j, i, h, base, z, u: INTEGER; f: S.ADDRESS;
	BEGIN
		z := 0; DEC(t.segCnt[p DIV segCap]);
		IF mutNoShift IN mutations THEN S.PUT(t.At(p) + t.usedOff, z); RETURN END;
		base := p DIV segCap * segCap; i := p MOD segCap; j := i;
		LOOP
			j := (j + 1) MOD segCap; f := t.At(base + j);
			S.GET(f + t.usedOff, u);
			IF u = 0 THEN EXIT END;
			h := EntryHash(t, f) MOD segCap;
			IF (i <= j) & ((h <= i) OR (h > j)) OR (i > j) & (h <= i) & (h > j) THEN
				S.MOVE(f, t.At(base + i), t.esz); i := j
			END
		END;
		S.PUT(t.At(base + i) + t.usedOff, z)
	END Remove;

	PROCEDURE (VAR t: Chunks) Free* (), NEW;
	(** Куски возвращены системе, таблица пуста. *)
		VAR j: INTEGER;
	BEGIN
		FOR j := 0 TO t.nseg - 1 DO Unmap(t.segs[j], Pages(segCap, t.esz)) END;
		t.dir := NIL; t.dbits := 0; t.segs := NIL; t.segCnt := NIL; t.segDep := NIL; t.nseg := 0
	END Free;

	(* --- хранилище в памяти ------------------------------------------------------------ *)

	PROCEDURE ShOf (h: INTEGER): INTEGER;
	(* Доля записи с хешем h = Hash(ключ, вид): средние биты хеша — младшие берёт место в куске, старшие каталог таблицы доли. *)
	BEGIN
		RETURN ASH(h, -12) MOD memShards
	END ShOf;

	PROCEDURE StAt (VAR sh: MemShard; p: INTEGER): SE;
	BEGIN
		RETURN S.VAL(SE, sh.t.At(p))
	END StAt;

	PROCEDURE StSpace (VAR sh: MemShard; n: INTEGER): S.ADDRESS;
	(* Пост: место под n байт (n кратно 8) или 0. Запись больше четверти
	   участка — своё отображение (Unmap при замене и удалении). *)
		VAR a: S.ADDRESS; na: Addrs; j: INTEGER;
	BEGIN
		IF n > arenaBytes DIV 4 THEN RETURN Map(Pages(n, 1)) END;
		IF (sh.arena = 0) OR (sh.used + n > arenaBytes) THEN
			a := Map(arenaBytes); IF a = 0 THEN RETURN 0 END;
			IF sh.nAr = LEN(sh.arenas) THEN
				NEW(na, 2 * sh.nAr); FOR j := 0 TO sh.nAr - 1 DO na[j] := sh.arenas[j] END; sh.arenas := na
			END;
			sh.arenas[sh.nAr] := a; INC(sh.nAr);
			sh.arena := a; sh.used := 0
		END;
		a := sh.arena + sh.used; INC(sh.used, n);
		RETURN a
	END StSpace;

	PROCEDURE StDrop (VAR sh: MemShard; e: SE): INTEGER;
	(* место записи e брошено: своё отображение — системе, участок — в garbage доли. Пост: сколько байт добавилось в garbage. *)
		VAR c: INTEGER; a: S.ADDRESS;
	BEGIN
		c := e.cap; a := e.adr;
		IF c > arenaBytes DIV 4 THEN Unmap(a, Pages(c, 1)); RETURN 0 END;
		INC(sh.garbage, c);
		RETURN c
	END StDrop;

	PROCEDURE Bump (st: MemStore; dc: INTEGER; db, dg: LONGINT);
	(* Счётчики хранилища: общие на доли — под коротким замком cl. *)
	BEGIN
		ActorV.SpinLock(st.cl); INC(st.count, dc); INC(st.bytes, db); INC(st.garbage, dg); ActorV.SpinUnlock(st.cl)
	END Bump;

	PROCEDURE (st: MemStore) Concurrent* (): BOOLEAN;
	BEGIN
		RETURN TRUE
	END Concurrent;

	PROCEDURE CompactShard (VAR sh: MemShard): BOOLEAN;
	(* Записи доли из участков переносятся в новые участки подряд, старые возвращаются системе; garbage доли = 0. Под замком
	   доли. FALSE — нет памяти (ничего не изменилось). *)
		VAR na: Addrs; need, used, p, c, j: INTEGER; e: SE;
	BEGIN
		need := 0; used := arenaBytes;	(* сколько участков нужно при той же укладке *)
		FOR p := 0 TO sh.t.Limit() - 1 DO
			e := StAt(sh, p); c := e.cap;
			IF (e.type # 0) & (c <= arenaBytes DIV 4) THEN
				IF used + c > arenaBytes THEN INC(need); used := 0 END;
				INC(used, c)
			END
		END;
		NEW(na, MAX(need, 4));
		FOR j := 0 TO need - 1 DO
			na[j] := Map(arenaBytes);
			IF na[j] = 0 THEN
				FOR c := 0 TO j - 1 DO Unmap(na[c], arenaBytes) END;
				RETURN FALSE
			END
		END;
		j := -1; used := arenaBytes;
		FOR p := 0 TO sh.t.Limit() - 1 DO
			e := StAt(sh, p); c := e.cap;
			IF (e.type # 0) & (c <= arenaBytes DIV 4) THEN
				IF used + c > arenaBytes THEN INC(j); used := 0 END;
				IF e.len > 0 THEN S.MOVE(e.adr, na[j] + used, e.len) END;
				IF ~(mutCompactStale IN mutations) THEN e.adr := na[j] + used END;
				INC(used, c)
			END
		END;
		FOR p := 0 TO sh.nAr - 1 DO Unmap(sh.arenas[p], arenaBytes) END;
		sh.arenas := na; sh.nAr := need;
		IF need > 0 THEN sh.arena := na[need - 1]; sh.used := used ELSE sh.arena := 0; sh.used := 0 END;
		RETURN TRUE
	END CompactShard;

	PROCEDURE (st: MemStore) Compact* (): BOOLEAN;
	(** Записи из участков переносятся в новые участки подряд, старые
		участки возвращаются системе; garbage = 0. Доли — по одной, каждая под своим замком.
		Пост: FALSE — нет памяти (доля, на которой не хватило, не изменилась). *)
		VAR i: INTEGER; g: LONGINT; res: BOOLEAN;
	BEGIN
		res := TRUE;
		FOR i := 0 TO memShards - 1 DO
			ActorV.SpinLock(st.sh[i].lk);
			IF st.sh[i].garbage > 0 THEN
				IF CompactShard(st.sh[i]) THEN g := st.sh[i].garbage; st.sh[i].garbage := 0; Bump(st, 0, 0, -g)
				ELSE res := FALSE
				END
			END;
			ActorV.SpinUnlock(st.sh[i].lk)
		END;
		RETURN res
	END Compact;

	PROCEDURE (st: MemStore) TypeNo* (IN name: ARRAY OF CHAR): INTEGER;
		VAR i: INTEGER; nn: POINTER TO ARRAY OF POINTER TO ARRAY OF CHAR;
	BEGIN
		FOR i := 0 TO st.nNames - 1 DO IF st.names[i]^ = name$ THEN RETURN i + 1 END END;
		IF st.nNames = LEN(st.names) THEN
			NEW(nn, 2 * st.nNames); FOR i := 0 TO st.nNames - 1 DO nn[i] := st.names[i] END; st.names := nn
		END;
		NEW(st.names[st.nNames], LEN(name$) + 1); st.names[st.nNames]^ := name$; INC(st.nNames);
		RETURN st.nNames
	END TypeNo;

	PROCEDURE ShPut (st: MemStore; VAR sh: MemShard; kind: INTEGER; key: LONGINT; h: INTEGER; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
	(* Под замком доли; h = Hash(key, kind). *)
		VAR p, cap, dc: INTEGER; e: SE; a: S.ADDRESS; dg, db: LONGINT;
	BEGIN
		IF ~ReserveH(sh.t, h) THEN RETURN FALSE END;
		dc := 0; dg := 0;
		IF FindH(sh.t, kind, key, h, p) THEN
			e := StAt(sh, p);
			IF len <= e.cap THEN
				IF len > 0 THEN S.MOVE(S.ADR(b[0]), e.adr, len) END;
				db := len - e.len; e.len := len; Bump(st, 0, db, 0); RETURN TRUE
			END;
			dg := StDrop(sh, e)
		END;
		cap := (len + 7) DIV 8 * 8; IF cap = 0 THEN cap := 8 END;
		a := StSpace(sh, cap);
		IF a = 0 THEN IF dg # 0 THEN Bump(st, 0, 0, dg) END; RETURN FALSE END;
		IF len > 0 THEN S.MOVE(S.ADR(b[0]), a, len) END;
		e := StAt(sh, p);
		IF e.type = 0 THEN dc := 1; e.len := 0; sh.t.Added(p) END;
		db := len - e.len;
		e.type := kind; e.key := key; e.len := len; e.cap := cap; e.adr := a;
		Bump(st, dc, db, dg);
		RETURN TRUE
	END ShPut;

	PROCEDURE (st: MemStore) Put* (kind: INTEGER; key: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR i, h: INTEGER; res: BOOLEAN;
	BEGIN
		ASSERT(kind > 0, 20); ASSERT((len >= 0) & (len <= LEN(b)), 21);
		h := Hash(key, kind); i := ShOf(h);
		ActorV.SpinLock(st.sh[i].lk); res := ShPut(st, st.sh[i], kind, key, h, b, len); ActorV.SpinUnlock(st.sh[i].lk);
		RETURN res
	END Put;

	PROCEDURE (st: MemStore) Get* (kind: INTEGER; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len: INTEGER): BOOLEAN;
		VAR p, n, i, h: INTEGER; e: SE; res: BOOLEAN;
	BEGIN
		len := 0; res := FALSE;
		h := Hash(key, kind); i := ShOf(h);
		ActorV.SpinLock(st.sh[i].lk);
		IF FindH(st.sh[i].t, kind, key, h, p) THEN
			e := StAt(st.sh[i], p); len := e.len;
			n := MIN(len, LEN(b));
			IF n > 0 THEN S.MOVE(e.adr, S.ADR(b[0]), n) END;
			res := TRUE
		END;
		ActorV.SpinUnlock(st.sh[i].lk);
		RETURN res
	END Get;

	PROCEDURE (st: MemStore) Next* (kind: INTEGER; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(* Позиция — q * memShards + доля: обход идёт по местам всех долей вперемешку, пока не кончилась самая длинная. *)
		VAR e: SE; i, q, lim, j: INTEGER; res: BOOLEAN;
	BEGIN
		key := 0;
		LOOP
			lim := 0;
			FOR j := 0 TO memShards - 1 DO lim := MAX(lim, st.sh[j].t.Limit()) END;
			q := pos DIV memShards;
			IF q >= lim THEN RETURN FALSE END;
			i := pos MOD memShards; INC(pos);
			res := FALSE;
			ActorV.SpinLock(st.sh[i].lk);
			IF q < st.sh[i].t.Limit() THEN
				e := StAt(st.sh[i], q);
				IF e.type = kind THEN key := e.key; res := TRUE END
			END;
			ActorV.SpinUnlock(st.sh[i].lk);
			IF res THEN RETURN TRUE END
		END
	END Next;

	PROCEDURE (st: MemStore) Delete* (kind: INTEGER; key: LONGINT);
		VAR p, i, h: INTEGER; e: SE; dg: LONGINT;
	BEGIN
		h := Hash(key, kind); i := ShOf(h);
		ActorV.SpinLock(st.sh[i].lk);
		IF FindH(st.sh[i].t, kind, key, h, p) THEN
			e := StAt(st.sh[i], p); dg := StDrop(st.sh[i], e);
			Bump(st, -1, -e.len, dg);
			st.sh[i].t.Remove(p)
		END;
		ActorV.SpinUnlock(st.sh[i].lk)
	END Delete;

	PROCEDURE NewMemStore* (): MemStore;
	(** Хранилище снимков в памяти процесса (вне кучи): живёт, пока жив
		процесс. Запись растёт — новое место, старое брошено (garbage). Многонитевое (Concurrent): доли по хешу записи, у
		каждой свой замок. *)
		VAR st: MemStore; sr: StRec; i: INTEGER;
	BEGIN
		NEW(st); NEW(st.names, 8);
		FOR i := 0 TO memShards - 1 DO
			NEW(st.sh[i].arenas, 4);
			st.sh[i].t.Init(SIZE(StRec), SHORT(S.ADR(sr.type) - S.ADR(sr)), SHORT(S.ADR(sr.type) - S.ADR(sr)));
			IF ~st.sh[i].t.Reserve(1, 0) THEN END	(* таблица доли создаётся сразу: первая запись в долю потом не выделяла бы кучу (шаг без выделений) *)
		END;
		RETURN st
	END NewMemStore;

	(* --- таблица «ключ -> ячейка» вида --------------------------------------------- *)

	(* Таблица ключей вида — Chunks (см. выше): запись TabRec, вида нет, занятость — gen. *)

	PROCEDURE ShardOf (key: LONGINT): INTEGER;
	(* Шард ключа — старшие биты произведения слов ключа на нечётные константы (умножение INTEGER по модулю 2^32), без
	   деления LONGINT: шард считается на каждый Tell, подъём и выгрузку по нескольку раз (ADR 0107). Раскладка по шардам
	   живёт только в памяти процесса. *)
		VAR lo, hi, x: INTEGER;
	BEGIN
		S.GET(S.ADR(key), lo); S.GET(S.ADR(key) + 4, hi);
		x := lo * (-1640531535) + hi * (-2048144789);	(* 9E3779B1H, 85EBCA6BH *)
		x := ORD(BITS(x) / BITS(ASH(x, -16)));
		x := x * (-1640531535);
		RETURN ASH(x, -26) MOD nShards
	END ShardOf;

	PROCEDURE TAt (k: Kind; p: INTEGER): TE;
	BEGIN
		RETURN S.VAL(TE, k.tab[p DIV shardSpan].At(p MOD shardSpan))
	END TAt;

	PROCEDURE ^ RefOf (k: Kind; i, gen: INTEGER; OUT r: ActorV.Ref);

	PROCEDURE EntryRef (k: Kind; p: INTEGER; OUT r: ActorV.Ref);
		VAR e: TE;
	BEGIN
		e := TAt(k, p); RefOf(k, e.i, e.gen, r)
	END EntryRef;

	PROCEDURE TableVersion* (IN id: Id): INTEGER;
	(** Версия таблицы ключей того шарда, в котором лежит ключ id (ADR 0124): растёт на чётное число за запись в таблицу
		шарда (подъём, выгрузка, деление куска), нечётная — запись идёт. Читатель Tell без замка сверяет версию до поиска и
		после. Для тестов и диагностики. *)
		VAR v: INTEGER;
	BEGIN
		S.GET(S.ADR(tver[ShardOf(id.key) * 16]), v); RETURN v
	END TableVersion;

	PROCEDURE TFindH (k: Kind; key: LONGINT; h: INTEGER; OUT p: INTEGER): BOOLEAN;
	(* h = Hash(key, 0): считается один раз на операцию (ADR 0097). *)
		VAR sh, q: INTEGER; found: BOOLEAN;
	BEGIN
		sh := ShardOf(key); q := 0;
		found := FindH(k.tab[sh], 0, key, h, q);
		p := sh * shardSpan + q;	(* не нашли — место для вставки *)
		RETURN found
	END TFindH;

	PROCEDURE TFind (k: Kind; key: LONGINT; OUT p: INTEGER): BOOLEAN;
	BEGIN
		RETURN TFindH(k, key, Hash(key, 0), p)
	END TFind;

	PROCEDURE TBegin (sh: INTEGER);
	(* Запись в таблицу шарда sh под tlock: версия нечётная до конца записи. Порядок записей x86 (TSO) держит запись версии
	   раньше записей в таблицу, второй TEnd — после них; на других процессорах нужны барьеры. *)
		VAR v: INTEGER;
	BEGIN
		IF ~(mutNoSeq IN mutations) THEN S.GET(S.ADR(tver[sh * 16]), v); S.PUT(S.ADR(tver[sh * 16]), v + 1) END
	END TBegin;

	PROCEDURE TEnd (sh: INTEGER);
		VAR v: INTEGER;
	BEGIN
		IF ~(mutNoSeq IN mutations) THEN S.GET(S.ADR(tver[sh * 16]), v); S.PUT(S.ADR(tver[sh * 16]), v + 1) END
	END TEnd;

	PROCEDURE FindSeq (VAR t: Chunks; key: LONGINT; h: INTEGER; OUT i, gen: INTEGER; OUT found: BOOLEAN): BOOLEAN;
	(* Поиск без замка: читает таблицу, которую может менять писатель (TBegin..TEnd). Все указатели и границы берутся из
	   снимков полей и проверяются: смесь старого каталога с новым числом бит даёт FALSE (читатель повторяет), а не трап.
	   Куски не отдаются системе, пока вид жив, так что чтение по адресу куска безопасно. TRUE — поиск дошёл до конца;
	   годность результата решает сверка версии. *)
		VAR dir: Ints; segs: Addrs; sa, a: S.ADDRESS; db, nseg, idx, seg, p, n, u, esz, uo: INTEGER; ek: LONGINT; e: TE;
	BEGIN
		found := FALSE; i := 0; gen := 0;
		dir := t.dir; segs := t.segs; db := t.dbits; nseg := t.nseg;
		IF nseg = 0 THEN RETURN TRUE END;
		IF (dir = NIL) OR (segs = NIL) OR (db < 0) OR (db > maxDirBits) THEN RETURN FALSE END;
		IF db = 0 THEN idx := 0 ELSE idx := ASH(h, db - 32) MOD ASH(1, db) END;
		IF idx >= LEN(dir) THEN RETURN FALSE END;
		seg := dir[idx];
		IF (seg < 0) OR (seg >= LEN(segs)) THEN RETURN FALSE END;
		sa := segs[seg]; IF sa = 0 THEN RETURN FALSE END;
		esz := t.esz; uo := t.usedOff; p := h MOD segCap; a := sa + Off(p, esz); n := 0;
		LOOP
			S.GET(a + uo, u);
			IF u = 0 THEN RETURN TRUE END;
			S.GET(a, ek);
			IF ek = key THEN e := S.VAL(TE, a); i := e.i; gen := e.gen; found := TRUE; RETURN TRUE END;
			INC(n); IF n >= segCap THEN RETURN FALSE END;	(* кольцо без свободного места — только у порванного чтения *)
			INC(p); INC(a, esz);
			IF p = segCap THEN p := 0; a := sa END
		END
	END FindSeq;

	PROCEDURE TLookup (k: Kind; key: LONGINT; h: INTEGER; OUT r: ActorV.Ref): BOOLEAN;
	(* Без замка: Tell зерну, которое уже поднято; h = Hash(key, 0). Пост: TRUE — запись есть и актор жив. Читатель берёт
	   версию шарда, ищет и сверяет версию: совпала и чётная — писателя не было (ADR 0124). Десять неудач подряд (писатели
	   идут без перерыва) — старый путь под spin-замком шарда. *)
		VAR sh, q, v1, v2, tries, i, gen: INTEGER; e: TE; found, got: BOOLEAN;
	BEGIN
		sh := ShardOf(key); tries := 0;
		IF ~(mutSegEdge IN mutations) THEN
			LOOP
				S.GET(S.ADR(tver[sh * 16]), v1);
				IF ~ODD(v1) & FindSeq(k.tab[sh], key, h, i, gen, found) THEN
					S.GET(S.ADR(tver[sh * 16]), v2);
					IF v1 = v2 THEN
						IF found THEN RefOf(k, i, gen, r) END;
						RETURN found & ActorV.Alive(r)
					END
				END;
				INC(tries); IF tries >= 10 THEN EXIT END
			END
		END;
		ActorV.SpinLock(tlock[sh * 16]);
		found := FindH(k.tab[sh], 0, key, h, q);
		IF found THEN e := S.VAL(TE, k.tab[sh].At(q)); RefOf(k, e.i, e.gen, r) END;
		ActorV.SpinUnlock(tlock[sh * 16]);
		RETURN found & ActorV.Alive(r)
	END TLookup;

	PROCEDURE TReserve (k: Kind; key: LONGINT; h: INTEGER): BOOLEAN;
	(* h = Hash(key, 0). Пост: TRUE — в куске ключа есть свободное место для записи. Деление куска меняет каталог и куски. *)
		VAR sh: INTEGER; res0: BOOLEAN;
	BEGIN
		sh := ShardOf(key);
		ActorV.SpinLock(tlock[sh * 16]); TBegin(sh); res0 := ReserveH(k.tab[sh], h); TEnd(sh); ActorV.SpinUnlock(tlock[sh * 16]);
		RETURN res0
	END TReserve;

	PROCEDURE TPublishH (k: Kind; key: LONGINT; h, i, gen: INTEGER);
	(* Запись ключа получает ячейку (после TReserve): поиск места и запись — под одним спин-замком шарда, читатель видит
	   запись целиком (ADR 0107; без замка — по версии шарда, ADR 0124). *)
		VAR e: TE; sh, q: INTEGER; found: BOOLEAN;
	BEGIN
		sh := ShardOf(key);
		ActorV.SpinLock(tlock[sh * 16]); TBegin(sh);
		found := FindH(k.tab[sh], 0, key, h, q);
		e := S.VAL(TE, k.tab[sh].At(q)); e.key := key; e.i := i; e.gen := gen;
		IF ~found THEN k.tab[sh].Added(q) END;
		TEnd(sh); ActorV.SpinUnlock(tlock[sh * 16])
	END TPublishH;

	PROCEDURE TRemove (k: Kind; p: INTEGER);
		VAR sh: INTEGER;
	BEGIN
		CntI(k.active, -1); sh := p DIV shardSpan;
		ActorV.SpinLock(tlock[sh * 16]); TBegin(sh); k.tab[sh].Remove(p MOD shardSpan); TEnd(sh); ActorV.SpinUnlock(tlock[sh * 16])
	END TRemove;

	PROCEDURE TWalk (k: Kind; VAR p: INTEGER): BOOLEAN;
	(* Обход всех позиций (начать с p = 0, после каждой записи INC(p)). Пост: TRUE — p указывает на место, FALSE — конец. *)
		VAR sh, q: INTEGER;
	BEGIN
		sh := p DIV shardSpan; q := p MOD shardSpan;
		WHILE (sh < nShards) & (q >= k.tab[sh].Limit()) DO INC(sh); q := 0 END;
		p := sh * shardSpan + q;
		RETURN sh < nShards
	END TWalk;

	(* --- замки: gl -> sl[шард] -> ext -> stl/scrl; короткие спин-замки — листья (ADR 0079) ------------------- *)

	PROCEDURE ^ Journaled (k: Kind): BOOLEAN;

	PROCEDURE KeyEnter (k: Kind; key: LONGINT): BOOLEAN;
	(* Операция над ключом: шард его таблицы; журнальный вид (или вид неизвестен) — ещё и общий замок. Пост: g для KeyLeave. *)
		VAR g: BOOLEAN;
	BEGIN
		g := (k = NIL) OR Journaled(k);
		IF g THEN gl.Lock END;
		sl[ShardOf(key)].Lock;
		RETURN g
	END KeyEnter;

	PROCEDURE KeyLeave (g: BOOLEAN; key: LONGINT);
	BEGIN
		sl[ShardOf(key)].Unlock;
		IF g THEN gl.Unlock END
	END KeyLeave;

	PROCEDURE LockAll;
	(* Обходы и проходы по всем ключам: общий замок и все шарды по порядку. *)
		VAR sh: INTEGER;
	BEGIN
		gl.Lock; FOR sh := 0 TO nShards - 1 DO sl[sh].Lock END
	END LockAll;

	PROCEDURE UnlockAll;
		VAR sh: INTEGER;
	BEGIN
		FOR sh := nShards - 1 TO 0 BY -1 DO sl[sh].Unlock END; gl.Unlock
	END UnlockAll;

	PROCEDURE DropLocks;
	(* Трап на рабочей нити (ActorV.OnTrap): замки, которые она держала, снимаются. *)
		VAR sh: INTEGER;
	BEGIN
		FOR sh := 0 TO nShards - 1 DO sl[sh].Drop END;
		gl.Drop; ext.Drop; stl.Drop; scrl.Drop
	END DropLocks;

	PROCEDURE StLock (k: Kind);
	(* Вызов хранилища вида: многонитевое (MemStore) — без замка; прочие — под листовым замком stl. *)
	BEGIN
		IF ~k.conc THEN stl.Lock END
	END StLock;

	PROCEDURE StUnlock (k: Kind);
	BEGIN
		IF ~k.conc THEN stl.Unlock END
	END StUnlock;

	PROCEDURE StoreLock*;
	(** Замок хранилищ видов: надстройки (ActorVRemind), которые зовут Store тех же видов, берут его на каждый вызов. Лист: под ним
		никого больше не зовут. *)
	BEGIN
		stl.Lock
	END StoreLock;

	PROCEDURE StoreUnlock*;
	BEGIN
		stl.Unlock
	END StoreUnlock;

	PROCEDURE DrainLoose (): INTEGER;
	(* ActorV.Drain, пока нить ждёт тишины, замки надстройки отданы: письма вида ждут их на нитях. *)
		VAR sh, dg, n: INTEGER; ds: ARRAY nShards OF INTEGER;
	BEGIN
		FOR sh := nShards - 1 TO 0 BY -1 DO ds[sh] := sl[sh].Suspend() END;
		dg := gl.Suspend();
		n := ActorV.Drain();
		gl.Resume(dg);
		FOR sh := 0 TO nShards - 1 DO sl[sh].Resume(ds[sh]) END;
		RETURN n
	END DrainLoose;

	(* --- ячейки: ключ, поколение, временная часть ------------------------------------- *)

	PROCEDURE SideOf (k: Kind; i: INTEGER): Side;
	BEGIN
		RETURN S.VAL(Side, k.side[i DIV chunkCells] + (i MOD chunkCells) * k.stride)
	END SideOf;

	PROCEDURE EnsureSide (k: Kind; i: INTEGER): BOOLEAN;
		VAR a: S.ADDRESS; na: Addrs; j: INTEGER;
	BEGIN
		IF i DIV chunkCells < k.nside THEN RETURN TRUE END;
		ActorV.SpinLock(sidel);
		WHILE i DIV chunkCells >= k.nside DO
			a := Map(Pages(chunkCells, k.stride)); IF a = 0 THEN ActorV.SpinUnlock(sidel); RETURN FALSE END;
			IF k.nside = LEN(k.side) THEN
				NEW(na, 2 * k.nside); FOR j := 0 TO k.nside - 1 DO na[j] := k.side[j] END; k.side := na
			END;
			k.side[k.nside] := a;
			IF k.pk # NIL THEN
				IF LEN(k.pk) < LEN(k.side) THEN
					NEW(na, LEN(k.side)); FOR j := 0 TO k.nside - 1 DO na[j] := k.pk[j] END; k.pk := na
				END;
				k.pk[k.nside] := Map(Pages(chunkCells, pkBytes))	(* 0 — нет памяти: ячейки куска без профиля *)
			END;
			INC(k.nside)
		END;
		ActorV.SpinUnlock(sidel);
		RETURN TRUE
	END EnsureSide;

	PROCEDURE RefOf (k: Kind; i, gen: INTEGER; OUT r: ActorV.Ref);
		VAR h: ActorV.Ref;
	BEGIN
		ActorV.Clear(h); r := h;
		S.PUT(S.ADR(r) + 4, k.vk.id); S.PUT(S.ADR(r) + 8, i); S.PUT(S.ADR(r) + 12, gen)	(* Ref: node, kind, i, gen *)
	END RefOf;

	(* --- снимок ---------------------------------------------------------------------- *)

	PROCEDURE HeadPut (bi, typeNo, version, len: INTEGER; seq: LONGINT);
		VAR a: S.ADDRESS;
	BEGIN
		a := S.ADR(bufs[bi][0]);
		S.PUT(a, typeNo); S.PUT(a + 4, version); S.PUT(a + 8, len); S.PUT(a + 12, 0); S.PUT(a + 16, seq)
	END HeadPut;

	PROCEDURE Journaled (k: Kind): BOOLEAN;
	BEGIN
		RETURN (log # NIL) & ~k.noJournal & ((k.store # NIL) OR (mutJournalAll IN mutations))
	END Journaled;

	(* --- пачка журнала --------------------------------------------------------------- *)

	PROCEDURE FlushLog (): BOOLEAN;
	(* Пачка — одной записью журнала. Пост: TRUE — пачка стойкая (или пуста). *)
		VAR seq: LONGINT;
	BEGIN
		IF bn <= bHead THEN RETURN TRUE END;
		IF log = NIL THEN bn := bHead; bcount := 0; RETURN TRUE END;
		S.PUT(S.ADR(bb[0]), batchMagic); S.PUT(S.ADR(bb[4]), bcount);
		IF ~log.Append(bb^, bn, seq) THEN INC(logFailures); lastRes := logFailed; RETURN FALSE END;
		lastSeq := seq; INC(batches); INC(logBytes, bn);
		bn := bHead; bcount := 0;
		IF ~(mutKeepBatchDict IN mutations) THEN INC(bno); nbk := 0; nbt := 0; lastT := 0 END;
		RETURN TRUE
	END FlushLog;

	PROCEDURE Room (need: INTEGER);
	(* Пост: в bb место под need байт; пачка сверх предела — сброшена (при
	   отказе журнала пачка растёт дальше и уйдёт следующим Flush). *)
		VAR nb: POINTER TO ARRAY OF BYTE; okw: BOOLEAN;
	BEGIN
		IF (bn > bHead) & (bn + need > batchLimit) THEN okw := FlushLog() END;
		IF bn + need > LEN(bb) THEN
			NEW(nb, 2 * (bn + need)); S.MOVE(S.ADR(bb[0]), S.ADR(nb[0]), bn); bb := nb
		END
	END Room;

	PROCEDURE PutRec (key: LONGINT; kt, len: INTEGER; src: S.ADDRESS);
		VAR a: S.ADDRESS;
	BEGIN
		a := S.ADR(bb[bn]);
		S.PUT(a, key); S.PUT(a + 8, kt); S.PUT(a + 12, len);
		IF len > 0 THEN S.MOVE(src, a + recHead, len) END;
		INC(bn, recHead + (len + 3) DIV 4 * 4)
	END PutRec;

	PROCEDURE PutName (no, op: INTEGER; IN s: ARRAY OF CHAR);
	BEGIN
		PutRec(no, op, 2 * LEN(s$), S.ADR(s[0]))
	END PutName;

	PROCEDURE TypeName (t: Kernel.Type; OUT full: ARRAY OF CHAR);
		VAR mn, tn: Kernel.Name; i, j: INTEGER;
	BEGIN
		Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
		j := 0; i := 0; WHILE mn[i] # 0X DO full[j] := mn[i]; INC(i); INC(j) END;
		full[j] := "."; INC(j); i := 0; WHILE tn[i] # 0X DO full[j] := tn[i]; INC(i); INC(j) END; full[j] := 0X
	END TypeName;

	PROCEDURE TypeIdx (t: Kernel.Type): INTEGER;
		VAR a: S.ADDRESS; i: INTEGER; full: ARRAY 2 * Kernel.nameLen OF CHAR;
	BEGIN
		a := S.VAL(S.ADDRESS, t);
		IF a = lastT THEN RETURN lastTi END;
		i := 0; WHILE (i < nbt) & (btypes[i] # a) DO INC(i) END;
		IF i = nbt THEN
			TypeName(t, full); btypes[nbt] := a; INC(nbt); PutName(nbt, opType, full)
		END;
		lastT := a; lastTi := i + 1;
		RETURN lastTi
	END TypeIdx;

	PROCEDURE Journal (k: Kind; key: LONGINT; IN m: ActorV.Msg);
	(* Письмо m актора key в пачку: без выделений, кроме роста bb. *)
		VAR len, ki, ti: INTEGER; t: Kernel.Type;
	BEGIN
		t := Kernel.TypeOf(m); len := ActorV.Length(m);
		IF (nbt = maxBt) & ~FlushLog() THEN	(* словарь полон, журнал отказал *)
			ti := 0; WHILE (ti < nbt) & (btypes[ti] # S.VAL(S.ADDRESS, t)) DO INC(ti) END;
			IF ti = nbt THEN INC(lost); RETURN END
		END;
		Room(recHead + len + 2 * (recHead + 4 * Kernel.nameLen));
		IF k.bstamp # bno THEN INC(nbk); k.bstamp := bno; k.bidx := nbk; PutName(nbk, opKind, k.name^) END;
		ki := k.bidx; ti := TypeIdx(t);
		PutRec(key, ki * 65536 + ti, len, S.ADR(m));
		INC(bcount); INC(records); INC(k.journaled)
	END Journal;

	PROCEDURE AddDue (k: Kind; i: INTEGER; sd: Side; flag: INTEGER);
	(* Ячейка — в список дел Flush с флагом flag. *)
		VAR a: S.ADDRESS; d: DE; gen, nc: INTEGER;
	BEGIN
		sd.flags := ORD(BITS(sd.flags) + {flag});
		IF fDue IN BITS(sd.flags) THEN RETURN END;
		IF nDue = dueCap THEN
			IF dueCap = 0 THEN nc := 1024 ELSE nc := 2 * dueCap END;
			a := Map(Pages(nc, dueBytes)); IF a = 0 THEN RETURN END;	(* без памяти — снимок при выгрузке *)
			IF due # 0 THEN S.MOVE(due, a, nDue * dueBytes); Unmap(due, Pages(dueCap, dueBytes)) END;
			due := a; dueCap := nc
		END;
		gen := sd.gen;
		d := S.VAL(DE, due + nDue * dueBytes); d.kid := k.id; d.i := i; d.gen := gen; d.pad := 0;
		INC(nDue); sd.flags := ORD(BITS(sd.flags) + {fDue})
	END AddDue;

	(* --- снимок ---------------------------------------------------------------------- *)

	PROCEDURE (VAR v: Saver) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
		VAR k: Kind; seq: LONGINT;
	BEGIN
		k := v.k;
		IF Journaled(k) THEN seq := lastSeq ELSE seq := 0 END;
		HeadPut(v.bi, k.typeNo, k.version, k.size, seq);
		IF mutSaveTemp IN mutations THEN
			S.MOVE(S.VAL(S.ADDRESS, SideOf(k, self.i)) + sideBytes, S.ADR(bufs[v.bi][snapHead]), MIN(k.size, k.tsize))
		ELSIF k.size > 0 THEN S.MOVE(S.ADR(s), S.ADR(bufs[v.bi][snapHead]), k.size)
		END
	END Do;

	PROCEDURE CurCell (OUT k: Kind; OUT i: INTEGER): BOOLEAN;
	(* Идёт обработчик вида зёрен: его вид и ячейка (в режиме нитей — на этой нити). *)
		VAR r: ActorV.Ref;
	BEGIN
		ActorV.SelfRef(r); k := NIL; i := r.i;
		IF (r.node = 0) & (r.kind > 0) & (r.kind < LEN(byV)) THEN k := byV[r.kind] END;
		RETURN k # NIL
	END CurCell;

	PROCEDURE InSelf (k: Kind; i: INTEGER): BOOLEAN;
	(* Идёт обработчик ячейки (k, i). *)
		VAR ck: Kind; ci: INTEGER;
	BEGIN
		RETURN CurCell(ck, ci) & (ck = k) & (ci = i)
	END InSelf;

	PROCEDURE Release (IN r: ActorV.Ref; claimed, stop: BOOLEAN): BOOLEAN;
	(* Отпускает ячейку (Claim) и, если stop, останавливает актор без потери писем. FALSE — в ящике письма: не остановлен. *)
	BEGIN
		IF claimed THEN RETURN ActorV.Unclaim(r, stop) END;
		IF stop THEN RETURN ActorV.StopQuiet(r) END;
		RETURN TRUE
	END Release;

	PROCEDURE Retire (k: Kind; IN r: ActorV.Ref; claimed: BOOLEAN; p: INTEGER): BOOLEAN;
	(* Выгрузка после снимка: остановка без потери писем и забывание записи таблицы (позиция p) и боковой записи — пока
		ячейка занята: освободившись, её занимает чужой подъём другого шарда, и боковая запись уже не наша (ADR 0079).
		Пост: TRUE — актор останавливается, запись забыта; FALSE — в ящике письма: не остановлен. *)
		VAR sd: Side; ok, okq: BOOLEAN;
	BEGIN
		ok := ActorV.StopQuiet(r);
		IF ok THEN
			sd := SideOf(k, r.i);
			IF ~(mutKeepStale IN mutations) THEN TRemove(k, p) END;
			sd.gen := 0;
			CntL(k.passivations)
		END;
		IF claimed THEN okq := ActorV.Unclaim(r, FALSE) END;
		RETURN ok
	END Retire;

	PROCEDURE SaveX (bi: INTEGER; k: Kind; key: LONGINT; IN r: ActorV.Ref; own, stop: BOOLEAN; p: INTEGER): BOOLEAN;
	(* Журнальный вид: сначала пачка (данные), потом снимок (состояние) с
	   номером последней стойкой записи. Актор не должен разбирать письмо на другой нити: ячейка занята (ActorV.Claim)
	   до конца записи; own — это его собственный обработчик (занимать нечего). stop — после записи актор выгружается
	   (Retire: Stop и забывание записи таблицы p, до отпускания ячейки). FALSE при занятом акторе: saveBusyT. *)
		VAR sv: Saver; sd: Side; c: INTEGER; claimed, okw: BOOLEAN;
	BEGIN
		saveBusyT[bi] := FALSE; claimed := FALSE;
		IF ~own THEN
			c := ActorV.Claim(r);
			IF c = 1 THEN saveBusyT[bi] := TRUE; RETURN FALSE ELSIF c # 0 THEN RETURN FALSE END;
			claimed := TRUE
		END;
		IF (k.store = NIL) OR (mutNoSave IN mutations) THEN
			IF stop THEN okw := Retire(k, r, claimed, p) ELSE okw := Release(r, claimed, FALSE) END;
			IF okw THEN RETURN TRUE END;
			saveBusyT[bi] := TRUE; RETURN FALSE
		END;
		IF Journaled(k) & ~(mutSnapBeforeLog IN mutations) & ~FlushLog() THEN okw := Release(r, claimed, FALSE); RETURN FALSE END;
		sv.k := k; sv.bi := bi;
		IF ~ActorV.With(r, sv) THEN okw := Release(r, claimed, FALSE); RETURN FALSE END;
		StLock(k); okw := k.store.Put(k.kindNo, key, bufs[bi]^, snapHead + k.size); StUnlock(k);
		IF ~okw THEN lastRes := storeFailed; okw := Release(r, claimed, FALSE); RETURN FALSE END;
		sd := SideOf(k, r.i); S.GET(S.ADR(bufs[bi][16]), sd.snap); sd.cnt := 0;
		CntL(k.saves);
		IF stop THEN okw := Retire(k, r, claimed, p) ELSE okw := Release(r, claimed, FALSE) END;
		IF ~okw THEN saveBusyT[bi] := TRUE; RETURN FALSE END;
		RETURN TRUE
	END SaveX;

	PROCEDURE Save (k: Kind; key: LONGINT; IN r: ActorV.Ref; own, stop: BOOLEAN; p: INTEGER): BOOLEAN;
	(* SaveX с буфером снимка этой нити. *)
		VAR res0: BOOLEAN; bi: INTEGER;
	BEGIN
		bi := BufLock(); res0 := SaveX(bi, k, key, r, own, stop, p); BufUnlock(bi);
		RETURN res0
	END Save;

	PROCEDURE SaveB (bi: INTEGER; k: Kind; key: LONGINT; IN r: ActorV.Ref; own, stop: BOOLEAN; p: INTEGER): BOOLEAN;
	(* Save с готовым номером буфера нити bi = BI() (ADR 0107). *)
		VAR res0: BOOLEAN;
	BEGIN
		bi := BufTake(bi); res0 := SaveX(bi, k, key, r, own, stop, p); BufUnlock(bi);
		RETURN res0
	END SaveB;

	PROCEDURE ConvertOld (c: Converter; IN old: State; VAR s: State): BOOLEAN;
	BEGIN
		RETURN c.Convert(old, s)
	END ConvertOld;

	PROCEDURE FillFrom (k: Kind; bi, len: INTEGER; VAR s: State; OUT seq: LONGINT): INTEGER;
	(* buf — снимок длины len. Пост: ok — s поднято (копия или перевод),
	   seq — номер записи журнала снимка; alien — нет. Буфер bi; номер — параметром, не общей переменной: подъёмы идут
	   на нескольких нитях сразу (ADR 0097). *)
		VAR typeNo, version, size: INTEGER; c: Conv; okc: BOOLEAN; a: S.ADDRESS;
	BEGIN
		seq := 0;
		IF len < snapHead THEN RETURN alien END;
		a := S.ADR(bufs[bi][0]);
		S.GET(a, typeNo); S.GET(a + 4, version); S.GET(a + 8, size);
		IF (typeNo # k.typeNo) & ~(mutNoTypeCheck IN mutations) OR (size # len - snapHead) THEN RETURN alien END;
		S.GET(a + 16, seq);
		IF (version = k.version) & (size = k.size) OR (mutNoVersionCheck IN mutations) & (size = k.size) THEN
			IF size > 0 THEN S.MOVE(S.ADR(bufs[bi][snapHead]), S.ADR(s), size) END;
			RETURN ok
		END;
		c := k.convs; WHILE (c # NIL) & (c.version # version) DO c := c.next END;
		IF c = NIL THEN RETURN alien END;
		scrl.Lock;	(* scr один на модуль; преобразователь не зовёт этот модуль *)
		IF (c.typ.size # size) OR (size > scrBytes) THEN scrl.Unlock; RETURN alien END;
		IF size > 0 THEN S.MOVE(S.ADR(bufs[bi][snapHead]), scr, size) END;
		Zero(S.ADR(s), k.size);
		okc := ConvertOld(c.c, S.THISRECORD(scr, S.VAL(S.ADDRESS, c.typ)), s);
		scrl.Unlock;
		IF okc THEN CntL(k.converted); RETURN ok END;
		Zero(S.ADR(s), k.size);
		RETURN alien
	END FillFrom;

	PROCEDURE Read (k: Kind; bi: INTEGER; key: LONGINT; OUT got: BOOLEAN; OUT len: INTEGER);
	BEGIN
		got := FALSE; len := 0;
		IF k.store # NIL THEN
			StLock(k); got := k.store.Get(k.kindNo, key, bufs[bi]^, len); StUnlock(k);
			IF got & (len > LEN(bufs[bi])) THEN len := LEN(bufs[bi]) + 1 END	(* длиннее любого нашего — чужой *)
		END
	END Read;

	PROCEDURE (VAR v: Loader) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	(* Снимок уже прочитан в буфер нити (Activate). *)
		VAR k: Kind; sd: Side; seq: LONGINT;
	BEGIN
		k := v.k; sd := SideOf(k, self.i);
		v.res := FillFrom(k, v.bi, v.len, s(State), seq);
		IF v.res = ok THEN CntL(k.loads); sd.snap := seq END
	END Do;

	(* --- обработчик ячейки ---------------------------------------------------------- *)

	(* --- профиль по ключу (ADR 0198) ------------------------------------------------- *)

	PROCEDURE KeyAccount (k: Kind; i: INTEGER; key, ns: LONGINT);
	(* Письмо ключа key разобрано в ячейке i за ns. Запись ячейки пишет только нить, держащая ячейку; новый ключ в
	   ячейке (подъём после выгрузки другого) начинает счёт с нуля. Без выделений. *)
		VAR pk: Addrs; a: S.ADDRESS; e: Pk;
	BEGIN
		pk := k.pk;
		IF (pk = NIL) OR (i DIV chunkCells >= LEN(pk)) THEN RETURN END;
		a := pk[i DIV chunkCells];
		IF a = 0 THEN RETURN END;
		IF mutProfKeyCell0 IN mutations THEN i := 0 END;
		e := S.VAL(Pk, a + (i MOD chunkCells) * pkBytes);
		IF e.key # key THEN e.key := key; e.msgs := 0; e.hNs := 0; e.hMax := 0 END;
		INC(e.msgs); INC(e.hNs, ns); IF ns > e.hMax THEN e.hMax := ns END
	END KeyAccount;

	PROCEDURE Deliver (VAR s: State; IN self: Id; VAR t: Temp; IN m: ActorV.Msg);
	BEGIN
		s.Handle(self, t, m)
	END Deliver;

	PROCEDURE Forget (k: Kind; IN self: ActorV.Ref; sd: Side);
	(* Ячейка уходит (Stopping): запись таблицы, если она ещё на эту ячейку. *)
		VAR p: INTEGER; e: TE;
	BEGIN
		IF sd.gen = self.gen THEN
			IF TFind(k, sd.key, p) THEN
				e := TAt(k, p);
				IF (e.i = self.i) & (e.gen = self.gen) THEN TRemove(k, p) END
			END;
			sd.gen := 0
		END
	END Forget;

	PROCEDURE ^ PassivateAt (k: Kind; p: INTEGER; own: BOOLEAN): BOOLEAN;

	PROCEDURE AfterLetter (k: Kind; IN self: ActorV.Ref; sd: Side; IN m: ActorV.Msg);
	(* Письмо разобрано: в пачку, срок снимка, отложенная выгрузка. *)
		VAR p, cnt: INTEGER; okp: BOOLEAN;
	BEGIN
		IF Journaled(k) & ~replaying & ~ActorV.Replaying() & ~(mutNoJournal IN mutations) THEN
			Journal(k, sd.key, m);
			INC(sd.cnt); cnt := sd.cnt;
			IF (k.snapEvery > 0) & (cnt >= k.snapEvery) THEN AddDue(k, self.i, sd, fSnap) END
		END;
		IF (fPass IN BITS(sd.flags)) & (ActorV.Mailbox(self) = 0) THEN
			IF Journaled(k) THEN AddDue(k, self.i, sd, fPass)
			ELSE
				sd.flags := ORD(BITS(sd.flags) - {fPass});
				IF TFind(k, sd.key, p) & (TAt(k, p).i = self.i) THEN okp := PassivateAt(k, p, TRUE) END
			END
		END
	END AfterLetter;

	PROCEDURE ^ ReplayTail (k: Kind; IN self: ActorV.Ref; sd: Side);

	PROCEDURE AfterLetterSh (k: Kind; IN self: ActorV.Ref; sd: Side; IN m: ActorV.Msg);
	(* AfterLetter под замком шарда ключа: выгрузка трогает таблицу. *)
		VAR sh: INTEGER;
	BEGIN
		sh := ShardOf(sd.key); sl[sh].Lock; AfterLetter(k, self, sd, m); sl[sh].Unlock
	END AfterLetterSh;

	PROCEDURE (VAR s: State) Receive* (IN self: ActorV.Ref; IN m: ActorV.Msg);
	(** Служебный: обработчик ActorV для ячеек виртуальных акторов. Письмо зерна без журнала разбирается без замков
		(ADR 0079): ячейку держит одна нить ActorV, а Handle трогает только её состояние; таблицу ключей трогают Stopping
		(под замком шарда) и отложенная выгрузка (тоже). Журнальный вид — под общим замком: пачка и журнал одни на всех. *)
		VAR k: Kind; sd: Side; id: Id; ta: S.ADDRESS; len, bi: INTEGER; got, tail, g: BOOLEAN; seq, t0: LONGINT;
	BEGIN
		k := byV[self.kind]; tail := FALSE; sd := SideOf(k, self.i); ta := S.VAL(S.ADDRESS, sd) + sideBytes;
		g := Journaled(k);
		IF ~(m IS ActorV.Started) & ~(m IS ActorV.Stopping) & ~g THEN
			IF sd.last # k.clock THEN sd.last := k.clock END;	(* строка боковой записи остаётся общей для чтения (ADR 0107) *)
			id.kind := k.id; id.pad := 0; id.key := sd.key;
			IF keyProf THEN t0 := SysOs.hook.NowNs() END;
			Deliver(s, id, S.THISRECORD(ta, S.VAL(S.ADDRESS, k.ttyp)), m);
			IF keyProf THEN KeyAccount(k, self.i, sd.key, SysOs.hook.NowNs() - t0) END;
			IF (fPass IN BITS(sd.flags)) & (sd.gen = self.gen) THEN AfterLetterSh(k, self, sd, m) END;
			RETURN
		END;
		IF g THEN gl.Lock END;	(* журнальный вид: пачка и журнал — по одному (ADR 0079) *)
		IF m IS ActorV.Started THEN
			IF fUp IN BITS(sd.flags) THEN	(* перезапуск: ActorV обнулил состояние *)
				Zero(ta, k.tsize);
				bi := BufLock(); Read(k, bi, sd.key, got, len);
				IF got THEN
					IF FillFrom(k, bi, len, s, seq) # ok THEN CntL(k.aliens); IF ActorV.Stop(self) THEN END; got := FALSE
					ELSE sd.snap := seq
					END
				ELSE got := TRUE	(* снимка нет: хвост с начала журнала (sd.snap) *)
				END;
				BufUnlock(bi);
				tail := got & Journaled(k) & ~replaying & ~(mutNoTail IN mutations)
			ELSE sd.flags := ORD(BITS(sd.flags) + {fUp})
			END
		END;
		IF sd.last # k.clock THEN sd.last := k.clock END;
		id.kind := k.id; id.pad := 0; id.key := sd.key;
		IF keyProf THEN t0 := SysOs.hook.NowNs() END;
		Deliver(s, id, S.THISRECORD(ta, S.VAL(S.ADDRESS, k.ttyp)), m);
		IF keyProf THEN KeyAccount(k, self.i, sd.key, SysOs.hook.NowNs() - t0) END;
		IF tail & (sd.gen = self.gen) & ActorV.Alive(self) THEN ReplayTail(k, self, sd) END;	(* после Started, как при подъёме *)
		IF m IS ActorV.Stopping THEN
			(* Выгрузка (Retire) обнулила sd.gen до отпускания ячейки: забывать нечего, и замок шарда не берётся — его строка
			   не уходит к рабочей нити на каждую выгрузку (ADR 0107). sd.gen = self.gen (остановка не выгрузкой) — как прежде. *)
			IF sd.gen = self.gen THEN
				sl[ShardOf(sd.key)].Lock; Forget(k, self, sd); sl[ShardOf(sd.key)].Unlock
			END
		ELSIF ~(m IS ActorV.Started) & (sd.gen = self.gen) THEN AfterLetterSh(k, self, sd, m)
		END;
		IF g THEN gl.Unlock END
	END Receive;

	(* --- виды ------------------------------------------------------------------------- *)

	PROCEDURE ModuleInUse (mod: Kernel.Module; desc: BOOLEAN): BOOLEAN;
	(* Сторож выгрузки Kernel (ADR 0112): вид виртуальных акторов не закрывается, а активация зовёт Handle в коде модуля
	   сохраняемой части — модуль сохраняемой или временной части вида не выгружается (desc = FALSE) и держит
	   надгробие (desc = TRUE). Пассивные акторы не держат ячеек ActorV, поэтому сторожа ActorV тут мало. *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO nKinds - 1 DO
			IF (kinds[i] # NIL) & ((kinds[i].typ.mod = mod) OR (kinds[i].ttyp.mod = mod)) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END ModuleInUse;

	PROCEDURE RegisterKindX (IN name: ARRAY OF CHAR; IN sample: State; IN temp: Temp; store: Store; OUT k: Kind; OUT res: INTEGER);
	(** Новый вид виртуальных акторов. name — имя вида в хранилище (ключи
		разных видов не пересекаются); sample — тип сохраняемой части, temp —
		временной (NoTemp — нет); store — хранилище снимков, NIL — вид без
		журнала. Версия снимка — 0, выгрузки нет (SetIdle).
		Пред: name # "" — 20.
		Пост: res = ok и k — вид; иначе k = NIL, res = hasPointers или
		notPortable (сохраняемая часть), hasPointers (временная). *)
		VAR t, tt: Kernel.Type; nk: POINTER TO ARRAY OF Kind; i, need: INTEGER; tn: Kernel.Name; mn: Kernel.Name;
			full: ARRAY 512 OF CHAR; j: INTEGER; nb: POINTER TO ARRAY OF BYTE; tr: TabRec;
	BEGIN
		ASSERT(name # "", 20);
		k := NIL;
		t := Kernel.TypeOf(sample); tt := Kernel.TypeOf(temp);
		ActorV.CheckRecord(sample, res);
		IF (res = hasPointers) & (mutNoPtrCheck IN mutations) THEN res := ok END;
		IF res # ok THEN RETURN END;
		IF (tt.ptroffs[0] >= 0) OR (tt.ptroffs[1] >= 0) THEN res := hasPointers; RETURN END;
		NEW(k); NEW(k.name, LEN(name$) + 1); k.name^ := name$;
		ActorV.RegisterKind(sample, k.vk, res);
		IF res # ActorV.ok THEN k := NIL; res := refused; RETURN END;
		k.typ := t; k.ttyp := tt; k.size := t.size; k.tsize := tt.size;
		k.stride := sideBytes + (tt.size + 7) DIV 8 * 8;
		k.store := store; k.bstamp := -1; k.conc := (store # NIL) & store.Concurrent();
		FOR i := 0 TO nShards - 1 DO k.tab[i].Init(SIZE(TabRec), -1, SHORT(S.ADR(tr.gen) - S.ADR(tr))) END;
		IF store # NIL THEN
			Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
			j := 0; i := 0; WHILE mn[i] # 0X DO full[j] := mn[i]; INC(i); INC(j) END;
			full[j] := "."; INC(j); i := 0; WHILE tn[i] # 0X DO full[j] := tn[i]; INC(i); INC(j) END; full[j] := 0X;
			stl.Lock; k.typeNo := store.TypeNo(full); k.kindNo := store.TypeNo(name); stl.Unlock
		END;
		NEW(k.side, 16);
		need := snapHead + MAX(k.size, k.tsize);
		IF need > bufNeed THEN bufNeed := need END;
		IF nKinds = LEN(kinds) THEN
			NEW(nk, 2 * nKinds); FOR i := 0 TO nKinds - 1 DO nk[i] := kinds[i] END; kinds := nk
		END;
		k.id := nKinds; kinds[nKinds] := k; INC(nKinds);
		WHILE k.vk.id >= LEN(byV) DO
			NEW(nk, 2 * LEN(byV)); FOR i := 0 TO LEN(byV) - 1 DO nk[i] := byV[i] END; byV := nk
		END;
		byV[k.vk.id] := k;
		res := ok
	END RegisterKindX;

	PROCEDURE RegisterKind* (IN name: ARRAY OF CHAR; IN sample: State; IN temp: Temp; store: Store; OUT k: Kind; OUT res: INTEGER);
	(** Как RegisterKindX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; RegisterKindX(name, sample, temp, store, k, res); gl.Unlock
	END RegisterKind;

	PROCEDURE SetIdleX (k: Kind; ticks: INTEGER);
	(** Актор без писем ticks проходов Tick выгружается; 0 — никогда.
		Пред: k # NIL — 20; ticks >= 0 — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(ticks >= 0, 21);
		k.idle := ticks
	END SetIdleX;

	PROCEDURE SetIdle* (k: Kind; ticks: INTEGER);
	(** Как SetIdleX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; SetIdleX(k, ticks); gl.Unlock
	END SetIdle;

	PROCEDURE SetVersionX (k: Kind; version: INTEGER);
	(** Версия снимков, которые пишет вид. Пред: k # NIL — 20; 0 <= version <= 255 — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT((version >= 0) & (version <= 255), 21);
		k.version := version
	END SetVersionX;

	PROCEDURE SetVersion* (k: Kind; version: INTEGER);
	(** Как SetVersionX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; SetVersionX(k, version); gl.Unlock
	END SetVersion;

	PROCEDURE AddConverterX (k: Kind; version: INTEGER; IN old: State; c: Converter; OUT res: INTEGER);
	(** Перевод снимков версии version (тип old) в текущую.
		Пред: k # NIL — 20; c # NIL — 21.
		Пост: res = ok, badVersion, hasPointers или notPortable (тип old). *)
		VAR cv: Conv; nb: POINTER TO ARRAY OF BYTE; ns: S.ADDRESS; t: Kernel.Type;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(c # NIL, 21);
		IF (version < 0) OR (version > 255) OR (version = k.version) THEN res := badVersion; RETURN END;
		ActorV.CheckRecord(old, res); IF res # ok THEN RETURN END;
		t := Kernel.TypeOf(old);
		NEW(cv); cv.version := version; cv.typ := t; cv.c := c; cv.next := k.convs; k.convs := cv;
		IF t.size > scrBytes THEN
			ns := Map(Pages(t.size, 1)); IF ns = 0 THEN res := noMemory; RETURN END;
			scrl.Lock;
			IF scr # 0 THEN Unmap(scr, Pages(scrBytes, 1)) END;
			scr := ns; scrBytes := SHORT(Pages(t.size, 1));
			scrl.Unlock
		END;
		IF snapHead + t.size > bufNeed THEN bufNeed := snapHead + t.size END;
		res := ok
	END AddConverterX;

	PROCEDURE AddConverter* (k: Kind; version: INTEGER; IN old: State; c: Converter; OUT res: INTEGER);
	(** Как AddConverterX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; AddConverterX(k, version, old, c, res); gl.Unlock
	END AddConverter;

	PROCEDURE Failures* (k: Kind): LONGINT;
	(** Пост: трапов в обработчиках вида. *)
	BEGIN
		RETURN k.vk.failed
	END Failures;

	PROCEDURE ProfileKeys* (on: BOOLEAN): BOOLEAN;
	(** Включает или выключает профиль виртуальных акторов по ключу: писем и время в Handle на каждый поднятый ключ
		(ProfileOfKey, ProfileTopKeys). Выключен — на письмо одна проверка флага. Включение отводит вне кучи по 32 байта
		на ячейку каждого вида (и новым кускам при росте), потом на письмо — ни выделений, ни замков. Счёт ключа живёт,
		пока ключ поднят: подъём другого ключа в той же ячейке начинает с нуля. Зовётся с главной нити.
		Пост: FALSE — не хватило памяти, профиль выключен. *)
		VAR i, j: INTEGER; k: Kind; na: Addrs; bad: BOOLEAN;
	BEGIN
		IF ~on THEN keyProf := FALSE; RETURN TRUE END;
		bad := FALSE;
		ActorV.SpinLock(sidel);
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF k.pk = NIL THEN NEW(na, LEN(k.side)); k.pk := na END;
			FOR j := 0 TO k.nside - 1 DO
				IF k.pk[j] = 0 THEN k.pk[j] := Map(Pages(chunkCells, pkBytes)); IF k.pk[j] = 0 THEN bad := TRUE END END
			END
		END;
		ActorV.SpinUnlock(sidel);
		keyProf := ~bad;
		RETURN ~bad
	END ProfileKeys;

	PROCEDURE ProfilingKeys* (): BOOLEAN;
	BEGIN
		RETURN keyProf
	END ProfilingKeys;

	PROCEDURE ProfileKeysReset*;
	(** Обнуляет профиль по ключу всех видов. Точно при тишине (ActorV.Quiesce). *)
		VAR i, j: INTEGER; k: Kind;
	BEGIN
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF k.pk # NIL THEN
				FOR j := 0 TO k.nside - 1 DO IF k.pk[j] # 0 THEN Zero(k.pk[j], chunkCells * pkBytes) END END
			END
		END
	END ProfileKeysReset;

	PROCEDURE PkAt (k: Kind; i: INTEGER): Pk;
	(* Запись профиля ячейки i или NIL. *)
		VAR a: S.ADDRESS;
	BEGIN
		IF (k.pk = NIL) OR (i DIV chunkCells >= k.nside) OR (i DIV chunkCells >= LEN(k.pk)) THEN RETURN NIL END;
		a := k.pk[i DIV chunkCells];
		IF a = 0 THEN RETURN NIL END;
		RETURN S.VAL(Pk, a + (i MOD chunkCells) * pkBytes)
	END PkAt;

	PROCEDURE CopyPk (e: Pk; OUT p: KeyProfile);
	BEGIN
		p.key := e.key; p.msgs := e.msgs; p.handlerNs := e.hNs; p.handlerMaxNs := e.hMax
	END CopyPk;

	PROCEDURE ProfileOfKey* (k: Kind; key: LONGINT; OUT p: KeyProfile): BOOLEAN;
	(** Пред: k # NIL — 20. Пост: TRUE — ключ поднят, p — его счёт; FALSE — не поднят или профиль не включался
		(p — нули). Точно при тишине: нить, разбирающая письмо ключа, может дописать своё. Без выделений. *)
		VAR pos, sh: INTEGER; e: Pk; found: BOOLEAN;
	BEGIN
		ASSERT(k # NIL, 20);
		p.key := key; p.msgs := 0; p.handlerNs := 0; p.handlerMaxNs := 0;
		sh := ShardOf(key); sl[sh].Lock;
		found := TFind(k, key, pos);
		IF found THEN e := PkAt(k, TAt(k, pos).i); found := (e # NIL) & (e.key = key) END;
		IF found THEN CopyPk(e, p) END;
		sl[sh].Unlock;
		RETURN found
	END ProfileOfKey;

	PROCEDURE ProfileTopKeys* (k: Kind; VAR top: ARRAY OF KeyProfile): INTEGER;
	(** Самые занятые поднятые ключи вида k по числу писем, по убыванию: top[0 .. результат - 1], не больше LEN(top).
		Проход по ячейкам вида без выделений и без замков шардов (ключ ячейки и счёт читаются как есть).
		Пред: k # NIL — 20. *)
		VAR i, hi, n, j: INTEGER; sd: Side; e: Pk;
	BEGIN
		ASSERT(k # NIL, 20);
		n := 0;
		hi := k.vk.hi; IF hi > k.nside * chunkCells THEN hi := k.nside * chunkCells END;
		FOR i := 0 TO hi - 1 DO
			sd := SideOf(k, i); e := PkAt(k, i);
			IF (sd.gen # 0) & (e # NIL) & (e.key = sd.key) & (e.msgs > 0) THEN
				IF n < LEN(top) THEN j := n; INC(n)
				ELSIF (n > 0) & (e.msgs > top[n - 1].msgs) THEN j := n - 1
				ELSE j := -1
				END;
				IF j >= 0 THEN
					WHILE (j > 0) & (top[j - 1].msgs < e.msgs) DO top[j] := top[j - 1]; DEC(j) END;
					CopyPk(e, top[j])
				END
			END
		END;
		RETURN n
	END ProfileTopKeys;

	PROCEDURE Delivered* (k: Kind): LONGINT;
	(** Пост: писем разобрано акторами вида (с Started и Stopping). *)
	BEGIN
		RETURN k.vk.delivered
	END Delivered;

	(* --- адрес, подъём, письма ------------------------------------------------------ *)

	PROCEDURE IdOf* (k: Kind; key: LONGINT; OUT id: Id);
	(** Пред: k # NIL — 20. *)
	BEGIN
		ASSERT(k # NIL, 20);
		id.kind := k.id; id.pad := 0; id.key := key
	END IdOf;

	PROCEDURE KindOf (IN id: Id): Kind;
	BEGIN
		IF (id.kind > 0) & (id.kind < nKinds) THEN RETURN kinds[id.kind] END;
		RETURN NIL
	END KindOf;

	PROCEDURE Abort (IN r: ActorV.Ref);
	(* Занятая новая ячейка не пригодилась: отпустить и остановить. *)
		VAR okq: BOOLEAN;
	BEGIN
		okq := ActorV.Unclaim(r, FALSE);
		IF ActorV.Stop(r) THEN END
	END Abort;

	PROCEDURE Activate (k: Kind; key: LONGINT; h: INTEGER; keep: BOOLEAN; OUT r: ActorV.Ref): BOOLEAN;
	(* h = Hash(key, 0). Под замком шарда ключа (а журнальный вид — и общим). Новая ячейка занята (SpawnClaimed) до конца подготовки:
		Started её нити не видят, пока состояние, боковая запись и запись таблицы не готовы. keep — ячейка остаётся занятой
		после TRUE: вызывающий кладёт письмо и сам зовёт ActorV.Unclaim (ADR 0107). *)
		VAR none: ActorV.Ref; sd: Side; len, bi: INTEGER; ld: Loader; got, okl, okq: BOOLEAN;
	BEGIN
		(* Снимок читается до ячейки (чужой ячейку отдаёт сразу) один раз: буфер нити держится до заполнения состояния
		   (ADR 0097). *)
		bi := BufLock(); Read(k, bi, key, got, len);
		IF ~TReserve(k, key, h) THEN BufUnlock(bi); lastRes := noMemory; RETURN FALSE END;
		ActorV.Clear(none);
		IF ~ActorV.SpawnClaimed(k.vk, none, r) THEN BufUnlock(bi); lastRes := refused; RETURN FALSE END;
		IF ~EnsureSide(k, r.i) THEN BufUnlock(bi); Abort(r); lastRes := noMemory; RETURN FALSE END;
		sd := SideOf(k, r.i);
		sd.key := key; sd.gen := r.gen; sd.last := k.clock; sd.flags := 0;
		sd.snap := 0; sd.until := 0; sd.cnt := 0;
		IF ~(mutNoTempZero IN mutations) THEN Zero(S.VAL(S.ADDRESS, sd) + sideBytes, k.tsize) END;
		IF got THEN
			ld.k := k; ld.bi := bi; ld.len := len; okl := ActorV.With(r, ld);
			IF ~okl OR (ld.res # ok) THEN
				BufUnlock(bi); sd.gen := 0; Abort(r);
				CntL(k.aliens); lastRes := alien; RETURN FALSE
			END
		END;
		BufUnlock(bi);
		TPublishH(k, key, h, r.i, r.gen);
		CntI(k.active, 1); CntL(k.activations);
		IF ~keep THEN okq := ActorV.Unclaim(r, FALSE) END;
		RETURN TRUE
	END Activate;

	PROCEDURE LocateK (k: Kind; key: LONGINT; h: INTEGER; keep: BOOLEAN; OUT r: ActorV.Ref; OUT claimed: BOOLEAN): BOOLEAN;
	(* h = Hash(key, 0). keep — поднятая здесь ячейка остаётся занятой (claimed = TRUE), см. Activate. *)
		VAR p: INTEGER; res0: BOOLEAN;
	BEGIN
		claimed := FALSE;
		IF TFindH(k, key, h, p) THEN
			EntryRef(k, p, r);
			IF ActorV.Alive(r) THEN RETURN TRUE END;
			TRemove(k, p)	(* актор остановлен (Stop, надзор): поднимется новый *)
		END;
		res0 := Activate(k, key, h, keep, r); claimed := res0 & keep;
		RETURN res0
	END LocateK;

	PROCEDURE LocateH (k: Kind; key: LONGINT; h: INTEGER; OUT r: ActorV.Ref): BOOLEAN;
	(* h = Hash(key, 0). *)
		VAR claimed: BOOLEAN;
	BEGIN
		RETURN LocateK(k, key, h, FALSE, r, claimed)
	END LocateH;

	PROCEDURE LocateX (k: Kind; key: LONGINT; OUT r: ActorV.Ref): BOOLEAN;
	BEGIN
		RETURN LocateH(k, key, Hash(key, 0), r)
	END LocateX;

	PROCEDURE Locate (k: Kind; key: LONGINT; OUT r: ActorV.Ref): BOOLEAN;
	(* Ячейка ключа; не поднят — поднимается. Под замком шарда ключа (журнальный вид: вызывающий держит и общий). *)
		VAR sh: INTEGER; res0: BOOLEAN;
	BEGIN
		sh := ShardOf(key); sl[sh].Lock; res0 := LocateX(k, key, r); sl[sh].Unlock;
		RETURN res0
	END Locate;

	PROCEDURE LocTell (k: Kind; key: LONGINT; h: INTEGER; IN m: ActorV.Msg): BOOLEAN;
	(* Письмо ключу с подъёмом (h = Hash(key, 0)); поиск и письмо — под замком шарда: выгрузка не вклинится между ними. *)
		VAR r: ActorV.Ref; sh: INTEGER; res0, claimed, okq: BOOLEAN;
	BEGIN
		sh := ShardOf(key); sl[sh].Lock;
		(* Поднятая ячейка занята до письма: Started и письмо встают в очередь нити одним Schedule (Unclaim), и нить не
		   разбирает Started, пока главная нить кладёт письмо в тот же ящик (ADR 0107). *)
		res0 := LocateK(k, key, h, TRUE, r, claimed);
		IF res0 THEN
			res0 := ActorV.Tell(r, m);
			IF ~res0 THEN lastRes := refused END
		END;
		IF claimed & ~(mutClaimLeak IN mutations) THEN okq := ActorV.Unclaim(r, FALSE) END;
		sl[sh].Unlock;
		RETURN res0
	END LocTell;

	PROCEDURE TellX (IN to: Id; IN m: ActorV.Msg): BOOLEAN;
	(** Письмо виртуальному актору; не поднят — поднимается (ячейка и
		снимок), письмо приходит после Started.
		Пред: to — адрес зарегистрированного вида — 20.
		Пост: TRUE — письмо в ящике; FALSE — отказ (lastRes): alien,
		noMemory, refused (причина — ActorV.lastRes). *)
		VAR k: Kind;
	BEGIN
		k := KindOf(to); ASSERT(k # NIL, 20);
		IF (replaying OR ActorV.Replaying()) & ~(mutNoReplayMute IN mutations) THEN INC(muted); RETURN TRUE END;
		IF (router # NIL) & ~router.Here(to) THEN RETURN router.Forward(to, m) END;
		RETURN LocTell(k, to.key, Hash(to.key, 0), m)
	END TellX;

	PROCEDURE Tell* (IN to: Id; IN m: ActorV.Msg): BOOLEAN;
	(** Как TellX (режим нитей, ADR 0079). Зерну, которое уже поднято, письмо идёт без замков: запись — под спин-замком
		шарда ключа, письмо — в ящик ячейки. Не поднятому зерну без журнала — подъём под замком шарда ключа. Остальное
		(журнальный вид, проигрыш, маршрутизатор) — под общим замком gl. *)
		VAR res0: BOOLEAN; k: Kind; r: ActorV.Ref; h: INTEGER;
	BEGIN
		IF ActorV.Workers() > 0 THEN
			k := KindOf(to);
			IF (k # NIL) & (router = NIL) & ~replaying & ~ActorV.Replaying() THEN
				h := Hash(to.key, 0);
				IF TLookup(k, to.key, h, r) & ActorV.Tell(r, m) THEN RETURN TRUE END;
				IF ~Journaled(k) THEN RETURN LocTell(k, to.key, h, m) END
			END
		END;
		gl.Lock; res0 := TellX(to, m); gl.Unlock;
		RETURN res0
	END Tell;

	PROCEDURE RequestX (IN to: Id; IN m: ActorV.Msg; timeoutMs: INTEGER; OUT rid: INTEGER): BOOLEAN;
	(** Запрос без ожидания из обработчика (ActorV.Request) виртуальному
		актору: ответ (ActorV.Reply) придёт письмом с RequestId = rid, нет
		ответа за timeoutMs — ActorV.Timeout(rid).
		Пред: to — адрес зарегистрированного вида — 20; вызов из
		обработчика — ActorV 20.
		Пост: как Tell; FALSE — rid = 0. На проигрыше (Replaying) запрос не
		уходит: TRUE, rid = 0. Запрос из обработчика виртуального актора
		держит его от выгрузки до срока timeoutMs. *)
		VAR k, ck: Kind; r: ActorV.Ref; sd: Side; until: LONGINT; ci: INTEGER;
	BEGIN
		rid := 0; k := KindOf(to); ASSERT(k # NIL, 20);
		IF (replaying OR ActorV.Replaying()) & ~(mutNoReplayMute IN mutations) THEN INC(muted); RETURN TRUE END;
		IF (router # NIL) & ~router.Here(to) THEN lastRes := remote; RETURN FALSE END;
		IF ~Locate(k, to.key, r) THEN RETURN FALSE END;
		IF ~ActorV.Request(r, m, timeoutMs, rid) THEN lastRes := refused; RETURN FALSE END;
		IF CurCell(ck, ci) THEN	(* ответ после выгрузки был бы мёртвым письмом *)
			sd := SideOf(ck, ci); until := Services.Ticks() + MAX(timeoutMs, 0) + 1;
			IF until > sd.until THEN sd.until := until END
		END;
		RETURN TRUE
	END RequestX;

	PROCEDURE Request* (IN to: Id; IN m: ActorV.Msg; timeoutMs: INTEGER; OUT rid: INTEGER): BOOLEAN;
	(** Как RequestX, под замками gl и шарда ключа (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		gl.Lock; sl[ShardOf(to.key)].Lock; res0 := RequestX(to, m, timeoutMs, rid); sl[ShardOf(to.key)].Unlock; gl.Unlock;
		RETURN res0
	END Request;

	PROCEDURE ActiveX (IN id: Id): BOOLEAN;
	(** Пост: актор поднят (ячейка жива). *)
		VAR k: Kind; p: INTEGER; e: TE; r: ActorV.Ref;
	BEGIN
		k := KindOf(id);
		IF (k = NIL) OR ~TFind(k, id.key, p) THEN RETURN FALSE END;
		e := TAt(k, p); EntryRef(k, p, r);
		RETURN ActorV.Alive(r)
	END ActiveX;

	PROCEDURE Active* (IN id: Id): BOOLEAN;
	(** Как ActiveX, под замком шарда ключа (режим нитей, ADR 0079). *)
		VAR res0, g: BOOLEAN; k: Kind;
	BEGIN
		k := KindOf(id); g := KeyEnter(k, id.key); res0 := ActiveX(id); KeyLeave(g, id.key);
		RETURN res0
	END Active;

	PROCEDURE ActiveRefX (IN id: Id; OUT r: ActorV.Ref): BOOLEAN;
		VAR k: Kind; p: INTEGER;
	BEGIN
		ActorV.Clear(r);
		k := KindOf(id);
		IF (k = NIL) OR ~TFind(k, id.key, p) THEN RETURN FALSE END;
		EntryRef(k, p, r);
		RETURN ActorV.Alive(r)
	END ActiveRefX;

	PROCEDURE ActiveRef* (IN id: Id; OUT r: ActorV.Ref): BOOLEAN;
	(** Адрес ActorV поднятого актора id (для отладчика ActorVDebug, ADR 0083). Пост: FALSE — не поднят.
		Под замком ActorV.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		ActorV.Lock; res0 := ActiveRefX(id, r); ActorV.Unlock;
		RETURN res0
	END ActiveRef;

	PROCEDURE IdOfRef* (IN r: ActorV.Ref; OUT id: Id): BOOLEAN;
	(** Id виртуального актора по адресу ActorV (для отладчика, ADR 0083). Пост: FALSE — ячейка не виртуального
		актора или актор выгружен. Без замков: в режиме нитей ответ годится как снимок. *)
		VAR i: INTEGER; k: Kind; sd: Side;
	BEGIN
		id.kind := 0; id.pad := 0; id.key := 0;
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF (k.vk # NIL) & (k.vk.id = r.kind) THEN
				IF r.i DIV chunkCells >= k.nside THEN RETURN FALSE END;
				sd := SideOf(k, r.i);
				IF sd.gen # r.gen THEN RETURN FALSE END;
				id.kind := k.id; id.key := sd.key;
				RETURN TRUE
			END
		END;
		RETURN FALSE
	END IdOfRef;

	PROCEDURE ActorKind* (k: Kind): INTEGER;
	(** Номер вида ActorV (Ref.kind) акторов вида k. Пред: k # NIL — 20. *)
	BEGIN
		ASSERT(k # NIL, 20);
		RETURN k.vk.id
	END ActorKind;

	PROCEDURE WithX (IN id: Id; VAR v: ActorV.Visitor): BOOLEAN;
	(** v.Do получает состояние поднятого актора id без подъёма.
		Пост: TRUE — Do вызван. *)
		VAR k: Kind; p, c: INTEGER; e: TE; r: ActorV.Ref; ok, okw: BOOLEAN;
	BEGIN
		SetBusy(FALSE); k := KindOf(id);
		IF (k = NIL) OR ~TFind(k, id.key, p) THEN RETURN FALSE END;
		e := TAt(k, p); EntryRef(k, p, r);
		IF ~ActorV.Alive(r) THEN RETURN FALSE END;
		IF InSelf(k, e.i) THEN RETURN ActorV.With(r, v) END;
		c := ActorV.Claim(r);	(* актор не разбирает письмо, пока читаем его состояние *)
		SetBusy(c = 1);
		IF c # 0 THEN RETURN FALSE END;
		ok := ActorV.With(r, v);
		okw := ActorV.Unclaim(r, FALSE);
		RETURN ok
	END WithX;

	PROCEDURE With* (IN id: Id; VAR v: ActorV.Visitor): BOOLEAN;
	(** Как WithX, под замком шарда ключа (режим нитей, ADR 0079). Актор занят письмом на другой нити — ждёт вне замка
		(до retryMax уступок процессора), потом FALSE; из обработчика не ждёт. *)
		VAR res0, busy, g: BOOLEAN; n: INTEGER; k: Kind;
	BEGIN
		n := 0; k := KindOf(id);
		LOOP
			g := KeyEnter(k, id.key); res0 := WithX(id, v); busy := Busy(); KeyLeave(g, id.key);
			IF ~res0 & busy & ~ActorV.Running() & (n < retryMax) THEN INC(n); ActorV.Yield ELSE EXIT END
		END;
		RETURN res0
	END With;

	(* --- выгрузка ---------------------------------------------------------------------- *)

	PROCEDURE PassivateAtB (bi: INTEGER; k: Kind; p: INTEGER; own: BOOLEAN): BOOLEAN;
	(* own — выгружается актор, чей обработчик идёт (отложенное Passivate(self)); bi = BI() (ADR 0107). *)
		VAR e: TE; r: ActorV.Ref; key: LONGINT;
	BEGIN
		e := TAt(k, p); RefOf(k, e.i, e.gen, r); key := e.key;
		IF ~ActorV.Alive(r) THEN TRemove(k, p); RETURN FALSE END;
		RETURN SaveB(bi, k, key, r, own, TRUE, p)
	END PassivateAtB;

	PROCEDURE PassivateAt (k: Kind; p: INTEGER; own: BOOLEAN): BOOLEAN;
	BEGIN
		RETURN PassivateAtB(BI(), k, p, own)
	END PassivateAt;

	PROCEDURE PassivateXB (bi: INTEGER; IN id: Id; h: INTEGER): BOOLEAN;
	(* PassivateX с готовыми номером буфера нити bi = BI() и хешем h = Hash(id.key, 0): признак «занят» — в saveBusyT[bi]
	   (ADR 0107). *)
		VAR k: Kind; p, i: INTEGER; sd: Side;
	BEGIN
		saveBusyT[bi] := FALSE; k := KindOf(id);
		IF (k = NIL) OR ~TFindH(k, id.key, h, p) THEN RETURN FALSE END;
		i := TAt(k, p).i;
		IF InSelf(k, i) & ~(mutPassNow IN mutations) THEN
			sd := SideOf(k, i); sd.flags := ORD(BITS(sd.flags) + {fPass});
			RETURN TRUE
		END;
		RETURN PassivateAtB(bi, k, p, FALSE)
	END PassivateXB;

	PROCEDURE PassivateX (IN id: Id): BOOLEAN;
	(** Выгрузка: снимок (вид с хранилищем) и остановка ячейки; письма,
		пришедшие после, поднимут актора снова. Из обработчика самого актора
		(Passivate(self)) — откладывается: после разбора текущего письма, когда
		ящик пуст (журнальный вид — на ближайшем Flush); снимок включает
		изменения обработчика.
		Пост: TRUE — выгружен или выгрузка отложена; FALSE — не поднят или
		хранилище отказало (lastRes = storeFailed). *)
	BEGIN
		RETURN PassivateXB(BI(), id, Hash(id.key, 0))
	END PassivateX;

	PROCEDURE Passivate* (IN id: Id): BOOLEAN;
	(** Как PassivateX, под замком шарда ключа (режим нитей, ADR 0079). Актор занят письмом на другой нити — ждёт вне
		замка (до retryMax уступок процессора), потом FALSE. *)
		VAR res0, busy, g: BOOLEAN; n, bi, h: INTEGER; k: Kind;
	BEGIN
		n := 0; k := KindOf(id); bi := BI(); h := Hash(id.key, 0);
		LOOP
			g := KeyEnter(k, id.key); res0 := PassivateXB(bi, id, h); busy := saveBusyT[bi]; KeyLeave(g, id.key);
			IF ~res0 & busy & ~ActorV.Running() & (n < retryMax) THEN INC(n); ActorV.Yield ELSE EXIT END
		END;
		RETURN res0
	END Passivate;

	PROCEDURE TickX (k: Kind; max: INTEGER): INTEGER;
	(** Проход выгрузки: просматривает до max ячеек вида (max < 0 — до
		конца прохода) и выгружает акторов без писем в ящике, не получавших
		писем idle проходов. Проход начинается с ячейки 0 и прибавляет к
		clock единицу. Пред: k # NIL — 20.
		Пост: сколько выгружено. *)
		VAR i, n, hi, p: INTEGER; sd: Side; r: ActorV.Ref; e: TE;
	BEGIN
		ASSERT(k # NIL, 20);
		n := 0;
		IF k.cursor = 0 THEN INC(k.clock) END;
		hi := k.vk.hi; IF hi > k.nside * chunkCells THEN hi := k.nside * chunkCells END;
		i := k.cursor;
		WHILE (i < hi) & (max # 0) DO
			sd := SideOf(k, i);
			IF (sd.gen # 0) & (sd.until # 0) & ~(mutIgnoreRequest IN mutations) THEN
				(* запрос в пути: держится до срока, затем idle проходов заново *)
				IF Services.Ticks() >= sd.until THEN sd.until := 0 END;
				sd.last := k.clock
			ELSIF (sd.gen # 0) & (k.idle > 0) & (k.clock - sd.last >= k.idle) & ~InSelf(k, i) THEN
				RefOf(k, i, sd.gen, r);
				IF ActorV.Alive(r) & ((ActorV.Mailbox(r) = 0) OR (mutIgnoreMailbox IN mutations))
					& TFind(k, sd.key, p) THEN
					e := TAt(k, p);
					IF (e.i = i) & PassivateAt(k, p, FALSE) THEN INC(n) END
				END
			END;
			INC(i); IF max > 0 THEN DEC(max) END
		END;
		IF i >= hi THEN k.cursor := 0 ELSE k.cursor := i END;
		RETURN n
	END TickX;

	PROCEDURE Tick* (k: Kind; max: INTEGER): INTEGER;
	(** Как TickX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: INTEGER;
	BEGIN
		LockAll; res0 := TickX(k, max); UnlockAll;
		RETURN res0
	END Tick;

	PROCEDURE SaveAllX (k: Kind): INTEGER;
	(** Снимки всех поднятых акторов вида (перед остановкой процесса).
		Пред: k # NIL — 20. Пост: сколько записано. *)
		VAR p, n: INTEGER; e: TE; r: ActorV.Ref;
	BEGIN
		ASSERT(k # NIL, 20);
		n := 0;
		p := 0;
		WHILE TWalk(k, p) DO
			e := TAt(k, p);
			IF e.gen # 0 THEN EntryRef(k, p, r); IF ActorV.Alive(r) & Save(k, e.key, r, FALSE, FALSE, -1) THEN INC(n) END END;
			INC(p)
		END;
		RETURN n
	END SaveAllX;

	PROCEDURE SaveAll* (k: Kind): INTEGER;
	(** Как SaveAllX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: INTEGER;
	BEGIN
		LockAll; res0 := SaveAllX(k); UnlockAll;
		RETURN res0
	END SaveAll;

	(* --- журнал пачками ---------------------------------------------------------------- *)

	PROCEDURE SetLogX (l: Log);
	(** Журнал узла для всех видов с хранилищем; NIL — без журнала (снимок
		только при выгрузке). Несброшенная пачка прежнего журнала пишется в него. *)
		VAR okf: BOOLEAN;
	BEGIN
		okf := FlushLog(); log := l
	END SetLogX;

	PROCEDURE SetLog* (l: Log);
	(** Как SetLogX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; SetLogX(l); gl.Unlock
	END SetLog;

	PROCEDURE SetJournalX (k: Kind; on: BOOLEAN);
	(** Вид с хранилищем: on = FALSE — в журнал не пишет, снимок только при
		выгрузке (как без SetLog). По умолчанию TRUE. Пред: k # NIL — 20. *)
	BEGIN
		ASSERT(k # NIL, 20);
		k.noJournal := ~on
	END SetJournalX;

	PROCEDURE SetJournal* (k: Kind; on: BOOLEAN);
	(** Как SetJournalX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; SetJournalX(k, on); gl.Unlock
	END SetJournal;

	PROCEDURE SetSnapEveryX (k: Kind; n: INTEGER);
	(** Журнальный вид: снимок актора на Flush после n его писем (журнал
		короче, подъём быстрее); 0 — снимок только при выгрузке и Checkpoint.
		Пред: k # NIL — 20; n >= 0 — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(n >= 0, 21);
		k.snapEvery := n
	END SetSnapEveryX;

	PROCEDURE SetSnapEvery* (k: Kind; n: INTEGER);
	(** Как SetSnapEveryX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; SetSnapEveryX(k, n); gl.Unlock
	END SetSnapEvery;

	PROCEDURE SetBatchLimitX (bytes: INTEGER);
	(** Пачка, выросшая больше bytes, пишется сразу, не дожидаясь Flush.
		Пред: bytes >= 4096 — 20. *)
	BEGIN
		ASSERT(bytes >= 4096, 20);
		batchLimit := bytes
	END SetBatchLimitX;

	PROCEDURE SetBatchLimit* (bytes: INTEGER);
	(** Как SetBatchLimitX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; SetBatchLimitX(bytes); gl.Unlock
	END SetBatchLimit;

	PROCEDURE PendingX (): INTEGER;
	(** Пост: писем в несброшенной пачке. *)
	BEGIN
		RETURN bcount
	END PendingX;

	PROCEDURE Pending* (): INTEGER;
	(** Как PendingX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: INTEGER;
	BEGIN
		gl.Lock; res0 := PendingX(); gl.Unlock;
		RETURN res0
	END Pending;

	PROCEDURE Replaying* (): BOOLEAN;
	(** Пост: идёт Recover или проигрыш хвоста журнала при перезапуске
		(ActorV.Replaying) — обработчик получает письмо из журнала; Tell,
		Request и After этого модуля молчат. *)
	BEGIN
		RETURN replaying OR ActorV.Replaying()
	END Replaying;

	PROCEDURE FlushX (): BOOLEAN;
	(** Конец прохода: пачка — одной записью журнала (стойкой), затем снимки
		актором, которым пора (SetSnapEvery), и отложенные выгрузки
		(Passivate(self)) — с номером этой записи. Звать после ActorV.Run.
		Пред: не из обработчика — 20.
		Пост: TRUE — письма, разобранные до вызова, переживут падение
		процесса; FALSE — журнал или хранилище отказали (lastRes), пачка
		остаётся и уйдёт следующим Flush. *)
		VAR j, kid, i, gen, p: INTEGER; d: DE; k: Kind; sd: Side; r: ActorV.Ref; fl: SET; okf: BOOLEAN;
	BEGIN
		ASSERT(~ActorV.Running(), 20);
		IF ~FlushLog() THEN RETURN FALSE END;
		okf := TRUE;
		FOR j := 0 TO nDue - 1 DO
			d := S.VAL(DE, due + j * dueBytes); kid := d.kid; i := d.i; gen := d.gen;
			k := kinds[kid]; sd := SideOf(k, i);
			IF sd.gen = gen THEN
				fl := BITS(sd.flags); sd.flags := ORD(fl - {fDue, fSnap, fPass});
				RefOf(k, i, gen, r);
				IF ActorV.Alive(r) THEN
					IF (fPass IN fl) & (ActorV.Mailbox(r) = 0) THEN
						IF TFind(k, sd.key, p) & (TAt(k, p).i = i) & ~PassivateAt(k, p, FALSE) & ~Busy() THEN okf := FALSE END
					ELSE
						IF fPass IN fl THEN sd.flags := ORD(BITS(sd.flags) + {fPass}) END;	(* ящик не пуст: после письма *)
						IF (fSnap IN fl) & ~Save(k, sd.key, r, FALSE, FALSE, -1) & ~Busy() THEN okf := FALSE END
					END
				END
			END
		END;
		nDue := 0;
		RETURN okf
	END FlushX;

	PROCEDURE Flush* (): BOOLEAN;
	(** Как FlushX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		LockAll; res0 := FlushX(); UnlockAll;
		RETURN res0
	END Flush;

	PROCEDURE FindKind (IN name: ARRAY OF CHAR): Kind;
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO nKinds - 1 DO IF kinds[i].name^ = name THEN RETURN kinds[i] END END;
		RETURN NIL
	END FindKind;

	PROCEDURE FindType (IN full: ARRAY OF CHAR): Kernel.Type;
	(* "Модуль.Тип" -> описатель письма или NIL *)
		VAR mn, tn: Kernel.Name; i, j, dot: INTEGER; m: Kernel.Module; t: Kernel.Type;
	BEGIN
		dot := -1; i := 0; WHILE full[i] # 0X DO IF full[i] = "." THEN dot := i END; INC(i) END;
		IF (dot <= 0) OR (dot >= LEN(mn)) OR (i - dot >= LEN(tn)) THEN RETURN NIL END;
		FOR j := 0 TO dot - 1 DO mn[j] := full[j] END; mn[dot] := 0X;
		j := 0; i := dot + 1; WHILE full[i] # 0X DO tn[j] := full[i]; INC(i); INC(j) END; tn[j] := 0X;
		m := Kernel.ThisMod(mn); IF m = NIL THEN RETURN NIL END;
		t := Kernel.ThisType(m, tn);
		IF (t = NIL) OR (Kernel.LevelOf(t) < 1) OR (t.base[0] # msgBase) OR (t.size > ActorV.maxMsg) THEN RETURN NIL END;
		RETURN t
	END FindType;

	PROCEDURE GetName (a: S.ADDRESS; n: INTEGER; OUT s: ARRAY OF CHAR);
		VAR i: INTEGER; c: CHAR;
	BEGIN
		i := 0;
		WHILE (i < n DIV 2) & (i < LEN(s) - 1) DO S.GET(a + 2 * i, c); s[i] := c; INC(i) END;
		s[i] := 0X
	END GetName;

	PROCEDURE (r: Replayer) Batch (seq: LONGINT; IN b: ARRAY OF BYTE; len: INTEGER): BOOLEAN;
		VAR pos, kt, n, ki, ti, cnt: INTEGER; key: LONGINT; a: S.ADDRESS; k: Kind; t: Kernel.Type;
			ref: ActorV.Ref; sd: Side; full: ARRAY 2 * Kernel.nameLen OF CHAR; snap: LONGINT; magic: INTEGER;
	BEGIN
		IF len < bHead THEN INC(lost); RETURN TRUE END;
		a := S.ADR(b[0]); S.GET(a, magic);
		IF magic # batchMagic THEN INC(lost); RETURN TRUE END;
		FOR ki := 0 TO LEN(r.kinds) - 1 DO r.kinds[ki] := NIL END;
		FOR ti := 0 TO LEN(r.types) - 1 DO r.types[ti] := NIL END;
		pos := bHead;
		WHILE pos + recHead <= len DO
			S.GET(a + pos, key); S.GET(a + pos + 8, kt); S.GET(a + pos + 12, n);
			IF (n < 0) OR (n > len - pos - recHead) OR (kt < 0) THEN INC(lost); pos := len	(* испорчена: остаток пачки; без pos + recHead + n: переполнение *)
			ELSE
				ki := kt DIV 65536; ti := kt MOD 65536;
				IF ki = 0 THEN
					GetName(a + pos + recHead, n, full);
					IF (kt = opKind) & (key > 0) & (key < LEN(r.kinds)) THEN r.kinds[key] := FindKind(full)
					ELSIF (kt = opType) & (key > 0) & (key < LEN(r.types)) THEN r.types[key] := FindType(full)
					END
				ELSIF r.tail THEN
					IF (ki < LEN(r.kinds)) & (ti < LEN(r.types)) & (r.kinds[ki] = r.tk) & (key = r.tkey) & (seq > r.tsnap) THEN
						t := r.types[ti];
						IF (t = NIL) OR (n > t.size) THEN INC(lost)
						ELSE
							Zero(rscr, t.size); IF n > 0 THEN S.MOVE(a + pos + recHead, rscr, n) END;
							ActorV.Replay(r.tself, S.THISRECORD(rscr, S.VAL(S.ADDRESS, t))); INC(tailed)
						END
					END
				ELSE
					IF (ki < LEN(r.kinds)) & (ti < LEN(r.types)) THEN k := r.kinds[ki]; t := r.types[ti] ELSE k := NIL; t := NIL END;
					IF (k = NIL) OR (t = NIL) OR (n > t.size) OR ~Locate(k, key, ref) THEN INC(lost)
					ELSE
						sd := SideOf(k, ref.i); snap := sd.snap;
						IF (seq <= snap) & ~(mutReplayAll IN mutations) THEN INC(skipped)
						ELSE
							Zero(rscr, t.size); IF n > 0 THEN S.MOVE(a + pos + recHead, rscr, n) END;
							IF ActorV.Tell(ref, S.THISRECORD(rscr, S.VAL(S.ADDRESS, t))) THEN INC(replayed) ELSE INC(lost) END
						END
					END
				END;
				pos := pos + recHead + (n + 3) DIV 4 * 4
			END
		END;
		IF ~r.tail THEN
			IF seq > lastSeq THEN lastSeq := seq END;
			cnt := DrainLoose()
		END;
		RETURN TRUE
	END Batch;

	PROCEDURE ReplayTail (k: Kind; IN self: ActorV.Ref; sd: Side);
	(* Перезапуск журнального актора: после снимка — его письма из журнала с
	   номером записи больше номера снимка, затем из несброшенной пачки, по
	   порядку, прямо в обработчик (ActorV.Replay: Tell и Request молчат,
	   в пачку не пишется). Журнал читается целиком (после Trim) — цена
	   перезапуска; Checkpoint её ограничивает. *)
	BEGIN
		IF tailer = NIL THEN NEW(tailer); tailer.tail := TRUE END;
		tailer.tk := k; tailer.tkey := sd.key; tailer.tsnap := sd.snap; tailer.tself := self;
		INC(tails);
		IF ~log.Read(tailer) THEN INC(tailFailures); lastRes := logFailed END;
		IF (bn > bHead) & (sd.gen = self.gen) THEN
			S.PUT(S.ADR(bb[0]), batchMagic); S.PUT(S.ADR(bb[4]), bcount);
			IF tailer.Batch(lastSeq + 1, bb^, bn) THEN END
		END
	END ReplayTail;

	PROCEDURE ReadPendingX (r: LogReader): BOOLEAN;
	(** Несброшенная пачка (письма, разобранные после последнего Flush) —
		приёмнику r одной записью с номером lastSeq + 1, в формате записи
		журнала; пустая пачка — r не зовётся. Нужна тому, кто читает журнал
		до «сейчас» (догоняющий подписчик потока, ActorVStream). Пред: r # NIL — 20.
		Пост: TRUE (ответ r.Batch — «читать дальше» — не нужен: запись одна). *)
		VAR go: BOOLEAN;
	BEGIN
		ASSERT(r # NIL, 20);
		IF (bb # NIL) & (bn > bHead) THEN
			S.PUT(S.ADR(bb[0]), batchMagic); S.PUT(S.ADR(bb[4]), bcount);
			go := r.Batch(lastSeq + 1, bb^, bn)
		END;
		RETURN TRUE
	END ReadPendingX;

	PROCEDURE ReadPending* (r: LogReader): BOOLEAN;
	(** Как ReadPendingX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		gl.Lock; res0 := ReadPendingX(r); gl.Unlock;
		RETURN res0
	END ReadPending;

	PROCEDURE RecoverX (OUT res: INTEGER);
	(** Подъём после падения процесса: записи журнала по порядку; письмо
		ключа из записи новее его снимка снова кладётся в ящик (актор
		поднимается из снимка), остальные пропускаются; после каждой записи
		— ActorV.Run. Пред: журнал задан — 20; не из обработчика — 21; пачка
		пуста — 22. Пост: res = ok или logFailed; счётчики replayed, skipped,
		lost; lastSeq — последняя запись. *)
	BEGIN
		ASSERT(log # NIL, 20); ASSERT(~ActorV.Running(), 21); ASSERT(bn <= bHead, 22);
		IF replayer = NIL THEN NEW(replayer) END;
		replaying := TRUE;
		IF log.Read(replayer) THEN res := ok ELSE res := logFailed; lastRes := logFailed END;
		replaying := FALSE
	END RecoverX;

	PROCEDURE Recover* (OUT res: INTEGER);
	(** Как RecoverX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		LockAll; RecoverX(res); UnlockAll
	END Recover;

	PROCEDURE CheckpointX (): BOOLEAN;
	(** Flush, снимки всех поднятых акторов журнальных видов, Sync и
		Compact их хранилищ (Compact решает сам, есть ли что убирать), затем Trim журнала до последней записи: подъём больше не
		читает старых записей. Пред: не из обработчика — 20.
		Пост: TRUE — всё сделано; FALSE — что-то отказало, журнал не тронут. *)
		VAR i, n, want, p: INTEGER; k: Kind; e: TE; okc: BOOLEAN;
	BEGIN
		ASSERT(~ActorV.Running(), 20);
		IF ~Flush() THEN RETURN FALSE END;
		IF mutTrimEarly IN mutations THEN RETURN log.Trim(lastSeq) END;
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF Journaled(k) & (k.store # NIL) THEN
				want := 0; p := 0; WHILE TWalk(k, p) DO e := TAt(k, p); IF e.gen # 0 THEN INC(want) END; INC(p) END;
				n := SaveAll(k);
				StLock(k); okc := (n >= want) & k.store.Sync() & k.store.Compact(); StUnlock(k);
				IF ~okc THEN RETURN FALSE END
			END
		END;
		RETURN log.Trim(lastSeq)
	END CheckpointX;

	PROCEDURE Checkpoint* (): BOOLEAN;
	(** Как CheckpointX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		LockAll; res0 := CheckpointX(); UnlockAll;
		RETURN res0
	END Checkpoint;

	PROCEDURE AbandonX;
	(** Как после падения процесса, без снимков: несброшенная пачка и
		отложенные снимки теряются, поднятые акторы журнальных видов
		останавливаются и забываются. Для проверки подъёма (Recover).
		Пред: не из обработчика — 20. *)
		VAR i, j, p, gen, cnt: INTEGER; k: Kind; sd: Side; r: ActorV.Ref;
	BEGIN
		ASSERT(~ActorV.Running(), 20);
		bn := bHead; bcount := 0; INC(bno); nbk := 0; nbt := 0; lastT := 0; nDue := 0;
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF Journaled(k) THEN
				FOR j := 0 TO MIN(k.vk.hi, k.nside * chunkCells) - 1 DO
					sd := SideOf(k, j); gen := sd.gen;
					IF gen # 0 THEN
						RefOf(k, j, gen, r);
						IF TFind(k, sd.key, p) & (TAt(k, p).i = j) THEN TRemove(k, p) END;
						sd.gen := 0; sd.flags := 0;
						IF ActorV.Stop(r) THEN END
					END
				END
			END
		END;
		cnt := DrainLoose()
	END AbandonX;

	PROCEDURE Abandon* ;
	(** Как AbandonX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		LockAll; AbandonX(); UnlockAll
	END Abandon;

	(* --- сеть: маршрутизатор, виды по имени, переезд (шаг 5, ADR 0049) ------------- *)

	PROCEDURE SetRouterX (r: Router);
	(** Маршрутизатор узла кластера; NIL — один узел (все ключи здесь).
		Tell чужому ключу уходит r.Forward; Request и Ask чужому ключу —
		отказ remote. Проигрыш журнала (Recover) маршрутизатор не спрашивает. *)
	BEGIN
		router := r
	END SetRouterX;

	PROCEDURE SetRouter* (r: Router);
	(** Как SetRouterX, под замком gl.Lock (режим нитей, ADR 0079). *)
	BEGIN
		gl.Lock; SetRouterX(r); gl.Unlock
	END SetRouter;

	PROCEDURE Local* (IN id: Id): BOOLEAN;
	(** Пост: ключ id живёт на этом узле (маршрутизатора нет или он так
		решил). Без выделений. *)
	BEGIN
		RETURN (router = NIL) OR router.Here(id)
	END Local;

	PROCEDURE KindCount* (): INTEGER;
	(** Пост: видов зарегистрировано; номера видов — 1 .. KindCount(). *)
	BEGIN
		RETURN nKinds - 1
	END KindCount;

	PROCEDURE KindAt* (no: INTEGER): Kind;
	(** Пост: вид с номером no (Id.kind) или NIL. *)
	BEGIN
		IF (no > 0) & (no < nKinds) THEN RETURN kinds[no] END;
		RETURN NIL
	END KindAt;

	PROCEDURE KindName* (k: Kind; OUT name: ARRAY OF CHAR);
	(** Пред: k # NIL — 20. *)
	BEGIN
		ASSERT(k # NIL, 20);
		name := k.name$
	END KindName;

	PROCEDURE ThisKind* (IN name: ARRAY OF CHAR): Kind;
	(** Пост: вид с именем name или NIL. *)
	BEGIN
		RETURN FindKind(name)
	END ThisKind;

	PROCEDURE StateLayout* (k: Kind): INTEGER;
	(** Пост: отпечаток раскладки сохраняемой части (ActorV.Layout) — узлы
		сверяют его в рукопожатии. Пред: k # NIL — 20. *)
	BEGIN
		ASSERT(k # NIL, 20);
		RETURN ActorV.Layout(k.typ)
	END StateLayout;

	PROCEDURE NextActiveX (k: Kind; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(** Обход поднятых ключей вида (начать с pos = 0). Пока идёт обход,
		подъём и выгрузка его ломают: ключи сначала собирают, потом
		переносят. Пред: k # NIL — 20. *)
		VAR e: TE;
	BEGIN
		ASSERT(k # NIL, 20);
		key := 0;
		WHILE TWalk(k, pos) DO
			e := TAt(k, pos); INC(pos);
			IF e.gen # 0 THEN key := e.key; RETURN TRUE END
		END;
		RETURN FALSE
	END NextActiveX;

	PROCEDURE NextActive* (k: Kind; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(** Как NextActiveX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		LockAll; res0 := NextActiveX(k, pos, key); UnlockAll;
		RETURN res0
	END NextActive;

	PROCEDURE CountActive* (k: Kind): INTEGER;
	(** Число поднятых ключей вида: один обход под одним замком gl.Lock и шардов (NextActive берёт их на каждый ключ — на
		сотнях тысяч ключей в режиме нитей это сотни миллисекунд; ADR 0148). Пред: k # NIL — 20. *)
		VAR pos, n: INTEGER; key: LONGINT;
	BEGIN
		ASSERT(k # NIL, 20);
		pos := 0; n := 0;
		LockAll; WHILE NextActiveX(k, pos, key) DO INC(n) END; UnlockAll;
		RETURN n
	END CountActive;

	PROCEDURE NextStoredX (k: Kind; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(** Обход ключей вида со снимком в хранилище (Store.Next); вид без
		хранилища — FALSE. Пред: k # NIL — 20. *)
		VAR res0: BOOLEAN;
	BEGIN
		ASSERT(k # NIL, 20);
		key := 0;
		IF k.store = NIL THEN RETURN FALSE END;
		StLock(k); res0 := k.store.Next(k.kindNo, pos, key); StUnlock(k);
		RETURN res0
	END NextStoredX;

	PROCEDURE NextStored* (k: Kind; VAR pos: INTEGER; OUT key: LONGINT): BOOLEAN;
	(** Как NextStoredX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		gl.Lock; res0 := NextStoredX(k, pos, key); gl.Unlock;
		RETURN res0
	END NextStored;

	PROCEDURE TakeOutX (bi: INTEGER; k: Kind; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len, version: INTEGER): BOOLEAN;
	(** Переезд: ключ уходит с узла. Поднятый актор выгружается (снимок,
		журнальный вид — после пачки), байты снимка (без заголовка)
		копируются в b, запись хранилища удаляется.
		Пред: k # NIL — 20; не из обработчика — 21.
		Пост: TRUE — len байт состояния версии version в b; FALSE — снимка
		нет (вид без хранилища: актор просто забыт; ключ не поднимался),
		снимок чужой или b мало (lastRes): ключ остаётся как был. *)
		VAR p: INTEGER; got: BOOLEAN; n, typeNo, size: INTEGER;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(~ActorV.Running(), 21);
		len := 0; version := 0;
		IF TFind(k, key, p) & ~PassivateAt(k, p, FALSE) & (k.store # NIL) THEN RETURN FALSE END;
		Read(k, bi, key, got, n);
		IF ~got THEN RETURN FALSE END;
		IF n < snapHead THEN lastRes := alien; RETURN FALSE END;
		S.GET(S.ADR(bufs[bi][0]), typeNo); S.GET(S.ADR(bufs[bi][0]) + 4, version); S.GET(S.ADR(bufs[bi][0]) + 8, size);
		IF (typeNo # k.typeNo) OR (size # n - snapHead) THEN lastRes := alien; RETURN FALSE END;
		IF size > LEN(b) THEN lastRes := noMemory; RETURN FALSE END;
		IF size > 0 THEN S.MOVE(S.ADR(bufs[bi][snapHead]), S.ADR(b[0]), size) END;
		len := size;
		IF ~(mutKeepMoved IN mutations) THEN StLock(k); k.store.Delete(k.kindNo, key); StUnlock(k) END;
		RETURN TRUE
	END TakeOutX;

	PROCEDURE TakeOut* (k: Kind; key: LONGINT; VAR b: ARRAY OF BYTE; OUT len, version: INTEGER): BOOLEAN;
	(** Как TakeOutX, под замком шарда ключа (режим нитей, ADR 0079). *)
		VAR res0, g: BOOLEAN; bi: INTEGER;
	BEGIN
		g := KeyEnter(k, key); bi := BufLock(); res0 := TakeOutX(bi, k, key, b, len, version); BufUnlock(bi); KeyLeave(g, key);
		RETURN res0
	END TakeOut;

	PROCEDURE PutInX (bi: INTEGER; k: Kind; key: LONGINT; IN b: ARRAY OF BYTE; len, version: INTEGER): BOOLEAN;
	(** Переезд: снимок ключа, пришедший с другого узла, — в хранилище;
		следующее письмо поднимет актора из него. Номер записи журнала в
		заголовке — последний стойкий (lastSeq): прежние записи этого ключа в
		журнале узла при проигрыше не повторяются.
		Пред: k # NIL — 20; 0 <= len <= LEN(b) — 21; не из обработчика — 22.
		Пост: TRUE — снимок записан (поднятый здесь актор с тем же ключом
		сначала выгружен и заменён); FALSE — нет хранилища (вид без журнала)
		или хранилище отказало (lastRes). *)
		VAR p: INTEGER; okp: BOOLEAN;
	BEGIN
		ASSERT(k # NIL, 20); ASSERT((len >= 0) & (len <= LEN(b)), 21); ASSERT(~ActorV.Running(), 22);
		IF k.store = NIL THEN lastRes := storeFailed; RETURN FALSE END;
		IF TFind(k, key, p) & ~PassivateAt(k, p, FALSE) THEN RETURN FALSE END;
		IF snapHead + len > LEN(bufs[bi]) THEN lastRes := alien; RETURN FALSE END;
		HeadPut(bi, k.typeNo, version, len, lastSeq);
		IF len > 0 THEN S.MOVE(S.ADR(b[0]), S.ADR(bufs[bi][snapHead]), len) END;
		StLock(k); okp := k.store.Put(k.kindNo, key, bufs[bi]^, snapHead + len); StUnlock(k);
		IF ~okp THEN lastRes := storeFailed; RETURN FALSE END;
		RETURN TRUE
	END PutInX;

	PROCEDURE PutIn* (k: Kind; key: LONGINT; IN b: ARRAY OF BYTE; len, version: INTEGER): BOOLEAN;
	(** Как PutInX, под замком шарда ключа (режим нитей, ADR 0079). *)
		VAR res0, g: BOOLEAN; bi: INTEGER;
	BEGIN
		g := KeyEnter(k, key); bi := BufLock(); res0 := PutInX(bi, k, key, b, len, version); BufUnlock(bi); KeyLeave(g, key);
		RETURN res0
	END PutIn;

	(* --- After: таймер виртуальному актору (переживает выгрузку) -------------------- *)

	PROCEDURE (IN e: Envelope) Used (): INTEGER;
	BEGIN
		RETURN 32 + e.len
	END Used;

	PROCEDURE (VAR s: Relay) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR a: S.ADDRESS; t: Kernel.Type;
	BEGIN
		gl.Lock;
		WITH m: Envelope DO
			a := 0; S.GET(S.ADR(m.typ), a); t := S.VAL(Kernel.Type, a);
			Zero(escr, t.size); IF m.len > 0 THEN S.MOVE(S.ADR(m.buf[0]), escr, m.len) END;
			IF Tell(m.to, S.THISRECORD(escr, a)) THEN INC(timerLetters) ELSE INC(timerLost) END
		ELSE
		END;
		gl.Unlock
	END Receive;

	PROCEDURE AfterX (IN to: Id; ms: INTEGER; IN m: ActorV.Msg; OUT tid: INTEGER): BOOLEAN;
	(** Через ms мс копия m придёт виртуальному актору to обычным письмом
		(Tell): выгруженный к сроку актор поднимается, а не теряет письмо.
		Таймер живёт в памяти процесса (ActorV.After местному посреднику с
		конвертом: адрес и занятая часть письма); перезапуск процесса его не
		переживает — для этого напоминания ActorVRemind. Снять — ActorV.Cancel(tid).
		На проигрыше (Replaying) таймер не ставится: TRUE, tid = 0.
		Пред: to — адрес зарегистрированного вида — 20.
		Пост: TRUE — таймер tid > 0 заведён; FALSE — письмо больше конверта
		или ActorV отказал (lastRes = refused, причина — ActorV.lastRes). *)
		VAR k: Kind; r, none: ActorV.Ref; len: INTEGER; t: Kernel.Type;
	BEGIN
		tid := 0; k := KindOf(to); ASSERT(k # NIL, 20);
		IF (replaying OR ActorV.Replaying()) & ~(mutNoReplayMute IN mutations) THEN INC(muted); RETURN TRUE END;
		IF mutAfterDirect IN mutations THEN
			IF ~Locate(k, to.key, r) THEN RETURN FALSE END;
			IF ~ActorV.After(r, ms, m, tid) THEN lastRes := refused; RETURN FALSE END;
			RETURN TRUE
		END;
		t := Kernel.TypeOf(m);
		IF t.size > LEN(env.buf) THEN lastRes := refused; RETURN FALSE END;
		IF ~ActorV.Pack(m, env.buf, 0, len) THEN lastRes := refused; RETURN FALSE END;
		env.to := to; env.typ := 0; S.PUT(S.ADR(env.typ), S.VAL(S.ADDRESS, t)); env.len := len; env.pad := 0;
		IF ~ActorV.Alive(relay) THEN
			ActorV.Clear(none);
			IF ~ActorV.Spawn(relayKind, none, relay) THEN lastRes := refused; RETURN FALSE END
		END;
		IF ~ActorV.After(relay, ms, env, tid) THEN lastRes := refused; RETURN FALSE END;
		RETURN TRUE
	END AfterX;

	PROCEDURE After* (IN to: Id; ms: INTEGER; IN m: ActorV.Msg; OUT tid: INTEGER): BOOLEAN;
	(** Как AfterX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		gl.Lock; res0 := AfterX(to, ms, m, tid); gl.Unlock;
		RETURN res0
	END After;

	(* --- Ask: ожидание ответа вне Run ------------------------------------------------- *)

	PROCEDURE (VAR s: AskBox) Receive (IN self: ActorV.Ref; IN m: ActorV.Msg);
		VAR t: Kernel.Type; id: INTEGER;
	BEGIN
		IF m IS ActorV.Started THEN RETURN END;
		gl.Lock;
		IF s.phase = 1 THEN
			IF ActorV.Request(s.to, m, s.ms, id) THEN s.id := id; s.phase := 2 ELSE s.phase := 3 END
		ELSIF s.phase = 2 THEN
			WITH m: ActorV.Timeout DO
				IF m.id = s.id THEN s.timedOut := 1; s.phase := 3 END
			ELSE
				IF ActorV.RequestId(m) = s.id THEN
					t := Kernel.TypeOf(m); s.typ := S.VAL(S.ADDRESS, t); s.len := t.size;
					S.MOVE(S.ADR(m), S.ADR(s.buf), t.size); s.phase := 3
				END
			END
		END;
		gl.Unlock
	END Receive;

	PROCEDURE (VAR v: AskSet) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: AskBox DO s.phase := 1; s.to := v.to; s.ms := v.ms; s.id := 0; s.timedOut := 0; s.typ := 0; s.len := 0 END
	END Do;

	PROCEDURE (VAR v: AskGet) Do (IN self: ActorV.Ref; VAR s: ActorV.State);
	BEGIN
		WITH s: AskBox DO
			v.phase := s.phase; v.timedOut := s.timedOut; v.typ := s.typ; v.len := s.len;
			IF (v.dst # 0) & (s.phase = 3) & (s.len > 0) THEN S.MOVE(S.ADR(s.buf), v.dst, s.len) END
		END
	END Do;

	PROCEDURE AskX (IN to: Id; IN q: ActorV.Msg; timeoutMs: INTEGER; VAR answer: ActorV.Msg): BOOLEAN;
	(** Вопрос с ожиданием — только вне Run (из программы, команды, теста):
		q уходит запросом, Ask разбирает письма (ActorV.Run), пока не придёт
		ответ или тайм-аут. Ответ копируется в answer, если тип тот же.
		Пред: вызов не из обработчика — трап askInHandler; to — адрес
		зарегистрированного вида — 20.
		Пост: TRUE — answer — ответ; FALSE — lastRes: askTimeout,
		wrongAnswer, alien, noMemory, refused. *)
		VAR k: Kind; r, none: ActorV.Ref; set: AskSet; get: AskGet; n: INTEGER; ok: BOOLEAN;
	BEGIN
		IF ActorV.Running() & ~(mutNoAskTrap IN mutations) THEN HALT(askInHandler) END;
		IF ActorV.Running() THEN lastRes := refused; RETURN FALSE END;
		k := KindOf(to); ASSERT(k # NIL, 20);
		IF (router # NIL) & ~router.Here(to) THEN lastRes := remote; RETURN FALSE END;
		IF ~ActorV.Alive(asker) THEN
			ActorV.Clear(none);
			IF ~ActorV.Spawn(askKind, none, asker) THEN lastRes := refused; RETURN FALSE END
		END;
		IF ~Locate(k, to.key, r) THEN RETURN FALSE END;
		set.to := r; set.ms := timeoutMs;
		ok := ActorV.With(asker, set);
		IF ~ActorV.Tell(asker, q) THEN lastRes := refused; RETURN FALSE END;
		get.dst := 0;
		REPEAT n := DrainLoose(); get.phase := 0; ok := ActorV.With(asker, get) UNTIL ~ok OR (get.phase = 3);
		IF ~ok THEN lastRes := refused; RETURN FALSE END;
		IF get.timedOut # 0 THEN lastRes := askTimeout; RETURN FALSE END;
		IF get.typ = 0 THEN lastRes := refused; RETURN FALSE END;
		IF get.typ # S.VAL(S.ADDRESS, Kernel.TypeOf(answer)) THEN lastRes := wrongAnswer; RETURN FALSE END;
		get.dst := S.ADR(answer); ok := ActorV.With(asker, get);
		RETURN TRUE
	END AskX;

	PROCEDURE Ask* (IN to: Id; IN q: ActorV.Msg; timeoutMs: INTEGER; VAR answer: ActorV.Msg): BOOLEAN;
	(** Как AskX, под замком gl.Lock (режим нитей, ADR 0079). *)
		VAR res0: BOOLEAN;
	BEGIN
		gl.Lock; res0 := AskX(to, q, timeoutMs, answer); gl.Unlock;
		RETURN res0
	END Ask;

	PROCEDURE Init;
		VAR res: INTEGER;
	BEGIN
		ActorV.OnTrap(DropLocks);
		NEW(kinds, 8); nKinds := 1; NEW(byV, 16);
		NEW(bb, 65536); bn := bHead; batchLimit := 100000H;
		msgBase := Kernel.TypeOf(startedSample).base[0];
		rscr := Map(Pages(ActorV.maxMsg, 1)); ASSERT(rscr # 0, 101);
		ActorV.RegisterKind(askSample, askKind, res); ASSERT(res = ActorV.ok, 100);
		ActorV.RegisterKind(relaySample, relayKind, res); ASSERT(res = ActorV.ok, 100);
		escr := Map(Pages(ActorV.maxMsg, 1)); ASSERT(escr # 0, 101);
		Kernel.AddUnloadGuard(ModuleInUse)
	END Init;

BEGIN
	Init
CLOSE
	Kernel.RemoveUnloadGuard(ModuleInUse)
END ActorVGrain.
