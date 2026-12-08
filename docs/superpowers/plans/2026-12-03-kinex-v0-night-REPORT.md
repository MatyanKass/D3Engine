# Kinex v0.0.1 — итог ночи (2026-12-03)

План: `2026-12-03-kinex-v0-night.md`. Всё в отдельных ветках, в `main`/рабочие ветки **ничего не слито** — ждёт решения владельца.

## Где что лежит

| Что | Репозиторий / ветка | Папка на диске |
|---|---|---|
| Движок Kinex (ядро, команды, сцена, рантайм, Box2D, Luau, MCP, скиллы) | `MatyanKass/D3Engine` → `feat/engine-v0` | `D:\Projects\D3Engine-engine` |
| 2D-свет D3 Graphics (`d3graphics2d`) | `MatyanKass/D3Graphics` → `feat/2d-light` (поверх `feat/raytracing`) | `D:\Projects\D3Graphics-2d` |
| Трассировка лучей 3D в D3 Graphics | `MatyanKass/D3Graphics` → `feat/raytracing` | `D:\Projects\D3Graphics` |
| Splash Lab (заставки) | `MatyanKass/D3Engine` → `main`, `prototypes/splash/` | артефакт по прежней ссылке |
| Зеркало зависимостей для офлайн-сборки | — | `D:\Projects\_deps` |

## Сверка

| Задача | Статус | Доказательство |
|---|---|---|
| E1 каркас, ядро, детерминированная математика | DONE | тесты core |
| E2 реестр команд, журнал, undo/redo, why, манифест | DONE | `manifest_matches_checked_in_file` и др. |
| E3 сцена 2D, JSON-папка, describe | DONE | `roundtrip_json_identical`, `scene_load_parent_cycle_error` |
| E4 окно SDL3, Vulkan-спрайты, 2D-свет, Box2D, Luau, `kinex run/shot` | DONE | `physics_determinism_hash`, `headless_screenshot_no_window`, кадр проверен глазами |
| E5 MCP stdio + скиллы + docs/mcp.md | DONE | e2e `kinex --mcp`, скриншот через MCP проверен |
| G1–G3 2D-оптика (CPU-эталон, GPU, текст→геометрия) | DONE | 16+9+7+4 тестов, GPU = CPU ±0.1 px |
| S1/S2 заставки 2D 1440p 120 FPS (5 штук) + Splash Lab | DONE | ffprobe, разница соседних кадров ≤0.16/255 |
| Q1 безопасность | DONE | 10 подтверждённых уязвимостей исправлено, у каждой тест |
| Q2 скорость | DONE | 2D-свет 1080p: 0.9–3.3 мс (было 24–120); движок 1080p: 1.83 мс кадр, CPU 0.52 мс |
| Q3 ошибки, ASan, валидация, фаззинг | DONE | 78/78 debug/release/asan; Vulkan + sync validation 0/0 |

Финальная проверка (сам, утром): `build.cmd win-release` → **100% tests passed out of 78**; `kinex shot templates/2d-empty` → 0 ошибок скриптов, 0 ошибок валидации, картинка корректна.

## WEAK (работает, но неполно)

- Undo — один линейный стек; фильтр «откатить только агента» и конфликты (спец. 4.11) не сделаны.
- `scene.describe` считает касания по габаритам, не по реальной форме.
- Детерминизм проверен только на x64; совпадение с arm64 (Android) не проверено.
- `predict` в MCP — только физика, скрипты в предрасчёте не выполняются.
- Скриншоты через MCP — без текстовых подписей (рендер ещё не умеет текст).
- Демо-сцена «призма» в реальном времени стала 8 мс (после правок второго круга заставок) — не оптимизировано.
- Заставки: «Призма» сильнее всех; «Зеркала» немного «лабораторные»; «Багрянец» спокойный.

## NOT-DONE (вне объёма этой ночи)

Редактор (ImGui), сборка под Android (есть только пресет), VR, 3D-режим, 2D+, C#/C++-скрипты, визуальные ноды, эксперимент с форматом сцены, D3 Sound в движке, D3 Physics (владелец делает сам; в движке — интерфейс `IPhysics2D`).

## Ждёт владельца

1. Слить `feat/engine-v0` → `main` в D3Engine?
2. Слить `feat/raytracing` и `feat/2d-light` в рабочую ветку D3Graphics?
3. Проверить MCP в живую: `claude mcp add kinex -- D:\Projects\D3Engine-engine\build\win-release\apps\kinex\kinex.exe --mcp <папка проекта>` (см. `docs/mcp.md`).
4. Посмотреть заставки в Splash Lab (5 роликов «· D3 Graphics 2D»).
