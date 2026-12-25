-- StarPhone Seat: a seated arm pose for StarPhone Pro Max (Starfield), as an SFSE plugin built on CommonLibSF
includes("../lib/commonlibsf")

set_project("StarPhoneSeat")
set_version("0.1.0")
set_license("GPL-3.0")
set_languages("c++23")
set_warnings("allextra")

add_rules("mode.debug", "mode.releasedbg")

target("StarPhoneSeat")
    add_rules("commonlibsf.plugin", {
        name = "StarPhoneSeat",
        author = "The-Commander-J",
        description = "Seated arm pose for StarPhone Pro Max"
    })
    add_files("src/plugin.cpp")
    add_includedirs("src", "../include")
    add_syslinks("user32")
    add_cxflags("/utf-8")

target("PoseTest")
    set_kind("binary")
    set_default(false)
    add_files("test/pose_test.cpp")
    add_includedirs("src")
    add_cxflags("/utf-8")
