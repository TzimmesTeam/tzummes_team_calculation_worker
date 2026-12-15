# Расчётный воркер Cashflow и PV

## Нативный воркер Cashflow

Воркер читает бинарные задачи
из `calc.cashflow.v3.tasks` через durable `cashflow-v3` и пишет события в
`calc.cashflow.v3.events`. CMake генерирует код в каталоге сборки из
[локальной копии схемы](contracts/cashflow.proto). Источник схемы находится в
`infrastructure/contracts`. Обновление выполняется командой `make contracts`
в Infrastructure. YaFF используется локально для ставок.

Один C++-процесс читает закреплённый Parquet из S3, передаёт денежные потоки в PV через Arrow и записывает оба результата в PostgreSQL. Формулы берутся из существующих ядер. Cashflow сохраняет прежнюю точность в шесть знаков, PV — восемь. Для нескольких потоков одного типа и даты используется стабильный `flow_seq`.

- Задачи `calc.cashflow.v3.tasks` содержат идентификаторы попытки, исходный объект и объект кривых с закреплёнными ревизиями, размер исходного объекта и диапазон row groups.
- Воркер записывает обе таблицы через бинарный COPY. Маркер `worker_results.completed_attempts` фиксируется той же транзакцией. Повтор задачи с уже записанным `task_id` переиспользует маркер, после чего воркер публикует событие и подтверждает доставку.
- События `calc.cashflow.v3.events` содержат `task_id` и один из вариантов `progress`, `success`, `failure`. При временных сбоях задача доставляется повторно.
- После принятия попытки Control Plane возвращает `results_ready=true`. SQL-читатель получает данные из `worker_results.accepted_cashflow` и `worker_results.accepted_pv` по `run_id`.


Dockerfile собирается из общего корня, где находятся оба воркера. Сервис требует миграции Control Plane по `0005_task_progress.sql` включительно, затем миграции результатов из `infrastructure/migrations/worker/`. Протокол и стенд описаны в [документации интеграции](../infrastructure/docs/integration.md).

| Переменная | Назначение |
|---|---|
| `DB_DSN` | PostgreSQL с правами на запись результатов попытки |
| `NATS_URL`, `NATS_STREAM`, `NATS_PREFIX`, `NATS_CONSUMER` | Подключение и durable JetStream. Стандартные значения `nats://nats:4222`, `CONTROL_PLANE`, `calc`, `cashflow-v3` |
| `S3_ENDPOINT`, `AWS_REGION`, `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`, `AWS_SESSION_TOKEN` | Path-style S3 с SigV4. Токен опционален |
| `WORKER_THREADS`, `WORKER_MAX_ACTIVE` | Общий пул CPU и предел активных задач. По умолчанию 4 и 2 |
| `WORKER_PIN_THREADS` | На Linux закрепляет команды OpenMP по разрешённому CPU-набору. По умолчанию `false` |
| `WORKER_MEMORY_BYTES`, `WORKER_BATCH_ROWS`, `WORKER_FOOTER_CACHE_BYTES` | Бюджет задач, размер декодируемого Arrow-пакета и отдельный лимит кеша footer. По умолчанию 256 МиБ, 64 строки и 8 МиБ |
| `WORKER_ACK_WAIT_MS`, `WORKER_DB_TIMEOUT_MS`, `WORKER_S3_TIMEOUT_MS` | Дедлайн JetStream ACK, таймаут команды PostgreSQL и таймаут S3. По умолчанию 60, 300 и 30 секунд |
| `WORKER_ENGINE_VERSION` | Версия, которую поддерживает воркер. По умолчанию `v2.1` |
| `RATES_FILE`, `RATES_YAFF_FILE` | Обязательный JSON с историей индикаторов в долях единицы. Необязательный кеш YaFF должен соответствовать тому же снимку. |
| `FLOAT_RATE_FORMAT` | `spread` по умолчанию. В режиме `all_in` спред равен interest_rate минус base_indicator_rate. История ограничена отчётной датой. |
| `PREPAYMENT_FILE` | JSON с revision и месячными долями от 0 до 1 в monthly_rates или mai_account_rates. Явный prepayment_schedule работает и без файла. |
| `WORKER_BASELINE_IO` | При `true` печатает счётчики S3 и тайминги стадий |
| `WORKER_FULL_READ` | При `true` читает вход целиком для сравнения с диапазонным чтением |
| `WORKER_PV_MODE` | `auto`, `scalar` или `simd`. Принудительный SIMD требует поддержки CPU |

