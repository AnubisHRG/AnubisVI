# The name shown in the game and on the About page.
MENU_NAME := AnubisVI

# Names the payload (build/<id>.elf) and the folder on the console for settings and logs
# (/data/<id>). Lowercase letters, digits, - and _ only.
MENU_ID := anubisvi

# The folder in menu/themes/ whose look the menu has at first. The other themes have what they leave out from it.
DEFAULT_THEME := Anubis

# No UPDATE_URL: AnubisVI does not phone home for a newer version. (Upstream OpenLeonida's
# update file must never be asked from here; leaving the line out means it never asks.)
# Another program that the menu brings along, see base/docs/api/companion.md. Ours is VIModLoader, for PC mods: get its source
# with `git submodule update --init`. VIMODLOADER=0 builds the menu without it. In a fork, remove these lines if you do
# not want it.
VIMODLOADER ?= 1
ifneq ($(VIMODLOADER),0)
ifneq ($(wildcard vimodloader/source/Makefile),)
COMPANION_RULES := vimodloader/build.mk
else ifneq ($(filter release,$(MAKECMDGOALS)),)
$(error VIModLoader is missing: git submodule update --init, or VIMODLOADER=0 to leave it out)
else
$(info   NOTE  without VIModLoader. To have it: git submodule update --init)
endif
endif
