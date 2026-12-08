MODULE Kernel;
(**
	project	= "BlackBox 2.0"
	organization	= "www.oberon.ch, blackbox.oberon.org"
	contributors	= "Oberon microsystems, A. Shiryaev, A. Dmitriev"
	version	= "System/Rsrc/About"
	copyright	= "System/Rsrc/About"
	license	= "The 2-Clause BSD License"
	changes	= ""
	issues	= ""

**)

	(*
		A. V. Shiryaev, 2012.11, 2013.10, 2016.11, 2018.06, 2019.06
		Linux Kernel
		Based on 1.7.1-a1 (build number 710) Windows Kernel
		Some parts taken from OpenBUGS linKernel

		Most Windows-specific code removed
		Some Windows-specific code commented and marked red
		Windows COM-specific code re-marked from green to gray
		Linux(/OpenBSD,/FreeBSD,/NetBSD)-specific code marked green

		TODO:
			handle stack overflow exceptions
			Quit from TrapHandler
		
		A. Dmitriev  2021.07
		Make Kernel a collection of hooks for platform-specific
		implementations. Based on Kernel for linux.
		
	*)

	IMPORT S := SYSTEM, COM;

	CONST
		strictStackSweep = TRUE;
		(* Правило запуска сборки (как GOGC): при нехватке свободного блока
		   NewBlock собирает, только если с прошлой сборки выделено не меньше
		   gcPercent процентов выжившего в ней, но не меньше gcMinGrowth байт;
		   иначе растит кучу. *)
		gcPercent = 100;
		gcMinGrowth = 4 * 1024 * 1024;

		nameLen* = 256;

		(* Трап «NEW или сборка не на главной нити ОС» (docs/adr/0047-main-thread-check.md). *)
		foreignThread* = 124;
		(* Трап «нить не остановилась на сигнал сборщика» (docs/adr/0065-multithread-heap.md). *)
		threadNotStopped* = 127;
		maxThreads = 64;	(* зарегистрированных нитей, включая главную *)
		stopTimeout = 10000;	(* мс ожидания остановки или возобновления нити *)
		spinsBeforeYield = 100;	(* оборотов ожидания замка до sched_yield *)
		frameSlack = 64;	(* байт выше кадра процедуры-входа нити: адрес возврата, аргументы *)
		tlabSize = 65536;	(* запас памяти нити: кусок кучи, из которого она выделяет без замка *)
		tlabMin = 4096;	(* самый малый запас: при дроблении кучи берётся что есть, а не растёт куча *)
		tlabMaxObj = 4096;	(* объект крупнее (размер блока) выделяется под замком, мимо запаса *)
		hintN = 128;	(* подсказки поиска записи нити по хешу TCB *)

		littleEndian* = TRUE;
		timeResolution* = 1000;	(* ticks per second *)

		processor* = 10;	(* i386 *)

		(* Этап 2 на i386 (по образцу Mod64): стек может занимать
		   до maxStackScan байт.
		   Запас под область регистров, которую сырой переключатель кладёт
		   ниже SP на момент SwitchSave. *)
		maxStackScan = 64 * 1024 * 1024;
		switchSaveSlack = 64;

		(* loader constants *)
		done* = 0;
		fileNotFound* = 1;
		syntaxError* = 2;
		objNotFound* = 3;
		illegalFPrint* = 4;
		cyclicImport* = 5;
		noMem* = 6;
		commNotFound* = 7;
		commSyntaxError* = 8;
		moduleNotFound* = 9;
		
		trapMessage* = 10;

		any = 1000000;

		CX = 1;
		SP = 4;	(* register number of stack pointer *)
		FP = 5;	(* register number of frame pointer *)
		ML = 3;	(* register which holds the module list at program start *)

		N = 128 DIV 16;	(* free lists *)

		(* kernel flags in module desc *)
		init = 16; dyn = 17; dll = 24; iptrs = 30; tombRef = 29;	(* tombRef: на описатели надгробия ссылается блок кучи (ADR 0110) *)
		maxDescs = 1024;	(* блоков описателей модулей в таблице надгробий *) 
		monoCluster = 25; (* memory model with only one huge heap cluster; used for .exe, not used for .dll *)

		(* meta interface consts *)
		mConst = 1; mTyp = 2; mVar = 3; mProc = 4; mField = 5;

		unloaded = -2; undefined = -1;	(** values for parameter pos of GetRefFrame *)
		logInc = 512;	(* log buffer initial size and increment step *)
		silentTrap = 128;	(* no message is shown to the user for this trap number, only a console dump *)
		keyboardInterrupt = 200;	(* trap number for Ctrl-C = SIGINT, used to interrupt endless loops *)

		

	CONST 
		other = 0; defLogger = 1; gc = 2; cleanup = 3; viewer = 4;	(* recovery module ids; elements of dirty *)
		heap = TRUE;	(* memory allocation kind, cf. HeapAlloc *)

	TYPE
		Name* = ARRAY nameLen OF CHAR;
		Utf8Name* = ARRAY nameLen OF SHORTCHAR;
		Command* = PROCEDURE;

		Module* = POINTER TO RECORD [untagged]
			next-: Module;
			opts-: SET;	(* 0..15: compiler opts, 16..31: kernel flags *)
			refcnt-: INTEGER;	(* <0: module invalidated *)
			compTime-, loadTime-: ARRAY 6 OF SHORTINT;
			ext-: INTEGER;	(* currently not used *)
			term-: Command;	(* terminator *)
			nofimps-, nofptrs-: INTEGER;
			csize-, dsize-, rsize-: INTEGER;
			code-, data-, refs-: INTEGER;
			procBase-, varBase-: INTEGER;	(* meta base addresses *)
			names-: POINTER TO ARRAY [untagged] OF SHORTCHAR;	(* names[0] = 0X *)
			ptrs-: POINTER TO ARRAY [untagged] OF INTEGER;
			imports-: POINTER TO ARRAY [untagged] OF Module;
			export-: Directory;	(* exported objects (name sorted) *)
			name-: Utf8Name
		END;

		Type* = POINTER TO RECORD [untagged]
			(* record: ptr to method n at offset - 4 * (n+1) *)
			size-: INTEGER;	(* record: size, array: #elem, dyn array: 0, proc: sigfp *)
			mod-: Module;
			id-: INTEGER;	(* name idx * 256 + lev * 16 + attr * 4 + form *)
			base-: ARRAY 16 OF Type;	(* signature if form = ProcTyp *)
			fields-: Directory;	(* new fields (declaration order) *)
			ptroffs-: ARRAY any OF INTEGER	(* array of any length *)
		END;

		Object* = POINTER TO ObjDesc;

		ObjDesc* = RECORD [untagged]
			fprint-: INTEGER;
			offs-: INTEGER;	(* pvfprint for record types *)
			id-: INTEGER;	(* name idx * 256 + vis * 16 + mode *)
			struct-: Type	(* id of basic type or pointer to typedesc/signature *)
		END;

		Directory* = POINTER TO RECORD [untagged]
			num-: INTEGER;	(* number of entries *)
			obj-: ARRAY any OF ObjDesc	(* array of any length *)
		END;
		
		Signature* = POINTER TO RECORD [untagged]
			retStruct-: Type;	(* id of basic type or pointer to typedesc or 0 *)
			num-: INTEGER;	(* number of parameters *)
			par-: ARRAY any OF RECORD [untagged]	(* parameters *)
				id-: INTEGER;	(* name idx * 256 + kind *)
				struct-: Type	(* id of basic type or pointer to typedesc *)
			END
		END;

		Handler* = PROCEDURE;

		Reducer* = POINTER TO ABSTRACT RECORD
			next: Reducer
		END;

		Identifier* = ABSTRACT RECORD
			typ*: INTEGER;
			obj-: ANYPTR
		END;

		(** Хук выгрузки (ADR 0163): UnloadMod зовёт его с модулем, CLOSE которого отработал, до освобождения памяти модуля:
			очереди (Services) снимают записи с кодом и объектами модуля. *)
		UnloadHook* = PROCEDURE (mod: Module);

		TrapCleaner* = POINTER TO ABSTRACT RECORD
			next: TrapCleaner
		END;

		TryHandler* = PROCEDURE (a, b, c: INTEGER);


		(* meta extension suport *)

		ItemExt* = POINTER TO ABSTRACT RECORD END;

		ItemAttr* = RECORD
			obj*, vis*, typ*, adr*: INTEGER;
			mod*: Module;
			desc*: Type;
			ptr*: S.PTR;
			ext*: ItemExt
		END;

		
		FrameDesc = RECORD 	(** Record for iterating over call stack, cf. GetRefFrame *)
			sentry: Sentry;	(* FrameDesc may be created in the stack, thus .sentinel = NIL is the only way to detect that FrameDesc hasn't been initialized (because a pointer field is the only one that the Language Report guarantees a preset value). *)
			lo: S.ADDRESS;	(* the lower boundary of the scanned stack *)
			m*: Name;	(** m and p identify the procedure that the frame belongs to *)
			p*: Name; 	
			depth*: INTEGER; 	(** depth of this frame: it's distance, in frames, from top of stack *)
			pos*: INTEGER;	(** position in source text of the call of m.p that created this frame, if available; -1 => pc outside of BB; -2: module unloaded *)
			pc-: S.ADDRESS;	(** address within the instruction that called m.p *)
			modpc-: S.ADDRESS;	(** = .pc WRT .m's code block *)
			fp-: S.ADDRESS;	(** m.p's frame pointer, i.e. address of the frame *)
			eos-: BOOLEAN	(** end of stack *)
		END;
		Sentry = POINTER TO ARRAY [untagged] OF CHAR;	(* used in implementation of GetRefFrame *)
	
		(** Сторож выгрузки (ADR 0110). desc = FALSE: TRUE — объекты типов модуля живы, UnloadMod отказывает;
			desc = TRUE (модуль выгружен): TRUE — на описатели его типов ещё ссылаются вне кучи, надгробие держится. *)
		UnloadGuard* = PROCEDURE (mod: Module; desc: BOOLEAN): BOOLEAN;

		LoaderHook* = POINTER TO ABSTRACT RECORD 
			res*: INTEGER;
			importing*, imported*, object*: ARRAY 256 OF CHAR
		END;

		Block = POINTER TO RECORD [untagged]
			tag: Type;
			last: INTEGER;		(* arrays: last element *)
			actual: INTEGER;	(* arrays: used during mark phase *)
			first: INTEGER		(* arrays: first element *)
		END;

		FreeBlock = POINTER TO FreeDesc;

		FreeDesc = RECORD [untagged]
			tag: Type;		(* f.tag = ADR(f.size) *)
			size: INTEGER;
			next: FreeBlock
		END;

		Cluster = POINTER TO RECORD [untagged]
			size: INTEGER;	(* total size *)
			next: Cluster;
			max: INTEGER	(* exe: reserved size, dll: original address *)
			(* start of first block *)
		END;

		FList = POINTER TO RECORD
			next: FList;
			blk: Block;
			iptr, aiptr: BOOLEAN
		END;

		CList = POINTER TO RECORD
			next: CList;
			do: Command;
			trapped: BOOLEAN
		END;

		(* Реестр стеков. Одна запись на любой стек: главный, задача,
		   сигнальный. *)
		Stack* = POINTER TO StackDesc;
		StackDesc* = RECORD
			next, prev: Stack;
			lo*, hi*: S.ADDRESS;	(* стек занимает [lo, hi); hi — верх *)
			sp: S.ADDRESS;			(* сохранённый SP, пока стек не текущий *)
			fp: S.ADDRESS;			(* FP вызывающего SwitchSave *)
			tryContext: S.ADDRESS;	(* платформенный контекст последнего Kernel.Try *)
			trapStack: TrapCleaner;
			tryCount: INTEGER;
			signal: BOOLEAN;		(* сигнальный стек *)
			main: BOOLEAN			(* главный стек процесса *)
		END;


		PtrType = RECORD v: S.PTR END;	(* used for array of pointer *)
		Char8Type = RECORD v: SHORTCHAR END;
		Char16Type = RECORD v: CHAR END;
		Int8Type = RECORD v: BYTE END;
		Int16Type = RECORD v: SHORTINT END;
		Int32Type = RECORD v: INTEGER END;
		Int64Type = RECORD v: LONGINT END;
		BoolType = RECORD v: BOOLEAN END;
		SetType = RECORD v: SET END;
		Real32Type = RECORD v: SHORTREAL END;
		Real64Type = RECORD v: REAL END;
		ProcType = RECORD v: PROCEDURE END;
		UPtrType = RECORD v: INTEGER END;
		IntPtrType = RECORD p: COM.IUnknown END;	(* used for array of interface pointer *)

		AnyRef = POINTER TO RECORD [untagged] p: ANYPTR END;
		AdrRef = POINTER TO RECORD [untagged] a: S.ADDRESS END;
		InstallProc = PROCEDURE (): BOOLEAN;
		SignalProc = PROCEDURE (tcb: S.ADDRESS): BOOLEAN;
		ThreadInfo = RECORD	(* нить ОС в реестре; только целые, куча не трогается *)
			tcb, base, sp: S.ADDRESS;	(* TCB (pthread_self; 0 — запись свободна), дно и вершина стека при остановке *)
			cur, end: S.ADDRESS;	(* запас памяти нити: [cur, end) ещё не выдано; cur = end — запаса нет *)
			cnt: LONGINT;	(* блоков выдано из запаса *)
			stopped: INTEGER;	(* 0 идёт, 1 остановлена, 2 возобновлена *)
			want: BOOLEAN;	(* сборщик послал ей сигнал *)
			busy: BOOLEAN;	(* нить внутри выдачи из запаса: блок выделен, тег ещё не записан *)
			pending: BOOLEAN	(* сигнал остановки пришёл в busy и отложен до конца выдачи *)
		END;

		StrPtr = POINTER TO ARRAY [untagged] OF SHORTCHAR;

		IntPtr = POINTER TO RECORD [untagged] p: COM.IUnknown END;

		Interface = POINTER TO RECORD	(* COMPILER DEPENDENT *)
			vtab: INTEGER;
			ref: INTEGER;	(* must correspond to Block.actual *)
			unk: COM.IUnknown
		END;

		Eoln* = ARRAY 3 OF CHAR;
		Platform* = ABSTRACT RECORD
			initialized: BOOLEAN;
			id: INTEGER;	(* platform ID constant, cf. Dialog *)
			eoln: Eoln;	(* end of line string: 0D0A00X or 0D0X or whatever, used in buffered logging *)
			physicalMemory: INTEGER;	(** size of physical (hardware) memory; only meaningful in monocluster mode *)
			interfaceTrapHandler*:
				PROCEDURE (excpRec, estFrame, context, dispCont: INTEGER): INTEGER;
			(* Most primitive console output *)
			String*: PROCEDURE (IN msg: ARRAY OF CHAR);
			Ln*: PROCEDURE;
			gradualCommit: BOOLEAN;
			(* TRUE => a cluster's virtual memory is committed gradually on demand rather than at once upon reserving address space (MEM_COMMIT and MEM_RESERVE are separate). If TRUE, .Commit should be implemented. *)
			Try*: PROCEDURE (h: TryHandler; a, b, c: INTEGER);	(* hook for implementation of PROCEDURE Try *)
	(*		AllocateMem*: PROCEDURE ((*adr: S.ADDRESS; *)VAR size: INTEGER; forHeap: BOOLEAN; OUT addr: S.ADDRESS);
			(** Allocate at least size bytes of memory (address space); forHeap => for heap use, otherwise module memory. If ~forHeap, then the platform may allocate a greater size, 'cause it will be used as a heap cluster. The base address addr and size of allocated bytes are returned; addr = 0, allocation failed, and size is unchanged *)
			(* ? rename to AllocAddressSpace? *)
			DeallocateMem*: PROCEDURE (adr: S.ADDRESS; size: INTEGER; release: BOOLEAN);
			Commit*: PROCEDURE (base, size, capacity: S.ADDRESS; VAR newSize: S.ADDRESS);
			(** Given that a cluster [base..base + capacity) has been reserved, and [base..base + size) bytes have been committed, change the committed bytes to [base..base + newSize), size <= newSize.
			This procedure is optional (should be NIL in Linux, where committing is not distinguished from reserving *)
			AllocateClusterMem*: PROCEDURE (VAR size: S.ADDRESS; OUT base, capacity: S.ADDRESS);
			(** Allocate at least size bytes of memory for a heap cluster; return base and actually allocated capacity. Post: base MOD 16 = 0, 60 *)
			(* Trap handling *)
			InActivationStack*: PROCEDURE (pc: S.ADDRESS): BOOLEAN;
			IsReadable*: PROCEDURE (from, to: S.ADDRESS): BOOLEAN;
			PrintHeaderInfo*: PROCEDURE;	(* EMPTY *)
			GetTrapInfo*: PROCEDURE (VAR pc, sp, fp: S.ADDRESS; VAR err, val: INTEGER; OUT recursive: BOOLEAN);
			(** Provides information about the trap to the Kernel. pc = 0 means no trap info available. This can be used to prevent Kernel.HandleTrap from being called arbitrarily. *)
			(* Various *)
			InitModule*: PROCEDURE (mod: Module);	(* EMPTY (optional); called from InitModule to allow mprotect in LinKernel *)
			GetLoadTime*: PROCEDURE (OUT loadTime: ARRAY OF SHORTINT);
			LoadDll*: PROCEDURE (IN name: ARRAY OF CHAR; VAR ok: BOOLEAN);
			ThisDllObj*: PROCEDURE (mode, fprint: INTEGER; IN dll, name: ARRAY OF CHAR): INTEGER;
			Start*: PROCEDURE (cmd: Command);	(* EMPTY; called from Start to allow setlongjump in LinKernel *)
			Terminate*: PROCEDURE (exitCode: INTEGER); (* immediately terminates BB platform process *)
			FatalError*: PROCEDURE (id: INTEGER; IN str: ARRAY OF CHAR);	(** report the error and terminate - never returns *)
			Time*: PROCEDURE (): LONGINT;
			SetupModListAccess*:  PROCEDURE;
	*)	END;
		
		ErrLog = EXTENSIBLE RECORD
			string: PROCEDURE (IN string: ARRAY OF CHAR);
			ln: PROCEDURE
		END;
		
		BufLog = RECORD (ErrLog)
			buf: POINTER TO ARRAY OF CHAR;	(* buffer for logging *)
			pos: INTEGER;	(* .buf[.pos] = 0X: end of string; .max = LEN(.buf) *)
		END;

		BootInfo* = POINTER TO RECORD [untagged]
			modList: Module;
			argc-: INTEGER;
			argv-: POINTER TO ARRAY [untagged] OF StrPtr
		END;

	VAR
		platform-: POINTER [untagged] TO Platform;	(* read-only: диагностика задач *)
		baseStack: INTEGER;	(* modList, root, and baseStack must be together for remote debugging *)
		root: Cluster;	(* cluster list *)
		modList-: Module;	(* root of module list *)
		pinMod: ARRAY 64 OF Utf8Name; pinWhy: ARRAY 64 OF ARRAY 120 OF CHAR; nPins: INTEGER;	(* модули, которые нельзя выгрузить (ADR 0119) *)
		unloadHooks: ARRAY 8 OF UnloadHook; nUnloadHooks: INTEGER;	(* хуки выгрузки (ADR 0163) *)
		trapCount-: INTEGER;
		(* Главная нить ОС: указатель TCB, снятый SetThreadCheck. Пока threadCheck = FALSE
		   (Windows, ранний старт), проверка нити выключена. *)
		mainThread-: S.ADDRESS;
		threadCheck-: BOOLEAN;
		err-, pc-, sp-, fp-, stack-, val-: INTEGER;

		(* Рабочие нити ОС (docs/adr/0065-multithread-heap.md). mtOn — главная нить вызвала AllowThreads: NEW идёт под замком
		   кучи, сборка останавливает остальные нити. Реестр thr[0 .. nthr - 1]: [0] — главная, запись с tcb = 0 свободна. *)
		mtOn-: BOOLEAN;
		nthr: INTEGER;	(* число занятых записей и пустых между ними; записи не двигаются *)
		thr: ARRAY maxThreads OF ThreadInfo;
		hint: ARRAY hintN OF INTEGER;	(* хеш TCB -> номер записи, проверяется по tcb *)
		retired: LONGINT;	(* блоков запасов снятых нитей: AllocCount не теряет их *)
		heapLock: INTEGER;	(* 0 свободен, 1 занят; меняется только Xchg1 и Unlock *)
		lockOwner: S.ADDRESS;	(* нить-владелец замка (TCB), 0 — нет *)
		lockDepth: INTEGER;	(* вложенность: NEW внутри NEW, сборка внутри NEW *)
		gcActive: INTEGER;	(* 1 — мир остановлен, обработчики сигнала ждут *)
		hookInstall: InstallProc;
		hookSignal: SignalProc;
		hookYield: Command;
		
		(* required for FreeBSD executable for Libc when ElfLinker used *)
		__progname*: INTEGER;
		environ*: INTEGER;
		
		free: ARRAY N OF FreeBlock;	(* free list *)
		sentinelBlock: FreeDesc;
		sentinel: FreeBlock;
		candidates: ARRAY 65536 OF INTEGER;	(* см. System/Mod64/Kernel.cp: размер выбран замером *)
		nofcand: INTEGER;
		heapMin, heapMax: INTEGER;	(* границы кучи на одну сборку (ScanStack) *)
		allocated: LONGINT;	(* bytes allocated on BlackBox heap *)
		gcGoal: LONGINT;	(* Инвариант: после Sweep = выжившее + MAX(выжившее * gcPercent DIV 100, gcMinGrowth) *)
		allocCount: LONGINT;	(* монотонный счётчик успешных NewBlock (Loop) *)
		ttotal: INTEGER;	(* current total size of BlackBox heap *)	(* committed heap size *)
		(* total is used only in monocluster mode; it stands for the committed heap size; in monocluster mode, all of heap is in root. The committed size of root is root.size. So, total is not needed? *)
		used: LONGINT;	(* bytes allocated on system heap *)
		(* Надгробия (ADR 0110): блок описателей (Module + описатели типов) выгруженного модуля держится, пока на его
		   типы ссылается блок кучи; descs — адрес и размер блока описателей каждого загруженного модуля. *)
		descs: ARRAY maxDescs OF RECORD adr, size: INTEGER; dead: BOOLEAN END; nDescs, tombs: INTEGER;
		(* dead: блок освобождён (ReleaseTombs), запись помнит его диапазон для ModLive/TypeLive (ADR 0112). *)
		(* allocated <= used <= total. used = total when ~gradualCommit *)
		finalizers: FList;
		hotFinalizers: FList;
		cleaners: CList;
		reducers: Reducer;
		trapStack: TrapCleaner;
		actual: Module;	(* valid during module initialization *)

		stacks: Stack;		(* реестр стеков; первый — главный *)
		mainStack: Stack;
		mainStackRec: StackDesc;	(* статическая запись: регистрация до кучи *)

		trapViewer, trapChecker: Handler;
		guarded: BOOLEAN; (** guarded => trap viewer (reporter) should not be called; this suppresses trap reporting *)
		static, inDll, terminating: BOOLEAN;
		monoClusterMem: BOOLEAN;	(* mono cluster memory model: only one huge cluster is allocated for heap during kernel initialization; ~monoClusterMem: multiple clusters may be allocated of small size; cluster size in both cases is decided by the platform kernel *)

		loader: LoaderHook;
		guards: ARRAY 8 OF UnloadGuard; nGuards: INTEGER;	(* сторожа выгрузки (ADR 0110) *)
		loadres: INTEGER;

		wouldFinalize: BOOLEAN;

		watcher*: PROCEDURE (event: INTEGER);	(* for debugging *)
		
		debug*: BOOLEAN;
		blockCollect*: BOOLEAN;
		
		sentry: Sentry;	(* used in GetRefFrame *)
		
		dirty: SET;	(** dirty recovery modules *)
		unit: INTEGER;	(** currently active unit; used to identify which unit becomes dirty after a trap *)
		tryCount: INTEGER;	(* counter of nested Try calls *)
		inTryTasks: BOOLEAN;	(* открыт TryTasks *)
		dontCollect: BOOLEAN;
		log: ErrLog;
		blog: BufLog;

		bootInfo-: BootInfo;

	PROCEDURE (VAR p: Platform) PageSize* (): INTEGER, NEW, ABSTRACT;
	PROCEDURE (VAR p: Platform) ProtectMemRead* (addr: S.ADDRESS; size: INTEGER): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (VAR p: Platform) ProtectMemExec* (addr: S.ADDRESS; size: INTEGER): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (VAR p: Platform) AllocateModMem* (size: INTEGER; OUT addr: S.ADDRESS; forCode: BOOLEAN), NEW, ABSTRACT;
	(** Allocate at least size bytes of memory that will be used by module blocks (descriptor or meta+code+vars) and returt the base address of the allocated block; addr = 0, allocation failed *)
	PROCEDURE (VAR p: Platform) DeallocateModMem* (adr: S.ADDRESS; size: INTEGER; release: BOOLEAN), NEW, ABSTRACT;
	(** Deallocate virtual memory [adr..adr+size); if release, address range is also released and may be used again; otherwise, address range is not released and may never be used again *)
	PROCEDURE (VAR p: Platform) Commit* (base, committed, capacity, request: S.ADDRESS; OUT granted: S.ADDRESS), NEW, ABSTRACT;
	(** Given that memory region [base..base + capacity) is reserved, and [base..base + committed) is committed, request to change the committed region to [base..base + request), committed <= request. After the call, the actually committed region is [base..base + granted).
	Pre:
		monoClusterMem & platform.gradualCommit, 20
			=> no need to implement in non-gradual-commit or multicluster-only platforms, i.e. Linux
		committed <= request, 21
	Post:
		committed <= granted
		[base..base + granted) is committed *)
	PROCEDURE (VAR p: Platform) AllocateClusterMem* (VAR size: S.ADDRESS; OUT base, capacity: S.ADDRESS), NEW, ABSTRACT;
	(** Allocate at least size bytes of memory for a heap cluster; return base, actually allocated capacity and committed size. 
	Post: 
		base = 0 allocation failed altogether, size` = size
		base # 0
			base MOD 16 = 0, 60
			size` >= size
			bytes [base..base+capacity) have been allocated, bytes [base..base+size) have been committed. It may be that capacity = size (when .gradualCommit = FALSE) *)
	PROCEDURE (VAR p: Platform) DeallocateClusterMem* (base: S.ADDRESS; size: INTEGER), NEW, ABSTRACT;
	(** Deallocate cluster memory [base..base+size); base has to be the same as returned by AllocateClusterMem.
	Pre:
		monoClusterMem, 20
		base was earlier returned by AllocateClusterMem, 21 *)
	(* Trap handling *)
	(*PROCEDURE (VAR p: Platform) Try* (h: TryHandler; a, b, c: INTEGER), NEW, ABSTRACT;
	(* hook for implementation of PROCEDURE Try *)*)
	PROCEDURE (VAR p: Platform) InActivationStack* (pc: S.ADDRESS): BOOLEAN, NEW, ABSTRACT;
	(* Память под стек задачи: mmap + сторожевая страница.
	   По умолчанию — нет поддержки. *)
	PROCEDURE (VAR p: Platform) AllocateStackMem* (size: INTEGER; OUT lo, hi: S.ADDRESS), NEW, EXTENSIBLE;
	BEGIN lo := 0; hi := 0
	END AllocateStackMem;
	PROCEDURE (VAR p: Platform) DeallocateStackMem* (lo, hi: S.ADDRESS), NEW, EXTENSIBLE;
	BEGIN
	END DeallocateStackMem;
	PROCEDURE (VAR p: Platform) AllocateStackSlab* (size, n: INTEGER; OUT base: S.ADDRESS; OUT step: INTEGER), NEW, EXTENSIBLE;
	(** Плита из n стеков одним отображением: стек i — [base + i * step + g, base + (i + 1) * step),
		ниже каждого — сторожевая страница g. Каждый стек плиты освобождается
		DeallocateStackMem по отдельности. Платформа без поддержки возвращает base = 0. *)
	BEGIN
		base := 0; step := 0
	END AllocateStackSlab;
	(* Контекст Kernel.Try на текущем стеке: сохраняется/восстанавливается
	   при переключении стеков. По умолчанию пусто. *)
	PROCEDURE (VAR p: Platform) GetTryContext* (): S.ADDRESS, NEW, EXTENSIBLE;
	BEGIN RETURN 0 END GetTryContext;
	PROCEDURE (VAR p: Platform) SetTryContext* (ctx: S.ADDRESS), NEW, EXTENSIBLE;
	BEGIN
	END SetTryContext;
	PROCEDURE (VAR p: Platform) TryShared* (h: TryHandler; a, b, c: S.ADDRESS): BOOLEAN, NEW, EXTENSIBLE;
	(** Try с контекстом в одном месте на процесс (не в кадре): стек, которому
		этот контекст отдан (InheritTry), возвращается по трапу в текущий
		открытый TryShared, сколько бы раз его ни открывали. Пост: FALSE —
		платформа не поддерживает, h не вызван. *)
	BEGIN
		RETURN FALSE
	END TryShared;
	PROCEDURE (VAR p: Platform) IsReadable* (from, to: S.ADDRESS): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (VAR p: Platform) PrintHeaderInfo*, NEW, EMPTY;	(* EMPTY *)
	PROCEDURE (VAR p: Platform) GetTrapInfo* (VAR pc, sp, fp: S.ADDRESS; VAR err, val: INTEGER; OUT recursive: BOOLEAN), NEW, ABSTRACT;
	(** Provides information about the trap to the Kernel. pc = 0 means no trap info available. This can be used to prevent Kernel.HandleTrap from being called arbitrarily. *)
	(* Various *)
	PROCEDURE (VAR p: Platform) InitModule* (mod: Module), NEW, EMPTY;
	(* EMPTY (optional); called from InitModule to allow mprotect in LinKernel *)
	PROCEDURE (VAR p: Platform) GetLoadTime* (OUT loadTime: ARRAY OF SHORTINT), NEW, ABSTRACT;
	PROCEDURE (VAR p: Platform) LoadDll* (IN name: ARRAY OF CHAR; VAR ok: BOOLEAN), NEW, ABSTRACT;
	PROCEDURE (VAR p: Platform) ThisDllObj* (mode, fprint: INTEGER; IN dll, name: ARRAY OF CHAR): INTEGER, NEW, ABSTRACT;
	PROCEDURE (VAR p: Platform) Start* (cmd: Command), NEW, EMPTY;
	(* EMPTY; called from Start to allow setlongjump in LinKernel *)
	PROCEDURE (VAR p: Platform) Terminate* (exitCode: INTEGER), NEW, ABSTRACT; 
	(* immediately terminates BB platform process *)
	PROCEDURE (VAR p: Platform) FatalError* (id: INTEGER; IN str: ARRAY OF CHAR), NEW, ABSTRACT;
	(** report the error and terminate - never returns *)
	PROCEDURE (VAR p: Platform) Time* (): LONGINT, NEW, ABSTRACT;
	(* Most primitive console output *)
	PROCEDURE (VAR p: Platform) SetupModListAccess*, NEW, EMPTY;
	
	PROCEDURE (VAR p: Platform) Debug* (): BOOLEAN, NEW;
	BEGIN RETURN debug
	END Debug;

	(* code procedures for fpu *)

	PROCEDURE [code] FINIT 0DBH, 0E3H;
	PROCEDURE [code] FLDCW 0D9H, 06DH, 0FCH;	(* -4, FP *)
	PROCEDURE [code] FSTCW 0D9H, 07DH, 0FCH;	(* -4, FP *)

	(* Текущая нить ОС — указатель TCB из сегментного регистра; верен только там,
	   где платформа включила SetThreadCheck (Linux). Одна загрузка, без вызова. *)
	PROCEDURE [code] ThreadReg (): S.ADDRESS
		065H, 0A1H, 0, 0, 0, 0;	(* mov eax, gs:[0] — указатель TCB = pthread_self (glibc i386) *)

	(* Атомарный обмен: [adr] := 1, результат — прежнее значение (xchg с памятью держит шину сам).
	   Аргумент в EAX/RAX, результат в EAX; байты одинаковы на i386 и amd64. *)
	PROCEDURE [code] Xchg1 (adr: S.ADDRESS): INTEGER
		0B9H, 1, 0, 0, 0,	(* mov ecx, 1 *)
		087H, 008H,	(* xchg [eax/rax], ecx *)
		089H, 0C8H;	(* mov eax, ecx *)

	PROCEDURE [code] Relax 0F3H, 090H;	(* pause: подсказка ядру в ожидании замка *)

	(* code procedure for memory erase *)

	PROCEDURE [code] Erase (adr, words: INTEGER)	
		089H, 0C7H,	(* MOV EDI, EAX *)
		031H, 0C0H,	(* XOR EAX, EAX *)
		059H,			(* POP ECX *)
		0F2H, 0ABH;	(* REP STOS *)

	(* code procedure for stack allocate *)

	PROCEDURE [code] ALLOC (* argument in CX *)
	(*
		PUSH	EAX
		ADD	ECX,-5
		JNS	L0
		XOR	ECX,ECX
	L0: AND	ECX,-4	(n-8+3)/4*4
		MOV	EAX,ECX
		AND	EAX,4095
		SUB	ESP,EAX
		MOV	EAX,ECX
		SHR	EAX,12
		JEQ	L2
	L1: PUSH	0
		SUB	ESP,4092
		DEC	EAX
		JNE	L1
	L2: ADD	ECX,8
		MOV	EAX,[ESP,ECX,-4]
		PUSH	EAX
		MOV	EAX,[ESP,ECX,-4]
		SHR	ECX,2
		RET
	*);

	(* code procedures for COM support *)

	PROCEDURE [code] ADDREF
	(*
		MOV	ECX,[ESP,4]
		INC	[ECX,4]
		MOV	EAX,[ECX,8]
		OR	EAX,EAX
		JE	L1
		PUSH	EAX
		MOV	EAX,[EAX]
		CALL	[EAX,4]
		MOV	ECX,[ESP,4]
	L1: MOV	EAX,[ECX,4]
		RET	4
	*)
		08BH, 04CH, 024H, 004H,
		0FFH, 041H, 004H,
		08BH, 041H, 008H,
		009H, 0C0H,
		074H, 00AH,
		050H,
		08BH, 000H,
		0FFH, 050H, 004H,
		08BH, 04CH, 024H, 004H,
		08BH, 041H, 004H,
		0C2H, 004H, 000H;

	PROCEDURE [code] RELEASE
	(*
		MOV	ECX,[ESP,4]
		MOV	EAX,[ECX,8]
		OR	EAX,EAX
		JE	L1
		PUSH	EAX
		MOV	EAX,[EAX]
		CALL	[EAX,8]
		MOV	ECX,[ESP,4]
	L1: DEC	[ECX,4]
		MOV	EAX,[ECX,4]
		RET	4
	*)
		08BH, 04CH, 024H, 004H,
		08BH, 041H, 008H,
		009H, 0C0H,
		074H, 00AH,
		050H,
		08BH, 000H,
		0FFH, 050H, 008H,
		08BH, 04CH, 024H, 004H,
		0FFH, 049H, 004H,
		08BH, 041H, 004H,
		0C2H, 004H, 000H;

	PROCEDURE [code] CALLREL
	(*
		MOV	EAX,[ESP,4]
		CMP	[EAX,4],1
		JNE	L1
		PUSH	ESI
		PUSH	EDI
		PUSH	EAX
		MOV	EAX,[EAX,-4]
		CALL	[EAX,-8]
		POP	EDI
		POP	ESI
	L1:
	*)
		08BH, 044H, 024H, 004H,
		083H, 078H, 004H, 001H,
		075H, 00BH,
		056H,
		057H,
		050H,
		08BH, 040H, 0FCH,
		0FFH, 050H, 0F8H,
		05FH,
		05EH;

	PROCEDURE (VAR id: Identifier) Identified* (): BOOLEAN,	NEW, ABSTRACT;
	PROCEDURE (r: Reducer) Reduce* (full: BOOLEAN),	NEW, ABSTRACT;
	PROCEDURE (c: TrapCleaner) Cleanup*,	NEW, EMPTY;


	(* meta extension suport *)

	PROCEDURE (e: ItemExt) Lookup* (name: ARRAY OF CHAR; VAR i: ANYREC), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) Index* (index: INTEGER; VAR elem: ANYREC), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) Deref* (VAR ref: ANYREC), NEW, ABSTRACT;

	PROCEDURE (e: ItemExt) Valid* (): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) Size* (): INTEGER, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) BaseTyp* (): INTEGER, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) Len* (): INTEGER, NEW, ABSTRACT;

	PROCEDURE (e: ItemExt) Call* (OUT ok: BOOLEAN), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) BoolVal* (): BOOLEAN, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutBoolVal* (x: BOOLEAN), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) CharVal* (): CHAR, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutCharVal* (x: CHAR), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) IntVal* (): INTEGER, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutIntVal* (x: INTEGER), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) LongVal* (): LONGINT, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutLongVal* (x: LONGINT), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) RealVal* (): REAL, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutRealVal* (x: REAL), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) SetVal* (): SET, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutSetVal* (x: SET), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PtrVal* (): ANYPTR, NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutPtrVal* (x: ANYPTR), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) GetSStringVal* (OUT x: ARRAY OF SHORTCHAR;
																	OUT ok: BOOLEAN), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutSStringVal* (IN x: ARRAY OF SHORTCHAR;
																	OUT ok: BOOLEAN), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) GetStringVal* (OUT x: ARRAY OF CHAR; OUT ok: BOOLEAN), NEW, ABSTRACT;
	PROCEDURE (e: ItemExt) PutStringVal* (IN x: ARRAY OF CHAR; OUT ok: BOOLEAN), NEW, ABSTRACT;


	(* ----------------- direct logger ----------------- *)
	
	PROCEDURE (VAR e: ErrLog) String (IN str: ARRAY OF CHAR), NEW, EXTENSIBLE;
	BEGIN e.string(str)
	END String;
	
	PROCEDURE (VAR e: ErrLog) Ln, NEW, EXTENSIBLE; BEGIN e.ln END Ln;
	
	PROCEDURE (VAR e: ErrLog) Int (x: LONGINT), NEW;
		VAR a: ARRAY 25 OF CHAR;
		CONST max = 25;
		VAR b: ARRAY max OF CHAR; i, j: INTEGER; y: LONGINT;
	BEGIN
		IF x < 0 THEN x := -x; a[0] := '-'; j := 1 ELSIF x > 0 THEN j := 0 ELSE j := 1; a[0] := '0' END;
		i := 0;
		WHILE x # 0 DO y := x MOD 10; b[i] := SHORT(CHR(y + ORD('0'))); x := x DIV 10; INC(i) END;
		DEC(i); WHILE (i >= 0) & (j < max) DO a[j] := b[i]; INC(j); DEC(i) END;
		ASSERT(j < max, 20);
		a[j] := 0X; 
		e.String(a)
	END Int;
	
	PROCEDURE (VAR e: ErrLog) Hex (x: LONGINT), NEW;
		VAR i, xx, yy: INTEGER; y: LONGINT; buf: ARRAY 17 OF CHAR;
	BEGIN 
		IF (MIN(INTEGER) < x) & (x < MAX(INTEGER)) THEN 
			i := 7; xx := SHORT(x); WHILE i >= 0 DO
				yy := xx MOD 16; xx := xx DIV 16;
				IF yy > 9 THEN yy := yy + (ORD("A") - ORD("0") - 10) END;
				buf[i] := CHR(yy + ORD("0")); DEC(i)
			END;
			buf[8] := 0X
		ELSE 
			i := 15; WHILE i >= 0 DO
				y := x MOD 16; x := x DIV 16;
				IF y > 9 THEN y := y + (ORD("A") - ORD("0") - 10) END;
				buf[i] := CHR(y + ORD("0")); DEC(i)
			END;
			buf[16] := 0X
		END;
		e.String(buf)
	END Hex;
	
	(* ----------------- buffered logger ----------------- *)
	
	PROCEDURE ^ NewArr* (eltyp, nofelem, nofdim: INTEGER): INTEGER;	(* impl. of NEW(ptr, dim0, dim1, ...) *)

	PROCEDURE GrowBuf (by: INTEGER);
		VAR a: S.ADDRESS; copy: POINTER TO ARRAY OF CHAR; max, u, len: INTEGER;
	BEGIN
		u := unit; dontCollect := unit = defLogger; unit := gc; 
		IF blog.buf = NIL THEN max := 0 ELSE max := LEN(blog.buf) END;
		IF max <= blog.pos + by THEN
			(* allocate copy *)
			len := (blog.pos + by) + (logInc - 1) DIV logInc * logInc;
			a := NewArr(9 (* CHAR *), len, 1); S.PUT(a + 12, len); S.PUT(S.ADR(copy), a);
			(* copy := blog.buf$ *)
			IF blog.buf # NIL THEN S.MOVE(S.ADR(blog.buf[0]), S.ADR(copy[0]), 2 * max) END;
			blog.buf := copy
		ELSE (* fatalerror *)
		END;
		unit := u; dontCollect := FALSE
	END GrowBuf;
	
	PROCEDURE (VAR log: BufLog) Append (IN str: ARRAY OF CHAR), NEW;
		VAR len, i: INTEGER;
	BEGIN
		IF ~(gc IN dirty) THEN
			len := LEN(str$);
			GrowBuf(len + 1);
			i := len; INC(log.pos, len); len := log.pos;
			WHILE i >= 0 DO log.buf[len] := str[i]; DEC(i); DEC(len) END
		END
	END Append;
	
	PROCEDURE (VAR log: BufLog) String (IN str: ARRAY OF CHAR);
	BEGIN
		IF debug THEN log.string(str) END;	(* could cause a fatal error with a specific number, huh? *)
		log.Append(str)
	END String;
	
	PROCEDURE (VAR log: BufLog) Ln; 
	BEGIN
		IF debug THEN log.ln; END;
		log.Append(platform.eoln)
	END Ln;
	
	PROCEDURE (VAR log: BufLog) Reset, NEW; BEGIN log.pos := 0 END Reset;
	
	(* -------------------- miscellaneous tools -------------------- *)

	PROCEDURE Utf8ToString (IN in: ARRAY OF SHORTCHAR; OUT out: ARRAY OF CHAR; 
											OUT res: INTEGER);
		VAR i, j, val, max: INTEGER; ch: SHORTCHAR;
		
		PROCEDURE FormatError();
		BEGIN out := in$; res := 2 (*format error*)
		END FormatError;
		
	BEGIN
		ch := in[0]; i := 1; j := 0; max := LEN(out) - 1;
		WHILE (ch # 0X) & (j < max) DO
			IF ch < 80X THEN
				out[j] := ch; INC(j)
			ELSIF ch < 0E0X THEN
				val := ORD(ch) - 192;
				IF val < 0 THEN FormatError; RETURN END ;
				ch := in[i]; INC(i); val := val * 64 + ORD(ch) - 128;
				IF (ch < 80X) OR (ch >= 0E0X) THEN FormatError; RETURN END ;
				out[j] := CHR(val); INC(j)
			ELSIF ch < 0F0X THEN 
				val := ORD(ch) - 224;
				ch := in[i]; INC(i); val := val * 64 + ORD(ch) - 128;
				IF (ch < 80X) OR (ch >= 0E0X) THEN FormatError; RETURN END ;
				ch := in[i]; INC(i); val := val * 64 + ORD(ch) - 128;
				IF (ch < 80X) OR (ch >= 0E0X) THEN FormatError; RETURN END ;
				out[j] := CHR(val); INC(j)
			ELSE
				FormatError; RETURN
			END ;
			ch := in[i]; INC(i)
		END;
		out[j] := 0X;
		IF ch = 0X THEN res := 0 (*ok*) ELSE res := 1 (*truncated*) END
	END Utf8ToString;

	PROCEDURE StringToUtf8 (IN in: ARRAY OF CHAR; OUT out: ARRAY OF SHORTCHAR; 
											OUT res: INTEGER);
		VAR i, j, val, max: INTEGER;
	BEGIN
		i := 0; j := 0; max := LEN(out) - 3;
		WHILE (in[i] # 0X) & (j < max) DO
			val := ORD(in[i]); INC(i);
			IF val < 128 THEN
				out[j] := SHORT(CHR(val)); INC(j)
			ELSIF val < 2048 THEN
				out[j] := SHORT(CHR(val DIV 64 + 192)); INC(j);
				out[j] := SHORT(CHR(val MOD 64 + 128)); INC(j)
			ELSE
				out[j] := SHORT(CHR(val DIV 4096 + 224)); INC(j); 
				out[j] := SHORT(CHR(val DIV 64 MOD 64 + 128)); INC(j);
				out[j] := SHORT(CHR(val MOD 64 + 128)); INC(j)
			END;
		END;
		out[j] := 0X;
		IF in[i] = 0X THEN res := 0 (*ok*) ELSE res :=  1 (*truncated*) END
	END StringToUtf8;
	

	PROCEDURE ^ Quit* (exitCode: INTEGER);
	
	PROCEDURE Assert (cond: BOOLEAN; IN msg: ARRAY OF CHAR);
	BEGIN
		IF ~cond THEN log.String(msg); log.Ln; IF platform.initialized THEN Quit(1) END END
	END Assert;
	
	PROCEDURE Time* (): LONGINT;
	BEGIN
		RETURN platform.Time()
	END Time;

	PROCEDURE SearchProcVar* (value: S.ADDRESS; VAR m: Module; VAR offs: INTEGER);
		VAR delta: LONGINT;
	BEGIN
		m := NIL;
		offs := 0;
		IF value # 0 THEN
			m := modList;
			WHILE (m # NIL)
				& ((value < m.code) OR (value >= m.code + m.csize)) DO
				m := m.next
			END;
			IF m # NIL THEN
				delta := value - m.code;
				offs := SHORT(delta)
			END
		END
	END SearchProcVar;


	(* -------------------- system memory management --------------------- *)

	(* A. V. Shiryaev, 2012.10: NOTE: it seems that GC works correctly with positive addesses only *)

	PROCEDURE AllocateCluster (size: INTEGER; VAR c: Cluster); 
	(** Allocate cluster c of at least size bytes in either mono- or multi-cluster heap layout *)
		VAR a, base, capacity: S.ADDRESS;
	BEGIN
		ASSERT(platform.initialized, 99);
		platform.AllocateClusterMem(size, base, capacity);
		IF base = 0 THEN c := NIL
		ELSE
			IF monoClusterMem THEN 
				ASSERT(base MOD 16 = 0, 60);
				c := S.VAL(Cluster, base); c.size := size; c.max := capacity
				(*INC(total, size)*)
				(* ;IF debug THEN log.String("monoClusterMem: c.max = "); log.Hex(c.max); log.Ln END; *)
			ELSE 
				a := (base + 15) DIV 16 * 16; c := S.VAL(Cluster, a); 
				c.max := base; 
				c.size := capacity - (a - base);
				(*INC(total, size)*) 
				(* ;IF debug THEN log.String("~monoClusterMem: c.max = "); log.Hex(c.max); log.Ln END; *)
			END;
			INC(used, size); 
		END
		(* post: (c = NIL) OR (c MOD 16 = 0) & (c.size >= size) *)
	END AllocateCluster;

	(*PROCEDURE FreeHeapMem (c: Cluster);
	BEGIN
		DEC(used, c.size); (*DEC(total, c.size);*)
		(* FreeHeapMem is only called in multicluster mode; in multicluster mode, total is not used *)
		platform.DeallocateMem(c.max, (S.VAL(INTEGER, c) - c.max) + c.size, TRUE)
	END FreeHeapMem;*)

	PROCEDURE DeallocateCluster (c: Cluster);
		VAR base: S.ADDRESS;
	BEGIN
		ASSERT(~monoClusterMem, 20);
		DEC(used, c.size); (*DEC(total, c.size);*)
		(* FreeHeapMem is only called in multicluster mode; in multicluster mode, total is not used *)
		base := c.max;
		platform.DeallocateClusterMem(base, (S.VAL(INTEGER, c) - base) + c.size)
	END DeallocateCluster;
	
	(*PROCEDURE HeapFull (size: INTEGER): BOOLEAN;
	(** Returns TRUE if committing size more bytes would exceed hardware memory capacity *)
		VAR ms: WinApi.MEMORYSTATUS;
	BEGIN
		ms.dwLength := SIZE(WinApi.MEMORYSTATUS);
		ms.dwMemoryLoad := -1;
		WinApi.GlobalMemoryStatus(ms);
		RETURN used + size > ms.dwTotalPhys
	END HeapFull;*)

	PROCEDURE RecordDesc (adr, size: INTEGER);
	(* Блок описателей нового модуля — в таблицу надгробий; таблица полна — блок не освободится никогда (как раньше). *)
		VAR i: INTEGER;
	BEGIN
		(* Сначала мёртвая запись, чей диапазон пересекает новый блок (старые адреса теперь указывают в новый модуль),
		   затем пустая, затем любая мёртвая (ADR 0112). *)
		i := 0; WHILE (i < nDescs) & ~(descs[i].dead & (descs[i].adr < adr + size) & (adr < descs[i].adr + descs[i].size)) DO INC(i) END;
		IF i = nDescs THEN i := 0; WHILE (i < nDescs) & (descs[i].adr # 0) DO INC(i) END END;
		IF i = maxDescs THEN i := 0; WHILE (i < nDescs) & ~descs[i].dead DO INC(i) END; IF i = nDescs THEN i := maxDescs END END;
		IF i < maxDescs THEN
			descs[i].adr := adr; descs[i].size := size; descs[i].dead := FALSE; IF i = nDescs THEN INC(nDescs) END
		END
	END RecordDesc;

	PROCEDURE FindDesc (mod: Module): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nDescs) & ((descs[i].adr # S.VAL(S.ADDRESS, mod)) OR descs[i].dead) DO INC(i) END;
		IF i = nDescs THEN i := -1 END;
		RETURN i
	END FindDesc;

	PROCEDURE ClearTombRefs;
		VAR m: Module;
	BEGIN
		m := modList;
		WHILE m # NIL DO IF m.refcnt < 0 THEN EXCL(m.opts, tombRef) END; m := m.next END
	END ClearTombRefs;

	PROCEDURE TombRef (tag: S.ADDRESS);
	(* Живой блок с тегом tag (без меток): модуль его типа выгружен — надгробие держится. *)
		VAR t: Type; m: Module;
	BEGIN
		t := S.VAL(Type, tag - tag MOD 4); m := t.mod;
		IF (m # NIL) & (m.refcnt < 0) THEN INCL(m.opts, tombRef) END
	END TombRef;

	PROCEDURE AllocModMem* (descSize, metaSize, codeSize, varSize: INTEGER;
			VAR descAdr, metaAdr, codeAdr, varAdr: INTEGER): BOOLEAN;
		VAR pageSize: INTEGER; res: BOOLEAN;
	BEGIN pageSize := platform.PageSize();
		descSize := ((descSize - 1) DIV pageSize + 1) * pageSize;
		metaSize := ((SIZE(INTEGER) + metaSize - 1) DIV pageSize + 1) * pageSize;
		codeSize := ((codeSize - 1) DIV pageSize + 1) * pageSize;
		varSize := ((varSize - 1) DIV pageSize + 1) * pageSize;

		res := FALSE;
		platform.AllocateModMem(descSize, descAdr, FALSE);
		IF descAdr # 0 THEN
			platform.AllocateModMem(metaSize, metaAdr, FALSE);
			IF metaAdr # 0 THEN
				platform.AllocateModMem(codeSize, codeAdr, TRUE);
				IF codeAdr # 0 THEN
					IF varSize # 0 THEN
						platform.AllocateModMem(varSize, varAdr, FALSE);
						res := varAdr # 0
					ELSE varAdr := 0; res := TRUE
					END;
					IF res THEN INC(used, descSize + metaSize + codeSize + varSize)
					ELSE platform.DeallocateModMem(codeAdr, codeSize, TRUE); codeAdr := 0
					END
				END;
				IF ~res THEN platform.DeallocateModMem(metaAdr, metaSize, TRUE); metaAdr := 0 END
			END;
			IF ~res THEN platform.DeallocateModMem(descAdr, descSize, TRUE); descAdr := 0 END
		END;
		IF res THEN
			S.PUT(metaAdr, metaSize);
			INC(metaAdr, SIZE(INTEGER))
		END;
		IF res THEN RecordDesc(descAdr, descSize) END;
		RETURN res
	END AllocModMem;

	PROCEDURE ProtectModMem* (metaSize, codeSize, metaAdr, codeAdr: INTEGER): BOOLEAN;
		VAR pageSize: INTEGER;
	BEGIN pageSize := platform.PageSize();
		metaSize := ((SIZE(INTEGER) + metaSize - 1) DIV pageSize + 1) * pageSize;
		codeSize := ((codeSize - 1) DIV pageSize + 1) * pageSize;

		RETURN platform.ProtectMemRead(metaAdr - SIZE(INTEGER), metaSize) &
			platform.ProtectMemExec(codeAdr, codeSize)
	END ProtectModMem;

	PROCEDURE DeallocModMem* (descSize, metaSize, codeSize, varSize: INTEGER;
			descAdr, metaAdr, codeAdr, varAdr: INTEGER);
		VAR pageSize: INTEGER;
	BEGIN pageSize := platform.PageSize();
		descSize := ((descSize - 1) DIV pageSize + 1) * pageSize;
		metaSize := ((SIZE(INTEGER) + metaSize - 1) DIV pageSize + 1) * pageSize;
		codeSize := ((codeSize - 1) DIV pageSize + 1) * pageSize;
		varSize := ((varSize - 1) DIV pageSize + 1) * pageSize;

		DEC(used, descSize + metaSize + codeSize + varSize);
		platform.DeallocateModMem(descAdr, descSize, TRUE);
		platform.DeallocateModMem(metaAdr - SIZE(INTEGER), metaSize, TRUE);
		platform.DeallocateModMem(codeAdr, codeSize, TRUE);
		IF varSize # 0 THEN platform.DeallocateModMem(varAdr, varSize, TRUE) END
	END DeallocModMem;

	PROCEDURE InvalModMem (modSize, modAdr: INTEGER);
		VAR pageSize: INTEGER;
	BEGIN pageSize := platform.PageSize();
		modSize := ((modSize - 1) DIV pageSize + 1) * pageSize;

		DEC(used, modSize);
		platform.DeallocateModMem(modAdr, modSize, TRUE)
	END InvalModMem;

	PROCEDURE IsReadable* (from, to: INTEGER): BOOLEAN;
	(** check wether memory  [from..to) may be read *)
	BEGIN 
		RETURN platform.IsReadable(from, to)
	END IsReadable;
	
	(* --------------------- COM reference counting -------------------- *)

	PROCEDURE [noframe] AddRef* (p: INTEGER): INTEGER;	(* COMPILER DEPENDENT *)
	BEGIN
		ADDREF
		(*
		INC(p.ref);
		IF p.unk # NIL THEN p.unk.AddRef() END;
		RETURN p.ref
		*)
	END AddRef;

	PROCEDURE [noframe] Release* (p: INTEGER): INTEGER;	(* COMPILER DEPENDENT *)
	BEGIN
		RELEASE
		(*
		IF p.unk # NIL THEN p.unk.Release() END;
		DEC(p.ref);
		RETURN p.ref
		*)
	END Release;

	PROCEDURE [noframe] Release2* (p: INTEGER): INTEGER;	(* COMPILER DEPENDENT *)
	BEGIN
		CALLREL;
		RELEASE
		(*
		IF p.ref = 1 THEN p.RELEASE END;
		IF p.unk # NIL THEN p.unk.Release() END;
		DEC(p.ref);
		RETURN p.ref
		*)
	END Release2;

	PROCEDURE RecFinalizer (obj: ANYPTR);
		VAR i: INTEGER; type: Type; p: IntPtr;
	BEGIN
		S.GET(S.VAL(INTEGER, obj) - 4, type);
		i := 0;
		WHILE type.ptroffs[i] >= 0 DO INC(i) END;
		INC(i);
		WHILE type.ptroffs[i] >= 0 DO
			p := S.VAL(IntPtr, S.VAL(INTEGER, obj) + type.ptroffs[i]); INC(i);
			p.p := NIL	(* calls p.p.Release *)
		END
	END RecFinalizer;

	PROCEDURE ArrFinalizer (obj: S.PTR);
		VAR last, adr, i, j: INTEGER; type: Type; p: IntPtr;
	BEGIN
		S.GET(S.VAL(INTEGER, obj) - 4, type);
		type := S.VAL(Type, S.VAL(INTEGER, type) - 2);	(* remove array flag *)
		S.GET(S.VAL(INTEGER, obj), last);
		S.GET(S.VAL(INTEGER, obj) + 8, adr);
		j := 0;
		WHILE type.ptroffs[j] >= 0 DO INC(j) END;
		INC(j);
		WHILE adr <= last DO
			i := j;
			WHILE type.ptroffs[i] >= 0 DO
				p := S.VAL(IntPtr, adr + type.ptroffs[i]); INC(i);
				p.p := NIL	(* calls p.p.Release *)
			END;
			INC(adr, type.size)
		END
	END ArrFinalizer;

	PROCEDURE ReleaseIPtrs (mod: Module);
		VAR i: INTEGER; p: IntPtr;
	BEGIN
		IF iptrs IN mod.opts THEN
			EXCL(mod.opts, iptrs);
			i := mod.nofptrs;
			WHILE mod.ptrs[i] # -1 DO
				p := S.VAL(IntPtr, mod.varBase + mod.ptrs[i]); INC(i);
				p.p := NIL	(* calls p.p.Release *)
			END
		END
	END ReleaseIPtrs;


	(* --------------------- главная нить ОС -------------------- *)

	PROCEDURE SetThreadCheck* (on: BOOLEAN);
	(** Платформа (LinKernel при старте): on — текущая нить объявляется главной, NewRec, NewArr,
		Collect и FastCollect на другой нити дают трап foreignThread. Pre: зовётся на главной нити. *)
	BEGIN
		IF on THEN mainThread := ThreadReg() ELSE mainThread := 0 END;
		threadCheck := on
	END SetThreadCheck;

	PROCEDURE ThisThread* (): S.ADDRESS;
	(** Указатель TCB текущей нити ОС (на Linux равен pthread_self); 0 — проверка нити выключена. *)
	BEGIN
		IF threadCheck THEN RETURN ThreadReg() ELSE RETURN 0 END
	END ThisThread;

	PROCEDURE InMainThread* (): BOOLEAN;
	(** TRUE — текущая нить главная или проверка нити выключена. *)
	BEGIN
		RETURN ~threadCheck OR (ThreadReg() = mainThread)
	END InMainThread;

	(* --------------------- рабочие нити ОС (docs/adr/0065-multithread-heap.md) -------------------- *)
	(* Образец — Boehm GC. Главная нить объявляет многонитевой режим (AllowThreads), каждая рабочая
	   нить регистрируется в реестре (RegisterThread) и снимается при выходе (UnregisterThread).
	   Пока mtOn = FALSE, NEW и сборка работают как раньше (одна проверка флага).
	   NEW берёт замок кучи — спин на атомарном обмене Xchg1, без вызовов и выделений.
	   Сборка берёт замок, сигналом останавливает все остальные нити реестра (платформа: hookSignal),
	   обработчик сигнала (ThreadStopped) записывает вершину стека нити — регистры нити лежат в
	   кадре сигнала на её же стеке, ниже этой вершины не нужно ничего, — и ждёт; сборщик просматривает
	   стек каждой нити консервативно (MarkLocals), собирает и отпускает. *)

	PROCEDURE^ CallFinalizers;

	PROCEDURE^ NewBlock (size: INTEGER): Block;

	PROCEDURE SetThreadHooks* (install: InstallProc; signal: SignalProc; yield: Command);
	(** Платформа (LinKernel при старте): install — поставить обработчик сигнала остановки (TRUE — поставлен);
		signal — послать нити с TCB сигнал остановки (FALSE — нити нет); yield — уступить процессор. *)
	BEGIN
		hookInstall := install; hookSignal := signal; hookYield := yield
	END SetThreadHooks;

	PROCEDURE Yield;
	BEGIN
		IF hookYield # NIL THEN hookYield END
	END Yield;

	PROCEDURE ThreadIndex (tcb: S.ADDRESS): INTEGER;
		VAR i: INTEGER;
	BEGIN
		i := 0;
		WHILE (i < nthr) & (thr[i].tcb # tcb) DO INC(i) END;
		IF i = nthr THEN i := -1 END;
		RETURN i
	END ThreadIndex;

	PROCEDURE MyIndex (me: S.ADDRESS): INTEGER;
	(* Запись своей нити без замка: подсказка по хешу TCB, проверка по tcb, иначе обход. Запись нити не
	   двигается, пока нить зарегистрирована, поэтому индекс остаётся верным без замка. -1 — нити нет. *)
		VAR h, i: INTEGER;
	BEGIN
		h := (me DIV 4096 + me DIV 131072 + me DIV 8388608) MOD hintN;
		i := hint[h];
		IF (i < nthr) & (thr[i].tcb = me) THEN RETURN i END;
		i := ThreadIndex(me);
		IF i >= 0 THEN hint[h] := i END;
		RETURN i
	END MyIndex;

	PROCEDURE Lock;
	(* Замок кучи, вложенный: владелец входит снова без ожидания. Спин с уступкой процессора;
	   сигнал остановки доходит до нити и в ожидании замка. *)
		VAR me: S.ADDRESS; n: INTEGER;
	BEGIN
		me := ThreadReg();
		IF lockOwner = me THEN INC(lockDepth)
		ELSE
			n := 0;
			WHILE (heapLock # 0) OR (Xchg1(S.ADR(heapLock)) # 0) DO
				Relax; INC(n); IF n >= spinsBeforeYield THEN n := 0; Yield END
			END;
			lockOwner := me; lockDepth := 1
		END
	END Lock;

	PROCEDURE Unlock;
	BEGIN
		DEC(lockDepth);
		IF lockDepth = 0 THEN lockOwner := 0; heapLock := 0 END
	END Unlock;

	PROCEDURE EnterHeap;
	(* Вход в NEW в многонитевом режиме: на главной нити — финализаторы, затем замок; нить вне реестра — трап. *)
		VAR me: S.ADDRESS;
	BEGIN
		me := ThreadReg();
		IF lockOwner # me THEN
			IF (me = mainThread) & (hotFinalizers # NIL) THEN CallFinalizers END;
			Lock;
			IF (me # mainThread) & (ThreadIndex(me) < 0) THEN Unlock; HALT(foreignThread) END
		ELSE INC(lockDepth)
		END
	END EnterHeap;

	PROCEDURE AllowThreads* (): BOOLEAN;
	(** Главная нить разрешает рабочие нити и включает многонитевой режим на всё время работы процесса:
		NEW под замком, сборка останавливает зарегистрированные нити. Зовётся один раз, до первой рабочей нити
		(как GC_allow_register_threads у Boehm): нить, начавшая NEW без замка, не знает о появившейся нити.
		FALSE — платформа не умеет (Windows, BSD) или зовёт не главная нить. *)
	BEGIN
		IF mtOn THEN RETURN TRUE END;
		IF ~threadCheck OR (ThreadReg() # mainThread) OR (hookInstall = NIL) OR (hookSignal = NIL) THEN RETURN FALSE END;
		IF ~hookInstall() THEN RETURN FALSE END;
		thr[0].base := baseStack; thr[0].sp := 0; thr[0].cur := 0; thr[0].end := 0; thr[0].cnt := 0;
		thr[0].stopped := 0; thr[0].want := FALSE; thr[0].busy := FALSE; thr[0].pending := FALSE;
		thr[0].tcb := mainThread; nthr := 1;
		mtOn := TRUE;
		RETURN TRUE
	END AllowThreads;

	PROCEDURE RegisterThread* (): BOOLEAN;
	(** Рабочая нить регистрируется: с этого момента NEW и сборка на ней законны. Зовётся из процедуры-входа
		нити до всякого NEW, вызов из вложенной процедуры оставит её кадр вне просматриваемой области:
		дно стека — кадр вызывающего плюс frameSlack. FALSE — многонитевой режим не включён или реестр полон. *)
		VAR fp, cfp, me: S.ADDRESS; ok: BOOLEAN; i: INTEGER;
	BEGIN
		IF ~mtOn THEN RETURN FALSE END;
		me := ThreadReg();
		S.GETREG(FP, fp); S.GET(fp, cfp);	(* cfp — FP процедуры-входа нити *)
		Lock;
		ok := ThreadIndex(me) >= 0;
		IF ~ok THEN
			i := 1;
			WHILE (i < nthr) & (thr[i].tcb # 0) DO INC(i) END;	(* первая свободная запись *)
			IF i < maxThreads THEN
				thr[i].base := cfp + frameSlack; thr[i].sp := 0;
				thr[i].cur := 0; thr[i].end := 0; thr[i].cnt := 0;
				thr[i].stopped := 0; thr[i].want := FALSE; thr[i].busy := FALSE; thr[i].pending := FALSE;
				thr[i].tcb := me;	(* последним: запись видна остальным целиком *)
				IF i = nthr THEN INC(nthr) END;
				ok := TRUE
			END
		END;
		Unlock;
		RETURN ok
	END RegisterThread;

	PROCEDURE^ Insert (blk: FreeBlock; size: INTEGER);

	PROCEDURE CloseTlab (i: INTEGER);
	(* Хвост запаса нити i закрывается свободным блоком и возвращается в списки свободных, запас сбрасывается.
	   Без этого обход кучи сборщиком споткнулся бы на сыром хвосте. Pre: замок взят, нить i остановлена
	   или это нить под замком. *)
	BEGIN
		IF thr[i].cur # thr[i].end THEN Insert(S.VAL(FreeBlock, thr[i].cur), thr[i].end - thr[i].cur) END;
		thr[i].cur := 0; thr[i].end := 0
	END CloseTlab;

	PROCEDURE RemoveThread (i: INTEGER);	(* pre: замок взят *)
	BEGIN
		CloseTlab(i);
		INC(retired, thr[i].cnt); thr[i].cnt := 0;
		thr[i].busy := FALSE; thr[i].pending := FALSE;
		thr[i].tcb := 0;
		WHILE (nthr > 1) & (thr[nthr - 1].tcb = 0) DO DEC(nthr) END
	END RemoveThread;

	PROCEDURE UnregisterThread*;
	(** Рабочая нить снимается с реестра перед выходом; после этого NEW на ней снова трап. Главная нить не снимается. *)
		VAR i: INTEGER; me: S.ADDRESS;
	BEGIN
		IF mtOn THEN
			me := ThreadReg();
			IF me # mainThread THEN
				Lock;
				i := ThreadIndex(me);
				IF i > 0 THEN RemoveThread(i) END;
				Unlock
			END
		END
	END UnregisterThread;

	PROCEDURE Threads* (): INTEGER;
	(** Число зарегистрированных рабочих нитей. *)
		VAR i, n: INTEGER;
	BEGIN
		n := 0;
		IF mtOn THEN FOR i := 1 TO nthr - 1 DO IF thr[i].tcb # 0 THEN INC(n) END END END;
		RETURN n
	END Threads;

	PROCEDURE Timeout (t0: LONGINT): BOOLEAN;
	BEGIN
		RETURN Time() - t0 > stopTimeout
	END Timeout;

	PROCEDURE StopWorld;
	(* Pre: замок взят этой нитью. Все остальные нити реестра остановлены и записали вершину стека. *)
		VAR i, n: INTEGER; me: S.ADDRESS; t0: LONGINT;
	BEGIN
		me := ThreadReg();
		gcActive := 1;
		i := nthr;
		WHILE i > 0 DO
			DEC(i);
			thr[i].want := FALSE;
			IF (thr[i].tcb # me) & (thr[i].tcb # 0) THEN
				thr[i].stopped := 0;
				IF hookSignal(thr[i].tcb) THEN thr[i].want := TRUE
				ELSIF i > 0 THEN RemoveThread(i)	(* нить исчезла, не сняв себя: её запас закрывается *)
				ELSE HALT(threadNotStopped)
				END
			END
		END;
		t0 := Time();
		FOR i := 0 TO nthr - 1 DO
			IF thr[i].want THEN
				n := 0;
				WHILE thr[i].stopped = 0 DO
					INC(n);
					IF n >= 100 THEN
						n := 0; Yield;
						IF Timeout(t0) THEN HALT(threadNotStopped) END
					END
				END
			END
		END
	END StopWorld;

	PROCEDURE StartWorld;
	(* Нити отпущены; ждём, пока каждая остановленная выйдет из обработчика: следующая остановка не должна
	   застать нить в старом обработчике. Нити, не успевшие остановиться (трап в сборке), обработчик отпустит сам. *)
		VAR i, n: INTEGER; t0: LONGINT;
	BEGIN
		gcActive := 0;
		t0 := Time();
		FOR i := 0 TO nthr - 1 DO
			IF thr[i].want THEN
				thr[i].want := FALSE;
				n := 0;
				WHILE thr[i].stopped = 1 DO
					INC(n);
					IF n >= 100 THEN
						n := 0; Yield;
						IF Timeout(t0) THEN HALT(threadNotStopped) END
					END
				END
			END
		END
	END StartWorld;

	PROCEDURE ThreadStopped*;
	(** Платформа зовёт из обработчика сигнала остановки на остановленной нити: записывает вершину стека
		(кадр сигнала с регистрами нити выше неё), сообщает сборщику и ждёт конца сборки. Без кучи и замков.
		Нить внутри выдачи из запаса (busy) не останавливается: сигнал откладывается (pending), нить повторяет
		его сама в конце выдачи (StopSelf), когда блок уже с тегом. *)
		VAR i: INTEGER; top: S.ADDRESS;
	BEGIN
		IF gcActive = 0 THEN RETURN END;	(* опоздавший сигнал *)
		i := ThreadIndex(ThreadReg());
		IF i < 0 THEN RETURN END;
		IF thr[i].busy THEN thr[i].pending := TRUE; RETURN END;	(* блок выдан, тег не записан: нить остановится сама в конце выдачи *)
		S.GETREG(SP, top);
		thr[i].sp := top; thr[i].stopped := 1;
		WHILE gcActive # 0 DO Yield END;
		thr[i].stopped := 2
	END ThreadStopped;

	PROCEDURE ResetHeapLock;
	(* Трап на нити, державшей замок кучи (HandleTrap): отпустить замок и остановленные нити,
	   иначе все остальные нити встанут навсегда. *)
	BEGIN
		IF mtOn & (lockOwner = ThreadReg()) THEN
			IF gcActive # 0 THEN StartWorld END;
			lockDepth := 0; lockOwner := 0; heapLock := 0
		END
	END ResetHeapLock;

	PROCEDURE StopSelf (i: INTEGER);
	(* Конец выдачи из запаса: отложенный сигнал остановки нить отдаёт сама себе. Обработчик (ThreadStopped) на
	   этот раз видит busy = FALSE и останавливает нить; если сборка уже кончилась, он ничего не делает. *)
		VAR ok: BOOLEAN;
	BEGIN
		thr[i].pending := FALSE;
		ok := hookSignal(thr[i].tcb)
	END StopSelf;

	PROCEDURE^ NewBlockFit (size: INTEGER; erase: BOOLEAN): Block;

	PROCEDURE TlabTake (i: INTEGER; OUT sz: INTEGER): Block;
	(* Новый запас нити i, не стёртый: готовый свободный блок размера sz (tlabSize, а при дроблении кучи — вдвое,
	   вчетверо меньше, до tlabMin, чтобы живые объекты, рассыпанные по куче, не заставляли её расти из-за
	   непрерывных 64 КБ); NIL — готового блока нет совсем. Pre: замок взят этой нитью. Старый хвост возвращается
	   куче до выделения: сборка не должна видеть его сырым. *)
		VAR b: Block;
	BEGIN
		CloseTlab(i);
		sz := tlabSize;
		REPEAT
			b := NewBlockFit(sz - 4, FALSE);
			IF b = NIL THEN sz := sz DIV 2 END
		UNTIL (b # NIL) OR (sz < tlabMin);
		RETURN b
	END TlabTake;

	PROCEDURE TlabBlock (i, tsize: INTEGER): Block;
	(* Новый запас нити i и блок tsize из него, всё под замком (вложенный NEW); NIL — памяти на запас нет
	   (вызывающий выделяет поштучно). Запас стирается целиком, поэтому блоки из него нулевые. Готового блока нет —
	   NewBlock: сборка и рост кучи. *)
		VAR b: Block; sz: INTEGER;
	BEGIN
		b := TlabTake(i, sz);
		IF b # NIL THEN Erase(S.ADR(b.last), (sz - 4 + 3) DIV 4)
		ELSE sz := tlabSize; b := NewBlock(sz - 4)
		END;
		IF b = NIL THEN RETURN NIL END;
		thr[i].cur := S.VAL(S.ADDRESS, b) + tsize; thr[i].end := S.VAL(S.ADDRESS, b) + sz;
		INC(thr[i].cnt);
		RETURN b
	END TlabBlock;


	(* --------------------- NEW implementation (portable) -------------------- *)

	PROCEDURE^ NewRecMT (typ: INTEGER): INTEGER;

	PROCEDURE NewRec* (typ: INTEGER): INTEGER;	(* implementation of NEW(ptr) *)
		VAR size: INTEGER; b: Block; tag: Type; l: FList;
	BEGIN
		IF mtOn THEN RETURN NewRecMT(typ) END;	(* многонитевой режим: отдельная процедура, горячий путь без режима не тронут *)
		IF threadCheck & (ThreadReg() # mainThread) THEN HALT(foreignThread) END;	(* до кучи: нить не главная — трап, а не порча *)
		IF ODD(typ) THEN	(* record contains interface pointers *)
			tag := S.VAL(Type, typ - 1);
			b := NewBlock(tag.size);
			IF b = NIL THEN RETURN 0 END;
			b.tag := tag;
			l := S.VAL(FList, S.ADR(b.last));	(* anchor new object! *)
			l := S.VAL(FList, NewRec(S.TYP(FList)));	(* NEW(l) *)
			l.blk := b; l.iptr := TRUE; l.next := finalizers; finalizers := l;
			RETURN S.ADR(b.last)
		ELSE
			tag := S.VAL(Type, typ);
			b := NewBlock(tag.size);
			IF b = NIL THEN RETURN 0 END;
			b.tag := tag; S.GET(typ - 4, size);
			IF size # 0 THEN	(* record uses a finalizer *)
				l := S.VAL(FList, S.ADR(b.last));	(* anchor new object! *)
				l := S.VAL(FList, NewRec(S.TYP(FList)));	(* NEW(l) *)
				l.blk := b; l.next := finalizers; finalizers := l
			END;
			RETURN S.ADR(b.last)
		END
	END NewRec;

	PROCEDURE NewRecMT (typ: S.ADDRESS): S.ADDRESS;	(* NEW(ptr) при включённом многонитевом режиме *)
		VAR size, tsize, i, sz: INTEGER; b: Block; tag: Type; l: FList; res, me, cur, nxt: S.ADDRESS; small: BOOLEAN;
	BEGIN
		(* Быстрый путь: запись без финализатора и интерфейсных указателей, небольшая, нить в реестре. Выдача из запаса
		   нити без замка и без вызовов: сдвиг cur. busy закрывает окно между выдачей и записью тега (сигнал остановки
		   в нём откладывается). Главная нить при готовых финализаторах идёт под замок: они зовутся там. *)
		small := FALSE; i := -1; tsize := 0;
		IF ~ODD(typ) THEN
			tag := S.VAL(Type, typ);
			IF tag.size < tlabMaxObj - 32 THEN
				tsize := (tag.size + 19) DIV 16 * 16;
				S.GET(typ - 4, size);
				IF size = 0 THEN
					me := ThreadReg(); i := MyIndex(me);
					IF (i >= 0) & ((i > 0) OR (hotFinalizers = NIL)) THEN
						small := TRUE;
						thr[i].busy := TRUE;
						cur := thr[i].cur; nxt := cur + tsize;
						IF (nxt <= thr[i].end) & (thr[i].end - nxt # 16) THEN
							thr[i].cur := nxt; INC(thr[i].cnt);
							b := S.VAL(Block, cur); b.tag := tag;
							res := S.ADR(b.last);	(* адрес объекта — в локальной: с блоком (b) сборщик объект не найдёт (strictStackSweep) *)
							thr[i].busy := FALSE;
							IF thr[i].pending THEN StopSelf(i) END;
							RETURN res
						END;
						thr[i].busy := FALSE;
						IF thr[i].pending THEN StopSelf(i) END
					END
				END
			END
		END;
		EnterHeap;	(* замок кучи; нить вне реестра — трап *)
		res := 0;
		IF small & (lockDepth = 1) THEN	(* новый запас: под замком только выдача блока, стирает его сама нить *)
			b := TlabTake(i, sz);
			IF b # NIL THEN
				thr[i].busy := TRUE;	(* блок ещё сырой: до конца выдачи сборка нить не остановит *)
				Unlock;
				Erase(S.ADR(b.last), (sz - 4 + 3) DIV 4);
				thr[i].cur := S.VAL(S.ADDRESS, b) + tsize; thr[i].end := S.VAL(S.ADDRESS, b) + sz;
				INC(thr[i].cnt);
				b.tag := tag;
				res := S.ADR(b.last);
				thr[i].busy := FALSE;
				IF thr[i].pending THEN StopSelf(i) END;
				RETURN res
			END
		END;
		IF ODD(typ) THEN	(* record contains interface pointers *)
			tag := S.VAL(Type, typ - 1);
			b := NewBlock(tag.size);
			IF b # NIL THEN
				b.tag := tag;
				l := S.VAL(FList, S.ADR(b.last));	(* anchor new object! *)
				l := S.VAL(FList, NewRec(S.TYP(FList)));	(* NEW(l) *)
				l.blk := b; l.iptr := TRUE; l.next := finalizers; finalizers := l;
				res := S.ADR(b.last)
			END
		ELSE
			tag := S.VAL(Type, typ);
			IF small THEN b := TlabBlock(i, tsize) ELSE b := NIL END;	(* запас кончился: новый, под замком *)
			IF b = NIL THEN b := NewBlock(tag.size) END;
			IF b # NIL THEN
				b.tag := tag; S.GET(typ - 4, size);
				IF size # 0 THEN	(* record uses a finalizer *)
					l := S.VAL(FList, S.ADR(b.last));	(* anchor new object! *)
					l := S.VAL(FList, NewRec(S.TYP(FList)));	(* NEW(l) *)
					l.blk := b; l.next := finalizers; finalizers := l
				END;
				res := S.ADR(b.last)
			END
		END;
		Unlock;
		RETURN res
	END NewRecMT;

	PROCEDURE NewArrMT (eltyp, size, headSize: INTEGER; fin: BOOLEAN): S.ADDRESS;
	(* NEW(ptr, ...) при включённом многонитевом режиме: eltyp — описатель элемента, size — размер данных с заголовком.
	   Быстрый путь — как у NewRecMT, для массива без финализатора. *)
		VAR b: Block; t: Type; l: FList; res, me, cur, nxt: S.ADDRESS; tsize, i, sz: INTEGER; small: BOOLEAN;
	BEGIN
		t := S.VAL(Type, eltyp);
		small := FALSE; i := -1; tsize := 0;
		IF ~fin & (size < tlabMaxObj - 32) THEN
			tsize := (size + 19) DIV 16 * 16;
			me := ThreadReg(); i := MyIndex(me);
			IF (i >= 0) & ((i > 0) OR (hotFinalizers = NIL)) THEN
				small := TRUE;
				thr[i].busy := TRUE;
				cur := thr[i].cur; nxt := cur + tsize;
				IF (nxt <= thr[i].end) & (thr[i].end - nxt # 16) THEN
					thr[i].cur := nxt; INC(thr[i].cnt);
					b := S.VAL(Block, cur);
					b.tag := S.VAL(Type, eltyp + 2);	(* tag + array mark *)
					b.last := S.ADR(b.last) + size - t.size;	(* pointer to last elem *)
					b.first := S.ADR(b.last) + headSize;	(* pointer to first elem *)
					res := S.ADR(b.last);	(* см. NewRecMT: сборщик находит объект по его адресу, а не по адресу блока *)
					thr[i].busy := FALSE;
					IF thr[i].pending THEN StopSelf(i) END;
					RETURN res
				END;
				thr[i].busy := FALSE;
				IF thr[i].pending THEN StopSelf(i) END
			END
		END;
		EnterHeap;	(* замок кучи; нить вне реестра — трап *)
		res := 0;
		IF small & (lockDepth = 1) THEN	(* новый запас: см. NewRecMT *)
			b := TlabTake(i, sz);
			IF b # NIL THEN
				thr[i].busy := TRUE;
				Unlock;
				Erase(S.ADR(b.last), (sz - 4 + 3) DIV 4);
				thr[i].cur := S.VAL(S.ADDRESS, b) + tsize; thr[i].end := S.VAL(S.ADDRESS, b) + sz;
				INC(thr[i].cnt);
				b.tag := S.VAL(Type, eltyp + 2);	(* tag + array mark *)
				b.last := S.ADR(b.last) + size - t.size;	(* pointer to last elem *)
				b.first := S.ADR(b.last) + headSize;	(* pointer to first elem *)
				res := S.ADR(b.last);
				thr[i].busy := FALSE;
				IF thr[i].pending THEN StopSelf(i) END;
				RETURN res
			END
		END;
		IF small THEN b := TlabBlock(i, tsize) ELSE b := NIL END;
		IF b = NIL THEN b := NewBlock(size) END;
		IF b # NIL THEN
			b.tag := S.VAL(Type, eltyp + 2);	(* tag + array mark *)
			b.last := S.ADR(b.last) + size - t.size;	(* pointer to last elem *)
			b.first := S.ADR(b.last) + headSize;	(* pointer to first elem *)
			IF fin THEN
				l := S.VAL(FList, S.ADR(b.last));	(* anchor new object! *)
				l := S.VAL(FList, NewRec(S.TYP(FList)));	(* NEW(l) *)
				l.blk := b; l.aiptr := TRUE; l.next := finalizers; finalizers := l
			END;
			res := S.ADR(b.last)
		END;
		Unlock;
		RETURN res
	END NewArrMT;

	PROCEDURE NewArr* (eltyp, nofelem, nofdim: INTEGER): INTEGER;	(* impl. of NEW(ptr, dim0, dim1, ...) *)
		VAR b: Block; size, headSize: INTEGER; t: Type; fin: BOOLEAN; l: FList;
	BEGIN
		IF threadCheck & (ThreadReg() # mainThread) & ~mtOn THEN HALT(foreignThread) END;	(* до кучи: нить не главная — трап, а не порча *)
		IF (nofdim < 0) OR (nofdim > (MAX(INTEGER) - 12) DIV 4) THEN RETURN 0 END;
		headSize := 4 * nofdim + 12; 
		fin := FALSE;
		CASE eltyp OF
		| -1: eltyp := S.ADR(IntPtrType); fin := TRUE
		| 0: eltyp := S.ADR(PtrType)
		| 1: eltyp := S.ADR(Char8Type)
		| 2: eltyp := S.ADR(Int16Type)
		| 3: eltyp := S.ADR(Int8Type)
		| 4: eltyp := S.ADR(Int32Type)
		| 5: eltyp := S.ADR(BoolType)
		| 6: eltyp := S.ADR(SetType)
		| 7: eltyp := S.ADR(Real32Type)
		| 8: eltyp := S.ADR(Real64Type)
		| 9: eltyp := S.ADR(Char16Type)
		| 10: eltyp := S.ADR(Int64Type)
		| 11: eltyp := S.ADR(ProcType)
		| 12: eltyp := S.ADR(UPtrType)
		ELSE	(* eltyp is desc *)
			IF ODD(eltyp) THEN DEC(eltyp); fin := TRUE END
		END;
		t := S.VAL(Type, eltyp);
		ASSERT(t.size > 0, 100);
		IF (nofelem < 0) OR (nofelem > (MAX(INTEGER) - headSize) DIV t.size) THEN RETURN 0 END;
		size := headSize + nofelem * t.size;
		IF mtOn THEN RETURN NewArrMT(eltyp, size, headSize, fin) END;	(* многонитевой режим: отдельная процедура *)
		b := NewBlock(size);
		IF b = NIL THEN RETURN 0 END;
		b.tag := S.VAL(Type, eltyp + 2);	(* tag + array mark *)
		b.last := S.ADR(b.last) + size - t.size;	(* pointer to last elem *)
		b.first := S.ADR(b.last) + headSize;	(* pointer to first elem *)
		IF fin THEN
			l := S.VAL(FList, S.ADR(b.last));	(* anchor new object! *)
			l := S.VAL(FList, NewRec(S.TYP(FList)));	(* NEW(l) *)
			l.blk := b; l.aiptr := TRUE; l.next := finalizers; finalizers := l
		END;
		RETURN S.ADR(b.last)
	END NewArr;


	(* -------------------- handler installation (portable) --------------------- *)

	PROCEDURE ThisFinObj* (VAR id: Identifier): ANYPTR;
		VAR l: FList;
	BEGIN
		ASSERT(id.typ # 0, 100);
		l := finalizers;
		WHILE l # NIL DO
			IF S.VAL(INTEGER, l.blk.tag) = id.typ THEN
				id.obj := S.VAL(ANYPTR, S.ADR(l.blk.last));
				IF id.Identified() THEN RETURN id.obj END
			END;
			l := l.next
		END;
		RETURN NIL
	END ThisFinObj;

	PROCEDURE InstallReducer* (r: Reducer);
	BEGIN
		r.next := reducers; reducers := r
	END InstallReducer;

	PROCEDURE InstallTrapViewer* (h: Handler);
	BEGIN
		trapViewer := h
	END InstallTrapViewer;

	PROCEDURE InstallTrapChecker* (h: Handler);
	BEGIN
		trapChecker := h
	END InstallTrapChecker;

	PROCEDURE PushTrapCleaner* (c: TrapCleaner);
		VAR t: TrapCleaner;
	BEGIN
		t := trapStack; WHILE (t # NIL) & (t # c) DO t := t.next END;
		ASSERT(t = NIL, 20);
		c.next := trapStack; trapStack := c
	END PushTrapCleaner;

	PROCEDURE PopTrapCleaner* (c: TrapCleaner);
		VAR t: TrapCleaner;
	BEGIN
		t := NIL;
		WHILE (trapStack # NIL) & (t # c) DO
			t := trapStack; trapStack := trapStack.next
		END
	END PopTrapCleaner;

	PROCEDURE InstallCleaner* (p: Command);
		VAR c: CList;
	BEGIN
		c := S.VAL(CList, NewRec(S.TYP(CList)));	(* NEW(c) *)
		c.do := p; c.trapped := FALSE; c.next := cleaners; cleaners := c
	END InstallCleaner;

	PROCEDURE RemoveCleaner* (p: Command);
		VAR c0, c: CList;
	BEGIN
		c := cleaners; c0 := NIL;
		WHILE (c # NIL) & (c.do # p) DO c0 := c; c := c.next END;
		IF c # NIL THEN
			IF c0 = NIL THEN cleaners := cleaners.next ELSE c0.next := c.next END
		END
	END RemoveCleaner;

	PROCEDURE Cleanup*;
	(** Только на главной нити: на рабочей нити (многонитевой режим) ничего не делает. *)
		VAR c, c0: CList;
	BEGIN
		IF mtOn & (ThreadReg() # mainThread) THEN RETURN END;
		c := cleaners; c0 := NIL;
		WHILE c # NIL DO
			IF ~c.trapped THEN
				c.trapped := TRUE; c.do; c.trapped := FALSE; c0 := c
			ELSE
				IF c0 = NIL THEN cleaners := cleaners.next
				ELSE c0.next := c.next
				END
			END;
			c := c.next
		END
	END Cleanup;

	(* -------------------- meta information (portable) --------------------- *)

	PROCEDURE (h: LoaderHook) ThisMod* (IN name: ARRAY OF CHAR): Module, NEW, ABSTRACT;

	PROCEDURE AddUnloadGuard* (g: UnloadGuard);
	(** Сторож выгрузки: UnloadMod спрашивает каждого, живы ли объекты типов модуля (ADR 0110). Пред: мест 8 — 20. *)
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nGuards) & (guards[i] # g) DO INC(i) END;
		IF i = nGuards THEN ASSERT(nGuards < LEN(guards), 20); guards[nGuards] := g; INC(nGuards) END
	END AddUnloadGuard;

	PROCEDURE RemoveUnloadGuard* (g: UnloadGuard);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nGuards) & (guards[i] # g) DO INC(i) END;
		IF i < nGuards THEN DEC(nGuards); guards[i] := guards[nGuards]; guards[nGuards] := NIL END
	END RemoveUnloadGuard;

	PROCEDURE Guarded (mod: Module): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nGuards) & ~guards[i](mod, FALSE) DO INC(i) END;
		RETURN i < nGuards
	END Guarded;

	PROCEDURE DescGuarded (mod: Module): BOOLEAN;
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nGuards) & ~guards[i](mod, TRUE) DO INC(i) END;
		RETURN i < nGuards
	END DescGuarded;

	PROCEDURE SetLoaderHook*(h: LoaderHook);
	BEGIN
		loader := h
	END SetLoaderHook;
	
	PROCEDURE^ Try* (h: TryHandler; a, b, c: INTEGER);	(* COMPILER DEPENDENT *)

	PROCEDURE InitModule (mod: Module);	(* initialize linked modules *)
		VAR body: Command;
	BEGIN
		IF ~(dyn IN mod.opts) & (mod.next # NIL) & ~(init IN mod.next.opts) THEN InitModule(mod.next) END;
		IF ~(init IN mod.opts) THEN
			body := S.VAL(Command, mod.code);
			INCL(mod.opts, init);
			actual := mod;
			IF platform # NIL THEN platform.InitModule(mod) END;
			(*
			IF debug THEN
				log.String("BEGIN "); log.String(LONG(mod.name)); log.String(' ')
			END;
			*)
			body(); actual := NIL
		ELSIF debug THEN
			log.String("Noinit"); log.Ln
		END
	END InitModule;

	PROCEDURE ModLive* (m: Module): BOOLEAN;
	(** m — загруженный модуль (refcnt >= 0). m не разыменуется, пока не найден в modList: блок описателей
		выгруженного модуля после сборки освобождается (ADR 0110), держатели Module вне кучи спрашивают здесь (ADR 0112). *)
		VAR p: Module;
	BEGIN
		p := modList; WHILE (p # NIL) & (p # m) DO p := p.next END;
		RETURN (p # NIL) & (p.refcnt >= 0)
	END ModLive;

	PROCEDURE TypeLive* (t: Type): BOOLEAN;
	(** Модуль описателя t загружен. t в блоке описателей динамического модуля — по записи блока, без разыменования
		освобождённого; вне блоков — модуль статический, его описатели не освобождаются (ADR 0112). *)
		VAR i: INTEGER; a, d: S.ADDRESS; m: Module;
	BEGIN
		IF t = NIL THEN RETURN FALSE END;
		a := S.VAL(S.ADDRESS, t);
		i := 0; WHILE (i < nDescs) & ~((descs[i].adr # 0) & (descs[i].adr <= a) & (a < descs[i].adr + descs[i].size)) DO INC(i) END;
		IF i < nDescs THEN
			IF descs[i].dead THEN RETURN FALSE END;
			d := descs[i].adr; m := S.VAL(Module, d)	(* adr — INTEGER: расширить до адреса, не переосмыслить *)
		ELSE m := t.mod
		END;
		RETURN (m # NIL) & (m.refcnt >= 0)
	END TypeLive;

	PROCEDURE DescRange* (m: Module; OUT adr: S.ADDRESS; OUT size: INTEGER);
	(** Блок описателей (запись Module и описатели типов) загруженного динамического модуля m: адрес и размер; size = 0 —
		блока нет в таблице (модуль статический или таблица полна). m не разыменуется. Горячая замена ищет по диапазону
		ссылки на описатели прежнего модуля (ADR 0113). *)
		VAR i: INTEGER;
	BEGIN
		adr := 0; size := 0; i := FindDesc(m);
		IF i >= 0 THEN adr := descs[i].adr; size := descs[i].size END
	END DescRange;

	PROCEDURE ThisLoadedMod* (IN name: ARRAY OF CHAR): Module;
	(** loaded modules only *)
		VAR res: INTEGER; n: Utf8Name; m: Module;
	BEGIN
		m := modList;
		StringToUtf8(name, n, res); ASSERT(res = 0);
		loadres := done;
		WHILE (m # NIL) & ((m.name # n) OR (m.refcnt < 0)) DO m := m.next END;
		IF (m # NIL) & ~(init IN m.opts) THEN InitModule(m) END;
		IF m = NIL THEN loadres := moduleNotFound END;
		(*
		IF debug THEN
			log.String('Module '); log.String(SHORT(name)); 
			IF m = NIL THEN log.String(' NOT yet') ELSE log.String(' already') END;
			log.String(' loaded'); log.String(0AX);
		END;
		*)
		RETURN m
	END ThisLoadedMod;

	PROCEDURE ThisMod* (IN name: ARRAY OF CHAR): Module;
	BEGIN
		IF loader # NIL THEN
			loader.res := done;
			(*
			IF debug THEN log.String('Loading '); log.String(SHORT(name)); log.String(0AX); END;
			*)
			RETURN loader.ThisMod(name)
		ELSE
			RETURN ThisLoadedMod(name)
		END
	END ThisMod;

	PROCEDURE LoadMod* (IN name: ARRAY OF CHAR);
		VAR _: Module;
	BEGIN
		_ := ThisMod(name)
	END LoadMod;

	PROCEDURE GetLoaderResult* (OUT res: INTEGER; OUT importing, imported, object: ARRAY OF CHAR);
	BEGIN
		IF loader # NIL THEN
			res := loader.res;
			importing := loader.importing$;
			imported := loader.imported$;
			object := loader.object$
		ELSE
			res := loadres;
			importing := "";
			imported := "";
			object := ""
		END
	END GetLoaderResult;

	PROCEDURE ThisObject* (mod: Module; IN name: ARRAY OF CHAR): Object;
		VAR l, r, m, res: INTEGER; p: StrPtr; n: Utf8Name;
	BEGIN
		StringToUtf8(name, n, res); ASSERT(res = 0);
		l := 0; r := mod.export.num;
		WHILE l < r DO	(* binary search *)
			m := (l + r) DIV 2;
			p := S.VAL(StrPtr, S.ADR(mod.names[mod.export.obj[m].id DIV 256]));
			IF p^ = n THEN RETURN S.VAL(Object, S.ADR(mod.export.obj[m])) END;
			IF p^ < n THEN l := m + 1 ELSE r := m END
		END;
		RETURN NIL
	END ThisObject;

	PROCEDURE ThisDesc* (mod: Module; fprint: INTEGER): Object;
		VAR i, n: INTEGER;
	BEGIN
		i := 0; n := mod.export.num;
		WHILE (i < n) & (mod.export.obj[i].id DIV 256 = 0) DO 
			IF mod.export.obj[i].offs = fprint THEN RETURN S.VAL(Object, S.ADR(mod.export.obj[i])) END;
			INC(i)
		END;
		RETURN NIL
	END ThisDesc;

	PROCEDURE ThisField* (rec: Type; IN name: ARRAY OF CHAR): Object;
		VAR n, res: INTEGER; p: StrPtr; obj: Object; m: Module; nn: Utf8Name;
	BEGIN
		StringToUtf8(name, nn, res); ASSERT(res = 0);
		m := rec.mod;
		obj := S.VAL(Object, S.ADR(rec.fields.obj[0])); n := rec.fields.num;
		WHILE n > 0 DO
			p := S.VAL(StrPtr, S.ADR(m.names[obj.id DIV 256]));
			IF p^ = nn THEN RETURN obj END;
			DEC(n); INC(S.VAL(INTEGER, obj), 16)
		END;
		RETURN NIL
	END ThisField;

	PROCEDURE ThisCommand* (mod: Module; IN name: ARRAY OF CHAR): Command;
		VAR x: Object; sig: Signature;
	BEGIN
		x := ThisObject(mod, name);
		IF (x # NIL) & (x.id MOD 16 = mProc) THEN
			sig := S.VAL(Signature, x.struct);
			IF (sig.retStruct = NIL) & (sig.num = 0) THEN RETURN S.VAL(Command, mod.procBase + x.offs) END
		END;
		RETURN NIL
	END ThisCommand;

	PROCEDURE ThisType* (mod: Module; IN name: ARRAY OF CHAR): Type;
		VAR x: Object;
	BEGIN
		x := ThisObject(mod, name);
		IF (x # NIL) & (x.id MOD 16 = mTyp) & (S.VAL(INTEGER, x.struct) DIV 256 # 0) THEN
			RETURN x.struct
		ELSE
			RETURN NIL
		END
	END ThisType;

	PROCEDURE TypeOf* (IN rec: ANYREC): Type;
	BEGIN
		RETURN S.VAL(Type, S.TYP(rec))
	END TypeOf;

	PROCEDURE LevelOf* (t: Type): SHORTINT;
	BEGIN
		RETURN SHORT(t.id DIV 16 MOD 16)
	END LevelOf;

	PROCEDURE NewObj* (VAR o: S.PTR; t: Type);
		VAR i: INTEGER;
	BEGIN
		IF t.size = -1 THEN o := NIL
		ELSE
			i := 0; WHILE t.ptroffs[i] >= 0 DO INC(i) END;
			IF t.ptroffs[i+1] >= 0 THEN INC(S.VAL(INTEGER, t)) END;	(* with interface pointers *)
			o := S.VAL(S.PTR, NewRec(S.VAL(INTEGER, t)))	(* generic NEW *)
		END
	END NewObj;

	PROCEDURE GetModName* (mod: Module; OUT name: Name);
		VAR res: INTEGER;
	BEGIN
		Utf8ToString(mod.name, name, res); ASSERT(res = 0)
	END GetModName;

	PROCEDURE GetObjName* (mod: Module; obj: Object; OUT name: Name);
		VAR p: StrPtr; res: INTEGER;
	BEGIN
		p := S.VAL(StrPtr, S.ADR(mod.names[obj.id DIV 256]));
		Utf8ToString(p^$, name, res); ASSERT(res = 0)
	END GetObjName;

	PROCEDURE GetTypeName* (t: Type; OUT name: Name);
		VAR p: StrPtr; res: INTEGER;
	BEGIN
		p := S.VAL(StrPtr, S.ADR(t.mod.names[t.id DIV 256]));
		Utf8ToString(p^$, name, res); ASSERT(res = 0)
	END GetTypeName;

	PROCEDURE RegisterMod* (mod: Module);
		VAR i: INTEGER;
	BEGIN
		mod.next := modList; modList := mod; 
		(*
		IF debug THEN
			log.String('Registering '); log.String(LONG(mod.name)); log.String(0AX)
		END;
		*)
		mod.refcnt := 0; INCL(mod.opts, dyn); i := 0;
		WHILE i < mod.nofimps DO
			IF mod.imports[i] # NIL THEN INC(mod.imports[i].refcnt) END;
			INC(i)
		END;
		platform.GetLoadTime(mod.loadTime);
		IF ~(init IN mod.opts) THEN InitModule(mod) END
	END RegisterMod;

	PROCEDURE^ Collect*;
	PROCEDURE^ StackUsesModule (mod: Module): BOOLEAN;

	PROCEDURE PinMod* (IN name, why: ARRAY OF CHAR);
	(** Модуль name нельзя выгрузить: он поставил в чужом модуле хук, который без него не работает системе (загрузчик,
		оболочка хоста, каталоги файлов и шрифтов), и снять хук в CLOSE нельзя. UnloadMod отказывает с сообщением, CLOSE
		не зовёт. Звать из тела модуля; why — что именно висит. Пред: мест 64 — 21; имя в UTF-8 помещается — 20. ADR 0119. *)
		VAR i, j, res: INTEGER; n: Utf8Name;
	BEGIN
		StringToUtf8(name, n, res); ASSERT(res = 0, 20);
		i := 0; WHILE (i < nPins) & (pinMod[i] # n) DO INC(i) END;
		IF i = nPins THEN ASSERT(nPins < LEN(pinMod), 21); pinMod[i] := n; INC(nPins) END;
		j := 0; WHILE (j < LEN(pinWhy[i]) - 1) & (why[j] # 0X) DO pinWhy[i][j] := why[j]; INC(j) END;
		pinWhy[i][j] := 0X
	END PinMod;

	PROCEDURE PinReason* (mod: Module; OUT why: ARRAY OF CHAR): BOOLEAN;
	(** Модуль закреплён (PinMod): причина. ADR 0119. *)
		VAR i, j: INTEGER;
	BEGIN
		i := 0; WHILE (i < nPins) & (pinMod[i] # mod.name) DO INC(i) END;
		why := "";
		IF i < nPins THEN
			j := 0; WHILE (j < LEN(why) - 1) & (pinWhy[i][j] # 0X) DO why[j] := pinWhy[i][j]; INC(j) END;
			why[j] := 0X
		END;
		RETURN i < nPins
	END PinReason;

	PROCEDURE AddUnloadHook* (h: UnloadHook);
	(** Хук выгрузки: UnloadMod зовёт h(mod) после CLOSE модуля mod, пока его код и описатели на месте. Пред: мест 8 — 20.
		Снимать в CLOSE модуля хука (RemoveUnloadHook). ADR 0163. *)
		VAR i: INTEGER;
	BEGIN
		ASSERT(h # NIL, 21);
		i := 0; WHILE (i < nUnloadHooks) & (unloadHooks[i] # h) DO INC(i) END;
		IF i = nUnloadHooks THEN ASSERT(nUnloadHooks < LEN(unloadHooks), 20); unloadHooks[i] := h; INC(nUnloadHooks) END
	END AddUnloadHook;

	PROCEDURE RemoveUnloadHook* (h: UnloadHook);
		VAR i: INTEGER;
	BEGIN
		i := 0; WHILE (i < nUnloadHooks) & (unloadHooks[i] # h) DO INC(i) END;
		IF i < nUnloadHooks THEN
			DEC(nUnloadHooks);
			WHILE i < nUnloadHooks DO unloadHooks[i] := unloadHooks[i + 1]; INC(i) END;
			unloadHooks[nUnloadHooks] := NIL
		END
	END RemoveUnloadHook;

	PROCEDURE UnloadMod* (mod: Module);
		VAR why: ARRAY 160 OF CHAR; i: INTEGER; t: Command;
	BEGIN
		IF mod.refcnt = 0 THEN
			(* Закреплённый модуль (PinMod, ADR 0119) не выгружается и CLOSE не зовёт: его хук в чужом модуле нечем снять. *)
			IF PinReason(mod, why) THEN
				IF platform # NIL THEN
					platform.String("Kernel.UnloadMod: module is pinned, not unloaded: "); platform.String(why);
					platform.Ln
				END;
				RETURN
			END;
			(* Запрет выгрузки, пока код модуля есть в кадрах любого стека. *)
			IF StackUsesModule(mod) THEN
				IF platform # NIL THEN
					platform.String("Kernel.UnloadMod: module is still used by a stack, not unloaded");
					platform.Ln
				END;
				RETURN
			END;
			(* Запрет выгрузки, пока живы объекты типов модуля (сторожа, ADR 0110: ячейки акторов вида). *)
			IF Guarded(mod) THEN
				IF platform # NIL THEN
					platform.String("Kernel.UnloadMod: objects of module types are alive, not unloaded");
					platform.Ln
				END;
				RETURN
			END;
			t := mod.term; mod.term := NIL;
			IF t # NIL THEN t() END;	(* terminate module *)
			(* Повторный опрос сторожей после CLOSE (ADR 0116): регистрация, которую CLOSE не снял (маршрут WebServer
			   и т. п.), дала бы висячий код. Модуль остаётся загруженным (CLOSE отработал, term = NIL). *)
			IF (t # NIL) & Guarded(mod) THEN
				IF platform # NIL THEN
					platform.String("Kernel.UnloadMod: registrations left after CLOSE, not unloaded");
					platform.Ln
				END;
				RETURN
			END;
			(* Очереди снимают записи модуля (ADR 0163): отложенное действие или работа не вызовут освобождённый код. *)
			i := 0; WHILE i < nUnloadHooks DO unloadHooks[i](mod); INC(i) END;
			i := 0;
			WHILE i < mod.nofptrs DO	(* release global pointers *)
				S.PUT(mod.varBase + mod.ptrs[i], 0); INC(i)
			END;
			ReleaseIPtrs(mod);	(* release global interface pointers *)
			Collect;	(* call finalizers *)
			i := 0;
			WHILE i < mod.nofimps DO	(* release imported modules *)
				IF mod.imports[i] # NIL THEN DEC(mod.imports[i].refcnt) END;
				INC(i)
			END;
			mod.refcnt := -1;
			IF FindDesc(mod) >= 0 THEN INC(tombs); EXCL(mod.opts, tombRef) END;
			IF dyn IN mod.opts THEN	(* release memory *)
				(* var *)
					IF mod.dsize # 0 THEN InvalModMem(mod.dsize, mod.data) END;
				(* meta *)
					S.GET(mod.refs - SIZE(INTEGER), i); InvalModMem(i, mod.refs - SIZE(INTEGER));
				(* code *)
					InvalModMem(((mod.csize - 1) DIV 4 + 1) * 4, mod.code)
			END;
			mod.names := NIL; mod.ptrs := NIL; mod.export := NIL; 
			mod.code := 0; mod.data := 0; mod.refs := 0; mod.procBase := 0; 
			mod.varBase := 0
		END
	END UnloadMod;

	(* -------------------- dynamic procedure call  --------------------- *)	(* COMPILER DEPENDENT *)

	PROCEDURE [code] PUSH (p: INTEGER) 050H;	(* push AX *)
	PROCEDURE [code] CALL (a: INTEGER) 0FFH, 0D0H;	(* call AX *)
	PROCEDURE [code] RETI (): LONGINT;
	PROCEDURE [code] RETR (): REAL;

	(*
		type				par
		32 bit scalar	value
		64 bit scalar	low hi
		var scalar		address
		record			address tag
		array			  address size
		open array	   length_N-1 .. length_0
	*)
	
	PROCEDURE Call* (adr: INTEGER; sig: Signature; IN par: ARRAY OF INTEGER; n: INTEGER): LONGINT;
		VAR p, kind, sp, size: INTEGER; typ: Type; r: REAL;
	BEGIN
		p := sig.num;
		WHILE p > 0 DO	(* push parameters from right to left *)
			DEC(p);
			typ := sig.par[p].struct;
			kind := sig.par[p].id MOD 16;
			IF (S.VAL(INTEGER, typ) DIV 256 = 0) OR (typ.id MOD 4 IN {0, 3}) THEN	(* scalar, ANYREC *)
				IF (kind = 10) & ((S.VAL(INTEGER, typ) = 8) OR (S.VAL(INTEGER, typ) = 10)) THEN	(* 64 bit *)
					DEC(n); PUSH(par[n])	(* push hi word *)
				ELSIF S.VAL(INTEGER, typ) = 11 THEN   (* ANYREC *)
					ASSERT(kind # 10); (* not a value par, also checked by compiler *)
					DEC(n); PUSH(par[n]) (* push tag *)
				END;
				DEC(n); PUSH(par[n])	(* push value/address *)
			ELSIF typ.id MOD 4 = 1 THEN	(* record *)
				IF kind # 10 THEN	(* var par *)
					DEC(n); PUSH(par[n]);	(* push tag *)
					DEC(n); PUSH(par[n])	(* push address *)
				ELSE
					DEC(n, 2);	(* skip tag *)
					S.GETREG(SP, sp); sp := (sp - typ.size) DIV 4 * 4; S.PUTREG(SP, sp);	(* allocate space *)
					S.MOVE(par[n], sp, typ.size)	(* copy to stack *)
				END
			ELSIF typ.size = 0 THEN	(* open array *)
				size := typ.id DIV 16 MOD 16;	(* number of open dimensions *)
				WHILE size > 0 DO
					DEC(size); DEC(n); PUSH(par[n])	(* push length *)
				END;
				DEC(n); PUSH(par[n])	(* push address *)
			ELSE	(* fix array *)
				IF kind # 10 THEN	(* var par *)
					DEC(n, 2); PUSH(par[n])	(* push address *)
				ELSE
					DEC(n); size := par[n]; DEC(n);
					S.GETREG(SP, sp); sp := (sp - size) DIV 4 * 4; S.PUTREG(SP, sp);	(* allocate space *)
					S.MOVE(par[n], sp, size)	(* copy to stack *)
				END
			END
		END;
		ASSERT(n = 0);
		IF S.VAL(INTEGER, sig.retStruct) = 7 THEN	(* shortreal *)
			CALL(adr);
			RETURN S.VAL(INTEGER, SHORT(RETR()))	(* return value in fpu register *)
		ELSIF S.VAL(INTEGER, sig.retStruct) = 8 THEN	(* real *)
			CALL(adr); r := RETR(); 
			RETURN S.VAL(LONGINT, r)	(* return value in fpu register *)
		ELSE
			CALL(adr);
			RETURN RETI()	(* return value in integer registers *)
		END
	END Call;

	(* -------------------- reference information (portable) --------------------- *)

	PROCEDURE RefCh (VAR ref: INTEGER; OUT ch: SHORTCHAR);
	BEGIN
		S.GET(ref, ch); INC(ref)
	END RefCh;

	PROCEDURE RefNum (VAR ref: INTEGER; OUT x: INTEGER);
		VAR s, n: INTEGER; ch: SHORTCHAR;
	BEGIN
		s := 0; n := 0; RefCh(ref, ch);
		WHILE ORD(ch) >= 128 DO INC(n, ASH(ORD(ch) - 128, s) ); INC(s, 7); RefCh(ref, ch) END;
		x := n + ASH(ORD(ch) MOD 64 - ORD(ch) DIV 64 * 64, s)
	END RefNum;

	PROCEDURE RefName (VAR ref: INTEGER; OUT n: Utf8Name);
		VAR i: INTEGER; ch: SHORTCHAR;
	BEGIN
		i := 0; RefCh(ref, ch);
		WHILE ch # 0X DO n[i] := ch; INC(i); RefCh(ref, ch) END;
		n[i] := 0X
	END RefName;

	PROCEDURE GetRefProc* (VAR ref: INTEGER; OUT adr: INTEGER; OUT name: Utf8Name);
		VAR ch: SHORTCHAR;
	BEGIN
		S.GET(ref, ch);
		WHILE ch >= 0FDX DO	(* skip variables *)
			INC(ref); RefCh(ref, ch);
			IF ch = 10X THEN INC(ref, 4) END;
			RefNum(ref, adr); RefName(ref, name); S.GET(ref, ch)
		END;
		WHILE (ch > 0X) & (ch < 0FCX) DO	(* skip source refs *)
			INC(ref); RefNum(ref, adr); S.GET(ref, ch)
		END;
		IF ch = 0FCX THEN INC(ref); RefNum(ref, adr); RefName(ref, name)
		ELSE adr := 0
		END
	END GetRefProc;
	
	(* A. V. Shiryaev, 2012.11 *)
	PROCEDURE CheckRefVarReadable (ref: INTEGER): BOOLEAN;
		VAR ok: BOOLEAN; ch: SHORTCHAR;
			p: INTEGER; (* address *)

		PROCEDURE Get;
		BEGIN
			IF ok THEN
				IF IsReadable(ref, ref+1) THEN (* S.GET(ref, ch); INC(ref) *) RefCh(ref, ch)
				ELSE ok := FALSE
				END
			END
		END Get;

		PROCEDURE Num;
		BEGIN
			Get; WHILE ok & (ORD(ch) >= 128) DO Get END
		END Num;

		PROCEDURE Name;
		BEGIN
			Get; WHILE ok & (ch # 0X) DO Get END
		END Name;

	BEGIN
		ok := TRUE;
		Get; (* mode *)
		IF ok & (ch >= 0FDX) THEN
			Get; (* form *)
			IF ok & (ch = 10X) THEN
				IF IsReadable(ref, ref + 4) THEN (* desc *)
					S.GET(ref, p); INC(ref, 4);
					ok := IsReadable(p + 2 * 4, p + 3 * 4) (* desc.id *)
				ELSE ok := FALSE
				END
			END;
			Num; Name
		END;
		RETURN ok
	END CheckRefVarReadable;

	PROCEDURE GetRefVar* (VAR ref: INTEGER; OUT mode, form: SHORTCHAR; OUT desc: Type;
																OUT adr: INTEGER; OUT name: Utf8Name);
	BEGIN
		IF CheckRefVarReadable(ref) THEN
			S.GET(ref, mode); desc := NIL;
			IF mode >= 0FDX THEN
				mode := SHORT(CHR(ORD(mode) - 0FCH));
				INC(ref); RefCh(ref, form);
				IF form = 10X THEN
					S.GET(ref, desc); INC(ref, 4); form := SHORT(CHR(16 + desc.id MOD 4))
				END;
				RefNum(ref, adr); RefName(ref, name)
			ELSE
				mode := 0X; form := 0X; adr := 0
			END
		ELSE
			log.String("Kernel.GetRefVar failed! "); log.Hex(ref); log.String('H'); log.Ln;
			mode := 0X; form := 0X; adr := 0
		END
	END GetRefVar;

	PROCEDURE SourcePos* (mod: Module; codePos: INTEGER): INTEGER;
		VAR ref, pos, ad, d: INTEGER; ch: SHORTCHAR; name: Utf8Name;
	BEGIN
		IF mod # NIL THEN	(* mf, 12.02.04 *)
			ref := mod.refs; pos := 0; ad := 0; S.GET(ref, ch);
			WHILE ch # 0X DO
				WHILE (ch > 0X) & (ch < 0FCX) DO	(* srcref: {dAdr,dPos} *)
					INC(ad, ORD(ch)); INC(ref); RefNum(ref, d);
					IF ad > codePos THEN RETURN pos END;
					INC(pos, d); S.GET(ref, ch)
				END;
				IF ch = 0FCX THEN	(* proc: 0FCX,Adr,Name *)
					INC(ref); RefNum(ref, d); RefName(ref, name); S.GET(ref, ch);
					IF (d > codePos) & (pos > 0) THEN RETURN pos END 
				END;
				WHILE ch >= 0FDX DO	(* skip variables: Mode, Form, adr, Name *)
					INC(ref); RefCh(ref, ch);
					IF ch = 10X THEN INC(ref, 4) END;
					RefNum(ref, d); RefName(ref, name); S.GET(ref, ch)
				END
			END;
		END;
		RETURN -1
	END SourcePos;
	
	(* adimetrius, 2020.01, 2021.05 *)

	PROCEDURE GetRefFrameDo (VAR fr: FrameDesc);				(* based on DefaultTrapView *)
		VAR res, end, refs: INTEGER; name: Utf8Name; m: Module;
	BEGIN
		fr.eos := ~platform.InActivationStack(fr.fp);
		IF fr.eos THEN fr.m := ''; fr.p := ''; fr.pos := undefined; fr.sentry := NIL
		ELSE
			m := modList; fr.modpc := fr.pc;
			WHILE (m # NIL) & ((fr.modpc < m.code) OR (fr.modpc >= m.code + m.csize)) DO m := m.next END;
			IF m # NIL THEN
				DEC(fr.modpc, m.code);
				IF m.refcnt >= 0 THEN refs := m.refs;
					REPEAT GetRefProc(refs, end, name) UNTIL (end = 0) OR (fr.modpc < end);
					IF fr.modpc < end THEN Utf8ToString(name, fr.p, res); fr.pos := SourcePos(m, fr.modpc)
					END 
				ELSE fr.pos := unloaded; fr.p := '<unloaded>'
				END;
				Utf8ToString(m.name, fr.m, res)
			ELSE fr.m := ''; fr.p := ''; fr.pos := undefined
			END;
			INC(fr.depth)
		END
	END GetRefFrameDo;
	
	
	(** Initialize fr to hold data for the activation stack determined by pc and fp: fp is the base address of the activation frame, and pc is an address within the instruction that caused activation frame to be created (it can be a CALL instruction, or an arbitrary instruction that caused a signal/trap).
	Attention! pc and fp are not validated! Use at your own risk! *)
	
	PROCEDURE GetThisRefFrame (VAR fr: FrameDesc; pc, fp: S.ADDRESS);
	BEGIN
		fr.sentry := sentry;
		fr.depth := -1;
		fr.pos := undefined;
		fr.pc := pc;
		fr.lo := fp;
		fr.fp := fp;
		GetRefFrameDo(fr)
	END GetThisRefFrame;
	

	(** Used to iterate call stack frames. If P calls Q, and fr holds frame data for Q's activation, then after GetRefFrame(fr) fr will hold data for P's activation frame. If fr is uninitialized, and P calls GetRefFrame(fr), then fr will hold data for P's activation frame. Use GetThisRefFrame to initialize fr with an arbitrary frame. *)
	
	PROCEDURE GetRefFrame (VAR fr: FrameDesc); 	
	BEGIN 
		IF fr.sentry = NIL THEN 
			fr.sentry := sentry; fr.depth := -1; fr.pos := undefined; fr.eos := FALSE;
			S.GETREG(FP, fr.fp); fr.lo := fr.fp;
			S.GET(fr.fp + SIZE(S.ADDRESS), fr.pc); DEC(fr.pc); S.GET(fr.fp, fr.fp)
		ELSIF ~fr.eos THEN
			S.GET(fr.fp + SIZE(S.ADDRESS), fr.pc); DEC(fr.pc); S.GET(fr.fp, fr.fp)
		END;
		GetRefFrameDo(fr)
	END GetRefFrame;
	
	
	(* -------------------- dynamic link libraries --------------------- *)

	PROCEDURE LoadDll* (IN name: ARRAY OF CHAR; VAR ok: BOOLEAN);
	BEGIN 
		platform.LoadDll(name, ok)
	END LoadDll;

	PROCEDURE ThisDllObj* (mode, fprint: INTEGER; IN dll, name: ARRAY OF CHAR): INTEGER;
	BEGIN
		RETURN platform.ThisDllObj(mode, fprint, dll, name)
	END ThisDllObj;

	(* -------------------- garbage collector (portable) --------------------- *)

	PROCEDURE ^ InHeapAddr (p: LONGINT): BOOLEAN;

	PROCEDURE Mark (this: Block);
		VAR father, son: Block; tag: Type; flag, offset, actual: INTEGER;
	BEGIN
		IF ~ODD(S.VAL(INTEGER, this.tag)) THEN
			father := NIL;
			LOOP
				INC(S.VAL(INTEGER, this.tag));
				flag := S.VAL(INTEGER, this.tag) MOD 4;
				tag := S.VAL(Type, S.VAL(INTEGER, this.tag) - flag);
				IF flag >= 2 THEN actual := this.first; this.actual := actual
				ELSE actual := S.ADR(this.last)
				END;
				LOOP
					offset := tag.ptroffs[0];
					IF offset < 0 THEN
						INC(S.VAL(INTEGER, tag), offset + 4);	(* restore tag *)
						IF (flag >= 2) & (actual < this.last) & (offset < -4) THEN	(* next array element *)
							INC(actual, tag.size); this.actual := actual
						ELSE	(* up *)
							this.tag := S.VAL(Type, S.VAL(INTEGER, tag) + flag);
							IF father = NIL THEN RETURN END;
							son := this; this := father;
							flag := S.VAL(INTEGER, this.tag) MOD 4;
							tag := S.VAL(Type, S.VAL(INTEGER, this.tag) - flag);
							offset := tag.ptroffs[0];
							IF flag >= 2 THEN actual := this.actual ELSE actual := S.ADR(this.last) END;
							S.GET(actual + offset, father); S.PUT(actual + offset, S.ADR(son.last));
							INC(S.VAL(INTEGER, tag), 4)
						END
					ELSE
						S.GET(actual + offset, son);
						IF son # NIL THEN
							DEC(S.VAL(INTEGER, son), 4);
							(* Только внутрь кучи: поле может указывать на
							   статическую запись (Kernel.mainStack) или
							   память libc — там нет блока с тегом. *)
							IF InHeapAddr(S.VAL(INTEGER, son)) & ~ODD(S.VAL(INTEGER, son.tag)) THEN	(* down *)
								this.tag := S.VAL(Type, S.VAL(INTEGER, tag) + flag);
								S.PUT(actual + offset, father); father := this; this := son;
								EXIT
							END
						END;
						INC(S.VAL(INTEGER, tag), 4)
					END
				END
			END
		END
	END Mark;

	PROCEDURE MarkGlobals;
	(* InHeapAddr: глобальная переменная может указывать вне кучи
	   (например, Kernel.mainStack — статическая запись), там нет тега. *)
		VAR m: Module; i, p: INTEGER;
	BEGIN
		m := modList;
		WHILE m # NIL DO
			IF m.refcnt >= 0 THEN
				i := 0;
				WHILE i < m.nofptrs DO
					S.GET(m.varBase + m.ptrs[i], p); INC(i);
					IF (p # 0) & InHeapAddr(p) THEN Mark(S.VAL(Block, p - 4)) END
				END
			END;
			m := m.next
		END
	END MarkGlobals;

(*  This is the specification for the code procedure following below:

	PROCEDURE Next (b: Block): Block;	(* next block in same cluster *)
		VAR size: INTEGER;
	BEGIN
		S.GET(S.VAL(INTEGER, b.tag) DIV 4 * 4, size);
		IF ODD(S.VAL(INTEGER, b.tag) DIV 2) THEN INC(size, b.last - S.ADR(b.last)) END;
		RETURN S.VAL(Block, S.VAL(INTEGER, b) + (size + 19) DIV 16 * 16)
	END Next;

*)
	PROCEDURE [code] Next (b: Block): Block	(* next block in same cluster *)
	(*
		MOV	ECX,[EAX]	b.tag
		AND	CL,0FCH	b.tag DIV * 4
		MOV	ECX,[ECX]	size
		TESTB	[EAX],02H	ODD(b.tag DIV 2)
		JE	L1
		ADD	ECX,[EAX,4]	size + b.last
		SUB	ECX,EAX
		SUB	ECX,4	size + b.last - ADR(b.last)
		L1:
		ADD	ECX,19	size + 19
		AND	CL,0F0H	(size + 19) DIV 16 * 16
		ADD	EAX,ECX	b + size
	*)
	08BH, 008H,
	080H, 0E1H, 0FCH,
	08BH, 009H,
	0F6H, 000H, 002H,
	074H, 008H,
	003H, 048H, 004H,
	029H, 0C1H,
	083H, 0E9H, 004H,
	083H, 0C1H, 013H,
	080H, 0E1H, 0F0H,
	001H, 0C8H;

	PROCEDURE CheckCandidates;
	(* pre: nofcand > 0 *)
		VAR i, j, h, p, end: INTEGER; c: Cluster; blk, next: Block;
	BEGIN
		(* sort candidates (shellsort) *)
		h := 1; REPEAT h := h*3 + 1 UNTIL h > nofcand;
		REPEAT h := h DIV 3; i := h;
			WHILE i < nofcand DO p := candidates[i]; j := i;
				WHILE (j >= h) & (candidates[j-h] > p) DO
					candidates[j] := candidates[j-h]; j := j-h
				END;
				candidates[j] := p; INC(i)
			END
		UNTIL h = 1;
		(* sweep *)
		c := root; i := 0;
		WHILE c # NIL DO
			blk := S.VAL(Block, S.VAL(INTEGER, c) + 12);
			end := S.VAL(INTEGER, blk) + (c.size - 12) DIV 16 * 16;
			WHILE candidates[i] < S.VAL(INTEGER, blk) DO
				INC(i);
				IF i = nofcand THEN RETURN END
			END;
			WHILE S.VAL(INTEGER, blk) < end DO
				next := Next(blk);
				IF candidates[i] < S.VAL(INTEGER, next) THEN
					IF (S.VAL(INTEGER, blk.tag) # S.ADR(blk.last))	(* not a free block *)
							& (~strictStackSweep OR (candidates[i] = S.ADR(blk.last))) THEN
						Mark(blk)
					END;
					REPEAT
						INC(i);
						IF i = nofcand THEN RETURN END
					UNTIL candidates[i] >= S.VAL(INTEGER, next)
				END;
				IF (S.VAL(INTEGER, blk.tag) MOD 4 = 0) & (S.VAL(INTEGER, blk.tag) # S.ADR(blk.last))
						& (blk.tag.base[0] = NIL) & (blk.actual > 0) THEN	(* referenced interface record *)
					Mark(blk)
				END;
				blk := next
			END;
			c := c.next
		END
	END CheckCandidates;

	(* -------------------- реестр стеков ---------------------------------- *)

	PROCEDURE StackOf* (adr: S.ADDRESS): Stack;
	(* Запись, в диапазон [lo, hi) которой попадает adr. Если диапазоны
	   пересекаются (номинальный запас главного стека), выбирается самый
	   узкий — так mmap-стек задачи не путается с главным. *)
		VAR s, best: Stack; span, bestSpan: S.ADDRESS;
	BEGIN
		best := NIL; bestSpan := 0; s := stacks;
		WHILE s # NIL DO
			IF (s.lo <= adr) & (adr < s.hi) THEN
				span := s.hi - s.lo;
				IF (best = NIL) OR (span < bestSpan) THEN best := s; bestSpan := span END
			END;
			s := s.next
		END;
		RETURN best
	END StackOf;

	PROCEDURE StackRegistered* (s: Stack): BOOLEAN;
	(** Запись s сейчас в реестре стеков: за O(1), без обхода (StackOf — линейный). *)
	BEGIN
		RETURN (s # NIL) & ((s.prev # NIL) OR (stacks = s))
	END StackRegistered;

	PROCEDURE NewStack (lo, hi: S.ADDRESS; signal: BOOLEAN): Stack;
		VAR s: Stack;
	BEGIN
		s := S.VAL(Stack, NewRec(S.TYP(Stack)));
		s.lo := lo; s.hi := hi; s.sp := hi; s.fp := 0;	(* пустой стек *)
		s.tryContext := 0; s.trapStack := NIL; s.tryCount := 0;
		s.signal := signal; s.main := FALSE;
		s.prev := NIL; s.next := stacks;
		IF stacks # NIL THEN stacks.prev := s END;
		stacks := s;
		RETURN s
	END NewStack;

	PROCEDURE RegisterStack* (lo, hi: S.ADDRESS): Stack;
	(** Зарегистрировать стек [lo, hi) до первого входа. *)
	BEGIN
		IF (hi <= lo) OR (hi - lo > maxStackScan) THEN RETURN NIL END;
		RETURN NewStack(lo, hi, FALSE)
	END RegisterStack;

	PROCEDURE RelinkStack* (s: Stack; lo, hi: S.ADDRESS);
	(** Вернуть в реестр запись s, снятую UnregisterStack, для стека
		[lo, hi): повторный запуск задачи не создаёт запись заново.
		Пред: на стеке никто не исполняется, lo/hi — его границы. *)
	BEGIN
		IF s = NIL THEN RETURN END;
		s.lo := lo; s.hi := hi;
		s.sp := hi; s.fp := 0;
		s.tryContext := 0; s.trapStack := NIL; s.tryCount := 0;
		s.prev := NIL; s.next := stacks;
		IF stacks # NIL THEN stacks.prev := s END;
		stacks := s
	END RelinkStack;

	PROCEDURE RegisterSignalStack* (lo, hi: S.ADDRESS): Stack;
	(** Сигнальный стек (sigaltstack). *)
	BEGIN
		IF (hi <= lo) OR (hi - lo > maxStackScan) THEN RETURN NIL END;
		RETURN NewStack(lo, hi, TRUE)
	END RegisterSignalStack;

	PROCEDURE AllocStack* (size: INTEGER; OUT lo, hi: S.ADDRESS): BOOLEAN;
	(** Память под стек задачи у платформы: mmap + сторожевая страница. *)
	BEGIN
		lo := 0; hi := 0;
		IF (size <= 0) OR (size > maxStackScan) THEN RETURN FALSE END;
		platform.AllocateStackMem(size, lo, hi);
		RETURN lo # 0
	END AllocStack;

	PROCEDURE FreeStack* (lo, hi: S.ADDRESS);
	BEGIN
		IF lo # 0 THEN platform.DeallocateStackMem(lo, hi) END
	END FreeStack;

	PROCEDURE AllocStacks* (size, n: INTEGER; OUT base: S.ADDRESS; OUT step, guard: INTEGER): BOOLEAN;
	(** Пред: n > 0. Пост: TRUE — плита из n стеков по size со сторожевыми страницами
		размером guard (AllocateStackSlab); FALSE — платформа плит не даёт или памяти нет. *)
	BEGIN
		ASSERT(n > 0, 20);
		base := 0; step := 0; guard := platform.PageSize();
		IF (size <= 0) OR (size > maxStackScan) THEN RETURN FALSE END;
		platform.AllocateStackSlab(size, n, base, step);
		RETURN base # 0
	END AllocStacks;

	PROCEDURE UnregisterStack* (s: Stack);
	BEGIN
		IF (s # NIL) & ((s.prev # NIL) OR (stacks = s)) THEN
			IF s.prev = NIL THEN stacks := s.next ELSE s.prev.next := s.next END;
			IF s.next # NIL THEN s.next.prev := s.prev END;
			s.next := NIL; s.prev := NIL
		END
	END UnregisterStack;

	PROCEDURE SwitchSave* (s: Stack);
	(** Сохранить состояние исполнения текущего стека перед переключением.
		s — запись текущего стека; NIL — найти её по указателю стека. *)
		VAR sp, fpp: S.ADDRESS; ar: AdrRef;
	BEGIN
		S.GETREG(SP, sp);
		IF s = NIL THEN s := StackOf(sp) END;
		IF s # NIL THEN
			(* Скан спящего стека идёт от s.sp; сохраняемые переключателем
			   регистры лежат ниже SP на момент вызова. Опускаем границу
			   на запас, чтобы они попали в скан (но не ниже дна стека). *)
			s.sp := sp - switchSaveSlack;
			IF S.VAL(INTEGER, s.sp) < S.VAL(INTEGER, s.lo) THEN s.sp := s.lo END;
			S.GETREG(FP, fpp);
			ar := S.VAL(AdrRef, fpp);
			s.fp := ar.a;
			IF platform # NIL THEN s.tryContext := platform.GetTryContext() END;
			s.trapStack := trapStack;
			s.tryCount := tryCount
		END;
		IF platform # NIL THEN platform.SetTryContext(0) END;
		trapStack := NIL; tryCount := 0
	END SwitchSave;

	PROCEDURE SwitchRestore* (s: Stack);
	(** Восстановить состояние исполнения стека после входа на него.
		s — запись этого стека; NIL — найти её по указателю стека. *)
		VAR sp: S.ADDRESS;
	BEGIN
		IF s = NIL THEN S.GETREG(SP, sp); s := StackOf(sp) END;
		IF s # NIL THEN
			IF platform # NIL THEN platform.SetTryContext(s.tryContext) END;
			trapStack := s.trapStack;
			tryCount := s.tryCount
		ELSE
			IF platform # NIL THEN platform.SetTryContext(0) END;
			trapStack := NIL; tryCount := 0
		END
	END SwitchRestore;

	PROCEDURE UpdateMainStack (sp: S.ADDRESS);
	(* Верх главного стека — самый старший виденный SP. *)
	BEGIN
		IF mainStack # NIL THEN
			IF sp > mainStack.hi THEN mainStack.hi := sp END;
			mainStack.lo := mainStack.hi - maxStackScan
		END
	END UpdateMainStack;

	PROCEDURE^ WordsInModule (s: Stack; from, modLo, modHi: S.ADDRESS): BOOLEAN;

	PROCEDURE FrameInModule (s: Stack; modLo, modHi: S.ADDRESS): BOOLEAN;
	(* Есть ли в цепочке кадров стека s адрес возврата из кода модуля? *)
		VAR fpp, newfp, p: S.ADDRESS; ar: AdrRef; guard: INTEGER; sp0: S.ADDRESS;
			cur, interrupted: Stack; broken: BOOLEAN;
	BEGIN
		S.GETREG(SP, sp0);
		cur := StackOf(sp0);
		IF cur = s THEN
			S.GETREG(FP, fpp)
		ELSIF (cur # NIL) & cur.signal THEN
			interrupted := StackOf(sp);
			IF (interrupted = s) & (fp # 0) THEN fpp := fp ELSE fpp := s.fp END
		ELSE
			fpp := s.fp
		END;
		IF fpp = 0 THEN RETURN FALSE END;
		guard := 0; broken := FALSE;
		WHILE ~broken & (s.lo <= fpp) & (fpp < s.hi) & (guard < 4096) DO
			IF (fpp MOD 4 # 0) OR ~IsReadable(fpp, fpp + 2 * SIZE(S.ADDRESS)) THEN
				broken := TRUE
			ELSE
				ar := S.VAL(AdrRef, fpp + SIZE(S.ADDRESS)); p := ar.a;
				ar := S.VAL(AdrRef, fpp); newfp := ar.a;
				IF (modLo <= p) & (p < modHi) THEN RETURN TRUE END;
				IF newfp <= fpp THEN
					IF newfp # 0 THEN broken := TRUE END;
					fpp := s.hi	(* конец цепочки *)
				ELSE
					fpp := newfp; INC(guard)
				END
			END
		END;
		IF guard >= 4096 THEN broken := TRUE END;
		IF broken THEN RETURN WordsInModule(s, fpp, modLo, modHi) END;
		RETURN FALSE
	END FrameInModule;

	PROCEDURE WordsInModule (s: Stack; from, modLo, modHi: S.ADDRESS): BOOLEAN;
	(* Консервативный скан слов [from, hi): только выше обрыва цепочки FP
	   (кадр C между кадрами CP). *)
		VAR w, p: S.ADDRESS; ar: AdrRef;
	BEGIN
		w := from;
		IF w < s.lo THEN w := s.lo END;
		WHILE w < s.hi - (SIZE(S.ADDRESS) - 1) DO
			IF ~IsReadable(w, w + SIZE(S.ADDRESS)) THEN RETURN FALSE END;
			ar := S.VAL(AdrRef, w); p := ar.a;
			IF (modLo <= p) & (p < modHi) THEN RETURN TRUE END;
			INC(w, 4)
		END;
		RETURN FALSE
	END WordsInModule;

	PROCEDURE StackUsesModule (mod: Module): BOOLEAN;
		VAR s: Stack;
	BEGIN
		s := stacks;
		WHILE s # NIL DO
			IF FrameInModule(s, mod.code, mod.code + mod.csize) THEN RETURN TRUE END;
			s := s.next
		END;
		RETURN FALSE
	END StackUsesModule;

	PROCEDURE UpdateHeapBounds;
	(* Границы кучи один раз на сборку, а не на каждый стек. *)
		VAR c: Cluster;
	BEGIN
		IF root = NIL THEN
			heapMin := 0; heapMax := 0; RETURN
		END;
		heapMin := S.VAL(INTEGER, root); c := root;
		WHILE c.next # NIL DO c := c.next END;
		heapMax := S.VAL(INTEGER, c) + c.size
	END UpdateHeapBounds;

	PROCEDURE ScanStack (lo, hi: S.ADDRESS);
	(* Консервативный скан диапазона стека [lo, hi) с шагом 4. Кандидаты
	   копятся в общем буфере: CheckCandidates обходит ВСЮ кучу, поэтому
	   вызов на каждый стек стоил N_стеков × N_блоков. *)
		VAR sp, p: INTEGER;
	BEGIN
		sp := lo;
		WHILE sp < hi - (SIZE(INTEGER) - 1) DO
			S.GET(sp, p);
			IF (p > heapMin) & (p < heapMax) & (~strictStackSweep OR (p MOD 16 = 0)) THEN
				candidates[nofcand] := p; INC(nofcand);
				IF nofcand = LEN(candidates) - 1 THEN CheckCandidates; nofcand := 0 END
			END;
			INC(sp, 4)
		END
	END ScanStack;

	PROCEDURE MarkLocals (): BOOLEAN;
	(* Скан ВСЕХ зарегистрированных стеков: текущего — от FP до его верха,
	   спящих — от сохранённого указателя стека до верха.
	   Незнакомый стек (обратный вызов из C на чужой нити/стеке) не трапает
	   и не сканируется: границы неизвестны, чтение ниже SP может уйти в
	   незамещенную память. Возвращаем FALSE — сборка отменяется целиком,
	   чтобы не освободить объекты, на которые ссылается этот стек.
	   Многонитевой режим (docs/adr/0064): реестр нитей и реестр стеков читаются вместе.
	   Стек рабочей нити в реестре стеков не лежит: дно у неё из thr[i].base. Остановленная
	   нить сидит на каком-то стеке — главная нить может стоять на стеке задачи, у которого
	   s.sp устарел, — поэтому её стек ищется по записанной вершине (StackOf) и сканируется
	   от неё; такая запись в обходе спящих пропускается. *)
		VAR s, cur, interrupted, st: Stack; fp, base, me: S.ADDRESS; i, k, nc: INTEGER; wk: BOOLEAN;
			covered: ARRAY maxThreads OF Stack;
	BEGIN
		UpdateHeapBounds;
		S.GETREG(FP, fp);
		cur := StackOf(fp);
		wk := FALSE; me := 0; base := 0;
		IF mtOn THEN
			me := ThreadReg(); i := ThreadIndex(me);
			IF i > 0 THEN wk := TRUE; base := thr[i].base END
		END;
		IF wk THEN	(* сборщик — рабочая нить: её стек не в реестре стеков *)
			IF (fp > base) OR (base - fp > maxStackScan) THEN RETURN FALSE END;
			cur := NIL
		ELSIF cur = NIL THEN RETURN FALSE
		END;
		nofcand := 0;
		interrupted := NIL;
		IF wk THEN ScanStack(fp, base)
		ELSIF cur.signal THEN
			(* GC в обработчике трапа: сканируем сигнальный стек и прерванный *)
			ScanStack(fp, cur.hi);
			interrupted := StackOf(sp);
			IF interrupted # NIL THEN ScanStack(sp, interrupted.hi) END
		ELSE
			ScanStack(fp, cur.hi)
		END;
		nc := 0;
		IF mtOn THEN	(* остановленные нити: от вершины, записанной обработчиком; регистры — в кадре сигнала *)
			FOR k := 0 TO nthr - 1 DO
				IF (thr[k].tcb # me) & (thr[k].tcb # 0) THEN
					st := StackOf(thr[k].sp);
					IF st # NIL THEN
						IF st.signal THEN RETURN FALSE END;	(* трап главной нити во время чужой сборки: не разбираем *)
						ScanStack(thr[k].sp, st.hi);
						covered[nc] := st; INC(nc)
					ELSIF (k > 0) & (thr[k].sp # 0) & (thr[k].sp <= thr[k].base) & (thr[k].base - thr[k].sp <= maxStackScan) THEN
						ScanStack(thr[k].sp, thr[k].base)
					ELSE RETURN FALSE
					END
				END
			END
		END;
		s := stacks;
		WHILE s # NIL DO
			IF (s # cur) & (s # interrupted) & (s.sp # 0) & (s.sp < s.hi) THEN
				k := 0;
				WHILE (k < nc) & (covered[k] # s) DO INC(k) END;
				IF k = nc THEN ScanStack(s.sp, s.hi) END
			END;
			s := s.next
		END;
		(* Один полный проход по куче за сборку. Кандидат heapMax не даёт
		   обходу оборваться раньше конца и включает отметку интерфейсных
		   записей (blk.actual > 0) во всех блоках. *)
		candidates[nofcand] := heapMax; INC(nofcand);
		CheckCandidates;
		RETURN TRUE
	END MarkLocals;

	PROCEDURE InHeapAddr (p: LONGINT): BOOLEAN;
	(* p внутри какого-либо кластера кучи? *)
		VAR c: Cluster;
	BEGIN
		c := root;
		WHILE c # NIL DO
			IF (p >= S.VAL(INTEGER, c) + 12) & (p < S.VAL(INTEGER, c) + c.size) THEN RETURN TRUE END;
			c := c.next
		END;
		RETURN FALSE
	END InHeapAddr;

	PROCEDURE ^ Try* (h: TryHandler; a, b, c: INTEGER);

	PROCEDURE MarkFinObj;
		VAR f: FList;
	BEGIN
		wouldFinalize := FALSE;
		f := finalizers;
		WHILE f # NIL DO
			IF ~ODD(S.VAL(INTEGER, f.blk.tag)) THEN wouldFinalize := TRUE END;
			Mark(f.blk);
			f := f.next
		END;
		f := hotFinalizers;
		WHILE f # NIL DO IF ~ODD(S.VAL(INTEGER, f.blk.tag)) THEN wouldFinalize := TRUE END;
			Mark(f.blk);
			f := f.next
		END
	END MarkFinObj;

	PROCEDURE CheckFinalizers;
		VAR f, g, h, k: FList;
	BEGIN
		f := finalizers; g := NIL;
		IF hotFinalizers = NIL THEN k := NIL
		ELSE
			k := hotFinalizers;
			WHILE k.next # NIL DO k := k.next END
		END;
		WHILE f # NIL DO
			h := f; f := f.next;
			IF ~ODD(S.VAL(INTEGER, h.blk.tag)) THEN
				IF g = NIL THEN finalizers := f ELSE g.next := f END;
				IF k = NIL THEN hotFinalizers := h ELSE k.next := h END;
				k := h; h.next := NIL
			ELSE g := h
			END
		END;
		h := hotFinalizers;
		WHILE h # NIL DO Mark(h.blk); h := h.next END
	END CheckFinalizers;

	PROCEDURE ExecFinalizer (a, _, __: INTEGER);
		VAR f: FList; fin: PROCEDURE(this: ANYPTR);
	BEGIN
		f := S.VAL(FList, a);
		IF f.aiptr THEN ArrFinalizer(S.VAL(ANYPTR, S.ADR(f.blk.last)))
		ELSE
			S.GET(S.VAL(INTEGER, f.blk.tag) - 4, fin);	(* method 0 *)
			IF (fin # NIL) & (f.blk.tag.mod.refcnt >= 0) THEN
				fin(S.VAL(ANYPTR, S.ADR(f.blk.last)))
			END;
			IF f.iptr THEN RecFinalizer(S.VAL(ANYPTR, S.ADR(f.blk.last))) END
		END
	END ExecFinalizer;

	PROCEDURE CallFinalizers;
		VAR f: FList;
	BEGIN
		WHILE hotFinalizers # NIL DO
			f := hotFinalizers; hotFinalizers := hotFinalizers.next;
			Try(ExecFinalizer, S.VAL(INTEGER, f), 0, 0)
		END;
		wouldFinalize := FALSE
	END CallFinalizers;

	PROCEDURE Insert (blk: FreeBlock; size: INTEGER);	(* insert block in free list *)
		VAR i: INTEGER;
	BEGIN
		blk.size := size - 4; blk.tag := S.VAL(Type, S.ADR(blk.size));
		i := MIN(N - 1, (blk.size DIV 16));
		blk.next := free[i]; free[i] := blk
	END Insert;

	PROCEDURE ReleaseTombs;
	(* После полной сборки: надгробия, на типы которых не ссылается ни один блок кучи, освобождаются и выходят из modList. *)
		VAR m, prev, next: Module; i: INTEGER;
	BEGIN
		prev := NIL; m := modList;
		WHILE (m # NIL) & (tombs > 0) DO
			next := m.next;
			IF (m.refcnt < 0) & ~(tombRef IN m.opts) & ~DescGuarded(m) & (FindDesc(m) >= 0) THEN
				i := FindDesc(m);
				IF prev = NIL THEN modList := next ELSE prev.next := next END;
				DEC(used, descs[i].size); DEC(tombs);
				platform.DeallocateModMem(descs[i].adr, descs[i].size, TRUE);
				descs[i].dead := TRUE
			ELSE prev := m
			END;
			m := next
		END
	END ReleaseTombs;

	PROCEDURE Sweep (dealloc: BOOLEAN);
		VAR cluster, last, c: Cluster; blk, next: Block; fblk, b, t: FreeBlock; end, i: INTEGER;
	BEGIN
		IF tombs > 0 THEN ClearTombRefs END;
		cluster := root; last := NIL; allocated := 0;
		i := N;
		REPEAT DEC(i); free[i] := sentinel UNTIL i = 0;
		WHILE cluster # NIL DO
			blk := S.VAL(Block, S.VAL(INTEGER, cluster) + 12);
			end := S.VAL(INTEGER, blk) + (cluster.size - 12) DIV 16 * 16;
			fblk := NIL;
			WHILE S.VAL(INTEGER, blk) < end DO
				next := Next(blk);
				IF ODD(S.VAL(INTEGER, blk.tag)) THEN
					IF fblk # NIL THEN
						Insert(fblk, S.VAL(INTEGER, blk) - S.VAL(INTEGER, fblk));
						fblk := NIL
					END;
					DEC(S.VAL(INTEGER, blk.tag));	(* unmark *)
					IF tombs > 0 THEN TombRef(S.VAL(S.ADDRESS, blk.tag)) END;
					INC(allocated, S.VAL(INTEGER, next) - S.VAL(INTEGER, blk))
				ELSIF fblk = NIL THEN
					fblk := S.VAL(FreeBlock, blk)
				END;
				blk := next
			END;
			IF dealloc & ~monoClusterMem & (S.VAL(INTEGER, fblk) = S.VAL(INTEGER, cluster) + 12) THEN
				(* deallocate cluster *)
				c := cluster; cluster := cluster.next;
				IF last = NIL THEN root := cluster ELSE last.next := cluster END;
				DeallocateCluster(c)	(*FreeHeapMem(c)*)
			ELSE
				IF fblk # NIL THEN Insert(fblk, end - S.VAL(INTEGER, fblk)) END;
				last := cluster; cluster := cluster.next
			END
		END;
		(* reverse free list *)
		i := N;
		REPEAT
			DEC(i);
			b := free[i]; fblk := sentinel;
			WHILE b # sentinel DO t := b; b := t.next; t.next := fblk; fblk := t END;
			free[i] := fblk
		UNTIL i = 0;
		gcGoal := allocated + MAX(allocated * gcPercent DIV 100, gcMinGrowth)
	END Sweep;

	PROCEDURE CollectMT (full: BOOLEAN);
	(* Сборка в многонитевом режиме: замок кучи, остановка остальных нитей, сборка, возобновление.
	   Финализаторы — только на главной нити и вне замка. Сборка из NEW (замок уже у нити) финализаторы
	   не зовёт: они ждут следующего входа главной нити в NEW или явного Collect. *)
		VAR me: S.ADDRESS; main, outer: BOOLEAN; i: INTEGER;
	BEGIN
		me := ThreadReg(); main := me = mainThread; outer := lockOwner # me;
		IF outer THEN
			IF full & main THEN CallFinalizers END;
			Lock;
			IF (me # mainThread) & (ThreadIndex(me) < 0) THEN Unlock; HALT(foreignThread) END
		ELSE INC(lockDepth)
		END;
		IF (root # NIL) & ~blockCollect THEN
			StopWorld;
			FOR i := 0 TO nthr - 1 DO	(* запасы нитей: хвосты закрываются свободными блоками, запасы сбрасываются *)
				IF thr[i].tcb # 0 THEN CloseTlab(i) END
			END;
			IF debug & (watcher # NIL) THEN IF full THEN watcher(1) ELSE watcher(2) END END;
			IF MarkLocals() THEN	(* незнакомый стек текущей нити или остановленной: сборка отменяется *)
				MarkGlobals;
				IF full THEN CheckFinalizers; Sweep(TRUE); ReleaseTombs ELSE MarkFinObj; Sweep(FALSE) END
			END;
			StartWorld
		END;
		Unlock;
		IF full & main & outer THEN CallFinalizers END
	END CollectMT;

	PROCEDURE Collect*;
	BEGIN
		IF threadCheck & (ThreadReg() # mainThread) & ~mtOn THEN HALT(foreignThread) END;	(* до кучи: нить не главная — трап, а не порча *)
		IF mtOn THEN CollectMT(TRUE)
		ELSIF (root # NIL) & ~blockCollect THEN
			CallFinalizers;	(* trap cleanup *)
			IF debug & (watcher # NIL) THEN watcher(1) END;
			(* Незнакомый текущий стек: сборку не начинаем — см. MarkLocals. *)
			IF MarkLocals() THEN
				MarkGlobals;
				CheckFinalizers;
				Sweep(TRUE); ReleaseTombs;
				CallFinalizers
			END
		END
	END Collect;
	
	PROCEDURE FastCollect*;
	BEGIN
		IF threadCheck & (ThreadReg() # mainThread) & ~mtOn THEN HALT(foreignThread) END;	(* до кучи: нить не главная — трап, а не порча *)
		IF mtOn THEN CollectMT(FALSE)
		ELSIF (root # NIL) & ~blockCollect THEN
			IF debug & (watcher # NIL) THEN watcher(2) END;
			IF MarkLocals() THEN
				MarkGlobals;
				MarkFinObj;
				Sweep(FALSE)
			END
		END
	END FastCollect;

	PROCEDURE WouldFinalize* (): BOOLEAN;
	BEGIN
		RETURN wouldFinalize
	END WouldFinalize;

	(* --------------------- memory allocation (portable) -------------------- *)

	PROCEDURE DumpClusters;
		VAR c: Cluster;
	BEGIN
		c := root;
		log.String('Clusters:'); log.Ln;
		WHILE c # NIL DO
			log.Hex(S.VAL(S.ADDRESS, c)); log.String(' '); log.Hex(c.size); log.String(' '); log.Hex(c.max); log.Ln; c := c.next
		END;
	END DumpClusters;
	
	PROCEDURE DumpFree;
		VAR i: INTEGER; f: FreeBlock;
	BEGIN
		i := 0;
		REPEAT
			log.Hex(i); log.String(": ");
			IF free[i] = sentinel THEN log.String('!')
			ELSE 
				f := free[i];
				REPEAT log.Hex(f.size); log.String(' '); f := f.next UNTIL (f = sentinel) OR (f = NIL)
			END;
			log.Ln;
			INC(i)
		UNTIL i = N
	END DumpFree;
	
	PROCEDURE OldBlock (size: INTEGER): FreeBlock;	(* size MOD 16 = 0 *)
		VAR b, l: FreeBlock; s, i: INTEGER;
	BEGIN
		IF debug & (watcher # NIL) THEN watcher(3) END;
		s := size - 4;
		i := MIN(N - 1, s DIV 16);
		WHILE (i # N - 1) & (free[i] = sentinel) DO INC(i) END;
		b := free[i]; l := NIL;
		WHILE b.size < s DO l := b; b := b.next END;
		IF b # sentinel THEN
			IF l = NIL THEN free[i] := b.next ELSE l.next := b.next END
		ELSE b := NIL
		END;
		RETURN b
	END OldBlock;

	PROCEDURE GetOldFreeBlock (size: INTEGER; OUT fb: FreeBlock);	(* size MOD 16 = 0 *)
		VAR b, l: FreeBlock; s, i: INTEGER;
	BEGIN
		IF debug & (watcher # NIL) THEN watcher(3) END;
		s := size - 4;
		i := MIN(N - 1, s DIV 16);
		WHILE (i # N - 1) & (free[i] = sentinel) DO INC(i) END;
		b := free[i]; l := NIL;
		WHILE b.size < s DO l := b; b := b.next END;
		IF b # sentinel THEN
			IF l = NIL THEN free[i] := b.next ELSE l.next := b.next END
		ELSE b := NIL
		END;
		fb := b
	END GetOldFreeBlock;

	PROCEDURE LastBlock (limit: INTEGER): FreeBlock;	(* size MOD 16 = 0 *)
	(* Extract from the free list and return the FreeBlock b that ends at limit - 4.
	This procedure is ONLY called in monocluster mode!
	The returned block is EXCLUDED from the free list!! *)
		VAR b, l: FreeBlock; s, i: INTEGER;
	BEGIN
		s := limit - 4;
		i := 0;
		REPEAT
			b := free[i]; l := NIL;
			WHILE (b # sentinel) & (S.VAL(INTEGER, b) + b.size # s) DO l := b; b := b.next END;
			IF b # sentinel THEN
				IF l = NIL THEN free[i] := b.next ELSE l.next := b.next END
			ELSE b := NIL
			END;
			INC(i)
		UNTIL (b # NIL) OR (i = N);
		RETURN b
	END LastBlock;
	
	PROCEDURE MakeFreeMonocluster (tsize: INTEGER; OUT fb: FreeBlock);
	(** Assuming there's no free block of at least tsize, make a new free block of at least tsize bytes in monocluster heap mode *)
		VAR b: FreeBlock; r, next: Reducer; 
			a, 	(* address of potential free block *)
			old, new: INTEGER;	(* old and new committed portion size *)
	BEGIN														(* LONG prevents integer overflow on address arithmetic *)
		IF ~dontCollect & (used + LONG(tsize) > platform.physicalMemory) & (reducers # NIL) THEN	(* 3) little space => reduce once *)
			r := reducers; reducers := NIL;
			WHILE r # NIL DO next := r.next; r.next := NIL; r.Reduce(FALSE); r := (*r.*)next END;
			Collect;
			GetOldFreeBlock(tsize, b)
		END;
		IF (b = NIL) & platform.gradualCommit THEN	
			(* this branch is actually win-specific, and should only be invoked if the platform provides a Commit *)
			new := SHORT(MIN(root.max, (tsize + allocated) DIV 2 * 3));
			a := 12 + (root.size - 12) DIV 16 * 16;	(* a is always 4 bytes short of a 16-rounded address (or 12 bytes after another 16-rounded address *)
			(* a is the offset WRT root of a potential free block that would apper at the newly committed region *)
			IF (new <= root.size) OR (new < a + tsize) THEN new := a + tsize END;
			ASSERT(root.size < new, 78);
			IF root.size < new THEN	(* 4) enlarge cluster'new committed portion *)
				(*GrowHeapMem(new, root);*)
				old := root.size; 
				platform.Commit(S.VAL(S.ADDRESS, root), old, root.max, new, root.size);
				IF root.size # old THEN	(* successfull commit *)
					INC(used, root.size - old); (*INC(total, new - root.size);*) root.size := new;
					b := LastBlock(S.VAL(INTEGER, root) + a);	(* last block of root cluster that ends at a - 4 *)
					IF b # NIL THEN
						b.size := (root.size - a + b.size + 4) DIV 16 * 16 - 4
					ELSE
						b := S.VAL(FreeBlock, S.VAL(INTEGER, root) + a);
						b.size := (root.size - a) DIV 16 * 16 - 4
					END 
				END
			END
		END;
		IF (b = NIL) & ~dontCollect & (reducers # NIL) THEN	(* 5) no space => fully reduce *)
			r := reducers; reducers := NIL;
			WHILE r # NIL DO next := r.next; r.next := NIL; r.Reduce(TRUE); r := (*r.*)next END;
			Collect;
			GetOldFreeBlock(tsize, b)
		END; 
		fb := b
	END MakeFreeMonocluster;
	
	PROCEDURE MakeFreeMulticluster (tsize: INTEGER; OUT fb: FreeBlock);
	(** Assuming there's no free block of at least tsize, make a new free block of at least tsize bytes in multicluster heap mode *)
		VAR a, s: INTEGER; b: FreeBlock; new, c: Cluster; r: Reducer;
	BEGIN
		AllocateCluster(tsize + 12, new);	(* 3) allocate a new cluster *)
		IF new # NIL THEN
			IF (root = NIL) OR (S.VAL(INTEGER, new) < S.VAL(INTEGER, root)) THEN
				new.next := root; root := new
			ELSE
				c := root;
				WHILE (c.next # NIL) & (S.VAL(INTEGER, new) > S.VAL(INTEGER, c.next)) DO c := c.next END;
				new.next := c.next; c.next := new
			END;
			b := S.VAL(FreeBlock, S.VAL(INTEGER, new) + 12);
			b.size := (new.size - 12) DIV 16 * 16 - 4
		ELSE
			b := NIL	(* 4) give up *)
		END;
		fb := b
	END MakeFreeMulticluster;

	PROCEDURE NewBlockFit (size: INTEGER; erase: BOOLEAN): Block;
	(* Как NewBlock, но только из готовых списков свободных блоков: без сборки и без роста кучи; NIL — нет блока.
	   erase = FALSE — память не стирается (запас нити стирает сама нить вне замка, см. TlabTake). *)
		VAR tsize, a: INTEGER; b: FreeBlock;
	BEGIN
		tsize := (size + 19) DIV 16 * 16;
		GetOldFreeBlock(tsize, b);
		IF b # NIL THEN
			a := b.size + 4 - tsize;
			IF a > 0 THEN Insert(S.VAL(FreeBlock, S.VAL(INTEGER, b) + tsize), a) END;
			IF erase & (size > 0) THEN Erase(S.ADR(b.size), (size + 3) DIV 4) END;
			INC(allocated, tsize); INC(allocCount)
		END;
		RETURN S.VAL(Block, b)
	END NewBlockFit;

	PROCEDURE NewBlock (size: INTEGER): Block;
		VAR tsize, a, s: INTEGER; b: FreeBlock; new, c: Cluster; r: Reducer; collected: BOOLEAN;
	BEGIN
		ASSERT(size >= 0, 20);
		IF size > MAX(INTEGER) - 19 THEN RETURN NIL END;
		tsize := (size + 19) DIV 16 * 16;	(* tsize is at least 4 bytes greater than size, and always a quotient of 16. 19 = 16 - 1 + 4 *)
		GetOldFreeBlock(tsize, b);	(* 1) search for free block *)
		(* 2) Сборка — только когда выделено с прошлой сборки достаточно
		   (gcGoal); иначе куча растёт без сборки. Не выросла — собираем. *)
		collected := FALSE;
		IF (b = NIL) & ~dontCollect & (allocated >= gcGoal) THEN
			FastCollect; GetOldFreeBlock(tsize, b);
			IF b = NIL THEN Collect; GetOldFreeBlock(tsize, b) END;
			collected := TRUE
		END;
		IF b = NIL THEN 
			IF monoClusterMem THEN
				MakeFreeMonocluster(tsize, b)
			ELSE
				MakeFreeMulticluster(tsize, b)
			END
		END;
		IF (b = NIL) & ~dontCollect & ~collected THEN
			FastCollect; GetOldFreeBlock(tsize, b);
			IF b = NIL THEN Collect; GetOldFreeBlock(tsize, b) END
		END;
		IF b # NIL THEN (* b # NIL *)
			a := b.size + 4 - tsize;
			IF a > 0 THEN Insert(S.VAL(FreeBlock, S.VAL(INTEGER, b) + tsize), a) END;
			IF size > 0 THEN Erase(S.ADR(b.size), (size + 3) DIV 4) END;
			INC(allocated, tsize); INC(allocCount)
		END;
		RETURN S.VAL(Block, b)
	END NewBlock;



	PROCEDURE Allocated* (): LONGINT;
	BEGIN
		RETURN allocated
	END Allocated;

	PROCEDURE AllocCount* (): LONGINT;
	(** Счётчик успешных NewBlock: Loop не собирает без выделений. *)
		VAR n: LONGINT; i: INTEGER;
	BEGIN
		n := allocCount;
		IF mtOn THEN	(* выдачи из запасов нитей: чтение чужих счётчиков без замка, приближённо, но монотонно *)
			INC(n, retired);
			FOR i := 0 TO nthr - 1 DO INC(n, thr[i].cnt) END
		END;
		RETURN n
	END AllocCount;

	PROCEDURE Used* (): LONGINT;
	BEGIN
		RETURN used
	END Used;

	PROCEDURE Root* (): INTEGER;
	BEGIN
		RETURN S.VAL(INTEGER, root)
	END Root;


	(* -------------------- Trap Handling --------------------- *)

	PROCEDURE^ InitFpu;

	PROCEDURE Start* (cmd: Command);
	BEGIN
		ASSERT(cmd # NIL, 20);
		S.GETREG(SP, baseStack);	(* save base stack *)
		UpdateMainStack(baseStack);
		platform.Start(cmd)
	END Start;

	PROCEDURE Quit* (exitCode: INTEGER);
		VAR m: Module; term: Command; t: BOOLEAN;
	BEGIN
		trapViewer := NIL; trapChecker := NIL;
		t := terminating; terminating := TRUE; m := modList;
		WHILE m # NIL DO	(* call terminators *)
			IF ~static OR ~t THEN
				term := m.term; m.term := NIL;
				IF term # NIL THEN term() END
			END;
			ReleaseIPtrs(m);
			m := m.next
		END;
		CallFinalizers;
		hotFinalizers := finalizers; finalizers := NIL;
		CallFinalizers;
		platform.Terminate(exitCode)
	END Quit;

	PROCEDURE FatalError* (id: INTEGER; IN str: ARRAY OF CHAR);
	BEGIN
		platform.FatalError(id, str)	 (* never returns *)
	END FatalError;
	
	PROCEDURE InterfaceTrapHandler* (excpRec, estFrame, context, dispCont: INTEGER): INTEGER;
	(* known to compiler *)
	BEGIN
		Assert(platform.interfaceTrapHandler # NIL, "InterfaceTrapHandler not installed. Running Windows/COM on Linux?");
		RETURN platform.interfaceTrapHandler(excpRec, estFrame, context, dispCont)
	END InterfaceTrapHandler;



	(* -------------------- Console Trap Viewer -------------------- *)
	
	(* adimetrius, 2020.01, 2021.05 *)
		
	PROCEDURE ShowOffendingCodes (pc: INTEGER);
	(** With pc pointing to the instruction FOLLOWING the offending instruction, show 15 bytes of preceeding machine codes. (15 is the maximal instruction length in i386) *)
		VAR b, i: INTEGER; chars: ARRAY 4 OF CHAR;
		PROCEDURE HexDig (x: INTEGER): CHAR; 
		BEGIN IF x > 9 THEN INC(x, ORD('A') - 10) ELSE INC(x, ORD('0')) END; RETURN CHR(x) 
		END HexDig;
	BEGIN chars[2] := ' '; chars[3] := 0X; b := 0; 
		i := pc - 15; WHILE i < pc DO
			IF ~platform.IsReadable(i, i) THEN chars := "?? "
			ELSE S.MOVE(i, S.ADR(b), 1); chars[0] := HexDig(b DIV 10H); chars[1] := HexDig(b MOD 10H)
			END;
			blog.String(chars); INC(i) 
		END
	END ShowOffendingCodes;
	
	PROCEDURE LogThisStack (pc, fp: S.ADDRESS);
		VAR frame: FrameDesc; u: INTEGER;
	BEGIN 
		(*INCL(dirty, defLogger);*)
		u := unit; unit := defLogger;
		GetThisRefFrame(frame, pc, fp);
		WHILE ~frame.eos DO
			blog.Int(frame.depth); blog.String(': ');
			IF frame.m = '' THEN blog.String('<caller outside BB>') 
			ELSE blog.String(frame.m); blog.String('.'); blog.String(frame.p)
			END;
			IF frame.pos >= 0 THEN blog.String(" [@="); blog.Int(frame.pos); blog.String('] ' ) 
			ELSIF frame.pos = unloaded THEN blog.String("[unloaded] ")
			END;
			blog.String(" <PC="); blog.Hex(frame.pc); blog.String(' FP='); blog.Hex(frame.fp); blog.String('>'); 
			(* improve? show PC WRT module's code rather than absolute address 
				ShowOffendingCodes(frame.pc + 1);
			*)
			blog.Ln;
			GetRefFrame(frame)
		END;
		unit := u
		(*EXCL(dirty, defLogger)*)
	END LogThisStack;
	
	PROCEDURE TrapCleanup (_, __, ___: INTEGER);
		VAR t: TrapCleaner; u: INTEGER;
	BEGIN
		(*INCL(dirty, cleanup);*)
		u := unit; unit := cleanup;
		WHILE trapStack # NIL DO
			t := trapStack; trapStack := trapStack.next; t.Cleanup
		END;
		IF (trapChecker # NIL) & (err # silentTrap) THEN trapChecker END;
		unit := u
		(*EXCL(dirty, cleanup)*)
	END TrapCleanup;

	PROCEDURE SetTrapGuard* (on: BOOLEAN);
	BEGIN
		guarded := on
	END SetTrapGuard;

	PROCEDURE Try* (h: TryHandler; a, b, c: INTEGER);
	BEGIN
		IF ~platform.initialized THEN
			log.String('Fatal: No Platform hook installed into Kernel'); log.Ln; Quit(1)
		ELSE
			INC(tryCount); platform.Try(h, a, b, c); DEC(tryCount)
		END
	END Try;

	PROCEDURE TryTasks* (h, after: TryHandler; a, b, c: S.ADDRESS): BOOLEAN;
	(** Один Try на проход планировщика задач вместо одного на задачу. h
		исполняется под TryShared; трап на стеке задачи, получившей контекст
		через InheritTry и не пойманный её собственным Try, возвращает
		управление сюда, на стек вызывающего. Тогда (и после нормального
		выхода из h) восстанавливаются цепочка уборщиков и счётчик Try стека
		вызывающего и зовётся after(a, b, c) — до снятия мониторов этого Try.
		Пред: TryTasks не открыт (20).
		Пост: FALSE — платформа не поддерживает TryShared, h и after не вызваны. *)
		VAR cnt: INTEGER; ts: TrapCleaner; ok: BOOLEAN;
	BEGIN
		ASSERT(~inTryTasks, 20);
		ts := trapStack; INC(tryCount); cnt := tryCount;
		inTryTasks := TRUE;
		ok := platform.TryShared(h, a, b, c);
		inTryTasks := FALSE;
		trapStack := ts; tryCount := cnt;
		IF ok THEN after(a, b, c) END;
		DEC(tryCount);
		RETURN ok
	END TryTasks;

	PROCEDURE InheritTry* (s: Stack);
	(** Пред: открыт TryTasks и вызов идёт на его стеке (20), s # NIL (21).
		Пост: стек s начнёт с контекста Try прохода планировщика: трап на нём,
		не пойманный его собственным Try, вернётся в TryTasks. *)
	BEGIN
		ASSERT(inTryTasks, 20); ASSERT(s # NIL, 21);
		s.tryContext := platform.GetTryContext(); s.tryCount := tryCount; s.trapStack := NIL
	END InheritTry;

	(* -------------------- Initialization --------------------- *)

	PROCEDURE InitFpu;	(* COMPILER DEPENDENT *)
		(* could be eliminated, delayed for backward compatibility *)
		VAR cw: SET;
	BEGIN
		FINIT;
		FSTCW;
		(* denorm, underflow, precision, zero div, overflow masked *)
		(* invalid trapped *)
		(* round to nearest, temp precision *)
		cw := cw - {0..5, 8..11} + {1, 2, 3, 4, 5, 8, 9};
		FLDCW
	END InitFpu;
	
	PROCEDURE TrapTitle (err, val: INTEGER);
	BEGIN
		IF err = 129 THEN blog.String("129 invalid with")
		ELSIF err = 130 THEN blog.String("130 invalid case")
		ELSIF err = 131 THEN blog.String("131 function without return")
		ELSIF err = 132 THEN blog.String("132 type guard")
		ELSIF err = 133 THEN blog.String("133 implied type guard")
		ELSIF err = 134 THEN blog.String("134 value out of range")
		ELSIF err = 135 THEN blog.String("135 index out of range")
		ELSIF err = 136 THEN blog.String("136 string too long")
		ELSIF err = 137 THEN blog.String("137 stack overflow")
		ELSIF err = 138 THEN blog.String("138 integer overflow")
		ELSIF err = 139 THEN blog.String("139 division by zero")
		ELSIF err = 140 THEN blog.String("140 infinite real result")
		ELSIF err = 141 THEN blog.String("141 real underflow")
		ELSIF err = 142 THEN blog.String("142 real overflow")
		ELSIF err = 143 THEN blog.String("143 undefined real result")
		ELSIF err = 200 THEN blog.String("200 keyboard interrupt")
		ELSIF err = 202 THEN blog.String("202 illegal instruction:  "); blog.Int(val)
		ELSIF err = 203 THEN blog.String("203 illegal memory read [ad = "); blog.Hex(val); blog.String("]")
		ELSIF err = 204 THEN blog.String("204 illegal memory write [ad = "); blog.Hex(val); blog.String("]")
		ELSIF err = 205 THEN blog.String("205 illegal execution [ad = "); blog.Hex(val); blog.String("]")
		ELSIF err < 0 THEN blog.String("exception #"); blog.Int(-err) 
		ELSE blog.Int(err);
			IF err = 126 THEN blog.String(" (not yet implemented)")
			ELSIF err = 125 THEN blog.String(" (call of obsolete procedure)")
			ELSIF err = foreignThread THEN blog.String(" (NEW or collection outside the main OS thread)")
			ELSIF err = threadNotStopped THEN blog.String(" (OS thread did not stop for collection)")
			ELSIF err >= 100 THEN blog.String(" (invariant violated)")
			ELSIF err >= 60 THEN blog.String(" (postcondition violated)")
			ELSIF err >= 20 THEN blog.String(" (precondition violated)")
			END
		END; blog.Ln
	END TrapTitle;
	
	PROCEDURE SigRepHeader (pc, fp, sp: S.ADDRESS; err: INTEGER; recursive: BOOLEAN);
	BEGIN
		blog.Reset;
		blog.String("********* TRAP REPORT - BEGIN *********"); blog.Ln;
		platform.PrintHeaderInfo;
		IF recursive THEN blog.String("RECURSIVE! ") END;
		blog.String(" <PC="); blog.Hex(pc); blog.String(", FP="); blog.Hex(fp); 
		blog.String(", SP="); blog.Hex(sp); blog.String(">"); blog.Ln;
		IF debug THEN
			blog.String("dirty = {");
			IF defLogger IN dirty THEN blog.String(" defLogger") END;
			IF gc IN dirty THEN blog.String(" gc") END;
			IF cleanup IN dirty THEN blog.String(" cleanup") END;
			IF viewer IN dirty THEN blog.String(" viewer") END;
			blog.String(" }"); blog.Ln;
		END;
		TrapTitle(err, val)
	END SigRepHeader;

	PROCEDURE SigRepFooter;
	BEGIN
		blog.String("********* TRAP REPORT - END *********"); blog.Ln;
	END SigRepFooter;

	PROCEDURE Report (_, __, ___: INTEGER);
		VAR u: INTEGER;
	BEGIN
		(*INCL(dirty, viewer);*)
		u := unit; unit := viewer;
		IF (trapViewer # NIL) & (err # silentTrap) & ~guarded THEN trapViewer() END;
		unit := u
		(*EXCL(dirty, viewer)*)
	END Report;
	
	
	PROCEDURE HandleTrap*;
	(* Trap handling scheme is as follows:
	1. A platform signal is received by platform-dependent module T that implements trap-related Platform procedures.
	2. Module T converts platform information into BlackBox trap information and calls Kernel.HandleTrap.
	3. Kernel.HandleTrap calls Platform.GetTrapInfo to get trap information from the platform.
	Thus, if HandleTrap is called arbitrarily by some client, .GetTrapInfo should return pc = 0, and Kernel will not process a fake HandleTrap call. *)
		VAR recursive: BOOLEAN;
	BEGIN
		IF mtOn THEN ResetHeapLock END;	(* трап внутри кучи: замок и остановленные нити не остаются висеть *)
		stack := baseStack;
		INCL(dirty, unit); unit := other;
		IF ~platform.initialized THEN log.String("Fatal: No Platform hook installed into Kernel"); log.Ln; Quit(1)
		ELSE
			platform.GetTrapInfo(pc, sp, fp, err, val, recursive);
			IF pc = 0 THEN log.String('No actual trap when Kernel.HandleTrap called'); log.Ln; HALT(20)
			ELSE
				INC(trapCount);
				InitFpu;

				SigRepHeader(pc, fp, sp, err, recursive);
				IF ~(defLogger IN dirty) THEN LogThisStack(pc, fp) END;
				SigRepFooter();

				(* Фатален только трап, который не ловит ни один Kernel.Try. *)
				IF (err # silentTrap) & (trapViewer = NIL) & (tryCount = 0) THEN
					platform.FatalError(trapMessage, blog.buf)
				END;

				IF (err = keyboardInterrupt) & (tryCount = 0) THEN
					log.String("SIGINT received, preparing to quit"); log.Ln; Quit(1)
				ELSE
					IF ~(cleanup IN dirty) THEN Try(TrapCleanup, -1, -1, -1) END;
					IF ~(viewer IN dirty) THEN Try(Report, -1, -1, -1) END
				END
				
			END
		END
	END HandleTrap;
	
	PROCEDURE InitHeap;
		VAR i: INTEGER;
	BEGIN
		
		(* monoClusterMem := FALSE; *)
		allocated := 0; allocCount := 0; (*total := 0;*) used := 0;
		sentinelBlock.size := MAX(INTEGER);
		sentinel := S.ADR(sentinelBlock); 
		i := N;
		
		REPEAT DEC(i); free[i] := sentinel UNTIL i = 0;
		(* debug := TRUE; *)
		IF monoClusterMem THEN
			AllocateCluster(1, root);
			ASSERT(root # NIL, 60);
			i := MIN(N - 1, (root.size - 12) DIV 16 - 1);
			free[i] := S.VAL(FreeBlock, S.VAL(INTEGER, root) + 12);
			free[i].next := sentinel;
			free[i].size := (root.size - 12) DIV 16 * 16 - 4;
			free[i].tag:=S.VAL(Type, S.ADR(free[i].size));
			(* IF debug THEN ;DumpFree; END *)
		END;
		(*
		IF debug THEN
			IF monoClusterMem THEN
				log.String("MonoCluster Heap Layout; ");
				log.Int(root.size); log.String(" committed, "); log.Int(root.max); log.String(" reserved"); log.Ln;
				DumpClusters	
			ELSE
				log.String("MultiCluster Heap Layout; no cluster allocated yet "); log.ln
			END
		END
		*)
		(* ;debug := FALSE *)
	END InitHeap;
	
	PROCEDURE (VAR p: Platform) Setup* (baseStack: S.ADDRESS; opts: SET; OUT id: INTEGER; OUT eoln: Eoln; VAR monoClusterMem: BOOLEAN; OUT gradualCommit: BOOLEAN; VAR physicalMemory: INTEGER; OUT try: PROCEDURE (h: TryHandler; a, b, c: INTEGER)), NEW, ABSTRACT;
	
	PROCEDURE SetPlatform* (p: POINTER TO Platform);
		VAR opts: SET;
	BEGIN
		ASSERT(platform = NIL, 20);
		ASSERT(p # NIL, 21);
		platform := p;
		opts := {};
		IF inDll THEN INCL(opts, dll) END;
		IF monoClusterMem THEN INCL(opts, monoCluster) END; 
		IF static THEN INCL(opts, init) END;
		platform.id := -1;
		platform.physicalMemory := MAX(INTEGER);
		platform.Setup(baseStack, opts, platform.id, platform.eoln, monoClusterMem, platform.gradualCommit, platform.physicalMemory, platform.Try);
		ASSERT(platform.id # -1, 22);
		ASSERT(platform.eoln # '', 23);
		ASSERT(platform.Try # NIL, 24);
		platform.SetupModListAccess; (* A. V. Shiryaev, 2012.11: OpenBSD *)
		log.string := platform.String; log.ln := platform.Ln;
		blog.string := platform.String; blog.ln := platform.Ln;
		platform.initialized := TRUE;
		(* After platform has been initialized, heap may be initialized *)
		InitHeap;
		(* Главный стек: статическая запись, NEW здесь ещё не нужен.
		   Точный верх уточнит Kernel.Start. *)
		mainStack := S.VAL(Stack, S.ADR(mainStackRec));
		mainStack.lo := baseStack - maxStackScan; mainStack.hi := baseStack;
		mainStack.sp := baseStack; mainStack.fp := 0; mainStack.tryContext := 0;
		mainStack.trapStack := NIL; mainStack.tryCount := 0;
		mainStack.signal := FALSE; mainStack.main := TRUE;
		mainStack.next := NIL; mainStack.prev := NIL; stacks := mainStack
	END SetPlatform;
	
	
	PROCEDURE Init;
		VAR i: INTEGER;
	BEGIN
		blockCollect := FALSE;
		(*allocated := 0; total := 0; used := 0;
		sentinelBlock.size := MAX(INTEGER);
		sentinel := S.ADR(sentinelBlock); 
		i := N;
		REPEAT DEC(i); free[i] := sentinel UNTIL i = 0;*)
		IF inDll THEN  END;
		InitFpu;
		IF ~static THEN
			InitModule(modList);
			IF ~inDll THEN Quit(1) END
		END
	END Init;
	
BEGIN
	IF modList = NIL THEN	(* only once *)
		IF bootInfo # NIL THEN
			modList := bootInfo.modList	(* boot loader initializes the bootInfo struct *)
		ELSE
			S.GETREG(ML, modList)	(* linker loads module list to BX *)
		END;
		S.GETREG(SP, baseStack);
		stack := baseStack;	(* stack bottom, used by DevDebug and other possible trap analyzers *)
		sentry := "Initialized";	(* adimetrius, 2020.01 *) 
		static := init IN modList.opts;
		inDll := dll IN modList.opts;
		
		monoClusterMem := ~(dll IN modList.opts);
		
		Init;
	END;
	debug := FALSE
CLOSE
	IF ~terminating THEN
		terminating := TRUE;
		Quit(0)
	END
END Kernel.

