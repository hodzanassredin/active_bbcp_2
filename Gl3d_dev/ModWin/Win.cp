MODULE Gl3d_devWin;
(** Тесты Windows-варианта подсистемы Gl3d (каталоги ModWin, ADR 0127) под wine: окно и контекст WGL, OpenGL 1.1 и расширения,
	звук waveOut, память VirtualAlloc, перевод клавиш. Что wine без экрана и видеокарты не умеет — окно, контекст и звуковое
	устройство, — проверяется так: модуль загрузился (иначе не открылся бы сам тест), Open/Init вернули FALSE с непустой
	причиной (error), состояние после отказа чистое; строка «SKIP ...» в выводе говорит, что прямой проверки рисования и звука
	не было. Если окно и устройство нашлись (настоящая Windows, wine с экраном), те же тесты рисуют кадр и читают пиксель,
	ставят буферы в очередь. *)

	IMPORT SYSTEM, Console, WinApi, MM := WinMM, Gl := Gl3dGl, Glf := Gl3dGlf, Glx := Gl3dGlx, Shader := Gl3dShader, Win := Gl3dWin, Aud := Gl3dAudio, Mem := Gl3dMem,
		Sdl := Gl3dSdl, GlTest := Gl3dTest, Gl3dBench, UnitAssert;

	PROCEDURE Skip (IN what, why: ARRAY OF CHAR);
	BEGIN
		Console.WriteStr("SKIP Gl3d_devWin." + what + ": " + why); Console.WriteLn
	END Skip;

	PROCEDURE TestScancodes*;
	BEGIN
		UnitAssert.EqualInt(Sdl.SC_W, Win.Scancode(ORD("W"), 0), "W");
		UnitAssert.EqualInt(Sdl.SC_A, Win.Scancode(ORD("A"), 0), "A");
		UnitAssert.EqualInt(Sdl.SC_S, Win.Scancode(ORD("S"), 0), "S");
		UnitAssert.EqualInt(Sdl.SC_D, Win.Scancode(ORD("D"), 0), "D");
		UnitAssert.EqualInt(Sdl.SC_Q, Win.Scancode(ORD("Q"), 0), "Q");
		UnitAssert.EqualInt(Sdl.SC_N, Win.Scancode(ORD("N"), 0), "N");
		UnitAssert.EqualInt(Sdl.SC_M, Win.Scancode(ORD("M"), 0), "M");
		UnitAssert.EqualInt(Sdl.SC_ESCAPE, Win.Scancode(27, 0), "Esc");
		UnitAssert.EqualInt(Sdl.SC_SPACE, Win.Scancode(32, 0), "пробел");
		UnitAssert.EqualInt(Sdl.SC_F1, Win.Scancode(112, 0), "F1");
		UnitAssert.EqualInt(Sdl.SC_F10, Win.Scancode(121, 0), "F10");
		UnitAssert.EqualInt(Sdl.SC_F11, Win.Scancode(122, 0), "F11");
		UnitAssert.EqualInt(30, Win.Scancode(ORD("1"), 0), "цифра 1");
		UnitAssert.EqualInt(39, Win.Scancode(ORD("0"), 0), "цифра 0");
		UnitAssert.EqualInt(80, Win.Scancode(37, 0), "стрелка влево");
		UnitAssert.EqualInt(0, Win.Scancode(255, 0), "незнакомый код")
	END TestScancodes;

	PROCEDURE TestShiftSides*;
	BEGIN
		(* VK_SHIFT: левый и правый различаются аппаратным кодом в битах 16..23 lParam (2AH и 36H) *)
		UnitAssert.EqualInt(Sdl.SC_LSHIFT, Win.Scancode(16, 2AH * 10000H), "левый Shift");
		UnitAssert.EqualInt(229, Win.Scancode(16, 36H * 10000H), "правый Shift");
		UnitAssert.EqualInt(Sdl.SC_LSHIFT, Win.Scancode(160, 0), "VK_LSHIFT")
	END TestShiftSides;

	PROCEDURE TestStructSizes*;
	(* раскладки, которые Windows читает напрямую (x64): PIXELFORMATDESCRIPTOR 40, WNDCLASSEXW 80, WAVEHDR 48, WAVEFORMATEX 18 *)
	BEGIN
		UnitAssert.EqualInt(40, SIZE(WinApi.PIXELFORMATDESCRIPTOR), "PIXELFORMATDESCRIPTOR");
		UnitAssert.EqualInt(80, SIZE(WinApi.WNDCLASSEXW), "WNDCLASSEXW");
		UnitAssert.EqualInt(48, SIZE(MM.WAVEHDR), "WAVEHDR");
		UnitAssert.EqualInt(18, SIZE(MM.WAVEFORMATEX), "WAVEFORMATEX");
		UnitAssert.EqualInt(48, SIZE(WinApi.MSG), "MSG")
	END TestStructSizes;

	PROCEDURE TestMem*;
		VAR a: Mem.Floats; i: INTEGER; p: LONGINT; ok: BOOLEAN; b: Mem.Bytes;
	BEGIN
		p := Mem.Alloc(65536);
		UnitAssert.True(p # 0, "Alloc дал участок");
		a := Mem.AsFloats(p); ok := TRUE;
		FOR i := 0 TO 16383 DO IF a[i] # 0 THEN ok := FALSE END END;
		UnitAssert.True(ok, "участок из нулей");
		a[16383] := 1.5; UnitAssert.True(a[16383] = 1.5, "запись и чтение на краю");
		b := Mem.AsBytes(p); b[0] := 7; UnitAssert.EqualInt(7, b[0], "байты");
		Mem.Free(p, 65536)
	END TestMem;

	PROCEDURE TestTicks*;
		VAR t0, t1: LONGINT; ms: REAL;
	BEGIN
		t0 := Win.Ticks(); Win.Delay(40); t1 := Win.Ticks(); ms := Win.Ms(t1 - t0);
		UnitAssert.True(t1 > t0, "счётчик растёт");
		UnitAssert.True((ms >= 35) & (ms < 400), "40 мс сна меряются как 35..400 мс");
		UnitAssert.True(Sdl.GetTicks() # 0, "GetTicks")
	END TestTicks;

	PROCEDURE TestGlxNoContext*;
	BEGIN
		(* контекста нет: расширения не находятся, Load не врёт «загружено» *)
		UnitAssert.True(~Win.IsOpen(), "окно закрыто");
		UnitAssert.True(~Glx.Load(), "Load без контекста — FALSE");
		UnitAssert.True(Glx.missing > 0, "названы недостающие функции")
	END TestGlxNoContext;

	PROCEDURE TestShaderNoContext*;
		VAR prog: INTEGER;
	BEGIN
		(* общий Gl3dShader (ADR 0195) поверх Glx варианта ModWin: без загруженных расширений — отказ без вызовов GL *)
		prog := 7;
		IF Glx.loaded THEN Skip("TestShaderNoContext", "расширения уже загружены") ELSE
			UnitAssert.True(~Shader.BuildProgram("void main(){}", "void main(){}", prog), "BuildProgram без Load — FALSE");
			UnitAssert.EqualInt(0, prog, "prog = 0")
		END
	END TestShaderNoContext;

	PROCEDURE DrawCheck (core: BOOLEAN; IN name: ARRAY OF CHAR);
		VAR px: ARRAY 4 OF BYTE; v: POINTER [untagged] TO ARRAY [untagged] OF SHORTCHAR; e: INTEGER;
	BEGIN
		Glf.ClearColor(0.25, 0.5, 0.75, 1.0);
		Gl.Clear(Gl.GL_COLOR_BUFFER_BIT + Gl.GL_DEPTH_BUFFER_BIT);
		Gl.PixelStorei(Gl.GL_PACK_ALIGNMENT, 1);
		Gl.ReadPixels(Win.width DIV 2, Win.height DIV 2, 1, 1, Gl.GL_RGBA, Gl.GL_UNSIGNED_BYTE, SYSTEM.ADR(px));
		UnitAssert.EqualInt(0, Gl.GetError(), name + ": ошибок GL нет");
		UnitAssert.True((ABS(px[0] - 64) <= 2) & (ABS(px[1] - 128) <= 2) & (ABS(px[2] - 191) <= 3), name + ": цвет очистки в пикселе");
		v := Gl.GetString(Gl.GL_VERSION);
		UnitAssert.True((v # NIL) & (v[0] # 0X), name + ": строка версии");
		e := 0; Win.Swap
	END DrawCheck;

	PROCEDURE TestWindowGl*;
	BEGIN
		IF Win.Open("Gl3d_devWin", 64, 64, FALSE, FALSE) THEN
			UnitAssert.True(Win.IsOpen(), "окно открыто");
			UnitAssert.True((Win.width > 0) & (Win.height > 0), "размер поверхности");
			UnitAssert.EqualInt(1, Win.scale, "scale");
			DrawCheck(FALSE, "совместимость");
			UnitAssert.True(Glx.Load(), "расширения загрузились при текущем контексте");
			Win.Poll;
			Win.Close;
			UnitAssert.True(~Win.IsOpen(), "окно закрыто")
		ELSE
			Skip("TestWindowGl", "окна и контекста OpenGL нет — " + Win.error);
			UnitAssert.True(Win.error # "", "отказ Open назван причиной");
			UnitAssert.True(~Win.IsOpen(), "после отказа окна нет");
			Win.Poll; Win.Swap	(* без окна — холостые *)
		END
	END TestWindowGl;

	PROCEDURE TestCoreContext*;
	BEGIN
		IF Win.Open("Gl3d_devWin core", 64, 64, TRUE, TRUE) THEN
			DrawCheck(TRUE, "core 3.3");
			UnitAssert.True(Glx.Load(), "расширения core");
			Win.Close
		ELSE
			Skip("TestCoreContext", "контекста core 3.3 нет — " + Win.error);
			UnitAssert.True(Win.error # "", "отказ Open(core) назван причиной");
			UnitAssert.True(~Win.IsOpen(), "после отказа окна нет")
		END
	END TestCoreContext;

	PROCEDURE TestGlAddress*;
	(* Gl3dSdl.GL_GetProcAddress (нужен Gl3dTest.Raw): функции OpenGL 1.1 wglGetProcAddress не отдаёт и без контекста, их адрес —
		экспорт Opengl32.dll; неизвестное имя — 0 *)
		VAR a, b: SYSTEM.ADDRESS;
	BEGIN
		a := Sdl.GL_GetProcAddress("glTranslatef"); b := Sdl.GL_GetProcAddress("glClear");
		UnitAssert.True(a # 0, "glTranslatef найден без контекста");
		UnitAssert.True((b # 0) & (b # a), "glClear найден, адрес другой");
		UnitAssert.True(Sdl.GL_GetProcAddress("glNoSuchFunction") = 0, "неизвестная функция — 0");
		UnitAssert.True(Sdl.GL_GetProcAddress("glGenBuffers") = 0, "расширение без контекста — 0")
	END TestGlAddress;

	PROCEDURE TestGl3dTestTools*;
	(* Gl3dTest и Gl3dBench (Gl3d/Mod) собраны для Windows без своих вариантов ModWin и загрузились (импорт этого модуля).
		С окном (настоящая Windows) — проверки Gl3dTest целиком: Floats ([ms64] кладёт SHORTREAL в xmm, обход не нужен), Info
		(core 3.3, шейдер, VBO, пиксель) и Raw (прямой вызов glTranslatef через адрес); без окна — отказ с причиной. Замер
		Gl3dBench.Run (секунды на каждом размере) — вручную, см. docs/gl3d.md. *)
	BEGIN
		GlTest.Floats;
		IF GlTest.result = GlTest.noWindow THEN
			Skip("TestGl3dTestTools", "окна нет — " + Win.error);
			UnitAssert.True(Win.error # "", "отказ назван причиной");
			UnitAssert.True(~Win.IsOpen(), "после отказа окна нет")
		ELSE
			UnitAssert.EqualInt(GlTest.ok, GlTest.result, "Gl3dTest.Floats");
			GlTest.Info; UnitAssert.EqualInt(GlTest.ok, GlTest.result, "Gl3dTest.Info");
			GlTest.Raw; UnitAssert.EqualInt(GlTest.ok, GlTest.result, "Gl3dTest.Raw: [ms64] без обхода")
		END
	END TestGl3dTestTools;

	PROCEDURE TestAudio*;
		VAR cars: ARRAY 2 OF Aud.Car; i: INTEGER;
	BEGIN
		cars[0].id := 1; cars[0].x := 20; cars[0].z := -30; cars[0].v := 8; cars[1].id := 0;
		IF Aud.Init() THEN
			UnitAssert.True(Aud.Active(), "устройство открыто");
			FOR i := 1 TO 6 DO Aud.Update(0, 2, 0, 0, -1, cars, 1, 20, 1.0 / 60) END;
			UnitAssert.True(Aud.Queued() > 0, "очередь пополнена");
			Aud.Toggle; UnitAssert.True(Aud.muted, "выключен");
			Aud.Toggle;
			Aud.Close;
			UnitAssert.True(~Aud.Active(), "закрыто")
		ELSE
			Skip("TestAudio", "звукового устройства нет — " + Aud.error);
			UnitAssert.True(Aud.error # "", "отказ Init назван причиной");
			UnitAssert.True(~Aud.Active(), "устройства нет");
			Aud.Update(0, 2, 0, 0, -1, cars, 1, 20, 1.0 / 60);	(* без устройства — холостой *)
			UnitAssert.EqualInt(0, Aud.Queued(), "очереди нет");
			Aud.Toggle; Aud.Toggle; Aud.Close
		END
	END TestAudio;

END Gl3d_devWin.
