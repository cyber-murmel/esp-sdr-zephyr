# SPDX-License-Identifier: GPL-3.0-or-later
"""The markers of test_vrt_49_2.py: `tx` for the cases that drive the board's transmit mode (RF stays off), skipped when the
image has none or when VRT_49_2_NO_TX is set; `reboot` for the cases that reset the board with `kernel reboot cold` and
check it comes back through MCUboot, skipped without MCUboot in the image or when VRT_49_2_NO_REBOOT is set (see the docstring
of that file; both run on the board only). Registered here so that `pytest --strict-markers` collects the file."""


def pytest_configure(config):
    config.addinivalue_line("markers", "tx: drives the board's transmit mode (RF stays off); skipped without it or with "
                                       "VRT_49_2_NO_TX set")
    config.addinivalue_line("markers", "reboot: resets the board (`kernel reboot cold`) and checks it comes back through MCUboot; "
                                       "skipped without MCUboot or with VRT_49_2_NO_REBOOT set; last in the file")
