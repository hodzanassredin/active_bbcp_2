MODULE Gl3dMem;
(**
	Память вне кучи BlackBox для вершинных данных: участок из VirtualAlloc (нули), адрес не виден сборщику, на кадре выделений нет.
	Обращение к элементам — через указатели [untagged] без проверки границ: индекс проверяет вызывающий.
	Windows x64, вариант ModWin (ADR 0127) модуля Gl3d/Mod/Mem.cp (Linux, mmap); интерфейс тот же.
**)

	IMPORT SYSTEM, W := WinNative;

	TYPE
		Floats* = POINTER [untagged] TO ARRAY [untagged] OF SHORTREAL;
		Bytes* = POINTER [untagged] TO ARRAY [untagged] OF BYTE;
		Ints* = POINTER [untagged] TO ARRAY [untagged] OF INTEGER;

	PROCEDURE Alloc* (bytes: LONGINT): SYSTEM.ADDRESS;
	(** Участок не меньше bytes байт, нули; 0 — памяти нет. *)
	BEGIN
		RETURN W.VirtualAlloc(0, bytes, W.MEM_COMMIT + W.MEM_RESERVE, W.PAGE_READWRITE)
	END Alloc;

	PROCEDURE Free* (a: SYSTEM.ADDRESS; bytes: LONGINT);
		VAR res: INTEGER;
	BEGIN
		IF a # 0 THEN res := W.VirtualFree(a, 0, W.MEM_RELEASE) END
	END Free;

	PROCEDURE AsFloats* (a: SYSTEM.ADDRESS): Floats;
	BEGIN
		RETURN SYSTEM.VAL(Floats, a)
	END AsFloats;

	PROCEDURE AsBytes* (a: SYSTEM.ADDRESS): Bytes;
	BEGIN
		RETURN SYSTEM.VAL(Bytes, a)
	END AsBytes;

	PROCEDURE AsInts* (a: SYSTEM.ADDRESS): Ints;
	BEGIN
		RETURN SYSTEM.VAL(Ints, a)
	END AsInts;

END Gl3dMem.
