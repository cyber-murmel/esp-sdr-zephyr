# SPDX-License-Identifier: GPL-3.0-or-later
"""The marker of the cases of test_vrt_49_2.py that drive the board's transmit mode (RF stays off): they are skipped when the
image has none or when VRT_49_2_NO_TX is set (see the docstring of that file). Registered here so that
`pytest --strict-markers` collects the file."""


def pytest_configure(config):
    config.addinivalue_line("markers", "tx: drives the board's transmit mode (RF stays off); skipped without it or with "
                                       "VRT_49_2_NO_TX set")
