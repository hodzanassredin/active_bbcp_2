MODULE WinNative ["KERNEL32.dll"];
(** Дополнительные вызовы Windows для рабочих нитей и акторов: только объявления (как LinNative для Linux).

	Отдельный модуль, а не WinApi: WinApi собран в хост, его символьный файл не пополнить, а нужных здесь
	OpenThread и SwitchToThread в нём нет. Контекст нити передаётся адресом буфера в 1232 байта, выровненного
	по 16 (CONTEXT x64), чтобы не зависеть от описания записи. *)

	IMPORT S := SYSTEM;

	CONST
		THREAD_SUSPEND_RESUME* = 2; THREAD_GET_CONTEXT* = 8; THREAD_QUERY_INFORMATION* = 40H;
		CONTEXT_AMD64* = 100000H; CONTEXT_CONTROL* = 1; CONTEXT_INTEGER* = 2;
		contextSize* = 1232; contextFlagsOfs* = 48; contextSp* = 152; contextFp* = 160; contextPc* = 248;
		MEM_COMMIT* = 1000H; MEM_RESERVE* = 2000H; MEM_RELEASE* = 8000H;
		PAGE_READWRITE* = 4;
		INFINITE* = -1;
		WAIT_OBJECT_0* = 0;
		GENERIC_READ* = 80000000H; GENERIC_WRITE* = 40000000H; FILE_SHARE_ALL* = 7; FILE_ATTRIBUTE_NORMAL* = 80H;
		CREATE_ALWAYS* = 2; OPEN_ALWAYS* = 4; OPEN_EXISTING* = 3;
		PROCESS_TERMINATE* = 1; PROCESS_QUERY_LIMITED_INFORMATION* = 1000H; SYNCHRONIZE* = 100000H; STILL_ACTIVE* = 259;
		HANDLE_FLAG_INHERIT* = 1; STARTF_USESTDHANDLES* = 100H; CREATE_NO_WINDOW* = 8000000H; CREATE_UNICODE_ENVIRONMENT* = 400H;
		FILE_APPEND_DATA* = 4;
		MOVEFILE_REPLACE_EXISTING* = 1; MOVEFILE_WRITE_THROUGH* = 8;

	TYPE
		(* 64 байта с запасом: CRITICAL_SECTION 40 байт, CONDITION_VARIABLE 8 *)
		CriticalSection* = RECORD [align8] data: ARRAY 64 OF SHORTCHAR END;
		CondVar* = RECORD [align8] data: ARRAY 64 OF SHORTCHAR END;
		ThreadProc* = PROCEDURE [ms64] (arg: S.ADDRESS): INTEGER;

	PROCEDURE [ms64] OpenThread* (access: INTEGER; inherit: INTEGER; id: INTEGER): S.ADDRESS;
	PROCEDURE [ms64] OpenProcess* (access: INTEGER; inherit: INTEGER; id: INTEGER): S.ADDRESS;
	PROCEDURE [ms64] SuspendThread* (h: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] ResumeThread* (h: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] GetThreadContext* (h: S.ADDRESS; ctx: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] CloseHandle* (h: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] SwitchToThread* (): INTEGER;
	PROCEDURE [ms64] Sleep* (ms: INTEGER);
	PROCEDURE [ms64] VirtualAlloc* (base, size: S.ADDRESS; typ, protect: INTEGER): S.ADDRESS;
	PROCEDURE [ms64] VirtualFree* (base, size: S.ADDRESS; typ: INTEGER): INTEGER;
	PROCEDURE [ms64] CreateThread* (attr: S.ADDRESS; stack: S.ADDRESS; start: S.ADDRESS; arg: S.ADDRESS; flags: INTEGER; VAR id: INTEGER): S.ADDRESS;
	PROCEDURE [ms64] WaitForSingleObject* (h: S.ADDRESS; ms: INTEGER): INTEGER;
	PROCEDURE [ms64] InitializeCriticalSection* (cs: S.ADDRESS);
	PROCEDURE [ms64] EnterCriticalSection* (cs: S.ADDRESS);
	PROCEDURE [ms64] LeaveCriticalSection* (cs: S.ADDRESS);
	PROCEDURE [ms64] InitializeConditionVariable* (cv: S.ADDRESS);
	PROCEDURE [ms64] SleepConditionVariableCS* (cv, cs: S.ADDRESS; ms: INTEGER): INTEGER;
	PROCEDURE [ms64] WakeConditionVariable* (cv: S.ADDRESS);
	PROCEDURE [ms64] WakeAllConditionVariable* (cv: S.ADDRESS);
	PROCEDURE [ms64] AddVectoredExceptionHandler* (first: INTEGER; handler: S.ADDRESS): S.ADDRESS;
	PROCEDURE [ms64] GetSystemTimeAsFileTime* (VAR ft: LONGINT);
	PROCEDURE [ms64] CreateFileW* (name: S.ADDRESS; access, share: INTEGER; sec: S.ADDRESS; disp, flags: INTEGER; tmpl: S.ADDRESS): S.ADDRESS;
	PROCEDURE [ms64] SetFilePointerEx* (h: S.ADDRESS; off: LONGINT; newPos: S.ADDRESS; method: INTEGER): INTEGER;
	PROCEDURE [ms64] WriteFile* (h: S.ADDRESS; buf: S.ADDRESS; n: INTEGER; VAR written: INTEGER; ovl: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] ReadFile* (h: S.ADDRESS; buf: S.ADDRESS; n: INTEGER; VAR got: INTEGER; ovl: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] CreatePipe* (VAR rd, wr: S.ADDRESS; sec: S.ADDRESS; size: INTEGER): INTEGER;
	PROCEDURE [ms64] SetHandleInformation* (h: S.ADDRESS; mask, flags: INTEGER): INTEGER;
	PROCEDURE [ms64] GetStdHandle* (which: INTEGER): S.ADDRESS;
	PROCEDURE [ms64] CreateProcessW* (app, cmdLine, procSec, thrSec: S.ADDRESS; inherit: INTEGER; flags: INTEGER; env, dir, startup, info: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] GetExitCodeProcess* (h: S.ADDRESS; VAR code: INTEGER): INTEGER;
	PROCEDURE [ms64] TerminateProcess* (h: S.ADDRESS; code: INTEGER): INTEGER;
	PROCEDURE [ms64] GetModuleFileNameW* (module: S.ADDRESS; buf: S.ADDRESS; size: INTEGER): INTEGER;
	PROCEDURE [ms64] GetTempPathW* (size: INTEGER; buf: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] CreateDirectoryW* (name: S.ADDRESS; sec: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] GetFileAttributesExW* (name: S.ADDRESS; level: INTEGER; data: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] GetFileSizeEx* (h: S.ADDRESS; VAR size: LONGINT): INTEGER;
	PROCEDURE [ms64] FlushFileBuffers* (h: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] MoveFileExW* (from, to: S.ADDRESS; flags: INTEGER): INTEGER;
	PROCEDURE [ms64] DeleteFileW* (name: S.ADDRESS): INTEGER;
	PROCEDURE [ms64] GetEnvironmentVariableA* (name, buf: S.ADDRESS; size: INTEGER): INTEGER;
	PROCEDURE [ms64] QueryPerformanceCounter* (VAR v: LONGINT): INTEGER;
	PROCEDURE [ms64] QueryPerformanceFrequency* (VAR v: LONGINT): INTEGER;

END WinNative.
