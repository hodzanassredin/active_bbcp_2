MODULE Gl3dGlRaw ["Opengl32.dll"];
(**
	Функции OpenGL со скалярным аргументом float (GLfloat), Windows x64 ([ms64]). Вариант ModWin (ADR 0127) модуля Linux
	Gl3d/Mod/GlRaw.cp: на Linux компилятор не кладёт SHORTREAL в xmm для [ccall] и аргументы объявлены REAL; у [ms64]
	(Ms64PreCall) float идёт в xmm своей позиции, поэтому подписи прямые — SHORTREAL. Gl3dGlf даёт те же публичные подписи.
**)

	TYPE PTranslatef* = PROCEDURE [ms64] (x, y, z: SHORTREAL);	(** glTranslatef по адресу (Gl3dTest.Raw): SHORTREAL прямо, без обхода *)

	PROCEDURE [ms64] ClearColor* ["glClearColor"] (r, g, b, a: SHORTREAL);
	PROCEDURE [ms64] Color3f* ["glColor3f"] (r, g, b: SHORTREAL);
	PROCEDURE [ms64] Color4f* ["glColor4f"] (r, g, b, a: SHORTREAL);
	PROCEDURE [ms64] Normal3f* ["glNormal3f"] (x, y, z: SHORTREAL);
	PROCEDURE [ms64] Vertex3f* ["glVertex3f"] (x, y, z: SHORTREAL);
	PROCEDURE [ms64] TexCoord2f* ["glTexCoord2f"] (s, t: SHORTREAL);
	PROCEDURE [ms64] Translatef* ["glTranslatef"] (x, y, z: SHORTREAL);
	PROCEDURE [ms64] Rotatef* ["glRotatef"] (angle, x, y, z: SHORTREAL);
	PROCEDURE [ms64] Scalef* ["glScalef"] (x, y, z: SHORTREAL);
	PROCEDURE [ms64] LineWidth* ["glLineWidth"] (width: SHORTREAL);
	PROCEDURE [ms64] PointSize* ["glPointSize"] (size: SHORTREAL);
	PROCEDURE [ms64] PolygonOffset* ["glPolygonOffset"] (factor, units: SHORTREAL);
	PROCEDURE [ms64] Lightf* ["glLightf"] (light, pname: INTEGER; param: SHORTREAL);
	PROCEDURE [ms64] Materialf* ["glMaterialf"] (face, pname: INTEGER; param: SHORTREAL);
	PROCEDURE [ms64] Fogf* ["glFogf"] (pname: INTEGER; param: SHORTREAL);
	PROCEDURE [ms64] TexParameterf* ["glTexParameterf"] (target, pname: INTEGER; param: SHORTREAL);

END Gl3dGlRaw.
