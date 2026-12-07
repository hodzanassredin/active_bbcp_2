MODULE Gl3dSdl ["libSDL2-2.0.so.0"];
(**
	Привязка к SDL2 (amd64, Linux): окно, контекст OpenGL, события, время. Только то, что нужно подсистеме Gl3d
	(около тридцати функций). Написана заново по общедоступному описанию интерфейса SDL2 (wiki.libsdl.org, заголовки
	SDL.h, SDL_video.h, SDL_events.h, SDL_keyboard.h, SDL_mouse.h, SDL_timer.h); код SDL (zlib) не копировался.
	Все процедуры — [ccall] (SysV). Значения констант — из SDL_video.h, SDL_scancode.h, SDL_events.h.

	Событие SDL_Event — 56 байт, поле type (Uint32) в начале; здесь оно ARRAY 56 OF BYTE, разбор — в модуле Gl3dWin
	(смещения по SDL_events.h: type — 0, keysym.scancode — 16, keysym.sym — 20).
**)

	IMPORT SYSTEM;

	CONST
		INIT_VIDEO* = 20H; INIT_EVENTS* = 4000H; INIT_AUDIO* = 10H;
		AUDIO_S16* = 8010H;	(* AUDIO_S16LSB: 16 бит со знаком, порядок байт x86 *)
		SpecSize* = 32;	(* SDL_AudioSpec на amd64: freq 0, format 4, channels 6, silence 7, samples 8, size 12, callback 16, userdata 24 *)
		WINDOW_OPENGL* = 2; WINDOW_SHOWN* = 4; WINDOW_RESIZABLE* = 20H;
		WINDOW_ALLOW_HIGHDPI* = 2000H;	(* SDL_WINDOW_ALLOW_HIGHDPI: поверхность GL в физических пикселях (Wayland, X11 с GDK_SCALE) *)
		WINDOW_FULLSCREEN_DESKTOP* = 1001H;	(* SDL_WINDOW_FULLSCREEN_DESKTOP: на весь экран без смены режима *)
		WINDOWPOS_UNDEFINED* = 1FFF0000H;
		(* SDL_GLattr *)
		GL_DOUBLEBUFFER* = 5; GL_DEPTH_SIZE* = 6; GL_MULTISAMPLEBUFFERS* = 13; GL_MULTISAMPLESAMPLES* = 14;
		GL_CONTEXT_MAJOR_VERSION* = 17; GL_CONTEXT_MINOR_VERSION* = 18; GL_CONTEXT_PROFILE_MASK* = 21;
		GL_CONTEXT_PROFILE_CORE* = 1; GL_CONTEXT_PROFILE_COMPATIBILITY* = 2;
		(* SDL_EventType *)
		EV_QUIT* = 100H; EV_KEYDOWN* = 300H; EV_KEYUP* = 301H; EV_WHEEL* = 403H;
		EV_WINDOW* = 200H; EV_MOUSEDOWN* = 401H; EV_MOUSEUP* = 402H; WIN_FOCUS_LOST* = 13; WIN_SIZE_CHANGED* = 6;
		EventSize* = 56;
		(* SDL_Scancode *)
		SC_A* = 4; SC_D* = 7; SC_E* = 8; SC_M* = 16; SC_N* = 17; SC_P* = 19; SC_Q* = 20; SC_S* = 22; SC_W* = 26;
		SC_ESCAPE* = 41; SC_SPACE* = 44; SC_LSHIFT* = 225; SC_F10* = 67; SC_F1* = 58; SC_F11* = 68;
		(* SDL_BUTTON_LMASK, SDL_BUTTON_RMASK *)
		BUTTON_LMASK* = 1; BUTTON_RMASK* = 4;

	TYPE
		Handle* = SYSTEM.ADDRESS;	(* SDL_Window*, SDL_GLContext *)
		Event* = ARRAY [untagged] 56 OF BYTE;
		AudioSpec* = ARRAY [untagged] 32 OF BYTE;
		Keys* = POINTER [untagged] TO ARRAY [untagged] OF BYTE;	(* SDL_GetKeyboardState: 1 — нажата *)
		Text* = POINTER [untagged] TO ARRAY [untagged] OF SHORTCHAR;

	PROCEDURE [ccall] SetHint* ["SDL_SetHint"] (IN name, value: ARRAY [untagged] OF SHORTCHAR): INTEGER;
	PROCEDURE [ccall] Init* ["SDL_Init"] (flags: INTEGER): INTEGER;
	PROCEDURE [ccall] Quit* ["SDL_Quit"];
	PROCEDURE [ccall] GetError* ["SDL_GetError"] (): Text;
	PROCEDURE [ccall] CreateWindow* ["SDL_CreateWindow"] (IN title: ARRAY [untagged] OF SHORTCHAR;
		x, y, w, h, flags: INTEGER): Handle;
	PROCEDURE [ccall] SetWindowFullscreen* ["SDL_SetWindowFullscreen"] (win: Handle; flags: INTEGER): INTEGER;
	PROCEDURE [ccall] RaiseWindow* ["SDL_RaiseWindow"] (win: Handle);
	PROCEDURE [ccall] DestroyWindow* ["SDL_DestroyWindow"] (win: Handle);
	PROCEDURE [ccall] SetWindowTitle* ["SDL_SetWindowTitle"] (win: Handle; IN title: ARRAY [untagged] OF SHORTCHAR);
	PROCEDURE [ccall] GetWindowWMInfo* ["SDL_GetWindowWMInfo"] (win: Handle; info: SYSTEM.ADDRESS): INTEGER;
	PROCEDURE [ccall] GL_LoadLibrary* ["SDL_GL_LoadLibrary"] (path: SYSTEM.ADDRESS): INTEGER;
	PROCEDURE [ccall] GL_SetAttribute* ["SDL_GL_SetAttribute"] (attr, value: INTEGER): INTEGER;
	PROCEDURE [ccall] GL_CreateContext* ["SDL_GL_CreateContext"] (win: Handle): Handle;
	PROCEDURE [ccall] GL_DeleteContext* ["SDL_GL_DeleteContext"] (ctx: Handle);
	PROCEDURE [ccall] GL_MakeCurrent* ["SDL_GL_MakeCurrent"] (win, ctx: Handle): INTEGER;
	PROCEDURE [ccall] GL_SwapWindow* ["SDL_GL_SwapWindow"] (win: Handle);
	PROCEDURE [ccall] GL_SetSwapInterval* ["SDL_GL_SetSwapInterval"] (interval: INTEGER): INTEGER;
	PROCEDURE [ccall] GL_GetProcAddress* ["SDL_GL_GetProcAddress"] (IN name: ARRAY [untagged] OF SHORTCHAR): SYSTEM.ADDRESS;
	PROCEDURE [ccall] GetWindowSize* ["SDL_GetWindowSize"] (win: Handle; VAR w, h: INTEGER);
	PROCEDURE [ccall] GL_GetDrawableSize* ["SDL_GL_GetDrawableSize"] (win: Handle; VAR w, h: INTEGER);
	PROCEDURE [ccall] PumpEvents* ["SDL_PumpEvents"];
	PROCEDURE [ccall] PollEvent* ["SDL_PollEvent"] (VAR e: Event): INTEGER;
	PROCEDURE [ccall] GetKeyboardState* ["SDL_GetKeyboardState"] (numkeys: SYSTEM.ADDRESS): Keys;
	PROCEDURE [ccall] GetRelativeMouseState* ["SDL_GetRelativeMouseState"] (VAR x, y: INTEGER): INTEGER;
	PROCEDURE [ccall] SetRelativeMouseMode* ["SDL_SetRelativeMouseMode"] (enabled: INTEGER): INTEGER;
	PROCEDURE [ccall] GetTicks* ["SDL_GetTicks"] (): INTEGER;
	PROCEDURE [ccall] GetPerformanceCounter* ["SDL_GetPerformanceCounter"] (): LONGINT;
	PROCEDURE [ccall] GetPerformanceFrequency* ["SDL_GetPerformanceFrequency"] (): LONGINT;
	(* звук: очередь вместо обратного вызова — нить SDL не входит в код Component Pascal *)
	PROCEDURE [ccall] InitSubSystem* ["SDL_InitSubSystem"] (flags: INTEGER): INTEGER;
	PROCEDURE [ccall] QuitSubSystem* ["SDL_QuitSubSystem"] (flags: INTEGER);
	PROCEDURE [ccall] OpenAudioDevice* ["SDL_OpenAudioDevice"] (name: SYSTEM.ADDRESS; capture: INTEGER; VAR want, have: AudioSpec; allowed: INTEGER): INTEGER;
	PROCEDURE [ccall] CloseAudioDevice* ["SDL_CloseAudioDevice"] (dev: INTEGER);
	PROCEDURE [ccall] PauseAudioDevice* ["SDL_PauseAudioDevice"] (dev, pause: INTEGER);
	PROCEDURE [ccall] QueueAudio* ["SDL_QueueAudio"] (dev: INTEGER; data: SYSTEM.ADDRESS; len: INTEGER): INTEGER;
	PROCEDURE [ccall] GetQueuedAudioSize* ["SDL_GetQueuedAudioSize"] (dev: INTEGER): INTEGER;
	PROCEDURE [ccall] ClearQueuedAudio* ["SDL_ClearQueuedAudio"] (dev: INTEGER);
	PROCEDURE [ccall] Delay* ["SDL_Delay"] (ms: INTEGER);

END Gl3dSdl.
