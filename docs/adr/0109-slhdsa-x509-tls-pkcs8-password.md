# 0109. SLH-DSA в X.509 и TLS 1.3, закрытые ключи PKCS#8 под паролем (PBES2)

Статус: принято (решения исполнителя по поручению «крипто, CNSA»; ветка `pqcert`). Опирается на ADR 0081 и 0082
(инвентарь CNSA и предупреждения), 0087–0090 (ML-DSA, SLH-DSA, ML-DSA в TLS 1.3), 0100, 0102 (SLH-DSA не входит в
CNSA 2.0), 0103 и 0104 (смена сертификата, срок, CRL в `ActorVTls`).

## Задача

1. SLH-DSA (FIPS 205) жил только как библиотека (ADR 0088): подписи кода и пакетов. Нужны сертификаты X.509 с
   ключом и подписью SLH-DSA (разбор, проверка подписи цепочки, выпуск скриптом `tools/vtls-certs.sh`) и схемы
   подписи SLH-DSA в `CertificateVerify` TLS 1.3.
2. Закрытый ключ ML-DSA в PKCS#8 с паролем (`EncryptedPrivateKeyInfo`, PBES2) — чтение и запись; ADR 0090 оставил это в
   «Не сделано».

## Источники (проверены 05.12.2026)

- **OID и форматы X.509 — RFC 9909** («Algorithm Identifiers for SLH-DSA», rfc-editor.org/rfc/rfc9909.txt): 12 наборов
  под `2.16.840.1.101.3.4.3`: `.20`–`.25` — SLH-DSA-SHA2-128s, 128f, 192s, 192f, 256s, 256f; `.26`–`.31` — SHAKE в
  том же порядке. Параметры `AlgorithmIdentifier` отсутствуют. Открытый ключ в `subjectPublicKey` — сырые `PK.seed ||
  PK.root` (2n байт). Закрытый ключ PKCS#8: `privateKey` — сами `SK.seed || SK.prf || PK.seed || PK.root` (4n байт) без
  вложенного OCTET STRING (раздел 7). Подпись сертификата — чистый SLH-DSA с пустым контекстом по всему
  `TBSCertificate`. Примеры RFC (приложение C: ключи и самоподписанный сертификат id-slh-dsa-sha2-128s) — независимые
  векторы тестов.
- **Схемы подписи TLS 1.3 — draft-reddy-tls-slhdsa-02** (18.11.2025, datatracker.ietf.org/doc/draft-reddy-tls-slhdsa;
  значения те же, что в версиях -00 и -01): `slhdsa_sha2_128s` 0x0911, `128f` 0x0912, `192s` 0x0913, `192f` 0x0914,
  `256s` 0x0915, `256f` 0x0916, `slhdsa_shake_128s` 0x0917, `128f` 0x0918, `192s` 0x0919, `192f` 0x091A, `256s`
  0x091B, `256f` 0x091C. Тот же ряд внёс OpenSSL (коммит 4a08aa13 от 23.06.2026, `TLSEXT_SIGALG_slhdsa_sha2_128s
  0x0911`). Драфт не задаёт контекст подписи; берём пустой, как OpenSSL и как ML-DSA в ADR 0090. Номера в реестре
  IANA на дату не закреплены (колонка «Recommended» — N): при смене номеров правятся три константы
  (`SigSlhDsaFirst`, `SigSlhDsaLast`, порядок в `SlhDsaSetOf`).
- **PBES2 — RFC 8018 (PBKDF2, PBES2), RFC 5958 (EncryptedPrivateKeyInfo), RFC 5084 (AES-GCM в CMS и PKCS: GCMParameters).**

## Решение

### SLH-DSA в X.509 (`CryptoX509`)

1. `KeySlhDsa`, `SigSlhDsa`; в `Certificate` — `slhdsaSet` (набор по `CryptoSLHDSA`: 0 SHA2-128s, 1 SHAKE-128s, 2
   SHA2-128f, …) и `slhdsaKey`. Разбор `SubjectPublicKeyInfo` отвергает параметры и неверную длину ключа; разбор
   алгоритма подписи — по OID; внутренний и внешний `AlgorithmIdentifier` обязаны совпасть (как у остальных). Имя в
   `hashName` — `SLH-DSA-S2-128s` / `SLH-DSA-K-128s` (поле на 16 знаков).
