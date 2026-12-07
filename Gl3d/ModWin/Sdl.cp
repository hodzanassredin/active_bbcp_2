MODULE Gl3dSdl;
(**
	Windows x64, вариант ModWin (ADR 0127) Linux-привязки Gl3d/Mod/Sdl.cp к SDL2. На Windows SDL2.dll не нужна: окно и контекст
	делает Gl3dWin (Win32 и WGL), звук — Gl3dAudio (waveOut). Остались то, что код подсистемы берёт из Gl3dSdl вне окна и
	звука: коды клавиш (scancode SDL_Scancode — Gl3dWin.Key принимает их же и переводит из виртуальных кодов Windows) и время
	(GetTicks, Delay). Значения — из SDL_scancode.h (как на Linux).
**)

	IMPORT WinApi;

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

END Gl3dSdl.
