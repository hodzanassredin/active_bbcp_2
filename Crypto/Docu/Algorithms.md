# Инвентарь алгоритмов Crypto и статус CNSA

Составлено 03.12.2026 по исходникам (ветка `web`), решение владельца по рекомендации NSA PP-26-4956 «Immediate Actions to Push
Toward Post-Quantum» (пункт 2). Старое не удалено и не отключено: оно работает, как работало, но при согласовании или первом
использовании в процессе пишется предупреждение `CryptoCnsa`, а у соединения TLS есть флаг «не CNSA» и список причин.

Статус «CNSA» здесь — принадлежность набору, который режим CNSA (`CryptoCnsa.SetStrict`, пункт 3 решения) оставляет разрешённым:
AES-256, SHA-384 и SHA-512, ML-KEM-1024 (с P-384 в TLS), ECDH и ECDSA на P-384, RSA и DH от 3072 бит, ML-DSA-87, LMS и XMSS.
Всё остальное — «не CNSA»: работает, но предупреждает; в режиме CNSA отвергается. По CNSA 2.0 FAQ (NSA, 2026) в NSS разрешены
только LMS и XMSS: HSS и XMSS^MT не разрешены, SLH-DSA в CNSA 2.0 не входит; подпись для NSS требует модуля с проверкой CMVP.

## Шифры (`CryptoCiphers.NewCipher`)

| Алгоритм | Модуль | Где используется | CNSA |
|---|---|---|---|
| AES-256 (GCM, CBC, CTR) | `CryptoAES`, `CryptoGcm` | TLS 1.3 `TLS_AES_256_GCM_SHA384`, TLS 1.2 ECDHE с AES-256-GCM | да |
| AES-128 | `CryptoAES` | TLS 1.3 `TLS_AES_128_GCM_SHA256`, TLS 1.2 AES-128-GCM и CBC | нет (128 бит) |
| ChaCha20-Poly1305 | `CryptoChaCha20` | TLS 1.3 и 1.2 | нет |
| DES, 3DES, RC4, IDEA, Blowfish, CAST | `CryptoDES`, `CryptoDES3`, `CryptoARC4`, `CryptoIDEA`, `CryptoBlowfish`, `CryptoCAST` | TLS 1.0–1.2 по явному `SetCipherSuites`; по умолчанию выключены | нет |

## Хеши и MAC (`CryptoHashes.NewHash`)

| Алгоритм | Модуль | Где используется | CNSA |
|---|---|---|---|
| SHA-384, SHA-512 | `CryptoSHA384`, `CryptoSHA512` | TLS 1.3 `..._SHA384`, подписи, HKDF/HMAC | да |
| SHA-256 | `CryptoSHA256` | TLS 1.3 расписание ключей для `TLS_AES_128_GCM_SHA256` и ChaCha20, подписи, PRF TLS 1.2 | нет |
| SHA-3 (224–512), SHAKE | `CryptoSHA3`, `CryptoKeccakSponge` | ML-KEM (SHA3-256/512, SHAKE128/256) | нет в списке хешей CNSA (внутри ML-KEM — часть FIPS 203) |
| SHA-1, MD5 | `CryptoSHA1`, `CryptoMD5` | PRF TLS 1.0/1.1, подписи сертификатов (проверка) | нет |
| HMAC, HKDF | `CryptoHMAC`, `CryptoHKDF` | TLS; статус по хешу | по хешу |

## Обмен ключами

| Алгоритм | Модуль | Где используется | CNSA |
|---|---|---|---|
| ML-KEM-1024 | `CryptoMLKEM` | библиотека; в TLS — группы SecP384r1MLKEM1024 (0x11ED) и MLKEM1024 (0x0202), режим CNSA (`Context.SetCnsa`, ADR 0082) | да |
| ML-KEM-512, ML-KEM-768 | `CryptoMLKEM` | библиотека; гибрид X25519MLKEM768 (0x11EC) в TLS 1.3, по умолчанию | нет |
| ECDH P-384 | `CryptoEC` | TLS 1.3 группа secp384r1, TLS 1.2 ECDHE, доля группы SecP384r1MLKEM1024 | да (в TLS 1.3 только внутри гибрида с ML-KEM-1024) |
| ECDH P-256 | `CryptoEC` | TLS 1.3 группа secp256r1, TLS 1.2 ECDHE | нет |
| X25519 | `CryptoX25519` | TLS 1.3, 1.2; доля гибрида | нет |
| DH 3072+ | `CryptoDiffieHellman` | библиотека (SSH-группы) | да |
| DH 1024 (`dh.ssh.group1`), 2048 (`dh.ssh.group14`) | `CryptoDiffieHellman` | библиотека | нет |
| RSA key transport (`TLS_RSA_WITH_*`) | `CryptoTLS` | TLS 1.0–1.2 по явному `SetCipherSuites`; по умолчанию выключен | нет (нет прямой секретности) |

