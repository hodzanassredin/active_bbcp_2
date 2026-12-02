MODULE Gl3dGl ["libGL.so.1"];
(**
	OpenGL 1.1 для amd64 (Linux, libGL.so.1): то, что нужно подсистеме Gl3d. Написан заново по спецификации
	OpenGL 1.1 (Khronos, https://registry.khronos.org/OpenGL/) и реестру Khronos gl.xml (Apache-2.0): имена функций
	и значения констант — факты спецификации; текст сторонних привязок (Ogl, заголовки gl.h) не использовался.
	Значения констант сверяет tools/gl3d-check-consts.py с gl.h, glcorearb.h, glext.h системы.

	Все процедуры — [ccall] (SysV). Правила типов: GLenum, GLint, GLsizei, GLbitfield, GLuint — INTEGER (32 бита);
	GLdouble — REAL; GLboolean — BOOLEAN; любой указатель — SYSTEM.ADDRESS (адрес массива, SYSTEM.ADR).
	Функции с аргументом float (glClearColor, glTranslatef, ...) здесь НЕ объявлены: компилятор amd64 передаёт
	SHORTREAL в [ccall] не в xmm (см. Gl3dGlRaw, Gl3dGlf). Вместо них — double-варианты (Translated, Color3d, ...).
	Функции из GL 1.2+ (буферы, шейдеры, VAO) — Gl3dGlx. В контексте core 3.3 работают только те процедуры этого модуля,
	что остались в core (Clear, Enable, DrawArrays, DrawElements, ReadPixels, GetError, GetString, ...); матрицы,
	свет, immediate-режим — в контексте совместимости.
**)

	IMPORT SYSTEM;

	CONST
		(* Clear mask *)
		GL_DEPTH_BUFFER_BIT* = 100H; GL_STENCIL_BUFFER_BIT* = 400H; GL_COLOR_BUFFER_BIT* = 4000H;
		(* Boolean *)
		GL_FALSE* = 0; GL_TRUE* = 1;
		(* Primitives *)
		GL_POINTS* = 0; GL_LINES* = 1; GL_LINE_LOOP* = 2; GL_LINE_STRIP* = 3; GL_TRIANGLES* = 4;
		GL_TRIANGLE_STRIP* = 5; GL_TRIANGLE_FAN* = 6; GL_QUADS* = 7;
		(* Comparison *)
		GL_NEVER* = 200H; GL_LESS* = 201H; GL_EQUAL* = 202H; GL_LEQUAL* = 203H; GL_GREATER* = 204H;
		GL_NOTEQUAL* = 205H; GL_GEQUAL* = 206H; GL_ALWAYS* = 207H;
		(* Blending *)
		GL_ZERO* = 0; GL_ONE* = 1; GL_SRC_COLOR* = 300H; GL_ONE_MINUS_SRC_COLOR* = 301H; GL_SRC_ALPHA* = 302H;
		GL_ONE_MINUS_SRC_ALPHA* = 303H; GL_DST_ALPHA* = 304H; GL_ONE_MINUS_DST_ALPHA* = 305H;
		(* Faces *)
		GL_FRONT* = 404H; GL_BACK* = 405H; GL_FRONT_AND_BACK* = 408H; GL_CW* = 900H; GL_CCW* = 901H;
		(* Errors *)
		GL_NO_ERROR* = 0; GL_INVALID_ENUM* = 500H; GL_INVALID_VALUE* = 501H; GL_INVALID_OPERATION* = 502H;
		GL_OUT_OF_MEMORY* = 505H;
		(* Capabilities and state *)
		GL_POINT_SIZE* = 0B11H; GL_LINE_WIDTH* = 0B21H; GL_CULL_FACE* = 0B44H; GL_LIGHTING* = 0B50H;
		GL_LIGHT_MODEL_TWO_SIDE* = 0B52H; GL_LIGHT_MODEL_AMBIENT* = 0B53H; GL_COLOR_MATERIAL* = 0B57H;
		GL_FOG* = 0B60H; GL_DEPTH_TEST* = 0B71H; GL_DEPTH_WRITEMASK* = 0B72H; GL_STENCIL_TEST* = 0B90H;
		GL_NORMALIZE* = 0BA1H; GL_VIEWPORT* = 0BA2H; GL_MODELVIEW_MATRIX* = 0BA6H; GL_PROJECTION_MATRIX* = 0BA7H;
		GL_ALPHA_TEST* = 0BC0H; GL_BLEND* = 0BE2H; GL_SCISSOR_TEST* = 0C11H; GL_UNPACK_ALIGNMENT* = 0CF5H;
		GL_PACK_ALIGNMENT* = 0D05H; GL_MAX_TEXTURE_SIZE* = 0D33H; GL_TEXTURE_2D* = 0DE1H;
		GL_POLYGON_OFFSET_FILL* = 8037H; GL_MULTISAMPLE* = 809DH; GL_FRAMEBUFFER_SRGB* = 8DB9H;
		(* Data types *)
		GL_BYTE* = 1400H; GL_UNSIGNED_BYTE* = 1401H; GL_SHORT* = 1402H; GL_UNSIGNED_SHORT* = 1403H;
		GL_INT* = 1404H; GL_UNSIGNED_INT* = 1405H; GL_FLOAT* = 1406H; GL_DOUBLE* = 140AH;
		(* Lighting *)
		GL_AMBIENT* = 1200H; GL_DIFFUSE* = 1201H; GL_SPECULAR* = 1202H; GL_POSITION* = 1203H;
		GL_SPOT_DIRECTION* = 1204H; GL_SPOT_CUTOFF* = 1206H; GL_EMISSION* = 1600H; GL_SHININESS* = 1601H;
		GL_AMBIENT_AND_DIFFUSE* = 1602H; GL_LIGHT0* = 4000H; GL_LIGHT1* = 4001H;
		(* Matrices, polygons, shading *)
		GL_MODELVIEW* = 1700H; GL_PROJECTION* = 1701H; GL_TEXTURE* = 1702H;
		GL_POINT* = 1B00H; GL_LINE* = 1B01H; GL_FILL* = 1B02H; GL_FLAT* = 1D00H; GL_SMOOTH* = 1D01H;
		(* Pixel formats *)
		GL_COLOR_INDEX* = 1900H; GL_DEPTH_COMPONENT* = 1902H; GL_RED* = 1903H; GL_GREEN* = 1904H; GL_BLUE* = 1905H;
		GL_ALPHA* = 1906H; GL_RGB* = 1907H; GL_RGBA* = 1908H; GL_LUMINANCE* = 1909H; GL_RGB8* = 8051H; GL_RGBA8* = 8058H;
		(* Strings *)
		GL_VENDOR* = 1F00H; GL_RENDERER* = 1F01H; GL_VERSION* = 1F02H; GL_EXTENSIONS* = 1F03H;
		GL_MAJOR_VERSION* = 821BH; GL_MINOR_VERSION* = 821CH; GL_NUM_EXTENSIONS* = 821DH;
		(* Textures *)
		GL_MODULATE* = 2100H; GL_TEXTURE_ENV_MODE* = 2200H; GL_TEXTURE_ENV* = 2300H; GL_NEAREST* = 2600H;
		GL_LINEAR* = 2601H; GL_TEXTURE_MAG_FILTER* = 2800H; GL_TEXTURE_MIN_FILTER* = 2801H;
		GL_TEXTURE_WRAP_S* = 2802H; GL_TEXTURE_WRAP_T* = 2803H; GL_REPEAT* = 2901H; GL_CLAMP_TO_EDGE* = 812FH;
		(* Client arrays *)
		GL_VERTEX_ARRAY* = 8074H; GL_NORMAL_ARRAY* = 8075H; GL_COLOR_ARRAY* = 8076H; GL_TEXTURE_COORD_ARRAY* = 8078H;

	(* --- состояние и очистка ------------------------------------------------ *)
	PROCEDURE [ccall] Clear* ["glClear"] (mask: INTEGER);
	PROCEDURE [ccall] ClearDepth* ["glClearDepth"] (depth: REAL);
	PROCEDURE [ccall] ClearStencil* ["glClearStencil"] (s: INTEGER);
	PROCEDURE [ccall] Enable* ["glEnable"] (cap: INTEGER);
	PROCEDURE [ccall] Disable* ["glDisable"] (cap: INTEGER);
	PROCEDURE [ccall] IsEnabled* ["glIsEnabled"] (cap: INTEGER): BOOLEAN;
	PROCEDURE [ccall] DepthFunc* ["glDepthFunc"] (func: INTEGER);
	PROCEDURE [ccall] DepthMask* ["glDepthMask"] (flag: BOOLEAN);
	PROCEDURE [ccall] DepthRange* ["glDepthRange"] (near, far: REAL);
	PROCEDURE [ccall] ColorMask* ["glColorMask"] (r, g, b, a: BOOLEAN);
	PROCEDURE [ccall] BlendFunc* ["glBlendFunc"] (sfactor, dfactor: INTEGER);
	PROCEDURE [ccall] CullFace* ["glCullFace"] (mode: INTEGER);
	PROCEDURE [ccall] FrontFace* ["glFrontFace"] (mode: INTEGER);
	PROCEDURE [ccall] PolygonMode* ["glPolygonMode"] (face, mode: INTEGER);
	PROCEDURE [ccall] ShadeModel* ["glShadeModel"] (mode: INTEGER);
	PROCEDURE [ccall] Viewport* ["glViewport"] (x, y, w, h: INTEGER);
	PROCEDURE [ccall] Scissor* ["glScissor"] (x, y, w, h: INTEGER);
	PROCEDURE [ccall] Hint* ["glHint"] (target, mode: INTEGER);
	PROCEDURE [ccall] Flush* ["glFlush"];
	PROCEDURE [ccall] Finish* ["glFinish"];

	(* --- запросы -------------------------------------------------------------- *)
	PROCEDURE [ccall] GetError* ["glGetError"] (): INTEGER;
	PROCEDURE [ccall] GetString* ["glGetString"] (name: INTEGER): POINTER [untagged] TO ARRAY [untagged] OF SHORTCHAR;
	PROCEDURE [ccall] GetIntegerv* ["glGetIntegerv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] GetFloatv* ["glGetFloatv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] GetDoublev* ["glGetDoublev"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] GetBooleanv* ["glGetBooleanv"] (pname: INTEGER; params: SYSTEM.ADDRESS);

	(* --- пиксели и текстуры --------------------------------------------------- *)
	PROCEDURE [ccall] ReadPixels* ["glReadPixels"] (x, y, w, h, format, type: INTEGER; pixels: SYSTEM.ADDRESS);
	PROCEDURE [ccall] PixelStorei* ["glPixelStorei"] (pname, param: INTEGER);
	PROCEDURE [ccall] GenTextures* ["glGenTextures"] (n: INTEGER; textures: SYSTEM.ADDRESS);
	PROCEDURE [ccall] DeleteTextures* ["glDeleteTextures"] (n: INTEGER; textures: SYSTEM.ADDRESS);
	PROCEDURE [ccall] BindTexture* ["glBindTexture"] (target, texture: INTEGER);
	PROCEDURE [ccall] TexImage2D* ["glTexImage2D"] (target, level, internalformat, w, h, border, format, type: INTEGER;
		pixels: SYSTEM.ADDRESS);
	PROCEDURE [ccall] TexParameteri* ["glTexParameteri"] (target, pname, param: INTEGER);
	PROCEDURE [ccall] TexEnvi* ["glTexEnvi"] (target, pname, param: INTEGER);

	(* --- рисование -------------------------------------------------------------- *)
	PROCEDURE [ccall] DrawArrays* ["glDrawArrays"] (mode, first, count: INTEGER);
	PROCEDURE [ccall] DrawElements* ["glDrawElements"] (mode, count, type: INTEGER; indices: SYSTEM.ADDRESS);
	PROCEDURE [ccall] VertexPointer* ["glVertexPointer"] (size, type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ccall] NormalPointer* ["glNormalPointer"] (type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ccall] ColorPointer* ["glColorPointer"] (size, type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ccall] TexCoordPointer* ["glTexCoordPointer"] (size, type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ccall] EnableClientState* ["glEnableClientState"] (array: INTEGER);
	PROCEDURE [ccall] DisableClientState* ["glDisableClientState"] (array: INTEGER);
	PROCEDURE [ccall] Begin* ["glBegin"] (mode: INTEGER);
	PROCEDURE [ccall] End* ["glEnd"];
	PROCEDURE [ccall] Vertex2d* ["glVertex2d"] (x, y: REAL);
	PROCEDURE [ccall] Vertex3d* ["glVertex3d"] (x, y, z: REAL);
	PROCEDURE [ccall] Normal3d* ["glNormal3d"] (x, y, z: REAL);
	PROCEDURE [ccall] Color3d* ["glColor3d"] (r, g, b: REAL);
	PROCEDURE [ccall] Color4d* ["glColor4d"] (r, g, b, a: REAL);
	PROCEDURE [ccall] Color3ub* ["glColor3ub"] (r, g, b: BYTE);
	PROCEDURE [ccall] TexCoord2d* ["glTexCoord2d"] (s, t: REAL);

	(* --- матрицы (контекст совместимости) ------------------------------------------ *)
	PROCEDURE [ccall] MatrixMode* ["glMatrixMode"] (mode: INTEGER);
	PROCEDURE [ccall] LoadIdentity* ["glLoadIdentity"];
	PROCEDURE [ccall] LoadMatrixd* ["glLoadMatrixd"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ccall] LoadMatrixf* ["glLoadMatrixf"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ccall] MultMatrixd* ["glMultMatrixd"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ccall] MultMatrixf* ["glMultMatrixf"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ccall] PushMatrix* ["glPushMatrix"];
	PROCEDURE [ccall] PopMatrix* ["glPopMatrix"];
	PROCEDURE [ccall] Translated* ["glTranslated"] (x, y, z: REAL);
	PROCEDURE [ccall] Rotated* ["glRotated"] (angle, x, y, z: REAL);
	PROCEDURE [ccall] Scaled* ["glScaled"] (x, y, z: REAL);
	PROCEDURE [ccall] Frustum* ["glFrustum"] (left, right, bottom, top, near, far: REAL);
	PROCEDURE [ccall] Ortho* ["glOrtho"] (left, right, bottom, top, near, far: REAL);

	(* --- свет и материалы (контекст совместимости; значения-векторы — по адресу массива SHORTREAL) --- *)
	PROCEDURE [ccall] Lightfv* ["glLightfv"] (light, pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] Lightiv* ["glLightiv"] (light, pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] LightModelfv* ["glLightModelfv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] LightModeli* ["glLightModeli"] (pname, param: INTEGER);
	PROCEDURE [ccall] Materialfv* ["glMaterialfv"] (face, pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] Materiali* ["glMateriali"] (face, pname, param: INTEGER);
	PROCEDURE [ccall] ColorMaterial* ["glColorMaterial"] (face, mode: INTEGER);
	PROCEDURE [ccall] Fogfv* ["glFogfv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ccall] Fogi* ["glFogi"] (pname, param: INTEGER);

END Gl3dGl.
