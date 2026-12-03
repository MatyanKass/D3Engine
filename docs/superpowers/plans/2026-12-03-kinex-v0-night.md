# Kinex v0.0.1 (ночной прогон) — план реализации

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** первый сырой, но рабочий скелет Kinex (2D + MCP) + 2D-свет в D3 Graphics (зеркала, стекло, призма, вид «2D как 3D») + заставки призма/стекло/зеркала, отрендеренные этим 2D-светом в высоком качестве 120 FPS.

**Architecture:** три дорожки. G — библиотека `d3graphics2d` в репо D3Graphics (ветка `feat/2d-light` от `feat/raytracing`): 2D-перенос света на GPU (compute, Vulkan) + CPU-эталон. E — движок в репо D3Engine: ядро, реестр команд, сцена в JSON, 2D-рендер через `d3graphics2d`, Box2D, Luau, MCP по stdio, headless-скриншоты. S — заставки: 2D-сцены, рендер в PNG → MP4, замена роликов в Splash Lab.

**Tech Stack:** C++20, MSVC Build Tools 18 (`C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools`, через vcvars64), CMake + Ninja, Vulkan SDK 1.4.363 (`C:\VulkanSDK\1.4.363.0`, glslangValidator), SDL3 3.2.x, Box2D v3.1.x, Luau (последний релизный тег), nlohmann/json 3.11.3, doctest 2.4.11, stb_truetype — все через CMake FetchContent с точными тегами. ffmpeg (WinGet) для MP4.

**Spec:** `docs/specs/2026-12-02-d3engine-design.md` (+ для физики — `MatyanKass/D3Physics` план; в эту ночь не реализуется).

## Global Constraints

- Ядро и физика: детерминизм. MSVC `/fp:strict`, без `/fp:fast`; свои обёртки `d3::detmath::{sin,cos,sqrt}` в симуляции; фиксированный шаг 60 Гц; seed проекта.
- Каждое действие движка — команда реестра; MCP-инструменты, Lua-API и справка генерируются из него. Никаких «только-MCP» или «только-Lua» действий.
- Сцена — папка JSON-файлов (по файлу на сущность), стабильные id. Формат под вопросом (эксперимент позже) — держать загрузчик/сохранитель изолированно в одном модуле.
- Единицы API: метры, секунды, кг, радианы. 2D: X вправо, Y вверх, Z — порядок слоя.
- Безопасность MCP: только stdio/localhost, файловые операции только внутри папки проекта, Luau без `io/os/loadstring`, запуск процессов запрещён.
- Лицензия Apache-2.0 + `NOTICE` («Kinex (D3 Engine), автор MatyanKass»).
- Не коммитить сборки, кадры, MP4 и прочие большие бинарники (`build*/`, `_frames/`, `*.mp4` — в `.gitignore`). Коммиты явными путями. Пушить в свои ветки можно, в `main` D3Graphics/рабочую ветку — нет.
- Заставки: только 2D (без 3D-сцен). «Вид 3D» — через нормали/фаску в 2D-шейдинге, не через 3D-геометрию.
- Распределение времени ночи: ≈¼ на фичи, ≈¾ на тесты, багфиксы, оптимизацию на этой машине (GTX 1660).

## Review Focus

1. Луч, касательный к ребру стекла / ровно в вершину многоугольника — без NaN, без «утечки» света сквозь стенку. Тест: `light2d_grazing_vertex_no_nan`.
2. Полное внутреннее отражение и стекло внутри стекла (буква из стекла, луч изнутри) — энергия не растёт. Тест: `light2d_tir_energy_conserved`.
3. MCP: битый JSON, неизвестная команда, путь `..\..\Windows` в файловой команде — понятная ошибка, процесс жив. Тест: `mcp_rejects_path_escape`, `mcp_bad_json_keeps_running`.
4. Сцена с несуществующим родителем / циклом родителей в JSON — ошибка загрузки с именем файла, а не падение. Тест: `scene_load_parent_cycle_error`.
5. Headless на машине без окна и после потери устройства/ресайза в 0×0 — без вылета. Тест: `headless_screenshot_no_window`, `window_minimize_zero_extent`.

---

## Дорожка G — `d3graphics2d` (репо D3Graphics, ветка `feat/2d-light`)

### Task G1: CPU-эталон 2D-оптики

