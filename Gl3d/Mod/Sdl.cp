MODULE Gl3dSdl ["libSDL2-2.0.so.0"];
(** Функции SDL2, которых нет в привязке Sdl2Lin. *)

	PROCEDURE [ccall] SwapInterval* ["SDL_GL_SetSwapInterval"] (interval: INTEGER): INTEGER;

END Gl3dSdl.
