MODULE Gl3d_devEgl;
(** Тесты своего EGL в Gl3dWin (Linux, ADR 0136 и п.53) без окна: масштаб HiDPI из GDK_SCALE и Xft.dpi, разбор строки ресурсов X,
	выбор пути открытия переменной GL3D_PATH. Окно, буфер в физических пикселях и GL_RENDERER на каждой карте — tools/test-gl3d-egl.sh
	(Gl3dTest.HiDpi, нужен экран). *)

	IMPORT Win := Gl3dWin, UnitAssert;

	PROCEDURE TestScaleOf*;
	BEGIN
		UnitAssert.EqualInt(1, Win.ScaleOf("", 0), "нет ни GDK_SCALE, ни Xft.dpi — 1");
		UnitAssert.EqualInt(1, Win.ScaleOf("", 96), "96 dpi — 1");
		UnitAssert.EqualInt(2, Win.ScaleOf("", 192), "192 dpi — 2");
		UnitAssert.EqualInt(1, Win.ScaleOf("", 144), "144 dpi — 1 (целый масштаб вниз, как GDK на X11)");
		UnitAssert.EqualInt(3, Win.ScaleOf("", 288), "288 dpi — 3");
		UnitAssert.EqualInt(2, Win.ScaleOf("2", 96), "GDK_SCALE главнее Xft.dpi");
		UnitAssert.EqualInt(1, Win.ScaleOf("1", 192), "GDK_SCALE=1 при 192 dpi — 1");
		UnitAssert.EqualInt(2, Win.ScaleOf("x", 192), "негодный GDK_SCALE не в счёт");
		UnitAssert.EqualInt(2, Win.ScaleOf("0", 192), "GDK_SCALE=0 не в счёт");
		UnitAssert.EqualInt(4, Win.ScaleOf("9", 96), "не больше 4");
		UnitAssert.EqualInt(4, Win.ScaleOf("", 2000), "не больше 4 и от dpi")
	END TestScaleOf;

	PROCEDURE TestXftDpi*;
	BEGIN
		UnitAssert.EqualInt(192, Win.XftDpi("Xft.dpi:" + 9X + "192" + 0AX), "Xft.dpi 192");
		UnitAssert.EqualInt(144, Win.XftDpi("Xcursor.size: 24" + 0AX + "Xft.dpi:  144.5" + 0AX + "Xft.hinting: 1" + 0AX), "в середине, дробное");
		UnitAssert.EqualInt(0, Win.XftDpi("Xcursor.size: 24" + 0AX), "нет Xft.dpi — 0");
		UnitAssert.EqualInt(0, Win.XftDpi(""), "пусто — 0");
		UnitAssert.EqualInt(0, Win.XftDpi("Xft.dpi 192" + 0AX), "без двоеточия — не то имя");
		UnitAssert.EqualInt(0, Win.XftDpi("MyXft.dpi: 192" + 0AX), "только с начала строки");
		UnitAssert.EqualInt(120, Win.XftDpi("*.dpi: 96" + 0AX + "Xft.dpi: 120"), "без перевода строки в конце")
	END TestXftDpi;

	PROCEDURE TestPathOf*;
	BEGIN
		UnitAssert.EqualSet({Win.pathSdlEgl, Win.pathEgl, Win.pathGlx}, Win.PathOf(""), "по умолчанию — все три");
		UnitAssert.EqualSet({Win.pathSdlEgl}, Win.PathOf("sdl-egl"), "sdl-egl");
		UnitAssert.EqualSet({Win.pathEgl}, Win.PathOf("egl"), "egl — только свой EGL");
		UnitAssert.EqualSet({Win.pathGlx}, Win.PathOf("glx"), "glx");
		UnitAssert.EqualSet({}, Win.PathOf("vulkan"), "неизвестное — ни одного (Open откажет с причиной)")
	END TestPathOf;

	PROCEDURE TestPhysical*;
		VAR lw, lh, s: INTEGER;
	BEGIN
		Win.Logical(2560, 1440, 2, lw, lh, s); UnitAssert.EqualInt(1280, lw, "ширина окна"); UnitAssert.EqualInt(720, lh, "высота окна");
		UnitAssert.EqualInt(2, s, "масштаб");
		Win.Logical(641, 481, 2, lw, lh, s); UnitAssert.EqualInt(320, lw, "нечётная ширина вниз"); UnitAssert.EqualInt(240, lh, "высота");
		Win.Logical(800, 600, 1, lw, lh, s); UnitAssert.EqualInt(800, lw, "масштаб 1"); UnitAssert.EqualInt(1, s, "1");
		Win.Logical(1, 1, 2, lw, lh, s); UnitAssert.EqualInt(1, lw, "не меньше 1"); UnitAssert.EqualInt(1, s, "окно в 1 пиксель — масштаб 1")
	END TestPhysical;

END Gl3d_devEgl.