Движок v2.1 проверяет дату каждой строки, делит ACT/ACT ISDA на границах лет и возвращает дни отдельного периода. Событие `progress` с `processed_deals` сообщает о старте и продвижении попытки. При ошибках `invalid_input` и `deal_too_large` Control Plane завершает расчёт. Бюджет ограничивает буферы и графики, полный RSS включает также библиотеки, стеки и аллокаторы.

## Структура

В `include/cashflow/` лежат заголовки, в `src/` — реализации с теми же именами каталогов. Зависимости направлены от адаптеров к прикладному слою и далее к предметной области.

| Слой | Ответственность |
|---|---|
| [domain](include/cashflow/domain) | Договор, расчёт потоков, календарь и ставки. Политику досрочного погашения можно передать в `calculate`. По умолчанию расчёт договорный, без досрочного погашения. |
| [application](include/cashflow/application) | Модель задачи, ограничение блока, остановка, прогресс и повтор вычисления. [process_batch](src/application/process_batch.cpp) принимает операции через функции. Ошибка записи прерывает попытку. |
| [adapters](src/adapters) | JetStream передаёт задачу через `ExecuteTask`. Конвейер Arrow получает [источник снимков и фабрику записи](include/cashflow/adapters/arrow/ports.hpp). Реализации работают с Parquet в S3 и PostgreSQL. |
| [main.cpp](src/main.cpp) | Читает конфигурацию, связывает зависимости, запускает рабочие потоки, обрабатывает остановку. |

Для нового источника реализуйте `SnapshotSource`. Для новой БД реализуйте `AttemptWriter` с откатом незавершённой попытки. Подключите реализацию в точке сборки. Тесты прикладного слоя подменяют операции без запуска сети и БД.

## Сборка

Для проверки ядра нужны CMake от 3.18, C++20 и доступ к GoogleTest при первой сборке.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure --no-tests=error
```

Сервис использует библиотеку PV из соседнего репозитория. Для полной сборки нужны PyArrow 26.0.1, libcurl, libpq, libnats, protoc и libprotobuf-dev версии 3.15 или новее, OpenMP, YaFF. Точные зависимости указаны в [CI](.github/workflows/build.yml).

```bash
arrow=$(python -c 'from pathlib import Path; import pyarrow; print(Path(pyarrow.__file__).parent)')
cmake -S . -B build-service -DCMAKE_BUILD_TYPE=Release -DBUILD_WORKER_SERVICE=ON -DARROW_ROOT="$arrow"
cmake --build build-service --parallel 2
ctest --test-dir build-service --output-on-failure --no-tests=error
docker build -f Dockerfile ..
```

Путь к PV задаётся через `PV_SOURCE_DIR`. Исполняемый файл — `build-service/cashflow-worker`. Конфигурация Compose находится в Infrastructure.

## Выпуск

[CI](.github/workflows/ci.yaml) проверяет структуру, направление зависимостей, clang-format 18.1.8, ASan/UBSan, Release и Docker. Для закрытых соседних репозиториев задайте `ZIMMES_REPO_READ_TOKEN` с правом чтения PV и Control Plane. Перед запуском CI Cashflow обновите основную ветку PV до совместимого CMake API. При аннотированном теге вида `v1.2.3` с сообщением и файлом `docs/release/v1.2.3.md` публикуются образ GHCR и GitHub Release.
