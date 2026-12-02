MODULE Gl3dFlt ["libGL.so.1"];
(**
	Заплатка: функции OpenGL с аргументами float (SHORTREAL), которые компилятор amd64 пока передаёт по [ccall]
	не в xmm, а в целочисленных регистрах (Dev/Mod/CPCamd64.cp, SysVPreCall: xmm только для Real64).
	Здесь они объявлены с REAL; значение float кладут в младшие 32 бита REAL: Gl3dProbe.Bits.
	Уйдёт, когда SysVPreCall научится Real32.
**)

	PROCEDURE [ccall] ClearColor* ["glClearColor"] (r, g, b, a: REAL);

END Gl3dFlt.
