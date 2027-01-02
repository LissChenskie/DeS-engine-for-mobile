# Other Vulkan drivers

The launcher's "Video driver" row. The phone's own driver stays the default; the others are open PanVK (Mesa) builds that
run on the stock kernel driver, so no root is needed. They are used by this app alone.

| id | package | licence |
|---|---|---|
| a51 | https://github.com/soulexit/panvk-exynos9611 | MIT, Mesa |
| soulexit | https://github.com/soulexit/panvk-bifrost-soulexit | MIT, Mesa |
| jim | https://github.com/JimVulkan/mali-panvk | MIT, Mesa |

`get_drivers.sh` downloads them at build time, by exact version and SHA-256, and build_apk.sh puts them into the APK. They
are not in this repository. `DES_DRIVERS=0` builds without them.

`vk_driver_open.cpp`, `hook_impl.cpp` and `main_hook.c` are cut down from libadrenotools (BSD 2-Clause, Billy Laws,
LICENSE.libadrenotools): only opening the system's Vulkan loader with another driver is left. `linkernsbypass/` is
liblinkernsbypass, unchanged (BSD 2-Clause).

A driver that does not get as far as a picture is dropped: DeSActivity leaves a mark before the game starts, the Vulkan
backend removes it after 120 frames, and a start that finds the mark goes back to the phone's driver.

Tried and left out: https://github.com/zenithblue-oss/panvk-kbase-android 27.0.0. It starts without an error, but in the level
the A51 shows a black screen at 6 fps.

The launcher's Drivers page (`DriverStore.java`) adds to these: it asks GitHub's list of releases of the projects that fit the
phone's video chip, downloads a package over https, compares its SHA-256 with the one GitHub gives, and unpacks only the
libraries. It also takes a file of the player's own. Turnip for Adreno is in the list too, but nobody has tried it here.
A downloaded driver with the id of one in the APK is used instead of it until it is deleted.
