MODULE Gl3dSdl;
(**
	Windows x64, вариант ModWin (ADR 0127) Linux-привязки Gl3d/Mod/Sdl.cp к SDL2. На Windows SDL2.dll не нужна: окно и контекст
	делает Gl3dWin (Win32 и WGL), звук — Gl3dAudio (waveOut). Остались то, что код подсистемы берёт из Gl3dSdl вне окна и
	звука: коды клавиш (scancode SDL_Scancode — Gl3dWin.Key принимает их же и переводит из виртуальных кодов Windows), время
	(GetTicks, Delay) и адрес функции OpenGL по имени (GL_GetProcAddress, им пользуется Gl3dTest.Raw). Значения — из SDL_scancode.h
	(как на Linux).
**)

	IMPORT SYSTEM, WinApi;

	CONST
		SC_A* = 4; SC_D* = 7; SC_E* = 8; SC_M* = 16; SC_N* = 17; SC_P* = 19; SC_Q* = 20; SC_S* = 22; SC_W* = 26;
		SC_ESCAPE* = 41; SC_SPACE* = 44; SC_LSHIFT* = 225; SC_F10* = 67; SC_F1* = 58; SC_F11* = 68;
		BUTTON_LMASK* = 1; BUTTON_RMASK* = 4;

	PROCEDURE GetTicks* (): INTEGER;
	(** Миллисекунды с запуска системы (как SDL_GetTicks, по модулю 2^32). *)
	BEGIN
		RETURN WinApi.GetTickCount()
	END GetTicks;

	PROCEDURE Delay* (ms: INTEGER);
	BEGIN
		WinApi.Sleep(ms)
	END Delay;

	PROCEDURE GL_GetProcAddress* (IN name: ARRAY OF SHORTCHAR): SYSTEM.ADDRESS;
	(** Адрес функции OpenGL или 0, как SDL_GL_GetProcAddress: сначала wglGetProcAddress (расширения; нужен текущий контекст),
		затем экспорт Opengl32.dll — функции 1.1 (glTranslatef ...) wglGetProcAddress не отдаёт. Ответы 1, 2, 3 и -1 части
		драйверов — отсутствие (как Gl3dGlx). *)
		VAR a: SYSTEM.ADDRESS; lib: WinApi.HMODULE; dll: ARRAY 16 OF SHORTCHAR;
	BEGIN
		a := SYSTEM.VAL(SYSTEM.ADDRESS, WinApi.wglGetProcAddress(SYSTEM.VAL(WinApi.PtrSTR, SYSTEM.ADR(name))));
		IF (a >= 0) & (a <= 3) OR (a = -1) THEN
			dll := "opengl32.dll"; lib := WinApi.LoadLibraryA(SYSTEM.VAL(WinApi.PtrSTR, SYSTEM.ADR(dll)));
			IF lib = 0 THEN a := 0
			ELSE a := SYSTEM.VAL(SYSTEM.ADDRESS, WinApi.GetProcAddress(lib, SYSTEM.VAL(WinApi.PtrSTR, SYSTEM.ADR(name))))
			END
		END;
		RETURN a
	END GL_GetProcAddress;

END Gl3dSdl.