**Files:** Create `d3graphics2d/include/d3/g2d/optics.h`, `d3graphics2d/src/optics.cpp`, `tests/test_g2d_optics.cpp`; Modify `CMakeLists.txt` (цель `d3graphics2d`, тест `test_g2d`).

**Interfaces — Produces:**
- `struct Ray2 { vec2 o, d; float lambda_nm; float power; };`
- `enum class Surf { Diffuse, Mirror, Glass, Emissive, Absorber };`
- `struct Material2 { Surf kind; vec3 albedo; float ior_d; float abbe; float roughness; vec3 emission; };`
- `float ior_at(const Material2&, float lambda_nm);` (Коши по `ior_d` и числу Аббе; λ_d=587.6 нм, λ_F=486.1, λ_C=656.3)
- `float fresnel_dielectric(float cos_i, float n1, float n2);`
- `bool refract2(vec2 d, vec2 n, float eta, vec2& out);` (false при TIR)
- `vec3 wavelength_to_linear_srgb(float lambda_nm);` (CIE 1931 аппроксимация, сумма по видимому диапазону даёт белый)
- `struct Scene2; struct Hit2 { float t; vec2 n; int material; bool inside; }; bool intersect(const Scene2&, const Ray2&, Hit2&);` — фигуры: многоугольник (CCW), окружность, сегмент-зеркало; BVH по AABB.

- [ ] Тесты: `snell_45deg_glass` (n=1.5, 45° → asin(sin45/1.5) ±1e-5), `fresnel_normal_incidence` (0.04 ±1e-4 для 1.5), `tir_returns_false` (n 1.5→1, 60°), `ior_dispersion_order` (ior(450)>ior(550)>ior(650)), `white_sums_to_gray`, `mirror_reflection_angle`, плюс Review Focus 1–2.
- [ ] Реализация; все тесты зелёные; коммит.

### Task G2: GPU-перенос света (compute) + тональная обработка

**Files:** Create `d3graphics2d/include/d3/g2d/renderer2d.h`, `d3graphics2d/src/renderer2d.cpp`, `shaders/g2d_trace.comp`, `shaders/g2d_resolve.comp`, `shaders/g2d_common.glsl`; reuse `d3graphics/src/vk_context.cpp`.

**Interfaces — Produces:**
- `struct Light2 { enum Kind{Point, Beam, Spot}; vec2 pos, dir; float width, spread, power; float temperature_k; bool spectral; };`
- `struct RenderSettings2 { int width, height; int rays_per_frame; int max_bounces; float haze; float exposure_ev; bool accumulate; uint32_t seed; Quality quality; };` `enum class Quality { Realtime, Offline };`
- `class Renderer2D { bool init(VkContext&); void upload(const Scene2&); void render(const Camera2&, const RenderSettings2&, VkCommandBuffer); bool readback_rgba8(std::vector<uint8_t>&); double last_gpu_ms() const; };`
- Метод: трассировка лучей от источников (spectral: λ на луч), отражение/преломление/TIR по G1, на каждом сегменте пути — растеризация сегмента в аккумулятор (fixed-point `atomicAdd`, uint32 RGB) с весом рассеяния в дымке (`haze`); поверхности освещаются по попаданиям (диффузный отклик). Resolve: аккумулятор → HDR → AgX (взять из `shaders/` D3Graphics) → sRGB.
- «Вид 3D»: у формы есть `bevel` (ширина фаски) и `height`; resolve добавляет шейдинг поверхности по нормали из SDF-фаски (свет приходит с направлений, накопленных у границы) — блик на гранях букв, без 3D-геометрии.

- [ ] Тест `gpu_matches_cpu_reference` (сцена «луч → зеркало»: положение отражённого пятна совпадает с CPU в пределах 1 px; суммарная энергия ±2%); `light2d_grazing_vertex_no_nan` на GPU; `headless_render_png` (рендер 512×288 в PNG без окна).
- [ ] Бенчмарк `--bench-g2d`: 1920×1080, Realtime, печатает `gpu_ms`. Цель Realtime на GTX 1660 ≤ 4 мс/кадр при 2^18 лучей; Offline — без ограничения.
- [ ] Коммит.

### Task G3: Текст как геометрия

**Files:** Create `d3graphics2d/src/text_outline.cpp`, `d3graphics2d/include/d3/g2d/text.h`. stb_truetype через FetchContent (тег nothings/stb, конкретный коммит).

