// Kinex Android app: SDL3 android-project layout, native library `main` built by CMake
// (android/app/jni/CMakeLists.txt -> the Kinex root build), a Kinex project packaged as assets.
plugins {
    id("com.android.application")
}

val kinexRoot: File = rootProject.projectDir.parentFile
fun prop(name: String): String? = (project.findProperty(name) as String?)?.takeIf { it.isNotBlank() }

// -Pkinex.project=<dir relative to the repo root>   project packaged into the APK (default: templates/2d-empty)
// -Pkinex.abis=arm64-v8a[,x86_64]                     ABIs (default both: phone + x86_64 emulator)
// -Pkinex.depsMirror=<dir>                            offline mirror of the pinned sources (default D:/Projects/_deps if present)
// -Pkinex.cmakeDir=<dir>                              CMake >= 3.25 (default: local.properties cmake.dir)
val kinexProject = prop("kinex.project") ?: "templates/2d-empty"
val kinexAbis = (prop("kinex.abis") ?: "arm64-v8a,x86_64").split(",").map { it.trim() }.filter { it.isNotEmpty() }
val depsMirror = File(prop("kinex.depsMirror") ?: (System.getenv("KINEX_DEPS_MIRROR") ?: "D:/Projects/_deps"))

val cmakeArgs = mutableListOf(
    "-DANDROID_STL=c++_static",
    "-DKINEX_ROOT=${kinexRoot.invariantSeparatorsPath}",
)
// Mirror folder -> (FetchContent name, file that marks a usable checkout); same list as build.cmd.
mapOf(
    "sdl3" to ("SDL3" to "CMakeLists.txt"),
    "box2d" to ("BOX2D" to "CMakeLists.txt"),
    "luau" to ("LUAU" to "CMakeLists.txt"),
    "json" to ("NLOHMANN_JSON" to "CMakeLists.txt"),
    "quickjs" to ("QUICKJS" to "quickjs.c"),
    "stb" to ("STB" to "stb_truetype.h"),
).forEach { (dir, spec) ->
    val (name, marker) = spec
    val d = File(depsMirror, dir)
    if (File(d, marker).exists()) cmakeArgs += "-DFETCHCONTENT_SOURCE_DIR_$name=${d.invariantSeparatorsPath}"
}
// D3 Physics (private MatyanKass/D3Physics), detected like build.cmd: -Pkinex.d3physicsDir / KINEX_D3PHYSICS_DIR,
// else <repo>/external/D3Physics, else D:/Projects/D3Physics-stage0. Found -> the default physics backend and the
// cell world are in the APK; not found (or -Pkinex.d3physics=off) -> Box2D only.
val d3physicsDir: File? = if (prop("kinex.d3physics") == "off") null else
    listOfNotNull(prop("kinex.d3physicsDir"), System.getenv("KINEX_D3PHYSICS_DIR"))
        .map { File(it) }
        .plus(listOf(kinexRoot.resolve("external/D3Physics"), File("D:/Projects/D3Physics-stage0")))
        .firstOrNull { File(it, "CMakeLists.txt").isFile }
if (d3physicsDir != null) {
    cmakeArgs += "-DKINEX_WITH_D3PHYSICS=ON"
    cmakeArgs += "-DKINEX_D3PHYSICS_DIR=${d3physicsDir.invariantSeparatorsPath}"
}
prop("kinex.ninja")?.let { cmakeArgs += "-DCMAKE_MAKE_PROGRAM=$it" }

android {
    namespace = "com.matyankass.kinex"
    compileSdk = 35
    ndkVersion = prop("kinex.ndkVersion") ?: "27.2.12479018"

    defaultConfig {
        applicationId = "com.matyankass.kinex.demo"
        minSdk = 29
        targetSdk = 35
        versionCode = 1
        versionName = "0.0.1"
        ndk { abiFilters += kinexAbis }
        externalNativeBuild {
            cmake {
                arguments += cmakeArgs
                targets += "main"
            }
        }
    }

    buildTypes {
        // The engine is always built optimised: a debug-signed APK with -O2 native code.
        getByName("debug") {
            externalNativeBuild { cmake { arguments += "-DCMAKE_BUILD_TYPE=Release" } }
        }
        getByName("release") {
            isMinifyEnabled = false
        }
    }

    externalNativeBuild {
        cmake {
            path = file("jni/CMakeLists.txt")
            version = prop("kinex.cmakeVersion") ?: "4.4.4"
        }
    }

    sourceSets["main"].assets.srcDir(layout.buildDirectory.dir("generated/kinexAssets"))

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    lint { abortOnError = false }
}

// Packs the Kinex project as assets/project/** plus assets/project.files (one relative path per line);
// SDL_main unpacks it to internal storage and opens it (World::open needs a real folder).
val packKinexProject by tasks.registering {
    val src = kinexRoot.resolve(kinexProject)
    val out = layout.buildDirectory.dir("generated/kinexAssets")
    inputs.dir(src)
    outputs.dir(out)
    doLast {
        require(src.resolve("kinex.project.json").isFile) { "not a Kinex project: $src" }
        val o = out.get().asFile
        o.deleteRecursively()
        val dst = o.resolve("project")
        src.copyRecursively(dst)
        val files = dst.walkTopDown().filter { it.isFile }.map { it.relativeTo(dst).invariantSeparatorsPath }.sorted()
        o.resolve("project.files").writeText(files.joinToString("\n", postfix = "\n"))
    }
}
tasks.named("preBuild") { dependsOn(packKinexProject) }

// `gradlew assembleDebug` also leaves a copy at <repo>/dist/android/kinex-demo-debug.apk.
afterEvaluate {
    tasks.named("assembleDebug") {
        doLast {
            val apk = layout.buildDirectory.file("outputs/apk/debug/app-debug.apk").get().asFile
            val dist = kinexRoot.resolve("dist/android")
            dist.mkdirs()
            apk.copyTo(dist.resolve("kinex-demo-debug.apk"), overwrite = true)
            println("Kinex APK: " + dist.resolve("kinex-demo-debug.apk"))
        }
    }
}
