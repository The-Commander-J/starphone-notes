-- StarPhone Notes: a logbook / notebook app for StarPhone Pro Max (Starfield), as an SFSE plugin built on CommonLibSF
includes("lib/commonlibsf")

set_project("StarPhoneNotes")
set_version("0.2.0")
set_languages("c++23")
set_warnings("allextra")

add_rules("mode.debug", "mode.releasedbg")

add_requires("stb")            -- stb_truetype: text on the canvas pages
add_requires("nlohmann_json")  -- entries and settings as JSON, answers from the phone

-- the notes core: entries, text editing, drawing, the app (no game or Windows headers; also used by the test)
local core_files = { "src/core/util.cpp", "src/core/canvas.cpp", "src/core/entry.cpp", "src/core/text.cpp",
                     "src/core/keyboard.cpp", "src/core/draw.cpp", "src/core/app.cpp" }

target("StarPhoneNotes")
    add_rules("commonlibsf.plugin", {
        name = "StarPhoneNotes",
        author = "The-Commander-J",
        description = "Logbook / notebook app for StarPhone Pro Max"
    })
    add_files("src/plugin.cpp", "src/win/input.cpp", "src/win/phonemouse.cpp", core_files)
    add_includedirs("src", "include")
    add_packages("stb", "nlohmann_json")
    add_syslinks("user32")
    add_cxflags("/utf-8")

-- NotesTest: drives the app through a fake phone and writes pictures of every view
--   xmake run NotesTest <scratch folder> [font file]
target("NotesTest")
    set_kind("binary")
    set_default(false)
    add_files("test/notes_test.cpp", core_files)
    add_includedirs("src")
    add_packages("stb", "nlohmann_json")
    add_cxflags("/utf-8")

-- MouseTest: src/win/phonemouse.cpp with real raw input against a stand-in for PhoneTest.dll
target("PhoneTest")
    set_kind("shared")
    set_default(false)
    add_files("test/fakephone.cpp")
    add_syslinks("user32")

target("MouseTest")
    set_kind("binary")
    set_default(false)
    add_deps("PhoneTest", { inherit = false })
    add_files("test/mouse_test.cpp", "src/win/phonemouse.cpp")
    add_includedirs("src")
    add_syslinks("user32")
    add_cxflags("/utf-8")