**Interfaces — Produces:** `std::vector<Polygon2> text_to_polygons(const std::string& utf8, const std::string& font_path, float height_m, float flatness);` (дуги Безье → ломаные, дыры букв — отдельные контуры с обратным обходом).

- [ ] Тест: «O» даёт 2 контура с противоположным обходом; ширина «KINEX» при height=1 > 2.5; нет самопересечений в «K». Коммит.

---

## Дорожка S — заставки в 2D (после G2/G3)

### Task S1: три 2D-сцены + офлайн-рендер

**Files:** Create `apps/splash2d/main.cpp` (в D3Graphics; рендерит сцену по имени в PNG-кадры), `apps/splash2d/scenes.cpp`.

- Сцены (всё 2D, тёмный фон, KINEX — шрифт `C:\Windows\Fonts\seguibl.ttf` (Segoe UI Black), по центру, ширина ~60% кадра, центр на 47% по высоте):
  - `prism`: белый луч сбоку в дымке → треугольная стеклянная призма (abbe≈11 — усиленная дисперсия) → веер спектра проходит по буквам KINEX (буквы металлические, с фаской — «вид 3D»).
  - `glass`: буквы KINEX стеклянные; узкий луч за ними и движущийся тёплый источник; видны преломление и каустика на стене.
  - `mirror`: луч падает в дымке, отражается от плоского и выпуклого зеркала, раскрывается конусом на буквы.
- Формат: 2560×1440, 120 fps, 2.5 с (300 кадров), KINEX читается к 1.6 с. Offline-качество, но бюджет ≤ 20 мин на все три на GTX 1660.
- MP4: `ffmpeg -framerate 120 -i %04d.png -c:v libx264 -crf 16 -preset slow -pix_fmt yuv420p -movflags +faststart`; ≤ 12 МБ на ролик.
- [ ] Постер каждого (кадр 2.0 с) просмотреть глазами: нет шума-«светлячков», нет дрожания между кадрами (seed фиксирован по кадру, накопление стабильно), буквы чёткие. Коммит скрипта/сцен (не кадров/MP4).

### Task S2: Splash Lab

**Files:** Modify `D:\Projects\D3Engine\prototypes\splash\index.html`.

- Заменить ролики стилей «Призма/Стекло/Зеркала · рендер» на 2D-версии (переименовать в «… · D3 Graphics 2D»), без cine по умолчанию.
- Кино-обработка: убрать дрожание (зерно — без скачков `translate`, мелкое и тихое; наезд камеры без субпиксельной тряски — `will-change: transform`, меньший масштаб 1.03).
- [ ] Проверка: синтаксис `node --check`, публикация артефакта по тому же пути (видео через `files`, копии в scratchpad). Коммит.

---

## Дорожка E — движок (репо D3Engine)

### Task E1: каркас сборки + ядро

**Files:** Create `CMakeLists.txt`, `CMakePresets.json` (`win-debug`, `win-release`, `android-arm64` — только конфигурация), `cmake/deps.cmake` (FetchContent с тегами), `engine/core/{log,detmath,rng,clock,hash}.{h,cpp}`, `tests/test_core.cpp`, `LICENSE`, `NOTICE`, `README.md`.

**Interfaces — Produces:** `d3::Log::info/warn/error(fmt,...)`, `d3::detmath::sin/cos/sqrt(double)`, `d3::Rng(uint64 seed)::next_u32/next_float`, `d3::FixedClock(double hz)::steps_for(double dt)`, `uint64_t d3::hash64(const void*, size_t)`.

- [ ] Тесты: `rng_same_seed_same_sequence`, `detmath_matches_reference_table` (таблица значений, записанная в тесте), `fixed_clock_accumulates`. Коммит.

### Task E2: реестр команд + журнал + undo + манифест

**Files:** Create `engine/commands/{registry,journal}.{h,cpp}`, `engine/commands/builtin_*.cpp`, `tests/test_commands.cpp`; app-флаг `kinex --dump-manifest > manifest.json`.

**Interfaces — Produces:**
- `struct CommandDesc { std::string name, group, doc; nlohmann::json params_schema, result_schema; std::vector<std::string> effects; bool undoable; Handler run; Handler undo; };`
- `using Handler = std::function<Result(Context&, const nlohmann::json& params)>; struct Result { bool ok; nlohmann::json value; std::string error_code, error_text; };`
- `Registry::add(CommandDesc)`, `Registry::call(Context&, std::string_view name, const json&, Author)` (валидирует params по схеме — минимальный валидатор: типы, required, min/max), `enum class Author { Human, Agent, Script, File };`
- `Journal::entries()`, `Journal::undo()/redo()`, `Journal::why(EntityId)` → цепочка записей.
- [ ] Тесты: `unknown_command_error`, `schema_rejects_wrong_type`, `undo_restores_state`, `why_lists_authors`, `manifest_is_stable_sorted`. Коммит.

