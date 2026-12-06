# SPDX-License-Identifier: GPL-3.0-or-later
"""include/zsdr/zsdr_fpga_regs.h is generated from gateware/zsdr_fpga/regs.py."""

import sys

from conftest import REPO


def test_header_is_current():
    sys.path.insert(0, str(REPO / "gateware"))
    try:
        from zsdr_fpga.regs import header
    finally:
        sys.path.pop(0)
    path = REPO / "include/zsdr/zsdr_fpga_regs.h"
    assert path.read_text() == header(), \
        "regenerate: cd gateware && python -m zsdr_fpga.regs > ../include/zsdr/zsdr_fpga_regs.h"
