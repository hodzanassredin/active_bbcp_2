MODULE ActorV;
(** Интерфейс одобрен владельцем 03.12.2026.

	Ядро местных акторов без выделений на горячем пути (docs/vactors-plan.md,
	шаг 2). Письмо — запись пользователя без указателей (расширение Msg);
	Tell копирует её байты в блок из пула по классам размеров вне кучи
	(mmap), Receive получает письмо VAR-параметром прямо в блоке
	(SYSTEM.THISRECORD), тип узнаётся охраной WITH. Адрес (Ref) — четыре
	числа. Состояние актора — запись пользователя (расширение State); вид
	(Kind) хранит состояния без указателей вне кучи, с указателями — в
	массивах кучи того же типа (выбор по описателю типа, ptroffs). Весь
	небезопасный код подсистемы — в этом модуле: модуль пользователя SYSTEM
	не импортирует.

	Исполнителей два. Последовательный (по умолчанию): нить одна, вытеснения
	нет, исполнитель — тот, кто зовёт Run (или действие Services после
	Attach). Многонитевой (ADR 0079): StartWorkers(n) запускает n рабочих
	нитей ОС, у каждой своя очередь готовых акторов и кража работы; актор
	исполняется не больше чем на одной нити сразу; ящики — MPSC без замков;
	Run и Attach в этом режиме — трап; письмо заказывает Tell с любой нити.
	Платформа (память, нити, замки, откат после трапа) — ActorVOs (Linux, Windows; ADR 0085).

	Память:
	- блок = заголовок (BlockHead, 32 байта: связь, номер типа письма,
	  использованная длина, номер запроса, отправитель) + запись письма;
	  классы 64 .. 4096 байт, блоки режутся из участков по 1 МБ, номер блока
	  = участок * 16384 + место; номер 0 — «нет блока»; свободные блоки
	  каждого класса связаны списком; участки системе не возвращаются;
	- ячейки актора лежат кусками по 4096: заголовок ячейки (Cell, 40 байт)
	  в куске заголовков вне кучи, состояние — в куске состояний (вне кучи
	  или массив кучи). Куски не переезжают никогда: адрес состояния,
	  отданный в Receive, действует, пока ячейка не освобождена;
	- редкие поля актора (родитель, предел ящика, отказы, наблюдатели,
	  дети, аргумент создания, отложенные письма) — в блоке расширения
	  (ext, 64 байта), он берётся при первой нужде.

	Инварианты:
	- ячейка i < hi занята <=> её gen нечётно; Ref хранит gen; освобождение
	  прибавляет к gen единицу, поэтому старый адрес не совпадает с новым
	  жильцом;
	- занятая ячейка со stopping в flags ещё не освобождена, но письма ей
	  не принимаются (Alive = FALSE); освобождает её только исполнитель,
	  после письма Stopping;
	- hold ячейки — число её выдач наружу (Receive, With); освобождённая
	  ячейка с держателями в список свободных не входит: метка freedBit в hold ставится Finish одним Xadd со счётом, и ровно
	  тот, кто видит (метка, 0), кладёт её (Finish, Release, Requeue); тот же приём, что в ActorDense 2bdb3e60;
	- в очереди готовых ячейка не больше одного раза (флаг fReady); ячейка
	  с письмами либо в очереди готовых, либо её разбирает исполнитель;
	- count = числу блоков в цепочке писем mh .. mt; служебная цепочка
	  sh .. st разбирается раньше писем;
	- блок принадлежит ровно одному владельцу: свободный список, цепочка
	  писем, служебная, отложенных, таймер, аргумент или текущее письмо.

	Сборщик: поля, смотрящие вне кучи, — числа и S.ADDRESS; таблицы кусков
	(Addrs) — массивы чисел. Сборщик обходит только массивы состояний видов
	с указателями. *)

	IMPORT S := SYSTEM, Kernel, Services, Loop, VOs := ActorVOs, Os;

	CONST
		freedBit = 10000000H;	(* в hold: ячейка освобождена (Finish); младшие биты — держатели *)
		(** результаты: res у RegisterMsg, RegisterKind, lastRes после отказа *)
		ok* = 0;
		hasPointers* = 1;	(** в типе письма указатель *)
		notPortable* = 2;	(** раскладка i386 и amd64 расходится или в записи процедура *)
		tooBig* = 3;	(** письмо больше наибольшего блока *)
		noMemory* = 4;	(** система не дала памяти *)
		deadActor* = 5;	(** адресат не жив или останавливается *)
		mailboxFull* = 6;	(** ящик адресата полон (capacity) *)
		lateReply* = 7;	(** причина DeadLetter: ответ пришёл после тайм-аута запроса *)
		remoteLost* = 8;	(** причина DeadLetter: письмо другому узлу не ушло (Undelivered из сети) *)
		(** результаты Swap и RegisterKindByName (горячая замена, ADR 0110) *)
		swapBusy* = 9;	(** обработчик ячейки вида не закончил письмо в срок: замены нет *)
		swapModule* = 10;	(** модуль не загрузился, в нём нет типа с тем же именем, тип не расширяет State или имя модуля прежнее *)
		swapInUse* = 11;	(** прежний модуль импортируют или его типы у живых ячеек другого вида *)
		swapOldKept* = 12;	(** замена сделана, но прежний модуль не выгружен (Kernel.UnloadMod отказал) *)
		swapDesc* = 13;	(** в состоянии ссылка на прежний модуль или прежнее место состояния, которую нельзя пересвязать
			(где и что — swapRefOffs, swapRefKind; ADR 0113) *)
		swapShape* = 14;	(** массив в состоянии сменил число измерений (2 × 3 -> 6): элемент нельзя перенести по индексам
			(какое поле — swapShapeField; ADR 0166) *)
		(** swapRefKind: что за ссылка не пересвязалась *)
		refOldState* = 1;	(** адрес в прежнем месте состояния: поле удалено или сменило раскладку *)
		refOldType* = 2;	(** описатель типа прежнего модуля: тип безымянный, в новом модуле типа с тем же именем нет или раскладка другая *)
		refOldCode* = 3;	(** код, переменные или метаданные прежнего модуля (процедурная переменная и т. п.) *)

		(** стратегии надзора: что делать с ребёнком после трапа в Receive *)
		resume* = 1;	(** письмо потеряно, состояние как было *)
		restart* = 2;	(** состояние обнуляется, снова Started и аргумент создания *)
		stop* = 3;	(** актор останавливается *)
		escalate* = 4;	(** ребёнок останавливается, отказ переходит к родителю *)
		oneForAll* = 5;	(** перезапускаются отказавший и все его братья *)
		restForOne* = 6;	(** перезапускаются отказавший и братья, созданные после него *)

		(** порчи — только для тестов (mutation) *)
		mutStopNoWait* = 0;	(** Stop родителя не ждёт Stopping детей *)
		mutNoStopLimit* = 1;	(** ожидание детей без предела времени *)
		mutAllOnlyOne* = 2;	(** oneForAll перезапускает только отказавшего *)
		mutRestAll* = 3;	(** restForOne перезапускает и старших братьев *)
		mutNoBackoff* = 4;	(** перезапуск сразу, без задержки *)
		mutNoGrowth* = 5;	(** задержка не растёт *)
		mutNoReset* = 6;	(** задержка не сбрасывается после окна *)
		mutNoDeadLetter* = 7;	(** мёртвые письма не идут наблюдателю *)
		mutNoDeadLimit* = 8;	(** у писем DeadLetter нет предела частоты *)
		mutOneReason* = 9;	(** причина DeadLetter всегда deadActor *)
		mutBackoffDeliver* = 10;	(** письма разбираются и во время задержки перед перезапуском *)
		mutIgnoreFailed* = 11;	(** Failed не зовёт надзор *)
		mutKidsFirstLost* = 12;	(** Stopping родителю не приходит, когда дети кончились *)
		mutParNoSched* = 13;	(** многонитевой: письмо ставит актора в очередь без проверки sched — актор на двух нитях сразу *)
		mutParPlainPush* = 14;	(** многонитевой: письмо в ящик простой записью вместо Cas — письма теряются *)
		mutParNoInflight* = 15;	(** многонитевой: Finish не ждёт отправителей внутри Send — письмо уходит следующему жильцу *)
		mutParTrapDrop* = 17;	(** многонитевой: после трапа на нити надзор не зовётся (актор остаётся с прежним состоянием) *)
		mutParTrapNoDone* = 18;	(** многонитевой: письмо с трапом не засчитано разобранным — InFlight не доходит до нуля *)
		mutParBatchDrop* = 19;	(** многонитевой: пачка писем отправителя уходит в ящик одним письмом — остальные теряются *)
		mutProfNoDelay* = 20;	(** профиль: задержка письма не учитывается *)
		mutProfMailOne* = 21;	(** профиль: длина ящика при разборе всегда 1 *)
		mutProfNoHandler* = 22;	(** профиль: время в Receive не учитывается *)
		mutParFreePlain* = 23;	(** многонитевой: свободная ячейка кладётся в стек простой записью вместо Cas — ячейки теряются (hi растёт) *)
		mutParPopPlain* = 24;	(** многонитевой: ячейку выдают без замка fl и без Cas — две нити получают одну ячейку *)
		mutParFreeGen* = 25;	(** многонитевой: Requeue кладёт освобождённую ячейку по поколению, прочитанному после выхода из hold — две нити кладут одну ячейку дважды *)
		mutParExtNoFlush* = 26;	(** многонитевой: StopWorkers не возвращает запас блоков внешних нитей в общий список — BlocksInUse завышен *)
		mutParWakeStuck* = 27;	(** многонитевой: проснувшаяся нить не снимает wakePend — следующие письма не будят спящих (Quiesce не доходит) *)
		mutParSpinStuck* = 28;	(** многонитевой: нить, уходя спать, остаётся в spinners — письма не будят спящих *)
		mutParPlainCount* = 29;	(** AtomicAdd/AtomicInc простой записью вместо lock xadd — счёт теряется *)
		mutParStealDrop* = 16;	(** многонитевой: украденные акторы, кроме первого, теряются *)
		mutExtBatchLost* = 30;	(** пачка главной нити: публикация теряет вторую половину акторов — их письма не разбираются *)
		mutExtBatchNoWait* = 31;	(** пачка главной нити: Quiesce, Claim и Yield не публикуют её — ожидание своих же писем виснет *)
		(** порчи сверх MAX(SET) — элементы mutations2 (номер порчи n = 32 + элемент) *)
		mut2MainDupBlock* = 0;	(** 32: запас главной нити: взятые из обменного массива номера остаются в нём — блок выдаётся дважды *)
		mut2MainSpillLost* = 1;	(** 33: запас главной нити: излишек при переполнении не возвращается — блоки теряются (BlocksInUse растёт) *)
		mut2SwapNoQuiet* = 2;	(** 34: Swap не занимает ячейки и не ждёт обработчиков (нет тихой точки) *)
		mut2SwapByOffset* = 3;	(** 35: Swap переносит состояние байтами по смещению, а не полями по имени *)
		mut2NoUnloadGuard* = 4;	(** 36: сторож выгрузки молчит — модуль с живыми ячейками вида выгружается *)
		mut2NoHungWatch* = 5;	(** 37: сторож времени Receive молчит — зависший обработчик не замечен, нить не заменена *)
		mut2SwapNoRelink* = 6;	(** 38: Swap не пересвязывает описатели и адреса в состоянии (сторож их отвергает) *)
		mut2SwapNoRefGuard* = 7;	(** 39: Swap не проверяет, что в состоянии не осталось ссылок на прежний модуль *)
		mut2SwapSameNoRename* = 8;	(** 40: замена тем же именем не передаёт имя: новый модуль остаётся под временным (ADR 0115) *)
		mut2SwapSameNoRollback* = 9;	(** 41: отказ замены тем же именем не выгружает новый модуль под временным именем *)
		mut2SwapKindsFirst* = 10;	(** 42: SwapKinds заменяет только первый вид, прочие виды модуля не трогает (ADR 0117) *)
		mut2SwapArrWhole* = 11;	(** 43: массив записей другой раскладки и массив слов (указатели, процедуры) не переносятся по элементам — ноль (ADR 0117) *)
		mut2SwapRelinkOwnKind* = 12;	(** 44: пересвязка адреса видит только куски своего вида, не других видов SwapKinds (ADR 0142) *)
		mut2SwapDeadlinePerKind* = 13;	(** 45: срок тихой точки SwapKinds — на каждый вид заново, а не общий (ADR 0142) *)
		mut2SwapArrLinear* = 14;	(** 46: элемент многомерного массива в состоянии переносится по линейному номеру, а не по индексам измерений (ADR 0154) *)
		mut2SwapHoldersSkip* = 15;	(** 47: SwapKindsWith не пересвязывает адреса в состояниях видов-держателей другого модуля (ADR 0154) *)
		mut2KillDelivers* = 16;	(** 48: Kill не глушит Stopping — обработчик убитого актора выполняется (ADR 0161) *)
		mut2HungRealClock* = 17;	(** 49: сторож нитей под SetSimClock меряет Receive реальными часами (ADR 0161) *)
		mut2DeadRealClock* = 18;	(** 50: окно предела мёртвой почты под SetSimClock — по реальным часам (ADR 0161) *)
		mut2SwapShapeSkip* = 19;	(** 51: смена числа измерений массива в состоянии не отказывает — элементы по линейному номеру (ADR 0166) *)
		mut2ProfTypeAsKind* = 20;	(** 52: профиль по типу письма копится по номеру вида, а не типа (ADR 0198) *)
		nameDims = 8;	(* измерений в имени элемента для Migrate (поле[i][j]...); глубже — внутренние без индекса (ADR 0166) *)

		(* многонитевой исполнитель (ADR 0079) *)
		maxW* = 32;	(** наибольшее число рабочих нитей *)
		cacheMax = 128;	(* блоков одного класса в запасе нити; больше — половина в общий список *)
		refillN = 32;	(* блоков за один заход нити в общий список *)
		mCap = 256;
		genSpan = 800H; tsMax = 100000H; tsQuar = 1024;	(* номера таймеров: 11 бит поколения, до 2^20 слотов; карантин свободных *)
		prefetchAhead = 2;	(* блоков вперёд, которые главная нить забирает в кеш заранее *)	(* запас главной нити: блоков одного класса в массиве (без замка, без чтения блоков) *)
		xCap = 2048;	(* обменный массив класса: номера блоков, отданных рабочими нитями, для главной нити *)
		batchMax = 64;	(* писем одному получателю подряд, которые нить копит до одной записи в ящик *)
		stealMax = 16;	(* наибольшая кража, актором *)
		extBatchCap = 4096;	(* акторов в пачке главной нити; полная пачка публикуется сама (ADR 0094) *)
		cnt30 = 40000000H;	(* счётчики писем: по модулю 2^30 *)
		spinN = 400;	(* пустых оборотов нити до сна *)
		wBytes = 4096;

		(* профиль акторов (ADR 0086) *)
		pfKinds = 64;	(* видов в таблице профиля: номера от pfKinds - 1 считаются вместе *)
		pfRecBytes = 64;
		pfBytes = (maxW + 1) * pfKinds * pfRecBytes;	(* строка на рабочую нить и строка для Run *)
		pfTypes = 64;	(* типов писем в таблице профиля по типу: номера от pfTypes - 1 считаются вместе (ADR 0198) *)
		pfmBytes = (maxW + 1) * pfTypes * pfRecBytes;
		stampUnit = 64;	(* метка времени письма — в единицах по 64 нс, по модулю 2^32 (275 с) *)

		(** события отладочного крючка (SetDebugHook, ADR 0083) *)
		evSend* = 1;	(** письмо положено в ящик: to — адресат, from — отправитель, mtype — тип *)
		evRecv* = 2;	(** письмо разбирается: to — актор, from — отправитель, mtype — тип *)
		evDead* = 3;	(** мёртвое письмо: x — причина (deadActor, mailboxFull, lateReply, remoteLost) *)
		evTrap* = 4;	(** трап в Receive под надзором: to — актор, x — номер трапа *)

		(** биты Info.flags *)
		iReady* = 0; iRunning* = 1; iStopping* = 2; iWaitKids* = 3; iBackoff* = 4;
		iPending* = 5;	(** многонитевой: в ящик положено, нить ещё не приняла *)
		iSched* = 6;	(** многонитевой: актор в очереди готовых или у нити *)

		quantum* = 32;	(** писем одному актору подряд, потом очередь следующего *)
		sliceMs = 5;	(* порция исполнителя Services за один вход, мс; потом управление главному циклу (GTK, перерисовка) *)
		sliceBatch = 64;	(* писем между проверками часов внутри порции *)
		nearMs = 100;	(* срок ближе — исполнитель держит Loop.quantum минимальным (Hurry) *)
		maxMsg* = 4096 - 32;	(** наибольшая запись письма, байт *)

		headBytes = 32;
		nClasses = 7;	(* 64 .. 4096 *)
		slabBytes = 100000H;
		slabPlaces = 16384;
		chunkCells = 4096;
		cellBytes = 64;
		page = 4096;
		cancelTrap = 127;
		hungTrap* = 126;	(** отказ актора, чей Receive превысил срок SetReceiveLimit (ADR 0112) *)

		(* флаги ячейки *)
		fReady = 0; fRunning = 1; fStopping = 2;
		fWaitKids = 3;	(* остановлен, ждёт Stopping детей: свои письма не разбирает *)
		fBackoff = 4;	(* ждёт перезапуска (задержка): писем не разбирает *)
		fKilled = 5;	(* остановлен Kill: обработчик Stopping не выполняется (ADR 0161) *)
		ms30 = 40000000H;	(* мс по модулю 2^30: разность верна в окне до 12 суток *)

		(* виды слотов таймера *)
		sFree = 0; sTimer = 1; sRequest = 2; sStopWait = 3; sRestart = 4;

	TYPE
		RLock* = RECORD	(** Рекурсивный спин-замок надстроек (ADR 0079): свой на вид, шард, напоминания. Нулевое значение — свободен. *)
			w, depth: INTEGER; owner: S.ADDRESS;
			pad: ARRAY 12 OF INTEGER	(* до 64 байт: замки шардов лежат массивом, и каждому — своя строка кеша *)
		END;
		TrapHook* = PROCEDURE;
		(** Адрес актора: узел (0 — этот процесс), вид, ячейка, поколение.
			Запись из нулей не адресует никого. *)
		Ref* = RECORD
			node-, kind-, i-, gen-: INTEGER
		END;

		(** Письмо. Расширение — запись без указателей, раскладка которой
			одинакова на i386 и amd64. *)
		Msg* = ABSTRACT RECORD END;

		(** Служебные письма: приходят в Receive как обычные. *)
		Started* = RECORD (Msg) END;	(** первое письмо актора и после перезапуска *)
		Stopping* = RECORD (Msg) END;	(** последнее письмо: после него ячейка освобождается *)
		Terminated* = RECORD (Msg) who-: Ref END;	(** наблюдаемый актор кончился *)
		Timeout* = RECORD (Msg) id-: INTEGER END;	(** запрос id остался без ответа в срок *)
		(** Мёртвое письмо (SetDeadLetters): адресат to, отправитель from, тип
			письма — номер в словаре типов (TypeName), причина — deadActor,
			mailboxFull, lateReply, remoteLost. *)
		DeadLetter* = RECORD (Msg) to-, from-: Ref; mtype-, reason-: INTEGER END;

		(** Состояние актора. Новое состояние заполнено нулями. *)
		State* = ABSTRACT RECORD END;

		Visitor* = ABSTRACT RECORD END;

		(** Прежнее значение поля, сменившего тип при горячей замене (State.Migrate, ADR 0110). *)
		Old* = RECORD
			form-: INTEGER;	(** вид прежнего поля, как в Meta: 1 BOOLEAN, 2 SHORTCHAR, 3 CHAR, 4 BYTE, 5 SHORTINT, 6 INTEGER,
				7 SHORTREAL, 8 REAL, 9 SET, 10 LONGINT; 0 — запись или массив (значения нет) *)
			int-: LONGINT;	(** формы 1–6, 9, 10: значение целым (BOOLEAN — 0 или 1, SET — биты) *)
			real-: REAL	(** формы 7, 8 *)
		END;

		(** Крючок наблюдения (SetDebugHook): зовётся на горячем пути, из любой нити исполнителя, без выделений. *)
		DebugHook* = PROCEDURE (ev: INTEGER; IN to, from: Ref; mtype, x: INTEGER);

		(** Крючок места трапа рабочей нити (SetPlaceHook): slot — номер рабочей нити, pc, sp, fp — её место трапа.
			Зовётся на нити в обработчике трапа, до отката; без выделений. *)
		PlaceHook* = PROCEDURE (slot: INTEGER; pc, sp, fp: S.ADDRESS);

		(** Снимок ячейки для отладчика (Peek): читается без замков, в многонитевом режиме поля могут не
			сходиться между собой. *)
		Info* = RECORD
			ref*: Ref;
			flags*: SET;	(** биты iReady .. iSched *)
			mailbox*, failures*: INTEGER;	(** писем в ящике (в многонитевом режиме — без непринятых); отказов за жизнь *)
			head*: INTEGER;	(** номер блока головы ящика: не меняется — актор не берёт писем; -1 — ящик пуст или не принят *)
			worker*: INTEGER;	(** нить, на которой идёт Receive: 0 .. Workers()-1; -1 — не идёт; -2 — на вызвавшем Run *)
			parent*: Ref
		END;

		Addrs = POINTER TO ARRAY OF S.ADDRESS;
		(* поле прежнего типа состояния, снятое до выгрузки его модуля (Swap) *)
		OldField = POINTER TO RECORD
			next: OldField;
			name: Kernel.Name;
			offs, size, fp, form: INTEGER;	(* size — на этой платформе; fp — отпечаток раскладки поля (CalcStruct) *)
			sub: OldField;	(* поля вложенной записи или элемента массива записей (миграция по полям, ADR 0113, 0117) *)
			len, es: INTEGER;	(* len > 0 — массив записей: элементов (все измерения), es — размер элемента; 0 — нет (ADR 0117) *)
			words: BOOLEAN;	(* массив слов: указатели [untagged], процедуры (ADR 0117) *)
			nd: INTEGER; dim: POINTER TO ARRAY OF INTEGER	(* форма массива: измерения от внешнего к внутреннему, все (ADR 0154, 0166) *)
		END;
		(* вид в замене SwapKinds (ADR 0117): схемы, тихая точка, новые куски состояний *)
		SwapPrep = RECORD
			k: Kind; oldT, newT: Kernel.Type; old, new: OldField;
			gens: Ints; n, stride, nmap: INTEGER; nsts: Addrs; quiet: BOOLEAN
		END;
		SwapPreps = POINTER TO ARRAY OF SwapPrep;
		(* пересвязка ссылок состояния при Swap (ADR 0113): прежние куски состояний, прежний модуль, схемы *)
		SwapCtx = RECORD
			all: SwapPreps; nk: INTEGER;	(* все заменяемые виды (ADR 0117): адрес в прежнее состояние любого из них *)
			cur: INTEGER;	(* вид, чьё состояние пересвязывается (только для порчи mut2SwapRelinkOwnKind) *)
			oldM, newM: Kernel.Module; dAdr: S.ADDRESS; dSize: INTEGER
		END;
		Ints = POINTER TO ARRAY OF INTEGER;
		Anys = POINTER TO ARRAY OF ANYPTR;
		ObjTab = POINTER TO ARRAY OF Anys;

		(** Вид акторов: один тип состояния. *)
		Kind* = POINTER TO LIMITED RECORD
			id-: INTEGER;	(** номер вида, с 1; он же Ref.kind *)
			heap-: BOOLEAN;	(** состояния в куче: в типе есть указатели *)
			hi-: INTEGER;	(** номера ячеек меньше hi *)
			delivered-, failed-, restarts-: LONGINT;
			strategy-, maxFailures-, withinMs-: INTEGER;	(** надзор за детьми акторов этого вида *)
			stopWaitMs-: INTEGER;	(** Stop актора этого вида ждёт Stopping детей не дольше, мс; 0 — без предела *)
			boMin-, boMax-, boFactor-, boReset-: INTEGER;	(** задержка перед перезапуском детей (SetBackoff); boMin = 0 — сразу *)
			typ: Kernel.Type;
			size, sstride: INTEGER;
			hdr, sts: Addrs;	(* куски заголовков и состояний (адреса первых элементов) *)
			hsts: Anys;	(* вид с указателями: массивы состояний *)
			objs: ObjTab;	(* вид с указателями: объекты владельца *)
			nch: INTEGER;
			pad0: ARRAY 16 OF INTEGER;	(* hi, hdr, sts читает каждый Occupied и каждая нить перед разбором: горячие слова ниже
				(Xadd/Cas рождения и остановки с разных нитей) — на своей строке кеша, иначе строку читателей рвут на каждый Finish *)
			free: INTEGER;	(* голова стека свободных ячеек, -1 — нет: кладут Cas без замка (PushFree), берут под замком fl (NewCell) *)
			fl: INTEGER;	(* замок выдачи ячеек: единственный потребитель стека (нет ABA) и рост hi *)
			live-: INTEGER;	(** акторов живо (вместе с останавливающимися) *)
			pad1: ARRAY 16 OF INTEGER
		END;

		MsgType = POINTER TO RECORD
			typ: Kernel.Type;
			size, cls, tail, tailLen, tailCh, ngaps: INTEGER;	(* tail < 0 — нет строки в конце *)
			gaps: Ints	(* пары (смещение, длина) заполнителей *)
		END;
		MsgTypes = POINTER TO ARRAY OF MsgType;

		BlockHead = RECORD
			next, mtype, len, rid: INTEGER;
			from: Ref
		END;
		BH = POINTER [untagged] TO BlockHead;

		CellRec = RECORD
			gen, next, flags, mh, mt, sh, st, count, ext, hold: INTEGER;
			inbox, sinbox, sched, inflight: INTEGER;	(* restartReq — заказ перезапуска владельцу ячейки (надзор из другой нити); многонитевой режим: входящие ящики письма и служебные (стек блоков), «в очереди или идёт», отправителей внутри Send *)
			restartReq, mlen: INTEGER	(* ячейка — своя строка кеша: 64 байта; mlen — длина принятой цепочки писем, только при профиле (ProfileOn) *)
		END;
		Cell = POINTER [untagged] TO CellRec;

		ExtRec = RECORD
			pk, pi, pg, cap, fails, wh, ch, ab, xh, xt, wfails, since: INTEGER;
			wt, bo, bt, lf: INTEGER	(* таймер ожидания детей, задержка, таймер перезапуска, время отказа: 64 байта — блок 64 *)
		END;
		Ext = POINTER [untagged] TO ExtRec;

		LinkRec = RECORD next: INTEGER; r: Ref END;
		Link = POINTER [untagged] TO LinkRec;

		TEntry = RECORD dl: LONGINT; slot, pad: INTEGER END;
		TE = POINTER [untagged] TO TEntry;
		TSlot = RECORD gen, pos, what, blk: INTEGER; to: Ref END;
		TS = POINTER [untagged] TO TSlot;

		Name = POINTER TO RECORD
			next: Name;
			s: POINTER TO ARRAY OF CHAR;
			r: Ref
		END;

		Runner = POINTER TO RECORD (Services.Action) END;

		(* Рабочая нить (вне кучи, своя страница): очередь готовых акторов и частное состояние. *)
		PMutex = POINTER [untagged] TO VOs.Mutex;
		PCond = POINTER [untagged] TO VOs.Cond;
		WorkerRec = RECORD
			tcb, q: S.ADDRESS;
			qLock, qHead, qCount, qCap: INTEGER;
			idx, spare, armed, spin: INTEGER;	(* armed = 1: трап нити возвращается в WorkerMain (sigsetjmp); spin = 1: нить числится в spinners *)
			pad: ARRAY 16 OF INTEGER;
			curKid, curI, curBlk, curStashed, curOuter: INTEGER;	(* разбираемое письмо; curKid = 0 — вне Receive *)
			curRef: Ref;
			sent, done, seed: INTEGER;	(* письма в ящики и разобранные, по модулю 2^30; ПСЧ выбора жертвы *)
			lastC, bufC: Cell; bufKid, bufI, bufHead, bufTail, bufN: INTEGER;	(* пачка: письма подряд одному получателю, ещё не в ящике (стек, новые первыми); bufN писем держат inflight ячейки *)
			cHead, cCnt: ARRAY nClasses OF INTEGER;	(* запас блоков по классам *)
			inRecv, rt0, hung: INTEGER	(* сторож времени Receive (ADR 0112): идёт Receive; его начало, мс mod ms30; превысил срок *)
		END;
		W = POINTER [untagged] TO WorkerRec;

		(* Счётчики вида на одной нити (профиль акторов): нить пишет только свою строку, затрат на синхронизацию нет. *)
		PfRec = RECORD
			msgs, mailN, hNs, hMax, mailSum, mailMax, dSum, dMax: LONGINT	(* 8 * 8 = pfRecBytes *)
		END;
		Pf = POINTER [untagged] TO PfRec;

		(** Профиль акторов одного вида (ProfileOf) или всех (ProfileTotal): сумма по нитям. Время — нс. *)
		ProfileRec* = RECORD
			msgs-: LONGINT;	(** писем разобрано (с служебными) *)
			handlerNs-, handlerMaxNs-: LONGINT;	(** время в Receive: сумма и наибольшее *)
			mailN-: LONGINT;	(** писем из ящика (без служебных) — по ним длина ящика *)
			mailSum-, mailMax-: LONGINT;	(** длина ящика, принятая исполнителем, в момент разбора письма (письмо входит): сумма и наибольшая *)
			delaySumNs-, delayMaxNs-: LONGINT	(** от Tell/Send (разбор — после Receive) до начала Receive: сумма и наибольшая *)
		END;

	VAR
		hooks: ARRAY 8 OF TrapHook; nHooks: INTEGER;
		(** счётчики *)
		lastRes-: INTEGER;	(** причина последнего отказа Tell/Request/After/Spawn *)
		hint-: ARRAY 160 OF CHAR;	(** подсказка к последнему отказу notPortable: поле и сколько заполнителя вставить *)
		dead-: LONGINT;	(** писем не доставлено: адресат не жив *)
		full-: LONGINT;	(** отказов Tell: ящик полон *)
		late-: LONGINT;	(** ответов, пришедших после тайм-аута *)
		refused-: LONGINT;	(** отказов: нет памяти, тип письма *)
		stopTimeouts-: LONGINT;	(** Stop родителя не дождался детей в срок (stopWaitMs) *)
		delayed-: LONGINT;	(** перезапусков отложено задержкой (SetBackoff) *)
		deadLetters-: LONGINT;	(** писем DeadLetter послано наблюдателю *)
		deadDropped-: LONGINT;	(** мёртвых писем сверх предела частоты: без письма *)
		mutations*: SET;	(** порчи для тестов *)
		mutations2*: SET;	(** порчи для тестов с номерами 32 и выше (mut2...) *)
		swapRefOffs-: INTEGER;	(** последний отказ Swap с swapDesc: смещение слова в состоянии (-1 — Swap не отказывал по ссылке) *)
		swapRefKind-: INTEGER;	(** и вид ссылки: refOldState, refOldType, refOldCode *)
		swapShapeField-: Kernel.Name;	(** последний отказ Swap с swapShape: имя поля-массива (вложенное — без пути) *)
		testDelayUs*: INTEGER;	(** тест: пауза отправителя между проверкой поколения и записью письма (расширяет окно гонки); 0 — нет *)
		testRequeueUs*: INTEGER;	(** тест: пауза Requeue после выхода из hold (расширяет окно, в котором другая нить останавливает актор); 0 — нет *)
		blocksUsed-: INTEGER;	(** блоков занято *)
		slabs-: INTEGER;	(** участков по 1 МБ взято *)

		kinds: POINTER TO ARRAY OF Kind; nKinds: INTEGER;
		types: MsgTypes; nTypes: INTEGER;
		hkeys: Addrs; hvals: Ints; hcount: INTEGER;
		tStarted, tStopping, tTerminated, tTimeout: INTEGER;

		slabBase: Addrs; slabCls: Ints;
		freeBlk: ARRAY nClasses OF INTEGER;

		rq: S.ADDRESS; rqCap, rqHead, rqCount: INTEGER;	(* кольцо готовых: (вид, ячейка) *)

		th: S.ADDRESS; thCap, thCount: INTEGER;	(* куча сроков *)
		ts: S.ADDRESS; tsCap, tsHi, tsFree, tsLast, tsNFree: INTEGER;	(* слоты таймеров; свободные — очередь FIFO tsFree..tsLast *)

		names: ARRAY 256 OF Name;

		rootStrategy, rootMax, rootWithin: INTEGER;
		rootBoMin, rootBoMax, rootBoFactor, rootBoReset: INTEGER;
		dlWatcher: Ref; dlPerSec, dlN, dlStart: INTEGER; dlBusy: BOOLEAN; tDead: INTEGER;
		curOuter: INTEGER;	(* Replay: блок письма, внутри которого идёт проигрыш *)

		running: BOOLEAN; runMax, runN: INTEGER; runDone: BOOLEAN;
		curK: Kind; curI, curBlk: INTEGER; curStashed: BOOLEAN; curRef: Ref;
		lastFire: INTEGER;

		(* многонитевой исполнитель *)
		par: BOOLEAN;	(* StartWorkers выполнен *)
		nw: INTEGER; wrk: ARRAY maxW OF W; whint: ARRAY 128 OF INTEGER; wneg: ARRAY 128 OF S.ADDRESS;	(* нити, которых в wrk нет (главная нить): обход wrk на каждый вызов дорог *)
		(* Глобальные слова разложены по строкам кеша по тому, кто их пишет (компилятор кладёт переменные подряд в порядке
		   объявления; pad — 64 байта): иначе Xadd главной нити (extSent) и чтения в каждом письме рвут строку, которую
		   рабочие нити пишут на каждую остановку (extDone) и каждый заход ко сну (sleepers, spinners). *)
		padG0: ARRAY 16 OF INTEGER;
		extSent, rr, extLock: INTEGER;	(* главная нить и прочие нити вне исполнителя *)
		bq: S.ADDRESS;	(* пачка главной нити (ADR 0094): акторы (вид, ячейка) с sched = 1, ещё не в очередях нитей; mmap, extBatchCap пар *)
		bN, bDepth: INTEGER;	(* акторов в пачке; глубина BeginBatch. Пишет только главная нить (extT) *)
		padG1: ARRAY 16 OF INTEGER;
		spinners, sleepers, wakePend: INTEGER;	(* рабочие нити: крутятся и засыпают *)
		padG2: ARRAY 16 OF INTEGER;
		extDone, poolLock: INTEGER;	(* рабочие нити: письма, пропавшие при остановке; общий список блоков *)
		padG3: ARRAY 16 OF INTEGER;
		slowLock, slowDepth, slowUsers: INTEGER; slowOwner: S.ADDRESS;	(* замок редких операций *)
		padG4: ARRAY 16 OF INTEGER;
		quitting, started, created: INTEGER; extT: S.ADDRESS;	(* пишутся при запуске и остановке нитей *)
		freeCnt: ARRAY nClasses OF INTEGER; blkTotal: INTEGER;
		extHead, extCnt: ARRAY nClasses OF INTEGER;	(* запас блоков прочих нитей вне исполнителя, под extLock: без общего poolLock на каждое письмо *)
		(* Запас главной нити (extT) — массив номеров, пишет и читает только она: ни замка, ни чтения поля связи блока. Блоки
		   главной нити (письма, Started и Stopping) освобождают рабочие нити, и каждый из них при выдаче холодный: обход списка
		   свободных читал бы связь в каждом — промах кеша на блок подряд, один за другим. Поэтому рабочие нити, отдавая излишек
		   запаса, пишут номера в обменный массив класса (xBlk, под poolLock; свой список они только что трогали), а главная
		   нить берёт оттуда номера куском, не касаясь блоков. *)
		mBlk: ARRAY nClasses, mCap OF INTEGER; mN: ARRAY nClasses OF INTEGER;
		xBlk: ARRAY nClasses, xCap OF INTEGER; xN: ARRAY nClasses OF INTEGER;
		threads: ARRAY maxW OF VOs.Thread;
		mu: PMutex; cv: PCond;
		nextDl: LONGINT;	(* срок ближайшего таймера (подсказка рабочим нитям; читается без замка) *)
		steals-, parts-: LONGINT;	(** краж работы; запусков рабочих нитей *)
		recvLimit: INTEGER;	(* срок Receive, мс; 0 — сторож выключен (ADR 0112) *)
		hungs-, replaced-: INTEGER;	(** зависших Receive замечено; рабочих нитей запущено им на смену *)
		watchLock: INTEGER;

		(* профиль акторов (ADR 0086): выключен — на письмо одна проверка profOn *)
		profOn: BOOLEAN;
		pf: S.ADDRESS;	(* pfBytes + pfmBytes вне кучи: строка 0 — Run, строка i + 1 — рабочая нить i; с pf + pfBytes — то же по
		   типу письма (ADR 0198; без новой глобальной — раскладка закреплена) *)
		slabStamp: Addrs; stampsOn: BOOLEAN;	(* метка времени каждого блока: по участку, 4 байта на место *)
		dbg: DebugHook;	(* отладочный крючок или NIL: на горячем пути одна проверка *)
		placeHook: PlaceHook;	(* место трапа рабочей нити для отладчика или NIL *)

		runner: Runner; scheduled: BOOLEAN; schedAt: LONGINT;	(* действие заказано; срок заказа, Services.now = сейчас *)
		savedQ: LONGINT;	(* Loop.quantum до Hurry *)
		(* Компилятор кладёт глобальные от конца списка: объявленное последним — в начале блока данных, и каждое новое слово
		   здесь сдвигает все прежние. Горячие группы выше стоят в строках кеша по сдвигу, при котором steals лежит на 40-м
		   байте строки (замер ADR 0150: сдвиг на 16 — «звезда» N=8 −18 %). Новые глобальные — только сюда и вместе с padTail
		   ровно 64 байта (или кратно); сторож — Actor_devVPar.TestGlobalsLayoutPinned. *)
		simOn, simWatch: BOOLEAN; simNow: LONGINT;	(* часы таймеров: модельные (SetSimClock, ADR 0130) или Services.Ticks;
		   simWatch = simOn & (recvLimit > 0) — сторож Receive последовательного Run по модельным часам (ADR 0151); байт simWatch
		   лежит в выравнивании рядом с simOn — раскладка прежних не сдвигается (сторож TestGlobalsLayoutPinned) *)
		simT0: LONGINT;	(* модельное время начала текущего Receive последовательного Run: Hung под симуляцией (ADR 0161) *)
		padTail: ARRAY 10 OF INTEGER;	(* 16 + 8 + 40 = 64 байта *)

	PROCEDURE (VAR s: State) Receive* (IN self: Ref; IN m: Msg), NEW, ABSTRACT;
	(** Обработчик письма; m лежит в блоке и действует до возврата. Из
		Receive можно звать всё, кроме Run (трап 22). *)

	PROCEDURE (VAR s: State) Init* (IN self: Ref; obj: ANYPTR), NEW, EMPTY;
	(** Вид с указателями: объект владельца, переданный в SpawnWith; зовётся
		перед письмом Started (и после перезапуска). *)

	PROCEDURE (VAR s: State) Migrate* (IN field: ARRAY OF CHAR; IN old: Old), NEW, EMPTY;
	(** Горячая замена (Swap): поле field есть и в прежнем типе состояния, но другого типа; s.field обнулено,
		old — прежнее значение. Остальные поля к этому времени перенесены. Из Migrate не звать ActorV. *)

	PROCEDURE (IN m: Msg) Used* (): INTEGER, NEW, EXTENSIBLE;
	(** Использованная длина записи в байтах: переменная часть — последнее
		поле. -1 — считает библиотека: строка ARRAY OF CHAR последним полем
		до 0X включительно, иначе вся запись. *)
	BEGIN
		RETURN -1
	END Used;

	PROCEDURE (VAR v: Visitor) Do* (IN self: Ref; VAR s: State), NEW, ABSTRACT;

	(* --- память вне кучи ------------------------------------------------------ *)

	PROCEDURE Map (bytes: S.ADDRESS): S.ADDRESS;
	BEGIN
		RETURN VOs.hook.Map(bytes)
	END Map;

	PROCEDURE Unmap (a, bytes: S.ADDRESS);
	BEGIN
		VOs.hook.Unmap(a, bytes)
	END Unmap;

	PROCEDURE Pages (n, unit: INTEGER): S.ADDRESS;
		VAR b: S.ADDRESS;
	BEGIN
		b := n; b := b * unit;
		RETURN (b + (page - 1)) DIV page * page
	END Pages;

	PROCEDURE Zero (a: S.ADDRESS; n: INTEGER);
	(* n байт нулей с адреса a. *)
		VAR z: BYTE;
	BEGIN
		z := 0;
		WHILE (n > 0) & (a MOD 4 # 0) DO S.PUT(a, z); INC(a); DEC(n) END;
		WHILE n >= 4 DO S.PUT(a, 0); INC(a, 4); DEC(n, 4) END;
		WHILE n > 0 DO S.PUT(a, z); INC(a); DEC(n) END
	END Zero;

	PROCEDURE Lo (a: S.ADDRESS): INTEGER;
	(* Младшие 4 байта адреса (описатели типов лежат ниже 4 ГБ, как в Kernel.NewArr). *)
		VAR x: INTEGER;
	BEGIN
		S.GET(S.ADR(a), x); RETURN x
	END Lo;

	(* --- атомарные операции и замки (многонитевой исполнитель, ADR 0079) ------------------------------ *)
	(* Вставки [code] — одни байты на i386 и amd64; задействуют только EAX, ECX, EDX и EBX (EBX возвращается).
	   Первый аргумент — в EAX, остальные кладёт на стек компилятор с последнего (на вершине второй), поэтому
	   вставка снимает их по порядку. Порядок памяти x86: обычные записи и чтения видны в порядке программы,
	   префикс lock и xchg дают полный барьер. *)

	PROCEDURE [code] Xchg (adr: S.ADDRESS; val: INTEGER): INTEGER
		059H,	(* pop ecx: val *)
		087H, 008H,	(* xchg [eax], ecx *)
		089H, 0C8H;	(* mov eax, ecx *)

	PROCEDURE [code] Cas (adr: S.ADDRESS; old, new: INTEGER): INTEGER
	(* Если [adr] = old, то [adr] := new. Результат — прежнее значение: равно old — запись состоялась. *)
		05AH,	(* pop edx: old *)
		059H,	(* pop ecx: new *)
		053H,	(* push ebx *)
		050H, 05BH,	(* push eax; pop ebx: adr *)
		089H, 0D0H,	(* mov eax, edx *)
		0F0H, 00FH, 0B1H, 00BH,	(* lock cmpxchg [ebx], ecx *)
		05BH;	(* pop ebx *)

	PROCEDURE [code] Xadd (adr: S.ADDRESS; x: INTEGER): INTEGER
	(* [adr] := [adr] + x; результат — прежнее значение. *)
		059H,	(* pop ecx *)
		0F0H, 00FH, 0C1H, 008H,	(* lock xadd [eax], ecx *)
		089H, 0C8H;	(* mov eax, ecx *)

	PROCEDURE [code] Relax 0F3H, 090H;	(* pause *)
	PROCEDURE [code] Fence 00FH, 0AEH, 0F0H;	(* mfence: запись в очередь видна раньше последующего чтения sleepers/spinners *)
	PROCEDURE [code] PrefetchW (adr: S.ADDRESS) 00FH, 00DH, 008H;	(* prefetchw [eax]: строку — в кеш для записи заранее; без поддержки — пустая команда *)

	PROCEDURE NextAtP (a: S.ADDRESS): INTEGER;
		VAR x: INTEGER;
	BEGIN
		S.GET(a, x); RETURN x
	END NextAtP;

	PROCEDURE LockAt (a: S.ADDRESS);
	(* Спин-замок по адресу слова: 0 свободен. Через spinYield оборотов — уступка процессора. *)
		VAR n, r: INTEGER;
	BEGIN
		n := 0;
		WHILE (NextAtP(a) # 0) OR (Xchg(a, 1) # 0) DO
			INC(n);
			IF n < 100 THEN Relax ELSE VOs.hook.Yield; n := 0 END
		END
	END LockAt;

	PROCEDURE TryLockAt (a: S.ADDRESS): BOOLEAN;
	BEGIN
		RETURN (NextAtP(a) = 0) & (Xchg(a, 1) = 0)
	END TryLockAt;

	PROCEDURE UnlockAt (a: S.ADDRESS);
	BEGIN
		S.PUT(a, 0)
	END UnlockAt;

	PROCEDURE ^ FlushBuf (w: W);
	PROCEDURE ^ MyW (): W;
	PROCEDURE ^ FlushMine;

	PROCEDURE SlowLock;
	(* Замок редких операций (Spawn, Stop, таймеры, каталог и др.), вложенный. Вне многонитевого режима — ничего. *)
		VAR me: S.ADDRESS; w: W; x: INTEGER;
	BEGIN
		IF par THEN
			w := MyW();
			IF (w # NIL) & (w.bufN > 0) THEN FlushBuf(w) END;	(* держатель замка может ждать наши письма в Send (Finish) *)
			me := Kernel.ThisThread();
			IF slowOwner = me THEN INC(slowDepth)
			ELSE
				x := Xadd(S.ADR(slowUsers), 1);	(* с барьером, до чтения чего-либо под замком: Finish без замка (Деккер) видит, что замок занят или ждут *)
				IF (bN > 0) & (slowLock # 0) THEN FlushMine END;	(* замок занят: пачка главной нити не ждёт у держателя, которому могут быть нужны её акторы *)
				LockAt(S.ADR(slowLock)); slowOwner := me; slowDepth := 1
			END
		END
	END SlowLock;

	PROCEDURE SlowUnlock;
		VAR x: INTEGER;
	BEGIN
		IF par THEN
			DEC(slowDepth);
			IF slowDepth = 0 THEN slowOwner := 0; UnlockAt(S.ADR(slowLock)); x := Xadd(S.ADR(slowUsers), -1) END
		END
	END SlowUnlock;

	PROCEDURE MyWOf (t: S.ADDRESS): W;
	(* Запись рабочей нити для нити ОС t (Kernel.ThisThread) или NIL (главная и прочие нити вне исполнителя). *)
		VAR h, i: INTEGER;
	BEGIN
		IF t = extT THEN RETURN NIL END;	(* главная нить, включившая исполнитель: самый частый отправитель вне нитей *)
		h := Lo(ASH(t, -12) + ASH(t, -17)) MOD 128;
		i := whint[h];
		IF (i >= 0) & (i < nw) & (wrk[i].tcb = t) THEN RETURN wrk[i] END;
		IF wneg[h] = t THEN RETURN NIL END;
		i := 0;
		WHILE i < nw DO
			IF wrk[i].tcb = t THEN whint[h] := i; RETURN wrk[i] END;
			INC(i)
		END;
		wneg[h] := t;
		RETURN NIL
	END MyWOf;

	PROCEDURE MyW (): W;
	(* Запись рабочей нити текущей нити ОС или NIL. *)
	BEGIN
		RETURN MyWOf(Kernel.ThisThread())
	END MyW;

	(* --- блоки ------------------------------------------------------------------ *)

	PROCEDURE NextAt (a: S.ADDRESS): INTEGER;
		VAR x: INTEGER;
	BEGIN
		S.GET(a, x); RETURN x
	END NextAt;

	PROCEDURE SetNext (a: S.ADDRESS; x: INTEGER);
	BEGIN
		S.PUT(a, x)
	END SetNext;

	PROCEDURE MTypeAt (a: S.ADDRESS): INTEGER;
		VAR x: INTEGER;
	BEGIN
		S.GET(a + 4, x); RETURN x
	END MTypeAt;

	PROCEDURE BlockAdr (n: INTEGER): S.ADDRESS;
		VAR s: INTEGER;
	BEGIN
		s := n DIV slabPlaces;
		RETURN slabBase[s] + ASH(n MOD slabPlaces, 6 + slabCls[s])
	END BlockAdr;

	PROCEDURE NewSlab (c: INTEGER): BOOLEAN;
	(* Пост: TRUE — в свободном списке класса c новые блоки. *)
		VAR a: S.ADDRESS; nb, ns: Addrs; nc: Ints; i, n, s, first: INTEGER;
	BEGIN
		IF slabs = MAX(INTEGER) DIV slabPlaces THEN RETURN FALSE END;
		a := Map(slabBytes);
		IF a = 0 THEN RETURN FALSE END;
		IF slabs = LEN(slabBase) THEN
			NEW(nb, 2 * slabs); NEW(nc, 2 * slabs); NEW(ns, 2 * slabs);
			FOR i := 0 TO slabs - 1 DO nb[i] := slabBase[i]; nc[i] := slabCls[i]; ns[i] := slabStamp[i] END;
			slabBase := nb; slabCls := nc; slabStamp := ns
		END;
		s := slabs; slabBase[s] := a; slabCls[s] := c; slabStamp[s] := 0; INC(slabs);
		IF stampsOn THEN slabStamp[s] := Map(slabPlaces * 4) END;
		n := slabBytes DIV ASH(64, c);
		first := 0; IF s = 0 THEN first := 1 END;	(* номер 0 — «нет блока» *)
		FOR i := n - 1 TO first BY -1 DO
			SetNext(a + ASH(i, 6 + c), freeBlk[c]);
			freeBlk[c] := s * slabPlaces + i
		END;
		INC(freeCnt[c], n - first); INC(blkTotal, n - first);
		RETURN TRUE
	END NewSlab;

	PROCEDURE ClassOf (bytes: INTEGER): INTEGER;
		VAR c: INTEGER;
	BEGIN
		c := 0; WHILE ASH(64, c) < bytes DO INC(c) END;
		RETURN c
	END ClassOf;

	PROCEDURE RefillMain (c: INTEGER): BOOLEAN;
	(* Главная нить: запас класса c пуст — номера из обменного массива куском (блоков не читает), иначе refillN блоков из
	   общего списка. Пост: FALSE — памяти нет. *)
		VAR i, k, nx, b: INTEGER;
	BEGIN
		LockAt(S.ADR(poolLock));
		k := MIN(xN[c], mCap DIV 2);
		IF k > 0 THEN
			b := xN[c] - k; IF ~(mut2MainDupBlock IN mutations2) THEN xN[c] := b END;
			FOR i := 0 TO k - 1 DO nx := xBlk[c, b + i]; mBlk[c, i] := nx END;
			mN[c] := k
		ELSE
			IF (freeBlk[c] = 0) & ~NewSlab(c) THEN UnlockAt(S.ADR(poolLock)); RETURN FALSE END;
			i := 0;
			WHILE (i < refillN) & (freeBlk[c] # 0) DO
				nx := freeBlk[c]; freeBlk[c] := NextAt(BlockAdr(nx)); DEC(freeCnt[c]);
				mBlk[c, i] := nx; INC(i)
			END;
			mN[c] := i
		END;
		UnlockAt(S.ADR(poolLock));
		RETURN TRUE
	END RefillMain;

	PROCEDURE SpillMain (c: INTEGER);
	(* Главная нить: запас класса c полон — нижняя половина в обменный массив (есть место) или в общий список. *)
		VAR i, h, k, b: INTEGER;
	BEGIN
		h := mCap DIV 2;
		LockAt(S.ADR(poolLock));
		IF mut2MainSpillLost IN mutations2 THEN
		ELSIF xN[c] + h <= xCap THEN
			b := xN[c];
			FOR i := 0 TO h - 1 DO k := mBlk[c, i]; xBlk[c, b + i] := k END;
			xN[c] := b + h
		ELSE
			FOR i := 0 TO h - 1 DO k := mBlk[c, i]; SetNext(BlockAdr(k), freeBlk[c]); freeBlk[c] := k END;
			INC(freeCnt[c], h)
		END;
		UnlockAt(S.ADR(poolLock));
		FOR i := 0 TO mN[c] - h - 1 DO mBlk[c, i] := mBlk[c, h + i] END;
		DEC(mN[c], h)
	END SpillMain;

	PROCEDURE AllocPar (c: INTEGER): INTEGER;
	(* Многонитевой режим: блок из запаса своей нити; запас пуст — refillN блоков из общего списка под замком (рабочая нить
	   при пустом списке — из обменного массива). Главная нить — из своего массива (RefillMain); прочие нити вне
	   исполнителя — из запаса под extLock. *)
		VAR w: W; t: S.ADDRESS; n, nx, i: INTEGER;
	BEGIN
		t := Kernel.ThisThread();
		IF t = extT THEN
			IF (mN[c] = 0) & ~RefillMain(c) THEN RETURN 0 END;
			i := mN[c] - 1; mN[c] := i;
			(* блок отдала рабочая нить, его строка у её ядра: следующий за выдаваемыми забираем заранее, иначе запись
			   заголовка ждёт промаха, а первый же Cas (Deposit) — её *)
			IF i >= prefetchAhead THEN PrefetchW(BlockAdr(mBlk[c, i - prefetchAhead])) END;
			RETURN mBlk[c, i]
		END;
		w := MyWOf(t);
		IF w # NIL THEN
			IF w.cHead[c] = 0 THEN
				LockAt(S.ADR(poolLock));
				IF (freeBlk[c] = 0) & (xN[c] = 0) & ~NewSlab(c) THEN UnlockAt(S.ADR(poolLock)); RETURN 0 END;
				i := 0;
				WHILE (i < refillN) & (freeBlk[c] # 0) DO
					nx := freeBlk[c]; freeBlk[c] := NextAt(BlockAdr(nx)); DEC(freeCnt[c]);
					SetNext(BlockAdr(nx), w.cHead[c]); w.cHead[c] := nx; INC(w.cCnt[c]); INC(i)
				END;
				WHILE (i < refillN) & (xN[c] > 0) DO
					DEC(xN[c]); nx := xBlk[c, xN[c]];
					SetNext(BlockAdr(nx), w.cHead[c]); w.cHead[c] := nx; INC(w.cCnt[c]); INC(i)
				END;
				UnlockAt(S.ADR(poolLock))
			END;
			n := w.cHead[c]; w.cHead[c] := NextAt(BlockAdr(n)); DEC(w.cCnt[c]);
			RETURN n
		END;
		LockAt(S.ADR(extLock));
		IF extHead[c] = 0 THEN
			LockAt(S.ADR(poolLock));
			IF (freeBlk[c] = 0) & ~NewSlab(c) THEN UnlockAt(S.ADR(poolLock)); UnlockAt(S.ADR(extLock)); RETURN 0 END;
			i := 0;
			WHILE (i < refillN) & (freeBlk[c] # 0) DO
				nx := freeBlk[c]; freeBlk[c] := NextAt(BlockAdr(nx)); DEC(freeCnt[c]);
				SetNext(BlockAdr(nx), extHead[c]); extHead[c] := nx; INC(extCnt[c]); INC(i)
			END;
			UnlockAt(S.ADR(poolLock))
		END;
		n := extHead[c]; extHead[c] := NextAt(BlockAdr(n)); DEC(extCnt[c]);
		UnlockAt(S.ADR(extLock));
		RETURN n
	END AllocPar;

	PROCEDURE FreePar (n: INTEGER);
		VAR w: W; c, i, k: INTEGER; t: S.ADDRESS;
	BEGIN
		c := slabCls[n DIV slabPlaces];
		t := Kernel.ThisThread();
		IF t = extT THEN
			IF mN[c] = mCap THEN SpillMain(c) END;
			mBlk[c, mN[c]] := n; INC(mN[c]);
			RETURN
		END;
		w := MyWOf(t);
		IF w # NIL THEN
			SetNext(BlockAdr(n), w.cHead[c]); w.cHead[c] := n; INC(w.cCnt[c]);
			IF w.cCnt[c] > cacheMax THEN	(* половина запаса — в обменный массив главной нити или в общий список *)
				LockAt(S.ADR(poolLock));
				IF xN[c] + cacheMax DIV 2 <= xCap THEN
					FOR i := 1 TO cacheMax DIV 2 DO
						k := w.cHead[c]; w.cHead[c] := NextAt(BlockAdr(k)); DEC(w.cCnt[c]);
						xBlk[c, xN[c]] := k; INC(xN[c])
					END
				ELSE
					FOR i := 1 TO cacheMax DIV 2 DO
						k := w.cHead[c]; w.cHead[c] := NextAt(BlockAdr(k)); DEC(w.cCnt[c]);
						SetNext(BlockAdr(k), freeBlk[c]); freeBlk[c] := k; INC(freeCnt[c])
					END
				END;
				UnlockAt(S.ADR(poolLock))
			END
		ELSE
			LockAt(S.ADR(extLock));
			SetNext(BlockAdr(n), extHead[c]); extHead[c] := n; INC(extCnt[c]);
			IF extCnt[c] > cacheMax THEN
				LockAt(S.ADR(poolLock));
				FOR i := 1 TO cacheMax DIV 2 DO
					k := extHead[c]; extHead[c] := NextAt(BlockAdr(k)); DEC(extCnt[c]);
					SetNext(BlockAdr(k), freeBlk[c]); freeBlk[c] := k; INC(freeCnt[c])
				END;
				UnlockAt(S.ADR(poolLock))
			END;
			UnlockAt(S.ADR(extLock))
		END
	END FreePar;

	PROCEDURE Alloc (c: INTEGER): INTEGER;
	(* Пост: номер свободного блока класса c, снятого со списка; 0 — нет памяти. *)
		VAR n: INTEGER;
	BEGIN
		IF par THEN RETURN AllocPar(c) END;
		IF (freeBlk[c] = 0) & ~NewSlab(c) THEN RETURN 0 END;
		n := freeBlk[c]; freeBlk[c] := NextAt(BlockAdr(n)); DEC(freeCnt[c]);
		INC(blocksUsed);
		RETURN n
	END Alloc;

	PROCEDURE Free (n: INTEGER);
		VAR s: INTEGER;
	BEGIN
		IF n # 0 THEN
			IF par THEN FreePar(n); RETURN END;
			s := n DIV slabPlaces;
			SetNext(BlockAdr(n), freeBlk[slabCls[s]]); freeBlk[slabCls[s]] := n; INC(freeCnt[slabCls[s]]);
			DEC(blocksUsed)
		END
	END Free;

	PROCEDURE FreeChain (n: INTEGER): INTEGER;
	(* Пост: блоки цепочки свободны; результат — сколько их было. *)
		VAR nx, k: INTEGER;
	BEGIN
		k := 0;
		WHILE n # 0 DO nx := NextAt(BlockAdr(n)); Free(n); INC(k); n := nx END;
		RETURN k
	END FreeChain;

	(* --- типы писем -------------------------------------------------------------- *)

	PROCEDURE StructSize (t: Kernel.Type): INTEGER;
	(* Размер поля по описателю; -1 — указатель или процедура. *)
		VAR id, n: INTEGER;
	BEGIN
		IF S.VAL(S.ADDRESS, t) DIV 256 = 0 THEN
			id := Lo(S.VAL(S.ADDRESS, t) MOD 256);
			CASE id OF
			| 1, 2, 4: RETURN 1
			| 3, 5: RETURN 2
			| 6, 7, 9: RETURN 4
			| 8, 10: RETURN 8
			ELSE RETURN -1
			END
		ELSIF t.id MOD 4 = 1 THEN RETURN t.size
		ELSIF t.id MOD 4 = 2 THEN
			n := StructSize(t.base[0]);
			IF n < 0 THEN RETURN -1 ELSE RETURN t.size * n END
		ELSE RETURN -1
		END
	END StructSize;

	PROCEDURE ^ CalcRec (t: Kernel.Type; wide: INTEGER; VAR size, align, fp: INTEGER; VAR ok: BOOLEAN);
	PROCEDURE ^ Schema (t: Kernel.Type): OldField;
	PROCEDURE ^ ArrayShape (t: Kernel.Type; f: OldField);

	PROCEDURE CalcStruct (t: Kernel.Type; wide: INTEGER; VAR size, fp: INTEGER; VAR ok: BOOLEAN);
	(* Раскладка по правилам компилятора (DevCPV486/DevCPVamd64.GTypeSize);
	   тот же расчёт, что Actor_devLayoutProbe.CalcStruct. *)
		VAR align, efp, esize: INTEGER;
	BEGIN
		IF S.VAL(S.ADDRESS, t) DIV 256 = 0 THEN
			size := StructSize(t); fp := Lo(S.VAL(S.ADDRESS, t) MOD 256);
			IF size < 0 THEN ok := FALSE; size := 0 END
		ELSIF t.id MOD 4 = 1 THEN CalcRec(t, wide, size, align, fp, ok)
		ELSIF t.id MOD 4 = 2 THEN
			CalcStruct(t.base[0], wide, esize, efp, ok);
			size := t.size * esize; fp := (efp * 31 + t.size) MOD 1000003
		ELSE ok := FALSE; size := 0; fp := 0
		END
	END CalcStruct;

	PROCEDURE CalcRec (t: Kernel.Type; wide: INTEGER; VAR size, align, fp: INTEGER; VAR ok: BOOLEAN);
		VAR lev, i, offs, fsize, falign, ffp: INTEGER;
	BEGIN
		lev := t.id DIV 16 MOD 16;
		IF lev > 0 THEN CalcRec(t.base[lev - 1], wide, offs, align, fp, ok)
		ELSE offs := 0; align := 1; fp := 7
		END;
		FOR i := 0 TO t.fields.num - 1 DO
			CalcStruct(t.fields.obj[i].struct, wide, fsize, ffp, ok);
			IF fsize >= 8 THEN falign := wide
			ELSIF fsize >= 4 THEN falign := 4
			ELSIF fsize >= 2 THEN falign := 2
			ELSE falign := 1
			END;
			INC(offs, (-offs) MOD falign);
			fp := ((fp * 31 + offs) MOD 1000003 * 31 + ffp) MOD 1000003;
			INC(offs, fsize);
			IF falign > align THEN align := falign END
		END;
		IF align < 4 THEN align := 4 END;
		IF offs > 2 THEN INC(offs, (-offs) MOD align) END;
		size := offs; fp := (fp * 31 + size) MOD 1000003
	END CalcRec;

	PROCEDURE ^ MarkRec (t: Kernel.Type; at: INTEGER; VAR map: ARRAY OF BOOLEAN);

	PROCEDURE MarkStruct (t: Kernel.Type; at: INTEGER; VAR map: ARRAY OF BOOLEAN);
	(* Пост: байты поля типа t с смещения at отмечены в map. *)
		VAR j, n, e: INTEGER;
	BEGIN
		IF (S.VAL(S.ADDRESS, t) DIV 256 = 0) OR (t.id MOD 4 = 2) & (S.VAL(S.ADDRESS, t.base[0]) DIV 256 = 0) THEN
			n := StructSize(t); FOR j := at TO at + n - 1 DO map[j] := TRUE END
		ELSIF t.id MOD 4 = 1 THEN MarkRec(t, at, map)
		ELSIF t.id MOD 4 = 2 THEN
			e := StructSize(t.base[0]);
			FOR j := 0 TO t.size - 1 DO MarkStruct(t.base[0], at + j * e, map) END
		END
	END MarkStruct;

	PROCEDURE MarkRec (t: Kernel.Type; at: INTEGER; VAR map: ARRAY OF BOOLEAN);
		VAR lev, k, i: INTEGER; b: Kernel.Type;
	BEGIN
		lev := t.id DIV 16 MOD 16;
		FOR k := 0 TO lev DO
			b := t.base[k];
			FOR i := 0 TO b.fields.num - 1 DO MarkStruct(b.fields.obj[i].struct, at + b.fields.obj[i].offs, map) END
		END
	END MarkRec;

	PROCEDURE FindTail (t: Kernel.Type; mt: MsgType);
	(* Последнее поле записи — ARRAY n OF CHAR/SHORTCHAR: строка с 0X. *)
		VAR lev, k, i, best: INTEGER; b, f: Kernel.Type; id: S.ADDRESS;
	BEGIN
		mt.tail := -1; best := -1;
		lev := t.id DIV 16 MOD 16;
		FOR k := 0 TO lev DO
			b := t.base[k];
			FOR i := 0 TO b.fields.num - 1 DO
				IF b.fields.obj[i].offs > best THEN
					best := b.fields.obj[i].offs; f := b.fields.obj[i].struct;
					mt.tail := -1;
					IF (S.VAL(S.ADDRESS, f) DIV 256 # 0) & (f.id MOD 4 = 2) THEN
						id := S.VAL(S.ADDRESS, f.base[0]);
						IF (id = 2) OR (id = 3) THEN
							mt.tail := best; mt.tailLen := f.size; mt.tailCh := Lo(id) - 1
						END
					END
				END
			END
		END
	END FindTail;

	PROCEDURE Hash (a: S.ADDRESS; cap: INTEGER): INTEGER;
	BEGIN
		RETURN Lo(a DIV 8 MOD cap)
	END Hash;

	PROCEDURE TypeNo (t: Kernel.Type): INTEGER;
	(* Пост: номер зарегистрированного типа или 0. *)
		VAR a: S.ADDRESS; h: INTEGER;
	BEGIN
		a := S.VAL(S.ADDRESS, t); h := Hash(a, LEN(hkeys));
		WHILE hkeys[h] # 0 DO
			IF hkeys[h] = a THEN RETURN hvals[h] END;
			h := (h + 1) MOD LEN(hkeys)
		END;
		RETURN 0
	END TypeNo;

	PROCEDURE PutHash (a: S.ADDRESS; v: INTEGER);
		VAR h, i: INTEGER; ok, ov: Addrs; vv: Ints;
	BEGIN
		IF 2 * (hcount + 1) > LEN(hkeys) THEN
			ok := hkeys; vv := hvals;
			NEW(hkeys, 2 * LEN(ok)); NEW(hvals, 2 * LEN(ok)); hcount := 0;
			FOR i := 0 TO LEN(ok) - 1 DO IF ok[i] # 0 THEN PutHash(ok[i], vv[i]) END END
		END;
		h := Hash(a, LEN(hkeys));
		WHILE hkeys[h] # 0 DO h := (h + 1) MOD LEN(hkeys) END;
		hkeys[h] := a; hvals[h] := v; INC(hcount);
		ov := NIL
	END PutHash;

	PROCEDURE AddNum (VAR s: ARRAY OF CHAR; x: INTEGER);
		VAR d: ARRAY 12 OF CHAR; i, j: INTEGER;
	BEGIN
		i := 0; REPEAT d[i] := CHR(ORD("0") + x MOD 10); x := x DIV 10; INC(i) UNTIL x = 0;
		j := LEN(s$);
		WHILE (i > 0) & (j < LEN(s) - 1) DO DEC(i); s[j] := d[i]; INC(j) END;
		s[j] := 0X
	END AddNum;

	PROCEDURE AddStr (VAR s: ARRAY OF CHAR; IN x: ARRAY OF CHAR);
		VAR i, j: INTEGER;
	BEGIN
		j := LEN(s$); i := 0;
		WHILE (x[i] # 0X) & (j < LEN(s) - 1) DO s[j] := x[i]; INC(i); INC(j) END;
		s[j] := 0X
	END AddStr;

	PROCEDURE Explain (t: Kernel.Type);
	(* hint := первое поле, смещение которого на i386 и amd64 расходится, и
	   сколько байт заполнителя поставить перед ним; иначе — хвост записи. *)
		VAR lev, k, i, o4, o8, a4, a8, f4, f8, fp, al: INTEGER; b: Kernel.Type; ok: BOOLEAN; name: ARRAY 64 OF CHAR; tn: Kernel.Name;
	BEGIN
		lev := t.id DIV 16 MOD 16; o4 := 0; o8 := 0; a4 := 1; a8 := 1; ok := TRUE;
		FOR k := 0 TO lev DO
			b := t.base[k];
			FOR i := 0 TO b.fields.num - 1 DO
				CalcStruct(b.fields.obj[i].struct, 4, f4, fp, ok); CalcStruct(b.fields.obj[i].struct, 8, f8, fp, ok);
				IF f4 >= 8 THEN al := 4 ELSIF f4 >= 4 THEN al := 4 ELSIF f4 >= 2 THEN al := 2 ELSE al := 1 END;
				INC(o4, (-o4) MOD al); IF al > a4 THEN a4 := al END;
				IF f8 >= 8 THEN al := 8 ELSIF f8 >= 4 THEN al := 4 ELSIF f8 >= 2 THEN al := 2 ELSE al := 1 END;
				INC(o8, (-o8) MOD al); IF al > a8 THEN a8 := al END;
				IF o4 # o8 THEN
					Kernel.GetModName(b.mod, tn); hint := ""; k := 0; WHILE tn[k] # 0X DO name[k] := tn[k]; INC(k) END; name[k] := 0X; AddStr(hint, name); AddStr(hint, ".");
					Kernel.GetTypeName(b, tn); k := 0; WHILE tn[k] # 0X DO name[k] := tn[k]; INC(k) END; name[k] := 0X; AddStr(hint, name); AddStr(hint, ".");
					k := b.fields.obj[i].id DIV 256; al := 0;
					WHILE (b.mod.names[k] # 0X) & (al < LEN(name) - 1) DO name[al] := b.mod.names[k]; INC(al); INC(k) END;
					name[al] := 0X; AddStr(hint, name);
					AddStr(hint, ": поле от 8 байт на смещении "); AddNum(hint, o4);
					AddStr(hint, ", перед ним вставьте "); AddNum(hint, o8 - o4);
					AddStr(hint, " байт заполнителя (смещение должно быть кратно 8)");
					RETURN
				END;
				INC(o4, f4); INC(o8, f8)
			END
		END;
		hint := "размер записи не кратен 8: в конце добавьте "; AddNum(hint, (-o4) MOD 8); AddStr(hint, " байт заполнителя")
	END Explain;

	PROCEDURE Check (t: Kernel.Type; OUT res: INTEGER);
	(* Проверка типа письма: нет указателей, раскладка i386 = amd64 и равна
	   настоящей, помещается в блок. *)
		VAR s32, a32, f32, s64, a64, f64: INTEGER; okk: BOOLEAN;
	BEGIN
		IF (t.ptroffs[0] >= 0) OR (t.ptroffs[1] >= 0) THEN res := hasPointers; RETURN END;
		okk := TRUE;
		CalcRec(t, 4, s32, a32, f32, okk); CalcRec(t, 8, s64, a64, f64, okk);
		IF ~okk OR (s32 # s64) OR (f32 # f64) OR (t.size # s32) & (SIZE(S.ADDRESS) = 4) OR (t.size # s64) & (SIZE(S.ADDRESS) = 8) THEN
			IF okk THEN Explain(t) ELSE hint := "в записи указатель или процедура" END;
			res := notPortable; RETURN
		END;
		IF t.size > maxMsg THEN res := tooBig; RETURN END;
		res := ok
	END Check;

	PROCEDURE CheckRecord* (IN sample: ANYREC; OUT res: INTEGER);
	(** Проверка записи, которая хранится или ходит байтами (состояние
		виртуального актора, ActorVGrain): нет указателей и процедур,
		раскладка i386 = amd64 и равна настоящей. Размер не ограничен.
		Пост: res = ok, hasPointers или notPortable (подсказка — hint). *)
		VAR t: Kernel.Type;
	BEGIN
		t := Kernel.TypeOf(sample);
		Check(t, res);
		IF res = tooBig THEN res := ok END
	END CheckRecord;

	PROCEDURE Learn (t: Kernel.Type; OUT res: INTEGER): INTEGER;
	(* Пост: номер типа (новый или прежний) или 0 и res — причина отказа. *)
		VAR n, i, g: INTEGER; mt: MsgType; nt: MsgTypes; map: POINTER TO ARRAY OF BOOLEAN;
	BEGIN
		n := TypeNo(t);
		IF n # 0 THEN res := ok; RETURN n END;
		Check(t, res);
		IF res # ok THEN RETURN 0 END;
		NEW(mt); mt.typ := t; mt.size := t.size; mt.cls := ClassOf(headBytes + t.size);
		FindTail(t, mt);
		NEW(map, t.size + 1); MarkRec(t, 0, map^);
		g := 0; i := 0;
		WHILE i < t.size DO
			IF ~map[i] THEN INC(g); WHILE (i < t.size) & ~map[i] DO INC(i) END ELSE INC(i) END
		END;
		NEW(mt.gaps, 2 * g + 2); mt.ngaps := 2 * g; g := 0; i := 0;
		WHILE i < t.size DO
			IF ~map[i] THEN
				mt.gaps[g] := i; WHILE (i < t.size) & ~map[i] DO INC(i) END;
				mt.gaps[g + 1] := i - mt.gaps[g]; INC(g, 2)
			ELSE INC(i)
			END
		END;
		IF nTypes = LEN(types) THEN
			NEW(nt, 2 * nTypes); FOR i := 0 TO nTypes - 1 DO nt[i] := types[i] END; types := nt
		END;
		n := nTypes; types[n] := mt; INC(nTypes);
		PutHash(S.VAL(S.ADDRESS, t), n);
		RETURN n
	END Learn;

	PROCEDURE RegisterMsg* (IN sample: Msg; OUT res: INTEGER);
	(** Регистрирует тип письма sample (значение не используется). Tell
		регистрирует сам при первом письме; RegisterMsg — проверить заранее.
		Пост: res = ok, или hasPointers, notPortable, tooBig. *)
		VAR n: INTEGER;
	BEGIN
		n := Learn(Kernel.TypeOf(sample), res)
	END RegisterMsg;

	PROCEDURE ^ UsedLen (IN m: Msg; mt: MsgType): INTEGER;

	PROCEDURE Layout* (t: Kernel.Type): INTEGER;
	(** Отпечаток раскладки записи t: смещения и виды полей и размер; у
		переносимой записи одинаков на i386 и amd64 (сеть: рукопожатие и
		словарь кадра, ActorVNet). Пост: -1 — в записи указатель или
		процедура, или раскладки i386 и amd64 расходятся. *)
		VAR s32, a32, f32, s64, a64, f64: INTEGER; okk: BOOLEAN;
	BEGIN
		okk := TRUE;
		CalcRec(t, 4, s32, a32, f32, okk); CalcRec(t, 8, s64, a64, f64, okk);
		IF ~okk OR (s32 # s64) OR (f32 # f64) OR (t.ptroffs[0] >= 0) OR (t.ptroffs[1] >= 0) THEN RETURN -1 END;
		RETURN f32
	END Layout;

	PROCEDURE Pack* (IN m: Msg; VAR b: ARRAY OF BYTE; at: INTEGER; OUT len: INTEGER): BOOLEAN;
	(** Байты письма m для сети: занятая часть («использованная длина») в
		b[at ..], заполнители — нули; без выделений, кроме первой встречи
		типа (регистрация, как Tell).
		Пред: 0 <= at <= LEN(b) — 20.
		Пост: TRUE — len байт записаны; FALSE — тип отвергнут (lastRes) или
		в b нет места (lastRes = tooBig), len = 0. *)
		VAR t: Kernel.Type; no, res, g: INTEGER; mt: MsgType; p: S.ADDRESS;
	BEGIN
		ASSERT((at >= 0) & (at <= LEN(b)), 20);
		len := 0;
		t := Kernel.TypeOf(m); no := TypeNo(t);
		IF no = 0 THEN
			no := Learn(t, res);
			IF no = 0 THEN lastRes := res; RETURN FALSE END
		END;
		mt := types[no]; g := UsedLen(m, mt);
		IF at + g > LEN(b) THEN lastRes := tooBig; RETURN FALSE END;
		p := S.ADR(b[0]) + at;
		IF g > 0 THEN S.MOVE(S.ADR(m), p, g) END;
		len := g; g := 0;
		WHILE g < mt.ngaps DO
			IF mt.gaps[g] < len THEN Zero(p + mt.gaps[g], MIN(mt.gaps[g + 1], len - mt.gaps[g])) END;
			INC(g, 2)
		END;
		RETURN TRUE
	END Pack;

	PROCEDURE Gaps* (IN sample: Msg): INTEGER;
	(** Пост: число заполнителей в типе письма (для проверки); -1 — тип отвергнут. *)
		VAR n, res: INTEGER;
	BEGIN
		n := Learn(Kernel.TypeOf(sample), res);
		IF n = 0 THEN RETURN -1 END;
		RETURN types[n].ngaps DIV 2
	END Gaps;

	(* --- виды и ячейки ----------------------------------------------------------- *)

	PROCEDURE CellOf (k: Kind; i: INTEGER): Cell;
	BEGIN
		RETURN S.VAL(Cell, k.hdr[i DIV chunkCells] + (i MOD chunkCells) * cellBytes)
	END CellOf;

	PROCEDURE StateAdr (k: Kind; i: INTEGER): S.ADDRESS;
	BEGIN
		RETURN k.sts[i DIV chunkCells] + (i MOD chunkCells) * k.sstride
	END StateAdr;

	PROCEDURE Find (id: INTEGER): Kind;
	BEGIN
		IF (id > 0) & (id < nKinds) THEN RETURN kinds[id] END;
		RETURN NIL
	END Find;

	PROCEDURE RegisterKindT (t: Kernel.Type; OUT k: Kind; OUT res: INTEGER);
		VAR nk: POINTER TO ARRAY OF Kind; i: INTEGER;
	BEGIN
		NEW(k); k.typ := t; k.size := t.size;
		k.heap := (t.ptroffs[0] >= 0) OR (t.ptroffs[1] >= 0);
		k.sstride := (t.size + 7) DIV 8 * 8;
		IF k.heap THEN k.sstride := t.size; NEW(k.hsts, 16); NEW(k.objs, 16) END;
		IF k.sstride = 0 THEN k.sstride := 8 END;
		NEW(k.hdr, 16); NEW(k.sts, 16); k.nch := 0; k.free := -1;
		k.strategy := restart; k.maxFailures := 3; k.stopWaitMs := 5000;
		IF nKinds = LEN(kinds) THEN
			NEW(nk, 2 * nKinds); FOR i := 0 TO nKinds - 1 DO nk[i] := kinds[i] END; kinds := nk
		END;
		k.id := nKinds; kinds[nKinds] := k; INC(nKinds);
		res := ok
	END RegisterKindT;

	PROCEDURE RegisterKind* (IN sample: State; OUT k: Kind; OUT res: INTEGER);
	(** Новый вид акторов с состоянием типа sample. Тип без указателей —
		состояния вне кучи, с указателями — в массивах кучи (heap = TRUE).
		Пост: res = ok, k — пустой вид; стратегия надзора за детьми —
		restart, предел отказов 3, без задержки; Stop ждёт детей до 5 с. *)
	BEGIN
		SlowLock; RegisterKindT(Kernel.TypeOf(sample), k, res); SlowUnlock
	END RegisterKind;

	PROCEDURE StateType (IN mod, typ: ARRAY OF CHAR; base: Kernel.Type): Kernel.Type;
	(* Пост: тип typ модуля mod (модуль грузится), расширяющий base (описатель State); NIL — нет такого. *)
		VAR m: Kernel.Module; t: Kernel.Type;
	BEGIN
		m := Kernel.ThisMod(mod); t := NIL;
		IF m # NIL THEN t := Kernel.ThisType(m, typ) END;
		IF (t # NIL) & ((t.id MOD 4 # 1) OR (t.id DIV 16 MOD 16 < 1) OR (t.base[0] # base)) THEN t := NIL END;
		RETURN t
	END StateType;

	PROCEDURE ^ ThisStateBase (): Kernel.Type;

	PROCEDURE RegisterKindByName* (IN mod, typ: ARRAY OF CHAR; OUT k: Kind; OUT res: INTEGER);
	(** Вид с состоянием типа mod.typ без импорта модуля mod (модуль поведения, который заменяет Swap, ADR 0110): модуль
		грузится по имени. Пост: res = ok — как RegisterKind; swapModule — модуль не загрузился или в нём нет типа typ,
		расширяющего State; k = NIL. *)
		VAR t: Kernel.Type;
	BEGIN
		k := NIL;
		t := StateType(mod, typ, ThisStateBase());
		IF t = NIL THEN res := swapModule; RETURN END;
		SlowLock; RegisterKindT(t, k, res); SlowUnlock
	END RegisterKindByName;

	PROCEDURE SetStrategy* (k: Kind; strategy, maxFailures: INTEGER);
	(** Надзор за детьми акторов вида k: стратегия и предел отказов ребёнка,
		после которого он останавливается.
		oneForAll и restForOne перезапускают группу братьев (дети одного
		родителя; «младшие» — созданные позже); группе сверх предела —
		остановка всей группы.
		Пред: k # NIL — 20; resume <= strategy <= restForOne — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT((strategy >= resume) & (strategy <= restForOne), 21);
		k.strategy := strategy; k.maxFailures := maxFailures
	END SetStrategy;

	PROCEDURE SetWindow* (k: Kind; withinMs: INTEGER);
	(** Окно отказов детей акторов вида k: предел maxFailures считается по
		отказам за последние withinMs мс; 0 — за
		всю жизнь актора. Отказ позже окна начинает счёт заново.
		Пред: k # NIL — 20; withinMs >= 0 — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(withinMs >= 0, 21);
		k.withinMs := withinMs
	END SetWindow;

	PROCEDURE SetBackoff* (k: Kind; minMs, maxMs, factor, resetMs: INTEGER);
	(** Задержка перед перезапуском детей акторов вида k (стратегии restart,
		oneForAll, restForOne): первый перезапуск — через minMs, каждый
		следующий — задержка * factor, не больше maxMs; отказ позже resetMs
		после прошлого — снова minMs. Пока задержка идёт, актор писем не
		разбирает (они копятся в ящике); Stop в это время — Stopping сразу.
		minMs = 0 — перезапуск сразу (по умолчанию). Таймеры — ActorV, без выделений.
		Пред: k # NIL — 20; 0 <= minMs <= maxMs — 21; factor >= 1 — 22; resetMs >= 0 — 23. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT((minMs >= 0) & (minMs <= maxMs), 21); ASSERT(factor >= 1, 22); ASSERT(resetMs >= 0, 23);
		k.boMin := minMs; k.boMax := maxMs; k.boFactor := factor; k.boReset := resetMs
	END SetBackoff;

	PROCEDURE SetRootBackoff* (minMs, maxMs, factor, resetMs: INTEGER);
	(** То же для акторов без родителя. Пред: как SetBackoff — 21..23. *)
	BEGIN
		ASSERT((minMs >= 0) & (minMs <= maxMs), 21); ASSERT(factor >= 1, 22); ASSERT(resetMs >= 0, 23);
		rootBoMin := minMs; rootBoMax := maxMs; rootBoFactor := factor; rootBoReset := resetMs
	END SetRootBackoff;

	PROCEDURE SetStopWait* (k: Kind; ms: INTEGER);
	(** Stop актора вида k с детьми: дети останавливаются первыми, родитель
		получает Stopping, когда кончился последний из них, но не позже чем
		через ms мс (stopTimeouts); 0 — ждать без предела.
		Пред: k # NIL — 20; ms >= 0 — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT(ms >= 0, 21);
		k.stopWaitMs := ms
	END SetStopWait;

	PROCEDURE SetRootWindow* (withinMs: INTEGER);
	(** То же для акторов без родителя. Пред: withinMs >= 0 — 21. *)
	BEGIN
		ASSERT(withinMs >= 0, 21); rootWithin := withinMs
	END SetRootWindow;

	PROCEDURE SetRootStrategy* (strategy, maxFailures: INTEGER);
	(** Надзор за акторами без родителя (по умолчанию restart, 3).
		Пред: resume <= strategy <= stop — 21. *)
	BEGIN
		ASSERT((strategy >= resume) & (strategy <= stop), 21);
		rootStrategy := strategy; rootMax := maxFailures
	END SetRootStrategy;

	PROCEDURE AddChunk (k: Kind): BOOLEAN;
		VAR h, s, adr: S.ADDRESS; na, ns: Addrs; nh: Anys; no: ObjTab; i: INTEGER; arr: ANYPTR; objs: Anys;
	BEGIN
		h := Map(Pages(chunkCells, cellBytes));
		IF h = 0 THEN RETURN FALSE END;
		IF k.heap THEN
			adr := Kernel.NewArr(Lo(S.VAL(S.ADDRESS, k.typ)), chunkCells, 1);
			IF adr = 0 THEN Unmap(h, Pages(chunkCells, cellBytes)); RETURN FALSE END;
			arr := S.VAL(ANYPTR, adr);
			S.GET(adr + 2 * SIZE(S.ADDRESS), s);	(* Kernel.Block.first: первый элемент *)
			NEW(objs, chunkCells)
		ELSE
			s := Map(Pages(chunkCells, k.sstride));
			IF s = 0 THEN Unmap(h, Pages(chunkCells, cellBytes)); RETURN FALSE END
		END;
		IF k.nch = LEN(k.hdr) THEN
			NEW(na, 2 * k.nch); NEW(ns, 2 * k.nch);
			FOR i := 0 TO k.nch - 1 DO na[i] := k.hdr[i]; ns[i] := k.sts[i] END;
			k.hdr := na; k.sts := ns;
			IF k.heap THEN
				NEW(nh, 2 * k.nch); NEW(no, 2 * k.nch);
				FOR i := 0 TO k.nch - 1 DO nh[i] := k.hsts[i]; no[i] := k.objs[i] END;
				k.hsts := nh; k.objs := no
			END
		END;
		k.hdr[k.nch] := h; k.sts[k.nch] := s;
		IF k.heap THEN k.hsts[k.nch] := arr; k.objs[k.nch] := objs END;
		INC(k.nch);
		RETURN TRUE
	END AddChunk;

	PROCEDURE Clear* (OUT r: Ref);
	(** Пост: r не адресует никого. *)
	BEGIN
		r.node := 0; r.kind := 0; r.i := 0; r.gen := 0
	END Clear;

	PROCEDURE Same* (IN a, b: Ref): BOOLEAN;
	BEGIN
		RETURN (a.node = b.node) & (a.kind = b.kind) & (a.i = b.i) & (a.gen = b.gen)
	END Same;

	PROCEDURE Occupied (IN r: Ref; OUT k: Kind; OUT c: Cell): BOOLEAN;
	(* Пост: TRUE — ячейка r занята тем же жильцом (может останавливаться). *)
	BEGIN
		k := NIL; c := NIL;
		IF r.node # 0 THEN RETURN FALSE END;
		k := Find(r.kind);
		IF (k = NIL) OR (r.i < 0) OR (r.i >= k.hi) THEN RETURN FALSE END;
		c := CellOf(k, r.i);
		RETURN (c.gen = r.gen) & ODD(r.gen)
	END Occupied;

	PROCEDURE Alive* (IN r: Ref): BOOLEAN;
	(** Пост: r адресует живой актор, который не останавливается. *)
		VAR k: Kind; c: Cell;
	BEGIN
		RETURN Occupied(r, k, c) & ~(fStopping IN BITS(c.flags))
	END Alive;

	PROCEDURE ExtOf (c: Cell; create: BOOLEAN): Ext;
	(* Пост: расширение ячейки или NIL (нет и create = FALSE, или нет памяти). *)
		VAR n: INTEGER; a: S.ADDRESS;
	BEGIN
		IF c.ext = 0 THEN
			IF ~create THEN RETURN NIL END;
			n := Alloc(0); IF n = 0 THEN RETURN NIL END;
			a := BlockAdr(n); Zero(a, 64); c.ext := n
		END;
		RETURN S.VAL(Ext, BlockAdr(c.ext))
	END ExtOf;

	PROCEDURE PushReady (kid, i: INTEGER);
		VAR b, first, len: S.ADDRESS; cells, n, t: INTEGER;
	BEGIN
		IF rqCount = rqCap THEN
			IF rqCap = 0 THEN cells := 1024 ELSE cells := rqCap * 2 END;
			b := Map(Pages(cells, 8)); ASSERT(b # 0, 103);
			IF rqCount > 0 THEN
				n := MIN(rqCount, rqCap - rqHead);
				first := rqHead; first := rq + first * 8; len := n; len := len * 8;
				S.MOVE(first, b, Lo(len));	(* SHORT на i386 дал бы SHORTINT *)
				IF n < rqCount THEN S.MOVE(rq, b + len, (rqCount - n) * 8) END
			END;
			IF rq # 0 THEN Unmap(rq, Pages(rqCap, 8)) END;
			rq := b; rqCap := cells; rqHead := 0
		END;
		t := rqHead + rqCount; IF t >= rqCap THEN DEC(t, rqCap) END;
		S.PUT(rq + t * 8, kid); S.PUT(rq + t * 8 + 4, i);
		INC(rqCount)
	END PushReady;

	PROCEDURE Hurry (on: BOOLEAN);
	(* Главный цикл выполняет действия Services не чаще раза в Loop.quantum мс (в окне 50, LinInit): исполнитель
	   с письмами или со сроком ближе nearMs снижает его до 1 мс, а когда работы нет — возвращает прежний.
	   Единственное место, где исполнитель обходит предел; демо своих правок quantum не делают. Loop.Loop
	   сверяет предел с временем от прошлого шага при каждом проходе, поэтому снижение действует сразу, а
	   письму из обработчика события GTK не приходится ждать до 50 мс. Если quantum сменил кто-то иной, то
	   возвращать нечего (проверка = 1). В консоли Loop не запущен, число никто не читает. *)
	BEGIN
		IF on THEN
			IF Loop.quantum > 1 THEN savedQ := Loop.quantum; Loop.quantum := 1 END
		ELSIF (Loop.quantum = 1) & (savedQ > 1) THEN
			Loop.quantum := savedQ
		END
	END Hurry;

	PROCEDURE Order (at: LONGINT);
	(* Действие исполнителя — на срок at (Services.now — сейчас), если оно не заказано раньше. *)
	BEGIN
		IF ~scheduled OR (at < schedAt) THEN
			scheduled := TRUE; schedAt := at; Services.DoLater(runner, at)
		END
	END Order;

	PROCEDURE Wake;
	BEGIN
		IF ~par & (runner # NIL) & ~running THEN Order(Services.now); Hurry(TRUE) END
	END Wake;

	(* --- очереди готовых акторов рабочих нитей (ADR 0079) ------------------------------------------------ *)

	PROCEDURE QGrow (q: W; need: INTEGER);
	(* Под q.qLock: места в кольце нити q не меньше need пар. *)
		VAR b, first, len: S.ADDRESS; cells, n: INTEGER;
	BEGIN
		IF q.qCap < need THEN
			IF q.qCap = 0 THEN cells := 1024 ELSE cells := q.qCap * 2 END;
			WHILE cells < need DO cells := cells * 2 END;
			b := Map(Pages(cells, 8)); ASSERT(b # 0, 103);
			IF q.qCount > 0 THEN
				n := MIN(q.qCount, q.qCap - q.qHead);
				first := q.qHead; first := q.q + first * 8; len := n; len := len * 8;
				S.MOVE(first, b, Lo(len));
				IF n < q.qCount THEN S.MOVE(q.q, b + len, (q.qCount - n) * 8) END
			END;
			IF q.q # 0 THEN Unmap(q.q, Pages(q.qCap, 8)) END;
			q.q := b; q.qCap := cells; q.qHead := 0
		END
	END QGrow;

	PROCEDURE QPushN (q: W; src: S.ADDRESS; n: INTEGER);
	(* n пар (вид, ячейка) с адреса src — в хвост очереди нити q под одним взятием замка (пачка главной нити). *)
		VAR j, t: INTEGER;
	BEGIN
		LockAt(S.ADR(q.qLock));
		QGrow(q, q.qCount + n);
		t := q.qHead + q.qCount; IF t >= q.qCap THEN DEC(t, q.qCap) END;
		FOR j := 0 TO n - 1 DO
			S.PUT(q.q + t * 8, NextAt(src + j * 8)); S.PUT(q.q + t * 8 + 4, NextAt(src + j * 8 + 4));
			INC(t); IF t = q.qCap THEN t := 0 END
		END;
		INC(q.qCount, n);
		UnlockAt(S.ADR(q.qLock))
	END QPushN;

	PROCEDURE QPush (q: W; kid, i: INTEGER);
	(* Актор (вид, ячейка) — в хвост очереди нити q. Очередь — кольцо вне кучи под спин-замком нити. *)
		VAR b, first, len: S.ADDRESS; cells, n, t: INTEGER;
	BEGIN
		LockAt(S.ADR(q.qLock));
		IF q.qCount = q.qCap THEN
			IF q.qCap = 0 THEN cells := 1024 ELSE cells := q.qCap * 2 END;
			b := Map(Pages(cells, 8)); ASSERT(b # 0, 103);
			IF q.qCount > 0 THEN
				n := MIN(q.qCount, q.qCap - q.qHead);
				first := q.qHead; first := q.q + first * 8; len := n; len := len * 8;
				S.MOVE(first, b, Lo(len));
				IF n < q.qCount THEN S.MOVE(q.q, b + len, (q.qCount - n) * 8) END
			END;
			IF q.q # 0 THEN Unmap(q.q, Pages(q.qCap, 8)) END;
			q.q := b; q.qCap := cells; q.qHead := 0
		END;
		t := q.qHead + q.qCount; IF t >= q.qCap THEN DEC(t, q.qCap) END;
		S.PUT(q.q + t * 8, kid); S.PUT(q.q + t * 8 + 4, i);
		INC(q.qCount);
		UnlockAt(S.ADR(q.qLock))
	END QPush;

	PROCEDURE QPop (q: W; OUT kid, i: INTEGER): BOOLEAN;
		VAR ok: BOOLEAN;
	BEGIN
		ok := FALSE;
		IF q.qCount > 0 THEN
			LockAt(S.ADR(q.qLock));
			IF q.qCount > 0 THEN
				S.GET(q.q + q.qHead * 8, kid); S.GET(q.q + q.qHead * 8 + 4, i);
				INC(q.qHead); IF q.qHead = q.qCap THEN q.qHead := 0 END;
				DEC(q.qCount); ok := TRUE
			END;
			UnlockAt(S.ADR(q.qLock))
		END;
		RETURN ok
	END QPop;

	PROCEDURE QSteal (me, v: W; OUT kid, i: INTEGER): BOOLEAN;
	(* Кража у нити v: половина её очереди (не больше stealMax), с головы; первый актор — результат, остальные — в очередь me. *)
		VAR n, j: INTEGER; ks, is: ARRAY stealMax OF INTEGER;
	BEGIN
		n := 0;
		IF (v.qCount > 0) & TryLockAt(S.ADR(v.qLock)) THEN
			n := MIN((v.qCount + 1) DIV 2, stealMax);
			IF v.qCount < n THEN n := v.qCount END;
			FOR j := 0 TO n - 1 DO
				S.GET(v.q + v.qHead * 8, ks[j]); S.GET(v.q + v.qHead * 8 + 4, is[j]);
				INC(v.qHead); IF v.qHead = v.qCap THEN v.qHead := 0 END
			END;
			DEC(v.qCount, n);
			UnlockAt(S.ADR(v.qLock))
		END;
		IF n = 0 THEN RETURN FALSE END;
		kid := ks[0]; i := is[0];
		IF ~(mutParStealDrop IN mutations) THEN
			FOR j := 1 TO n - 1 DO QPush(me, ks[j], is[j]) END
		END;
		INC(steals);
		RETURN TRUE
	END QSteal;

	PROCEDURE WakeSleepers;
	(* Работа появилась: разбудить спящую нить. Без спящих — одно чтение. *)
		VAR r: INTEGER;
	BEGIN
		Fence;
		IF (sleepers > 0) & (spinners = 0) THEN
			(* Крутящаяся нить сама увидит работу (перед сном она перечитывает очереди после sleepers); будить спящую
			   сигналом дорого (futex), поэтому один непринятый сигнал за раз: wakePend снимает проснувшаяся нить. *)
			VOs.hook.Lock(mu^);
			IF (sleepers > 0) & (wakePend = 0) THEN wakePend := 1; VOs.hook.Signal(cv^) END;
			VOs.hook.Unlock(mu^)
		END
	END WakeSleepers;

	PROCEDURE Schedule (kid, i: INTEGER);
	(* Ячейка стала готовой: в очередь нити, которая это увидела (место ближе к данным), нити вне исполнителя — по кругу. *)
		VAR w: W;
	BEGIN
		w := MyW();
		IF w = NIL THEN
			IF (bDepth > 0) & (Kernel.ThisThread() = extT) THEN
				(* пачка главной нити (ADR 0094): актор уже наш (sched = 1), в очередь нитей он встанет при публикации;
				   до неё ячейку не трогает ни одна нить, и строки кеша не ходят между ядрами на каждое письмо *)
				IF bN = extBatchCap THEN FlushMine END;
				S.PUT(bq + bN * 8, kid); S.PUT(bq + bN * 8 + 4, i); INC(bN);
				RETURN
			END;
			rr := (rr + 1) MOD nw; w := wrk[rr]
		END;
		QPush(w, kid, i);
		WakeSleepers
	END Schedule;

	PROCEDURE PublishBatch;
	(* Акторы пачки главной нити — в очереди нитей кусками по одному взятию замка очереди, затем пробуждение. *)
		VAR j, n, per, t: INTEGER;
	BEGIN
		n := bN; bN := 0;
		IF mutExtBatchLost IN mutations THEN n := n DIV 2 END;
		IF n = 0 THEN RETURN END;
		per := (n + nw - 1) DIV nw; j := 0;
		WHILE j < n DO
			rr := (rr + 1) MOD nw; t := MIN(n, j + per);
			QPushN(wrk[rr], bq + j * 8, t - j);
			j := t
		END;
		Fence;
		IF (n > 1) & (sleepers > 0) THEN	(* работа во всех очередях: будим всех спящих одним вызовом *)
			VOs.hook.Lock(mu^);
			IF sleepers > 0 THEN wakePend := 1; VOs.hook.Broadcast(cv^) END;
			VOs.hook.Unlock(mu^)
		ELSE WakeSleepers
		END
	END PublishBatch;

	PROCEDURE FlushMine;
	(* Вызов с главной нити при открытой пачке — публикует её; с прочих нитей ничего не делает. *)
	BEGIN
		IF (bN > 0) & par & (Kernel.ThisThread() = extT) THEN PublishBatch END
	END FlushMine;

	PROCEDURE WakePar (kid, i: INTEGER; c: Cell);
	(* Ячейке пришло письмо: если она не в очереди и не исполняется (sched = 0) — в очередь. Разбор «исполняется
	   или в очереди» держит исполнитель: он сбросит sched, только увидев пустые ящики, и перепроверит. *)
	BEGIN
		IF mutParNoSched IN mutations THEN Schedule(kid, i); RETURN END;
		IF (c.sched = 0) & (Xchg(S.ADR(c.sched), 1) = 0) THEN Schedule(kid, i) END
	END WakePar;

	PROCEDURE Deposit (w: W; c: Cell; n: INTEGER; sys: BOOLEAN);
	(* Блок n — в ящик ячейки c без замка: стек блоков, голова меняется Cas; получатель забирает всё Xchg и переворачивает.
	   w — нить отправителя (NIL — нить вне исполнителя): считает отправленное. *)
		VAR a: S.ADDRESS; old: INTEGER;
	BEGIN
		IF w # NIL THEN
			INC(w.sent); IF w.sent = cnt30 THEN w.sent := 0 END
		ELSE old := Xadd(S.ADR(extSent), 1)
		END;
		IF sys THEN a := S.ADR(c.sinbox) ELSE a := S.ADR(c.inbox) END;
		LOOP
			old := NextAtP(a);
			SetNext(BlockAdr(n), old);
			IF mutParPlainPush IN mutations THEN S.PUT(a, n); EXIT END;
			IF Cas(a, old, n) = old THEN EXIT END
		END
	END Deposit;

	PROCEDURE FlushBuf (w: W);
	(* Пачка нити w — в ящик получателя одной записью (Cas), получатель — в очередь, письма уходят из inflight ячейки. *)
		VAR a: S.ADDRESS; old, x, cnt, kid, i: INTEGER; c: Cell;
	BEGIN
		IF w.bufN = 0 THEN RETURN END;
		c := w.bufC; kid := w.bufKid; i := w.bufI; cnt := w.bufN;
		IF mutParBatchDrop IN mutations THEN w.bufTail := w.bufHead END;
		a := S.ADR(c.inbox);
		LOOP
			old := NextAtP(a);
			SetNext(BlockAdr(w.bufTail), old);
			IF Cas(a, old, w.bufHead) = old THEN EXIT END
		END;
		w.bufN := 0; w.bufHead := 0; w.bufTail := 0;
		WakePar(kid, i, c);
		x := Xadd(S.ADR(c.inflight), -cnt)
	END FlushBuf;

	PROCEDURE SysOk (c: Cell): BOOLEAN;
	(* Служебные письма разбираются: не ждёт перезапуска или уже останавливается. *)
		VAR f: SET;
	BEGIN
		f := BITS(c.flags);
		RETURN ~(fBackoff IN f) OR (fStopping IN f) OR (mutBackoffDeliver IN mutations)
	END SysOk;

	PROCEDURE MailOk (c: Cell): BOOLEAN;
	(* Письма ящика разбираются: не ждёт перезапуска и не ждёт детей. *)
	BEGIN
		RETURN (BITS(c.flags) * {fBackoff, fWaitKids} = {}) OR (mutBackoffDeliver IN mutations) & ~(fWaitKids IN BITS(c.flags))
	END MailOk;

	PROCEDURE Runnable (c: Cell): BOOLEAN;
	BEGIN
		RETURN (c.sh # 0) & SysOk(c) OR (c.mh # 0) & MailOk(c)
	END Runnable;

	PROCEDURE MakeReady (k: Kind; i: INTEGER; c: Cell);
	BEGIN
		IF par THEN WakePar(k.id, i, c); RETURN END;
		IF (BITS(c.flags) * {fReady, fRunning} = {}) & Runnable(c) THEN
			c.flags := ORD(BITS(c.flags) + {fReady}); PushReady(k.id, i); Wake
		END
	END MakeReady;

	PROCEDURE AppendMail (c: Cell; n: INTEGER);
		VAR e: Ext;
	BEGIN
		IF par THEN
			Deposit(MyW(), c, n, FALSE);
			IF c.ext # 0 THEN
				e := S.VAL(Ext, BlockAdr(c.ext));
				IF e.cap > 0 THEN n := Xadd(S.ADR(c.count), 1) END
			END;
			RETURN
		END;
		SetNext(BlockAdr(n), 0);
		IF c.mt = 0 THEN c.mh := n ELSE SetNext(BlockAdr(c.mt), n) END;
		c.mt := n; INC(c.count)
	END AppendMail;

	PROCEDURE AppendSys (c: Cell; n: INTEGER);
	BEGIN
		IF par THEN Deposit(MyW(), c, n, TRUE); RETURN END;
		SetNext(BlockAdr(n), 0);
		IF c.st = 0 THEN c.sh := n ELSE SetNext(BlockAdr(c.st), n) END;
		c.st := n
	END AppendSys;

	(* --- профиль акторов (ADR 0086) -------------------------------------------------------------------- *)

	PROCEDURE NowNs (): LONGINT;
	BEGIN
		RETURN Os.hook.NowNs()
	END NowNs;

	PROCEDURE Stamp (n: INTEGER);
	(* Метка «письмо отправлено» блока n; участок без таблицы (нет памяти) — без метки. *)
		VAR st: S.ADDRESS; u: LONGINT;
	BEGIN
		st := slabStamp[n DIV slabPlaces];
		IF st # 0 THEN
			u := (NowNs() DIV stampUnit) MOD 4294967296;
			IF u >= 2147483648 THEN u := u - 4294967296 END;
			S.PUT(st + 4 * (n MOD slabPlaces), SHORT(u))
		END
	END Stamp;

	PROCEDURE Delay (n: INTEGER; now: LONGINT): LONGINT;
	(* Нс от метки блока n до now; без метки — 0. *)
		VAR st: S.ADDRESS; x: INTEGER; u: LONGINT;
	BEGIN
		st := slabStamp[n DIV slabPlaces];
		IF st = 0 THEN RETURN 0 END;
		S.GET(st + 4 * (n MOD slabPlaces), x); u := x;
		IF u < 0 THEN u := u + 4294967296 END;
		RETURN (((now DIV stampUnit) - u) MOD 4294967296) * stampUnit
	END Delay;

	PROCEDURE AddTo (r: Pf; hNs, dNs: LONGINT; mail: INTEGER);
	BEGIN
		INC(r.msgs); INC(r.hNs, hNs); IF hNs > r.hMax THEN r.hMax := hNs END;
		INC(r.dSum, dNs); IF dNs > r.dMax THEN r.dMax := dNs END;
		IF mail >= 0 THEN INC(r.mailN); INC(r.mailSum, mail); IF mail > r.mailMax THEN r.mailMax := mail END END
	END AddTo;

	PROCEDURE Account (row, kid, mtype: INTEGER; hNs, dNs: LONGINT; mail: INTEGER);
	(* Одно письмо типа mtype разобрано: вид kid, строка нити row; mail < 0 — служебное письмо (длины ящика нет).
	   Строку нити пишет только эта нить: и по виду, и по типу письма (ADR 0198). *)
		VAR kx, tx: INTEGER;
	BEGIN
		IF mutations # {} THEN
			IF mutProfNoDelay IN mutations THEN dNs := 0 END;
			IF mutProfNoHandler IN mutations THEN hNs := 0 END;
			IF (mutProfMailOne IN mutations) & (mail >= 0) THEN mail := 1 END
		END;
		IF kid >= pfKinds THEN kx := pfKinds - 1 ELSE kx := kid END;
		AddTo(S.VAL(Pf, pf + (row * pfKinds + kx) * pfRecBytes), hNs, dNs, mail);
		IF mut2ProfTypeAsKind IN mutations2 THEN mtype := kid END;
		IF mtype >= pfTypes THEN tx := pfTypes - 1 ELSIF mtype < 0 THEN tx := 0 ELSE tx := mtype END;
		AddTo(S.VAL(Pf, pf + pfBytes + (row * pfTypes + tx) * pfRecBytes), hNs, dNs, mail)
	END Account;

	PROCEDURE MakeBlock (mtype: INTEGER; src: S.ADDRESS; used: INTEGER; IN from: Ref; rid: INTEGER): INTEGER;
	(* Пост: номер блока с копией used байт записи типа mtype (остаток и
	   заполнители — нули) или 0 — нет памяти. *)
		VAR mt: MsgType; n, g: INTEGER; a, p: S.ADDRESS; b: BH;
	BEGIN
		mt := types[mtype];
		n := Alloc(mt.cls);
		IF n = 0 THEN RETURN 0 END;
		IF profOn THEN Stamp(n) END;
		a := BlockAdr(n); b := S.VAL(BH, a);
		b.mtype := mtype; b.len := used; b.rid := rid; b.from := from;
		p := a + headBytes;
		IF used > 0 THEN S.MOVE(src, p, used) END;
		IF used < mt.size THEN Zero(p + used, mt.size - used) END;
		g := 0;
		WHILE g < mt.ngaps DO
			IF mt.gaps[g] < used THEN Zero(p + mt.gaps[g], mt.gaps[g + 1]) END;
			INC(g, 2)
		END;
		RETURN n
	END MakeBlock;

	PROCEDURE UsedLen (IN m: Msg; mt: MsgType): INTEGER;
		VAR n, j: INTEGER; a: S.ADDRESS; ch: SHORTINT; sc: BYTE;
	BEGIN
		n := m.Used();
		IF n < 0 THEN
			IF mt.tail >= 0 THEN
				a := S.ADR(m) + mt.tail; j := 0;
				IF mt.tailCh = 2 THEN
					LOOP IF j = mt.tailLen THEN EXIT END; S.GET(a + 2 * j, ch); IF ch = 0 THEN INC(j); EXIT END; INC(j) END
				ELSE
					LOOP IF j = mt.tailLen THEN EXIT END; S.GET(a + j, sc); IF sc = 0 THEN INC(j); EXIT END; INC(j) END
				END;
				n := mt.tail + j * mt.tailCh
			ELSE n := mt.size
			END
		END;
		IF n > mt.size THEN n := mt.size END;
		RETURN n
	END UsedLen;

	PROCEDURE Self (OUT r: Ref);
	(* Пост: адрес актора, чьё письмо разбирается, или пустой. *)
		VAR w: W;
	BEGIN
		IF par THEN
			w := MyW();
			IF (w # NIL) & (w.curKid # 0) THEN r := w.curRef ELSE Clear(r) END
		ELSIF curK # NIL THEN r := curRef ELSE Clear(r)
		END
	END Self;

	PROCEDURE InReceive (): BOOLEAN;
	(* Идёт Receive на этой нити (в многонитевом режиме — на рабочей). *)
		VAR w: W;
	BEGIN
		IF par THEN w := MyW(); RETURN (w # NIL) & (w.curKid # 0) END;
		RETURN curK # NIL
	END InReceive;

	PROCEDURE CurBlock (): INTEGER;
	(* Номер блока письма, которое разбирается на этой нити; 0 — нет. *)
		VAR w: W;
	BEGIN
		IF par THEN
			w := MyW();
			IF w = NIL THEN RETURN 0 END;
			RETURN w.curBlk
		END;
		RETURN curBlk
	END CurBlock;

	(* --- мёртвая почта письмом --------------------------------------------------- *)

	PROCEDURE ^ DeadNow (): INTEGER;
	PROCEDURE ^ HungNow (): INTEGER;

	PROCEDURE Report0 (mtype, reason: INTEGER; IN to, from: Ref);
	(* Письмо DeadLetter наблюдателю мёртвой почты: без выделений (блок из
	   пула), не чаще dlPerSec в секунду; письмо, не ушедшее самому
	   наблюдателю, не сообщается. *)
		VAR dl: DeadLetter; none: Ref; now, n: INTEGER; k: Kind; c: Cell; e: Ext;
	BEGIN
		IF (dlWatcher.kind = 0) OR (mutNoDeadLetter IN mutations) OR Same(to, dlWatcher) THEN RETURN END;
		IF ~Occupied(dlWatcher, k, c) OR (fStopping IN BITS(c.flags)) THEN RETURN END;
		now := DeadNow();
		IF (now - dlStart) MOD ms30 >= 1000 THEN dlStart := now; dlN := 0 END;
		IF (dlN >= dlPerSec) & ~(mutNoDeadLimit IN mutations) THEN INC(deadDropped); RETURN END;
		IF c.ext # 0 THEN
			e := S.VAL(Ext, BlockAdr(c.ext));
			IF (e.cap > 0) & (c.count >= e.cap) THEN INC(deadDropped); RETURN END
		END;
		INC(dlN);
		dl.to := to; dl.from := from; dl.mtype := mtype; dl.reason := reason;
		IF mutOneReason IN mutations THEN dl.reason := deadActor END;
		Clear(none);
		n := MakeBlock(tDead, S.ADR(dl), SIZE(DeadLetter), none, 0);
		IF n = 0 THEN INC(refused); RETURN END;
		AppendMail(c, n); MakeReady(k, dlWatcher.i, c);
		INC(deadLetters)
	END Report0;

	PROCEDURE Report (mtype, reason: INTEGER; IN to, from: Ref);
	BEGIN
		IF dbg # NIL THEN dbg(evDead, to, from, mtype, reason) END;
		IF par THEN
			IF dlWatcher.kind # 0 THEN SlowLock; Report0(mtype, reason, to, from); SlowUnlock END
		ELSE Report0(mtype, reason, to, from)
		END
	END Report;

	PROCEDURE SetDeadLetters* (IN watcher: Ref; perSec: INTEGER);
	(** Наблюдатель мёртвой почты: каждое недоставленное письмо (адресат не
		жив, ящик полон, ответ после тайм-аута, письма в ящике кончившегося
		актора, таймер мёртвому, Undelivered) приходит ему письмом
		DeadLetter — не больше perSec в секунду, остальные считаются в
		deadDropped. Счётчики dead, full, late не меняются. Пустой watcher —
		писем нет. Пред: perSec > 0 — 20. *)
	BEGIN
		ASSERT(perSec > 0, 20);
		dlWatcher := watcher; dlPerSec := perSec; dlN := 0; dlStart := DeadNow()
	END SetDeadLetters;

	PROCEDURE Undelivered* (IN to: Ref; IN m: Msg; reason: INTEGER);
	(** Сообщает наблюдателю мёртвой почты о письме m, которое не дошло до to
		вне этого модуля (сеть: reason = remoteLost). Без выделений, кроме
		первой встречи типа. *)
		VAR me: Ref; res, no: INTEGER; t: Kernel.Type;
	BEGIN
		t := Kernel.TypeOf(m); no := TypeNo(t);
		IF no = 0 THEN no := Learn(t, res) END;
		Self(me);
		Report(no, reason, to, me)
	END Undelivered;

	PROCEDURE TypeName* (mtype: INTEGER; OUT name: ARRAY OF CHAR);
	(** Имя типа письма по номеру словаря (DeadLetter.mtype): «Модуль.Тип»;
		неизвестный номер — пустая строка. Без выделений. *)
		VAR mn, tn: Kernel.Name; i, j: INTEGER; t: Kernel.Type;
	BEGIN
		name[0] := 0X;
		IF (mtype <= 0) OR (mtype >= nTypes) THEN RETURN END;
		t := types[mtype].typ;
		Kernel.GetModName(t.mod, mn); Kernel.GetTypeName(t, tn);
		j := 0; i := 0;
		WHILE (mn[i] # 0X) & (j < LEN(name) - 1) DO name[j] := mn[i]; INC(i); INC(j) END;
		IF j < LEN(name) - 1 THEN name[j] := "."; INC(j) END;
		i := 0; WHILE (tn[i] # 0X) & (j < LEN(name) - 1) DO name[j] := tn[i]; INC(i); INC(j) END;
		name[j] := 0X
	END TypeName;

	PROCEDURE DropMail (n: INTEGER; IN to: Ref);
	(* Блоки цепочки писем кончившегося актора: в dead и наблюдателю, свободны. *)
		VAR nx: INTEGER; b: BH;
	BEGIN
		WHILE n # 0 DO
			b := S.VAL(BH, BlockAdr(n)); nx := b.next;
			Report(b.mtype, deadActor, to, b.from);
			Free(n); INC(dead); n := nx
		END
	END DropMail;

	PROCEDURE SendPar (IN to: Ref; IN m: Msg; rid: INTEGER; IN from: Ref): BOOLEAN;
	(* Письмо в многонитевом режиме: без замков. Отправитель на время записи числится в inflight ячейки: Finish
	   ждёт его, прежде чем освободить ячейку (иначе письмо ушло бы следующему жильцу). Проверка поколения идёт
	   после увеличения inflight, поэтому видит поколение, поставленное Finish до ожидания. *)
		VAR k: Kind; c: Cell; e: Ext; t: Kernel.Type; no, n, res, x: INTEGER; w: W; capped: BOOLEAN;
	BEGIN
		t := Kernel.TypeOf(m); no := TypeNo(t);
		IF no = 0 THEN
			SlowLock;
			no := Learn(t, res);
			IF no = 0 THEN lastRes := res; INC(refused); SlowUnlock; RETURN FALSE END;
			SlowUnlock
		END;
		IF to.node = 0 THEN k := Find(to.kind) ELSE k := NIL END;
		IF (k # NIL) & (to.i >= 0) & (to.i < k.hi) THEN
			c := CellOf(k, to.i);
			x := Xadd(S.ADR(c.inflight), 1);
			IF (c.gen = to.gen) & ODD(to.gen) & ~(fStopping IN BITS(c.flags)) THEN
				capped := FALSE;
				IF c.ext # 0 THEN
					e := S.VAL(Ext, BlockAdr(c.ext));
					IF e.cap > 0 THEN
						IF c.count >= e.cap THEN
							x := Xadd(S.ADR(c.inflight), -1);
							SlowLock; lastRes := mailboxFull; INC(full); Report(no, mailboxFull, to, from); SlowUnlock;
							RETURN FALSE
						END;
						capped := TRUE
					END
				END;
				n := MakeBlock(no, S.ADR(m), UsedLen(m, types[no]), from, rid);
				IF n = 0 THEN
					x := Xadd(S.ADR(c.inflight), -1);
					SlowLock; lastRes := noMemory; INC(refused); SlowUnlock;
					RETURN FALSE
				END;
				IF testDelayUs > 0 THEN Os.hook.SleepUs(testDelayUs) END;
				w := MyW();
				IF (w # NIL) & ~capped THEN
					(* Второе письмо подряд тому же получателю в одном Receive начинает пачку: она уходит одной записью в
					   ящик (FlushBuf); inflight держится до этого. Первое письмо идёт сразу — письма в разные ячейки,
					   как в кольце, пачек не заводят и ничего не теряют по скорости. *)
					IF (w.bufN > 0) & ((w.bufC # c) OR (w.bufN >= batchMax)) THEN FlushBuf(w); w.lastC := NIL END;
					IF (w.bufN > 0) OR (w.lastC = c) THEN
						IF w.bufN = 0 THEN w.bufC := c; w.bufKid := to.kind; w.bufI := to.i; w.bufHead := 0; w.bufTail := n END;
						SetNext(BlockAdr(n), w.bufHead); w.bufHead := n; INC(w.bufN);
						INC(w.sent); IF w.sent = cnt30 THEN w.sent := 0 END;
						IF dbg # NIL THEN dbg(evSend, to, from, no, 0) END;
						RETURN TRUE
					END;
					w.lastC := c
				END;
				Deposit(w, c, n, FALSE);
				IF capped THEN x := Xadd(S.ADR(c.count), 1) END;
				WakePar(to.kind, to.i, c);
				x := Xadd(S.ADR(c.inflight), -1);
				IF dbg # NIL THEN dbg(evSend, to, from, no, 0) END;
				RETURN TRUE
			END;
			x := Xadd(S.ADR(c.inflight), -1)
		END;
		SlowLock; lastRes := deadActor; INC(dead); Report(no, deadActor, to, from); SlowUnlock;
		RETURN FALSE
	END SendPar;

	PROCEDURE Send (IN to: Ref; IN m: Msg; rid: INTEGER; IN from: Ref): BOOLEAN;
		VAR k: Kind; c: Cell; e: Ext; t: Kernel.Type; no, n, res: INTEGER;
	BEGIN
		IF par THEN RETURN SendPar(to, m, rid, from) END;
		t := Kernel.TypeOf(m); no := TypeNo(t);
		IF no = 0 THEN
			no := Learn(t, res);
			IF no = 0 THEN lastRes := res; INC(refused); RETURN FALSE END
		END;
		IF ~Occupied(to, k, c) OR (fStopping IN BITS(c.flags)) THEN lastRes := deadActor; INC(dead); Report(no, deadActor, to, from); RETURN FALSE END;
		IF c.ext # 0 THEN
			e := S.VAL(Ext, BlockAdr(c.ext));
			IF (e.cap > 0) & (c.count >= e.cap) THEN lastRes := mailboxFull; INC(full); Report(no, mailboxFull, to, from); RETURN FALSE END
		END;
		n := MakeBlock(no, S.ADR(m), UsedLen(m, types[no]), from, rid);
		IF n = 0 THEN lastRes := noMemory; INC(refused); RETURN FALSE END;
		AppendMail(c, n); MakeReady(k, to.i, c);
		IF dbg # NIL THEN dbg(evSend, to, from, no, 0) END;
		RETURN TRUE
	END Send;

	PROCEDURE Tell* (IN to: Ref; IN m: Msg): BOOLEAN;
	(** Кладёт копию письма в ящик адресата; отправитель — актор, чьё письмо
		сейчас разбирается (вне Receive — никто). Письма одному адресату от
		одного отправителя приходят в порядке Tell.
		Пост: TRUE — письмо в ящике; FALSE — отказ, причина в lastRes:
		deadActor (dead), mailboxFull (full), hasPointers/notPortable/
		tooBig/noMemory (refused). *)
		VAR me: Ref;
	BEGIN
		Self(me);
		RETURN Send(to, m, 0, me)
	END Tell;

	PROCEDURE TellFrom* (IN to: Ref; IN m: Msg; IN from: Ref): BOOLEAN;
	(** Как Tell, но отправитель задан: для надстроек, что шлют от имени актора вне его Receive (ящик задачи ActorVTask).
		Ответ на запрос (Reply) уйдёт на from. Пост: как у Tell. *)
	BEGIN
		RETURN Send(to, m, 0, from)
	END TellFrom;

	PROCEDURE Sys (k: Kind; i: INTEGER; c: Cell; mtype: INTEGER; src: S.ADDRESS; size: INTEGER);
	(* Служебное письмо в служебную цепочку; без памяти — теряется (refused). *)
		VAR n: INTEGER; none: Ref;
	BEGIN
		Clear(none);
		n := MakeBlock(mtype, src, size, none, 0);
		IF n = 0 THEN INC(refused) ELSE AppendSys(c, n); MakeReady(k, i, c) END
	END Sys;

	PROCEDURE PushFree (k: Kind; i: INTEGER);
	(* Ячейка i — в стек свободных вида k без замка: голова меняется Cas. Кладущих много, берёт под замком fl один, поэтому
	   между чтением головы и её заменой никто не успеет взять и положить ту же ячейку снова (ABA) — метка не нужна. Класть
	   ячейку должен ровно один: тот, кто увидел (freedBit, 0) в hold (Finish, Release, Requeue). *)
		VAR a: S.ADDRESS; old: INTEGER; c: Cell;
	BEGIN
		c := CellOf(k, i); a := S.ADR(k.free);
		IF mutParFreePlain IN mutations THEN c.next := k.free; k.free := i; RETURN END;
		LOOP
			old := NextAtP(a);
			c.next := old;
			IF Cas(a, old, i) = old THEN EXIT END
		END
	END PushFree;

	PROCEDURE FreeCells* (k: Kind): INTEGER;
	(** Ячеек в стеке свободных вида k (для тестов; пока никто не рождает и не останавливает). Занятых и свободных вместе — hi. *)
		VAR n, i: INTEGER;
	BEGIN
		n := 0; i := k.free;
		WHILE (i >= 0) & (n <= k.hi) DO INC(n); i := CellOf(k, i).next END;
		RETURN n
	END FreeCells;

	PROCEDURE NewCell (k: Kind; OUT i: INTEGER): BOOLEAN;
	(* Ячейку выдаёт один за раз на вид (fl): снять голову стека свободных (Cas против кладущих) или, если стек пуст, взять
	   новую (рост hi и кусков). Поле ячейки пишет потом тот, кому она выдана. *)
		VAR c: Cell; a: S.ADDRESS; h, nx, x: INTEGER;
	BEGIN
		a := S.ADR(k.free);
		IF ~(mutParPopPlain IN mutations) THEN LockAt(S.ADR(k.fl)) END;
		LOOP
			h := NextAtP(a);
			IF h < 0 THEN
				IF (k.hi = k.nch * chunkCells) & ~AddChunk(k) THEN
					IF ~(mutParPopPlain IN mutations) THEN UnlockAt(S.ADR(k.fl)) END;
					RETURN FALSE
				END;
				i := k.hi; S.PUT(S.ADR(k.hi), i + 1);	(* hi — после куска: читатели без замка (Occupied) видят готовую ячейку *)
				EXIT
			END;
			c := CellOf(k, h); nx := c.next;
			IF mutParPopPlain IN mutations THEN k.free := nx; i := h; EXIT END;
			IF Cas(a, h, nx) = h THEN
				i := h;
				(* следующая свободная ячейка — вероятно, следующее рождение; её строки у ядра нити, что её освободила *)
				IF nx >= 0 THEN PrefetchW(S.VAL(S.ADDRESS, CellOf(k, nx))); PrefetchW(StateAdr(k, nx)) END;
				EXIT
			END
		END;
		IF ~(mutParPopPlain IN mutations) THEN UnlockAt(S.ADR(k.fl)) END;
		c := CellOf(k, i);
		c.next := 0; c.flags := 0; c.mh := 0; c.mt := 0; c.sh := 0; c.st := 0; c.count := 0; c.ext := 0; c.hold := 0;
		c.inbox := 0; c.sinbox := 0; c.sched := 0;	(* inflight не трогаем: запоздавшие отправители прежнего жильца ещё могут его менять *)
		Zero(StateAdr(k, i), k.size);
		IF k.heap THEN k.objs[i DIV chunkCells][i MOD chunkCells] := NIL END;
		INC(c.gen); x := Xadd(S.ADR(k.live), 1);
		RETURN TRUE
	END NewCell;

	PROCEDURE ^ Stop* (IN r: Ref): BOOLEAN;

	PROCEDURE SpawnXX (k: Kind; IN parent: Ref; argSrc: S.ADDRESS; argTyp: Kernel.Type; obj: ANYPTR; claim: BOOLEAN; OUT r: Ref): BOOLEAN;
		VAR i, ano, an, res: INTEGER; c, pc: Cell; e, pe: Ext; pk: Kind; ln: Link; none: Ref;
	BEGIN
		Clear(r); Clear(none); an := 0;
		IF argTyp # NIL THEN
			ano := Learn(argTyp, res);
			IF ano = 0 THEN lastRes := res; INC(refused); RETURN FALSE END
		END;
		IF ~NewCell(k, i) THEN lastRes := noMemory; INC(refused); RETURN FALSE END;
		c := CellOf(k, i);
		r.node := 0; r.kind := k.id; r.i := i; r.gen := c.gen;
		IF k.heap THEN k.objs[i DIV chunkCells][i MOD chunkCells] := obj END;
		IF argTyp # NIL THEN
			an := MakeBlock(ano, argSrc, types[ano].size, none, 0);
			e := ExtOf(c, TRUE);
			IF (an = 0) OR (e = NIL) THEN Free(an); lastRes := noMemory; INC(refused); IF Stop(r) THEN END; RETURN FALSE END;
			e.ab := an
		END;
		IF Occupied(parent, pk, pc) THEN
			e := ExtOf(c, TRUE); pe := ExtOf(pc, TRUE); an := Alloc(0);
			IF (e = NIL) OR (pe = NIL) OR (an = 0) THEN Free(an); lastRes := noMemory; INC(refused); IF Stop(r) THEN END; RETURN FALSE END;
			e.pk := parent.kind; e.pi := parent.i; e.pg := parent.gen;
			ln := S.VAL(Link, BlockAdr(an)); ln.r := r; ln.next := pe.ch; pe.ch := an
		END;
		IF claim & par THEN c.sched := 1 END;	(* ячейка занята до Unclaim: Started разбирают, когда надстройка всё подготовила *)
		Sys(k, i, c, tStarted, 0, 0);
		IF argTyp # NIL THEN
			e := ExtOf(c, FALSE);
			an := Alloc(types[ano].cls);
			IF an # 0 THEN S.MOVE(BlockAdr(e.ab), BlockAdr(an), headBytes + types[ano].size); AppendSys(c, an) END
		END;
		RETURN TRUE
	END SpawnXX;

	PROCEDURE SpawnX (k: Kind; IN parent: Ref; argSrc: S.ADDRESS; argTyp: Kernel.Type; obj: ANYPTR; claim: BOOLEAN; OUT r: Ref): BOOLEAN;
		VAR res0: BOOLEAN;
	BEGIN
		IF par & (argTyp = NIL) & (parent.kind = 0) THEN
			res0 := SpawnXX(k, parent, argSrc, argTyp, obj, claim, r)	(* без родителя и аргумента — ни словаря типов, ни списка детей: замка не нужно *)
		ELSE
			SlowLock; res0 := SpawnXX(k, parent, argSrc, argTyp, obj, claim, r); SlowUnlock
		END;
		RETURN res0
	END SpawnX;

	PROCEDURE Spawn* (k: Kind; IN parent: Ref; OUT r: Ref): BOOLEAN;
	(** Новый актор вида k; parent — родитель (пустой — без родителя). Первым
		письмом актор получает Started.
		Пред: k # NIL — 20.
		Пост: TRUE — r адресует новый актор; FALSE — нет памяти (lastRes). *)
	BEGIN
		ASSERT(k # NIL, 20);
		RETURN SpawnX(k, parent, 0, NIL, NIL, FALSE, r)
	END Spawn;

	PROCEDURE SpawnClaimed* (k: Kind; IN parent: Ref; OUT r: Ref): BOOLEAN;
	(** Как Spawn, но ячейка новая занята (Claim) до Unclaim(r, FALSE): Started не разбирается, пока надстройка не подготовила
		состояние и записи о нём (ADR 0079: подъём зерна без общего замка). Вне режима нитей — как Spawn. Пред: k # NIL — 20.
		Пост: TRUE — занята, парный Unclaim обязателен. *)
	BEGIN
		ASSERT(k # NIL, 20);
		RETURN SpawnX(k, parent, 0, NIL, NIL, TRUE, r)
	END SpawnClaimed;

	PROCEDURE SpawnWith* (k: Kind; IN parent: Ref; IN arg: Msg; obj: ANYPTR; OUT r: Ref): BOOLEAN;
	(** То же с параметрами создания: arg — запись без указателей, приходит
		письмом сразу после Started (и после каждого перезапуска); obj —
		объект владельца, отдаётся в State.Init (только вид с указателями).
		Пред: k # NIL — 20; obj = NIL или k.heap — 21. *)
	BEGIN
		ASSERT(k # NIL, 20); ASSERT((obj = NIL) OR k.heap, 21);
		RETURN SpawnX(k, parent, S.ADR(arg), Kernel.TypeOf(arg), obj, FALSE, r)
	END SpawnWith;

	PROCEDURE ^ NewTimer (what, blk: INTEGER; IN to: Ref; ms: INTEGER; OUT id: INTEGER): BOOLEAN;
	PROCEDURE ^ Cancel* (id: INTEGER): BOOLEAN;

	PROCEDURE DoStop (IN r: Ref; k: Kind; c: Cell);
	(* Остановка актора, у которого флаг fStopping уже стоит: дети, ожидание детей, Stopping. *)
		VAR e: Ext; n, nx, id: INTEGER; ln: Link;
	BEGIN
		e := ExtOf(c, FALSE);
		IF (e # NIL) & (e.ch # 0) & ~(mutStopNoWait IN mutations) THEN
			c.flags := ORD(BITS(c.flags) + {fWaitKids});
			n := e.ch;
			WHILE n # 0 DO
				ln := S.VAL(Link, BlockAdr(n)); nx := ln.next;
				IF Stop(ln.r) THEN END;
				n := nx
			END;
			e := ExtOf(c, FALSE);
			IF (k.stopWaitMs > 0) & ~(mutNoStopLimit IN mutations) & NewTimer(sStopWait, 0, r, k.stopWaitMs, id) THEN e.wt := id END
		ELSE
			Sys(k, r.i, c, tStopping, 0, 0)
		END
	END DoStop;

	PROCEDURE SetStopping (c: Cell): BOOLEAN;
	(* Ставит флаг остановки атомарно (Cas, он же барьер: флаг виден отправителям до чтения inflight — Деккер). Пост: TRUE —
	   флаг поставил этот вызов; FALSE — уже стоял (останавливает другой). *)
		VAR f: INTEGER;
	BEGIN
		LOOP
			f := c.flags;
			IF fStopping IN BITS(f) THEN RETURN FALSE END;
			IF Cas(S.ADR(c.flags), f, ORD(BITS(f) + {fStopping})) = f THEN RETURN TRUE END
		END
	END SetStopping;

	PROCEDURE StopX (IN r: Ref): BOOLEAN;
		VAR k: Kind; c: Cell;
	BEGIN
		IF ~Occupied(r, k, c) OR ~SetStopping(c) THEN RETURN FALSE END;
		DoStop(r, k, c);
		RETURN TRUE
	END StopX;

	PROCEDURE Stop* (IN r: Ref): BOOLEAN;
	(** Останавливает актор: письма ему больше не принимаются. Без детей он
		получает Stopping (раньше своих писем, но после текущего). С детьми —
		сначала останавливаются дети (каждый так же, со своими детьми), сам
		актор своих писем больше не разбирает и получает Stopping, когда
		кончился последний ребёнок, но не позже stopWaitMs своего вида
		(SetStopWait; stopTimeouts). После Stopping ячейка освобождается:
		оставшиеся письма — в dead (и наблюдателю мёртвой почты), наблюдатели
		получают Terminated.
		Пост: TRUE — актор был жив и останавливается; FALSE — уже нет. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := StopX(r); SlowUnlock;
		RETURN res0
	END Stop;

	PROCEDURE KillX (IN r: Ref): BOOLEAN;
	(* Метка fKilled актору и его детям (рекурсивно), затем остановка, как StopX. *)
		VAR k: Kind; c: Cell; e: Ext; f, n, nx: INTEGER; ln: Link; x: BOOLEAN;
	BEGIN
		IF ~Occupied(r, k, c) THEN RETURN FALSE END;
		REPEAT f := c.flags UNTIL (fKilled IN BITS(f)) OR (Cas(S.ADR(c.flags), f, ORD(BITS(f) + {fKilled})) = f);
		e := ExtOf(c, FALSE);
		IF e # NIL THEN
			n := e.ch;
			WHILE n # 0 DO ln := S.VAL(Link, BlockAdr(n)); nx := ln.next; x := KillX(ln.r); n := nx END
		END;
		IF ~SetStopping(c) THEN RETURN FALSE END;
		DoStop(r, k, c);
		RETURN TRUE
	END KillX;

	PROCEDURE Kill* (IN r: Ref): BOOLEAN;
	(** Как Stop, но актор и его дети кончаются без обработчика Stopping: падение процесса «без кода» (ActorVSim.SetKill,
		ADR 0161). Письма в ящиках — в мёртвую почту, наблюдатели получают Terminated, как после Stop. Актор, который уже
		останавливается, тоже не получит Stopping.
		Пост: TRUE — актор был жив и останавливается; FALSE — уже нет. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := KillX(r); SlowUnlock;
		RETURN res0
	END Kill;

	PROCEDURE KidsDone (k: Kind; i: INTEGER; c: Cell; e: Ext);
	(* Дети остановленного актора кончились (или срок вышел): ему Stopping. *)
		VAR okc: BOOLEAN;
	BEGIN
		c.flags := ORD(BITS(c.flags) - {fWaitKids});
		IF e.wt # 0 THEN okc := Cancel(e.wt); e.wt := 0 END;
		Sys(k, i, c, tStopping, 0, 0)
	END KidsDone;

	PROCEDURE Unlink (VAR head: INTEGER; IN r: Ref);
	(* Убирает из цепочки связей первую с адресом r. *)
		VAR n, prev, nx: INTEGER; ln: Link;
	BEGIN
		n := head; prev := 0;
		WHILE n # 0 DO
			ln := S.VAL(Link, BlockAdr(n)); nx := ln.next;
			IF Same(ln.r, r) THEN
				IF prev = 0 THEN head := nx ELSE SetNext(BlockAdr(prev), nx) END;
				Free(n); RETURN
			END;
			prev := n; n := nx
		END
	END Unlink;

	PROCEDURE Take (c: Cell; sys: BOOLEAN);
	(* Многонитевой режим, получатель: входящий ящик целиком — в хвост своей цепочки в порядке прихода. *)
		VAR a: S.ADDRESS; chain, rev, nx, last: INTEGER;
	BEGIN
		IF sys THEN a := S.ADR(c.sinbox) ELSE a := S.ADR(c.inbox) END;
		chain := Xchg(a, 0);
		IF chain # 0 THEN
			rev := 0; last := chain;	(* самое новое письмо станет хвостом *)
			IF profOn & ~sys & (c.mt = 0) THEN c.mlen := 0 END;
			WHILE chain # 0 DO
				nx := NextAt(BlockAdr(chain)); SetNext(BlockAdr(chain), rev); rev := chain; chain := nx;
				IF profOn & ~sys THEN INC(c.mlen) END
			END;
			IF sys THEN
				IF c.st = 0 THEN c.sh := rev ELSE SetNext(BlockAdr(c.st), rev) END;
				c.st := last
			ELSE
				IF c.mt = 0 THEN c.mh := rev ELSE SetNext(BlockAdr(c.mt), rev) END;
				c.mt := last
			END
		END
	END Take;

	PROCEDURE Finish (k: Kind; i: INTEGER);
	(* Освобождает ячейку остановленного актора. *)
		VAR c, wc: Cell; e, pe: Ext; me, pr: Ref; n, nx, r: INTEGER; ln: Link; wk, pk: Kind; term: Terminated; locked: BOOLEAN;
	BEGIN
		c := CellOf(k, i);
		me.node := 0; me.kind := k.id; me.i := i; me.gen := c.gen;
		locked := FALSE;
		IF par THEN
			(* Поколение — первым: отправители после этого отказывают; ждём тех, кто уже внутри Send, и забираем ящики. *)
			r := Xchg(S.ADR(c.gen), c.gen + 1);	(* с барьером: поколение видно отправителям до чтения inflight *)
			(* Ячейка без расширения (ни детей, ни наблюдателей, ни таймеров, ни родителя) освобождается без общего замка. Деккер:
			   всякий, кто создаёт расширение чужой ячейки (Spawn с родителем, Watch, SetCapacity), делает это под замком редких
			   операций, и первое, что он делает, — Xadd(slowUsers) с барьером, а потом читает поколение; мы пишем поколение
			   (барьер), а потом читаем slowUsers и ext: либо видим его (берём замок и ждём), либо он видит наше поколение и
			   расширения не создаёт. *)
			IF (NextAtP(S.ADR(slowUsers)) # 0) OR (NextAtP(S.ADR(c.ext)) # 0) THEN SlowLock; locked := TRUE END;
			WHILE (NextAtP(S.ADR(c.inflight)) > 0) & ~(mutParNoInflight IN mutations) DO VOs.hook.Yield END;
			Take(c, FALSE); Take(c, TRUE);
			(* письма, не дошедшие до разбора, пропадают: для счёта «в пути» они разобраны *)
			n := c.mh; r := 0; WHILE n # 0 DO INC(r); n := NextAt(BlockAdr(n)) END;
			n := c.sh; WHILE n # 0 DO INC(r); n := NextAt(BlockAdr(n)) END;
			IF Xchg(S.ADR(c.restartReq), 0) # 0 THEN INC(r) END;
			IF r > 0 THEN n := Xadd(S.ADR(extDone), r) END
		END;
		DropMail(c.mh, me); c.mh := 0; c.mt := 0; c.count := 0;
		n := FreeChain(c.sh); c.sh := 0; c.st := 0;
		IF c.ext # 0 THEN
			e := S.VAL(Ext, BlockAdr(c.ext));
			DropMail(e.xh, me); e.xh := 0; Free(e.ab);
			IF e.wt # 0 THEN IF Cancel(e.wt) THEN END; e.wt := 0 END;
			IF e.bt # 0 THEN IF Cancel(e.bt) THEN END; e.bt := 0 END;
			term.who := me;
			n := e.wh;
			WHILE n # 0 DO
				ln := S.VAL(Link, BlockAdr(n)); nx := ln.next;
				IF Occupied(ln.r, wk, wc) & ~(fStopping IN BITS(wc.flags)) THEN
					Sys(wk, ln.r.i, wc, tTerminated, S.ADR(term) , SIZE(Terminated))
				END;
				Free(n); n := nx
			END;
			n := e.ch;
			WHILE n # 0 DO
				ln := S.VAL(Link, BlockAdr(n)); nx := ln.next;
				IF Stop(ln.r) THEN END;
				Free(n); n := nx
			END;
			pr.node := 0; pr.kind := e.pk; pr.i := e.pi; pr.gen := e.pg;
			IF (e.pk # 0) & Occupied(pr, pk, wc) & (wc.ext # 0) THEN
				pe := S.VAL(Ext, BlockAdr(wc.ext)); Unlink(pe.ch, me);
				IF (fWaitKids IN BITS(wc.flags)) & (pe.ch = 0) & ~(mutKidsFirstLost IN mutations) THEN KidsDone(pk, pr.i, wc, pe) END
			END;
			Free(c.ext); c.ext := 0
		END;
		IF k.heap THEN k.objs[i DIV chunkCells][i MOD chunkCells] := NIL END;
		IF ~par THEN INC(c.gen) END;
		c.flags := 0; n := Xadd(S.ADR(k.live), -1);
		IF Xadd(S.ADR(c.hold), freedBit) = 0 THEN PushFree(k, i) END;	(* метка «освобождена» — одним Xadd со счётом держателей: ровно тот, кто видит (метка, 0), кладёт ячейку; в режиме нитей держатель есть (Finish зовёт ProcessPar), кладёт его Requeue *)
		IF locked THEN SlowUnlock END
	END Finish;

	PROCEDURE Hold (k: Kind; i: INTEGER);
		VAR c: Cell; x: INTEGER;
	BEGIN
		c := CellOf(k, i); x := Xadd(S.ADR(c.hold), 1)
	END Hold;

	PROCEDURE Release (k: Kind; i: INTEGER);
	(* Пред: Hold(k, i) был. Пост: ячейка, освобождённая во время выдачи, — в
	   списке свободных. *)
		VAR c: Cell; x: INTEGER;
	BEGIN
		c := CellOf(k, i); x := Xadd(S.ADR(c.hold), -1);
		IF x = freedBit + 1 THEN PushFree(k, i) END	(* последний держатель отпустил освобождённую ячейку: ровно один видит (метка, 1) *)
	END Release;

	PROCEDURE SetCapacityX (IN r: Ref; n: INTEGER): BOOLEAN;
		VAR k: Kind; c: Cell; e: Ext;
	BEGIN
		IF ~Alive(r) THEN RETURN FALSE END;
		IF Occupied(r, k, c) THEN END;
		e := ExtOf(c, TRUE); IF e = NIL THEN RETURN FALSE END;
		e.cap := n;
		RETURN TRUE
	END SetCapacityX;

	PROCEDURE SetCapacity* (IN r: Ref; n: INTEGER): BOOLEAN;
	(** Предел ящика: Tell отказывает, когда в ящике n писем; 0 — без предела.
		Пост: TRUE — актор жив, предел поставлен. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := SetCapacityX(r, n); SlowUnlock;
		RETURN res0
	END SetCapacity;

	PROCEDURE Mailbox* (IN r: Ref): INTEGER;
	(** Пост: писем в ящике живого актора, иначе -1. *)
		VAR k: Kind; c: Cell;
	BEGIN
		IF ~Occupied(r, k, c) THEN RETURN -1 END;
		RETURN c.count
	END Mailbox;

	PROCEDURE Failures* (IN r: Ref): INTEGER;
	(** Пост: отказов актора r за его жизнь (перезапуск не обнуляет); -1 — не жив. *)
		VAR k: Kind; c: Cell; e: Ext;
	BEGIN
		IF ~Occupied(r, k, c) THEN RETURN -1 END;
		e := ExtOf(c, FALSE); IF e = NIL THEN RETURN 0 END;
		RETURN e.fails
	END Failures;

	PROCEDURE Backoff* (IN r: Ref): INTEGER;
	(** Пост: задержка последнего перезапуска актора r, мс (0 — не было или
		сразу); -1 — не жив. *)
		VAR k: Kind; c: Cell; e: Ext;
	BEGIN
		IF ~Occupied(r, k, c) THEN RETURN -1 END;
		e := ExtOf(c, FALSE); IF e = NIL THEN RETURN 0 END;
		RETURN e.bo
	END Backoff;

	(* --- наблюдение ---------------------------------------------------------------- *)

	PROCEDURE WatchX (IN self, target: Ref): BOOLEAN;
		VAR k, tk: Kind; c, tc: Cell; e: Ext; n: INTEGER; ln: Link; term: Terminated;
	BEGIN
		IF ~Alive(self) OR ~Occupied(self, k, c) THEN RETURN FALSE END;
		IF ~Alive(target) THEN
			term.who := target; Sys(k, self.i, c, tTerminated, S.ADR(term), SIZE(Terminated)); RETURN TRUE
		END;
		IF Occupied(target, tk, tc) THEN END;
		e := ExtOf(tc, TRUE); n := Alloc(0);
		IF (e = NIL) OR (n = 0) THEN Free(n); RETURN FALSE END;
		ln := S.VAL(Link, BlockAdr(n)); ln.r := self; ln.next := e.wh; e.wh := n;
		RETURN TRUE
	END WatchX;

	PROCEDURE Watch* (IN self, target: Ref): BOOLEAN;
	(** self получит Terminated(target), когда target кончится; target уже
		не жив — Terminated приходит сразу.
		Пост: TRUE — подписка есть или письмо послано; FALSE — self не жив
		или нет памяти. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := WatchX(self, target); SlowUnlock;
		RETURN res0
	END Watch;

	PROCEDURE UnwatchX (IN self, target: Ref);
		VAR tk: Kind; tc: Cell; e: Ext;
	BEGIN
		IF Occupied(target, tk, tc) & (tc.ext # 0) THEN
			e := S.VAL(Ext, BlockAdr(tc.ext)); Unlink(e.wh, self)
		END
	END UnwatchX;

	PROCEDURE Unwatch* (IN self, target: Ref);
	(** Снимает подписку self на target. *)
	BEGIN
		SlowLock; UnwatchX(self, target); SlowUnlock
	END Unwatch;

	(* --- письмо, которое разбирается ------------------------------------------------- *)

	PROCEDURE CurHead (IN m: Msg): BH;
		VAR b: INTEGER;
	BEGIN
		b := CurBlock();
		ASSERT(InReceive() & (b # 0) & (S.ADR(m) = BlockAdr(b) + headBytes), 20);
		RETURN S.VAL(BH, BlockAdr(b))
	END CurHead;

	PROCEDURE Sender* (IN m: Msg; OUT r: Ref);
	(** Пред: m — письмо, которое сейчас в Receive — 20. Пост: отправитель (пустой — не актор). *)
	BEGIN
		r := CurHead(m).from
	END Sender;

	PROCEDURE RequestId* (IN m: Msg): INTEGER;
	(** Пред: как Sender — 20. Пост: номер запроса письма-запроса или
		письма-ответа; 0 — обычное письмо. *)
	BEGIN
		RETURN CurHead(m).rid
	END RequestId;

	PROCEDURE Length* (IN m: Msg): INTEGER;
	(** Пред: как Sender — 20. Пост: использованная длина письма в байтах
		(сколько байт записи лежит в блоке; см. Msg.Used). *)
	BEGIN
		RETURN CurHead(m).len
	END Length;

	PROCEDURE Stash* (IN m: Msg);
	(** Откладывает текущее письмо: оно вернётся в ящик (в начало) по Unstash.
		Пред: m — текущее письмо — 20. *)
		VAR b: BH; w: W;
	BEGIN
		b := CurHead(m);
		IF par THEN w := MyW(); w.curStashed := 1 ELSE curStashed := TRUE END
	END Stash;

	PROCEDURE Unstash* (IN self: Ref);
	(** Отложенные письма — в начало ящика в порядке откладывания. *)
		VAR k: Kind; c: Cell; e: Ext; n, cnt: INTEGER;
	BEGIN
		IF ~Occupied(self, k, c) OR (c.ext = 0) THEN RETURN END;
		e := S.VAL(Ext, BlockAdr(c.ext));
		IF e.xh = 0 THEN RETURN END;
		n := e.xh; cnt := 0; WHILE n # 0 DO INC(cnt); n := NextAt(BlockAdr(n)) END;
		SetNext(BlockAdr(e.xt), c.mh); c.mh := e.xh;
		IF c.mt = 0 THEN c.mt := e.xt END;
		INC(c.count, cnt); e.xh := 0; e.xt := 0;
		MakeReady(k, self.i, c)
	END Unstash;

	(* --- таймеры и запросы ---------------------------------------------------------- *)

	PROCEDURE TEAt (p: INTEGER): TE;
	BEGIN
		RETURN S.VAL(TE, th + p * SIZE(TEntry))
	END TEAt;

	PROCEDURE TSAt (s: INTEGER): TS;
	BEGIN
		RETURN S.VAL(TS, ts + s * SIZE(TSlot))
	END TSAt;

	PROCEDURE PubDl;
	(* Срок ближайшего таймера — рабочим нитям (читают без замка, перепроверяют под замком). *)
	BEGIN
		IF thCount = 0 THEN nextDl := -1 ELSE nextDl := TEAt(0).dl END
	END PubDl;

	PROCEDURE SwapTE (p, q: INTEGER);
		VAR a, b: TEntry;
	BEGIN
		S.MOVE(S.VAL(S.ADDRESS, TEAt(p)), S.ADR(a), SIZE(TEntry)); S.MOVE(S.VAL(S.ADDRESS, TEAt(q)), S.ADR(b), SIZE(TEntry));
		S.MOVE(S.ADR(b), S.VAL(S.ADDRESS, TEAt(p)), SIZE(TEntry)); S.MOVE(S.ADR(a), S.VAL(S.ADDRESS, TEAt(q)), SIZE(TEntry));
		TSAt(b.slot).pos := p; TSAt(a.slot).pos := q
	END SwapTE;

	PROCEDURE Up (p: INTEGER);
	BEGIN
		WHILE (p > 0) & (TEAt((p - 1) DIV 2).dl > TEAt(p).dl) DO SwapTE(p, (p - 1) DIV 2); p := (p - 1) DIV 2 END
	END Up;

	PROCEDURE Down (p: INTEGER);
		VAR l, m: INTEGER;
	BEGIN
		LOOP
			l := 2 * p + 1; m := p;
			IF (l < thCount) & (TEAt(l).dl < TEAt(m).dl) THEN m := l END;
			IF (l + 1 < thCount) & (TEAt(l + 1).dl < TEAt(m).dl) THEN m := l + 1 END;
			IF m = p THEN EXIT END;
			SwapTE(p, m); p := m
		END
	END Down;

	PROCEDURE GrowArea (VAR a: S.ADDRESS; VAR cap: INTEGER; unit: INTEGER): BOOLEAN;
		VAR b: S.ADDRESS; n: INTEGER;
	BEGIN
		IF cap = 0 THEN n := 1024 ELSE n := 2 * cap END;
		b := Map(Pages(n, unit)); IF b = 0 THEN RETURN FALSE END;
		IF a # 0 THEN S.MOVE(a, b, cap * unit); Unmap(a, Pages(cap, unit)) END;
		a := b; cap := n;
		RETURN TRUE
	END GrowArea;

	PROCEDURE ^ Clock (): LONGINT;

	(* Номер таймера (запроса) = слот * genSpan + поколение слота (1..genSpan-1), > 0.
		Чтобы опоздавший Reply/Cancel со старым номером не попал в новый таймер того же слота,
		слот получает тот же номер лишь после genSpan-1 переиспользований, а переиспользуется
		не раньше, чем в очереди свободных наберётся tsQuar слотов (FIFO: берётся самый старый).
		Итого совпадение — не раньше чем через (genSpan-1) * (tsQuar+1) новых таймеров. *)

	PROCEDURE PutFree (s: INTEGER);
	BEGIN
		TSAt(s).what := sFree; TSAt(s).pos := -1;
		IF tsFree < 0 THEN tsFree := s ELSE TSAt(tsLast).pos := s END;
		tsLast := s; INC(tsNFree)
	END PutFree;

	PROCEDURE NewTimer (what, blk: INTEGER; IN to: Ref; ms: INTEGER; OUT id: INTEGER): BOOLEAN;
		VAR s: INTEGER; p: TS; e: TE;
	BEGIN
		IF (thCount = thCap) & ~GrowArea(th, thCap, SIZE(TEntry)) THEN RETURN FALSE END;
		IF (tsNFree > tsQuar) OR (tsNFree > 0) & (tsHi >= tsMax) THEN
			s := tsFree; tsFree := TSAt(s).pos; DEC(tsNFree);
			IF tsFree < 0 THEN tsLast := -1 END
		ELSE
			IF tsHi >= tsMax THEN RETURN FALSE END;
			IF (tsHi = tsCap) & ~GrowArea(ts, tsCap, SIZE(TSlot)) THEN RETURN FALSE END;
			s := tsHi; INC(tsHi); TSAt(s).gen := 0
		END;
		p := TSAt(s); p.gen := p.gen MOD (genSpan - 1) + 1; p.what := what; p.blk := blk; p.to := to;
		e := TEAt(thCount); e.dl := Clock() + ms; e.slot := s; p.pos := thCount; INC(thCount);
		Up(thCount - 1);
		id := s * genSpan + p.gen;
		PubDl;
		RETURN TRUE
	END NewTimer;

	PROCEDURE SlotOf (id: INTEGER): INTEGER;
	(* Пост: слот живого таймера id или -1. *)
		VAR s: INTEGER; p: TS;
	BEGIN
		IF id <= 0 THEN RETURN -1 END;
		s := id DIV genSpan;
		IF s >= tsHi THEN RETURN -1 END;
		p := TSAt(s);
		IF (p.what = sFree) OR (p.gen # id MOD genSpan) THEN RETURN -1 END;
		RETURN s
	END SlotOf;

	PROCEDURE DropSlot (s: INTEGER);
	(* Слот s — из кучи сроков и в свободные. *)
		VAR p, q: INTEGER;
	BEGIN
		p := TSAt(s).pos; q := thCount - 1;
		IF p # q THEN SwapTE(p, q) END;
		DEC(thCount);
		IF p < thCount THEN Down(p); Up(p) END;
		PutFree(s);
		PubDl
	END DropSlot;

	PROCEDURE AfterX (IN to: Ref; ms: INTEGER; IN m: Msg; OUT id: INTEGER): BOOLEAN;
		VAR t: Kernel.Type; no, n, res: INTEGER; me: Ref;
	BEGIN
		id := 0; Self(me);
		IF ~Alive(to) THEN lastRes := deadActor; INC(dead); Report(TypeNo(Kernel.TypeOf(m)), deadActor, to, me); RETURN FALSE END;
		t := Kernel.TypeOf(m); no := TypeNo(t);
		IF no = 0 THEN no := Learn(t, res); IF no = 0 THEN lastRes := res; INC(refused); RETURN FALSE END END;
		n := MakeBlock(no, S.ADR(m), UsedLen(m, types[no]), me, 0);
		IF n = 0 THEN lastRes := noMemory; INC(refused); RETURN FALSE END;
		IF ~NewTimer(sTimer, n, to, ms, id) THEN Free(n); lastRes := noMemory; INC(refused); RETURN FALSE END;
		Wake;
		RETURN TRUE
	END AfterX;

	PROCEDURE After* (IN to: Ref; ms: INTEGER; IN m: Msg; OUT id: INTEGER): BOOLEAN;
	(** Через ms мс копия m придёт актору to (отправитель — тот же, что у
		Tell). Пост: TRUE — таймер id > 0 заведён; FALSE — to не жив, тип
		отвергнут или нет памяти (lastRes), id = 0. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := AfterX(to, ms, m, id); SlowUnlock;
		RETURN res0
	END After;

	PROCEDURE CancelX (id: INTEGER): BOOLEAN;
		VAR s: INTEGER;
	BEGIN
		s := SlotOf(id);
		IF s < 0 THEN RETURN FALSE END;
		Free(TSAt(s).blk); DropSlot(s);
		RETURN TRUE
	END CancelX;

	PROCEDURE Cancel* (id: INTEGER): BOOLEAN;
	(** Пост: TRUE — таймер или ожидание ответа id снято до срока. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := CancelX(id); SlowUnlock;
		RETURN res0
	END Cancel;

	PROCEDURE RequestX (IN to: Ref; IN m: Msg; timeoutMs: INTEGER; OUT id: INTEGER): BOOLEAN;
		VAR me: Ref; s: INTEGER;
	BEGIN
		ASSERT(InReceive(), 20);
		Self(me);
		IF ~NewTimer(sRequest, 0, me, timeoutMs, id) THEN id := 0; lastRes := noMemory; INC(refused); RETURN FALSE END;
		IF ~Send(to, m, id, me) THEN s := SlotOf(id); DropSlot(s); id := 0; RETURN FALSE END;
		Wake;
		RETURN TRUE
	END RequestX;

	PROCEDURE Request* (IN to: Ref; IN m: Msg; timeoutMs: INTEGER; OUT id: INTEGER): BOOLEAN;
	(** Запрос без ожидания из Receive: письмо m с номером id; ответ (Reply)
		придёт обычным письмом с RequestId = id, а не пришёл за timeoutMs —
		письмо Timeout(id). Ответ после тайм-аута теряется (late).
		Пред: вызов из Receive — 20.
		Пост: TRUE — запрос послан; FALSE — отказ (lastRes), id = 0. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := RequestX(to, m, timeoutMs, id); SlowUnlock;
		RETURN res0
	END Request;

	PROCEDURE ReplyX (IN answer: Msg): BOOLEAN;
		VAR b: BH; s: INTEGER; me: Ref;
	BEGIN
		ASSERT(InReceive() & (CurBlock() # 0), 20);
		b := S.VAL(BH, BlockAdr(CurBlock()));
		IF b.rid # 0 THEN
			s := SlotOf(b.rid);
			IF s < 0 THEN INC(late); Self(me); Report(TypeNo(Kernel.TypeOf(answer)), lateReply, b.from, me); RETURN FALSE END;
			DropSlot(s)
		END;
		Self(me);
		RETURN Send(b.from, answer, b.rid, me)
	END ReplyX;

	PROCEDURE Reply* (IN answer: Msg): BOOLEAN;
	(** Ответ отправителю текущего письма с его номером запроса.
		Пред: вызов из Receive — 20.
		Пост: TRUE — ответ в ящике; FALSE — отправителя нет, он не жив, или
		ответ опоздал (late). *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := ReplyX(answer); SlowUnlock;
		RETURN res0
	END Reply;

	PROCEDURE ReplyToX (IN to: Ref; rid: INTEGER; IN answer: Msg): BOOLEAN;
		VAR s: INTEGER; me: Ref;
	BEGIN
		Self(me);
		IF rid # 0 THEN
			s := SlotOf(rid);
			IF s < 0 THEN INC(late); Report(TypeNo(Kernel.TypeOf(answer)), lateReply, to, me); RETURN FALSE END;
			DropSlot(s)
		END;
		RETURN Send(to, answer, rid, me)
	END ReplyToX;

	PROCEDURE ReplyTo* (IN to: Ref; rid: INTEGER; IN answer: Msg): BOOLEAN;
	(** Ответ на запрос не из Receive: актор запомнил отправителя (Sender) и номер (RequestId) письма и отвечает позже,
		например задача ActorVTask. Как Reply, но адресат и номер заданы; вызов с любой нити.
		Пост: TRUE — ответ в ящике; FALSE — адресата нет, он не жив, или ответ опоздал (late). *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := ReplyToX(to, rid, answer); SlowUnlock;
		RETURN res0
	END ReplyTo;

	PROCEDURE ^ Restart (k: Kind; i: INTEGER; c: Cell);

	PROCEDURE ^ RestartCell (k: Kind; i: INTEGER; c: Cell);

	PROCEDURE FireTimers;
		VAR now: LONGINT; s, n: INTEGER; p: TS; k: Kind; c: Cell; to: Ref; t: Timeout; none: Ref; b: BH; e: Ext;
	BEGIN
		IF thCount = 0 THEN RETURN END;
		now := Clock();
		WHILE (thCount > 0) & (TEAt(0).dl <= now) DO
			s := TEAt(0).slot; p := TSAt(s); to := p.to;
			IF p.what = sTimer THEN
				n := p.blk;
				IF Occupied(to, k, c) & ~(fStopping IN BITS(c.flags)) THEN IF profOn THEN Stamp(n) END; AppendMail(c, n); MakeReady(k, to.i, c)
				ELSE b := S.VAL(BH, BlockAdr(n)); Report(b.mtype, deadActor, to, b.from); Free(n); INC(dead)
				END
			ELSIF p.what = sStopWait THEN
				IF Occupied(to, k, c) & (fWaitKids IN BITS(c.flags)) THEN
					e := ExtOf(c, FALSE); e.wt := 0; INC(stopTimeouts);
					KidsDone(k, to.i, c, e)
				END
			ELSIF p.what = sRestart THEN
				IF Occupied(to, k, c) & (fBackoff IN BITS(c.flags)) & ~(fStopping IN BITS(c.flags)) THEN
					e := ExtOf(c, FALSE); e.bt := 0;
					c.flags := ORD(BITS(c.flags) - {fBackoff});
					RestartCell(k, to.i, c); MakeReady(k, to.i, c)
				END
			ELSE
				t.id := s * genSpan + p.gen; Clear(none);
				IF Occupied(to, k, c) & ~(fStopping IN BITS(c.flags)) THEN
					n := MakeBlock(tTimeout, S.ADR(t), SIZE(Timeout), none, t.id);
					IF n # 0 THEN AppendMail(c, n); MakeReady(k, to.i, c) ELSE INC(refused) END
				ELSE INC(dead)
				END
			END;
			p.blk := 0; DropSlot(s)
		END
	END FireTimers;

	PROCEDURE NextDeadline* (): LONGINT;
	(** Пост: срок ближайшего таймера по часам таймеров (Services.Ticks, под SetSimClock — модельные); -1 — таймеров нет. *)
	BEGIN
		IF thCount = 0 THEN RETURN -1 END;
		RETURN TEAt(0).dl
	END NextDeadline;

	(* --- надзор ---------------------------------------------------------------------- *)

	PROCEDURE Restart (k: Kind; i: INTEGER; c: Cell);
		VAR e: Ext; n, a, chain: INTEGER; none: Ref; mt: MsgType;
	BEGIN
		Zero(StateAdr(k, i), k.size); INC(k.restarts);
		Clear(none);
		chain := MakeBlock(tStarted, 0, 0, none, 0);
		IF chain = 0 THEN INC(refused); RETURN END;
		e := ExtOf(c, FALSE);
		IF (e # NIL) & (e.ab # 0) THEN
			mt := types[MTypeAt(BlockAdr(e.ab))];
			a := Alloc(mt.cls);
			IF a # 0 THEN
				S.MOVE(BlockAdr(e.ab), BlockAdr(a), headBytes + mt.size);
				SetNext(BlockAdr(a), c.sh); SetNext(BlockAdr(chain), a);
				IF c.st = 0 THEN c.st := a END
			END
		ELSE
			SetNext(BlockAdr(chain), c.sh);
			IF c.st = 0 THEN c.st := chain END
		END;
		n := chain; c.sh := n;
		IF par THEN
			n := 1; IF (e # NIL) & (e.ab # 0) & (a # 0) THEN INC(n) END;
			a := Xadd(S.ADR(extSent), n)	(* вставленные в цепочку письма числятся отправленными: разбор засчитает их *)
		END
	END Restart;

	PROCEDURE RestartCell (k: Kind; i: INTEGER; c: Cell);
	(* Перезапуск актора. В многонитевом режиме ячейку может разбирать другая нить: заказ уходит владельцу (ProcessPar). *)
		VAR x: INTEGER;
	BEGIN
		IF par THEN
			IF Xchg(S.ADR(c.restartReq), 1) = 0 THEN x := Xadd(S.ADR(extSent), 1) END;	(* заказ — письмо в пути: Quiesce его ждёт *)
			WakePar(k.id, i, c)
		ELSE Restart(k, i, c) END
	END RestartCell;

	PROCEDURE RestartLater (k: Kind; i: INTEGER; c: Cell; bmin, bmax, bf, breset: INTEGER);
	(* Перезапуск сразу или после задержки: она растёт в bf раз до bmax и
	   сбрасывается к bmin, если с прошлого отказа прошло больше breset мс. *)
		VAR e: Ext; now, id: INTEGER; me: Ref;
	BEGIN
		e := ExtOf(c, TRUE);
		IF (bmin <= 0) OR (e = NIL) OR (mutNoBackoff IN mutations) THEN RestartCell(k, i, c); RETURN END;
		now := SHORT(Clock() MOD ms30);
		IF (e.bo = 0) OR ((now - e.lf) MOD ms30 > breset) & ~(mutNoReset IN mutations) THEN e.bo := bmin
		ELSIF ~(mutNoGrowth IN mutations) THEN
			IF e.bo > bmax DIV bf THEN e.bo := bmax ELSE e.bo := MIN(e.bo * bf, bmax) END
		END;
		e.lf := now;
		IF e.bt # 0 THEN IF Cancel(e.bt) THEN END; e.bt := 0 END;
		me.node := 0; me.kind := k.id; me.i := i; me.gen := c.gen;
		IF ~NewTimer(sRestart, 0, me, e.bo, id) THEN RestartCell(k, i, c); RETURN END;
		e.bt := id; c.flags := ORD(BITS(c.flags) + {fBackoff}); INC(delayed)
	END RestartLater;

	PROCEDURE Group (pk: Kind; pc: Cell; IN failed: Ref; st: INTEGER; stopAll: BOOLEAN);
	(* oneForAll / restForOne: дети родителя pc. Список детей — новые первыми:
	   младшие братья отказавшего стоят перед ним. *)
		VAR pe: Ext; n: INTEGER; ln: Link; k: Kind; c: Cell; r: Ref; reached: BOOLEAN;
	BEGIN
		pe := ExtOf(pc, FALSE); IF pe = NIL THEN RETURN END;
		n := pe.ch; reached := FALSE;
		WHILE (n # 0) & ~reached DO
			ln := S.VAL(Link, BlockAdr(n)); r := ln.r; n := ln.next;
			IF Same(r, failed) THEN reached := (st = restForOne) & ~(mutRestAll IN mutations)
			ELSIF (mutAllOnlyOne IN mutations) & (st = oneForAll) THEN r.gen := 0
			END;
			IF Occupied(r, k, c) & ~(fStopping IN BITS(c.flags)) THEN
				IF stopAll THEN IF Stop(r) THEN END
				ELSIF ~(fBackoff IN BITS(c.flags)) THEN
					RestartLater(k, r.i, c, pk.boMin, pk.boMax, pk.boFactor, pk.boReset); MakeReady(k, r.i, c)
				END
			END
		END
	END Group;

	PROCEDURE Fail (k: Kind; i: INTEGER);
	(* Актор ячейки i вида k отказал (трап в Receive или Failed). *)
		VAR c, pc: Cell; e: Ext; pk: Kind; pr, me: Ref; st, max, within, now, bmin, bmax, bf, breset: INTEGER;
	BEGIN
		c := CellOf(k, i); INC(k.failed);
		IF ~ODD(c.gen) OR (fStopping IN BITS(c.flags)) THEN RETURN END;
		me.node := 0; me.kind := k.id; me.i := i; me.gen := c.gen;
		e := ExtOf(c, TRUE);
		IF e = NIL THEN IF Stop(me) THEN END; RETURN END;
		INC(e.fails);
		pr.node := 0; pr.kind := e.pk; pr.i := e.pi; pr.gen := e.pg;
		IF (e.pk # 0) & Occupied(pr, pk, pc) & ~(fStopping IN BITS(pc.flags)) THEN
			st := pk.strategy; max := pk.maxFailures; within := pk.withinMs;
			bmin := pk.boMin; bmax := pk.boMax; bf := pk.boFactor; breset := pk.boReset
		ELSE
			st := rootStrategy; max := rootMax; within := rootWithin; e.pk := 0;
			bmin := rootBoMin; bmax := rootBoMax; bf := rootBoFactor; breset := rootBoReset
		END;
		now := SHORT(Clock() MOD ms30);
		IF (within > 0) & ((e.wfails = 0) OR ((now - e.since) MOD ms30 > within)) THEN e.wfails := 0; e.since := now END;
		INC(e.wfails);
		IF (st = oneForAll) OR (st = restForOne) THEN Group(pk, pc, me, st, e.wfails > max); RETURN END;
		IF e.wfails > max THEN st := stop END;
		CASE st OF
		| resume:
		| restart: RestartLater(k, i, c, bmin, bmax, bf, breset)
		| stop: IF Stop(me) THEN END
		| escalate: IF Stop(me) THEN END; IF e.pk # 0 THEN Fail(pk, pr.i) END
		END;
		IF ODD(c.gen) THEN MakeReady(k, i, c) END	(* не текущий (Failed, escalate): Started в очередь *)
	END Fail;

	PROCEDURE Failed* (IN r: Ref): BOOLEAN;
	(** Отказ актора r, случившийся вне его Receive (работа на рабочей нити
		ОС, внешняя проверка): решает стратегия родителя (или корня), как
		после трапа; письмо не теряется — его не было. Зовётся на главной
		нити (из Receive другого актора или снаружи).
		Пред: r — не актор, чьё письмо сейчас разбирается — 20.
		Пост: TRUE — r был жив, надзор отработал; FALSE — r не жив или
		останавливается. *)
		VAR k: Kind; c: Cell;
	BEGIN
		IF ~Occupied(r, k, c) OR (fStopping IN BITS(c.flags)) THEN RETURN FALSE END;
		ASSERT(~par, 24);
		ASSERT((curK # k) OR (curI # r.i), 20);
		IF mutIgnoreFailed IN mutations THEN RETURN TRUE END;
		Fail(k, r.i);
		RETURN TRUE
	END Failed;

	PROCEDURE ^ Deliver (VAR s: State; IN self: Ref; IN m: Msg);

	PROCEDURE ReplayPar (IN self: Ref; IN m: Msg);
	(* Replay на рабочей нити: контекст разбираемого письма — в записи нити (curKid, curI, curBlk, curOuter). *)
		VAR t: Kernel.Type; no, n, res, save: INTEGER; none: Ref; k: Kind; w: W;
	BEGIN
		w := MyW();
		ASSERT((w # NIL) & (w.curKid # 0) & Same(self, w.curRef) & (w.curOuter = 0), 20);
		t := Kernel.TypeOf(m);
		SlowLock; no := TypeNo(t); IF no = 0 THEN no := Learn(t, res) END; SlowUnlock;
		ASSERT(no # 0, 21);
		Clear(none);
		n := MakeBlock(no, S.ADR(m), UsedLen(m, types[no]), none, 0);
		IF n = 0 THEN INC(refused); RETURN END;
		k := Find(w.curKid); save := w.curBlk; w.curOuter := save; w.curBlk := n;
		Deliver(S.THISRECORD(StateAdr(k, w.curI), S.VAL(S.ADDRESS, k.typ)), self,
			S.THISRECORD(BlockAdr(n) + headBytes, S.VAL(S.ADDRESS, t)));
		Free(n); w.curBlk := save; w.curOuter := 0
	END ReplayPar;

	PROCEDURE Replay* (IN self: Ref; IN m: Msg);
	(** Проигрыш: письмо m (копия из журнала) разбирается актором self сразу,
		внутри текущего письма, как письмо без отправителя и без номера
		запроса (Sender пуст, RequestId = 0). Пока идёт, Replaying() = TRUE.
		Трап внутри — отказ self, как трап его письма. Работает и на рабочей нити.
		Пред: вызов из Receive актора self — 20; тип письма допустим — 21. *)
		VAR t: Kernel.Type; no, n, res, save: INTEGER; none: Ref; k: Kind;
	BEGIN
		IF par THEN ReplayPar(self, m); RETURN END;
		ASSERT((curK # NIL) & Same(self, curRef) & (curOuter = 0), 20);
		t := Kernel.TypeOf(m); no := TypeNo(t);
		IF no = 0 THEN no := Learn(t, res); ASSERT(no # 0, 21) END;
		Clear(none);
		n := MakeBlock(no, S.ADR(m), UsedLen(m, types[no]), none, 0);
		IF n = 0 THEN INC(refused); RETURN END;
		k := curK; save := curBlk; curOuter := save; curBlk := n;
		Deliver(S.THISRECORD(StateAdr(k, curI), S.VAL(S.ADDRESS, k.typ)), self,
			S.THISRECORD(BlockAdr(n) + headBytes, S.VAL(S.ADDRESS, t)));
		Free(n); curBlk := save; curOuter := 0
	END Replay;

	PROCEDURE Replaying* (): BOOLEAN;
	(** Пост: идёт Replay. *)
		VAR w: W;
	BEGIN
		IF par THEN w := MyW(); RETURN (w # NIL) & (w.curOuter # 0) END;
		RETURN curOuter # 0
	END Replaying;

	(* --- исполнитель ----------------------------------------------------------------- *)

	PROCEDURE Deliver (VAR s: State; IN self: Ref; IN m: Msg);
	BEGIN
		s.Receive(self, m)
	END Deliver;

	PROCEDURE InitState (VAR s: State; IN self: Ref; obj: ANYPTR);
	BEGIN
		s.Init(self, obj)
	END InitState;

	PROCEDURE PutBack (k: Kind; i: INTEGER);
	(* После разбора: письма остались — ячейка снова в очереди готовых. *)
		VAR c: Cell;
	BEGIN
		c := CellOf(k, i);
		c.flags := ORD(BITS(c.flags) - {fRunning});
		IF ODD(c.gen) THEN MakeReady(k, i, c) END
	END PutBack;

	PROCEDURE Done (stopped: BOOLEAN);
	(* Текущее письмо разобрано (или трап): блок — в отложенные или свободен. *)
		VAR c: Cell; e: Ext; n: INTEGER;
	BEGIN
		n := curBlk; curBlk := 0;
		IF n # 0 THEN
			c := CellOf(curK, curI);
			IF curStashed & ODD(c.gen) & ~stopped THEN
				e := ExtOf(c, TRUE);
				IF e = NIL THEN Free(n); INC(refused)
				ELSE
					SetNext(BlockAdr(n), 0);
					IF e.xt = 0 THEN e.xh := n ELSE SetNext(BlockAdr(e.xt), n) END;
					e.xt := n
				END
			ELSE Free(n)
			END
		END;
		curStashed := FALSE
	END Done;

	PROCEDURE Process (k: Kind; i: INTEGER; budget: INTEGER);
		VAR c: Cell; n, q, qlen: INTEGER; b: BH; sa: S.ADDRESS; stopping, prof: BOOLEAN; obj: ANYPTR; t0, dl: LONGINT;
	BEGIN
		c := CellOf(k, i);
		c.flags := ORD(BITS(c.flags) - {fReady} + {fRunning});
		curK := k; curI := i; curRef.node := 0; curRef.kind := k.id; curRef.i := i; curRef.gen := c.gen;
		Hold(k, i);
		q := 0;
		WHILE (q < budget) & ODD(c.gen) & (c.gen = curRef.gen) DO
			qlen := -1;
			IF (c.sh # 0) & SysOk(c) THEN n := c.sh; c.sh := NextAt(BlockAdr(n)); IF c.sh = 0 THEN c.st := 0 END
			ELSIF (c.mh # 0) & MailOk(c) THEN n := c.mh; c.mh := NextAt(BlockAdr(n)); IF c.mh = 0 THEN c.mt := 0 END; qlen := c.count; DEC(c.count)
			ELSE q := budget; n := 0
			END;
			IF n # 0 THEN
				curBlk := n; curStashed := FALSE;
				b := S.VAL(BH, BlockAdr(n)); stopping := b.mtype = tStopping;
				sa := StateAdr(k, i);
				IF (b.mtype = tStarted) & k.heap THEN
					obj := k.objs[i DIV chunkCells][i MOD chunkCells];
					IF obj # NIL THEN InitState(S.THISRECORD(sa, S.VAL(S.ADDRESS, k.typ)), curRef, obj) END
				END;
				IF dbg # NIL THEN dbg(evRecv, curRef, b.from, b.mtype, 0) END;
				prof := profOn;
				IF prof THEN t0 := NowNs(); dl := Delay(n, t0) END;
				simT0 := simNow;
				IF ~stopping OR ~(fKilled IN BITS(c.flags)) OR (mut2KillDelivers IN mutations2) THEN	(* Kill: Stopping без обработчика *)
					Deliver(S.THISRECORD(sa, S.VAL(S.ADDRESS, k.typ)), curRef,
						S.THISRECORD(BlockAdr(n) + headBytes, S.VAL(S.ADDRESS, types[b.mtype].typ)))
				END;
				IF simWatch & (simNow - simT0 > recvLimit) & ~(mut2NoHungWatch IN mutations2) THEN INC(hungs); HALT(hungTrap) END;	(* ADR 0151 *)
				IF prof THEN Account(0, k.id, b.mtype, NowNs() - t0, dl, qlen) END;
				INC(k.delivered); INC(runN); INC(q);
				Done(stopping);
				IF stopping THEN Finish(k, i) END
			END
		END;
		Release(k, i);
		curK := NIL;
		PutBack(k, i)
	END Process;

	PROCEDURE RunBody (a, b, c: S.ADDRESS);
		VAR kid, i, budget: INTEGER; k: Kind;
	BEGIN
		LOOP
			IF (runMax >= 0) & (runN >= runMax) THEN EXIT END;
			IF (rqCount = 0) OR (runN - lastFire >= 1024) THEN FireTimers; lastFire := runN END;
			IF rqCount = 0 THEN EXIT END;
			S.GET(rq + rqHead * 8, kid); S.GET(rq + rqHead * 8 + 4, i);
			INC(rqHead); IF rqHead = rqCap THEN rqHead := 0 END; DEC(rqCount);
			k := Find(kid);
			IF (k # NIL) & (i < k.hi) THEN
				budget := quantum;
				IF (runMax >= 0) & (runMax - runN < budget) THEN budget := runMax - runN END;
				Process(k, i, budget)
			END
		END;
		runDone := TRUE
	END RunBody;

	PROCEDURE Recover;
	(* После трапа в Receive: письмо потеряно, актор отказал. *)
		VAR k: Kind; i: INTEGER; c: Cell; stopping: BOOLEAN; none: Ref;
	BEGIN
		k := curK; i := curI;
		IF k = NIL THEN RETURN END;
		IF dbg # NIL THEN Clear(none); dbg(evTrap, curRef, none, 0, Kernel.err) END;	(* первым делом: стек трапа ещё цел *)
		c := CellOf(k, i);
		IF curOuter # 0 THEN Free(curBlk); curBlk := curOuter; curOuter := 0 END;	(* трап в Replay *)
		stopping := (curBlk # 0) & (MTypeAt(BlockAdr(curBlk)) = tStopping);
		Done(stopping);
		Release(k, i); curK := NIL;
		IF stopping THEN INC(k.failed); Finish(k, i) ELSE Fail(k, i) END;
		PutBack(k, i)
	END Recover;

	PROCEDURE Run* (max: INTEGER): INTEGER;
	(** Разбирает письма готовых акторов по очереди, каждому не больше
		quantum подряд; срабатывают таймеры. Трап в Receive: письмо
		потеряно, отказ решает стратегия родителя (SetStrategy) или корня;
		трап 127 (отмена задачи) выходит к вызвавшему.
		Пред: Run не идёт — 22.
		Пост: результат — писем доставлено; max < 0 — пока есть готовые. *)
	BEGIN
		ASSERT(~running, 22); ASSERT(~par, 24);
		running := TRUE; runMax := max; runN := 0; lastFire := -100000;
		REPEAT
			runDone := FALSE;
			Kernel.Try(S.VAL(Kernel.TryHandler, S.ADR(RunBody)), 0, 0, 0);
			IF ~runDone THEN
				Recover;
				IF Kernel.err = cancelTrap THEN running := FALSE; HALT(cancelTrap) END
			END
		UNTIL runDone;
		running := FALSE;
		RETURN runN
	END Run;

	PROCEDURE Running* (): BOOLEAN;
	(** Пост: идёт Run (вызов из Receive или из посетителя внутри него). *)
	BEGIN
		RETURN running OR (par & InReceive())
	END Running;

	PROCEDURE ^ InFlight* (): INTEGER;

	PROCEDURE Ready* (): INTEGER;
	(** Пост: актором в очереди готовых; в многонитевом режиме — писем в пути (InFlight). *)
	BEGIN
		IF par THEN RETURN InFlight() END;
		RETURN rqCount
	END Ready;

	PROCEDURE Timers* (): INTEGER;
	(** Пост: таймеров и ожиданий ответа заведено. *)
	BEGIN
		RETURN thCount
	END Timers;

	PROCEDURE (r: Runner) Do;
		VAR n: INTEGER; dl, t0: LONGINT;
	BEGIN
		scheduled := FALSE;
		IF par THEN RETURN END;	(* заказан до StartWorkers: письма разбирают нити, Run здесь — трап 24 (ADR 0148) *)
		t0 := Services.Ticks();
		REPEAT n := Run(sliceBatch) UNTIL (rqCount = 0) OR (Services.Ticks() - t0 >= sliceMs);
		IF rqCount > 0 THEN Order(Services.now); Hurry(TRUE)	(* порция кончилась по времени: цикл успеет GTK, потом снова мы *)
		ELSE
			dl := NextDeadline();
			IF dl >= 0 THEN Order(dl); Hurry(dl - Services.Ticks() < nearMs) ELSE Hurry(FALSE) END
		END
	END Do;

	PROCEDURE Attach*;
	(** Исполнитель — действие Services: письма разбираются в главном цикле ББ порциями не дольше
		sliceMs (5 мс), потом управление у цикла (GTK, окна). Пока есть письма или срок таймера ближе
		100 мс, исполнитель держит Loop.quantum равным 1 (см. Hurry), в окне LinPace будит цикл
		таймером GLib точно по сроку (ADR 0069). Простой — как раньше: цикл спит до события GTK. *)
	BEGIN
		ASSERT(~par, 24);
		IF runner = NIL THEN NEW(runner) END;
		scheduled := FALSE; Wake
	END Attach;

	PROCEDURE Poll* (a: Services.Action; ms: INTEGER);
	(** Заказывает действие a главному циклу через ms мс (0 — как можно скорее); для режима нитей, где Attach нельзя
		(письма разбирают нити, а окно рисует главная). Заказ один: следующий делает само a. Пока опрос идёт, цикл
		просыпается точно по сроку (Hurry, ADR 0069). Конец опроса — PollEnd. *)
	BEGIN
		IF ms <= 0 THEN Services.DoLater(a, Services.now) ELSE Services.DoLater(a, Services.Ticks() + ms) END;
		Hurry(ms < nearMs)
	END Poll;

	PROCEDURE PollEnd*;
	(** Опрос окончен: главный цикл возвращает прежний предел Loop.quantum. *)
	BEGIN
		Hurry(FALSE)
	END PollEnd;

	PROCEDURE Detach*;
	(** Снимает действие Services. *)
	BEGIN
		IF runner # NIL THEN Services.RemoveAction(runner); runner := NIL; scheduled := FALSE; Hurry(FALSE) END
	END Detach;


	(* --- многонитевой исполнитель (ADR 0079) -------------------------------------------------------------- *)

	PROCEDURE TrySlow (): BOOLEAN;
	(* Замок редких операций без ожидания. *)
		VAR me: S.ADDRESS; x: INTEGER;
	BEGIN
		me := Kernel.ThisThread();
		IF slowOwner = me THEN INC(slowDepth); RETURN TRUE END;
		x := Xadd(S.ADR(slowUsers), 1);
		IF TryLockAt(S.ADR(slowLock)) THEN slowOwner := me; slowDepth := 1; RETURN TRUE END;
		x := Xadd(S.ADR(slowUsers), -1);
		RETURN FALSE
	END TrySlow;

	PROCEDURE Pending (c: Cell): BOOLEAN;
	(* В ячейке есть письма, которые можно разбирать сейчас. *)
	BEGIN
		RETURN (c.restartReq # 0) OR ((c.sh # 0) OR (c.sinbox # 0)) & SysOk(c) OR ((c.mh # 0) OR (c.inbox # 0)) & MailOk(c)
	END Pending;

	PROCEDURE DonePar (w: W; c: Cell; stopped: BOOLEAN);
	(* Текущее письмо нити w разобрано: блок — в отложенные или свободен. *)
		VAR e: Ext; n: INTEGER;
	BEGIN
		n := w.curBlk; w.curBlk := 0;
		IF n # 0 THEN
			IF (w.curStashed # 0) & ODD(c.gen) & ~stopped THEN
				SlowLock;
				e := ExtOf(c, TRUE);
				IF e = NIL THEN Free(n); INC(refused)
				ELSE
					SetNext(BlockAdr(n), 0);
					IF e.xt = 0 THEN e.xh := n ELSE SetNext(BlockAdr(e.xt), n) END;
					e.xt := n
				END;
				SlowUnlock
			ELSE Free(n)
			END
		END;
		w.curStashed := 0
	END DonePar;

	PROCEDURE Requeue (w: W; k: Kind; i: INTEGER; c: Cell; gen: INTEGER);
	(* Конец разбора ячейки нитью w: остались письма — снова в очередь, иначе актор свободен (sched = 0); ячейка,
	   освобождённая во время разбора, — в список свободных. *)
		VAR x: INTEGER;
	BEGIN
		IF c.gen = gen THEN
			IF Pending(c) THEN QPush(w, k.id, i)	(* sched остаётся 1: актор снова в очереди, в хвосте *)
			ELSE
				x := Xchg(S.ADR(c.sched), 0);	(* ящики пусты: актор свободен; письмо, пришедшее до этого, увидит перепроверка *)
				IF Pending(c) & (Xchg(S.ADR(c.sched), 1) = 0) THEN QPush(w, k.id, i) END
			END
		END;
		w.curKid := 0; w.curBlk := 0;
		x := Xadd(S.ADR(c.hold), -1);
		IF testRequeueUs > 0 THEN Os.hook.SleepUs(testRequeueUs) END;
		IF mutParFreeGen IN mutations THEN
			IF (x MOD freedBit = 1) & ~ODD(c.gen) THEN PushFree(k, i) END
		ELSIF x = freedBit + 1 THEN PushFree(k, i)
		END
	END Requeue;

	PROCEDURE ProcessPar (w: W; k: Kind; i: INTEGER);
	(* Актор (k, i), снятый с очереди, разбирает не больше quantum писем. Актор в очереди или у нити — один (sched = 1),
	   поэтому его цепочки и состояние трогает только эта нить; чужие нити только кладут в ящики. *)
		VAR c: Cell; n, q, gen, x, qlen: INTEGER; b: BH; sa: S.ADDRESS; stopping, prof: BOOLEAN; obj: ANYPTR; e: Ext; t0, dl: LONGINT;
	BEGIN
		c := CellOf(k, i); gen := c.gen;
		IF ~ODD(gen) THEN RETURN END;
		w.curKid := k.id; w.curI := i;
		w.curRef.node := 0; w.curRef.kind := k.id; w.curRef.i := i; w.curRef.gen := gen;
		x := Xadd(S.ADR(c.hold), 1);
		q := 0;
		WHILE (q < quantum) & (c.gen = gen) DO
			IF c.restartReq # 0 THEN
				x := Xchg(S.ADR(c.restartReq), 0);
				SlowLock; Restart(k, i, c); SlowUnlock;
				IF x # 0 THEN INC(w.done); IF w.done = cnt30 THEN w.done := 0 END END
			END;
			(* Письма — раньше служебных: служебное, положенное до взятого письма, обязано быть видно (Spawn кладёт Started и
			   аргумент, потом отправитель — письмо; прежний порядок «служебные, потом письма» между двумя чтениями мог
			   отдать письмо раньше аргумента) *)
			IF (c.mh = 0) & (c.inbox # 0) & MailOk(c) THEN Take(c, FALSE) END;
			IF c.sinbox # 0 THEN Take(c, TRUE) END;
			n := 0; qlen := -1;
			IF (c.sh # 0) & SysOk(c) THEN
				n := c.sh; c.sh := NextAt(BlockAdr(n)); IF c.sh = 0 THEN c.st := 0 END
			ELSE
				IF (c.mh # 0) & MailOk(c) THEN
					n := c.mh; c.mh := NextAt(BlockAdr(n)); IF c.mh = 0 THEN c.mt := 0 END;
					IF profOn THEN qlen := c.mlen; IF c.mlen > 0 THEN DEC(c.mlen) END END;
					IF c.ext # 0 THEN
						e := S.VAL(Ext, BlockAdr(c.ext));
						IF e.cap > 0 THEN x := Xadd(S.ADR(c.count), -1) END
					END
				END
			END;
			IF n = 0 THEN q := quantum
			ELSE
				w.curBlk := n; w.curStashed := 0;
				b := S.VAL(BH, BlockAdr(n)); stopping := b.mtype = tStopping;
				sa := StateAdr(k, i);
				IF (b.mtype = tStarted) & k.heap THEN
					obj := k.objs[i DIV chunkCells][i MOD chunkCells];
					IF obj # NIL THEN InitState(S.THISRECORD(sa, S.VAL(S.ADDRESS, k.typ)), w.curRef, obj) END
				END;
				IF dbg # NIL THEN dbg(evRecv, w.curRef, b.from, b.mtype, 0) END;
				prof := profOn;
				IF prof THEN t0 := NowNs(); dl := Delay(n, t0) END;
				IF recvLimit > 0 THEN w.hung := 0; w.rt0 := HungNow(); w.inRecv := 1 END;
				IF ~stopping OR ~(fKilled IN BITS(c.flags)) OR (mut2KillDelivers IN mutations2) THEN	(* Kill: Stopping без обработчика *)
					Deliver(S.THISRECORD(sa, S.VAL(S.ADDRESS, k.typ)), w.curRef,
						S.THISRECORD(BlockAdr(n) + headBytes, S.VAL(S.ADDRESS, types[b.mtype].typ)))
				END;
				w.inRecv := 0;
				IF w.hung # 0 THEN w.hung := 0; HALT(hungTrap) END;	(* превысил срок: отказ по надзору, как трап в Receive *)
				IF prof THEN Account(w.idx + 1, k.id, b.mtype, NowNs() - t0, dl, qlen) END;
				w.lastC := NIL;
				IF w.bufN > 0 THEN FlushBuf(w) END;	(* письма этого Receive уходят в ящики до учёта «разобрано» *)
				INC(q);
				DonePar(w, c, stopping);
				IF stopping THEN Finish(k, i) END;	(* Terminated и Stopping детям — письма: «разобрано» считаем после них, иначе Quiesce проскочит *)
				INC(w.done); IF w.done = cnt30 THEN w.done := 0 END
			END
		END;
		Requeue(w, k, i, c, gen)
	END ProcessPar;

	PROCEDURE AnyWork (): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		FOR i := 0 TO nw - 1 DO IF wrk[i].qCount > 0 THEN RETURN TRUE END END;
		RETURN FALSE
	END AnyWork;

	PROCEDURE Steal (w: W; OUT kid, i: INTEGER): BOOLEAN;
	(* Своя очередь пуста: кража у других нитей, с случайной жертвы. *)
		VAR j, v: INTEGER; t: LONGINT;
	BEGIN
		IF nw < 2 THEN RETURN FALSE END;
		t := LONG(w.seed) * 1103515245 + 12345; w.seed := SHORT(t MOD 2147483648);
		v := w.seed DIV 65536 MOD nw;
		FOR j := 0 TO nw - 1 DO
			IF (v # w.idx) & QSteal(w, wrk[v], kid, i) THEN RETURN TRUE END;
			INC(v); IF v = nw THEN v := 0 END
		END;
		RETURN FALSE
	END Steal;

	PROCEDURE Park (w: W; idle: INTEGER);
	(* Нет работы: сначала крутимся, потом уступаем процессор, потом спим на условной переменной; при таймерах
	   вместо сна короткие паузы (срок надо заметить). *)
		VAR r, x: INTEGER;
	BEGIN
		IF idle < spinN THEN
			IF w.spin = 0 THEN w.spin := 1; x := Xadd(S.ADR(spinners), 1) END;
			IF idle < 64 THEN Relax; Relax; Relax; Relax ELSE VOs.hook.Yield END
		ELSE
			IF w.spin # 0 THEN w.spin := 0; IF ~(mutParSpinStuck IN mutations) THEN x := Xadd(S.ADR(spinners), -1) END END;
			VOs.hook.Lock(mu^);
			x := Xadd(S.ADR(sleepers), 1);
			IF AnyWork() OR (quitting # 0) THEN
				x := Xadd(S.ADR(sleepers), -1); VOs.hook.Unlock(mu^)
			ELSIF nextDl >= 0 THEN
				x := Xadd(S.ADR(sleepers), -1); VOs.hook.Unlock(mu^); Os.hook.SleepUs(100)
			ELSE
				VOs.hook.Wait(cv^, mu^);
				IF ~(mutParWakeStuck IN mutations) THEN wakePend := 0 END;
				x := Xadd(S.ADR(sleepers), -1); VOs.hook.Unlock(mu^)
			END
		END
	END Park;

	PROCEDURE RecoverPar (w: W);
	(* Трап в Receive на нити w (siglongjmp из OnWorkerTrap): письмо потеряно, актор отказал — решает надзор, как в Run. *)
		VAR k: Kind; i, gen, h: INTEGER; c: Cell; stopping: BOOLEAN; none: Ref;
	BEGIN
		w.inRecv := 0; w.hung := 0;
		IF w.curKid = 0 THEN RETURN END;
		IF dbg # NIL THEN Clear(none); dbg(evTrap, w.curRef, none, 0, Kernel.err) END;
		IF w.bufN > 0 THEN FlushBuf(w) END;
		k := Find(w.curKid); i := w.curI; c := CellOf(k, i); gen := w.curRef.gen;
		WHILE slowOwner = w.tcb DO SlowUnlock END;	(* трап под замком редких операций — замок снимаем *)
		FOR h := 0 TO nHooks - 1 DO hooks[h]() END;
		IF w.curOuter # 0 THEN Free(w.curBlk); w.curBlk := w.curOuter; w.curOuter := 0 END;	(* трап в Replay *)
		stopping := (w.curBlk # 0) & (MTypeAt(BlockAdr(w.curBlk)) = tStopping);
		w.curStashed := 0;
		DonePar(w, c, stopping);
		SlowLock;
		IF stopping THEN INC(k.failed); Finish(k, i)
		ELSIF ~(mutParTrapDrop IN mutations) THEN Fail(k, i)
		END;
		SlowUnlock;
		(* «Разобрано» — после Fail/Finish: они посылают письма и заказы перезапуска (надзор); раньше учёта Quiesce
		   видел ноль в пути между учётом и этими отправками и возвращал тишину до перезапуска братьев *)
		IF ~(mutParTrapNoDone IN mutations) THEN INC(w.done); IF w.done = cnt30 THEN w.done := 0 END END;
		Requeue(w, k, i, c, gen)
	END RecoverPar;

	PROCEDURE OnWorkerTrap (pc, sp, fp: S.ADDRESS);
	(* Обработчик трапов рабочих нитей (ActorVOs.SetTrap): своя нить исполнителя — назад в Guard; чужая — отчёт ядра
	   и выход (на Linux Unwind не возвращается, на Windows возвращается: сразу выходим). *)
		VAR me: S.ADDRESS; i: INTEGER; w: W;
	BEGIN
		me := Kernel.ThisThread();
		FOR i := 0 TO nw - 1 DO
			w := wrk[i];
			IF (w.tcb = me) & (w.armed = 1) THEN
				IF placeHook # NIL THEN placeHook(i, pc, sp, fp) END;	(* отладчик снимает стек трапа, пока он цел *)
				w.armed := 0; VOs.hook.Unwind(i); RETURN
			END
		END
	END OnWorkerTrap;

	PROCEDURE ^ WorkerMain (arg: S.ADDRESS);

	PROCEDURE Replace (): BOOLEAN;
	(* Нить на смену зависшей (ADR 0112): новая запись с номером nw и новая нить ОС. Зависшая остаётся в wrk: её очередь
	   крадут остальные, а вернувшись из Receive, она работает дальше. Пред: watchLock взят. *)
		VAR a: S.ADDRESS; i, n: INTEGER;
	BEGIN
		n := nw;
		IF (n >= maxW) OR (quitting # 0) THEN RETURN FALSE END;
		a := Map(wBytes); IF a = 0 THEN RETURN FALSE END;
		wrk[n] := S.VAL(W, a); wrk[n].idx := n; wrk[n].seed := 12345 + 7919 * n;
		FOR i := 0 TO 127 DO wneg[i] := 0 END;	(* новая нить ОС могла получить адрес нити, записанной «не рабочей» *)
		nw := n + 1;	(* до запуска: MyW новой нити ищет её запись среди первых nw *)
		IF ~VOs.hook.Start(WorkerMain, a, threads[n]) THEN nw := n; wrk[n] := NIL; Unmap(a, wBytes); RETURN FALSE END;
		INC(created); INC(parts);
		RETURN TRUE
	END Replace;

	PROCEDURE WatchHung* (): INTEGER;
	(** Сторож времени Receive (ADR 0112): рабочая нить, чей Receive идёт дольше срока SetReceiveLimit, помечается
		зависшей — её актор откажет по надзору, когда обработчик вернётся (трап hungTrap: письмо потеряно, решает
		стратегия родителя), а на смену запускается новая рабочая нить (до maxW). Код обработчика не прерывается: отменить
		нить посреди Receive безопасно нельзя (замки, куча, состояние ячейки). Зовут рабочие нити (при таймерах и без
		работы) и Quiesce; можно звать с любой нити.
		Пост: зависших нитей замечено этим вызовом. *)
		VAR i, n, now, x: INTEGER; w: W;
	BEGIN
		n := 0;
		IF ~par OR (recvLimit <= 0) OR (mut2NoHungWatch IN mutations2) THEN RETURN 0 END;
		now := HungNow();
		i := 0;
		WHILE i < nw DO
			w := wrk[i];
			IF (w # NIL) & (w.inRecv # 0) & (w.hung = 0) & ((now - w.rt0) MOD ms30 > recvLimit) THEN
				IF Xchg(S.ADR(w.hung), 1) = 0 THEN
					INC(n); x := Xadd(S.ADR(hungs), 1);
					IF Xchg(S.ADR(watchLock), 1) = 0 THEN
						IF Replace() THEN x := Xadd(S.ADR(replaced), 1) END;
						watchLock := 0
					END
				END
			END;
			INC(i)
		END;
		RETURN n
	END WatchHung;

	PROCEDURE SetReceiveLimit* (ms: INTEGER);
	(** Срок одного Receive, мс; 0 — сторож выключен (по умолчанию). В режиме нитей — по реальным часам (WatchHung); в
		последовательном Run под SetSimClock — по модельным (ADR 0151): Receive, за который модельное время ушло дальше
		срока, кончается отказом hungTrap после возврата, и это повторяется по зерну. Пред: ms >= 0 — 20. *)
	BEGIN
		ASSERT(ms >= 0, 20); recvLimit := ms; simWatch := simOn & (ms > 0)
	END SetReceiveLimit;

	PROCEDURE Hung* (IN r: Ref): BOOLEAN;
	(** Пост: Receive актора r идёт дольше срока и замечен сторожем (WatchHung); актор откажет, когда обработчик вернётся.
		В последовательном Run под SetSimClock — Receive актора r идёт сейчас и модельное время с его начала ушло дальше
		срока (зов из самого обработчика; ADR 0161); иначе вне режима нитей — FALSE. *)
		VAR i: INTEGER; w: W;
	BEGIN
		IF ~par THEN
			RETURN simWatch & (curK # NIL) & Same(curRef, r) & (simNow - simT0 > recvLimit) & ~(mut2NoHungWatch IN mutations2)
		END;
		FOR i := 0 TO nw - 1 DO
			w := wrk[i];
			IF (w # NIL) & (w.hung # 0) & (w.inRecv # 0) & Same(w.curRef, r) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END Hung;

	PROCEDURE WorkerLoop (arg: S.ADDRESS);
	(* Разбор писем на рабочей нити; выходит по quitting. Точка отката (Guard) — снаружи. *)
		VAR w: W; kid, i, idle, x, tick: INTEGER; k: Kind; got: BOOLEAN;
	BEGIN
		w := S.VAL(W, arg); w.armed := 1;
		idle := 0; tick := 0;
		WHILE quitting = 0 DO
			got := QPop(w, kid, i);
			IF ~got THEN got := Steal(w, kid, i) END;
			IF got THEN
				k := Find(kid);
				IF w.spin # 0 THEN w.spin := 0; x := Xadd(S.ADR(spinners), -1) END;
				IF (sleepers > 0) & (w.qCount > 0) THEN WakeSleepers END;	(* работы больше, чем мы разберём: будим следующую *)
				IF (k # NIL) & (i < k.hi) THEN ProcessPar(w, k, i) END;
				idle := 0; tick := (tick + 1) MOD 64
			END;
			IF ((tick = 0) OR ~got) & (nextDl >= 0) & (Clock() >= nextDl) & TrySlow() THEN
				FireTimers; SlowUnlock
			END;
			IF ((tick = 0) OR ~got) & (recvLimit > 0) THEN x := WatchHung() END;
			IF ~got THEN
				Park(w, idle); IF idle < 1000000 THEN INC(idle) END
			END
		END;
		w.armed := 0
	END WorkerLoop;

	PROCEDURE WorkerMain (arg: S.ADDRESS);
	(* Тело рабочей нити (ActorVOs.Start): регистрация в ядре, затем разбор под Guard; трап в Receive — откат в
	   Guard и RecoverPar, потом снова в цикл. После отката локальные переменные не доверяем. *)
		VAR w: W; x: INTEGER; trapped: BOOLEAN;
	BEGIN
		w := S.VAL(W, arg);
		VOs.hook.BlockSignals;
		IF ~Kernel.RegisterThread() THEN	(* зовётся из процедуры-входа нити, до всякого NEW *)
			w.spare := 1; x := Xadd(S.ADR(started), 1); RETURN
		END;
		w.tcb := Kernel.ThisThread();
		x := Xadd(S.ADR(started), 1);
		REPEAT
			w := S.VAL(W, arg);
			trapped := VOs.hook.Guard(w.idx, WorkerLoop, arg);
			IF trapped THEN w := S.VAL(W, arg); RecoverPar(w) END
		UNTIL ~trapped;
		Kernel.UnregisterThread
	END WorkerMain;

	PROCEDURE SyncStats;
	(* blocksUsed = блоков, взятых из участков, минус свободные (общие списки и запасы нитей). *)
		VAR c, i, n: INTEGER;
	BEGIN
		n := blkTotal;
		FOR c := 0 TO nClasses - 1 DO
			DEC(n, freeCnt[c]); DEC(n, extCnt[c]); DEC(n, mN[c]); DEC(n, xN[c]);
			FOR i := 0 TO nw - 1 DO DEC(n, wrk[i].cCnt[c]) END
		END;
		blocksUsed := n
	END SyncStats;

	PROCEDURE BlocksInUse* (): INTEGER;
	(** Пост: блоков занято (письма, отложенные, таймеры, расширения). В многонитевом режиме точно только при тишине. *)
	BEGIN
		IF par THEN SyncStats END;
		RETURN blocksUsed
	END BlocksInUse;

	PROCEDURE InFlight* (): INTEGER;
	(** Пост: писем отправлено и ещё не разобрано (в ящиках и в разборе). Ноль, прочитанный дважды подряд, — тишина:
		ни одного письма в пути (таймеры в счёт не идут — Timers). Сначала читается «разобрано», потом «отправлено»,
		поэтому результат не бывает ниже истинного. Вне многонитевого режима — Ready. *)
		VAR i: INTEGER; d, sn: LONGINT;
	BEGIN
		IF ~par THEN RETURN rqCount END;
		d := 0;
		FOR i := 0 TO nw - 1 DO d := d + wrk[i].done END;
		d := d + NextAtP(S.ADR(extDone)) MOD cnt30;
		sn := NextAtP(S.ADR(extSent)) MOD cnt30;
		FOR i := 0 TO nw - 1 DO sn := sn + wrk[i].sent END;
		RETURN SHORT((sn - d) MOD cnt30)
	END InFlight;

	PROCEDURE Quiesce* (timeoutMs: INTEGER): BOOLEAN;
	(** Ждёт тишины: ни одного письма в пути (InFlight = 0 дважды подряд с паузой). Вызов с любой нити вне Receive.
		Пост: TRUE — тишина; FALSE — не наступила за timeoutMs. Вне многонитевого режима — TRUE, если Ready = 0. *)
		VAR t0: LONGINT; r: INTEGER;
	BEGIN
		IF ~par THEN RETURN rqCount = 0 END;
		IF ~(mutExtBatchNoWait IN mutations) THEN FlushMine END;	(* тишина главной нити включает её пачку *)
		t0 := Services.Ticks();
		LOOP
			IF InFlight() = 0 THEN
				Os.hook.SleepUs(50);
				IF InFlight() = 0 THEN RETURN TRUE END
			END;
			IF Services.Ticks() - t0 >= timeoutMs THEN RETURN FALSE END;
			IF recvLimit > 0 THEN r := WatchHung() END;
			VOs.hook.Yield
		END
	END Quiesce;

	PROCEDURE Lock*;
	(** Грубый замок надстроек над исполнителем (виды с общим состоянием, ADR 0079): рекурсивный, вне многонитевого
		режима ничего не делает. Его же держат таймеры, каталог и Spawn/Stop; держатель не ждёт ничьих писем под замком. *)
	BEGIN
		SlowLock
	END Lock;

	PROCEDURE Unlock*;
	BEGIN
		SlowUnlock
	END Unlock;

	PROCEDURE Drain* (): INTEGER;
	(** Разбирает всё, что в пути: вне многонитевого режима — Run(-1); в нём — ждёт тишины (Quiesce), на время
		ожидания отдавая замок Lock (его ждут обработчики на нитях), и берёт обратно. Вызов вне Receive.
		Пост: писем доставлено (в режиме нитей 0 — считают нити). *)
		VAR me: S.ADDRESS; d: INTEGER; ok: BOOLEAN;
	BEGIN
		IF ~par THEN RETURN Run(-1) END;
		me := Kernel.ThisThread(); d := 0;
		IF slowOwner = me THEN d := slowDepth; slowDepth := 0; slowOwner := 0; UnlockAt(S.ADR(slowLock)) END;
		ok := Quiesce(600000);
		IF d > 0 THEN LockAt(S.ADR(slowLock)); slowOwner := me; slowDepth := d END;
		RETURN 0
	END Drain;

	PROCEDURE BeginBatch*;
	(** Открывает пачку отправлений главной нити (ADR 0094). Пока пачка открыта, письма (Tell, Spawn, Stop, Unclaim и
		прочее) с главной нити ложатся в ящики как обычно, но акторы, которых они делают готовыми, не встают в очереди
		рабочих нитей: их разберут после публикации — EndBatch внешнего уровня, Flush, полной пачки (4096 акторов) или
		ожидания главной нити (Quiesce, Drain, Claim занятого актора, Yield, занятые замки Lock и RLock). До
		публикации письмо в пути (InFlight его считает), Tell уже вернул TRUE, порядок писем не меняется. Вложенные
		пары считаются; память пачки берётся один раз, без кучи. Вне режима нитей и не с главной нити (той, что
		звала StartWorkers) — ничего не делает: письма идут сразу. StopWorkers закрывает пачку. *)
	BEGIN
		IF par & (Kernel.ThisThread() = extT) THEN
			IF bq = 0 THEN bq := Map(Pages(extBatchCap, 8)); IF bq = 0 THEN RETURN END END;	(* без памяти — без пачки *)
			INC(bDepth)
		END
	END BeginBatch;

	PROCEDURE EndBatch*;
	(** Закрывает уровень пачки; внешний уровень публикует её (как Flush). Без открытой пачки — ничего. *)
	BEGIN
		IF par & (Kernel.ThisThread() = extT) & (bDepth > 0) THEN
			DEC(bDepth);
			IF bDepth = 0 THEN FlushMine END
		END
	END EndBatch;

	PROCEDURE Flush*;
	(** Публикует пачку главной нити: её акторы — в очереди рабочих нитей; пачка остаётся открытой. С других нитей и
		без пачки — ничего. *)
	BEGIN
		FlushMine
	END Flush;

	PROCEDURE Batched* (): INTEGER;
	(** Пост: акторов в пачке главной нити, ещё не в очередях рабочих нитей (0 без пачки). *)
	BEGIN
		RETURN bN
	END Batched;

	PROCEDURE WorkerIndex* (): INTEGER;
	(** Пост: номер рабочей нити 0 .. Workers()-1, на которой идёт вызов; -1 — нить вне исполнителя. *)
		VAR w: W;
	BEGIN
		w := MyW();
		IF w = NIL THEN RETURN -1 END;
		RETURN w.idx
	END WorkerIndex;

	PROCEDURE Workers* (): INTEGER;
	(** Пост: число рабочих нитей; 0 — исполнитель последовательный. *)
	BEGIN
		IF par THEN RETURN nw END;
		RETURN 0
	END Workers;

	PROCEDURE ^ StopWorkers*;

	PROCEDURE StartWorkers* (n: INTEGER): BOOLEAN;
	(** Включает многонитевой исполнитель: n рабочих нитей ОС (ADR 0079). Готовые к этому моменту акторы
		раздаются по очередям нитей в порядке очереди Run (n = 1 разбирает их в том же порядке). После вызова:
		Tell, Spawn, Stop, After и прочее зовутся с любой нити; Run, Attach, Replay, Failed — трап 24; трап в
		Receive на рабочей нити — отказ актора, как в Run: письмо потеряно, решает надзор (siglongjmp из обработчика
		LinKernel.SetWorkerTrap, ADR 0047; обработчик ставит StartWorkers и снимает StopWorkers); актор ActorV исполняется не больше чем на
		одной нити сразу.
		Пред: 1 <= n <= maxW — 20; многонитевой режим не включён — 21; Run не идёт — 22; зовётся с главной нити ОС.
		Пост: TRUE — нити запущены и зарегистрированы в ядре (Kernel.AllowThreads, ADR 0065); FALSE — платформа не
		умеет (Linux с проверкой нити) или нить не запустилась, исполнитель последовательный. *)
		VAR i, kid, ci, r: INTEGER; k: Kind; c: Cell; a: S.ADDRESS; ok: BOOLEAN;
	BEGIN
		ASSERT((n >= 1) & (n <= maxW), 20); ASSERT(~par, 21); ASSERT(~running, 22);
		IF (Kernel.ThisThread() = 0) OR ~Kernel.AllowThreads() THEN RETURN FALSE END;
		a := Map(wBytes); IF a = 0 THEN RETURN FALSE END;
		mu := S.VAL(PMutex, a); cv := S.VAL(PCond, a + 1024);
		IF ~VOs.hook.MutexInit(mu^) OR ~VOs.hook.CondInit(cv^) THEN Unmap(a, wBytes); RETURN FALSE END;
		FOR i := 0 TO n - 1 DO
			a := Map(wBytes);
			IF a = 0 THEN
				WHILE i > 0 DO DEC(i); Unmap(S.VAL(S.ADDRESS, wrk[i]), wBytes); wrk[i] := NIL END;
				RETURN FALSE
			END;
			wrk[i] := S.VAL(W, a); wrk[i].idx := i; wrk[i].seed := 12345 + 7919 * i
		END;
		FOR i := 0 TO 127 DO whint[i] := 0; wneg[i] := 0 END;
		extT := Kernel.ThisThread(); bN := 0; bDepth := 0;
		nw := n; quitting := 0; started := 0; sleepers := 0; spinners := 0; wakePend := 0; extSent := 0; extDone := 0; rr := 0;
		(* очередь готовых Run -> очереди нитей; sched = 1 у тех, кто в очереди *)
		FOR kid := 1 TO nKinds - 1 DO
			k := kinds[kid];
			FOR ci := 0 TO k.hi - 1 DO
				c := CellOf(k, ci); c.sched := 0; c.inbox := 0; c.sinbox := 0;
				IF ODD(c.gen) THEN	(* письма, ждавшие в цепочках, — «отправлены» для счёта InFlight *)
					i := c.mh; WHILE i # 0 DO INC(extSent); i := NextAt(BlockAdr(i)) END;
					i := c.sh; WHILE i # 0 DO INC(extSent); i := NextAt(BlockAdr(i)) END
				END
			END
		END;
		i := 0;
		WHILE rqCount > 0 DO
			S.GET(rq + rqHead * 8, kid); S.GET(rq + rqHead * 8 + 4, ci);
			INC(rqHead); IF rqHead = rqCap THEN rqHead := 0 END; DEC(rqCount);
			k := Find(kid);
			IF (k # NIL) & (ci < k.hi) THEN
				c := CellOf(k, ci);
				c.flags := ORD(BITS(c.flags) - {fReady});
				IF ODD(c.gen) & (c.sched = 0) THEN c.sched := 1; QPush(wrk[i], kid, ci); i := (i + 1) MOD n END
			END
		END;
		nextDl := -1; PubDl;
		par := TRUE;
		ok := TRUE; created := 0;
		VOs.hook.SetTrap(OnWorkerTrap);
		FOR i := 0 TO n - 1 DO
			IF ok THEN
				IF VOs.hook.Start(WorkerMain, S.VAL(S.ADDRESS, wrk[i]), threads[i]) THEN INC(created) ELSE ok := FALSE END
			END
		END;
		WHILE started < created DO VOs.hook.Yield END;
		FOR i := 0 TO created - 1 DO IF wrk[i].spare # 0 THEN ok := FALSE END END;
		INC(parts, created);
		IF ~ok THEN StopWorkers; RETURN FALSE END;
		RETURN TRUE
	END StartWorkers;

	PROCEDURE StopWorkers*;
	(** Останавливает рабочие нити (каждая кончает разбор текущего актора) и возвращает последовательный
		исполнитель: письма из ящиков и очередей нитей встают в очередь Run. Тишину (Quiesce) ждёт вызывающий.
		Пред: зовётся не из Receive — 20. *)
		VAR i, kid, ci, cls, r, n, x: INTEGER; k: Kind; c: Cell;
	BEGIN
		IF ~par THEN RETURN END;
		ASSERT(MyW() = NIL, 20);
		bN := 0; bDepth := 0;	(* пачка главной нити: её акторы встанут в очередь Run обходом ячеек ниже *)
		quitting := 1;
		VOs.hook.Lock(mu^); VOs.hook.Broadcast(cv^); VOs.hook.Unlock(mu^);
		FOR i := 0 TO created - 1 DO VOs.hook.Join(threads[i]) END;
		VOs.hook.SetTrap(NIL);
		par := FALSE;
		FOR kid := 1 TO nKinds - 1 DO
			k := kinds[kid];
			FOR ci := 0 TO k.hi - 1 DO
				c := CellOf(k, ci);
				IF ODD(c.gen) THEN
					Take(c, TRUE); Take(c, FALSE);
					c.sched := 0; c.flags := ORD(BITS(c.flags) - {fReady, fRunning});
					n := 0; x := c.mh; WHILE x # 0 DO INC(n); x := NextAt(BlockAdr(x)) END;
					c.count := n;
					IF Runnable(c) THEN c.flags := ORD(BITS(c.flags) + {fReady}); PushReady(kid, ci) END
				END
			END
		END;
		FOR cls := 0 TO nClasses - 1 DO
			WHILE (extHead[cls] # 0) & ~(mutParExtNoFlush IN mutations) DO
				x := extHead[cls]; extHead[cls] := NextAt(BlockAdr(x)); DEC(extCnt[cls]);
				SetNext(BlockAdr(x), freeBlk[cls]); freeBlk[cls] := x; INC(freeCnt[cls])
			END;
			WHILE (mN[cls] > 0) & ~(mutParExtNoFlush IN mutations) DO
				DEC(mN[cls]); x := mBlk[cls, mN[cls]];
				SetNext(BlockAdr(x), freeBlk[cls]); freeBlk[cls] := x; INC(freeCnt[cls])
			END;
			WHILE xN[cls] > 0 DO
				DEC(xN[cls]); x := xBlk[cls, xN[cls]];
				SetNext(BlockAdr(x), freeBlk[cls]); freeBlk[cls] := x; INC(freeCnt[cls])
			END;
			FOR i := 0 TO nw - 1 DO
				WHILE wrk[i].cHead[cls] # 0 DO
					x := wrk[i].cHead[cls]; wrk[i].cHead[cls] := NextAt(BlockAdr(x));
					SetNext(BlockAdr(x), freeBlk[cls]); freeBlk[cls] := x; INC(freeCnt[cls])
				END
			END
		END;
		n := blkTotal;
		FOR cls := 0 TO nClasses - 1 DO DEC(n, freeCnt[cls]) END;
		blocksUsed := n;
		FOR i := 0 TO nw - 1 DO
			IF wrk[i].q # 0 THEN Unmap(wrk[i].q, Pages(wrk[i].qCap, 8)) END;
			Unmap(S.VAL(S.ADDRESS, wrk[i]), wBytes); wrk[i] := NIL
		END;
		Unmap(S.VAL(S.ADDRESS, mu), wBytes); mu := NIL; cv := NIL;
		nw := 0; created := 0; quitting := 0; extT := 0;
		IF rqCount > 0 THEN Wake END	(* исполнитель-действие (Attach) снова разбирает очередь Run *)
	END StopWorkers;


	(* --- посетитель и каталог ---------------------------------------------------------- *)

	(* --- профиль акторов (ADR 0086) -------------------------------------------------------------------- *)

	PROCEDURE ProfileOn* (on: BOOLEAN): BOOLEAN;
	(** Включает или выключает счётчики профиля: по виду акторов — писем, время в Receive, длина ящика в момент
		разбора, задержка письма от отправки до Receive (ProfileOf, ProfileTotal). Выключен — на письмо одна
		проверка флага, ни часов, ни памяти. Включается при первом вызове: таблицы (135 КБ) и по 4 байта метки на
		место письма — вне кучи, потом уже без выделений; повторное включение счётчики не обнуляет (ProfileReset).
		Зовётся с главной нити, в многонитевом режиме тоже. Пост: FALSE — не хватило памяти, профиль выключен. *)
		VAR s, i: INTEGER; a: S.ADDRESS; locked: BOOLEAN;
	BEGIN
		IF ~on THEN profOn := FALSE; RETURN TRUE END;
		IF profOn THEN RETURN TRUE END;
		IF pf = 0 THEN
			a := Map(pfBytes + pfmBytes); IF a = 0 THEN RETURN FALSE END;
			pf := a
		END;
		IF ~stampsOn THEN
			locked := par;
			IF locked THEN LockAt(S.ADR(poolLock)) END;	(* NewSlab в многонитевом режиме идёт под этим замком *)
			i := 0;
			FOR s := 0 TO slabs - 1 DO
				IF slabStamp[s] = 0 THEN slabStamp[s] := Map(slabPlaces * 4) END;
				IF slabStamp[s] = 0 THEN i := 1 END
			END;
			IF i = 0 THEN stampsOn := TRUE END;
			IF locked THEN UnlockAt(S.ADR(poolLock)) END;
			IF i # 0 THEN RETURN FALSE END
		END;
		profOn := TRUE;
		RETURN TRUE
	END ProfileOn;

	PROCEDURE Profiling* (): BOOLEAN;
	BEGIN
		RETURN profOn
	END Profiling;

	PROCEDURE ProfileReset*;
	(** Обнуляет счётчики профиля. Точно при тишине (Quiesce): нить, разбирающая письмо, может дописать своё. *)
	BEGIN
		IF pf # 0 THEN Zero(pf, pfBytes + pfmBytes) END
	END ProfileReset;

	PROCEDURE SumAt (VAR p: ProfileRec; tab: S.ADDRESS; slots, kx: INTEGER);
	(* К p — слот kx таблицы tab (slots слотов в строке) по всем строкам нитей. *)
		VAR row: INTEGER; r: Pf;
	BEGIN
		FOR row := 0 TO maxW DO
			r := S.VAL(Pf, tab + (row * slots + kx) * pfRecBytes);
			INC(p.msgs, r.msgs); INC(p.handlerNs, r.hNs); INC(p.mailN, r.mailN); INC(p.mailSum, r.mailSum);
			INC(p.delaySumNs, r.dSum);
			IF r.hMax > p.handlerMaxNs THEN p.handlerMaxNs := r.hMax END;
			IF r.mailMax > p.mailMax THEN p.mailMax := r.mailMax END;
			IF r.dMax > p.delayMaxNs THEN p.delayMaxNs := r.dMax END
		END
	END SumAt;

	PROCEDURE Sum (VAR p: ProfileRec; kx: INTEGER);
	BEGIN
		SumAt(p, pf, pfKinds, kx)
	END Sum;

	PROCEDURE Clean (VAR p: ProfileRec);
	BEGIN
		p.msgs := 0; p.handlerNs := 0; p.handlerMaxNs := 0; p.mailN := 0; p.mailSum := 0; p.mailMax := 0;
		p.delaySumNs := 0; p.delayMaxNs := 0
	END Clean;

	PROCEDURE ProfileOf* (k: Kind; OUT p: ProfileRec);
	(** Счётчики вида k (виды с номером от 63 вместе) по всем нитям с последнего ProfileReset. *)
	BEGIN
		Clean(p);
		IF (pf # 0) & (k # NIL) THEN
			IF k.id >= pfKinds THEN Sum(p, pfKinds - 1) ELSE Sum(p, k.id) END
		END
	END ProfileOf;

	PROCEDURE ProfileTotal* (OUT p: ProfileRec);
	(** Счётчики всех видов. *)
		VAR kx: INTEGER;
	BEGIN
		Clean(p);
		IF pf # 0 THEN FOR kx := 0 TO pfKinds - 1 DO Sum(p, kx) END END
	END ProfileTotal;

	PROCEDURE ProfileTypes* (): INTEGER;
	(** Пост: номера типов писем словаря — 1 .. результат - 1 (имя — TypeName). Номера от 63 в профиле считаются вместе. *)
	BEGIN
		RETURN nTypes
	END ProfileTypes;

	PROCEDURE ProfileOfType* (mtype: INTEGER; OUT p: ProfileRec);
	(** Счётчики писем типа номер mtype (словарь, TypeName; служебные Started, Stopping — тоже свои номера) по всем
		видам и нитям с последнего ProfileReset; номера от 63 — вместе. Без выделений (ADR 0198). *)
	BEGIN
		Clean(p);
		IF (pf # 0) & (mtype > 0) & (mtype < nTypes) THEN
			IF mtype >= pfTypes THEN SumAt(p, pf + pfBytes, pfTypes, pfTypes - 1) ELSE SumAt(p, pf + pfBytes, pfTypes, mtype) END
		END
	END ProfileOfType;

	PROCEDURE ProfileOfMsg* (IN sample: Msg; OUT p: ProfileRec);
	(** Счётчики писем типа sample (значение не используется); тип, которого ещё не было, — нули. *)
	BEGIN
		ProfileOfType(TypeNo(Kernel.TypeOf(sample)), p)
	END ProfileOfMsg;

	PROCEDURE Visit (VAR v: Visitor; IN self: Ref; VAR s: State);
	BEGIN
		v.Do(self, s)
	END Visit;

	PROCEDURE With* (IN r: Ref; VAR v: Visitor): BOOLEAN;
	(** v.Do получает состояние живого актора r без копии.
		Пост: TRUE — Do вызван; FALSE — r не адресует актор. *)
		VAR k: Kind; c: Cell;
	BEGIN
		IF ~Occupied(r, k, c) THEN RETURN FALSE END;
		Hold(k, r.i);
		Visit(v, r, S.THISRECORD(StateAdr(k, r.i), S.VAL(S.ADDRESS, k.typ)));
		Release(k, r.i);
		RETURN TRUE
	END With;

	PROCEDURE SelfRef* (OUT r: Ref);
	(** Пост: адрес актора, чьё письмо разбирается на этой нити, или пустой (в режиме нитей — по нити). *)
	BEGIN
		Self(r)
	END SelfRef;

	PROCEDURE SpinLock* (VAR w: INTEGER);
	(** Короткий спин-замок на слове w (0 — свободен), не рекурсивный; держатель не зовёт ничего, что берёт Lock. *)
	BEGIN
		LockAt(S.ADR(w))
	END SpinLock;

	PROCEDURE AtomicAdd* (VAR n: INTEGER; d: INTEGER);
	(** n := n + d одной атомарной операцией (счётчики надстроек: общий замок на каждый счёт делал из них узкое место нитей). *)
		VAR x: INTEGER;
	BEGIN
		IF mutParPlainCount IN mutations THEN INC(n, d); RETURN END;
		x := Xadd(S.ADR(n), d)
	END AtomicAdd;

	PROCEDURE AtomicInc* (VAR n: LONGINT);
	(** n := n + 1: младшие четыре байта атомарно, перенос в старшие — отдельной операцией (читатель в этот миг может
		увидеть счёт на 2^32 меньше: счётчики читают при тишине). *)
		VAR x: INTEGER;
	BEGIN
		IF mutParPlainCount IN mutations THEN INC(n); RETURN END;
		x := Xadd(S.ADR(n), 1);
		IF x = -1 THEN x := Xadd(S.ADR(n) + 4, 1) END
	END AtomicInc;

	PROCEDURE SpinUnlock* (VAR w: INTEGER);
	BEGIN
		UnlockAt(S.ADR(w))
	END SpinUnlock;

	PROCEDURE OnTrap* (h: TrapHook);
	(** Надстройка просит звать h после трапа в Receive рабочей нити (RecoverPar): снять свои замки, которые держала нить. *)
	BEGIN
		IF nHooks < LEN(hooks) THEN hooks[nHooks] := h; INC(nHooks) END
	END OnTrap;

	PROCEDURE (VAR l: RLock) Lock*, NEW;
	(** Берёт замок; тот же владелец (нить) берёт его повторно. Вне режима нитей ничего не делает. *)
		VAR me: S.ADDRESS; w: W; n: INTEGER;
	BEGIN
		IF par THEN
			me := Kernel.ThisThread();
			IF l.owner = me THEN INC(l.depth)
			ELSE
				IF NextAtP(S.ADR(l.w)) # 0 THEN	(* занят: пачка этой нити не должна ждать у держателя, которому нужны эти письма в ящике (StopQuiet ждёт inflight) *)
					w := MyW();
					IF (w # NIL) & (w.bufN > 0) THEN FlushBuf(w) END;
					FlushMine	(* и пачка главной нити (ADR 0094): держатель может ждать её акторов *)
				END;
				n := 0;
				WHILE (NextAtP(S.ADR(l.w)) # 0) OR (Xchg(S.ADR(l.w), 1) # 0) DO
					INC(n); IF n < 100 THEN Relax ELSE VOs.hook.Yield; n := 0 END
				END;
				l.owner := me; l.depth := 1
			END
		END
	END Lock;

	PROCEDURE (VAR l: RLock) Unlock*, NEW;
	BEGIN
		IF par THEN
			DEC(l.depth);
			IF l.depth = 0 THEN l.owner := 0; UnlockAt(S.ADR(l.w)) END
		END
	END Unlock;

	PROCEDURE (VAR l: RLock) Drop*, NEW;
	(** Трап под замком (RecoverPar): если замок держит эта нить — снять целиком. *)
	BEGIN
		IF par & (l.owner = Kernel.ThisThread()) THEN l.depth := 0; l.owner := 0; UnlockAt(S.ADR(l.w)) END
	END Drop;

	PROCEDURE (VAR l: RLock) Suspend* (): INTEGER, NEW;
	(** Отдаёт замок целиком на время ожидания (Drain), если его держит эта нить. Пост: глубина для Resume; 0 — не держала. *)
		VAR d: INTEGER;
	BEGIN
		d := 0;
		IF par & (l.owner = Kernel.ThisThread()) THEN d := l.depth; l.depth := 0; l.owner := 0; UnlockAt(S.ADR(l.w)) END;
		RETURN d
	END Suspend;

	PROCEDURE (VAR l: RLock) Resume* (d: INTEGER), NEW;
	(** Берёт обратно замок, отданный Suspend (d — его результат; 0 — ничего). *)
	BEGIN
		IF par & (d > 0) THEN LockAt(S.ADR(l.w)); l.owner := Kernel.ThisThread(); l.depth := d END
	END Resume;

	PROCEDURE Yield*;
	(** Уступает процессор другой нити (для ожидания занятого актора, Claim = 1). *)
		VAR r: INTEGER;
	BEGIN
		IF ~(mutExtBatchNoWait IN mutations) THEN FlushMine END;	(* ждущий занятого актора не ждёт свою же пачку *)
		VOs.hook.Yield
	END Yield;

	PROCEDURE Claim* (IN r: Ref): INTEGER;
	(** Занимает ячейку актора r, пока он не разбирает письмо: до Unclaim обработчики на нитях её не берут, состояние
		можно читать и менять (With, Stop) без гонки с его обработчиком (ADR 0079: зёрна без общего замка). Вне режима
		нитей занимать нечего: 0, если актор есть.
		Пост: 0 — занята, парный Unclaim обязателен; 1 — актор занят (в очереди или разбирает письмо): не ждёт, звать
		позже и не под замком, которого ждёт чья-то нить; 2 — r не адресует актор. Вызов не из обработчика r. *)
		VAR k: Kind; c: Cell; x: INTEGER;
	BEGIN
		IF ~Occupied(r, k, c) THEN RETURN 2 END;
		IF ~par THEN RETURN 0 END;
		IF (c.sched # 0) OR (Xchg(S.ADR(c.sched), 1) # 0) THEN
			IF ~(mutExtBatchNoWait IN mutations) THEN FlushMine END;	(* актор может быть занят пачкой главной нити: публикуем, его разберут *)
			RETURN 1
		END;
		IF (c.gen # r.gen) OR (fStopping IN BITS(c.flags)) THEN
			x := Xchg(S.ADR(c.sched), 0);
			(* на время занятия письмо (Stopping, Started нового жильца) не ставило ячейку в очередь: перепроверка, как в Unclaim *)
			IF ODD(c.gen) & Pending(c) & (Xchg(S.ADR(c.sched), 1) = 0) THEN Schedule(k.id, r.i) END;
			RETURN 2
		END;
		RETURN 0
	END Claim;

	PROCEDURE ^ StopQuietAt (IN r: Ref; k: Kind; c: Cell): BOOLEAN;

	PROCEDURE StopQuiet* (IN r: Ref): BOOLEAN;
	(** Остановка без потери писем (выгрузка зерна): ставит флаг остановки (новые письма получают отказ), ждёт отправителей
		в пути и, если в ящике успело оказаться письмо, флаг снимает и отказывает. Зовётся для ячейки, занятой Claim,
		или из обработчика самого актора. Вне режима нитей — Stop.
		Пост: TRUE — актор останавливается; FALSE — в ящике есть письма или актор уже останавливается: звать позже. *)
		VAR k: Kind; c: Cell; res0: BOOLEAN;
	BEGIN
		IF ~par THEN res0 := Stop(r); RETURN TRUE END;
		RETURN Occupied(r, k, c) & StopQuietAt(r, k, c)
	END StopQuiet;

	PROCEDURE StopQuietAt (IN r: Ref; k: Kind; c: Cell): BOOLEAN;
	(* StopQuiet в режиме нитей для занятой ячейки c актора r (Occupied уже проверен). *)
		VAR res0: BOOLEAN; n: INTEGER;
	BEGIN
		IF ~SetStopping(c) THEN RETURN FALSE END;	(* флаг — Cas с барьером (Деккер с отправителем) *)
		n := 0;
		WHILE c.inflight > 0 DO INC(n); IF n < 100 THEN Relax ELSE VOs.hook.Yield; n := 0 END END;
		IF Pending(c) THEN
			n := Xchg(S.ADR(c.flags), ORD(BITS(c.flags) - {fStopping})); res0 := FALSE
		ELSIF c.ext = 0 THEN
			DoStop(r, k, c); res0 := TRUE	(* без детей и таймеров: один Stopping в служебный ящик, замка не нужно *)
		ELSE
			SlowLock; DoStop(r, k, c); SlowUnlock; res0 := TRUE
		END;
		RETURN res0
	END StopQuietAt;

	PROCEDURE Unclaim* (IN r: Ref; stop: BOOLEAN): BOOLEAN;
	(** Отпускает ячейку, занятую Claim; stop = TRUE — перед этим StopQuiet. Письма, пришедшие за время занятия, не
		ставили ячейку в очередь: перепроверка, как в Requeue. Пост: stop = TRUE и TRUE — актор останавливается. *)
		VAR k: Kind; c: Cell; x: INTEGER; stopped: BOOLEAN;
	BEGIN
		IF ~par THEN RETURN ~stop OR StopQuiet(r) END;
		IF ~Occupied(r, k, c) THEN RETURN ~stop END;	(* как прежде: StopQuiet незанятой ячейки — FALSE *)
		stopped := ~stop OR StopQuietAt(r, k, c);
		x := Xchg(S.ADR(c.sched), 0);
		IF (c.gen = r.gen) & Pending(c) & (Xchg(S.ADR(c.sched), 1) = 0) THEN Schedule(k.id, r.i) END;
		RETURN stopped
	END Unclaim;

	(* --- горячая замена кода вида (ADR 0110) ------------------------------------------------- *)

	PROCEDURE Schema (t: Kernel.Type): OldField;
	(* Пост: поля записи t по всем уровням расширения (имя, смещение, размер, отпечаток раскладки, форма; у вложенной
	   записи — её поля в sub). *)
		VAR lev, j, i, a: INTEGER; b, st: Kernel.Type; obj: Kernel.Object; f, l: OldField; okk: BOOLEAN;
	BEGIN
		l := NIL; lev := t.id DIV 16 MOD 16;
		FOR j := 0 TO lev DO
			b := t.base[j];
			FOR i := 0 TO b.fields.num - 1 DO
				obj := S.VAL(Kernel.Object, S.ADR(b.fields.obj[i])); st := obj.struct;
				NEW(f); Kernel.GetObjName(b.mod, obj, f.name); f.offs := obj.offs;
				okk := TRUE; CalcStruct(st, 8, a, f.fp, okk); f.size := StructSize(st);
				IF (f.size < 0) & (S.VAL(S.ADDRESS, st) DIV 256 # 0) & (st.id MOD 4 # 2) THEN
					f.size := SIZE(S.ADDRESS)	(* указатель [untagged] или процедура: слово переносится, Relink его проверит (ADR 0113) *)
				END;
				IF S.VAL(S.ADDRESS, st) DIV 256 = 0 THEN f.form := Lo(S.VAL(S.ADDRESS, st) MOD 256) ELSE f.form := 0 END;
				IF (f.form = 0) & (st.id MOD 4 = 1) THEN f.sub := Schema(st)
				ELSIF (f.form = 0) & (st.id MOD 4 = 2) & ~(mut2SwapArrWhole IN mutations2) THEN ArrayShape(st, f)
				END;
				f.next := l; l := f
			END
		END;
		RETURN l
	END Schema;

	PROCEDURE ArrayShape (t: Kernel.Type; f: OldField);
	(* Поле f — массив t (ADR 0117): элементы — записи — len, es, sub (перенос по элементам и полям); элементы — слова
	   (указатели [untagged], процедуры; StructSize = -1) — size = число слов * SIZE(S.ADDRESS), слова переносятся, Relink их
	   проверит. Многомерный массив — элементы подряд, форма измерений в nd, dim — все измерения (ADR 0154, 0166). *)
		VAR e: Kernel.Type; n, d: INTEGER;
	BEGIN
		e := t; d := 0;
		WHILE (S.VAL(S.ADDRESS, e) DIV 256 # 0) & (e.id MOD 4 = 2) DO INC(d); e := e.base[0] END;
		f.nd := d; NEW(f.dim, d);
		e := t; n := 1; d := 0;
		WHILE d < f.nd DO f.dim[d] := e.size; n := n * e.size; INC(d); e := e.base[0] END;
		IF (S.VAL(S.ADDRESS, e) DIV 256 # 0) & (e.id MOD 4 = 1) THEN
			f.len := n; f.es := e.size; f.sub := Schema(e)
		ELSIF f.size < 0 THEN f.size := n * SIZE(S.ADDRESS); f.words := TRUE
		END
	END ArrayShape;

	PROCEDURE ReadOld (f: OldField; a: S.ADDRESS; OUT o: Old);
		VAR b: BYTE; sc: SHORTCHAR; ch: CHAR; si: SHORTINT; i: INTEGER; sr: SHORTREAL; set: SET;
	BEGIN
		o.form := f.form; o.int := 0; o.real := 0;
		CASE f.form OF
		| 1, 4: S.GET(a, b); o.int := b
		| 2: S.GET(a, sc); o.int := ORD(sc)
		| 3: S.GET(a, ch); o.int := ORD(ch)
		| 5: S.GET(a, si); o.int := si
		| 6: S.GET(a, i); o.int := i
		| 7: S.GET(a, sr); o.real := sr
		| 8: S.GET(a, o.real)
		| 9: S.GET(a, set); o.int := ORD(set)
		| 10: S.GET(a, o.int)
		ELSE o.form := 0
		END
	END ReadOld;

	PROCEDURE CallMigrate (VAR s: State; IN field: ARRAY OF CHAR; IN o: Old);
	BEGIN
		s.Migrate(field, o)
	END CallMigrate;

	PROCEDURE FindField (l: OldField; IN name: ARRAY OF CHAR): OldField;
	BEGIN
		WHILE (l # NIL) & (l.name # name) DO l := l.next END;
		RETURN l
	END FindField;

	PROCEDURE SameLayout (g, f: OldField): BOOLEAN;
	BEGIN
		RETURN (g.fp = f.fp) & (g.size = f.size) & (g.form = f.form)
	END SameLayout;

	PROCEDURE JoinName (IN path, name: ARRAY OF CHAR; OUT full: Kernel.Name);
	(* full = path.name (path пуст — name); лишнее отрезается. *)
		VAR i, j: INTEGER;
	BEGIN
		i := 0; WHILE (i < LEN(path)) & (path[i] # 0X) & (i < LEN(full) - 1) DO full[i] := path[i]; INC(i) END;
		IF (i > 0) & (i < LEN(full) - 1) THEN full[i] := "."; INC(i) END;
		j := 0; WHILE (j < LEN(name)) & (name[j] # 0X) & (i < LEN(full) - 1) DO full[i] := name[j]; INC(i); INC(j) END;
		full[i] := 0X
	END JoinName;

	PROCEDURE IndexName (IN path: ARRAY OF CHAR; k: INTEGER; OUT full: Kernel.Name);
	(* full = path[k] (элемент массива, ADR 0117); лишнее отрезается. *)
		VAR i, j, d: INTEGER; dig: ARRAY 12 OF CHAR;
	BEGIN
		i := 0; WHILE (i < LEN(path)) & (path[i] # 0X) & (i < LEN(full) - 1) DO full[i] := path[i]; INC(i) END;
		d := 0; REPEAT dig[d] := CHR(ORD("0") + k MOD 10); k := k DIV 10; INC(d) UNTIL k = 0;
		IF i + d + 2 < LEN(full) THEN
			full[i] := "["; INC(i);
			FOR j := d - 1 TO 0 BY -1 DO full[i] := dig[j]; INC(i) END;
			full[i] := "]"; INC(i)
		END;
		full[i] := 0X
	END IndexName;

	PROCEDURE ElemCount (f: OldField): INTEGER;
	BEGIN
		IF f.len > 0 THEN RETURN f.len ELSE RETURN f.size DIV SIZE(S.ADDRESS) END
	END ElemCount;

	PROCEDURE ElemIndex (g, f: OldField; i: INTEGER; OUT j: INTEGER): BOOLEAN;
	(* Элемент i прежнего массива (поле g) — элемент j нового (поле f): та же размерность — по индексам измерений (ADR
	   0154, любая глубина — 0166), одномерный — по номеру. Разную размерность отвергает ShapeOk до переноса (ADR 0166);
	   под порчей — линейный номер. FALSE — элемента в новой форме нет. *)
		VAR d, k, m: INTEGER;
	BEGIN
		IF (g.nd = f.nd) & (g.nd > 1) & ~(mut2SwapArrLinear IN mutations2) THEN
			j := 0; m := 1;
			FOR d := g.nd - 1 TO 0 BY -1 DO
				k := i MOD g.dim[d]; i := i DIV g.dim[d];
				IF k >= f.dim[d] THEN RETURN FALSE END;
				INC(j, k * m); m := m * f.dim[d]
			END;
			RETURN TRUE
		END;
		j := i;
		RETURN i < ElemCount(f)
	END ElemIndex;

	PROCEDURE ElemName (IN path: ARRAY OF CHAR; f: OldField; j: INTEGER; OUT full: Kernel.Name);
	(* full = path[j] (один ряд) или path[i0][i1]... по форме f (ADR 0154). *)
		VAR d, m: INTEGER; t: Kernel.Name;
	BEGIN
		IF (f.nd <= 1) OR (mut2SwapArrLinear IN mutations2) THEN IndexName(path, j, full); RETURN END;
		m := 1; FOR d := 0 TO f.nd - 1 DO m := m * f.dim[d] END;
		full := path$;
		FOR d := 0 TO MIN(f.nd, nameDims) - 1 DO m := m DIV f.dim[d]; t := full$; IndexName(t, j DIV m, full); j := j MOD m END
	END ElemName;

	PROCEDURE ShapeOk (old, new: OldField): BOOLEAN;
	(* Каждый массив, переносимый по элементам (записей или слов; и вложенный), сохранил число измерений: иначе индекс
	   элемента в новой форме не определён, а линейный номер тихо переставит элементы (ADR 0166). FALSE —
	   swapShapeField = имя поля. Только при замене, не на пути письма. *)
		VAR f, g: OldField;
	BEGIN
		IF mut2SwapShapeSkip IN mutations2 THEN RETURN TRUE END;
		f := new;
		WHILE f # NIL DO
			g := FindField(old, f.name);
			IF (g # NIL) & ~SameLayout(g, f) THEN
				IF ((g.len > 0) & (f.len > 0) OR g.words & f.words) & (g.nd # f.nd) THEN
					swapShapeField := f.name$; RETURN FALSE
				END;
				IF (g.sub # NIL) & (f.sub # NIL) & ~ShapeOk(g.sub, f.sub) THEN RETURN FALSE END
			END;
			f := f.next
		END;
		RETURN TRUE
	END ShapeOk;

	PROCEDURE MigrateFields (old, new: OldField; from, to, root: S.ADDRESS; t: Kernel.Type; IN path: ARRAY OF CHAR);
	(* Поля new записи по адресу to из полей old записи по адресу from: то же имя и раскладка — байты; обе вложенные
	   записи с разной раскладкой — по полям (ADR 0113); иначе — Migrate состояния root (тип t) с именем path.поле. *)
		VAR f, g: OldField; o: Old; full, el: Kernel.Name; i, j: INTEGER;
	BEGIN
		f := new;
		WHILE f # NIL DO
			g := FindField(old, f.name);
			IF g = NIL THEN (* новое поле — ноль *)
			ELSIF SameLayout(g, f) THEN
				IF f.size > 0 THEN S.MOVE(from + g.offs, to + f.offs, f.size) END
			ELSE
				JoinName(path, f.name, full);
				IF (g.sub # NIL) & (f.sub # NIL) & (g.len = 0) & (f.len = 0) THEN
					MigrateFields(g.sub, f.sub, from + g.offs, to + f.offs, root, t, full)
				ELSIF (g.len > 0) & (f.len > 0) THEN	(* массивы записей: по элементам, «поле[i].внутреннее» (ADR 0117, 0154) *)
					FOR i := 0 TO g.len - 1 DO
						IF ElemIndex(g, f, i, j) THEN
							ElemName(full, f, j, el);
							MigrateFields(g.sub, f.sub, from + g.offs + i * g.es, to + f.offs + j * f.es, root, t, el)
						END
					END
				ELSIF g.words & f.words THEN	(* массивы слов другой формы: общие элементы *)
					FOR i := 0 TO ElemCount(g) - 1 DO
						IF ElemIndex(g, f, i, j) THEN
							S.MOVE(from + g.offs + i * SIZE(S.ADDRESS), to + f.offs + j * SIZE(S.ADDRESS), SIZE(S.ADDRESS))
						END
					END
				ELSE ReadOld(g, from + g.offs, o); CallMigrate(S.THISRECORD(root, S.VAL(S.ADDRESS, t)), full, o)
				END
			END;
			f := f.next
		END
	END MigrateFields;

	PROCEDURE MigrateState (old, new: OldField; from, to: S.ADDRESS; t: Kernel.Type; oldSize: INTEGER);
	(* Состояние по адресу from (поля old) — в нули по адресу to (поля new, тип t): то же имя и раскладка — байты поля;
	   вложенная запись другой раскладки — по её полям; иначе то же имя — Migrate («внешнее.внутреннее» для вложенных);
	   поля, которых нет в new, отброшены. *)
	BEGIN
		Zero(to, t.size);
		IF mut2SwapByOffset IN mutations2 THEN S.MOVE(from, to, MIN(oldSize, t.size)); RETURN END;
		MigrateFields(old, new, from, to, to, t, "")
	END MigrateState;

	PROCEDURE MapOffs (old, new: OldField; o: INTEGER; OUT n: INTEGER): BOOLEAN;
	(* Смещение o в прежней записи (поля old) — в смещение n в новой (поля new): поле перенесено байтами, вложенная
	   запись или элемент массива записей по полям, слово общей части массива слов. FALSE — поле удалено, сменило тип,
	   элемента нет или o в выравнивании. *)
		VAR f, g: OldField; i, j: INTEGER;
	BEGIN
		g := old; WHILE (g # NIL) & ~((o >= g.offs) & (o < g.offs + g.size)) DO g := g.next END;
		IF g = NIL THEN RETURN FALSE END;
		f := FindField(new, g.name);
		IF f = NIL THEN RETURN FALSE END;
		IF SameLayout(g, f) THEN n := f.offs + o - g.offs; RETURN TRUE END;
		IF (g.len = 0) & (f.len = 0) & (g.sub # NIL) & (f.sub # NIL) & MapOffs(g.sub, f.sub, o - g.offs, n) THEN
			INC(n, f.offs); RETURN TRUE
		END;
		IF (g.len > 0) & (f.len > 0) & (g.sub # NIL) & (f.sub # NIL) THEN	(* элемент i массива записей (ADR 0117) *)
			i := (o - g.offs) DIV g.es;
			IF ElemIndex(g, f, i, j) & MapOffs(g.sub, f.sub, (o - g.offs) MOD g.es, n) THEN INC(n, f.offs + j * f.es); RETURN TRUE END
		END;
		IF g.words & f.words & ElemIndex(g, f, (o - g.offs) DIV SIZE(S.ADDRESS), j) THEN
			n := f.offs + j * SIZE(S.ADDRESS) + (o - g.offs) MOD SIZE(S.ADDRESS); RETURN TRUE
		END;
		RETURN FALSE
	END MapOffs;

	PROCEDURE RelinkType (IN x: SwapCtx; v: S.ADDRESS; OUT w: S.ADDRESS): BOOLEAN;
	(* v в блоке описателей прежнего модуля: описатель именованного типа (каталог объектов модуля держит и
	   неэкспортированные) — w = тип с тем же именем нового модуля той же формы и раскладки. FALSE — не описатель типа,
	   тип безымянный (запись каталога по отпечатку), пары нет или раскладка другая. *)
		VAR i, s1, fp1, s2, fp2: INTEGER; obj: Kernel.Object; t1, t2: Kernel.Type; name: Kernel.Name; ok1, ok2: BOOLEAN;
	BEGIN
		IF x.oldM.export = NIL THEN RETURN FALSE END;
		i := 0;
		WHILE i < x.oldM.export.num DO
			obj := S.VAL(Kernel.Object, S.ADR(x.oldM.export.obj[i]));
			IF (obj.id MOD 16 = 2) & (S.VAL(S.ADDRESS, obj.struct) = v) THEN
				IF obj.id DIV 256 = 0 THEN RETURN FALSE END;	(* безымянная запись экспорта (тип без экспорта по отпечатку) *)
				t1 := obj.struct; Kernel.GetObjName(x.oldM, obj, name);
				t2 := Kernel.ThisType(x.newM, name);
				IF (t2 = NIL) OR (t2.id MOD 4 # t1.id MOD 4) THEN RETURN FALSE END;
				ok1 := TRUE; ok2 := TRUE; CalcStruct(t1, 8, s1, fp1, ok1); CalcStruct(t2, 8, s2, fp2, ok2);
				IF ~ok1 OR ~ok2 OR (s1 # s2) OR (fp1 # fp2) THEN RETURN FALSE END;
				w := S.VAL(S.ADDRESS, t2); RETURN TRUE
			END;
			INC(i)
		END;
		RETURN FALSE
	END RelinkType;

	PROCEDURE InOldModule (IN x: SwapCtx; v: S.ADDRESS): BOOLEAN;
	(* v — в коде, переменных или метаданных прежнего модуля. *)
		VAR m: Kernel.Module;
	BEGIN
		m := x.oldM;
		RETURN (v >= m.code) & (v < m.code + m.csize) OR (v >= m.data) & (v < m.data + m.dsize)
			OR (v >= m.refs) & (v < m.refs + m.rsize)
	END InOldModule;

	PROCEDURE Relink (VAR x: SwapCtx; to: S.ADDRESS; size: INTEGER; write: BOOLEAN): BOOLEAN;
	(* Каждое слово нового состояния по адресу to (size байт), которое указывает в прежние куски состояний заменяемых
	   видов или в прежний модуль, пересвязано: адрес в прежнем состоянии ячейки j вида r — в новое состояние j того же
	   вида по его карте полей (MapOffs; ADR 0117 — и в состояние другого вида того же модуля), описатель типа — в тип
	   нового модуля по имени (RelinkType). Сторож: слово, которое пересвязать нельзя, — FALSE, swapRefOffs и swapRefKind
	   заданы (ADR 0113). write = FALSE — только проверка, слова не меняются (держатели SwapKindsWith, ADR 0154).
	   Без выделений. *)
		VAR p, c, o, n, kind, r: INTEGER; v, w: S.ADDRESS; done: BOOLEAN; kr: Kind;
	BEGIN
		p := 0;
		WHILE p + SIZE(S.ADDRESS) <= size DO
			S.GET(to + p, v); kind := 0; done := FALSE;
			r := 0; c := -1;
			IF mut2SwapRelinkOwnKind IN mutations2 THEN r := x.cur END;
			WHILE (r < x.nk) & (c < 0) DO
				kr := x.all[r].k; c := 0;
				WHILE (c < kr.nch) & ~((v >= kr.sts[c]) & (v < kr.sts[c] + chunkCells * kr.sstride)) DO INC(c) END;
				IF c = kr.nch THEN c := -1; INC(r); IF mut2SwapRelinkOwnKind IN mutations2 THEN r := x.nk END END
			END;
			IF c >= 0 THEN
				kind := refOldState;
				IF ~(mut2SwapNoRelink IN mutations2) & ((v - kr.sts[c]) MOD kr.sstride < x.all[r].oldT.size) THEN
					o := Lo((v - kr.sts[c]) MOD kr.sstride);
					IF MapOffs(x.all[r].old, x.all[r].new, o, n) THEN
						IF write THEN S.PUT(to + p, x.all[r].nsts[c] + (v - kr.sts[c]) DIV kr.sstride * x.all[r].stride + n) END;
						done := TRUE
					END
				END
			ELSIF (x.dSize > 0) & (v >= x.dAdr) & (v < x.dAdr + x.dSize) THEN
				kind := refOldType;
				IF ~(mut2SwapNoRelink IN mutations2) & RelinkType(x, v, w) THEN IF write THEN S.PUT(to + p, w) END; done := TRUE END
			ELSIF InOldModule(x, v) THEN kind := refOldCode
			END;
			IF (kind # 0) & ~done & ~(mut2SwapNoRefGuard IN mutations2) THEN
				swapRefOffs := p; swapRefKind := kind; RETURN FALSE
			END;
			INC(p, SIZE(S.ADDRESS))
		END;
		RETURN TRUE
	END Relink;

	PROCEDURE OtherKindUses (mod: Kernel.Module; skip: Kind): BOOLEAN;
		VAR i: INTEGER; k: Kind;
	BEGIN
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF (k # skip) & (k # NIL) & (k.live > 0) & (k.typ.mod = mod) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END OtherKindUses;

	PROCEDURE DescRefs (mod: Kernel.Module): BOOLEAN;
	(* На описатель типа из mod ссылается вид или словарь типов писем (адрес описателя — ключ словаря). *)
		VAR i: INTEGER;
	BEGIN
		FOR i := 1 TO nKinds - 1 DO IF (kinds[i] # NIL) & (kinds[i].typ.mod = mod) THEN RETURN TRUE END END;
		FOR i := 1 TO nTypes - 1 DO IF (types[i] # NIL) & (types[i].typ.mod = mod) THEN RETURN TRUE END END;
		RETURN FALSE
	END DescRefs;

	PROCEDURE ModuleInUse (mod: Kernel.Module; desc: BOOLEAN): BOOLEAN;
	(* Сторож Kernel: desc = FALSE — тип состояния живой ячейки какого-либо вида из модуля mod (выгрузка запрещена);
	   desc = TRUE — описатели типов mod ещё в таблицах ActorV (надгробие модуля держится). *)
	BEGIN
		IF desc THEN RETURN DescRefs(mod) END;
		RETURN ~(mut2NoUnloadGuard IN mutations2) & OtherKindUses(mod, NIL)
	END ModuleInUse;

	PROCEDURE ReleaseClaims (k: Kind; gens: Ints; n: INTEGER);
		VAR i: INTEGER; r: Ref; x: BOOLEAN;
	BEGIN
		FOR i := 0 TO n - 1 DO
			IF gens[i] # 0 THEN r.node := 0; r.kind := k.id; r.i := i; r.gen := gens[i]; x := Unclaim(r, FALSE); gens[i] := 0 END
		END
	END ReleaseClaims;

	PROCEDURE Quieten (k: Kind; deadline: LONGINT; VAR gens: Ints; OUT n: INTEGER): BOOLEAN;
	(* Тихая точка вида k: каждая занятая ячейка занята Claim (её обработчик не идёт и не начнётся), выдача ячеек под замком
	   fl (Spawn вида ждёт). Письма копятся в ящиках. Пост: TRUE — так, gens[i] # 0 — поколение занятой ячейки i < n;
	   FALSE — срок deadline (Services.Ticks) вышел, всё отпущено. *)
		VAR i, x, g: INTEGER; all: BOOLEAN; r: Ref; ng: Ints;
	BEGIN
		n := 0;
		IF ~par OR (mut2SwapNoQuiet IN mutations2) THEN LockAt(S.ADR(k.fl)); RETURN TRUE END;
		LOOP
			IF k.hi > n THEN
				NEW(ng, k.hi); FOR i := 0 TO n - 1 DO ng[i] := gens[i] END; gens := ng; n := k.hi
			END;
			all := TRUE;
			FOR i := 0 TO n - 1 DO
				g := CellOf(k, i).gen;
				IF (gens[i] = 0) & ODD(g) THEN
					r.node := 0; r.kind := k.id; r.i := i; r.gen := g; x := Claim(r);
					IF x = 0 THEN gens[i] := g
					ELSIF (x = 1) OR ODD(CellOf(k, i).gen) THEN all := FALSE	(* занят или останавливается *)
					END
				END
			END;
			IF all THEN
				LockAt(S.ADR(k.fl));
				IF k.hi = n THEN
					i := 0; WHILE (i < n) & ((gens[i] # 0) OR ~ODD(CellOf(k, i).gen)) DO INC(i) END;
					IF i = n THEN RETURN TRUE END
				END;
				UnlockAt(S.ADR(k.fl))
			END;
			IF Services.Ticks() >= deadline THEN ReleaseClaims(k, gens, n); RETURN FALSE END;
			Yield
		END
	END Quieten;

	PROCEDURE ThisStateBase (): Kernel.Type;
	(* Описатель State: база уровня 0 типа состояния любого вида (State абстрактна, образца нет). *)
	BEGIN
		RETURN S.VAL(Kernel.Type, S.TYP(State))
	END ThisStateBase;

	PROCEDURE SameNameTemp (IN on, newMod: ARRAY OF CHAR): BOOLEAN;
	(* newMod — временное имя второй версии модуля on (StdLoader.ThisModAs): on + "~" + что угодно. *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (on[i] # 0X) & (newMod[i] = on[i]) DO INC(i) END;
		RETURN (on[i] = 0X) & (newMod[i] = "~")
	END SameNameTemp;

	PROCEDURE PutModName (m: Kernel.Module; IN n: Kernel.Utf8Name);
	(* Имя записи модуля в modList с конца к началу: Kernel.ThisLoadedMod без замка видит прежнее имя до последней
	   записи байта (первый различающийся байт пишется последним), а не смесь. *)
		VAR i: INTEGER; a: S.ADDRESS;
	BEGIN
		a := S.ADR(m.name); i := 0; WHILE n[i] # 0X DO INC(i) END;
		WHILE i >= 0 DO S.PUT(a + i, n[i]); DEC(i) END
	END PutModName;

	PROCEDURE TakeName (newM, oldM: Kernel.Module);
	(* Замена тем же именем (ADR 0115): новый модуль берёт имя прежнего, прежний — временное имя нового. Новый в modList
	   раньше прежнего (зарегистрирован позже), поэтому ThisLoadedMod(имя) сразу находит его. *)
		VAR on, tn: Kernel.Utf8Name;
	BEGIN
		on := oldM.name; tn := newM.name;
		PutModName(newM, on); PutModName(oldM, tn)
	END TakeName;

	PROCEDURE DropTemp (IN newMod: ARRAY OF CHAR);
	(* Откат замены тем же именем: новая версия под временным именем выгружается, если её никто не держит. *)
		VAR m: Kernel.Module;
	BEGIN
		m := Kernel.ThisLoadedMod(newMod);
		IF (m # NIL) & (m.refcnt = 0) THEN Kernel.UnloadMod(m) END
	END DropTemp;

	PROCEDURE ^ SwapIn (IN ks: ARRAY OF Kind; nk: INTEGER; IN hs: ARRAY OF Kind; nh: INTEGER; IN newMod: ARRAY OF CHAR;
		same: BOOLEAN; timeoutMs: INTEGER; OUT res: INTEGER): BOOLEAN;

	PROCEDURE SwapKindsWith* (IN ks: ARRAY OF Kind; nk: INTEGER; IN hs: ARRAY OF Kind; nh: INTEGER; IN newMod: ARRAY OF CHAR;
		timeoutMs: INTEGER; OUT res: INTEGER): BOOLEAN;
	(** SwapKinds с держателями (ADR 0154): hs[0 .. nh-1] — виды других модулей, чьи состояния могут держать адреса в
		состояния ks (ссылка между видами разных модулей). Держатели тихие вместе с ks (тот же срок), их код не меняется;
		каждое слово их состояний, которое указывает в прежнее состояние ks, переводится по карте полей, описатель типа
		прежнего модуля — в тип нового. Слово, которое перевести нельзя (удалённое поле, код прежнего модуля), — отказ
		swapDesc до любых изменений. Пред: как SwapKinds; hs[i] # NIL, не из ks и не из модуля ks — 20.
		Пост: как SwapKinds; hasPointers — и у держателя с указателями. *)
		VAR on: Kernel.Name; same, done: BOOLEAN; n: INTEGER;
	BEGIN
		ASSERT((nk > 0) & (nk <= LEN(ks)) & (ks[0] # NIL) & (nh >= 0) & (nh <= LEN(hs)), 20);
		n := nk; IF mut2SwapKindsFirst IN mutations2 THEN n := 1 END;
		Kernel.GetModName(ks[0].typ.mod, on);
		same := SameNameTemp(on, newMod);
		done := SwapIn(ks, n, hs, nh, newMod, same, timeoutMs, res);
		IF ~done & same & ~(mut2SwapSameNoRollback IN mutations2) THEN DropTemp(newMod) END;
		RETURN done
	END SwapKindsWith;

	PROCEDURE SwapKinds* (IN ks: ARRAY OF Kind; nk: INTEGER; IN newMod: ARRAY OF CHAR; timeoutMs: INTEGER;
		OUT res: INTEGER): BOOLEAN;
	(** Горячая замена кода нескольких видов одного модуля поведения разом (ADR 0117): ks[0 .. nk-1] — виды с типами
		состояния из одного модуля (несколько приложений WebElm в модуле). Все виды тихие одновременно, состояния
		переносятся как в Swap, затем один раз передаётся имя (замена тем же именем, ADR 0115) и выгружается прежний
		модуль. Отказ любого вида — ничего не изменилось ни у одного; одноимённая новая версия выгружается.
		Пред: nk > 0, ks[i] # NIL, виды различны — 20; не из Receive и не с рабочей нити — 22. Срок тихой точки
		timeoutMs — общий на все виды (ADR 0142). Пост: как Swap; swapModule — и виды из разных модулей. *)
		VAR on: Kernel.Name; same, done: BOOLEAN; n: INTEGER; hs: ARRAY 1 OF Kind;
	BEGIN
		ASSERT((nk > 0) & (nk <= LEN(ks)) & (ks[0] # NIL), 20);
		n := nk; IF mut2SwapKindsFirst IN mutations2 THEN n := 1 END;
		Kernel.GetModName(ks[0].typ.mod, on);
		same := SameNameTemp(on, newMod);
		done := SwapIn(ks, n, hs, 0, newMod, same, timeoutMs, res);
		IF ~done & same & ~(mut2SwapSameNoRollback IN mutations2) THEN DropTemp(newMod) END;
		RETURN done
	END SwapKinds;

	PROCEDURE Swap* (k: Kind; IN newMod: ARRAY OF CHAR; timeoutMs: INTEGER; OUT res: INTEGER): BOOLEAN;
	(** Горячая замена кода вида k (ADR 0110): тип состояния с тем же именем из модуля newMod. Подробно — SwapIn.
		Замена модулем с тем же именем (ADR 0115): новая версия модуля M загружена StdLoader.ThisModAs под временным
		именем newMod = M + "~" + суффикс, пока прежний M жив. Успех — новый модуль получает имя M (импортёры,
		загружаемые после, видят его), прежний — временное имя и выгружается (надгробие); отказ — новый модуль под
		временным именем выгружается (если его никто не импортирует), прежний M работает как был. Несколько видов
		одного модуля — SwapKinds. *)
		VAR ks, hs: ARRAY 1 OF Kind; on: Kernel.Name; same, done: BOOLEAN;
	BEGIN
		ASSERT(k # NIL, 20);
		ks[0] := k;
		Kernel.GetModName(k.typ.mod, on);
		same := SameNameTemp(on, newMod);
		done := SwapIn(ks, 1, hs, 0, newMod, same, timeoutMs, res);
		IF ~done & same & ~(mut2SwapSameNoRollback IN mutations2) THEN DropTemp(newMod) END;
		RETURN done
	END Swap;

	PROCEDURE InKinds (k: Kind; IN ks: ARRAY OF Kind; nk: INTEGER): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nk) & (ks[i] # k) DO INC(i) END;
		RETURN i < nk
	END InKinds;

	PROCEDURE OtherKindsUse (mod: Kernel.Module; IN ks: ARRAY OF Kind; nk: INTEGER): BOOLEAN;
	(* живая ячейка вида не из ks с типом состояния из mod *)
		VAR i: INTEGER; k: Kind;
	BEGIN
		FOR i := 1 TO nKinds - 1 DO
			k := kinds[i];
			IF (k # NIL) & (k.live > 0) & (k.typ.mod = mod) & ~InKinds(k, ks, nk) THEN RETURN TRUE END
		END;
		RETURN FALSE
	END OtherKindsUse;

	PROCEDURE SwapAbort (p: SwapPreps; upto: INTEGER);
	(* Отказ SwapKinds: у видов 0 .. upto-1 новые куски отданы, выдача ячеек открыта, ячейки отпущены. *)
		VAR i, j: INTEGER;
	BEGIN
		FOR i := 0 TO upto - 1 DO
			FOR j := 0 TO p[i].nmap - 1 DO Unmap(p[i].nsts[j], Pages(chunkCells, p[i].stride)) END;
			p[i].nmap := 0;
			IF p[i].quiet THEN UnlockAt(S.ADR(p[i].k.fl)); ReleaseClaims(p[i].k, p[i].gens, p[i].n); p[i].quiet := FALSE END
		END
	END SwapAbort;

	PROCEDURE SwapIn (IN ks: ARRAY OF Kind; nk: INTEGER; IN hs: ARRAY OF Kind; nh: INTEGER; IN newMod: ARRAY OF CHAR;
		same: BOOLEAN; timeoutMs: INTEGER; OUT res: INTEGER): BOOLEAN;
	(** Горячая замена кода видов ks[0 .. nk-1] одного модуля (ADR 0110, 0117): тип состояния с тем же именем из модуля
		newMod, состояния живых ячеек перенесены по именам полей (новое — ноль, удалённое отброшено, сменившее тип —
		State.Migrate; вложенные записи и массивы записей — по полям, массивы слов — по словам), письма в ящиках, таймеры,
		наблюдатели, имена и адреса (Ref) не меняются; прежний модуль выгружается. Тихая точка: в режиме нитей каждая
		ячейка каждого вида занимается (Claim) — ждём конца текущих обработчиков не дольше timeoutMs на все виды вместе
		(ADR 0142); рождение
		ячеек видов ждёт. Модуль поведения (State, Receive) никто не импортирует; письма — в отдельном модуле договора.
		Пред: виды заданы и различны — 20; вызов не из Receive и не с рабочей нити — 22.
		Ссылки внутри состояния (ADR 0113; цепочки ActorRx, ActorSeq): адрес в прежнем месте состояния любой ячейки вида
		переносится в новое место по карте полей, описатель типа прежнего модуля — в тип с тем же именем и раскладкой
		нового модуля. Слово, которое указывает в прежний модуль или прежнее состояние и не пересвязалось (пары типа нет,
		процедурная переменная на код прежнего модуля, удалённое поле), — отказ swapDesc. Держатели hs[0 .. nh-1]
		(SwapKindsWith, ADR 0154): виды других модулей тихие вместе с ks, слова их состояний пересвязываются на месте
		после проверки всех.
		Пост: TRUE — замена сделана, res = ok или swapOldKept; FALSE — ничего не изменилось, res: swapBusy, swapModule
		(в т. ч. newMod — имя прежнего модуля, виды из разных модулей), swapInUse, hasPointers (указатели в прежнем или
		новом типе), swapShape (массив сменил число измерений — swapShapeField), noMemory, swapDesc (swapRefOffs,
		swapRefKind). *)
		VAR oldM: Kernel.Module; on, tn: Kernel.Name; p: SwapPreps; k: Kind;
			q, n, i, j, nch: INTEGER; c: Cell; x: SwapCtx; a: S.ADDRESS; deadline: LONGINT;
	BEGIN
		ASSERT(~running & (WorkerIndex() < 0), 22);
		FOR q := 0 TO nk - 1 DO
			ASSERT(ks[q] # NIL, 20);
			FOR j := 0 TO q - 1 DO ASSERT(ks[j] # ks[q], 20) END
		END;
		oldM := ks[0].typ.mod;
		FOR q := 0 TO nh - 1 DO
			ASSERT((hs[q] # NIL) & ~InKinds(hs[q], ks, nk) & (hs[q].typ.mod # oldM), 20);
			FOR j := 0 TO q - 1 DO ASSERT(hs[j] # hs[q], 20) END;
			IF hs[q].heap THEN res := hasPointers; RETURN FALSE END
		END;
		Kernel.GetModName(oldM, on);
		IF on = newMod THEN res := swapModule; RETURN FALSE END;
		FOR q := 0 TO nk - 1 DO
			IF ks[q].heap THEN res := hasPointers; RETURN FALSE END;
			IF ks[q].typ.mod # oldM THEN res := swapModule; RETURN FALSE END
		END;
		IF (oldM.refcnt > 0) OR OtherKindsUse(oldM, ks, nk) THEN res := swapInUse; RETURN FALSE END;
		NEW(p, nk + nh);
		FOR q := 0 TO nh - 1 DO p[nk + q].k := hs[q] END;
		FOR q := 0 TO nk - 1 DO
			k := ks[q]; p[q].k := k; p[q].oldT := k.typ;
			Kernel.GetTypeName(k.typ, tn);
			p[q].newT := StateType(newMod, tn, k.typ.base[0]);
			IF p[q].newT = NIL THEN res := swapModule; RETURN FALSE END;
			IF (p[q].newT.ptroffs[0] >= 0) OR (p[q].newT.ptroffs[1] >= 0) THEN res := hasPointers; RETURN FALSE END;
			p[q].old := Schema(p[q].oldT); p[q].new := Schema(p[q].newT);
			IF ~ShapeOk(p[q].old, p[q].new) THEN res := swapShape; RETURN FALSE END;
			p[q].stride := (p[q].newT.size + 7) DIV 8 * 8; IF p[q].stride = 0 THEN p[q].stride := 8 END
		END;
		deadline := Services.Ticks() + timeoutMs;
		FOR q := 0 TO nk - 1 DO
			k := p[q].k;
			IF mut2SwapDeadlinePerKind IN mutations2 THEN deadline := Services.Ticks() + timeoutMs END;
			IF ~Quieten(k, deadline, p[q].gens, p[q].n) THEN SwapAbort(p, q); res := swapBusy; RETURN FALSE END;
			p[q].quiet := TRUE;
			NEW(p[q].nsts, LEN(k.sts)); p[q].nmap := 0;
			WHILE p[q].nmap < k.nch DO
				p[q].nsts[p[q].nmap] := Map(Pages(chunkCells, p[q].stride));
				IF p[q].nsts[p[q].nmap] = 0 THEN SwapAbort(p, q + 1); res := noMemory; RETURN FALSE END;
				INC(p[q].nmap)
			END
		END;
		FOR q := nk TO nk + nh - 1 DO	(* держатели: тихая точка, новых кусков нет *)
			IF ~Quieten(p[q].k, deadline, p[q].gens, p[q].n) THEN SwapAbort(p, q); res := swapBusy; RETURN FALSE END;
			p[q].quiet := TRUE
		END;
		swapRefOffs := -1; swapRefKind := 0;
		x.all := p; x.nk := nk; x.oldM := oldM; x.newM := p[0].newT.mod; Kernel.DescRange(oldM, x.dAdr, x.dSize);
		FOR q := 0 TO nk - 1 DO
			k := p[q].k; x.cur := q;
			FOR i := 0 TO k.hi - 1 DO
				c := CellOf(k, i);
				IF ODD(c.gen) THEN
					a := p[q].nsts[i DIV chunkCells] + (i MOD chunkCells) * p[q].stride;
					MigrateState(p[q].old, p[q].new, StateAdr(k, i), a, p[q].newT, p[q].oldT.size);
					IF ~Relink(x, a, p[q].newT.size, TRUE) THEN SwapAbort(p, nk + nh); res := swapDesc; RETURN FALSE END
				END
			END
		END;
		x.cur := 0;
		FOR q := nk TO nk + nh - 1 DO	(* держатели: сначала проверка всех, затем пересвязка на месте (ADR 0154) *)
			k := p[q].k;
			FOR i := 0 TO k.hi - 1 DO
				IF ODD(CellOf(k, i).gen) & ~Relink(x, StateAdr(k, i), k.size, FALSE) THEN
					SwapAbort(p, nk + nh); res := swapDesc; RETURN FALSE
				END
			END
		END;
		IF ~(mut2SwapHoldersSkip IN mutations2) THEN
			FOR q := nk TO nk + nh - 1 DO
				k := p[q].k;
				FOR i := 0 TO k.hi - 1 DO IF ODD(CellOf(k, i).gen) & Relink(x, StateAdr(k, i), k.size, TRUE) THEN END END
			END
		END;
		FOR q := 0 TO nk - 1 DO
			k := p[q].k; nch := k.nch; n := k.sstride;
			FOR i := 0 TO nch - 1 DO Unmap(k.sts[i], Pages(chunkCells, n)) END;
			k.typ := p[q].newT; k.size := p[q].newT.size; k.sstride := p[q].stride;
			FOR i := 0 TO nch - 1 DO k.sts[i] := p[q].nsts[i] END;
			p[q].nmap := 0
		END;
		SwapAbort(p, nk + nh);	(* куски уже отданы (nmap = 0): только выдача ячеек и Unclaim *)
		IF same & ~(mut2SwapSameNoRename IN mutations2) THEN TakeName(p[0].newT.mod, oldM) END;
		Kernel.UnloadMod(oldM);
		IF oldM.refcnt >= 0 THEN res := swapOldKept ELSE res := ok END;
		RETURN TRUE
	END SwapIn;

	PROCEDURE NameHash (IN s: ARRAY OF CHAR): INTEGER;
		VAR h, i: INTEGER;
	BEGIN
		h := 0; i := 0;
		WHILE (i < LEN(s)) & (s[i] # 0X) DO h := (h * 31 + ORD(s[i])) MOD 65536; INC(i) END;
		RETURN h MOD LEN(names)
	END NameHash;

	PROCEDURE RegisterX (IN name: ARRAY OF CHAR; IN r: Ref): BOOLEAN;
		VAR h: INTEGER; p: Name;
	BEGIN
		h := NameHash(name); p := names[h];
		WHILE (p # NIL) & (p.s^ # name) DO p := p.next END;
		IF p = NIL THEN
			NEW(p); NEW(p.s, LEN(name$) + 1); p.s^ := name$; p.next := names[h]; names[h] := p
		ELSIF Alive(p.r) THEN RETURN FALSE
		END;
		p.r := r;
		RETURN TRUE
	END RegisterX;

	PROCEDURE Register* (IN name: ARRAY OF CHAR; IN r: Ref): BOOLEAN;
	(** Имя в местном каталоге. Пост: TRUE — имя свободно (или его актор
		кончился) и теперь называет r. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := RegisterX(name, r); SlowUnlock;
		RETURN res0
	END Register;

	PROCEDURE LookupX (IN name: ARRAY OF CHAR; OUT r: Ref): BOOLEAN;
		VAR p: Name;
	BEGIN
		p := names[NameHash(name)];
		WHILE (p # NIL) & (p.s^ # name) DO p := p.next END;
		IF (p # NIL) & Alive(p.r) THEN r := p.r; RETURN TRUE END;
		Clear(r);
		RETURN FALSE
	END LookupX;

	PROCEDURE Lookup* (IN name: ARRAY OF CHAR; OUT r: Ref): BOOLEAN;
	(** Пост: TRUE — имя называет живой актор r. *)
		VAR res0: BOOLEAN;
	BEGIN
		SlowLock; res0 := LookupX(name, r); SlowUnlock;
		RETURN res0
	END Lookup;

	PROCEDURE UnregisterX (IN name: ARRAY OF CHAR);
		VAR h: INTEGER; p, q: Name;
	BEGIN
		h := NameHash(name); p := names[h]; q := NIL;
		WHILE (p # NIL) & (p.s^ # name) DO q := p; p := p.next END;
		IF p # NIL THEN IF q = NIL THEN names[h] := p.next ELSE q.next := p.next END END
	END UnregisterX;

	PROCEDURE Unregister* (IN name: ARRAY OF CHAR);
	BEGIN
		SlowLock; UnregisterX(name); SlowUnlock
	END Unregister;

	(* --- наблюдение для отладчика (ActorVDebug, ADR 0083) --------------------------------------------------- *)

	PROCEDURE SetDebugHook* (h: DebugHook);
	(** Ставит крючок наблюдения (NIL — снимает). Крючок зовётся при каждом Tell, разборе письма, мёртвом письме и
		трапе в Receive, из любой нити исполнителя; он не выделяет память и не зовёт Tell/Spawn. Выключен — на
		горячем пути одна проверка указателя. *)
	BEGIN
		dbg := h
	END SetDebugHook;

	PROCEDURE SetPlaceHook* (h: PlaceHook);
	(** Ставит крючок места трапа рабочей нити (NIL — снимает): отладчик копирует стек трапа до отката нити. *)
	BEGIN
		placeHook := h
	END SetPlaceHook;

	PROCEDURE KindCount* (): INTEGER;
	(** Пост: видов зарегистрировано; номера видов — 1 .. KindCount(). *)
	BEGIN
		RETURN nKinds - 1
	END KindCount;

	PROCEDURE KindAt* (no: INTEGER): Kind;
	(** Пост: вид с номером no (Ref.kind) или NIL. *)
	BEGIN
		RETURN Find(no)
	END KindAt;

	PROCEDURE KindName* (k: Kind; OUT name: ARRAY OF CHAR);
	(** Имя типа состояния вида: «Модуль.Тип». Пред: k # NIL — 20. *)
		VAR mn, tn: Kernel.Name; i, j: INTEGER;
	BEGIN
		ASSERT(k # NIL, 20);
		Kernel.GetModName(k.typ.mod, mn); Kernel.GetTypeName(k.typ, tn);
		j := 0; i := 0;
		WHILE (mn[i] # 0X) & (j < LEN(name) - 1) DO name[j] := mn[i]; INC(i); INC(j) END;
		IF j < LEN(name) - 1 THEN name[j] := "."; INC(j) END;
		i := 0; WHILE (tn[i] # 0X) & (j < LEN(name) - 1) DO name[j] := tn[i]; INC(i); INC(j) END;
		name[j] := 0X
	END KindName;

	PROCEDURE Peek* (k: Kind; i: INTEGER; VAR inf: Info): BOOLEAN;
	(** Снимок ячейки i вида k. Пост: TRUE — ячейка занята (жив или останавливается), inf заполнен. Без замков. *)
		VAR c: Cell; e: Ext; j: INTEGER; fl: SET;
	BEGIN
		IF (k = NIL) OR (i < 0) OR (i >= k.hi) THEN RETURN FALSE END;
		c := CellOf(k, i);
		IF ~ODD(c.gen) THEN RETURN FALSE END;
		inf.ref.node := 0; inf.ref.kind := k.id; inf.ref.i := i; inf.ref.gen := c.gen;
		fl := BITS(c.flags); inf.flags := {};
		IF fReady IN fl THEN INCL(inf.flags, iReady) END;
		IF fRunning IN fl THEN INCL(inf.flags, iRunning) END;
		IF fStopping IN fl THEN INCL(inf.flags, iStopping) END;
		IF fWaitKids IN fl THEN INCL(inf.flags, iWaitKids) END;
		IF fBackoff IN fl THEN INCL(inf.flags, iBackoff) END;
		IF (c.inbox # 0) OR (c.sinbox # 0) THEN INCL(inf.flags, iPending) END;
		IF c.sched # 0 THEN INCL(inf.flags, iSched) END;
		inf.mailbox := c.count;
		IF c.mh # 0 THEN inf.head := c.mh ELSIF c.sh # 0 THEN inf.head := c.sh ELSE inf.head := -1 END;
		inf.failures := 0; Clear(inf.parent);
		IF c.ext # 0 THEN
			e := S.VAL(Ext, BlockAdr(c.ext));
			inf.failures := e.fails;
			IF e.pk # 0 THEN inf.parent.kind := e.pk; inf.parent.i := e.pi; inf.parent.gen := e.pg END
		END;
		inf.worker := -1;
		IF fRunning IN fl THEN
			IF par THEN
				FOR j := 0 TO nw - 1 DO
					IF (wrk[j].curKid = k.id) & (wrk[j].curI = i) THEN inf.worker := j END
				END
			ELSIF (curK = k) & (curI = i) THEN inf.worker := -2
			END
		END;
		RETURN TRUE
	END Peek;

	PROCEDURE MakeRef* (kind, i, gen: INTEGER; OUT r: Ref);
	(** Адрес по числам (трасса отладчика хранит их по отдельности). Ничего не проверяет: живость — Alive. *)
	BEGIN
		r.node := 0; r.kind := kind; r.i := i; r.gen := gen
	END MakeRef;

	PROCEDURE WorkerInfo* (idx: INTEGER; OUT cur: Ref; OUT queued: INTEGER; OUT sent, done: LONGINT): BOOLEAN;
	(** Рабочая нить idx: актор в разборе (пустой Ref — нить свободна), готовых в очереди нити, писем отправлено в ящики
		и разобрано за время работы (по модулю 2^30). Пост: FALSE — нет такой нити. Без замков. *)
	BEGIN
		Clear(cur); queued := 0; sent := 0; done := 0;
		IF ~par OR (idx < 0) OR (idx >= nw) THEN RETURN FALSE END;
		IF wrk[idx].curKid # 0 THEN cur := wrk[idx].curRef END;
		queued := wrk[idx].qCount; sent := wrk[idx].sent; done := wrk[idx].done;
		RETURN TRUE
	END WorkerInfo;

	PROCEDURE Init;
		VAR st: Started; sp: Stopping; tm: Terminated; to: Timeout; dl: DeadLetter; res: INTEGER;
	BEGIN
		NEW(kinds, 16); nKinds := 1;
		NEW(types, 16); nTypes := 1;
		NEW(hkeys, 64); NEW(hvals, 64);
		NEW(slabBase, 64); NEW(slabCls, 64); NEW(slabStamp, 64);
		tsFree := -1; tsLast := -1; tsNFree := 0; nextDl := -1;
		rootStrategy := restart; rootMax := 3;
		tStarted := Learn(Kernel.TypeOf(st), res); ASSERT(res = ok, 100);
		tStopping := Learn(Kernel.TypeOf(sp), res); ASSERT(res = ok, 100);
		tTerminated := Learn(Kernel.TypeOf(tm), res); ASSERT(res = ok, 100);
		tTimeout := Learn(Kernel.TypeOf(to), res); ASSERT(res = ok, 100);
		tDead := Learn(Kernel.TypeOf(dl), res); ASSERT(res = ok, 100);
		Kernel.AddUnloadGuard(ModuleInUse)
	END Init;

	(* --- часы таймеров под симуляцией (ADR 0130): в конце модуля, чтобы не сдвигать код горячего пути --- *)

	PROCEDURE Clock (): LONGINT;
	(* Часы таймеров, перезапуска с задержкой и окон перезапусков: реальные (Services.Ticks) или, пока
	   включён SetSimClock, модельные. Один признак и одна ветка — без потерь в обычном режиме (ADR 0130). *)
	BEGIN
		IF simOn THEN RETURN simNow END;
		RETURN Services.Ticks()
	END Clock;

	PROCEDURE Rebase (from, to: LONGINT);
	(* Сроки таймеров переносятся между часами: остаток до срока (не меньше 0) сохраняется. Порядок кучи не меняется. *)
		VAR i: INTEGER; r: LONGINT;
	BEGIN
		FOR i := 0 TO thCount - 1 DO
			r := TEAt(i).dl - from; IF r < 0 THEN r := 0 END;
			TEAt(i).dl := to + r
		END;
		PubDl
	END Rebase;

	PROCEDURE DeadNow (): INTEGER;
	(* Часы окна предела мёртвой почты (SetDeadLetters): модельные под SetSimClock, иначе реальные (ADR 0161). *)
	BEGIN
		IF simOn & ~(mut2DeadRealClock IN mutations2) THEN RETURN SHORT(simNow MOD ms30) END;
		RETURN SHORT(Services.Ticks() MOD ms30)
	END DeadNow;

	PROCEDURE DeadRebase;
	(* Смена часов: окно мёртвой почты начинается заново по новым часам. *)
	BEGIN
		dlN := 0; dlStart := DeadNow()
	END DeadRebase;

	PROCEDURE HungNow (): INTEGER;
	(* Часы сторожа нитей (WatchHung): модельные под SetSimClock, иначе реальные (ADR 0161). *)
	BEGIN
		IF simOn & ~(mut2HungRealClock IN mutations2) THEN RETURN SHORT(simNow MOD ms30) END;
		RETURN SHORT(Services.Ticks() MOD ms30)
	END HungNow;

	PROCEDURE SetSimClock* (t: LONGINT);
	(** Модельные часы таймеров ActorV (ADR 0130): After, Request, перезапуск после задержки и окно перезапусков идут по t
		условных мс, а не по Services.Ticks; время меняется только этим вызовом. Первый вызов включает режим: уже заведённые
		таймеры сохраняют остаток до срока. Таймеры, срок которых наступил, срабатывают при следующем Run или FireDueTimers.
		Под нитями скачок зовёт сторожа WatchHung: Receive, за который модельное время ушло дальше срока, помечается
		(ADR 0161). Пост: SimClockOn. *)
		VAR x: INTEGER;
	BEGIN
		SlowLock;
		IF ~simOn THEN Rebase(Services.Ticks(), t); simNow := t; simOn := TRUE; simWatch := recvLimit > 0; DeadRebase
		ELSE simNow := t END;
		SlowUnlock;
		IF par & (recvLimit > 0) THEN x := WatchHung() END	(* скачок часов — сторож нитей смотрит по ним (ADR 0161) *)
	END SetSimClock;

	PROCEDURE SimClockOff*;
	(** Часы таймеров снова реальные; оставшиеся таймеры сохраняют остаток до срока. Пост: ~SimClockOn. *)
	BEGIN
		SlowLock;
		IF simOn THEN simOn := FALSE; simWatch := FALSE; Rebase(simNow, Services.Ticks()); DeadRebase END;
		SlowUnlock
	END SimClockOff;

	PROCEDURE SimClockOn* (): BOOLEAN;
	BEGIN
		RETURN simOn
	END SimClockOn;

	PROCEDURE FireDueTimers*;
	(** Сработавшие по часам таймеры кладут письма в ящики (Run делает то же, когда готовых писем нет). Пред: не из Receive. *)
	BEGIN
		SlowLock; FireTimers; SlowUnlock
	END FireDueTimers;

BEGIN
	Init
CLOSE
	Kernel.RemoveUnloadGuard(ModuleInUse);
	Detach
END ActorV.
