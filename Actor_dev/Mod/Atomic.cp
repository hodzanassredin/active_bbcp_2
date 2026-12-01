MODULE Actor_devAtomic ["libatomic.so.1"];
(** ОПЫТНЫЙ МОДУЛЬ (шаг 8 docs/vactors-plan.md): атомарные операции над
	32-битным словом для очередей между нитями ОС — только объявления.

	В SYSTEM атомарных операций нет; [code]-вставка lock cmpxchg зависела
	бы от соглашения о вызове [code] процедур (свое у i386 и amd64).
	libatomic (GCC) есть на обеих платформах стенда
	(/usr/lib/x86_64-linux-gnu и /usr/lib/i386-linux-gnu, libatomic.so.1),
	её функции _4 на x86 — lock cmpxchg / lock xadd / mov без блокировки.
	Цена — обычный вызов C (замер в Actor_devThreadsProbe).

	Порядок памяти: relaxed = 0, acquire = 2, release = 3, seqCst = 5. *)

	IMPORT S := SYSTEM;

	CONST
		relaxed* = 0; acquire* = 2; release* = 3; seqCst* = 5;

	(** Пост: res # 0 — в adr было exp^ и записано new; иначе exp^ := текущее. *)
	PROCEDURE [ccall] Cas* ["__atomic_compare_exchange_4"] (adr, exp: S.ADDRESS; new, smodel, fmodel: INTEGER): BYTE;
	PROCEDURE [ccall] FetchAdd* ["__atomic_fetch_add_4"] (adr: S.ADDRESS; x, model: INTEGER): INTEGER;
	PROCEDURE [ccall] Load* ["__atomic_load_4"] (adr: S.ADDRESS; model: INTEGER): INTEGER;
	PROCEDURE [ccall] Store* ["__atomic_store_4"] (adr: S.ADDRESS; x, model: INTEGER);
	PROCEDURE [ccall] Exchange* ["__atomic_exchange_4"] (adr: S.ADDRESS; x, model: INTEGER): INTEGER;

END Actor_devAtomic.
