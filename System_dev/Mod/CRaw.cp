MODULE System_devCRaw ["libtest32.so"];
(** Только внешние объявления tools/test64.c (i386; amd64-вариант —
	System_dev/Mod64/CRaw.cp). В Component Pascal модуль, который содержит
	объявления без тела ([ccall] с именем символа), нельзя смешивать с
	процедурами, у которых есть тело. Поэтому обёртки с реестром стеков
	живут в System_devCo, а здесь — «сырой» C.

	Библиотеку libtest32.so собирает tools/build32.sh флагами
	tools/i386-toolchain.sh (тот же исходник tools/test64.c, что и
	libtest64.so для amd64). *)

	IMPORT SYSTEM;

	PROCEDURE [ccall] c_create* ["t64_co_create"] (entry, arg: SYSTEM.ADDRESS; size: LONGINT): INTEGER;
	PROCEDURE [ccall] c_create_on* ["t64_co_create_on"] (base: SYSTEM.ADDRESS; size: LONGINT;
		entry, arg: SYSTEM.ADDRESS): INTEGER;
	PROCEDURE [ccall] c_resume* ["t64_co_resume"] (): INTEGER;
	PROCEDURE [ccall] c_yield* ["t64_co_yield"] (): INTEGER;
	PROCEDURE [ccall] c_stack_base* ["t64_co_stack_base"] (): SYSTEM.ADDRESS;
	PROCEDURE [ccall] c_stack_low* ["t64_co_stack_low"] (): SYSTEM.ADDRESS;
	PROCEDURE [ccall] c_stack_high* ["t64_co_stack_high"] (): SYSTEM.ADDRESS;
	PROCEDURE [ccall] c_stack_size* ["t64_co_stack_size"] (): LONGINT;
	PROCEDURE [ccall] c_release* ["t64_co_release"] (): INTEGER;
	PROCEDURE [ccall] c_now* ["test64_ns"] (): LONGINT;
	(* long в C на i386 — 32 бита: INTEGER, а не LONGINT, как в Mod64 *)
	PROCEDURE [ccall] c_minflt* ["test64_minflt"] (): INTEGER;
	PROCEDURE [ccall] c_perf* ["test64_perf"] (phase, on: INTEGER);

END System_devCRaw.
