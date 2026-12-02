MODULE Gl3dMem;
(**
	Память вне кучи BlackBox для вершинных данных: участок из mmap (нули), адрес не виден сборщику, на кадре выделений нет.
	Обращение к элементам — через указатели [untagged] без проверки границ: индекс проверяет вызывающий.
	Linux; на других системах заменяется своим Alloc/Free.
**)

	IMPORT SYSTEM, Libc := LinLibc;

	TYPE
		Floats* = POINTER [untagged] TO ARRAY [untagged] OF SHORTREAL;
		Bytes* = POINTER [untagged] TO ARRAY [untagged] OF BYTE;
		Ints* = POINTER [untagged] TO ARRAY [untagged] OF INTEGER;

	PROCEDURE Alloc* (bytes: LONGINT): SYSTEM.ADDRESS;
	(** Участок не меньше bytes байт, нули; 0 — памяти нет. *)
		VAR a: SYSTEM.ADDRESS;
	BEGIN
		a := Libc.mmap(0, bytes, Libc.PROT_READ + Libc.PROT_WRITE, Libc.MAP_PRIVATE + Libc.MAP_ANON, -1, 0);
		IF a = Libc.MAP_FAILED THEN a := 0 END;
		RETURN a
	END Alloc;

	PROCEDURE Free* (a: SYSTEM.ADDRESS; bytes: LONGINT);
		VAR res: INTEGER;
	BEGIN
		IF a # 0 THEN res := Libc.munmap(a, bytes) END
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