### Task E3: сцена 2D + JSON

**Files:** Create `engine/scene/{entity,components,scene,serialize_json}.{h,cpp}`, `tests/test_scene.cpp`. Команды: `scene.create_entity`, `scene.delete_entity`, `scene.set`, `scene.get`, `scene.query`, `scene.describe`, `project.create`, `project.open`, `project.save`.

**Interfaces — Produces:** компоненты `Transform2D{vec2 pos; float rot; vec2 scale; int layer}`, `Sprite{std::string image; vec4 tint; vec2 size}`, `Camera2D{float zoom}`, `RigidBody2D{type; mass}`, `Collider2D{shape; vec2 half; float radius; float friction; float restitution}`, `Light2D` (= `d3g2d::Light2` поля), `Glass2D/Mirror2D` (материал для света), `Script{std::string file}`. `scene.describe(region?)` возвращает текст: что где, размеры, коллайдеры, касания.
- [ ] Тесты: `roundtrip_json_identical`, Review Focus 4, `describe_mentions_positions_in_meters`. Коммит.

### Task E4: рантайм — окно, 2D-рендер, физика, скрипты

**Files:** Create `engine/platform/window_sdl.{h,cpp}`, `engine/render2d/render2d.{h,cpp}` (спрайты + свет через `d3graphics2d`, D3Graphics — git submodule `external/D3Graphics` на ветке `feat/2d-light`), `engine/physics2d/physics_box2d.{h,cpp}` (за интерфейсом `IPhysics2D`), `engine/script/luau_vm.{h,cpp}` (песочница, API из реестра: `kinex.call("scene.set", {...})` + события `Touched`), `apps/kinex/main.cpp` (`kinex run <dir>`, `kinex shot <dir> --out x.png --steps N` headless), `templates/2d-empty/`.

- [ ] Тесты: `physics_determinism_hash` (1000 шагов, хеш состояния фиксирован в тесте — на этой машине), `luau_sandbox_no_io`, Review Focus 5. Демо: шаблон с полом, ящиками, зеркалом и лучом; `kinex shot` даёт PNG. Коммит.

### Task E5: MCP по stdio + скиллы

**Files:** Create `engine/mcp/{server_stdio,tools_from_registry}.{h,cpp}`, `kinex --mcp <project_dir>`; `skills/d3-basics/SKILL.md`, `skills/d3-world-building/SKILL.md` (правило: мир не строить скриптами-генераторами — редактор мира/команды `scene.*`/импорт из Blender; проверять скриншотом), `skills/d3-playtest/SKILL.md`; `docs/mcp.md` (как подключить к Claude Code).

**Interfaces — Produces:** MCP JSON-RPC 2.0: `initialize`, `tools/list` (из манифеста, сгруппировано по `group`), `tools/call`; мета-инструменты `guide`, `describe`, `query`, `screenshot` (PNG base64 image content), `playtest.step`, `predict(steps)`, `why`, `undo`, `logs.read`.
- [ ] Тесты: Review Focus 3, `tools_list_contains_all_commands`, `screenshot_returns_png`. Ручная проверка: подключить `kinex --mcp templates/2d-empty` к Claude Code как stdio-сервер и выполнить 3 команды. Коммит.

---

## Фаза качества (≈¾ ночи)

- Q1 (отдельный агент, линза безопасности): MCP/скрипты/файлы/недоверенный JSON — пытается сломать; находки → фиксы с тестом.
- Q2 (агент производительности): профиль `--bench-g2d` и `kinex shot` (CPU/GPU мс), оптимизации до целей; до/после цифры в `docs/perf/2026-12-03.md`.
- Q3 (агент багфиксов): полный прогон всех тестов, санитайзеры MSVC `/fsanitize=address` для тестов, валидационные слои Vulkan без ошибок, исправления.
- Сверка: таблица DONE / WEAK / NOT-DONE в `docs/superpowers/plans/2026-12-03-kinex-v0-night-REPORT.md`; WEAK/NOT-DONE → следующий круг (2–3 круга).
