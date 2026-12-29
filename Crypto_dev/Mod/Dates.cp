MODULE Crypto_devDates;
(** Тесты CryptoAosDates: перенос по годам и месяцам на 29 февраля и концы месяцев. *)

	IMPORT D := CryptoAosDates, UnitAssert;

	PROCEDURE Set (VAR dt: D.DateTime; y, m, d: INTEGER);
	BEGIN dt.year := y; dt.month := m; dt.day := d; dt.hour := 12; dt.minute := 0; dt.second := 0
	END Set;

	PROCEDURE Check (IN dt: D.DateTime; y, m, d: INTEGER; IN msg: ARRAY OF CHAR);
	BEGIN
		UnitAssert.EqualInt(y, dt.year, msg + " year");
		UnitAssert.EqualInt(m, dt.month, msg + " month");
		UnitAssert.EqualInt(d, dt.day, msg + " day");
		UnitAssert.True(D.ValidDateTime(dt), msg + " valid")
	END Check;

	PROCEDURE TestAddYearsFeb29*;
		VAR dt: D.DateTime;
	BEGIN
		Set(dt, 2024, 2, 29); D.AddYears(dt, 1); Check(dt, 2025, 2, 28, "2024-02-29 +1y");
		Set(dt, 2024, 2, 29); D.AddYears(dt, 4); Check(dt, 2028, 2, 29, "2024-02-29 +4y");
		Set(dt, 2024, 2, 29); D.AddYears(dt, -1); Check(dt, 2023, 2, 28, "2024-02-29 -1y");
		Set(dt, 2000, 2, 29); D.AddYears(dt, 100); Check(dt, 2100, 2, 28, "2000-02-29 +100y");
		Set(dt, 2023, 3, 31); D.AddYears(dt, 1); Check(dt, 2024, 3, 31, "2023-03-31 +1y")
	END TestAddYearsFeb29;

	PROCEDURE TestAddMonthsEndOfMonth*;
		VAR dt: D.DateTime;
	BEGIN
		Set(dt, 2023, 1, 31); D.AddMonths(dt, 1); Check(dt, 2023, 2, 28, "2023-01-31 +1m");
		Set(dt, 2024, 1, 31); D.AddMonths(dt, 1); Check(dt, 2024, 2, 29, "2024-01-31 +1m");
		Set(dt, 2024, 2, 29); D.AddMonths(dt, 12); Check(dt, 2025, 2, 28, "2024-02-29 +12m");
		Set(dt, 2024, 3, 31); D.AddMonths(dt, -1); Check(dt, 2024, 2, 29, "2024-03-31 -1m");
		Set(dt, 2024, 5, 31); D.AddMonths(dt, 1); Check(dt, 2024, 6, 30, "2024-05-31 +1m");
		Set(dt, 2024, 1, 15); D.AddMonths(dt, 14); Check(dt, 2025, 3, 15, "2024-01-15 +14m")
	END TestAddMonthsEndOfMonth;

	PROCEDURE TestAddDays*;
		VAR dt: D.DateTime;
	BEGIN
		Set(dt, 2024, 2, 28); D.AddDays(dt, 1); Check(dt, 2024, 2, 29, "2024-02-28 +1d");
		Set(dt, 2024, 2, 29); D.AddDays(dt, 366); Check(dt, 2025, 3, 1, "2024-02-29 +366d")
	END TestAddDays;

END Crypto_devDates.