## Подписи

| Алгоритм | Модуль | Где используется | CNSA |
|---|---|---|---|
| ECDSA P-384 с SHA-384 | `CryptoECDSA` | TLS, X.509 | да |
| ECDSA P-256 | `CryptoECDSA` | TLS, X.509 | нет |
| RSA PSS/PKCS#1 от 3072 бит с SHA-384 и выше | `CryptoRSA`, `CryptoPSS`, `CryptoPKCS1` | TLS, X.509 | да |
| RSA меньше 3072 бит, RSA с SHA-1, MD5 или SHA-256 | то же | TLS, X.509 | нет |
| Ed25519 | `CryptoEd25519` | TLS (проверка), X.509 | нет |
| ML-DSA-87 | `CryptoMLDSA` | библиотека; X.509 (ключ и подпись сертификата); TLS 1.3 CertificateVerify, схема 0x0906 (ADR 0090) | да |
| ML-DSA-44, ML-DSA-65 | `CryptoMLDSA` | библиотека; X.509; TLS 1.3, схемы 0x0904, 0x0905 | нет (предупреждение) |
| SLH-DSA (12 наборов FIPS 205) | `CryptoSLHDSA` | библиотека: подпись и проверка кода и пакетов (ADR 0088); X.509 — ключ и подпись сертификата, RFC 9909 (ADR 0109); TLS 1.3 CertificateVerify, схемы 0x0911, 0x0913, 0x0917, 0x0919 (SHA2/SHAKE 128s и 192s; `f` и 256s без фрагментации рукопожатия не помещаются в запись) | нет (в CNSA 2.0 не входит, FAQ NSA) |
| Закрытый ключ PKCS#8 под паролем | `CryptoPKCS8` | PBES2 (RFC 8018): PBKDF2-HMAC-SHA-256/384/512, AES-256-CBC и AES-256-GCM; ключи ML-DSA и SLH-DSA в TLS (`Load…Pw`, ADR 0109) | да (AES-256, SHA-384/512) |
| LMS (SHA-256, n = 32) | `CryptoLMS` | библиотека: проверка и подпись кода и пакетов со счётчиком листьев (ADR 0089, 0102) | да |
| HSS (несколько уровней LMS) | `CryptoLMS` | библиотека: проверка и подпись; ключи уровней выводятся из родителя | нет (в NSS не разрешён, FAQ NSA) |
| XMSS (SHA2-256, h = 10, 16, 20) | `CryptoXMSS` | библиотека: проверка и подпись со счётчиком листьев (ADR 0102) | да |
| XMSS^MT (20/2 … 60/12) | `CryptoXMSS` | библиотека: проверка и подпись; набор задаётся явно, OID в ключе сверяется | нет (в NSS не разрешён, FAQ NSA) |

## Протоколы

| Что | Где | CNSA |
|---|---|---|
| TLS 1.3 | `CryptoTLS` | да, с набором `TLS_AES_256_GCM_SHA384` и группой по CNSA |
| TLS 1.2 | `CryptoTLS` | нет |
| TLS 1.0, 1.1 | `CryptoTLS` (по явной политике) | нет |

## Предупреждения и флаг

- Подпись с состоянием (`CryptoLMS`, `CryptoXMSS`): счётчик листьев читается из хранилища `CryptoSigState` при каждом `Sign`
  и сохраняется там до вычисления подписи; потерянное, испорченное или чужое состояние — отказ подписывать. `CryptoCnsa.Note`
  помечает HSS и XMSS^MT, `CryptoCnsa.Warn` — подпись в ПО и состояние только в памяти.
- `CryptoCnsa.Note(алгоритм)` пишет одну строку `WARNING non-CNSA` в журнал (`StdLog`) на алгоритм за процесс и увеличивает счётчик
  (`CryptoCnsa.Count`); `CryptoCnsa.WarnHook` подменяет вывод. Вызывается из фабрик шифров и хешей, из конструкторов кривых `CryptoEC`,
  `CryptoX25519`, `CryptoEd25519`, `CryptoDiffieHellman` и `CryptoRSA` (размер ключа).
- `CryptoTLS.Connection.NegotiatedCnsa()` — TRUE, если версия, набор шифров, группа, схема подписи и ключ сертификата — все из
  списка CNSA; `NonCnsaReasons(OUT s)` — перечень отступлений словами. `CryptoTLSPush.Session.Cnsa()` — то же для автомата.
