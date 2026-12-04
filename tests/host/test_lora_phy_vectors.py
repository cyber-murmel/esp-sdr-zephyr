# SPDX-License-Identifier: GPL-3.0-or-later
"""tests/unit/lora_phy/gen_vectors.py: the committed vectors.h is what lora_ref.py makes today, and
the recording converter (standard library only) gives the int8 samples of the .npz files."""

import numpy as np

from conftest import REPO, load

gv = load("tests/unit/lora_phy/gen_vectors.py")
DATA = REPO / "tests" / "host" / "data" / "lora"


def test_committed_vectors_match_the_reference_modem():
    committed = (REPO / "tests/unit/lora_phy/src/vectors.h").read_text()
    assert committed == gv.vectors_header()


def test_vector_cases_cover_sf5_to_sf12_ldro_and_every_coding_rate():
    c = gv.cases()
    assert {x[0] for x in c} == set(range(5, 13))
    assert {x[1] for x in c} == {1, 2, 3, 4}
    assert any(x[0] == 12 and x[3] == 0 for x in c)  # LDRO forced off at SF12
    assert any(x[0] == 7 and x[3] == 1 for x in c)  # and on at SF7
    assert {x[4] for x in c} >= {0, 1, 255}


def test_recordings_convert_to_raw_int8(tmp_path):
    names = gv.convert(DATA, tmp_path)
    assert len(names) == 5
    for n in names:
        z = np.load(DATA / (n + ".npz"))
        raw = np.fromfile(tmp_path / (n + ".cs8"), dtype=np.int8)
        assert np.array_equal(raw, z["iq"])


def test_main_usage_and_modes(tmp_path, capsys):
    assert gv.main(["x"]) == 2
    assert "gen_vectors.py vectors" in capsys.readouterr().err
    assert gv.main(["x", "data", str(DATA), str(tmp_path / "o")]) == 0
    out = tmp_path / "v.h"
    assert gv.main(["x", "vectors", str(out)]) == 0
    assert out.read_text() == gv.vectors_header()
