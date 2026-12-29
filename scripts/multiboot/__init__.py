# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Multi-OS coexistence workflow & toolkit for Lenovo Legion Y700 Gen 4 (TB322FC / elden).

Modular, zero-proprietary-asset Python package supporting Android, macOS,
Mainline Linux, experimental iPadOS, and pre-alpha Windows on ARM partitioning,
Stage 0 + Route 1 locked-BL green-boot hooking, UniXNU menu generation,
ESP/Linux boot staging, and offline safety auditing.
"""

__all__ = [
    "os_catalog",
    "gpt_planner",
    "menu_builder",
    "boot_hook_elden",
    "esp_packager",
    "doctor",
]
