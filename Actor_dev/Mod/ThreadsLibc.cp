MODULE Actor_devThreadsLibc ["libc.so.6"];
(** ОПЫТНЫЙ МОДУЛЬ (шаг 8 docs/vactors-plan.md): вызовы libc, которых нет в
	LinLibc и LinThreads, — только объявления. *)

	IMPORT S := SYSTEM;

	PROCEDURE [ccall] pthread_self* (): S.ADDRESS;
	PROCEDURE [ccall] sched_yield* (): INTEGER;
	PROCEDURE [ccall] usleep* (us: INTEGER): INTEGER;

END Actor_devThreadsLibc.