2. `CheckSignature`: подпись SLH-DSA проверяется ключом издателя того же набора, длина подписи точная, контекст пустой.
   `SameKey` сравнивает ключи SLH-DSA — доверенный корень узнаётся как у остальных видов.
3. Закрытый ключ: `ReadDerSlhDsaPrivateKey`, `ReadPemSlhDsaPrivateKey` (PKCS#8 по RFC 9909). Открытая часть
   пересчитывается из `SK.seed`, `SK.prf`, `PK.seed` (`CheckSlhDsaKey`, один KeyGen, доли секунды) и обязана
   совпасть: ключ с чужим `PK.root` отвергается при чтении. Запись — `WriteDerSlhDsaPrivateKey`.
4. Запись ML-DSA: `WriteDerMlDsaPrivateKey` в трёх формах (`FormSeed`, `FormExpanded`, `FormBoth`); общие
   `DerToPem`, `PemBlockToDer`.
5. `CryptoCnsa` не менялся: `SchemeOk` не знает SLH-DSA, `CertKeyCnsa` отвергает неизвестный вид ключа — в режиме CNSA
   сертификат и схема SLH-DSA отвергаются у обеих сторон (ADR 0102).
6. Размер: `MaxPem` (16384) прежний, поэтому через PEM читается сертификат до 12 КБ DER — подписанный SLH-DSA-128s
   (около 8,2 КБ) или любым коротким алгоритмом. Сертификат, подписанный наборами `f` и 192s/256s (16–50 КБ), через
   `ReadCert` по DER разбирается и проверяется, по PEM — нет.

### SLH-DSA в TLS 1.3 (`CryptoTLS`)

7. Кодовые точки 0x0911–0x091C известны `SchemeBit` (биты 10–21) и разбору `signature_algorithms`. **Согласуются и
   подписываются только схемы, у которых `CertificateVerify` помещается в одну запись TLS:** в рукопожатии нет
   фрагментации сообщений (приём и отправка рассчитаны на сообщение в одной записи, 16384 байта), поэтому подходят
   только 128s и 192s (подписи 7856 и 16224 байта; `SlhDsaTlsOk`), в обоих вариантах хеша — `0x0911`, `0x0917`,
   `0x0913`, `0x0919`. Варианты `f` и 256s в сертификатах годятся, в TLS — нет. `MaxSignatureLength` поднят с 5000 до
   16300.
8. Клиент в `signature_algorithms` по умолчанию называет эти четыре схемы после ML-DSA (13 схем вместо 9; в режиме
   CNSA список прежний — 3 схемы), сервер называет их в `CertificateRequest` (TLS 1.3). Сервер с ключом SLH-DSA
   выбирает схему набора сертификата, если клиент её назвал; набор ключа обязан совпасть с набором сертификата, а
   `PK.seed || PK.root` ключа — с ключом сертификата (дёшево, без KeyGen), иначе `handshake_failure`. Подпись —
   `CryptoSLHDSA.SignRandom` (hedged). Клиент с ключом SLH-DSA подписывает так же. Проверка — по ключу сертификата:
   набор сертификата и схемы совпадают, длина подписи точная.
9. Загрузка ключей: `LoadSlhDsaPrivateKeyPem/File(…, pw)`, `LoadClientSlhDsaPrivateKeyPem/File(…, pw)`. Пароль
   читается только у «ENCRYPTED PRIVATE KEY», у «PRIVATE KEY» не читается (передавать `""`).
10. Найденный по пути дефект: `SendClientFlight13` считал, что у клиента нет сертификата, если нет ключа RSA или EC, —
    клиентский сертификат ML-DSA (ADR 0090) на деле не отправлялся. Теперь учитываются ключи ML-DSA и SLH-DSA;
    `Crypto_devTlsMlDsa.TestMutual` — проверка.
11. `ActorVTls`: ключ узла — ECDSA или SLH-DSA (читается, если не ECDSA); `Match` для `Rotate` сверяет и ключ SLH-DSA.
    Паролей у ключей узла нет (файлы `tools/vtls-certs.sh` без шифрования).
12. `tools/vtls-certs.sh --slhdsa КАТАЛОГ УЗЕЛ...`: тот же состав файлов, ключи SLH-DSA-SHA2-128s, подпись без хеша
    (`default_md = default`). Нужен openssl 3.5 и новее; без него скрипт отказывается с кодом 2. Несовместим с
    `--cnsa`. Ветка прогнана с openssl 3.5.10 (`OPENSSL=…/openssl35`: корень и лист выданы и проверены `Crypto_devO35.TestVtlsChain`); тот же путь по сертификатам, собранным
    кодом, проверяет `Actor_devVTls.TestProcSlhDsa`.

### Закрытые ключи PKCS#8 под паролем (`CryptoPKCS8`, новый модуль)

13. `EncryptedPrivateKeyInfo` с PBES2: PBKDF2 с HMAC-SHA-256, -384 или -512 (hmacWithSHA1 при чтении не принимается:
    умолчание RFC 8018 — SHA-1, а не его отсутствие — отказ `ErrUnsupported`), шифр AES-256-CBC с дополнением PKCS#7
    (IV 16 байт) или AES-256-GCM (nonce 12, тег 16 в конце шифртекста, `aes-ICVlen` 12–16, по умолчанию 12).
    `keyLength` в параметрах — необязателен, но обязан быть 32. Число итераций при чтении от 1 до 20 000 000 (чужой
    файл не держит процессор часами), по умолчанию при записи — 600 000 (OWASP 2023; цена — несколько секунд ПО).
    Соль 1–256 байт; при записи соль и IV — из `CryptoFortunaRng` (`EncryptDet` с явными — для векторов).
14. API: `Pbkdf2`, `Encrypt`, `EncryptDet`, `Decrypt` (работают с DER, PEM — `CryptoX509.DerToPem`/`PemBlockToDer`).
    Неверный пароль: у GCM — тег (`ErrBadPassword`), у CBC — дополнение (один шанс из 256 пройти случайно: тогда
    дальше PKCS#8 не разберётся). Открытый результат — обычный PKCS#8, его читают `ReadDer…PrivateKey`.
15. `Context.LoadMlDsaPrivateKeyPemPw/FilePw`, `LoadClientMlDsaPrivateKeyPemPw/FilePw` — как старые `LoadMlDsa…`, но
    «ENCRYPTED PRIVATE KEY» расшифровывается паролем.

## Проверка

- `Crypto_devPKCS8` (8 тестов): PBKDF2 против `hashlib` (в том числе векторы RFC 7914, раздел 11), EncryptedPrivateKeyInfo
  ключа EC P-256 от **openssl 3.0.13** (`pkcs8 -topk8 -v2 aes-256-cbc -v2prf hmacWithSHA256/384/512`) расшифровывается в
  тот же PKCS#8, что `-nocrypt`; ключ ML-DSA-44 в PBES2 (CBC и GCM, SHA-256/384/512, пароль с кириллицей и пустой),
  собранный независимо на Python (`Crypto_dev/Vectors/make-pkcs8.py`, `hashlib` и `cryptography`), расшифровывается и
  даёт тот же ключ, что KeyGen из seed; `EncryptDet` даёт те же байты, что Python; круговой обход всех шести сочетаний;
  запись ML-DSA в трёх формах; цепочка запись — шифрование — PEM — разбор — расшифровка; обрубки, итерации 0,
  hmacWithSHA1, не PBES2.
- `Crypto_devX509Slh` (3): сертификат, открытый и закрытый ключ из приложения C RFC 9909 (разбор, самоподпись, запись
  ключа в те же байты, порча подписи, TBS, ключа, PK.root, обрубок); цепочка корень SLH-DSA — лист SLH-DSA через
  `VerifyChain`, чужая подпись, чужое имя (`Crypto_devSlhCerts` собирает DER и подписывает).
- `Crypto_devTlsSlh` (5, ядро active): рукопожатие с SLH-DSA, клиентский сертификат SLH-DSA, режим CNSA отвергает,
  ключ не от сертификата, ключи под паролем (SLH-DSA и ML-DSA-65). `Crypto_devTlsMlDsa.TestMutual` — клиент ML-DSA.
- `Actor_devVTls.TestProcSlhDsa`: два узла с ключами SLH-DSA под корнем на ключе RFC, взаимная проверка по проводу.
- **Против openssl 3.5.10 (05.12.2026, сборка владельца `~/.local/openssl-3.5`):** `Crypto_devO35` (данные из `Crypto_dev/Vectors/make-o35.py`):
  самоподписанные сертификаты SLH-DSA-SHA2-128s и ML-DSA-65 от openssl разбираются и проверяются, порча отвергается; ключи
  PKCS#8 под паролем (PBES2, AES-256-CBC, PBKDF2-HMAC-SHA-256 и SHA-384, пароль UTF-8) расшифровываются в тот же PKCS#8, что
  openssl пишет без пароля, открытая часть ключа совпадает с сертификатом; корень и лист от `vtls-certs.sh --slhdsa`
  (скрипт с `OPENSSL=openssl35` отработал целиком) проверяются нашим кодом. Обратное направление (процедура
  `Crypto_devO35.Dump`, ручная проверка): `openssl verify` принял наш самоподписанный сертификат SLH-DSA; `openssl pkey -passin`
  прочитал наши ключи SLH-DSA (CBC, SHA-256) и ML-DSA-65 (CBC, SHA-384) под паролем и ключ ML-DSA в форме seed+expanded.
  `tools/test-crypto-mldsa-tls.sh` с этим openssl — 0 провалов (сервер и клиент mldsa44/65/87, три формы ключа, CNSA,
  сертификат клиента). Рукопожатие TLS с SLH-DSA против openssl не проверено: в 3.5.10 `list -tls-signature-algorithms`
  не называет схем slhdsa, они придут с коммитом 4a08aa13 (в 3.5 его нет). AES-256-GCM в PBES2 openssl-командой не пишется,
  GCM сверен только с независимой реализацией на Python. Ключи EC под паролем и PBKDF2 сверены раньше (openssl 3.0.13, hashlib).

## Рассмотренные варианты

- **Фрагментация сообщений рукопожатия ради всех 12 схем.** Отвергнуто здесь: правка приёма и отправки во всём
  автомате TLS (и в `CryptoTLSPush`) больше самой задачи, а 128s даёт полный путь. Дорога открыта: при фрагментации
  достаточно расширить `SlhDsaTlsOk`.
- **Сырой `privateKey` SLH-DSA с вложенным OCTET STRING (как у Ed25519, RFC 8410).** Отвергнуто: RFC 9909 пишет сырые
  4n байт, пример C.2 — без вложения.
- **Пароль в `LoadMlDsaPrivateKeyPem(pem)`.** Отвергнуто: сигнатура уже в ADR 0090 и у вызывающих; рядом — `…Pw`.
- **PBES2 в `CryptoX509`.** Отвергнуто: потянуло бы AES, GCM и SHA-384 в зависимости каждого теста, импортирующего
  X509 (13 строк `tools/tests.txt`); пароль нужен только Context и тестам, поэтому отдельный `CryptoPKCS8`.
- **Проверка согласованности ключа SLH-DSA не при чтении, а при подписи.** Отвергнуто: подпись с чужим корнем уходит
  партнёру и отвергается им без объяснения.

## Следствия

- Сертификаты и ключи SLH-DSA (SHA-2 и SHAKE, все 12 наборов) читаются и проверяются; ключи узлов кластера могут быть
  SLH-DSA-128s. Подпись в ПО занимает секунды (128s: около 5 с на подпись на машине разработки при нагрузке) — это
  цена за подписи без решётчатых допущений; для потока соединений годится ML-DSA.
- В режиме CNSA SLH-DSA отвергается везде (ADR 0102) — предупреждения `CryptoCnsa` не менялись.
- Не сделано: SLH-DSA `f` и 256s в `CertificateVerify` (нужна фрагментация), HashSLH-DSA в сертификатах (в RFC 9909
  есть OID `id-hash-slh-dsa-*`, в профиль сертификатов TLS они не входят), пароль ключа узла в `ActorVTls`, шифрование
  закрытых ключей RSA и ECDSA (`ReadPem…PrivateKey` читает только открытые), PBES1 и AES-128/192, рукопожатие TLS с SLH-DSA против openssl (в 3.5.10
  схем нет).
