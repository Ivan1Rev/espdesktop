"""Full-screen sheets add-on (fork feature).

ESPHome compiles only the source files that sit directly in a component's
directory, so this directory is a component of its own. It is loaded with

    sheets:

from common/device/sheets.yaml and found through an external_components
source whose path is components/espdesktop (see
builds/guition-esp32-s3-4848s040.factory.yaml).
A build that does not load it contains none of this code: the rest of the
firmware reaches the add-on only through the empty stubs in
components/espdesktop/sheets_api.h.

Every .h and .cpp file placed in this directory is compiled automatically,
and every .h is included by the generated main.cpp, so keep headers light.
"""
import esphome.codegen as cg
import esphome.config_validation as cv

DEPENDENCIES = ["espdesktop", "lvgl"]

CONFIG_SCHEMA = cv.Schema({})


async def to_code(config):
    # A -D build flag (not a define in defines.h) so that every translation
    # unit sees it, including the ones of the espdesktop component that call
    # sheets_api.h.
    cg.add_build_flag("-DESPDESKTOP_SHEETS")
