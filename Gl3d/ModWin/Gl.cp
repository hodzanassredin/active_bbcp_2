MODULE Gl3dGl ["Opengl32.dll"];
(**
	OpenGL 1.1 для Windows x64 (Opengl32.dll): тот же интерфейс, что у Gl3d/Mod/Gl.cp (Linux, libGL.so.1); вариант каталога
	ModWin — только для сборки Windows (tools/test-win64.sh ставит его первым в цепочку, ADR 0127). Написан по спецификации
	OpenGL 1.1 и реестру Khronos gl.xml (Apache-2.0); имена и значения констант — факты спецификации.
	Все процедуры — [ms64]. Правила типов — как на Linux: GLenum, GLint, GLsizei, GLbitfield, GLuint — INTEGER; GLdouble — REAL;
	GLboolean — BOOLEAN; указатель — SYSTEM.ADDRESS. Функции с аргументом float (glClearColor, ...) — в Gl3dGlRaw (здесь у
	[ms64] float идёт в xmm по позиции, обхода дыры [ccall] не нужно). Функции GL 1.2+ (буферы, шейдеры, VAO) — Gl3dGlx через
	wglGetProcAddress: Opengl32.dll их не экспортирует. Вызывать только при текущем контексте (Gl3dWin.Open).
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
	PROCEDURE [ms64] Clear* ["glClear"] (mask: INTEGER);
	PROCEDURE [ms64] ClearDepth* ["glClearDepth"] (depth: REAL);
	PROCEDURE [ms64] ClearStencil* ["glClearStencil"] (s: INTEGER);
	PROCEDURE [ms64] Enable* ["glEnable"] (cap: INTEGER);
	PROCEDURE [ms64] Disable* ["glDisable"] (cap: INTEGER);
	PROCEDURE [ms64] IsEnabled* ["glIsEnabled"] (cap: INTEGER): BOOLEAN;
	PROCEDURE [ms64] DepthFunc* ["glDepthFunc"] (func: INTEGER);
	PROCEDURE [ms64] DepthMask* ["glDepthMask"] (flag: BOOLEAN);
	PROCEDURE [ms64] DepthRange* ["glDepthRange"] (near, far: REAL);
	PROCEDURE [ms64] ColorMask* ["glColorMask"] (r, g, b, a: BOOLEAN);
	PROCEDURE [ms64] BlendFunc* ["glBlendFunc"] (sfactor, dfactor: INTEGER);
	PROCEDURE [ms64] CullFace* ["glCullFace"] (mode: INTEGER);
	PROCEDURE [ms64] FrontFace* ["glFrontFace"] (mode: INTEGER);
	PROCEDURE [ms64] PolygonMode* ["glPolygonMode"] (face, mode: INTEGER);
	PROCEDURE [ms64] ShadeModel* ["glShadeModel"] (mode: INTEGER);
	PROCEDURE [ms64] Viewport* ["glViewport"] (x, y, w, h: INTEGER);
	PROCEDURE [ms64] Scissor* ["glScissor"] (x, y, w, h: INTEGER);
	PROCEDURE [ms64] Hint* ["glHint"] (target, mode: INTEGER);
	PROCEDURE [ms64] Flush* ["glFlush"];
	PROCEDURE [ms64] Finish* ["glFinish"];

	(* --- запросы -------------------------------------------------------------- *)
	PROCEDURE [ms64] GetError* ["glGetError"] (): INTEGER;
	PROCEDURE [ms64] GetString* ["glGetString"] (name: INTEGER): POINTER [untagged] TO ARRAY [untagged] OF SHORTCHAR;
	PROCEDURE [ms64] GetIntegerv* ["glGetIntegerv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] GetFloatv* ["glGetFloatv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] GetDoublev* ["glGetDoublev"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] GetBooleanv* ["glGetBooleanv"] (pname: INTEGER; params: SYSTEM.ADDRESS);

	(* --- пиксели и текстуры --------------------------------------------------- *)
	PROCEDURE [ms64] ReadPixels* ["glReadPixels"] (x, y, w, h, format, type: INTEGER; pixels: SYSTEM.ADDRESS);
	PROCEDURE [ms64] PixelStorei* ["glPixelStorei"] (pname, param: INTEGER);
	PROCEDURE [ms64] GenTextures* ["glGenTextures"] (n: INTEGER; textures: SYSTEM.ADDRESS);
	PROCEDURE [ms64] DeleteTextures* ["glDeleteTextures"] (n: INTEGER; textures: SYSTEM.ADDRESS);
	PROCEDURE [ms64] BindTexture* ["glBindTexture"] (target, texture: INTEGER);
	PROCEDURE [ms64] TexImage2D* ["glTexImage2D"] (target, level, internalformat, w, h, border, format, type: INTEGER;
		pixels: SYSTEM.ADDRESS);
	PROCEDURE [ms64] TexParameteri* ["glTexParameteri"] (target, pname, param: INTEGER);
	PROCEDURE [ms64] TexEnvi* ["glTexEnvi"] (target, pname, param: INTEGER);

	(* --- рисование -------------------------------------------------------------- *)
	PROCEDURE [ms64] DrawArrays* ["glDrawArrays"] (mode, first, count: INTEGER);
	PROCEDURE [ms64] DrawElements* ["glDrawElements"] (mode, count, type: INTEGER; indices: SYSTEM.ADDRESS);
	PROCEDURE [ms64] VertexPointer* ["glVertexPointer"] (size, type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ms64] NormalPointer* ["glNormalPointer"] (type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ms64] ColorPointer* ["glColorPointer"] (size, type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ms64] TexCoordPointer* ["glTexCoordPointer"] (size, type, stride: INTEGER; ptr: SYSTEM.ADDRESS);
	PROCEDURE [ms64] EnableClientState* ["glEnableClientState"] (array: INTEGER);
	PROCEDURE [ms64] DisableClientState* ["glDisableClientState"] (array: INTEGER);
	PROCEDURE [ms64] Begin* ["glBegin"] (mode: INTEGER);
	PROCEDURE [ms64] End* ["glEnd"];
	PROCEDURE [ms64] Vertex2d* ["glVertex2d"] (x, y: REAL);
	PROCEDURE [ms64] Vertex3d* ["glVertex3d"] (x, y, z: REAL);
	PROCEDURE [ms64] Normal3d* ["glNormal3d"] (x, y, z: REAL);
	PROCEDURE [ms64] Color3d* ["glColor3d"] (r, g, b: REAL);
	PROCEDURE [ms64] Color4d* ["glColor4d"] (r, g, b, a: REAL);
	PROCEDURE [ms64] Color3ub* ["glColor3ub"] (r, g, b: BYTE);
	PROCEDURE [ms64] TexCoord2d* ["glTexCoord2d"] (s, t: REAL);

	(* --- матрицы (контекст совместимости) ------------------------------------------ *)
	PROCEDURE [ms64] MatrixMode* ["glMatrixMode"] (mode: INTEGER);
	PROCEDURE [ms64] LoadIdentity* ["glLoadIdentity"];
	PROCEDURE [ms64] LoadMatrixd* ["glLoadMatrixd"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ms64] LoadMatrixf* ["glLoadMatrixf"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ms64] MultMatrixd* ["glMultMatrixd"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ms64] MultMatrixf* ["glMultMatrixf"] (m: SYSTEM.ADDRESS);
	PROCEDURE [ms64] PushMatrix* ["glPushMatrix"];
	PROCEDURE [ms64] PopMatrix* ["glPopMatrix"];
	PROCEDURE [ms64] Translated* ["glTranslated"] (x, y, z: REAL);
	PROCEDURE [ms64] Rotated* ["glRotated"] (angle, x, y, z: REAL);
	PROCEDURE [ms64] Scaled* ["glScaled"] (x, y, z: REAL);
	PROCEDURE [ms64] Frustum* ["glFrustum"] (left, right, bottom, top, near, far: REAL);
	PROCEDURE [ms64] Ortho* ["glOrtho"] (left, right, bottom, top, near, far: REAL);

	(* --- свет и материалы (контекст совместимости; значения-векторы — по адресу массива SHORTREAL) --- *)
	PROCEDURE [ms64] Lightfv* ["glLightfv"] (light, pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] Lightiv* ["glLightiv"] (light, pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] LightModelfv* ["glLightModelfv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] LightModeli* ["glLightModeli"] (pname, param: INTEGER);
	PROCEDURE [ms64] Materialfv* ["glMaterialfv"] (face, pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] Materiali* ["glMateriali"] (face, pname, param: INTEGER);
	PROCEDURE [ms64] ColorMaterial* ["glColorMaterial"] (face, mode: INTEGER);
	PROCEDURE [ms64] Fogfv* ["glFogfv"] (pname: INTEGER; params: SYSTEM.ADDRESS);
	PROCEDURE [ms64] Fogi* ["glFogi"] (pname, param: INTEGER);

END Gl3dGl.
